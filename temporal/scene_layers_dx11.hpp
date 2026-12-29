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
      if (enabled && observed.enabled) {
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
            TraceLoggingUInt32(item->overlay.draws, "FinalDraws"), TraceLoggingBool(!kept && item->NothingOver(), "Quiet"),
            TraceLoggingUInt64(kept ? reinterpret_cast<uintptr_t>(item->before.Get()) : 0, "BeforeUi"));
      }
      item->observation = {.enabled = enabled};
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
  if (state) state->output.reset();
  if (count != 1 || !colors || !colors->handle) return;
  const auto id = list->get_device()->get_resource_from_view(*colors).handle;
  auto target = Find(id);
  if (!target) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (id == target->buffer && reinterpret_cast<ID3D11DeviceContext*>(list->get_native())->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
      && target->observation.enabled) {
    ++target->observation.binds;
  }
#endif
  if (!state) state = list->create_private_data<Bound>();
  state->output = target;
  state->target = id;
}

inline void Draw(api::command_list* list, const auto& record) {
  auto* bound = list->get_private_data<Bound>();
  if (!bound) return;
  auto output = bound->output.lock();
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  record(context, output.get(), bound->target);
  Publish(output);
}

inline Picture ReadPicture(ID3D11DeviceContext* context, const Output& output) {
  ComPtr<ID3D11PixelShader> pixel;
  context->PSGetShader(&pixel, nullptr, nullptr);
  scene_feed::dx11::Shader shader{};
  UINT bytes = sizeof(shader);
  const bool known = pixel && SUCCEEDED(pixel->GetPrivateData(scene_feed::dx11::internal::SHADER_KEY, &bytes, &shader))
      && bytes == sizeof(shader) && shader.reflected;
  return PictureRead(context, output.shape.Width, output.shape.Height, known ? &shader.textures : nullptr);
}

inline void ObserveDraw(ID3D11DeviceContext* context, Output* output, uint64_t target,
                        const scene_feed::dx11::Draw& draw, UINT instances) {
  if (!draw.count || !instances) return;
  if (target == output->buffer) {
    Observe(context, output, draw.count, instances, [&] {
      const auto picture = ReadPicture(context, *output);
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

inline void Clear(api::command_list* list, api::resource_view view) {
  const auto target = list->get_device()->get_resource_from_view(view).handle;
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
