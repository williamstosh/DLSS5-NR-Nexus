/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside internal::scene_layers. Observations belong to the
// immediate context, while each swap buffer keeps its own drawing order.
namespace dx11 {
struct __declspec(uuid("eca0c425-87d7-4128-b6cc-ffe982ba64ac")) Bound {
  std::weak_ptr<Output> output;
  uint64_t target = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::weak_ptr<Output> trace;
  uintptr_t bound = 0;
  bool sample = false;
#endif
};

inline std::mutex mutex;
inline std::unordered_map<uint64_t, std::weak_ptr<Output>> watched;
inline std::atomic_bool active = false;

inline bool Observing(api::command_list* list) {
  return active.load(std::memory_order_acquire) && scene_feed::Enabled()
      && list->get_device()->get_api() == api::device_api::d3d11;
}

struct Watch {
  std::vector<std::shared_ptr<Output>> buffers;

  ~Watch() {
    std::lock_guard lock(mutex);
    for (const auto& item : buffers) {
      std::erase_if(watched, [&](const auto& entry) { return entry.second.lock() == item; });
    }
    active.store(!watched.empty(), std::memory_order_release);
  }

  ComPtr<ID3D11Texture2D> Take(ID3D11DeviceContext* context, uint64_t color, bool* nothing_over = nullptr) {
    if (nothing_over) *nothing_over = false;
    for (const auto& item : buffers) {
      if (item->buffer != color) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool offscreen = item->offscreen.clean;
#endif
      const bool kept = item->Finish(context);
      if (nothing_over) {
        *nothing_over = !kept && item->NothingOver();
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool enabled = temporal_backend::xefg_stage_timing::Enabled();
      const auto& observed = item->observation;
      Output::Observation next{.enabled = enabled};
      if (enabled && observed.enabled) {
        char passes[2][1792]{};
        size_t followed = 0;
        for (size_t i = 0; i < observed.passes.size(); ++i) {
          const auto& pass = observed.passes[i];
          if (!pass.vertices) continue;
          auto& text = passes[i];
          auto used = std::snprintf(text, sizeof(text),
              "vertices=%u instances=%u target=%llu rtv=%u inspected=%u ps=%llu crc=%08x reflected=%u several=%u source=%llu slots=%u",
              pass.vertices, pass.instances, static_cast<unsigned long long>(pass.target), unsigned(pass.format),
              unsigned(pass.inspected), static_cast<unsigned long long>(pass.pixel), pass.crc, unsigned(pass.reflected),
              unsigned(pass.several), static_cast<unsigned long long>(pass.source), pass.count);
          for (const auto& input : pass.inputs) {
            if (!input.read.id || used < 0 || static_cast<size_t>(used) >= sizeof(text)) break;
            if (!next.FindWrite(input.read.id)) next.writes[followed++].id = input.read.id;
            const auto& tracked = input.tracked;
            const auto& writes = input.writes;
            const auto added = std::snprintf(text + used, sizeof(text) - static_cast<size_t>(used),
                " | t%u id=%llu size=%ux%u fmt=%u srv=%u accepted=%u tracked=%u drawn=%u scene=%u over=%u saved=%u"
                " seen=%u clear=%u transparent=%u black=%u bind=%u draw=%u copy=%u alpha=%u opaque=%u other=%u depth=%u redirected=%u",
                input.slot, static_cast<unsigned long long>(input.read.id), input.read.width, input.read.height,
                unsigned(input.read.format), unsigned(input.view), unsigned(input.accepted), unsigned(tracked.id != 0),
                unsigned(tracked.drawn), unsigned(tracked.scene), tracked.over, unsigned(tracked.saved),
                unsigned(writes.clears || writes.binds || writes.draws || writes.copies), writes.clears, unsigned(writes.transparent), unsigned(writes.black),
                writes.binds, writes.draws, writes.copies, writes.alpha, writes.opaque, writes.other, writes.depth, writes.redirected);
            if (added < 0) break;
            used += added;
          }
        }
        TraceLoggingWrite(temporal_backend::xefg_stage_timing::Provider(), "SceneLayerDx11Take", TraceLoggingLevel(5),
            TraceLoggingUInt64(color, "ApplicationColor"), TraceLoggingUInt32(item->shape.Format, "ApplicationFormat"),
            TraceLoggingUInt64(observed.first_target, "FirstTarget"), TraceLoggingUInt32(observed.first_format, "FirstViewFormat"),
            TraceLoggingUInt32(observed.binds, "Binds"), TraceLoggingUInt32(observed.opaque, "Opaque"),
            TraceLoggingUInt32(observed.partial, "PartialViewport"), TraceLoggingUInt32(observed.alpha, "Alpha"),
            TraceLoggingUInt32(observed.unknown, "Unknown"), TraceLoggingUInt32(observed.copies, "Copies"),
            TraceLoggingUInt32(observed.clears, "Clears"), TraceLoggingUInt32(observed.attempts, "SaveAttempts"),
            TraceLoggingUInt64(observed.target, "SaveTarget"), TraceLoggingUInt32(observed.view_format, "SaveViewFormat"),
            TraceLoggingUInt32(observed.texture.Format, "SaveFormat"), TraceLoggingUInt32(observed.texture.Width, "SaveWidth"),
            TraceLoggingUInt32(observed.texture.Height, "SaveHeight"), TraceLoggingUInt32(observed.saved, "Saved"),
            TraceLoggingBool(observed.proxy_saved, "ProxySaved"), TraceLoggingUInt64(observed.proxy_input, "ProxyInput"),
            TraceLoggingBool(observed.proxy_rendered, "ProxyRendered"),
            TraceLoggingBool(offscreen, "OffscreenClean"),
            TraceLoggingString(passes[0], "Opaque1"), TraceLoggingString(passes[1], "Opaque2"),
            TraceLoggingUInt32(item->overlay.draws, "FinalDraws"), TraceLoggingBool(!kept && item->NothingOver(), "Quiet"),
            TraceLoggingUInt64(kept ? reinterpret_cast<uintptr_t>(item->before.Get()) : 0, "BeforeUi"));
      }
      item->observation = next;
#endif
      item->overlay.Clear();
      item->layered = false;
      if (kept) return item->before;
      return {};
    }
    auto item = std::make_shared<Output>();
    item->buffer = color;
    reinterpret_cast<ID3D11Texture2D*>(static_cast<uintptr_t>(color))->GetDesc(&item->shape);
    buffers.emplace_back(item);
    std::lock_guard lock(mutex);
    watched[color] = item;
    active.store(true, std::memory_order_release);
    return {};
  }
};

inline std::shared_ptr<Output> Find(uint64_t buffer) {
  std::lock_guard lock(mutex);
  const auto it = watched.find(buffer);
  return it == watched.end() ? nullptr : it->second.lock();
}

// The four offscreen images per output share the existing fast binding
// lookup. A direct swap buffer always keeps its own owner.
inline void Publish(const std::shared_ptr<Output>& output) {
  auto& tracker = output->offscreen;
  const auto learned = std::exchange(tracker.learned, 0);
  if (!learned) return;
  std::lock_guard lock(mutex);
  const auto owner = watched.find(output->buffer);
  if (owner == watched.end() || owner->second.lock() != output) return;
  const auto old = watched.find(tracker.retired);
  if (old != watched.end() && old->second.lock() == output) {
    watched.erase(old);
  }
  try {
    watched.try_emplace(learned, output);
  } catch (const std::bad_alloc&) {
    tracker.Find(learned)->id = 0;
  }
}

inline void Bind(api::command_list* list, uint32_t count, const api::resource_view* colors) {
  auto* state = list->get_private_data<Bound>();
  if (state) {
    state->output.reset();
#if defined(NR_NEXUS_DEV_CONTROL)
    state->bound = 0;
    state->sample = false;
#endif
  }
  if (count != 1 || !colors || !colors->handle) return;
  const auto id = list->get_device()->get_resource_from_view(*colors).handle;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (state && id) {
    state->bound = static_cast<uintptr_t>(id);
    if (auto owner = state->trace.lock(); owner && owner->observation.enabled) {
      if (auto* entry = owner->observation.FindWrite(state->bound)) {
        ++entry->binds;
        state->sample = true;
      }
    }
  }
#endif
  auto target = Find(id);
  if (!target) return;
  if (!state) state = list->create_private_data<Bound>();
#if defined(NR_NEXUS_DEV_CONTROL)
  if (id == target->buffer && reinterpret_cast<ID3D11DeviceContext*>(list->get_native())->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
      && target->observation.enabled) {
    ++target->observation.binds;
    state->trace = target;
    state->bound = static_cast<uintptr_t>(id);
  }
#endif
  state->output = target;
  state->target = id;
}

inline void Draw(api::command_list* list, const auto& record) {
  auto* bound = list->get_private_data<Bound>();
  if (!bound) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (bound->sample) {
    if (auto owner = bound->trace.lock(); owner && owner->observation.enabled) {
      auto* entry = owner->observation.FindWrite(bound->bound);
      if (entry && ++entry->draws <= 8) {
        // Sample only the first few writes, without reading pixels or scanning bindings.
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
        renodx::utils::directx::NativeFromReShadeProxy(&native);
        ComPtr<ID3D11RenderTargetView> view;
        ComPtr<ID3D11DepthStencilView> depth;
        ComPtr<ID3D11Resource> image;
        native->OMGetRenderTargets(1, &view, &depth);
        if (view) view->GetResource(&image);
        if (reinterpret_cast<uintptr_t>(image.Get()) != entry->id) {
          ++entry->redirected;
        } else {
          bool colourless = false;
          const auto kind = Kind(native, &colourless);
          if (!colourless && kind == layers::Draw::Alpha) {
            ++entry->alpha;
          } else if (!colourless && kind == layers::Draw::Opaque) {
            ++entry->opaque;
          } else {
            ++entry->other;
          }
          if (depth) {
            ComPtr<ID3D11DepthStencilState> state;
            native->OMGetDepthStencilState(&state, nullptr);
            D3D11_DEPTH_STENCIL_DESC desc{};
            if (state) state->GetDesc(&desc);
            if (!state || desc.DepthEnable) ++entry->depth;
          }
        }
      }
    }
  }
#endif
  auto output = bound->output.lock();
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  record(context, output.get(), bound->target);
  Publish(output);
}

inline Picture ReadPicture(ID3D11DeviceContext* context, const Output& output
#if defined(NR_NEXUS_DEV_CONTROL)
                           , PictureProbe* probe = nullptr
#endif
) {
  ComPtr<ID3D11PixelShader> pixel;
  context->PSGetShader(&pixel, nullptr, nullptr);
  scene_feed::dx11::Shader shader{};
  UINT bytes = sizeof(shader);
  const bool known = pixel && SUCCEEDED(pixel->GetPrivateData(scene_feed::dx11::internal::SHADER_KEY, &bytes, &shader))
      && bytes == sizeof(shader) && shader.reflected;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) {
    probe->inspected = true;
    probe->pixel = reinterpret_cast<uintptr_t>(pixel.Get());
    probe->crc = shader.crc32;
    probe->reflected = known;
    return PictureRead(context, output.shape.Width, output.shape.Height, known ? &shader.textures : nullptr, probe);
  }
#endif
  return PictureRead(context, output.shape.Width, output.shape.Height, known ? &shader.textures : nullptr);
}

inline void ObserveDraw(ID3D11DeviceContext* context, Output* output, uint64_t target,
                        const scene_feed::dx11::Draw& draw, UINT instances) {
  if (!draw.count || !instances) return;
  if (target == output->buffer) {
    Observe(context, output, draw.count, instances, [&] {
#if defined(NR_NEXUS_DEV_CONTROL)
      auto& observed = output->observation;
      auto* pass = observed.enabled && observed.opaque && observed.opaque <= observed.passes.size()
          ? &observed.passes[observed.opaque - 1] : nullptr;
      const auto picture = ReadPicture(context, *output, pass);
      if (pass) {
        pass->source = picture.source;
        pass->several = picture.several;
        for (auto& input : pass->inputs) {
          if (!input.read.id) break;
          if (auto* tracked = output->offscreen.Find(input.read.id)) input.tracked = *tracked;
          if (auto* writes = observed.FindWrite(input.read.id)) input.writes = *writes;
        }
      }
#else
      const auto picture = ReadPicture(context, *output);
#endif
      output->LastDraw(context, picture, [&] {
        if (draw.indexed) {
          context->DrawIndexedInstanced(draw.count, instances, draw.first, draw.base_vertex, draw.instance);
        } else {
          context->DrawInstanced(draw.count, instances, draw.first, draw.instance);
        }
      });
    });
    return;
  }
  auto* one = output->offscreen.Find(static_cast<uintptr_t>(target));
  if (!one) return;
  const bool shaped = instances == 1 && (draw.count == 3 || draw.count == 4 || draw.count == 6);
  if (!shaped && (!one->scene || one->over)) {
    one->Draw(false);
    return;
  }
  bool colourless = false;
  const auto kind = Kind(context, &colourless);
  if (colourless) return;
  ComPtr<ID3D11RenderTargetView> view;
  ComPtr<ID3D11Resource> resource;
  context->OMGetRenderTargets(1, &view, nullptr);
  if (view) {
    view->GetResource(&resource);
  }
  if (!resource || reinterpret_cast<uintptr_t>(resource.Get()) != one->id) return;
  bool scene = false;
  if (shaped && kind == layers::Draw::Opaque) {
    ComPtr<ID3D11Texture2D> image;
    if (FAILED(resource.As(&image))) return;
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    D3D11_VIEWPORT viewport{};
    UINT count = 1;
    context->RSGetViewports(&count, &viewport);
    if (count == 1 && layers::Full(viewport, desc.Width, desc.Height)) {
      const auto picture = ReadPicture(context, *output);
      if (picture.several) {
        one->Clear();
        one->drawn = true;
        return;
      }
      scene = picture.source && picture.source != one->id;
    }
  }
  if (output->redirected) {
    one->Draw(scene);
    return;
  }
  output->offscreen.Draw(context, *one, scene, resource.Get(), output->replay);
}

inline void Clear(api::command_list* list, api::resource_view view
#if defined(NR_NEXUS_DEV_CONTROL)
                  , const float* color = nullptr, uint32_t rects = 0
#endif
) {
  const auto target = list->get_device()->get_resource_from_view(view).handle;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (auto* state = list->get_private_data<Bound>(); state && target && color) {
    if (auto owner = state->trace.lock(); owner && owner->observation.enabled) {
      auto& trace = owner->observation;
      const auto id = static_cast<uintptr_t>(target);
      const bool transparent = !rects && color[3] == 0;
      auto* entry = trace.FindWrite(id);
      if (!entry && transparent) entry = &trace.writes[8 + (trace.next++ % 8)];
      if (entry) {
        *entry = {.id = id, .clears = entry->id == id ? entry->clears + 1u : 1u, .binds = unsigned(state->bound == id),
                  .transparent = transparent, .black = !rects && color[0] == 0 && color[1] == 0 && color[2] == 0};
        if (state->bound == id) state->sample = true;
      }
    }
  }
#endif
  const auto output = Find(target);
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  if (target == output->buffer) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (output->observation.enabled) {
      ++output->observation.clears;
    }
#endif
    output->Replaced();
    output->overlay.Clear();
  } else if (auto* one = output->offscreen.Find(static_cast<uintptr_t>(target))) {
    one->Clear();
    one->drawn = true;
  }
}

inline void Copy(api::command_list* list, api::resource source, uint32_t source_subresource,
                 const api::subresource_box* source_box, api::resource dest, uint32_t dest_subresource,
                 const api::subresource_box* box) {
#if defined(NR_NEXUS_DEV_CONTROL)
  if (auto* state = list->get_private_data<Bound>(); state && dest.handle) {
    if (auto owner = state->trace.lock(); owner && owner->observation.enabled) {
      if (auto* entry = owner->observation.FindWrite(static_cast<uintptr_t>(dest.handle))) ++entry->copies;
    }
  }
#endif
  const auto output = Find(dest.handle);
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  const auto full = [](const api::subresource_box* area, const D3D11_TEXTURE2D_DESC& desc) {
    return !area || (!area->left && !area->top && area->right == desc.Width && area->bottom == desc.Height);
  };
  if (dest.handle == output->buffer) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (output->observation.enabled) {
      ++output->observation.copies;
    }
#endif
    auto* input = reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(source.handle));
    const bool whole = !dest_subresource && full(box, output->shape);
    output->Copied(context, !source_subresource && full(source_box, output->shape) ? input : nullptr, whole);
    Publish(output);
    return;
  }
  if (auto* one = output->offscreen.Find(static_cast<uintptr_t>(dest.handle))) {
    auto* image = reinterpret_cast<ID3D11Texture2D*>(static_cast<uintptr_t>(dest.handle));
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    if (!dest_subresource && full(box, desc)) {
      one->Draw(true);
    } else {
      one->Clear();
      one->drawn = true;
    }
  }
}

}  // namespace dx11
