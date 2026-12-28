/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <utility>

#include "depth_events_dx12.hpp"
#include "scene_camera.hpp"

namespace renodx::addons::dlss5::bridge::depth12 {

// Submit on this same thread, before dropping the lease. The producer
// retains its own texture reference until its existing slot fence retires.
struct Candidate {
  std::unique_lock<std::recursive_mutex> submission;
  Microsoft::WRL::ComPtr<ID3D12Resource> texture;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uint64_t generation = 0;
  bool reversed = false;
  SceneProjection camera;

  explicit operator bool() const { return texture && submission.owns_lock(); }
};

namespace detail {

struct Interval {
  api::swapchain* chain = nullptr;
  uint64_t route = 0, sequence = 0, token = 0, generation = 0;
  source::Viewport viewport;
  std::optional<source::Surface> candidate;
  bool pending = false, camera = false;
};
inline Interval window;
inline std::atomic_bool capture_roots{false};
inline uint64_t serial = 0;

// The bridge has exactly one selected output. This observer is local to
// its source DLL and does not share state with the receiver or main add-on.
inline bool Reset() noexcept {
  capture_roots.store(false, std::memory_order_release);
  recording = false;
  owner = {};
  window = {};
  source::observer.Clear();
  return Remove();
}

inline void Begin(std::span<const uintptr_t> buffers) {
  window.pending = false;
  window.token = source::observer.Activate(owner, false);
  ++window.sequence;
  const bool watched = window.candidate && source::observer.WatchDepth(window.token, owner,
      {.epoch = window.route, .sequence = window.sequence}, *window.candidate, window.generation, buffers);
  capture_roots.store(watched && window.camera, std::memory_order_release);
  recording = window.token != 0;
}

inline Candidate Seal(std::unique_lock<std::recursive_mutex> guard, uintptr_t displayed) {
  capture_roots.store(false, std::memory_order_release);
  recording = false;
  window.pending = true;
  if (!window.token) return {};
  const auto frame = source::observer.SealFrame(std::exchange(window.token, 0),
      {.source = owner, .frame = {.epoch = window.route, .sequence = window.sequence}, .viewport = window.viewport});
  // A missing draw has no usable depth. Keep only the allocation to watch
  // again when the scene returns, never its last pass or frame identity.
  if (!frame) return {};
  if (!frame->surface.depth_owner || !frame->surface.depth_subresource || !frame->surface.depth_subresource->dx12) {
    window.candidate.reset();
    return {};
  }
  auto* texture = static_cast<ID3D12Resource*>(frame->surface.depth_owner.get());
  if (!scene_feed::dx12::BorrowableDepth(texture->GetDesc(), static_cast<uint32_t>(window.viewport.width),
                                         static_cast<uint32_t>(window.viewport.height))) {
    window.candidate.reset();
    return {};
  }
  // The previous COM reference pins this allocation across the comparison.
  // A newly selected surface only seeds the next observation interval.
  if (!window.candidate || !window.candidate->MatchesDepthSurface(frame->surface)) {
    window.generation = ++serial;
  }
  window.candidate = frame->surface;
  Candidate result;
  const auto proof = source::observer.BorrowDepth(*frame, window.generation, displayed,
      window.camera ? &result.camera.world_to_clip : nullptr);
  if (!proof || !source::observer.CurrentBorrow(*proof)) return {};
  result.submission = std::move(guard);
  result.texture = texture;
  result.state = proof->state;
  result.generation = proof->generation;
  result.reversed = proof->reversed;
  return result;
}

inline void DestroyDevice(api::device* device) noexcept {
  const std::lock_guard guard(order);
  if (owner.device && owner.device == device->get_native()) Reset();
}

inline void DestroyQueue(api::command_queue* queue) noexcept {
  const std::lock_guard guard(order);
  if (owner.queue && owner == source::SourceIdentity(queue)) Reset();
}

inline void ResetList(api::command_list* list) noexcept {
  if (any_predication.load(std::memory_order_acquire)) Predicate(reinterpret_cast<List*>(static_cast<uintptr_t>(list->get_native())), false);
  events::OnResetList(list);
}

inline void DestroyList(api::command_list* list) noexcept {
  if (any_predication.load(std::memory_order_acquire)) Predicate(reinterpret_cast<List*>(static_cast<uintptr_t>(list->get_native())), false);
  events::OnDestroyList(list);
}

inline void OnExecute(api::command_queue* queue, api::command_list* list) noexcept {
  if (!watching.load(std::memory_order_acquire)) return;
  const std::lock_guard guard(order);
  if (!recording || queue->get_device()->get_native() != owner.device) return;
  if (!submit.Covered(reinterpret_cast<Queue*>(static_cast<uintptr_t>(queue->get_native())))) {
    source::observer.InvalidateNativeSubmission(owner);
    return;
  }
  events::OnExecute(queue, list);
}

inline bool Copy(api::command_list* list, api::resource, api::resource destination) noexcept {
  if (source::SceneDepthArmed()) {
    events::Observe([&] { source::observer.DepthOverwrite(events::ListKey(list), destination.handle); });
  }
  return false;
}

inline void EndPass(api::command_list* list) noexcept {
  if (source::SceneDepthArmed()) source::InvalidateDepthRecording(reinterpret_cast<List*>(static_cast<uintptr_t>(list->get_native())));
  events::OnEndRenderPass(list);
}

// ReShade reports SetGraphicsRootSignature and ClearState with zero
// descriptor tables. A table update cannot change a root-constant parameter.
inline void RootSignature(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                          uint32_t, uint32_t count, const api::descriptor_table*) noexcept {
  if (count || !capture_roots.load(std::memory_order_acquire)
      || (stages & api::shader_stage::all_graphics) == api::shader_stage{}) return;
  events::Observe([&] { source::observer.BindLayout(events::ListKey(list), layout.handle, 0, 0, true); });
}

inline void RootConstants(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                          uint32_t parameter, uint32_t first, uint32_t count, const void* values) noexcept {
  if (capture_roots.load(std::memory_order_acquire)) {
    events::OnConstants(list, stages, layout, parameter, first, count, values);
  }
}

// Enable observations only on hosts with a D3D12 device. Register PSO
// metadata before the first graphics pipeline. No CB maps or readbacks.
inline std::atomic_bool installed{false};
inline void Observe(bool enabled) {
  if (installed.exchange(enabled) == enabled) return;
#define NR_BRIDGE_DEPTH_EVENT(event, callback)                                            \
  if (enabled) {                                                                          \
    reshade::register_event<reshade::addon_event::event>(&callback);                       \
  } else {                                                                                \
    reshade::unregister_event<reshade::addon_event::event>(&callback);                     \
  }
  NR_BRIDGE_DEPTH_EVENT(destroy_device, DestroyDevice)
  NR_BRIDGE_DEPTH_EVENT(destroy_command_queue, DestroyQueue)
  NR_BRIDGE_DEPTH_EVENT(init_command_list, events::OnInitList)
  NR_BRIDGE_DEPTH_EVENT(destroy_command_list, DestroyList)
  NR_BRIDGE_DEPTH_EVENT(close_command_list, events::OnCloseList)
  NR_BRIDGE_DEPTH_EVENT(reset_command_list, ResetList)
  NR_BRIDGE_DEPTH_EVENT(destroy_resource, events::OnDestroyResource)
  NR_BRIDGE_DEPTH_EVENT(destroy_resource_view, events::OnDestroyView)
  NR_BRIDGE_DEPTH_EVENT(init_pipeline, events::OnInitDepthPipeline)
  NR_BRIDGE_DEPTH_EVENT(bind_pipeline, events::OnBindDepthPipeline)
  NR_BRIDGE_DEPTH_EVENT(bind_descriptor_tables, RootSignature)
  NR_BRIDGE_DEPTH_EVENT(destroy_pipeline_layout, events::OnDestroyLayout)
  NR_BRIDGE_DEPTH_EVENT(push_constants, RootConstants)
  NR_BRIDGE_DEPTH_EVENT(bind_viewports, events::OnViewports)
  NR_BRIDGE_DEPTH_EVENT(bind_scissor_rects, events::OnScissors)
  NR_BRIDGE_DEPTH_EVENT(bind_render_targets_and_depth_stencil, events::OnRenderTargets)
  NR_BRIDGE_DEPTH_EVENT(begin_render_pass, events::OnBeginRenderPass)
  NR_BRIDGE_DEPTH_EVENT(end_render_pass, EndPass)
  NR_BRIDGE_DEPTH_EVENT(clear_depth_stencil_view, events::OnDepthClear)
  NR_BRIDGE_DEPTH_EVENT(copy_resource, Copy)
  NR_BRIDGE_DEPTH_EVENT(copy_texture_region, events::OnCopyTexture)
  NR_BRIDGE_DEPTH_EVENT(copy_buffer_to_texture, events::OnBufferToTexture)
  NR_BRIDGE_DEPTH_EVENT(resolve_texture_region, events::OnResolveTexture)
  NR_BRIDGE_DEPTH_EVENT(draw, events::OnDraw)
  NR_BRIDGE_DEPTH_EVENT(draw_indexed, events::OnDrawIndexed)
  NR_BRIDGE_DEPTH_EVENT(draw_or_dispatch_indirect, events::OnIndirect)
  NR_BRIDGE_DEPTH_EVENT(execute_command_list, OnExecute)
  NR_BRIDGE_DEPTH_EVENT(execute_secondary_command_list, events::OnExecuteSecondary)
#undef NR_BRIDGE_DEPTH_EVENT
}

}  // namespace detail

inline void InitDevice() {
  detail::Observe(true);
}

inline void Shutdown() {
  detail::Observe(false);
  const std::lock_guard guard(detail::order);
  if (detail::Reset() && !detail::calls.load(std::memory_order_acquire) && detail::lease) {
    FreeLibrary(std::exchange(detail::lease, nullptr));
  }
}

inline void Forget(reshade::api::swapchain* chain) noexcept {
  const std::lock_guard guard(detail::order);
  if (detail::window.chain == chain) detail::Reset();
}

inline Candidate Present(reshade::api::command_queue* queue, reshade::api::swapchain* chain,
                         bool demand, uint64_t route, bool camera = false) noexcept {
  using namespace detail;
  if (!chain || !queue || !demand || !route || queue->get_device()->get_api() != api::device_api::d3d12
      || chain->get_device() != queue->get_device()) {
    Forget(chain);
    return {};
  }
  try {
    std::unique_lock guard(order);
    const auto id = source::SourceIdentity(queue);
    const auto displayed = chain->get_current_back_buffer().handle;
    if (!displayed || !id.device || !id.queue) {
      Reset();
      return {};
    }
    const auto desc = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(displayed))->GetDesc();
    const source::Viewport viewport{.width = static_cast<float>(desc.Width), .height = static_cast<float>(desc.Height)};
    if (owner != id || window.chain != chain || window.route != route || window.viewport != viewport || window.pending) {
      Reset();
      owner = id;
      window = {.chain = chain, .route = route, .viewport = viewport};
    }
    window.camera = camera;
    return Seal(std::move(guard), static_cast<uintptr_t>(displayed));
  } catch (...) {
    Forget(chain);
    return {};
  }
}

// Observe application submissions between finish_present and the next
// present. Neither the source transport nor DXGI's Present is a scene draw.
inline void Finish(reshade::api::command_queue* queue, reshade::api::swapchain* chain) noexcept {
  using namespace detail;
  const std::lock_guard guard(order);
  if (!chain || window.chain != chain) return;
  try {
    if (!window.pending || !queue || source::SourceIdentity(queue) != owner) {
      Reset();
      return;
    }
    std::array<uintptr_t, DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers{};
    const auto count = chain->get_back_buffer_count();
    auto* immediate = queue->get_immediate_command_list();
    if (!immediate || !count || count > buffers.size()
        || !Install(reinterpret_cast<Queue*>(static_cast<uintptr_t>(owner.queue)),
                    reinterpret_cast<List*>(static_cast<uintptr_t>(immediate->get_native())))) {
      Reset();
      return;
    }
    for (uint32_t i = 0; i < count; ++i) {
      buffers[i] = static_cast<uintptr_t>(chain->get_back_buffer(i).handle);
    }
    Begin({buffers.data(), count});
  } catch (...) {
    Reset();
  }
}

}  // namespace renodx::addons::dlss5::bridge::depth12
