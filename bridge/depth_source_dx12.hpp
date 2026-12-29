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
#include "protocol.hpp"
#include "scene_camera.hpp"
#include "scene_feedback.hpp"

namespace renodx::addons::dlss5::bridge::depth12 {

struct CandidatePlane {
  Microsoft::WRL::ComPtr<ID3D12Resource> texture;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0, height = 0;
  uint64_t key = 0;
  bool reversed = false, direction_known = false;
  uint32_t x = 0, y = 0;
};

// Submit on this same thread, before dropping the lease. The producer
// retains its own texture reference until its existing slot fence retires.
struct Candidate {
  std::unique_lock<std::recursive_mutex> submission;
  Microsoft::WRL::ComPtr<ID3D12Resource> texture;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uint64_t generation = 0;
  bool reversed = false;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  SceneProjection camera;
  std::array<float, 2> jitter{};
  bool jitter_known = false;
  uint32_t jitter_width = 0, jitter_height = 0;
  // A submitted projection describes neither motion encoding nor a game
  // reset. Only an explicit producer may supply these or a frame reference.
  bool jitter_declared = false, jitter_mixed = false, reset = false;
  bool camera_direction_known = false, camera_reversed = false;
  uint64_t reference = 0;

  // Raw candidate for the Carrier color audit. Test this pointer separately
  // from operator bool(), which reports the existing depth lease.
  Microsoft::WRL::ComPtr<ID3D12Resource> motion;
  D3D12_RESOURCE_STATES motion_state = D3D12_RESOURCE_STATE_COMMON;
  DXGI_FORMAT motion_format = DXGI_FORMAT_UNKNOWN;
  uint64_t motion_key = 0;
  uint64_t motion_layout = 0, other_motion_layout = 0;
  std::array<float, 2> motion_scale{}, motion_cancellation{};
  bool motion_encoding_known = false, motion_yz = false;
  uint32_t motion_width = 0, motion_height = 0;
  bool direction_known = false;
  uint32_t x = 0, y = 0, width = 0, height = 0;
  uint32_t motion_x = 0, motion_y = 0;
  CandidatePlane other_motion, other_depth;
  layers12::Snapshot layer;
  scene_feed::layer_rule::Sample layer_rule;
  bool nothing_over = false;

  explicit operator bool() const { return texture && submission.owns_lock(); }
};

namespace detail {

struct Interval {
  api::swapchain* chain = nullptr;
  uint64_t route = 0, sequence = 0, token = 0, generation = 0;
  source::Viewport viewport;
  std::optional<source::Surface> candidate;
  source::ProjectionPlace place;
  ::scene_feed::live_policy::CameraOffsets offsets;
  bool pending = false, depth = false, camera = false, motion = false, hudless = false;
};
inline Interval window;
inline std::atomic_bool capture_roots{false};
inline uint64_t serial = 0;

// The bridge has exactly one selected output. This observer is local to
// its source DLL and does not share state with the receiver or main add-on.
inline bool Reset() noexcept {
  capture_velocity.store(false, std::memory_order_release);
  capture_roots.store(false, std::memory_order_release);
  recording = false;
  owner = {};
  window = {};
  source::observer.Clear();
  layers12::Stop();
  embedded12::Reset();
  return Remove();
}

inline void Begin(std::span<const uintptr_t> buffers) {
  window.pending = false;
  window.token = source::observer.Activate(owner, false);
  ++window.sequence;
  const bool fields = (window.depth || window.motion)
                      && source::observer.WatchVelocity(window.token, owner, buffers, false, window.depth, window.motion);
  capture_velocity.store(fields, std::memory_order_release);
  const bool watched = (window.depth || window.camera) && window.candidate && source::observer.WatchDepth(window.token, owner,
      {.epoch = window.route, .sequence = window.sequence}, *window.candidate, window.generation, buffers);
  capture_roots.store(watched && window.camera, std::memory_order_release);
  recording = window.token != 0;
  if (recording && window.hudless) {
    layers12::Collect();
    if (!layers12::stream.sources) layers12::stream.Watch(window.chain);
    layers12::observing.store(layers12::watching.load(std::memory_order_acquire), std::memory_order_release);
  } else {
    layers12::Stop();
  }
  if (recording && (window.hudless || (Dispatch::entry.slot.installed_address
      && (window.depth || window.motion || window.camera)))) embedded12::Begin(static_cast<uintptr_t>(owner.queue));
}

inline Candidate SealObserved(std::unique_lock<std::recursive_mutex>& guard, uintptr_t displayed) {
  capture_velocity.store(false, std::memory_order_release);
  capture_roots.store(false, std::memory_order_release);
  recording = false;
  window.pending = true;
  if (!window.token) return {};
  Candidate result;
  source::VelocityTarget velocity;
  source::SceneAlternates fields;
  const auto frame = source::observer.SealFrame(std::exchange(window.token, 0),
      {.source = owner, .frame = {.epoch = window.route, .sequence = window.sequence}, .viewport = window.viewport,
       .follow_primary = window.camera && window.depth},
      window.motion ? &velocity : nullptr, nullptr, &fields);
  if (velocity.owner) {
    result.motion = static_cast<ID3D12Resource*>(velocity.owner.get());
    result.motion_key = velocity.key;
    result.motion_layout = velocity.motion_layout;
    result.motion_width = velocity.width;
    result.motion_height = velocity.height;
    result.motion_format = velocity.format;
    result.motion_state = velocity.state;
    result.motion_x = velocity.x;
    result.motion_y = velocity.y;
    const auto& other = fields.motion;
    if (other.owner) {
      result.other_motion_layout = other.motion_layout;
      result.other_motion = {.texture = static_cast<ID3D12Resource*>(other.owner.get()), .state = other.state,
                             .format = other.format, .width = other.width, .height = other.height,
                             .key = other.key, .x = other.x, .y = other.y};
    }
    result.submission = std::move(guard);
  }
  // The submitted, readable scene planes are independent of camera
  // uniqueness. A second DSV never lends its optics to the first one.
  const auto& primary = fields.primary_depth;
  if (window.depth && primary.token && source::observer.CurrentBorrow(primary)) {
    if (!result.submission.owns_lock()) result.submission = std::move(guard);
    result.texture = static_cast<ID3D12Resource*>(primary.surface.depth_owner.get());
    result.state = primary.state;
    result.format = ReadDepth12(result.texture->GetDesc()).srv;
    result.generation = primary.field_key;
    result.reversed = primary.reversed;
    result.direction_known = primary.direction_known;
    result.x = static_cast<uint32_t>(primary.surface.viewport.x);
    result.y = static_cast<uint32_t>(primary.surface.viewport.y);
    result.width = primary.width;
    result.height = primary.height;
    const auto& other = fields.depth;
    if (other.token && source::observer.CurrentBorrow(other)) {
      auto* texture = static_cast<ID3D12Resource*>(other.surface.depth_owner.get());
      result.other_depth = {.texture = texture, .state = other.state,
                            .format = ReadDepth12(texture->GetDesc()).srv,
                            .width = other.width, .height = other.height, .key = other.field_key,
                            .reversed = other.reversed, .direction_known = other.direction_known,
                            .x = static_cast<uint32_t>(other.surface.viewport.x),
                            .y = static_cast<uint32_t>(other.surface.viewport.y)};
    }
  }
  // A missing draw has no usable depth. Keep only the allocation to watch
  // again when the scene returns, never its last pass or frame identity.
  if (!window.camera) window.offsets = {};
  if (!window.depth && !window.camera) window.candidate.reset();
  if ((!window.depth && !window.camera) || !frame) return result;
  const auto& surface = frame->surface;
  if (!surface.depth_owner || !surface.depth_subresource || !surface.depth_subresource->dx12) {
    window.candidate.reset();
    return result;
  }
  // The previous COM reference pins this allocation across the comparison.
  // A newly selected surface only seeds the next observation interval.
  if (!window.candidate || !window.candidate->MatchesDepthSurface(surface)) {
    window.generation = ++serial;
    window.offsets = {};
  }
  window.candidate = surface;
  if (result.texture && !primary.surface.MatchesDepthSurface(surface)) return result;

  auto* texture = static_cast<ID3D12Resource*>(surface.depth_owner.get());
  const bool need_depth = window.depth && !result.texture;
  const auto desc = need_depth ? texture->GetDesc() : D3D12_RESOURCE_DESC{};
  const auto read = need_depth ? ReadDepth12(desc) : DepthRead12{};
  source::ProjectionPlace place;
  std::array<float, 2> pixels{};
  const auto proof = source::observer.BorrowDepth(*frame, window.generation, displayed,
      window.camera ? &result.camera.world_to_clip : nullptr, &pixels, nullptr, &place, read.copy != DXGI_FORMAT_UNKNOWN);
  if (result.camera) {
    // MFG Unlocker PickCameraLocked: a fixed optical centre alone does not
    // identify jitter. A moving sequence can include a genuine zero.
    if (window.place != place) window.offsets = {};
    window.place = place;
    if (source::ProjectionJitter(window.offsets, place.phase, pixels)) {
      result.jitter = {pixels[0] / surface.viewport.width, pixels[1] / surface.viewport.height};
      result.jitter_known = true;
      if (place.phase == source::ProjectionPhase::DECLARED) {
        result.jitter_declared = true;
        result.jitter_width = static_cast<uint32_t>(surface.viewport.width);
        result.jitter_height = static_cast<uint32_t>(surface.viewport.height);
      }
    }
  }

  // Keep a complete selection intact. A sparse displayed draw can also
  // prove a DSV outside the picker's workload, in its actual read state.
  const auto& sub = *surface.depth_subresource;
  if (!need_depth || !proof || !read || !source::observer.CurrentBorrow(*proof)
      || sub.mip || sub.first_slice || sub.slice_count != 1 || !desc.MipLevels
      || !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
      || (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS))
      || surface.viewport.x + surface.viewport.width > static_cast<float>(desc.Width)
      || surface.viewport.y + surface.viewport.height > static_cast<float>(desc.Height)) return result;
  if (!result.submission.owns_lock()) result.submission = std::move(guard);
  result.texture = texture;
  result.state = proof->state;
  result.format = read.srv;
  result.generation = fields.watched_depth_key ? fields.watched_depth_key : proof->generation;
  result.x = static_cast<uint32_t>(surface.viewport.x);
  result.y = static_cast<uint32_t>(surface.viewport.y);
  result.width = proof->width;
  result.height = proof->height;
  result.reversed = proof->reversed;
  result.direction_known = proof->direction_known;
  return result;
}

inline Candidate Seal(std::unique_lock<std::recursive_mutex> guard, uintptr_t displayed) {
  auto result = SealObserved(guard, displayed);
  if (layers12::observing.exchange(false, std::memory_order_acq_rel) && window.hudless) {
    result.layer = layers12::stream.Take(displayed, result.nothing_over);
    if (result.layer) result.layer_rule = layers12::stream.rule;
    if (result.layer && !result.submission.owns_lock()) result.submission = std::move(guard);
  } else if (layers12::stream.sources) {
    layers12::Stop();
  }
  result.camera_direction_known = result.camera && result.direction_known;
  result.camera_reversed = result.reversed;
  const auto identified = embedded12::Seal(displayed, window.sequence);
  if (!identified) return result;
  const auto& match = identified->fields;
  // A shader role alone does not describe units or sparse velocity fill.
  // Keep the Carrier's ordinary color audit for unqualified XY sources.
  const auto& encoding = match.motion_encoding;
  const bool linear = encoding.Linear() && (!encoding.CurrentJitter() || match.phase);
  if (encoding.yz && match.motion.resource) {
    // The generic candidate transport reads XY. A missing current phase
    // must not send this very same YZ allocation through that decoder.
    if (!linear && result.motion.Get() == match.motion.resource) result.motion.Reset();
    if (result.other_motion.texture.Get() == match.motion.resource) result.other_motion = {};
  }
  const bool supported = MotionFormat(match.motion.format)
      || (linear && match.motion.format == DXGI_FORMAT_R16G16B16A16_FLOAT);
  if (window.motion && match.motion.resource && supported && (!encoding.yz || linear)) {
    const auto& plane = match.motion;
    if (result.motion && result.motion.Get() != plane.resource) {
      result.other_motion_layout = result.motion_layout;
      result.other_motion = {.texture = result.motion, .state = result.motion_state,
                             .format = result.motion_format, .width = result.motion_width, .height = result.motion_height,
                             .key = result.motion_key, .x = result.motion_x, .y = result.motion_y};
    }
    const bool same_motion = result.motion.Get() == plane.resource;
    if (!same_motion) {
      result.motion_layout = 0;
    }
    if (match.temporal && match.layout) result.motion_layout = match.layout;
    result.motion = plane.resource;
    result.motion_state = plane.state;
    result.motion_format = plane.format;
    result.motion_width = match.numbers.renderWidth <= plane.width ? match.numbers.renderWidth : plane.width;
    result.motion_height = match.numbers.renderHeight <= plane.height ? match.numbers.renderHeight : plane.height;
    if (match.temporal) {
      if (linear) {
        result.motion_scale = encoding.UvScale(result.motion_width, result.motion_height);
        result.motion_cancellation = encoding.Cancellation(match.numbers.jitterX, match.numbers.jitterY,
                                                           result.motion_width, result.motion_height);
        result.motion_encoding_known = true;
        result.motion_yz = encoding.yz;
      }
    } else {
      result.motion_scale = {match.numbers.scaleX, match.numbers.scaleY};
      result.motion_cancellation = match.numbers.jitter_cancellation.value_or(std::array<float, 2>{});
      result.motion_encoding_known = true;
    }
    if (!same_motion || !result.motion_key) result.motion_key = plane.allocation | (uint64_t{1} << 63);
    result.motion_x = match.x;
    result.motion_y = match.y;
  }
  if (window.depth && match.depth.resource && ReadDepth12(match.depth.resource->GetDesc(), match.depth.format)) {
    const auto& plane = match.depth;
    const auto width = (std::min)(plane.width, match.numbers.renderWidth);
    const auto height = (std::min)(plane.height, match.numbers.renderHeight);
    // Preserve the independently observed camera and its direction. Only
    // replace a different scene plane as an alternate when that camera owns D.
    if (result.camera && result.texture && result.texture.Get() != plane.resource) {
      result.other_depth = {.texture = plane.resource, .state = plane.state, .format = plane.format,
                            .width = width, .height = height, .key = plane.allocation | (uint64_t{1} << 63),
                            .reversed = match.reversed.value_or(false), .direction_known = match.reversed.has_value(),
                            .x = match.x, .y = match.y};
    } else {
      if (result.texture && result.texture.Get() != plane.resource) {
        result.other_depth = {.texture = result.texture, .state = result.state, .format = result.format,
                              .width = result.width, .height = result.height, .key = result.generation,
                              .reversed = result.reversed, .direction_known = result.direction_known,
                              .x = result.x, .y = result.y};
      }
      const bool same_depth = result.texture.Get() == plane.resource;
      result.texture = plane.resource;
      result.state = plane.state;
      result.format = plane.format;
      if (!same_depth || !result.generation) result.generation = plane.allocation | (uint64_t{1} << 63);
      result.width = width;
      result.height = height;
      result.x = match.x;
      result.y = match.y;
      if (!same_depth) result.direction_known = false;
      if (match.reversed) {
        result.reversed = *match.reversed;
        result.direction_known = true;
      }
    }
  }
  if (!match.temporal || match.phase) {
    result.jitter_width = match.numbers.renderWidth;
    result.jitter_height = match.numbers.renderHeight;
    result.jitter = {match.numbers.jitterX / result.jitter_width, match.numbers.jitterY / result.jitter_height};
    result.jitter_known = result.jitter_declared = true;
  }
  if (window.camera && match.world_to_clip) {
    // Do not displace a camera already paired with a different primary DSV.
    const bool same_plane = match.depth.resource && result.texture.Get() == match.depth.resource;
    if (!result.camera || same_plane) {
      result.camera.world_to_clip = *match.world_to_clip;
      result.camera_direction_known = match.reversed.has_value() || (same_plane && result.direction_known);
      result.camera_reversed = match.reversed.value_or(same_plane && result.reversed);
    }
  }
  result.reset = identified->reset;
  if ((result.motion || result.texture || result.other_depth.texture) && !result.submission.owns_lock()) {
    result.submission = std::move(guard);
  }
  return result;
}

inline void DestroyDevice(api::device* device) noexcept {
  embedded12::DestroyDevice(device);
  const std::lock_guard guard(order);
  if (owner.device && owner.device == device->get_native()) Reset();
}

inline void DestroyQueue(api::command_queue* queue) noexcept {
  const std::lock_guard guard(order);
  layers12::completions.erase(reinterpret_cast<Queue*>(static_cast<uintptr_t>(queue->get_native())));
  if (owner.queue && owner == source::SourceIdentity(queue)) Reset();
}

inline void ResetList(api::command_list* list) noexcept {
  if (auto* layer = embedded12::Dx12(list->get_device()) ? list->get_private_data<layers12::Recording>() : nullptr;
      layer && layer->generation) {
    const std::lock_guard guard(order);
    submission::OnCommandListReset(embedded12::Native(list));
    *layer = {};
    if (layers12::retirement.pending.load(std::memory_order_acquire)) layers12::Collect();
  }
  if (any_predication.load(std::memory_order_acquire)) Predicate(reinterpret_cast<List*>(static_cast<uintptr_t>(list->get_native())), false);
  embedded12::ResetList(list);
  events::OnResetList(list);
}

inline void DestroyList(api::command_list* list) noexcept {
  if (embedded12::Dx12(list->get_device()) && list->get_private_data<layers12::Recording>()) {
    const std::lock_guard guard(order);
    submission::OnCommandListDestroyed(embedded12::Native(list));
    list->destroy_private_data<layers12::Recording>();
    if (layers12::retirement.pending.load(std::memory_order_acquire)) layers12::Collect();
  }
  if (any_predication.load(std::memory_order_acquire)) Predicate(reinterpret_cast<List*>(static_cast<uintptr_t>(list->get_native())), false);
  embedded12::ResetList(list);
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

inline void Overwrite(api::command_list* list, api::resource destination) noexcept {
  if (source::SceneDepthArmed() || capture_velocity.load(std::memory_order_acquire)) {
    events::Observe([&] { source::observer.DepthOverwrite(events::ListKey(list), destination.handle); });
  }
}

inline bool CopyTexture(api::command_list* list, api::resource src, uint32_t from, const api::subresource_box* source_box,
                        api::resource dest, uint32_t to, const api::subresource_box* target_box, api::filter_mode filter) noexcept {
  if (layers12::Active() && Unpredicated(embedded12::Native(list))) {
    layers12::CopyRegion12(list, src, from, source_box, dest, to, target_box, filter);
  }
  Overwrite(list, dest);
  return false;
}

inline bool Copy(api::command_list* list, api::resource src, api::resource dest) noexcept {
  return CopyTexture(list, src, 0, nullptr, dest, 0, nullptr, {});
}

inline void ReplaceSubresource(api::command_list* list, api::resource dest) noexcept {
  Overwrite(list, dest);
  if (layers12::Active()) {
    layers12::GuardHook([&] {
      layers12::Invalidate(list, reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(dest.handle)), nullptr);
    });
  }
}

inline bool BufferToTexture(api::command_list* list, api::resource, uint64_t, uint32_t, uint32_t,
                            api::resource dest, uint32_t, const api::subresource_box*) noexcept {
  ReplaceSubresource(list, dest);
  return false;
}

inline bool Resolve(api::command_list* list, api::resource, uint32_t, const api::subresource_box*,
                    api::resource dest, uint32_t, uint32_t, uint32_t, uint32_t, api::format) noexcept {
  ReplaceSubresource(list, dest);
  return false;
}

inline bool ClearColor(api::command_list* list, api::resource_view view, const float*, uint32_t,
                       const api::rect*) noexcept {
  if (view.handle && capture_velocity.load(std::memory_order_acquire)) {
    Overwrite(list, list->get_device()->get_resource_from_view(view));
  }
  return false;
}

inline void BeginPass(api::command_list* list, uint32_t count, const api::render_pass_render_target_desc* colors,
                      const api::render_pass_depth_stencil_desc* depth) noexcept {
  events::OnBeginRenderPass(list, count, colors, depth);
  if (!capture_velocity.load(std::memory_order_acquire)) return;
  // The store/resolve policy of an explicit pass is independent of OM bindings.
  events::Observe([&] { source::observer.BindVelocity(events::ListKey(list), {}); });
  for (uint32_t i = 0; colors && i < count; ++i) {
    if (colors[i].view.handle) Overwrite(list, list->get_device()->get_resource_from_view(colors[i].view));
  }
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
  NR_BRIDGE_DEPTH_EVENT(init_resource, embedded12::InitResource)
  NR_BRIDGE_DEPTH_EVENT(init_resource_view, embedded12::InitView)
  NR_BRIDGE_DEPTH_EVENT(destroy_resource_view, embedded12::DestroyView)
  NR_BRIDGE_DEPTH_EVENT(destroy_resource, embedded12::DestroyResource)
  NR_BRIDGE_DEPTH_EVENT(init_pipeline_layout, embedded12::InitLayout)
  NR_BRIDGE_DEPTH_EVENT(destroy_pipeline_layout, embedded12::DestroyLayout)
  NR_BRIDGE_DEPTH_EVENT(init_pipeline, embedded12::InitPipeline)
  NR_BRIDGE_DEPTH_EVENT(init_pipeline, layers12::PipelineCreated)
  NR_BRIDGE_DEPTH_EVENT(destroy_resource, layers12::DestroyResource)
  NR_BRIDGE_DEPTH_EVENT(bind_pipeline, layers12::BindPipeline)
  NR_BRIDGE_DEPTH_EVENT(bind_viewports, layers12::Viewport)
  NR_BRIDGE_DEPTH_EVENT(bind_render_targets_and_depth_stencil, layers12::Bind12)
  NR_BRIDGE_DEPTH_EVENT(begin_render_pass, layers12::BeginPass)
  NR_BRIDGE_DEPTH_EVENT(bind_descriptor_tables, layers12::Tables)
  NR_BRIDGE_DEPTH_EVENT(clear_render_target_view, layers12::Clear12)
  NR_BRIDGE_DEPTH_EVENT(destroy_pipeline, embedded12::DestroyPipeline)
  NR_BRIDGE_DEPTH_EVENT(update_descriptor_tables, embedded12::Update)
  NR_BRIDGE_DEPTH_EVENT(copy_descriptor_tables, embedded12::CopyDescriptors)
  NR_BRIDGE_DEPTH_EVENT(bind_pipeline, embedded12::BindPipeline)
  NR_BRIDGE_DEPTH_EVENT(bind_render_targets_and_depth_stencil, embedded12::RenderTargets)
  NR_BRIDGE_DEPTH_EVENT(bind_descriptor_tables, embedded12::Tables)
  NR_BRIDGE_DEPTH_EVENT(push_descriptors, embedded12::RootCBV)
  NR_BRIDGE_DEPTH_EVENT(push_constants, embedded12::Constants)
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
  NR_BRIDGE_DEPTH_EVENT(begin_render_pass, BeginPass)
  NR_BRIDGE_DEPTH_EVENT(clear_render_target_view, ClearColor)
  NR_BRIDGE_DEPTH_EVENT(end_render_pass, EndPass)
  NR_BRIDGE_DEPTH_EVENT(clear_depth_stencil_view, events::OnDepthClear)
  NR_BRIDGE_DEPTH_EVENT(copy_resource, Copy)
  NR_BRIDGE_DEPTH_EVENT(copy_texture_region, CopyTexture)
  NR_BRIDGE_DEPTH_EVENT(copy_buffer_to_texture, BufferToTexture)
  NR_BRIDGE_DEPTH_EVENT(resolve_texture_region, Resolve)
  NR_BRIDGE_DEPTH_EVENT(draw, events::OnDraw)
  NR_BRIDGE_DEPTH_EVENT(draw_indexed, events::OnDrawIndexed)
  NR_BRIDGE_DEPTH_EVENT(draw_or_dispatch_indirect, events::OnIndirect)
  NR_BRIDGE_DEPTH_EVENT(execute_command_list, OnExecute)
  NR_BRIDGE_DEPTH_EVENT(execute_secondary_command_list, events::OnExecuteSecondary)
#undef NR_BRIDGE_DEPTH_EVENT
}

}  // namespace detail

inline void InitDevice(reshade::api::device* device) {
  detail::Observe(true);
  detail::InstallPlacement(device);
}

inline void Shutdown() {
  detail::Observe(false);
  embedded12::Shutdown();
  const std::lock_guard guard(detail::order);
  bool clean = detail::Reset();
  clean &= detail::RemovePlacement();
  if (clean && !detail::calls.load(std::memory_order_acquire) && detail::lease) {
    FreeLibrary(std::exchange(detail::lease, nullptr));
  }
}

inline void Forget(reshade::api::swapchain* chain) noexcept {
  const std::lock_guard guard(detail::order);
  if (detail::window.chain == chain) {
    detail::Reset();
  } else if (!detail::window.chain && detail::submit.slot.installed_address) {
    layers12::Collect();
    if (!layers12::retirement.pending.load(std::memory_order_acquire)) detail::submit.Remove();
  }
}

inline void Feedback(reshade::api::swapchain* chain, uint64_t route, const MotionFeedback& result) noexcept {
  const std::lock_guard guard(detail::order);
  if (chain && detail::window.chain == chain && route && detail::window.route == route) {
    detail::source::observer.Feedback(detail::owner, route, result);
  }
}

inline Candidate Present(reshade::api::command_queue* queue, reshade::api::swapchain* chain,
                         bool demand, uint64_t route, bool camera = false, bool motion = false,
                         bool hudless = false, bool redraw = false) noexcept {
  using namespace detail;
  if (!chain || !queue || (!demand && !camera && !motion && !hudless) || !route || queue->get_device()->get_api() != api::device_api::d3d12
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
    window.depth = demand;
    window.camera = camera;
    window.motion = motion;
    // Feedback is for the previous submitted image of this route, before
    // Take replaces its weak reference with the new presentation.
    if (window.hudless && hudless && redraw) layers12::stream.RedrawLast();
    window.hudless = hudless;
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
