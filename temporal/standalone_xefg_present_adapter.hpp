/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstddef>
#include <optional>
#include <span>

#include "standalone_xefg_dx12.hpp"
#include "../temporal_backend_api.hpp"
#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_present {
namespace sdk = standalone_xefg;
using Microsoft::WRL::ComPtr;

// Only actual/reconstructed camera data belongs here. WindowFrameDx12's FFX
// near/far/FOV defaults are deliberately not interpreted as camera evidence.
struct FrameCamera {
  float view[16]{};
  float projection[16]{};
  bool available = false;
  bool reset_history = false;
};

struct FrameInputs {
  sdk::Resource complete_base;
  sdk::Resource motion;
  sdk::Resource depth;
  sdk::Resource hudless;
  sdk::Resource ui;
  FrameCamera camera;
  bool complete_base_known = false;
  float motion_scale_x = 0.f, motion_scale_y = 0.f;
  CameraReadStatusDx12 camera_read;
  CameraDepthMapDx12 depth_map;
};
using ResolveInputs = void (*)(const WindowFrameDx12*, IDXGISwapChain4*, FrameInputs*, void*) noexcept;
using RetirementFailure = void (*)(void*, xefg_swapchain_result_t, void*) noexcept;

struct Options {
  sdk::RuntimePaths paths;
  uint32_t maximum_interpolations = 0;  // Use the runtime device limit.
  bool inverted_depth = true;
  bool motion_in_ndc = false;
  bool motion_contains_jitter = false;
  bool premultiplied_ui = true;
  xefg_swapchain_ui_mode_t ui_mode = XEFG_SWAPCHAIN_UI_MODE_AUTO;
  ResolveInputs resolve = nullptr;
  RetirementFailure retirement_failure = nullptr;
  void* context = nullptr;
  sdk::Settings settings;
  sdk::QuiesceXeLLGpu quiesce_xell_gpu = nullptr;
  sdk::DeviceIdentity device_identity = nullptr;
  std::span<const std::byte> device_depth_shader;
};

enum class InputState : uint32_t { BASE_ONLY, CAMERA_UNAVAILABLE, BASE_UNAVAILABLE, INITIALIZATION_MISMATCH, GUIDES_UNAVAILABLE, TAGGED, SDK_REJECTED, DEPTH_PAIR_UNAVAILABLE };
struct Diagnostics {
  InputState input = InputState::BASE_ONLY;
  sdk::Receipt submission;
  uint64_t sdk_frames_queued = 0;
  bool low_latency_enabled = false;  // Configured SDK state, not measured effect.
  sdk::SettingsStatus settings;
  xefg_swapchain_result_t initialization_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t retirement_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  CameraReadStatusDx12 camera_read;
};

struct Owner {
  std::shared_mutex mutex;
  sdk::Window window;
  Options options;
  WindowStatusDx12 status;
  WindowObserverDx12 observer = nullptr;
  void* observer_context = nullptr;
  Diagnostics diagnostics;
  uint32_t next_present_id = 1;
  uint64_t next_sequence = 1;
  bool pending = false;
  WindowReceiptDx12 receipt;
};

inline void ObserveBase(ID3D12GraphicsCommandList* commands, ID3D12Resource* color, D3D12_RESOURCE_STATES state,
                        uint64_t epoch, uint64_t sequence, uint64_t version, void* context) noexcept {
  auto& owner = *static_cast<Owner*>(context);
  if (owner.observer != nullptr) {
    const WindowObservationDx12 observation{.commands = commands, .color = color, .color_state = state,
        .backend_sequence = owner.next_sequence, .source_epoch = epoch, .source_sequence = sequence,
        .color_version = version, .generated = false};
    owner.observer(&observation, owner.observer_context);
    ++owner.status.base_callbacks;
  }
}

inline void TranslateReceipt(Owner& owner, const sdk::Receipt& native) {
  owner.receipt.source_epoch = native.source_epoch;
  owner.receipt.source_sequence = native.source_sequence;
  owner.receipt.color_version = native.color_version;
  owner.receipt.first_read_fence = native.first_read_fence;
  owner.receipt.first_read_value = native.first_read_value;
  owner.receipt.first_color_read_submitted = native.color_read_submitted;
  owner.receipt.generation_scheduled = native.GeneratedOutputWasQueued();
  owner.diagnostics.submission = native;
  owner.status.sdk_return_code = static_cast<uint32_t>(native.sdk_result);
  owner.status.enabled = native.interpolation_enabled;
}

inline WindowResult Create(const CreateWindowDx12* info, const Options& options,
                           void** context, IDXGISwapChain4** output,
                           std::optional<xefg_swapchain_result_t>* initialization = nullptr) noexcept {
  if (initialization != nullptr) initialization->reset();
  if (context == nullptr || output == nullptr) return WindowResult::INVALID_INPUT;
  *context = nullptr;
  *output = nullptr;
  if (info == nullptr || info->abi_version != WINDOW_ABI_VERSION || info->queue == nullptr
      || info->factory == nullptr || info->description == nullptr || info->window == nullptr
      || options.paths.admit == nullptr) return WindowResult::INVALID_INPUT;
  try {
    auto owner = std::make_unique<Owner>();
    owner->options = options;
    owner->observer = info->observer;
    owner->observer_context = info->observer_context;
    auto runtime = sdk::Runtime::Load(options.paths);
    if (runtime == nullptr) return WindowResult::FAILED;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory)))) return WindowResult::INVALID_INPUT;
    const auto result = owner->window.Initialize({.runtime = runtime, .queue = info->queue, .factory = factory.Get(), .window = info->window, .description = *info->description, .fullscreen = info->fullscreen, .color_space = info->color_space, .maximum_interpolations = options.maximum_interpolations, .inverted_depth = options.inverted_depth, .motion_in_ndc = options.motion_in_ndc, .motion_contains_jitter = options.motion_contains_jitter, .premultiplied_ui = options.premultiplied_ui, .ui_mode = options.ui_mode, .observe_base = &ObserveBase, .observer_context = owner.get(), .settings = options.settings, .quiesce_xell_gpu = options.quiesce_xell_gpu, .xell_context = options.context, .device_identity = options.device_identity, .device_depth_shader = options.device_depth_shader});
    owner->diagnostics.initialization_result = result;
    if (initialization != nullptr) *initialization = result;
    if (result < 0) return WindowResult::FAILED;
    owner->diagnostics.settings = owner->window.ReadSettings();
    owner->diagnostics.low_latency_enabled = owner->diagnostics.settings.xell_low_latency_configured;
    const auto& properties = owner->window.Properties();
    owner->status.gpu_memory_bytes = properties.tempBufferHeapSize + properties.tempTextureHeapSize + properties.constantBufferSize;
    // The returned application/frontend reference must precede the owner's
    // remaining proxy reference in destruction order.
    *output = owner->window.SwapChain();
    (*output)->AddRef();
    *context = owner.release();
    return WindowResult::READY;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

inline WindowResult Prepare(void* context, const WindowFrameDx12* frame, WindowReceiptDx12* receipt) noexcept {
  if (context == nullptr || frame == nullptr || receipt == nullptr) return WindowResult::INVALID_INPUT;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  if (owner.pending) { *receipt = owner.receipt; return WindowResult::REPEATED; }
  try {
    FrameInputs inputs;
    inputs.motion.texture = frame->motion;
    inputs.depth.texture = frame->depth;
    inputs.ui.texture = frame->ui;
    if (frame->ui == nullptr) {
      inputs.complete_base = {.texture = frame->final_color, .state = frame->color_state};
      inputs.complete_base_known = frame->final_color != nullptr;
    } else {
      inputs.hudless = {.texture = frame->final_color, .state = frame->color_state};
    }
    if (owner.options.resolve != nullptr) owner.options.resolve(frame, owner.window.SwapChain(), &inputs, owner.options.context);
    owner.diagnostics.camera_read = inputs.camera_read;
    ComPtr<ID3D12Resource> proxy_buffer;
    if (!inputs.complete_base_known || inputs.complete_base.texture == nullptr) {
      if (FAILED(owner.window.SwapChain()->GetBuffer(owner.window.SwapChain()->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&proxy_buffer)))) {
        return WindowResult::FAILED;
      }
      // The frontend has already queued its complete B into this buffer.
      // An unproven scene/UI decomposition cannot replace it.
      inputs.complete_base = {.texture = proxy_buffer.Get(), .state = D3D12_RESOURCE_STATE_PRESENT};
    }
    const bool configuration_matches = frame->inverted_depth == owner.options.inverted_depth
        && (frame->ui == nullptr || frame->premultiplied_ui == owner.options.premultiplied_ui);
    owner.diagnostics.input = !frame->enabled ? InputState::BASE_ONLY
        : !inputs.complete_base_known ? InputState::BASE_UNAVAILABLE
        : !configuration_matches ? InputState::INITIALIZATION_MISMATCH
        : !inputs.camera.available ? InputState::CAMERA_UNAVAILABLE
        : inputs.motion.texture == nullptr || inputs.depth.texture == nullptr ? InputState::GUIDES_UNAVAILABLE
        : InputState::TAGGED;
    sdk::Frame native{.base = inputs.complete_base, .motion = inputs.motion, .depth = inputs.depth,
        .hudless = inputs.hudless, .ui = inputs.ui, .producer_fence = frame->producer_fence,
        .producer_value = frame->producer_value, .source_epoch = frame->source_epoch, .source_sequence = frame->source_sequence,
        .color_version = frame->color_version, .present_id = owner.next_present_id,
        .camera_valid = inputs.camera.available, .enabled = frame->enabled && inputs.complete_base_known && configuration_matches,
        .device_depth = {.scale = inputs.depth_map.scale, .bias = inputs.depth_map.bias}};
    std::copy(std::begin(inputs.camera.view), std::end(inputs.camera.view), native.constants.viewMatrix);
    std::copy(std::begin(inputs.camera.projection), std::end(inputs.camera.projection), native.constants.projectionMatrix);
    native.constants.jitterOffsetX = frame->jitter_x;
    native.constants.jitterOffsetY = frame->jitter_y;
    native.constants.motionVectorScaleX = (inputs.motion_scale_x > 0.f ? inputs.motion_scale_x : frame->motion_scale_x);
    native.constants.motionVectorScaleY = (inputs.motion_scale_y > 0.f ? inputs.motion_scale_y : frame->motion_scale_y);
    native.constants.frameRenderTime = frame->frame_time_ms;
    native.constants.resetHistory = (frame->discontinuity || inputs.camera.reset_history ? 1u : 0u);
    sdk::Receipt result;
    const auto prepared = owner.window.Prepare(native, &result);
    owner.receipt = {.backend_sequence = owner.next_sequence};
    TranslateReceipt(owner, result);
    if (result.first_read_fence == nullptr) {
      owner.receipt.result = WindowResult::INVALID_INPUT;
      *receipt = owner.receipt;
      return owner.receipt.result;
    }
    owner.pending = true;
    ++owner.status.prepared_sources;
    owner.status.last_source_epoch = frame->source_epoch;
    owner.status.last_source_sequence = frame->source_sequence;
    if (prepared < 0) {
      owner.diagnostics.input = InputState::SDK_REJECTED;
    } else if (!result.depth_pair_available) {
      owner.diagnostics.input = InputState::DEPTH_PAIR_UNAVAILABLE;
    }
    owner.receipt.result = result.interpolation_enabled ? WindowResult::READY
        : frame->enabled ? WindowResult::WARMING : WindowResult::DISABLED;
    *receipt = owner.receipt;
    return owner.receipt.result;
  } catch (...) {
    *receipt = {};
    return WindowResult::FAILED;
  }
}

inline HRESULT Present(void* context, UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
  if (context == nullptr) return E_INVALIDARG;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  try {
    if ((flags & DXGI_PRESENT_TEST) != 0) return owner.window.Present(sync, flags, nullptr, nullptr);
    if (!owner.pending) {
      ComPtr<ID3D12Resource> base;
      auto* chain = owner.window.SwapChain();
      if (chain == nullptr || FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&base)))) return DXGI_ERROR_INVALID_CALL;
      sdk::Frame frame{.base = {.texture = base.Get(), .state = D3D12_RESOURCE_STATE_PRESENT},
          .present_id = owner.next_present_id, .enabled = false};
      sdk::Receipt native;
      owner.window.Prepare(frame, &native);
      if (native.first_read_fence == nullptr) return E_FAIL;
      owner.receipt = {.result = WindowResult::DISABLED, .backend_sequence = owner.next_sequence};
      owner.diagnostics.input = InputState::BASE_ONLY;
      owner.diagnostics.camera_read = {};
      TranslateReceipt(owner, native);
      owner.pending = true;
    }
    sdk::Receipt native;
    const auto result = owner.window.Present(sync, flags, nullptr, &native);
    TranslateReceipt(owner, native);
    owner.status.last_present_result = result;
    if (result == S_OK) {
      ++owner.status.accepted_app_presents;
      owner.status.backend_sequence = owner.next_sequence++;
      if (++owner.next_present_id == 0) ++owner.next_present_id;
      if (native.present_status_valid) {
        owner.diagnostics.sdk_frames_queued += native.sdk_present.framesPresented;
        if (native.sdk_present.framesPresented > 1) owner.status.generated_dispatches += native.sdk_present.framesPresented - 1;
      }
    }
    owner.pending = result == DXGI_ERROR_WAS_STILL_DRAWING;
    if (receipt != nullptr) *receipt = owner.receipt;
    return result;
  } catch (...) {
    return E_FAIL;
  }
}

inline void Disable(void* context) noexcept {
  if (context == nullptr) return;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  owner.window.Disable();
  owner.status.enabled = false;
}
inline void ObservePresent(void* context, HRESULT result) noexcept {
  if (context == nullptr) return;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  owner.status.last_present_result = result;
}
inline void BeginResize(void* context) noexcept {
  if (context == nullptr) return;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  const auto result = owner.window.BeginResize();
  owner.status.sdk_return_code = static_cast<uint32_t>(result);
  owner.status.enabled = false;
  owner.pending = false;
}
inline WindowResult EndResize(void* context, DXGI_COLOR_SPACE_TYPE color_space) noexcept {
  if (context == nullptr) return WindowResult::INVALID_INPUT;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  const auto result = owner.window.EndResize(color_space);
  owner.status.sdk_return_code = static_cast<uint32_t>(result);
  return result >= 0 ? WindowResult::READY : WindowResult::FAILED;
}
inline void Query(void* context, WindowStatusDx12* status) noexcept {
  if (context == nullptr || status == nullptr) return;
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex);
  *status = owner.status;
  auto* chain = owner.window.SwapChain();
  status->display_statistics_valid = chain != nullptr && SUCCEEDED(chain->GetFrameStatistics(&status->display_statistics));
}
inline sdk::SettingsStatus ApplySettings(void* context, const sdk::Settings& settings) noexcept {
  if (context == nullptr) return {};
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  return owner.window.ApplySettings(settings);
}

inline Diagnostics QueryDiagnostics(void* context) noexcept {
  if (context == nullptr) return {};
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex);
  auto diagnostics = owner.diagnostics;
  diagnostics.settings = owner.window.ReadSettings();
  diagnostics.low_latency_enabled = diagnostics.settings.xell_low_latency_configured;
  return diagnostics;
}
// These delegates are only for genuinely observed application stages. The
// caller holds the owning frontend alive while using its borrowed context.
inline uint32_t NextPresentId(void* context) noexcept {
  if (context == nullptr) return 0;
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex);
  return owner.next_present_id;
}
inline xell_result_t SleepBeforeInput(void* context, uint32_t id) noexcept {
  if (context == nullptr) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex);
  if (id != owner.next_present_id || owner.pending) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
  return owner.window.SleepBeforeInput(id);
}
inline xell_result_t Mark(void* context, uint32_t id, xell_latency_marker_type_t marker) noexcept {
  if (context == nullptr) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
  return static_cast<Owner*>(context)->window.Mark(id, marker);
}
inline bool TryDestroy(void* context) noexcept {
  if (context == nullptr) return true;
  auto* owner = static_cast<Owner*>(context);
  const auto result = owner->window.Close();
  if (result < 0) {
    owner->diagnostics.retirement_result = result;
    if (owner->options.retirement_failure != nullptr) owner->options.retirement_failure(context, result, owner->options.context);
    return false;
  }
  delete owner;
  return true;
}
inline void Destroy(void* context) noexcept {
  // On a real SDK destruction failure the coordinator retains this exact owner
  // via retirement_failure and retries TryDestroy after returning its references.
  TryDestroy(context);
}
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_present
