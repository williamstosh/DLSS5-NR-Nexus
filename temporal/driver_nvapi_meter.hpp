/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "driver_nvapi_input.hpp"

namespace renodx::addons::dlss5::temporal_backend::nvidia_flip_meter {

class DriverMeter {
 public:
  struct Target {
    LUID adapter{};
    UINT source = 0;

    bool operator==(const Target& other) const noexcept {
      return adapter.LowPart == other.adapter.LowPart && adapter.HighPart == other.adapter.HighPart
          && source == other.source;
    }
  };

  enum class ResetState { COMPLETE, WAITING_FOR_INDEPENDENT_FLIP, FAILED };

  struct Receipt {
    bool called = false;
    bool accepted = false;
    bool prior_reset_required = false;
    int32_t status = nvapi::OK;
    UINT feedback = 0;
    Target target{};

    constexpr ResetState ResetResult() const noexcept {
      if (accepted) return ResetState::COMPLETE;
      return (called && status == nvapi::OK && feedback == nvapi::FLIP_CONFIG_FEEDBACK_NO_IFLIP
          ? ResetState::WAITING_FOR_INDEPENDENT_FLIP : ResetState::FAILED);
    }

    constexpr bool AddsResetTarget() const noexcept {
      return called && status == nvapi::OK && feedback != nvapi::FLIP_CONFIG_FEEDBACK_NO_IFLIP;
    }
  };

  using ObserveRequest = void (*)(ID3D12CommandQueue*, UINT, const Receipt&) noexcept;
  explicit DriverMeter(ObserveRequest observe = nullptr) noexcept : observe_(observe) {}

  Receipt Configure(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, LUID adapter, UINT outputs, float period_ms) {
    if (queue == nullptr || chain == nullptr || outputs == 0 || outputs > nvapi::MAX_FRAMES_PER_FLIP_BATCH) {
      return {.status = nvapi::INVALID_ARGUMENT};
    }
    if (api_ && api_->GetStatus() != nvapi::OK) return {.status = api_->GetStatus()};

    // The physical swap chain can move between outputs without changing its device.
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    DXGI_OUTPUT_DESC description{};
    if (FAILED(chain->GetContainingOutput(&output)) || FAILED(output->GetDesc(&description))
        || !description.AttachedToDesktop || description.DeviceName[0] == L'\0') return {};

    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS
        || path_count == 0) return {};
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr)
        != ERROR_SUCCESS) return {};

    std::optional<Target> target;
    for (UINT32 index = 0; index < path_count; ++index) {
      const auto& source = paths[index].sourceInfo;
      if (source.adapterId.LowPart != adapter.LowPart || source.adapterId.HighPart != adapter.HighPart) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
      name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
      name.header.size = sizeof(name);
      name.header.adapterId = source.adapterId;
      name.header.id = source.id;
      if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS
          || CompareStringOrdinal(name.viewGdiDeviceName, -1, description.DeviceName, -1, TRUE) != CSTR_EQUAL) continue;

      const Target match{.adapter = source.adapterId, .source = source.id};
      if (target && *target != match) return {};
      target = match;
    }
    if (!target) return {};
    return Configure(queue, *target, outputs, period_ms);
  }

  nvapi::Status Prepare() noexcept {
    if (!api_) {
      api_.emplace();
    }
    return api_->GetStatus();
  }

  Receipt Configure(ID3D12CommandQueue* queue, Target target, UINT outputs, float period_ms) noexcept {
    if (queue == nullptr || outputs == 0 || outputs > nvapi::MAX_FRAMES_PER_FLIP_BATCH) {
      return {.status = nvapi::INVALID_ARGUMENT};
    }
    if (configured_ && *configured_ != target) {
      return {.prior_reset_required = true, .target = target};
    }
    const auto status = Prepare();
    if (status != nvapi::OK) return {.status = status, .target = target};

    const auto receipt = Apply(queue, target, outputs, period_ms);
    // NO_IFLIP cannot start metering on this batch. It also cannot clear any
    // earlier configuration, which still owns its usual reset obligation.
    if (receipt.AddsResetTarget()) {
      configured_ = target;
    }
    return receipt;
  }

  ResetState Reset(ID3D12CommandQueue* queue) noexcept {
    if (!configured_) return ResetState::COMPLETE;
    if (queue == nullptr) return ResetState::FAILED;

    const auto receipt = Apply(queue, *configured_, 0, -1.0f);
    if (receipt.accepted) {
      configured_.reset();
    }
    return receipt.ResetResult();
  }

  bool NeedsReset() const noexcept { return configured_.has_value(); }

 private:
  Receipt Apply(ID3D12CommandQueue* queue, Target target, UINT outputs, float period_ms) const noexcept {
    nvapi::FlipConfig config{
        .version = nvapi::FLIP_CONFIG_VERSION,
        .nFramesPerBatch = outputs,
        .nPresentedFramesPerBatch = (outputs == 0 ? 1u : outputs),
        .timePerBatchMs = period_ms,
        // E868's older V2 header treats this same word as reserved and sends zero.
        .minControlFrameTimeMs = 0.0f,
    };
    Receipt receipt{.called = true, .target = target};
    receipt.status = api_->SetFlipConfig(queue, target.source, &config);
    receipt.feedback = config.flipConfigFeedbackMask;
    receipt.accepted = (receipt.status == nvapi::OK && receipt.feedback == nvapi::FLIP_CONFIG_FEEDBACK_OK);
    if (observe_ != nullptr) observe_(queue, outputs, receipt);
    return receipt;
  }

  ObserveRequest observe_;
  std::optional<nvapi::FlipMetering> api_;
  std::optional<Target> configured_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::nvidia_flip_meter
