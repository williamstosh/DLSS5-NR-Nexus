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
      const auto it = watched.find(item->buffer);
      if (it != watched.end() && it->second.lock() == item) watched.erase(it);
    }
    active.store(!watched.empty(), std::memory_order_release);
  }

  ComPtr<ID3D11Texture2D> Take(ID3D11DeviceContext* context, uint64_t color, bool* nothing_over = nullptr) {
    if (nothing_over) *nothing_over = false;
    for (const auto& item : buffers) {
      if (item->buffer != color) continue;
      const bool kept = item->Finish(context);
      if (nothing_over) *nothing_over = item->NothingOver();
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
            TraceLoggingUInt32(item->overlay.draws, "FinalDraws"), TraceLoggingBool(item->NothingOver(), "Quiet"),
            TraceLoggingUInt64(kept ? reinterpret_cast<uintptr_t>(item->before.Get()) : 0, "BeforeUi"));
      }
      item->observation = {.enabled = enabled};
#endif
      item->overlay.Clear();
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

inline void Bind(api::command_list* list, uint32_t count, const api::resource_view* colors) {
  auto* state = list->get_private_data<Bound>();
  if (state) state->output.reset();
  if (count != 1 || !colors || !colors->handle) return;
  auto target = Find(list->get_device()->get_resource_from_view(*colors).handle);
  if (!target) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (reinterpret_cast<ID3D11DeviceContext*>(list->get_native())->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
      && target->observation.enabled) {
    ++target->observation.binds;
  }
#endif
  if (!state) state = list->create_private_data<Bound>();
  state->output = target;
}

inline void Draw(api::command_list* list, uint32_t vertices, uint32_t instances, const auto& record) {
  auto* bound = list->get_private_data<Bound>();
  if (!bound) return;
  auto output = bound->output.lock();
  if (!output) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  record(context, output.get(), vertices, instances);
}

inline void Copy(api::command_list* list, uint64_t buffer, const api::subresource_box* rect) {
  if (const auto output = Find(buffer)) {
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (output->observation.enabled) {
      ++output->observation.copies;
    }
#endif
    if (!rect || (!rect->left && !rect->top && rect->right == output->shape.Width && rect->bottom == output->shape.Height)) {
      output->overlay.Scene(static_cast<uintptr_t>(buffer));
    } else output->overlay.Clear();
  }
}

}  // namespace dx11
