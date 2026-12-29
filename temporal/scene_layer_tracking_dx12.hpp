/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside internal::scene_layers. As in live_d3d12.cpp, learn
// offscreen textures from the last copy or fullscreen draw, not by watching
// every render target of every list.
inline void Forget(const std::shared_ptr<Output>& image) {
  if (!image) return;
  const auto it = outputs.find(image->buffer);
  if (it != outputs.end() && it->second.lock() == image) {
    outputs.erase(it);
  }
  image->attached.store(false, std::memory_order_release);
  image->current = {};
}

inline void DestroyResource(api::device* device, api::resource resource) {
  if (!watching.load(std::memory_order_relaxed) || device->get_api() != api::device_api::d3d12) return;
  std::lock_guard lock(output_mutex);
  const auto it = outputs.find(resource.handle);
  if (it != outputs.end()) {
    Forget(it->second.lock());
  }
}

// Alias names the resource going away. A wildcard outgoing side can
// invalidate another placed image only on known overlapping heap bytes.
inline void Invalidate(api::command_list* list, ID3D12Resource* before, ID3D12Resource* after) {
  if (!Active()) return;
  const auto incoming = native_renderer::PlacementOf(after);
  const auto lose = [&](const std::shared_ptr<Output>& output) {
    if (auto* recording = Find(list, true)) {
      auto& write = recording->writes[output];
      write.Lose();
      write.interface_draws = {};
      write.discarded = true;
    }
  };
  if (before) {
    if (const auto output = Lookup(reinterpret_cast<uint64_t>(before))) {
      lose(output);
    }
  }
  if (!incoming.Known() || incoming.own) return;
  std::lock_guard lock(output_mutex);
  for (const auto& [handle, weak] : outputs) {
    if (handle == reinterpret_cast<uint64_t>(before) || handle == reinterpret_cast<uint64_t>(after)) continue;
    const auto output = weak.lock();
    if (output && output->placement.Known() && !::scene_feed::order::Apart(output->placement, incoming)) {
      lose(output);
    }
  }
}

inline std::shared_ptr<Output> Learn(const Output& target, uint64_t image, bool joined) {
  if (!image || image == target.buffer) return {};
  const auto sources = target.sources.lock();
  if (!sources) return {};
  std::lock_guard lock(output_mutex);
  if (!target.attached.load(std::memory_order_acquire)) return {};
  if (const auto it = outputs.find(image); it != outputs.end()) {
    auto known = it->second.lock();
    if (!known || known->display || known->sources.lock() != sources) return {};
    known->joined.store(joined, std::memory_order_relaxed);
    return known;
  }
  const auto shape = reinterpret_cast<ID3D12Resource*>(image)->GetDesc();
  if (shape.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || shape.MipLevels != 1
      || shape.DepthOrArraySize != 1 || shape.SampleDesc.Count != 1
      || !(shape.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
      || (shape.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)) return {};
  auto known = std::make_shared<Output>();
  known->buffer = image;
  known->shape = shape;
  known->placement = native_renderer::PlacementOf(reinterpret_cast<ID3D12Resource*>(image));
  known->sources = sources;
  known->joined.store(joined, std::memory_order_relaxed);
  auto& slot = sources->pictures[sources->next++ % sources->pictures.size()];
  Forget(slot);
  slot = known;
  outputs[image] = known;
  return known;
}

inline bool SameImage(const D3D12_RESOURCE_DESC& source, const D3D12_RESOURCE_DESC& output) {
  const auto format = layers::Storage(output.Format);
  return source.Width == output.Width && source.Height == output.Height && format != DXGI_FORMAT_UNKNOWN
      && (layers::Storage(source.Format) == format || layers::Holds(source.Format, format));
}

inline void LastCopy(Recording& recording, Write& write, const std::shared_ptr<Output>& source) {
  write.source = source;
  const auto it = recording.writes.find(source);
  if (it != recording.writes.end()) {
    write.prefix = it->second;
  }
}

inline void Save(api::command_list* list, Recording& recording, Write& write) {
  auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  renodx::utils::directx::NativeFromReShadeProxy(&commands);
  if (!commands || commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
  const auto& target = *recording.target;
  auto* buffer = reinterpret_cast<ID3D12Resource*>(target.buffer);
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(buffer->GetDevice(IID_PPV_ARGS(&device)))) return;
  auto shape = target.shape;
  const auto format = layers::Storage(recording.view);
  if (format != DXGI_FORMAT_UNKNOWN && (layers::Holds(shape.Format, format) || layers::Storage(shape.Format) == format)) {
    shape.Format = format;
  }
  Snapshot copy;
  {
    std::lock_guard lock(pool_mutex);
    // A stream may detach between the draw and acquisition. No new slot
    // may enter the pool after that stream's retirement pass.
    if (!target.attached.load(std::memory_order_acquire)) return;
    copy = native_fg_input::AcquireFromPool(snapshots, device.Get(), shape, false);
  }
  if (copy && native_fg_input::RecordCopy(*copy, buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, commands,
                                         submission::ObserveRecording(commands))) {
    write.before = std::move(copy);
    write.origin = target.display ? Origin::DIRECT : Origin::OFFSCREEN;
  }
}

// Resolve only the pixel reads of this actual final draw. Reuse the host
// observer's allocation generations, descriptor copies and root tables.
struct LastPass {
  embedded_fsr2::Recording* state = nullptr;
  Pictures pictures;
  bool replay = false;

  bool Read(api::command_list* list, const Recording& recording) {
    state = embedded_fsr2::Current(list);
    if (!state || state->predicated || !state->graphics.signature) return false;
    const auto owner = embedded_fsr2::Owner(list->get_device());
    if (!owner) return false;
    embedded_fsr2::Gather pass;
    embedded_fsr2::Shader shader{};
    bool known = false;
    auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
    embedded_fsr2::WithShadow(commands, [&](const ComputeStateFields& shadow) {
      if (reinterpret_cast<uint64_t>(shadow.pipeline_state) == recording.pipeline.handle) {
        known = embedded_fsr2::GatherBindings(shadow, *owner, pass, shader, &state->graphics);
      }
    });
    if (!known) return false;
    static_assert(std::tuple_size_v<decltype(pass.reads)> == std::tuple_size_v<decltype(pictures.images)>);
    const auto& target = *recording.target;
    pictures.width = static_cast<uint32_t>(target.shape.Width);
    pictures.height = target.shape.Height;
    for (const auto& image : std::span(pass.reads).first(pass.read_count)) {
      if (!image.whole || image.depth_target || reinterpret_cast<uintptr_t>(image.resource) == target.buffer) continue;
      pictures.Add({reinterpret_cast<uintptr_t>(image.resource), image.width, image.height, image.format});
    }
    // Replaying a draw with additional shader writes could change the game.
    replay = shader.reflected && !shader.graphics_writes && !pass.unknown_writes && !pass.write_count;
    return true;
  }

  template <typename DrawCall>
  Snapshot Redraw(api::command_list* list, const Recording& recording, const Output& source,
                  const InterfaceDraws& layer, const Snapshot& picture, DrawCall draw) const {
    if (!replay) return {};
    const auto& target = *recording.target;
    const auto format = layers::Storage(recording.view);
    if (format == DXGI_FORMAT_UNKNOWN || (target.shape.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)
        || (!picture && layers::Storage(layer.view) == DXGI_FORMAT_UNKNOWN)) return {};
    auto* image = reinterpret_cast<ID3D12Resource*>(source.buffer);
    embedded_fsr2::chain::Binding input{image};
    state->Resolve(&input);
    if (input.state == UINT_MAX || !(input.state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)) return {};
    auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&commands);
    if (!commands || commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return {};
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return {};
    const InjectedCommandScope injected;
    auto shape = target.shape;
    shape.Format = recording.view == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_TYPELESS
        : recording.view == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_TYPELESS : format;
    Snapshot held, result;
    {
      std::lock_guard lock(pool_mutex);
      if (!target.attached.load(std::memory_order_acquire) || !source.attached.load(std::memory_order_acquire)) return {};
      held = native_fg_input::AcquireFromPool(snapshots, device.Get(), source.shape, false);
      result = native_fg_input::AcquireFromPool(redrawn, device.Get(), shape, false, true);
    }
    ReplayViews views;
    if (!held || !result || !views.Prepare(device.Get(), result->heap, result->image.Get(),
        reinterpret_cast<ID3D12Resource*>(target.buffer), recording.view, image, layer.view)) return {};
    result->recording = submission::ObserveRecording(commands);
    if (!result->recording) return {};
    submission::TrackUse(commands, held->image.Get(), submission::UseKind::kIndependentGuide);
    submission::TrackUse(commands, result->image.Get(), submission::UseKind::kIndependentGuide);
    views.Record(commands, image, input.state, held->image.Get(), result->image.Get(), layer.clear.data(),
                 picture ? picture->image.Get() : nullptr, [&] { draw(commands); });
    return result;
  }
};

template <typename DrawCall>
inline void Draw12(api::command_list* list, uint32_t vertices, uint32_t instances, DrawCall draw) {
  auto* recording = Find(list);
  if (!recording || !recording->target || !vertices || !instances
      || !recording->target->attached.load(std::memory_order_acquire)) return;
  GuardHook([&] {
    const auto& target = *recording->target;
    auto& write = recording->writes[recording->target];
    Pipeline tag{};
    UINT size = sizeof(tag);
    auto* pso = reinterpret_cast<ID3D12Object*>(recording->pipeline.handle);
    if (!pso || FAILED(pso->GetPrivateData(PIPELINE_TAG, &size, &tag)) || size != sizeof(tag)) {
      tag = {};
    }
    const auto kind = recording->depth ? tag.normal : tag.flat;
    const bool quad = instances == 1 && (vertices == 3 || vertices == 4 || vertices == 6)
        && layers::Full(recording->viewport, static_cast<uint32_t>(target.shape.Width), target.shape.Height);
    if (target.joined.load(std::memory_order_relaxed)) {
      auto& apart = write.interface_draws.draws;
      if (recording->depth && tag.normal != tag.flat) {
        ++apart.solid;
      } else if (kind == layers::Draw::Alpha) {
        ++apart.laid;
      } else if (quad && kind == layers::Draw::Opaque) {
        ++apart.filled;
      }
      return;
    }
    if (quad && kind == layers::Draw::Opaque) {
      LastPass pass;
      if (!recording->depth && pass.Read(list, *recording)) {
        const auto layer = pass.pictures.Joined([&](const layers::Read& image) {
          const auto input = Learn(target, image.id, true);
          if (!input) return 0u;
          std::lock_guard lock(output_mutex);
          return input->score;
        });
        if (const auto panel = layer ? Lookup(layer) : nullptr) {
          InterfaceDraws info;
          {
            std::lock_guard lock(output_mutex);
            info = panel->interface_draws;
          }
          if (const auto it = recording->writes.find(panel); it != recording->writes.end()) {
            if (it->second.discarded) {
              info = {};
            }
            info.Add(it->second.interface_draws);
          }
          if (auto result = pass.Redraw(list, *recording, *panel, info, {}, draw)) {
            write.Replace();
            write.part.Draw(false);
            write.before = std::move(result);
            write.origin = Origin::APART;
            return;
          }
        }
        const auto index = pass.pictures.Picture();
        if (index == layers::kSeveralPictures) {
          if (target.display) {
            write.Replace(true);
          } else {
            write.Lose();
          }
          return;
        }
        if (index >= 0 && target.display) {
          write.Replace();
          const auto source = Learn(target, pass.pictures.images[index].id, false);
          if (!source) return;
          LastCopy(*recording, write, source);
          write.sampled = true;
          const bool same = SameImage(source->shape, target.shape);
          if (!same || source->redraw.load(std::memory_order_relaxed)) {
            // A different display transform needs the actual last shader.
            // A snapshot from another, not-yet-submitted list cannot be
            // substituted here. Only replay an established local picture.
            Snapshot result;
            if (write.prefix.part.replaced && write.prefix.before) {
              result = pass.Redraw(list, *recording, *source, {}, write.prefix.before, draw);
            }
            if (result) {
              write.Replace();
              write.part.Draw(false);
              write.before = std::move(result);
              write.origin = Origin::REDRAW;
            } else if (!same) {
              write.Replace(true);
            }
          }
          return;
        }
      }
      write.Replace();
      return;
    }
    if (write.origin == Origin::APART || write.origin == Origin::REDRAW) return;
    if (target.display) {
      if (!write.Draw(kind, false, vertices, instances)) {
        if (write.part.lost) {
          write.Lose();
        }
        return;
      }
    } else if (write.part.Draw(false) != layers::Step::Save) {
      return;
    }
    Save(list, *recording, write);
  });
}

inline void Merge(Recording& recording, uint64_t queue) {
  std::lock_guard lock(output_mutex);
  // Read the previous submissions before advancing ANY source to the
  // end of this list. Map iteration order cannot decide what was shown.
  for (const auto& [output, write] : recording.writes) {
    if (!output->display || !output->attached.load(std::memory_order_acquire)) continue;
    if (write.part.replaced || write.part.lost) {
      output->raw.reset();
    }
    const bool direct = write.origin == Origin::DIRECT && write.sampled && write.source
        && write.source->redraw.load(std::memory_order_relaxed);
    if (!direct && write.source && (!write.source->queue || write.source->queue == queue)) {
      if (output->current.Display(write, write.source->current, write.prefix) && write.sampled) {
        output->raw = write.source;
      }
    } else {
      output->current.Add(write);
    }
  }
  for (const auto& [source, write] : recording.writes) {
    if (source->display || !source->attached.load(std::memory_order_acquire)) continue;
    if (source->queue && source->queue != queue) {
      source->current = {};
    }
    source->queue = queue;
    source->current.Add(write);
    if (write.discarded) {
      source->interface_draws = {};
    }
    source->interface_draws.Add(write.interface_draws);
  }
}
