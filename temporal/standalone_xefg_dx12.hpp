/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <xell/xell_d3d12.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <utility>
#include <vector>

#include "standalone_xefg_camera.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {
namespace camera = standalone_xefg_camera;
using Microsoft::WRL::ComPtr;

// Admission runs before loading (null modules), then again with the exact loaded
// images, before any vendor API. The coordinator excludes these images from its
// external SDK observers, or refuses admission if their ownership cannot be separated.
using AdmitModules = bool (*)(const wchar_t*, const wchar_t*, HMODULE, HMODULE, void*) noexcept;
using ReleaseModules = void (*)(HMODULE, HMODULE, void*) noexcept;

struct RuntimePaths {
  std::filesystem::path frame_generation;
  std::filesystem::path low_latency;
  AdmitModules admit = nullptr;
  ReleaseModules release = nullptr;
  void* context = nullptr;
};

struct Runtime {
  HMODULE frame_generation = nullptr;
  HMODULE low_latency = nullptr;
  ReleaseModules release = nullptr;
  void* owner_context = nullptr;
  xefg_swapchain_version_t fg_version{};
  xell_version_t ll_version{};
#define NR_XEFG_FUNCTION(name) decltype(&name) name = nullptr
  NR_XEFG_FUNCTION(xefgSwapChainD3D12CreateContext);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12GetProperties);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12InitFromSwapChainDesc);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12GetSwapChainPtr);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12GetInitializationParameters);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12TagFrameResource);
  NR_XEFG_FUNCTION(xefgSwapChainTagFrameConstants);
  NR_XEFG_FUNCTION(xefgSwapChainGetVersion);
  NR_XEFG_FUNCTION(xefgSwapChainGetProperties);
  NR_XEFG_FUNCTION(xefgSwapChainGetLastPresentStatus);
  NR_XEFG_FUNCTION(xefgSwapChainSetLatencyReduction);
  NR_XEFG_FUNCTION(xefgSwapChainSetPresentId);
  NR_XEFG_FUNCTION(xefgSwapChainSetEnabled);
  NR_XEFG_FUNCTION(xefgSwapChainSetNumInterpolatedFrames);
  NR_XEFG_FUNCTION(xefgSwapChainSetUiCompositionState);
  NR_XEFG_FUNCTION(xefgSwapChainSetLoggingCallback);
  NR_XEFG_FUNCTION(xefgSwapChainDestroy);
  NR_XEFG_FUNCTION(xellD3D12CreateContext);
  NR_XEFG_FUNCTION(xellGetVersion);
  NR_XEFG_FUNCTION(xellGetSleepMode);
  NR_XEFG_FUNCTION(xellSetSleepMode);
  NR_XEFG_FUNCTION(xellSleep);
  NR_XEFG_FUNCTION(xellAddMarkerData);
  NR_XEFG_FUNCTION(xellDestroyContext);
#undef NR_XEFG_FUNCTION

  Runtime() = default;
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;
  ~Runtime() {
    if (release != nullptr) release(frame_generation, low_latency, owner_context);
    if (frame_generation != nullptr) FreeLibrary(frame_generation);
    if (low_latency != nullptr) FreeLibrary(low_latency);
  }

  static std::shared_ptr<Runtime> Load(const RuntimePaths& paths) {
    if (!paths.frame_generation.is_absolute() || !paths.low_latency.is_absolute()) return {};
    const auto fg_path = paths.frame_generation.lexically_normal().make_preferred();
    const auto ll_path = paths.low_latency.lexically_normal().make_preferred();
    if (paths.admit != nullptr
        && !paths.admit(fg_path.c_str(), ll_path.c_str(), nullptr, nullptr, paths.context)) return {};
    auto runtime = std::make_shared<Runtime>();
    runtime->release = paths.release;
    runtime->owner_context = paths.context;
    runtime->low_latency = LoadLibraryExW(ll_path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    runtime->frame_generation = LoadLibraryExW(fg_path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (runtime->low_latency == nullptr || runtime->frame_generation == nullptr) return {};
    if (paths.admit != nullptr
        && !paths.admit(fg_path.c_str(), ll_path.c_str(),
                       runtime->frame_generation, runtime->low_latency, paths.context)) return {};
#define NR_XEFG_BIND(name, module) \
    runtime->name = reinterpret_cast<decltype(runtime->name)>(GetProcAddress(runtime->module, #name)); \
    if (runtime->name == nullptr) return {}
    NR_XEFG_BIND(xefgSwapChainD3D12CreateContext, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12GetProperties, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12InitFromSwapChainDesc, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12GetSwapChainPtr, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12GetInitializationParameters, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12TagFrameResource, frame_generation);
    NR_XEFG_BIND(xefgSwapChainTagFrameConstants, frame_generation);
    NR_XEFG_BIND(xefgSwapChainGetVersion, frame_generation);
    NR_XEFG_BIND(xefgSwapChainGetProperties, frame_generation);
    NR_XEFG_BIND(xefgSwapChainGetLastPresentStatus, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetLatencyReduction, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetPresentId, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetEnabled, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetNumInterpolatedFrames, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetUiCompositionState, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetLoggingCallback, frame_generation);
    NR_XEFG_BIND(xefgSwapChainDestroy, frame_generation);
    NR_XEFG_BIND(xellD3D12CreateContext, low_latency);
    NR_XEFG_BIND(xellGetVersion, low_latency);
    NR_XEFG_BIND(xellGetSleepMode, low_latency);
    NR_XEFG_BIND(xellSetSleepMode, low_latency);
    NR_XEFG_BIND(xellSleep, low_latency);
    NR_XEFG_BIND(xellAddMarkerData, low_latency);
    NR_XEFG_BIND(xellDestroyContext, low_latency);
#undef NR_XEFG_BIND
    if (runtime->xefgSwapChainGetVersion(&runtime->fg_version) < 0
        || runtime->xellGetVersion(&runtime->ll_version) != XELL_RESULT_SUCCESS) return {};
    return runtime;
  }
};

struct Settings {
  uint32_t interpolations = 1;
  uint32_t xell_minimum_interval_us = 0;
};

enum class SettingState : uint8_t {
  NOT_APPLIED,
  APPLIED,
  WAITING,
  UNSUPPORTED,
  SDK_REJECTED,
  RECREATE_REQUIRED,
};

struct SettingsStatus {
  Settings requested;
  uint32_t device_max_interpolations = 0;
  uint32_t initialized_max_interpolations = 0;
  uint32_t applied_interpolations = 0;  // Last accepted SDK selection.
  SettingState interpolation_state = SettingState::NOT_APPLIED;
  xefg_swapchain_result_t interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
  bool interpolation_requires_recreate = false;
  bool last_sdk_count_valid = false;
  uint32_t last_sdk_interpolations = 0;  // Frames sent to DXGI, not display events.
  uint32_t last_sdk_present_id = 0;
  bool xell_mode_valid = false;
  bool xell_low_latency_configured = false;
  uint32_t xell_minimum_interval_us = 0;
  uint64_t xell_pre_input_sleeps = 0;
  bool xell_limiter_available = false;
  SettingState xell_state = SettingState::NOT_APPLIED;
  xell_result_t xell_result = XELL_RESULT_ERROR_UNINITIALIZED;
};

// On success all participating queues must remain idle through ApplySettings.
// Called under the window lock; the callback must not reenter the owner.
using QuiesceXeLLGpu = bool (*)(void*) noexcept;
using DeviceIdentity = const void* (*)(IUnknown*) noexcept;

inline const void* CanonicalDeviceIdentity(IUnknown* device, DeviceIdentity identify = nullptr) noexcept {
  if (device == nullptr) return nullptr;
  if (identify != nullptr) return identify(device);
  ComPtr<IUnknown> identity;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&identity)))) return nullptr;
  // The caller keeps the owning device alive while comparing the identity.
  return identity.Get();
}

using ObserveBase = void (*)(ID3D12GraphicsCommandList*, ID3D12Resource*, D3D12_RESOURCE_STATES,
                             uint64_t, uint64_t, uint64_t, void*) noexcept;
struct CreateInfo {
  std::shared_ptr<Runtime> runtime;
  ID3D12CommandQueue* queue = nullptr;
  IDXGIFactory2* factory = nullptr;
  HWND window = nullptr;
  DXGI_SWAP_CHAIN_DESC1 description{};
  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen = nullptr;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint32_t maximum_interpolations = 1;
  bool inverted_depth = false;
  bool motion_in_ndc = false;
  bool motion_contains_jitter = false;
  bool premultiplied_ui = true;
  xefg_swapchain_ui_mode_t ui_mode = XEFG_SWAPCHAIN_UI_MODE_NONE;
  xefg_swapchain_app_log_callback_t logger = nullptr;
  void* logger_context = nullptr;
  ObserveBase observe_base = nullptr;
  void* observer_context = nullptr;
  Settings settings;
  QuiesceXeLLGpu quiesce_xell_gpu = nullptr;
  void* xell_context = nullptr;
  DeviceIdentity device_identity = nullptr;
  std::span<const std::byte> device_depth_shader;
};

struct Resource {
  ID3D12Resource* texture = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  xefg_swapchain_2d_t offset{};
  xefg_swapchain_2d_t extent{};
};

inline xefg_swapchain_2d_t Extent(const Resource& resource) {
  if (resource.texture == nullptr) return {};
  const auto desc = resource.texture->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
      || desc.SampleDesc.Count != 1 || desc.Width > UINT32_MAX
      || resource.offset.x >= desc.Width || resource.offset.y >= desc.Height) return {};
  const xefg_swapchain_2d_t available{static_cast<uint32_t>(desc.Width) - resource.offset.x,
                                    desc.Height - resource.offset.y};
  if (resource.extent.x == 0 && resource.extent.y == 0) return available;
  if (resource.extent.x == 0 || resource.extent.y == 0
      || resource.extent.x > available.x || resource.extent.y > available.y) return {};
  return resource.extent;
}

struct Frame {
  Resource base;
  Resource motion;
  Resource depth;
  Resource hudless;
  Resource ui;
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  uint32_t present_id = 0;
  xefg_swapchain_frame_constant_data_t constants{};
  // Matrices must describe this frame's actual or explicitly reconstructed
  // camera. The backend does not substitute sample/identity matrices for a game.
  bool camera_valid = false;
  bool enabled = true;
  camera::DeviceDepthMap device_depth;
};

struct Receipt {
  uint32_t present_id = 0;
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  ID3D12Fence* first_read_fence = nullptr;  // Borrowed from this live Window.
  uint64_t first_read_value = 0;
  bool color_read_submitted = false;
  bool resources_tagged = false;
  bool depth_pair_available = true;
  bool interpolation_enabled = false;
  bool present_status_valid = false;
  xefg_swapchain_present_status_t sdk_present{};  // SDK submissions, not physical display.
  xefg_swapchain_result_t sdk_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  HRESULT present_result = E_PENDING;

  bool GeneratedOutputWasQueued() const {
    return present_result == S_OK && interpolation_enabled && resources_tagged
           && present_status_valid && sdk_present.framesPresented > 1;
  }
};

class SettingsControl {
 public:
  SettingsStatus status;

  void SetBounds(uint32_t device_max, uint32_t initialized_max) {
    status.device_max_interpolations = device_max;
    status.initialized_max_interpolations = initialized_max;
    // The SDK starts with the initialized maximum. No current-count getter
    // exists; later changes are tracked by the setter and actual present status.
    status.applied_interpolations = initialized_max;
  }

  void ApplyInterpolation(const Runtime& runtime, xefg_swapchain_handle_t context, uint32_t count,
                          bool between_frames) {
    const bool same_request = status.requested.interpolations == count;
    status.requested.interpolations = count;
    if (status.interpolation_requires_recreate) return;
    if (count == 0 || count > status.device_max_interpolations) {
      status.interpolation_state = SettingState::UNSUPPORTED;
      status.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    } else if (count > status.initialized_max_interpolations) {
      status.interpolation_state = SettingState::RECREATE_REQUIRED;
      status.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    } else if (count == status.applied_interpolations) {
      status.interpolation_state = SettingState::APPLIED;
      status.interpolation_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
    } else if (!same_request || status.interpolation_state != SettingState::SDK_REJECTED) {
      if (!between_frames) {
        status.interpolation_state = SettingState::WAITING;
        status.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
        return;
      }
      const auto result = runtime.xefgSwapChainSetNumInterpolatedFrames(context, count);
      status.interpolation_result = result;
      if (result >= 0) {
        status.applied_interpolations = count;
        status.interpolation_state = SettingState::APPLIED;
        ClearPresent();
      } else if (result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT) {
        status.interpolation_state = SettingState::SDK_REJECTED;
      } else {
        // The SDK disables interpolation on non-argument setter errors and
        // requires a new proxy. Do not re-enable that context from Prepare.
        status.interpolation_requires_recreate = true;
        status.interpolation_state = SettingState::RECREATE_REQUIRED;
        ClearPresent();
      }
    }
  }

  void ReadPresent(const Receipt& receipt) {
    ClearPresent();
    if (receipt.present_result != S_OK || !receipt.present_status_valid || receipt.sdk_present.framesPresented == 0) {
      return;
    }
    status.last_sdk_count_valid = true;
    status.last_sdk_interpolations = receipt.sdk_present.framesPresented - 1;
    status.last_sdk_present_id = receipt.present_id;
  }

  void ClearPresent() {
    status.last_sdk_count_valid = false;
    status.last_sdk_interpolations = 0;
    status.last_sdk_present_id = 0;
  }

  static xell_sleep_params_t XeLLModeRequest(uint32_t minimum_interval_us) {
    // XeFG requires latency reduction. The 1.3.2 header explicitly marks
    // Boost unsupported. Zero interval leaves frame limiting off.
    return {.minimumIntervalUs = minimum_interval_us, .bLowLatencyMode = 1};
  }

  bool SetXeLLMode(const Runtime& runtime, xell_context_handle_t context, uint32_t minimum_interval_us) {
    const auto request = XeLLModeRequest(minimum_interval_us);
    const auto result = runtime.xellSetSleepMode(context, &request);
    return ReadXeLLMode(runtime, context, minimum_interval_us, result);
  }

  bool ReadXeLLMode(const Runtime& runtime, xell_context_handle_t context, uint32_t expected_interval_us,
                    xell_result_t set_result) {
    xell_sleep_params_t actual{};
    const auto read_result = runtime.xellGetSleepMode(context, &actual);
    status.xell_result = (set_result == XELL_RESULT_SUCCESS ? read_result : set_result);
    status.xell_mode_valid = read_result == XELL_RESULT_SUCCESS;
    status.xell_low_latency_configured = status.xell_mode_valid && actual.bLowLatencyMode != 0;
    status.xell_minimum_interval_us = (status.xell_mode_valid ? actual.minimumIntervalUs : 0);
    const bool applied = status.xell_result == XELL_RESULT_SUCCESS && status.xell_low_latency_configured
                         && status.xell_minimum_interval_us == expected_interval_us;
    status.xell_state = (applied ? SettingState::APPLIED : SettingState::SDK_REJECTED);
    return applied;
  }

  void RecordInputSleep(QuiesceXeLLGpu quiesce, xell_result_t result) {
    if (result == XELL_RESULT_SUCCESS) {
      ++status.xell_pre_input_sleeps;
    }
    status.xell_limiter_available = quiesce != nullptr && status.xell_pre_input_sleeps != 0;
  }

  void ApplyXeLL(const Runtime& runtime, xell_context_handle_t context, uint32_t minimum_interval_us,
                 bool between_frames, QuiesceXeLLGpu quiesce, void* quiesce_context) {
    const bool same_request = status.requested.xell_minimum_interval_us == minimum_interval_us;
    status.requested.xell_minimum_interval_us = minimum_interval_us;
    if (same_request && (status.xell_state == SettingState::SDK_REJECTED || status.xell_state == SettingState::RECREATE_REQUIRED)) return;
    if (status.xell_mode_valid && status.xell_low_latency_configured
        && minimum_interval_us == status.xell_minimum_interval_us) {
      status.xell_state = SettingState::APPLIED;
      status.xell_result = XELL_RESULT_SUCCESS;
    } else if (quiesce == nullptr) {
      status.xell_state = SettingState::UNSUPPORTED;
    } else if (!between_frames || !status.xell_limiter_available) {
      status.xell_state = SettingState::WAITING;
    } else if (!quiesce(quiesce_context)) {
      // Avoid either setting the mode with work in flight or attempting a
      // GPU drain repeatedly from the render loop for the same selection.
      status.xell_state = SettingState::RECREATE_REQUIRED;
    } else {
      SetXeLLMode(runtime, context, minimum_interval_us);
    }
  }

  bool InterpolationUsable() const {
    return !status.interpolation_requires_recreate && status.xell_low_latency_configured;
  }
};

struct Slot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  std::vector<ComPtr<ID3D12Resource>> inputs;
  ComPtr<ID3D12Resource> calibrated_depth;
  camera::D3D12DeviceDepth::Slot depth_descriptors;
  D3D12_RESOURCE_STATES depth_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  uint64_t fence_value = 0;
};

inline void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  if (before == after) return;
  D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
  barrier.Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                        .StateBefore = before, .StateAfter = after};
  commands->ResourceBarrier(1, &barrier);
}

class Window {
 public:
  Window() = default;
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  ~Window() { Close(); }

  xefg_swapchain_result_t Initialize(const CreateInfo& info) {
    std::unique_lock lock(mutex_);
    if (context_ != nullptr || info.runtime == nullptr || info.queue == nullptr
        || info.factory == nullptr || info.window == nullptr || info.description.BufferCount == 0) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    }
    runtime_ = info.runtime;
    observe_base_ = info.observe_base;
    observer_context_ = info.observer_context;
    quiesce_xell_gpu_ = info.quiesce_xell_gpu;
    xell_context_ = info.xell_context;
    settings_ = {};
    queue_ = info.queue;
    if (FAILED(queue_->GetDevice(IID_PPV_ARGS(&device_)))) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    device_identity_ = info.device_identity;
    queue_device_identity_ = CanonicalDeviceIdentity(device_.Get(), device_identity_);
    if (queue_device_identity_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    if (!info.device_depth_shader.empty()) {
      depth_rebase_available_ = depth_rebase_.Initialize(device_.Get(), info.device_depth_shader);
    }
    if (queue_->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    if (runtime_->xellD3D12CreateContext(device_.Get(), &latency_) != XELL_RESULT_SUCCESS) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED;
    }
    const auto sleep_mode = SettingsControl::XeLLModeRequest(0);
    const auto sleep_result = runtime_->xellSetSleepMode(latency_, &sleep_mode);
    if (sleep_result != XELL_RESULT_SUCCESS) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED;
    }
    auto result = runtime_->xefgSwapChainD3D12CreateContext(device_.Get(), &context_);
    if (result < 0) return result;
    if (info.logger != nullptr) {
      runtime_->xefgSwapChainSetLoggingCallback(context_, XEFG_SWAPCHAIN_LOGGING_LEVEL_DEBUG,
                                               info.logger, info.logger_context);
    }
    result = runtime_->xefgSwapChainSetLatencyReduction(context_, latency_);
    if (result < 0) return result;
    result = runtime_->xefgSwapChainGetProperties(context_, &properties_);
    if (result < 0) return result;
    const auto device_max_interpolations = properties_.maxSupportedInterpolations;
    uint32_t flags = 0;
    if (info.inverted_depth) flags |= XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;
    if (info.motion_in_ndc) flags |= XEFG_SWAPCHAIN_INIT_FLAG_USE_NDC_VELOCITY;
    if (info.motion_contains_jitter) flags |= XEFG_SWAPCHAIN_INIT_FLAG_JITTERED_MV;
    if (!info.premultiplied_ui) flags |= XEFG_SWAPCHAIN_INIT_FLAG_UITEXTURE_NOT_PREMUL_ALPHA;
    initialization_ = {.initFlags = flags,
                       .maxInterpolatedFrames = (info.maximum_interpolations == 0
                           ? properties_.maxSupportedInterpolations : info.maximum_interpolations),
                       .uiMode = info.ui_mode};
    if (initialization_.maxInterpolatedFrames == 0
        || initialization_.maxInterpolatedFrames > properties_.maxSupportedInterpolations) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    }
    RECT client{};
    if ((info.description.Width == 0 || info.description.Height == 0) && !GetClientRect(info.window, &client)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    }
    const auto width = info.description.Width != 0 ? info.description.Width : static_cast<UINT>(std::max<LONG>(0, client.right - client.left));
    const auto height = info.description.Height != 0 ? info.description.Height : static_cast<UINT>(std::max<LONG>(0, client.bottom - client.top));
    result = runtime_->xefgSwapChainD3D12GetProperties(context_, &initialization_, width,
        height, info.description.Format, &properties_);
    if (result < 0) return result;
    result = runtime_->xefgSwapChainD3D12InitFromSwapChainDesc(context_, info.window, &info.description,
        info.fullscreen, queue_.Get(), info.factory, &initialization_);
    if (result < 0) return result;
    result = runtime_->xefgSwapChainD3D12GetSwapChainPtr(context_, IID_PPV_ARGS(&swapchain_));
    if (result < 0) return result;
    result = runtime_->xefgSwapChainD3D12GetInitializationParameters(context_, &initialization_);
    if (result < 0) return result;
    result = runtime_->xefgSwapChainGetProperties(context_, &properties_);
    if (result < 0) return result;
    UINT color_support = 0;
    if (FAILED(swapchain_->CheckColorSpaceSupport(info.color_space, &color_support))
        || (color_support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0
        || FAILED(swapchain_->SetColorSpace1(info.color_space))) return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    if (!CreateSlots(info.description.BufferCount)) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    if (!settings_.ReadXeLLMode(*runtime_, latency_, 0, sleep_result)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED;
    }
    result = runtime_->xefgSwapChainSetEnabled(context_, 0);
    if (result < 0) return result;
    settings_.SetBounds(device_max_interpolations, initialization_.maxInterpolatedFrames);
    const auto usable_max = std::min(device_max_interpolations, initialization_.maxInterpolatedFrames);
    if (usable_max == 0) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    const auto count = info.settings.interpolations;
    if (count == 0 || count > usable_max) {
      // A saved setting from another device must not change today's default.
      settings_.ApplyInterpolation(*runtime_, context_, 1, true);
      if (settings_.status.interpolation_result < 0) return settings_.status.interpolation_result;
    }
    ApplySettingsLocked(info.settings);
    if (settings_.status.interpolation_state == SettingState::SDK_REJECTED || settings_.status.interpolation_requires_recreate) {
      return settings_.status.interpolation_result;
    }
    return result;
  }

  // Borrow only. The application/frontend must release its own acquired proxy
  // references and backbuffers before Close, as required by the Intel context.
  IDXGISwapChain4* SwapChain() const { return swapchain_.Get(); }
  xefg_swapchain_handle_t Context() const { return context_; }
  xell_context_handle_t LatencyContext() const { return latency_; }
  const xefg_swapchain_properties_t& Properties() const { return properties_; }

  xell_result_t SleepBeforeInput(uint32_t present_id) {
    std::unique_lock lock(mutex_);
    if (latency_ == nullptr) return XELL_RESULT_ERROR_UNINITIALIZED;
    const auto result = runtime_->xellSleep(latency_, present_id);
    settings_.RecordInputSleep(quiesce_xell_gpu_, result);
    return result;
  }

  xell_result_t Mark(uint32_t present_id, xell_latency_marker_type_t marker) {
    std::unique_lock lock(mutex_);
    if (latency_ == nullptr) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
    return runtime_->xellAddMarkerData(latency_, present_id, marker);
  }

  xefg_swapchain_result_t SetInterpolationCount(uint32_t count) {
    std::unique_lock lock(mutex_);
    if (context_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    ApplySettingsLocked({.interpolations = count,
                         .xell_minimum_interval_us = settings_.status.requested.xell_minimum_interval_us});
    return settings_.status.interpolation_result;
  }

  SettingsStatus ApplySettings(const Settings& requested) {
    std::unique_lock lock(mutex_);
    if (context_ != nullptr && latency_ != nullptr) {
      ApplySettingsLocked(requested);
    }
    return settings_.status;
  }

  SettingsStatus ReadSettings() const {
    std::shared_lock lock(mutex_);
    return settings_.status;
  }

  xefg_swapchain_result_t Prepare(const Frame& frame, Receipt* receipt) {
    std::unique_lock lock(mutex_);
    if (context_ == nullptr || swapchain_ == nullptr || frame.base.texture == nullptr
        || prepared_ || resizing_) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    current_ = {.present_id = frame.present_id, .source_epoch = frame.source_epoch,
                .source_sequence = frame.source_sequence, .color_version = frame.color_version};
    const UINT index = swapchain_->GetCurrentBackBufferIndex();
    if (index >= slots_.size()) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    auto& slot = slots_[index];
    if (!Wait(slot.fence_value)) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    slot.inputs.clear();
    if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    ComPtr<ID3D12Resource> target;
    if (FAILED(swapchain_->GetBuffer(index, IID_PPV_ARGS(&target)))) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    const auto source_desc = frame.base.texture->GetDesc();
    const auto target_desc = target->GetDesc();
    const auto base_extent = Extent(frame.base);
    if (base_extent.x == 0 || base_extent.y == 0 || !SameDevice(frame.base.texture)
        || source_desc.Width != target_desc.Width || source_desc.Height != target_desc.Height
        || source_desc.Format != target_desc.Format || source_desc.SampleDesc.Count != 1) {
      slot.commands->Close();
      return XEFG_SWAPCHAIN_RESULT_ERROR_INCORRECT_OUTPUT_RESOURCES;
    }
    if (frame.producer_fence != nullptr && frame.producer_value != 0
        && FAILED(queue_->Wait(frame.producer_fence, frame.producer_value))) {
      slot.commands->Close();
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    slot.inputs.emplace_back(frame.base.texture);
    if (frame.base.texture != target.Get()) {
      Transition(slot.commands.Get(), frame.base.texture, frame.base.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      Transition(slot.commands.Get(), target.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      slot.commands->CopyResource(target.Get(), frame.base.texture);
      Transition(slot.commands.Get(), target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
      Transition(slot.commands.Get(), frame.base.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, frame.base.state);
    } else {
      Transition(slot.commands.Get(), target.Get(), frame.base.state, D3D12_RESOURCE_STATE_PRESENT);
    }
    bool finite_constants = true;
    for (float value : frame.constants.viewMatrix) finite_constants &= std::isfinite(value);
    for (float value : frame.constants.projectionMatrix) finite_constants &= std::isfinite(value);
    finite_constants &= std::isfinite(frame.constants.jitterOffsetX)
        && std::isfinite(frame.constants.jitterOffsetY) && std::isfinite(frame.constants.motionVectorScaleX)
        && std::isfinite(frame.constants.motionVectorScaleY) && std::isfinite(frame.constants.frameRenderTime)
        && frame.constants.frameRenderTime >= 0;
    const auto motion_extent = Extent(frame.motion);
    const auto depth_extent = Extent(frame.depth);
    const auto optional_valid = [&](const Resource& resource) {
      if (resource.texture == nullptr) return true;
      const auto extent = Extent(resource);
      return SameDevice(resource.texture) && extent.x == base_extent.x && extent.y == base_extent.y
          && resource.texture->GetDesc().Format == source_desc.Format;
    };
    bool interpolate = frame.enabled && settings_.InterpolationUsable() && frame.camera_valid && finite_constants
        && motion_extent.x != 0 && motion_extent.y != 0
        && motion_extent.x == depth_extent.x && motion_extent.y == depth_extent.y
        && SameDevice(frame.motion.texture) && SameDevice(frame.depth.texture)
        && optional_valid(frame.hudless) && optional_valid(frame.ui);
    Resource sdk_depth = frame.depth;
    if (interpolate && frame.device_depth.Needed()) {
      const auto source_depth = frame.depth.texture->GetDesc();
      bool rebased = false;
      if (depth_rebase_available_ && source_depth.Format == DXGI_FORMAT_R16_FLOAT) {
        const auto allocation = (slot.calibrated_depth != nullptr ? slot.calibrated_depth->GetDesc() : D3D12_RESOURCE_DESC{});
        if (source_depth.Width != allocation.Width || source_depth.Height != allocation.Height) {
          slot.calibrated_depth.Reset();
          slot.depth_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
          const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
          auto desc = source_depth;
          desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
          device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, slot.depth_state,
                                           nullptr, IID_PPV_ARGS(&slot.calibrated_depth));
        }
        if (slot.calibrated_depth != nullptr) {
          slot.inputs.emplace_back(frame.depth.texture);
          auto* const commands = slot.commands.Get();
          Transition(commands, frame.depth.texture, frame.depth.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          Transition(commands, slot.calibrated_depth.Get(), slot.depth_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          rebased = depth_rebase_.RecordRebase(commands, {.resource = frame.depth.texture, .format = source_depth.Format},
              {.x = frame.depth.offset.x, .y = frame.depth.offset.y, .width = depth_extent.x, .height = depth_extent.y},
              frame.device_depth, slot.calibrated_depth.Get(), &slot.depth_descriptors);
          Transition(commands, frame.depth.texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, frame.depth.state);
          slot.depth_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
          if (rebased) {
            slot.depth_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            Transition(commands, slot.calibrated_depth.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, slot.depth_state);
            sdk_depth.texture = slot.calibrated_depth.Get();
            sdk_depth.state = slot.depth_state;
          }
        }
      }
      current_.depth_pair_available = rebased;
      interpolate = rebased;
    }
    if (!interpolate) reset_history_ = true;
    auto result = runtime_->xefgSwapChainSetEnabled(context_, interpolate ? 1u : 0u);
    if (result >= 0 && interpolate) {
      const auto tag = [&](const Resource& resource, xefg_swapchain_resource_type_t type) {
        if (resource.texture == nullptr) return XEFG_SWAPCHAIN_RESULT_SUCCESS;
        const xefg_swapchain_d3d12_resource_data_t data{
            .type = type, .validity = XEFG_SWAPCHAIN_RV_ONLY_NOW, .resourceBase = resource.offset,
            .resourceSize = Extent(resource),
            .pResource = resource.texture, .incomingState = resource.state};
        slot.inputs.emplace_back(resource.texture);
        return runtime_->xefgSwapChainD3D12TagFrameResource(context_, slot.commands.Get(), frame.present_id, &data);
      };
      // BACKBUFFER tagging describes the interpolation rectangle; the SDK
      // ignores its other resource fields and reads the current proxy buffer.
      const xefg_swapchain_d3d12_resource_data_t backbuffer{
          .type = XEFG_SWAPCHAIN_RES_BACKBUFFER, .resourceBase = frame.base.offset, .resourceSize = base_extent};
      result = runtime_->xefgSwapChainD3D12TagFrameResource(context_, slot.commands.Get(), frame.present_id, &backbuffer);
      if (result >= 0) result = tag(frame.motion, XEFG_SWAPCHAIN_RES_MOTION_VECTOR);
      if (result >= 0) result = tag(sdk_depth, XEFG_SWAPCHAIN_RES_DEPTH);
      if (result >= 0) result = tag(frame.hudless, XEFG_SWAPCHAIN_RES_HUDLESS_COLOR);
      if (result >= 0) result = tag(frame.ui, XEFG_SWAPCHAIN_RES_UI);
      auto constants = frame.constants;
      if (reset_history_) constants.resetHistory = 1;
      if (result >= 0) result = runtime_->xefgSwapChainTagFrameConstants(context_, frame.present_id, &constants);
      if (result >= 0) {
        result = runtime_->xefgSwapChainSetUiCompositionState(context_, frame.ui.texture != nullptr || frame.hudless.texture != nullptr
            ? XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED : XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED);
      }
      current_.resources_tagged = result >= 0;
    }
    // A rejected interpolation retains the legitimate complete base frame.
    if (result < 0) runtime_->xefgSwapChainSetEnabled(context_, 0);
    current_.sdk_result = result;
    current_.interpolation_enabled = interpolate && result >= 0;
    if (observe_base_ != nullptr) {
      observe_base_(slot.commands.Get(), target.Get(), D3D12_RESOURCE_STATE_PRESENT,
                    frame.source_epoch, frame.source_sequence, frame.color_version, observer_context_);
    }
    if (FAILED(slot.commands->Close())) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    ID3D12CommandList* lists[]{slot.commands.Get()};
    queue_->ExecuteCommandLists(1, lists);
    slot.fence_value = ++submitted_;
    if (FAILED(queue_->Signal(fence_.Get(), slot.fence_value))) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    current_.first_read_fence = fence_.Get();
    current_.first_read_value = slot.fence_value;
    current_.color_read_submitted = frame.base.texture != target.Get();
    const auto present_id_result = runtime_->xefgSwapChainSetPresentId(context_, frame.present_id);
    if (present_id_result < 0) {
      runtime_->xefgSwapChainSetEnabled(context_, 0);
      current_.interpolation_enabled = false;
      current_.sdk_result = present_id_result;
    }
    prepared_ = true;
    if (receipt != nullptr) *receipt = current_;
    return current_.sdk_result;
  }

  HRESULT Present(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, Receipt* receipt) {
    std::unique_lock lock(mutex_);
    if (swapchain_ == nullptr) return DXGI_ERROR_INVALID_CALL;
    if ((flags & DXGI_PRESENT_TEST) != 0) {
      return (parameters == nullptr ? swapchain_->Present(interval, flags)
                                    : swapchain_->Present1(interval, flags, parameters));
    }
    if (!prepared_) return DXGI_ERROR_INVALID_CALL;
    runtime_->xellAddMarkerData(latency_, current_.present_id, XELL_PRESENT_START);
    current_.present_result = (parameters == nullptr ? swapchain_->Present(interval, flags)
                                                     : swapchain_->Present1(interval, flags, parameters));
    runtime_->xellAddMarkerData(latency_, current_.present_id, XELL_PRESENT_END);
    if (current_.present_result == S_OK) {
      current_.present_status_valid = runtime_->xefgSwapChainGetLastPresentStatus(context_, &current_.sdk_present) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
    }
    // The DX11 frontend already queued its closed B into this exact proxy
    // buffer. A second color copy is not required to prove its submission.
    if (current_.GeneratedOutputWasQueued()) {
      current_.color_read_submitted = true;
    }
    settings_.ReadPresent(current_);
    if (current_.present_result == S_OK && current_.resources_tagged) reset_history_ = false;
    if (current_.present_result != S_OK) reset_history_ = true;
    prepared_ = current_.present_result == DXGI_ERROR_WAS_STILL_DRAWING;
    if (receipt != nullptr) *receipt = current_;
    return current_.present_result;
  }

  // Call before the frontend releases its backbuffers and invokes the SDK
  // proxy's ResizeBuffers/ResizeBuffers1; EndResize also handles a failed resize.
  xefg_swapchain_result_t BeginResize() {
    std::unique_lock lock(mutex_);
    if (context_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    resizing_ = true;
    prepared_ = false;
    reset_history_ = true;
    settings_.ClearPresent();
    const auto result = runtime_->xefgSwapChainSetEnabled(context_, 0);
    if (fence_ != nullptr && !Wait(submitted_)) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    slots_.clear();
    return result;
  }

  xefg_swapchain_result_t EndResize(DXGI_COLOR_SPACE_TYPE color_space) {
    std::unique_lock lock(mutex_);
    if (swapchain_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    DXGI_SWAP_CHAIN_DESC1 description{};
    UINT support = 0;
    if (FAILED(swapchain_->GetDesc1(&description))
        || FAILED(swapchain_->CheckColorSpaceSupport(color_space, &support))
        || (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0
        || FAILED(swapchain_->SetColorSpace1(color_space))) return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    if (!CreateSlots(description.BufferCount)) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    const auto result = runtime_->xefgSwapChainD3D12GetProperties(context_, nullptr, 0, 0, DXGI_FORMAT_UNKNOWN, &properties_);
    if (result >= 0) resizing_ = false;
    return result;
  }

  xefg_swapchain_result_t Disable() {
    std::unique_lock lock(mutex_);
    if (context_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    reset_history_ = true;
    settings_.ClearPresent();
    return runtime_->xefgSwapChainSetEnabled(context_, 0);
  }

  // All application/frontend proxy references must already be released. Intel
  // destroys the context even when it reports outstanding proxy references.
  // In that case retain XeLL/modules and call Close again only after those
  // references have been returned; never call the destroyed FG context again.
  xefg_swapchain_result_t Close() {
    std::unique_lock lock(mutex_);
    if (queue_ != nullptr && fence_ != nullptr && submitted_ != 0 && !Wait(submitted_)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    swapchain_.Reset();
    if (context_ != nullptr) {
      runtime_->xefgSwapChainSetEnabled(context_, 0);
      const auto result = runtime_->xefgSwapChainDestroy(context_);
      if (result == XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE) {
        context_ = nullptr;
        return result;
      }
      if (result < 0) return result;
      context_ = nullptr;
    }
    if (latency_ != nullptr) {
      const auto result = runtime_->xellDestroyContext(latency_);
      if (result != XELL_RESULT_SUCCESS) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
      latency_ = nullptr;
    }
    slots_.clear();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    queue_device_identity_ = nullptr;
    device_identity_ = nullptr;
    if (event_ != nullptr) CloseHandle(event_);
    event_ = nullptr;
    prepared_ = false;
    runtime_.reset();
    return XEFG_SWAPCHAIN_RESULT_SUCCESS;
  }

 private:
  void ApplySettingsLocked(const Settings& requested) {
    const auto applied = settings_.status.applied_interpolations;
    const bool between_frames = !prepared_ && !resizing_;
    settings_.ApplyInterpolation(*runtime_, context_, requested.interpolations, between_frames);
    settings_.ApplyXeLL(*runtime_, latency_, requested.xell_minimum_interval_us, between_frames,
                        quiesce_xell_gpu_, xell_context_);
    if (settings_.status.applied_interpolations != applied) {
      reset_history_ = true;
    }
  }

  bool SameDevice(ID3D12Resource* resource) const {
    if (resource == nullptr) return false;
    ComPtr<ID3D12Device> device;
    return SUCCEEDED(resource->GetDevice(IID_PPV_ARGS(&device))) && queue_device_identity_ != nullptr
           && CanonicalDeviceIdentity(device.Get(), device_identity_) == queue_device_identity_;
  }

  bool CreateSlots(UINT count) {
    if (count == 0) return false;
    slots_.clear();
    slots_.resize(count);
    for (auto& slot : slots_) {
      if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                              IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close())) return false;
    }
    return true;
  }

  bool Wait(uint64_t value) {
    if (value == 0 || fence_->GetCompletedValue() >= value) return true;
    return SUCCEEDED(fence_->SetEventOnCompletion(value, event_))
        && WaitForSingleObject(event_, INFINITE) == WAIT_OBJECT_0;
  }

  mutable std::shared_mutex mutex_;
  std::shared_ptr<Runtime> runtime_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<IDXGISwapChain4> swapchain_;
  ComPtr<ID3D12Fence> fence_;
  HANDLE event_ = nullptr;
  xefg_swapchain_handle_t context_ = nullptr;
  xell_context_handle_t latency_ = nullptr;
  xefg_swapchain_properties_t properties_{};
  xefg_swapchain_d3d12_init_params_t initialization_{};
  std::vector<Slot> slots_;
  uint64_t submitted_ = 0;
  bool prepared_ = false;
  bool resizing_ = false;
  bool reset_history_ = true;
  Receipt current_;
  SettingsControl settings_;
  camera::D3D12DeviceDepth depth_rebase_;
  bool depth_rebase_available_ = false;
  DeviceIdentity device_identity_ = nullptr;
  const void* queue_device_identity_ = nullptr;
  QuiesceXeLLGpu quiesce_xell_gpu_ = nullptr;
  void* xell_context_ = nullptr;
  ObserveBase observe_base_ = nullptr;
  void* observer_context_ = nullptr;
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
