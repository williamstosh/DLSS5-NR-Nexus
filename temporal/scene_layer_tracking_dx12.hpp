/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

namespace rules = scene_feed::layer_rule;
namespace database = scene_feed::database;

// Alias names the resource going away. A wildcard outgoing side can
// invalidate another placed image only on known overlapping heap bytes.
inline void Invalidate(api::command_list* list, ID3D12Resource* before, ID3D12Resource* after) {
  if (!Active()) return;
  const auto incoming = scene_feed::placement_dx12::PlacementOf(after);
  const auto lose = [&](const std::shared_ptr<Output>& output) {
    if (auto* recording = Find(list, true)) {
      auto& write = recording->writes[output];
#if defined(NR_SCENE_LAYER_PROBE_DX12)
      write.probe.Begin("alias");
#endif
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

inline void LastCopy(Recording& recording, Write& write, const std::shared_ptr<Output>& source) {
  write.source = source;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
  if (write.probe.pass.operation) write.probe.source_tag = reinterpret_cast<uintptr_t>(source.get());
#endif
  const auto it = recording.writes.find(source);
  if (it != recording.writes.end()) {
    write.prefix = it->second;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    if (write.probe.pass.operation) {
      write.probe.local = write.prefix.part;
      write.probe.local.saved = bool(write.prefix.before);
      write.probe.input = it->second.probe.pass;
    }
#endif
  }
}

// Keep typeless application allocations intact. The bound RTV, sampled SRV
// or destination of a whole copy supplies the actual pixel interpretation.
inline D3D12_RESOURCE_DESC PictureShape(D3D12_RESOURCE_DESC shape, DXGI_FORMAT view) {
  const auto format = Pictures::InputFormat(view);
  if (format != DXGI_FORMAT_UNKNOWN
      && (layers::Storage(shape.Format) == format
          || static_cast<api::format>(shape.Format) == api::format_to_typeless(static_cast<api::format>(format)))) {
    shape.Format = format;
  }
  return shape;
}

inline Snapshot Save(api::command_list* list, const Output& target, ID3D12Resource* buffer,
                     const D3D12_RESOURCE_DESC& shape, D3D12_RESOURCE_STATES state) {
  auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  renodx::utils::directx::NativeFromReShadeProxy(&commands);
  if (!commands || commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return {};
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(buffer->GetDevice(IID_PPV_ARGS(&device)))) return {};
  Snapshot copy;
  {
    std::lock_guard lock(pool_mutex);
    // A stream may detach between the draw and acquisition. No new slot
    // may enter the pool after that stream's retirement pass.
    if (!target.attached.load(std::memory_order_acquire)) return {};
    copy = AcquireFromPool(snapshots, device.Get(), shape, false);
  }
  if (!copy || !RecordCopy(*copy, buffer, state, commands, submission::ObserveRecording(commands))) return {};
  return copy;
}

struct LastPass : BoundPixels {
  Snapshot Rejected([[maybe_unused]] const char* reason) const {
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    if (probe) probe->redraw = reason;
#endif
    return {};
  }

  template <typename DrawCall>
  Snapshot Redraw(api::command_list* list, const Recording& recording, const Output& source,
                  const InterfaceDraws& layer, const Snapshot& picture, DrawCall draw) const {
    if (!replay) return Rejected("shader");
    const auto& target = *recording.target;
    const auto format = layers::Storage(recording.view);
    if (format == DXGI_FORMAT_UNKNOWN || (target.shape.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)
        || (!picture && Pictures::InputFormat(layer.view) == DXGI_FORMAT_UNKNOWN)) return Rejected("view");
    auto* image = reinterpret_cast<ID3D12Resource*>(source.buffer);
    const auto state_mask = State(image);
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    if (probe) probe->state_mask = state_mask;
#endif
    if (state_mask == UINT_MAX || !(state_mask & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)) return Rejected("state");
    auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&commands);
    if (!commands || commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return Rejected("list");
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return Rejected("device");
    const InjectedCommandScope injected;
    auto shape = target.shape;
    shape.Format = recording.view == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_TYPELESS
        : recording.view == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_TYPELESS : format;
    Snapshot held, result;
    {
      std::lock_guard lock(pool_mutex);
      if (!target.attached.load(std::memory_order_acquire) || !source.attached.load(std::memory_order_acquire)) return Rejected("detached");
      held = AcquireFromPool(snapshots, device.Get(), source.shape, false);
      result = AcquireFromPool(redrawn, device.Get(), shape, false, true);
    }
    ReplayViews views;
    if (!held || !result) return Rejected("pool");
    if (!views.Prepare(device.Get(), result->heap, result->image.Get(),
        reinterpret_cast<ID3D12Resource*>(target.buffer), recording.view, image, layer.view)) return Rejected("views");
    result->recording = submission::ObserveRecording(commands);
    if (!result->recording) return Rejected("recording");
    submission::TrackUse(commands, held->image.Get(), submission::UseKind::kIndependentGuide);
    submission::TrackUse(commands, result->image.Get(), submission::UseKind::kIndependentGuide);
    views.Record(commands, image, state_mask, held->image.Get(), result->image.Get(), layer.clear.data(),
                 picture ? picture->image.Get() : nullptr, [&] { draw(commands); });
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    if (probe) probe->redraw = "recorded";
#endif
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
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    auto* probe = write.probe.Begin("draw");
    if (probe) {
      probe->vertices = vertices;
      probe->instances = instances;
      probe->view = recording->view;
      probe->kind = kind;
      probe->quad = quad;
      probe->depth = recording->depth;
    }
#endif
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
#if defined(NR_SCENE_LAYER_PROBE_DX12)
      pass.probe = probe;
#endif
      if (!recording->depth && pass.Read(list, *recording)) {
        const auto& known = pass.layers_by_slot;
        if (known.layout && known.scene.id != known.panel.id) {
          Snapshot result;
          if (known.display) {
            auto* image = reinterpret_cast<ID3D12Resource*>(known.scene.id);
            const auto shape = PictureShape(image->GetDesc(), known.scene.format);
            const auto state = pass.State(image);
            if (SameImage(shape, PictureShape(target.shape, recording->view)) && shape.MipLevels == 1
                && !(shape.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)
                && state != UINT_MAX && (state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)) {
              result = Save(list, target, image, shape, state);
            }
#if defined(NR_SCENE_LAYER_PROBE_DX12)
            if (probe) probe->state_mask = state;
#endif
          } else if (known.transmittance) {
            // Transmittance is one for a transparent panel. The compositor
            // still owns display encoding, so the raw scene is not its output.
            const Output panel{.buffer = known.panel.id,
                               .shape = reinterpret_cast<ID3D12Resource*>(known.panel.id)->GetDesc()};
            if (Replayable(panel.shape)) {
              const InterfaceDraws empty{.view = known.panel.format, .clear = {0.f, 0.f, 0.f, 1.f}};
              result = pass.Redraw(list, *recording, panel, empty, {}, draw);
            }
          }
          if (result) {
            write.Replace();
            write.part.Draw(false);
            write.before = std::move(result);
            write.origin = (known.display ? Origin::OFFSCREEN : Origin::APART);
            write.rule = {.layout = known.layout, .format = static_cast<uint32_t>(recording->view),
                          .method = rules::Method::PROGRAM};
#if defined(NR_SCENE_LAYER_PROBE_DX12)
            if (probe) {
              probe->selected = known.scene.id;
              probe->joined = known.panel.id;
              probe->selection = (known.display ? "display-srv" : "transmittance");
            }
#endif
            return;
          }
        }
        const auto count = pass.pictures.count;
        rules::Input binding{.format = static_cast<uint32_t>(recording->view)};
        if (database::Ready()) {
          binding.layout = database::Layout({pass.signature, target.display, static_cast<uint32_t>(target.shape.Format),
                                             static_cast<uint32_t>(recording->view), vertices, count});
          for (const auto& image : std::span(pass.pictures.images).first(count)) {
            binding.layout = database::Layout({binding.layout, static_cast<uint32_t>(image.format),
                image.width == target.shape.Width, image.height == target.shape.Height,
                layers::LargePart(image.width, image.height, pass.pictures.width, pass.pictures.height, 75)});
          }
        }
        const auto panel_hint = (count >= 2 && count <= 3
            ? rules::Preferred(binding, count, database::Field::UI, LastPass::ROUTE) : rules::Choice{});
        const auto preferred = panel_hint.index < count ? Learn(target, pass.pictures.images[panel_hint.index].id, true) : nullptr;
        const auto layer = (panel_hint.direct ? (preferred ? preferred->buffer : 0)
            : pass.pictures.Joined([&](const layers::Read& image) {
          const auto input = preferred && preferred->buffer == image.id ? preferred : Learn(target, image.id, true);
          if (!input) return 0u;
          std::lock_guard lock(output_mutex);
          return input->score;
        }));
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        if (probe) probe->joined = layer;
#endif
        if (const auto panel = panel_hint.direct ? preferred : layer ? Lookup(layer) : nullptr) {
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
          auto result = (panel_hint.direct && info.draws.filled ? Snapshot{}
              : pass.Redraw(list, *recording, *panel, info, {}, draw));
          if (result) {
            write.Replace();
            write.part.Draw(false);
            write.before = std::move(result);
            write.origin = Origin::APART;
            while (binding.index < count && pass.pictures.images[binding.index].id != layer) {
              ++binding.index;
            }
            if (binding.layout) {
              write.rule = {.layout = database::Layout({binding.layout, binding.index, static_cast<uint32_t>(info.view)}),
                            .format = binding.format, .method = rules::Method::APART, .panel = binding};
            }
            return;
          }
        }
        const auto hint = rules::Preferred(binding, count, database::Field::LAYERS, LastPass::ROUTE);
        const auto index = (hint.direct ? static_cast<int>(hint.index) : pass.pictures.Picture());
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        if (probe) {
          if (index == layers::kSeveralPictures) probe->selection = "several";
          if (index >= 0) {
            probe->selected = pass.pictures.images[index].id;
            probe->selection = target.display ? "untracked" : "offscreen";
          }
        }
#endif
        if (index == layers::kSeveralPictures) {
          if (target.display) {
            write.Replace(true);
          } else {
            write.Lose();
          }
          return;
        }
        if (index >= 0) {
          write.Replace();
          const auto& picture = pass.pictures.images[index];
          const auto source = Learn(target, picture.id, false);
          if (!source) return;
          LastCopy(*recording, write, source);
          write.sampled = true;
          binding.index = static_cast<uint32_t>(index);
          write.rule = {.layout = binding.layout, .format = binding.format,
                        .method = rules::Method::SAME, .picture = binding};
          const bool same = SameImage(PictureShape(source->shape, picture.format),
                                      PictureShape(target.shape, recording->view));
#if defined(NR_SCENE_LAYER_PROBE_DX12)
          if (probe) probe->selection = same ? "same" : "transform";
#endif
          // An offscreen conversion is itself a complete scene until a
          // preceding overlay is seen. Freeze that input at this draw:
          // submission may see the texture reused for a different pass.
          if (!target.display && !write.prefix.part.over) {
            write.uncertain = write.prefix.uncertain;
            return;
          }
          const bool local = write.prefix.part.replaced && write.prefix.before;
          if (!same || source->redraw.load(std::memory_order_relaxed)
              || (hint.method == rules::Method::REDRAW && hint.index == binding.index)) {
            // A different display transform needs the actual last shader.
            // A snapshot from another, not-yet-submitted list cannot be
            // substituted here. Only replay an established local picture.
            Snapshot result;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
            if (probe) probe->redraw = "no-local-snapshot";
#endif
            if (local) {
              result = pass.Redraw(list, *recording, *source, {}, write.prefix.before, draw);
            }
            if (result) {
              auto rule = write.rule;
              rule.method = rules::Method::REDRAW;
              rule.Include(write.prefix.rule);
              write.Replace();
              write.part.Draw(false);
              write.before = std::move(result);
              write.origin = Origin::REDRAW;
              write.rule = rule;
              return;
            }
            if (!same) {
              write.Replace(true);
              return;
            }
          }
          if (!target.display) {
            if (local) {
              write.part.Draw(false);
              write.before = std::move(write.prefix.before);
              write.origin = write.prefix.origin;
              write.rule.Include(write.prefix.rule);
            } else {
              write.uncertain = true;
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
    } else if (write.part.Draw(false) != layers::Step::Save
               || (!write.part.replaced && target.distance.load(std::memory_order_relaxed) > 1)) {
      // Only the final display merge can use a snapshot whose scene
      // replacement came from another command list.
      return;
    }
    const auto shape = PictureShape(target.shape, recording->view);
    write.before = Save(list, target, reinterpret_cast<ID3D12Resource*>(target.buffer), shape,
                        D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (!write.before) return;
    write.origin = (target.display ? Origin::DIRECT : Origin::OFFSCREEN);
    if (database::Ready()) {
      write.rule = {.layout = database::Layout({write.rule.layout, static_cast<uint32_t>(shape.Format),
                                               static_cast<uint32_t>(recording->view), target.display}),
                    .format = static_cast<uint32_t>(recording->view), .method = rules::Method::DIRECT};
    }
  });
}

inline void Merge(Recording& recording, uint64_t queue, bool presenting = true) {
  std::lock_guard lock(output_mutex);
  // Read the previous submissions before advancing ANY source to the
  // end of this list. Map iteration order cannot decide what was shown.
  for (const auto& [output, write] : recording.writes) {
    if (!output->display || !output->attached.load(std::memory_order_acquire)) continue;
    if (!presenting) {
      output->current = {};
      output->raw.reset();
#if defined(NR_SCENE_LAYER_PROBE_DX12)
      output->probe = {};
#endif
      continue;
    }
    if (write.part.replaced || write.part.lost) {
      output->raw.reset();
    }
    const bool direct = write.origin == Origin::DIRECT && write.sampled && write.source
        && write.source->redraw.load(std::memory_order_relaxed);
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    auto& probe = output->probe = write.probe;
    if (probe.pass.operation) {
      probe.queue = queue;
      probe.route = direct ? "direct" : !write.source ? "list"
          : write.source->queue && write.source->queue != queue ? "foreign" : "display";
      // A transform can drop the source before submission. Match that same
      // tracked object to distinguish an earlier list from an absent prefix.
      if (probe.source_tag) {
        const auto it = outputs.find(probe.pass.selected);
        const auto prior = it != outputs.end() ? it->second.lock() : nullptr;
        if (prior && reinterpret_cast<uintptr_t>(prior.get()) == probe.source_tag) {
          probe.prior_queue = prior->queue;
          probe.prior = prior->current.frame;
          if (!probe.local.drawn) probe.input = prior->probe.pass;
        }
      }
    }
#endif
    if (!direct && write.source && (!write.source->queue || write.source->queue == queue)) {
      if (output->current.Display(write, write.source->current, write.prefix) && write.sampled) {
        output->raw = write.source;
      }
    } else if (!direct && write.source) {
      // Another queue touched this input. A later local pre-UI snapshot
      // is usable, but the unavailable prefix cannot prove a quiet frame.
      Drawing<Snapshot> local = write;
      local.uncertain = true;
      output->current.Add(local);
    } else {
      output->current.Add(write);
    }
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    probe.final_frame = output->current.frame;
    probe.uncertain = output->current.uncertain;
#endif
  }
  for (const auto& [source, write] : recording.writes) {
    if (source->display || !source->attached.load(std::memory_order_acquire)) continue;
    if (source->queue && source->queue != queue) {
      source->current = {};
    }
    source->queue = queue;
    source->current.Add(write);
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    source->probe.pass = write.probe.pass;
#endif
    if (write.discarded) {
      source->interface_draws = {};
    }
    source->interface_draws.Add(write.interface_draws);
  }
}

inline void Bind12(api::command_list* list, uint32_t count, const api::resource_view* views, api::resource_view depth) {
  if (!Active()) return;
  GuardHook([&] {
    auto* recording = Find(list, true);
    if (!recording) return;
    recording->target.reset();
    recording->depth = depth.handle != 0;
    for (uint32_t i = 0; views && i < count; ++i) {
      if (!views[i].handle) continue;
      auto output = Lookup(list->get_device()->get_resource_from_view(views[i]).handle);
      if (!output) continue;
      if (count == 1) {
        recording->target = std::move(output);
        recording->view = static_cast<DXGI_FORMAT>(list->get_device()->get_resource_view_desc(views[i]).format);
      } else {
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        recording->writes[output].probe.Begin("multiple-targets");
#endif
        recording->writes[output].Lose();
      }
    }
  });
}

inline void BeginPass(api::command_list* list, uint32_t count, const api::render_pass_render_target_desc* colors,
                      const api::render_pass_depth_stencil_desc*) {
  if (!Active()) return;
  GuardHook([&] {
    auto* recording = Find(list, true);
    if (!recording) return;
    // CopyResource and the required RT transition cannot run in a render pass.
    recording->target.reset();
    for (uint32_t i = 0; colors && i < count; ++i) {
      if (const auto output = Lookup(list->get_device()->get_resource_from_view(colors[i].view).handle)) {
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        recording->writes[output].probe.Begin("render-pass");
#endif
        recording->writes[output].Lose();
      }
    }
  });
}

inline void Viewport(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* views) {
  if (!Active() || first) return;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      recording->viewport = count == 1 && views ? D3D12_VIEWPORT{views->x, views->y, views->width, views->height,
          views->min_depth, views->max_depth} : D3D12_VIEWPORT{};
    }
  });
}

inline void BindPipeline(api::command_list* list, api::pipeline_stage stages, api::pipeline pipeline) {
  if (!Active() || (stages & api::pipeline_stage::output_merger) == api::pipeline_stage{}) return;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      recording->pipeline = pipeline;
    }
  });
}

inline bool Clear12(api::command_list* list, api::resource_view view, const float* color, uint32_t count, const api::rect*) {
  if (!Active()) return false;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      if (auto output = Lookup(list->get_device()->get_resource_from_view(view).handle)) {
        auto& write = recording->writes[output];
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        write.probe.Begin("clear");
#endif
        write.Lose();
        if (color && !count && output->joined.load(std::memory_order_relaxed)) {
          auto& data = write.interface_draws;
          data.draws.cleared = true;
          data.view = static_cast<DXGI_FORMAT>(list->get_device()->get_resource_view_desc(view).format);
          std::copy_n(color, data.clear.size(), data.clear.begin());
        }
      }
    }
  });
  return false;
}

inline bool CopyRegion12(api::command_list* list, api::resource source, uint32_t source_subresource,
                         const api::subresource_box* source_rect, api::resource destination,
                         uint32_t destination_subresource, const api::subresource_box* rect, api::filter_mode) {
  if (!Active()) return false;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      if (auto output = Lookup(destination.handle)) {
        auto& write = recording->writes[output];
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        auto* probe = write.probe.Begin("copy");
        if (probe) {
          probe->selected = source.handle;
          probe->selection = output->display ? "partial" : "offscreen";
        }
#endif
        const auto full = [&](const api::subresource_box* box) {
          return !box || (!box->left && !box->top && box->right == output->shape.Width
                          && box->bottom == output->shape.Height);
        };
        if (destination_subresource || !full(rect)) {
          write.Lose();
          return;
        }
        write.Replace();
        if (database::Ready()) {
          write.rule = {.layout = database::Layout({static_cast<uint32_t>(output->shape.Format),
                                                     source_subresource, output->display}),
                        .format = static_cast<uint32_t>(output->shape.Format), .method = rules::Method::COPY};
        }
        if (!output->display || source_subresource || !full(source_rect)) return;
        const auto input = Learn(*output, source.handle, false);
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        if (probe) probe->selection = input ? "incompatible" : "untracked";
#endif
        if (input && SameImage(PictureShape(input->shape, output->shape.Format), output->shape)) {
#if defined(NR_SCENE_LAYER_PROBE_DX12)
          if (probe) probe->selection = "same";
#endif
          LastCopy(*recording, write, input);
        }
      }
    }
  });
  return false;
}
