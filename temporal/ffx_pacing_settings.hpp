/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <ffx_api/dx12/ffx_api_dx12.h>
#include <FidelityFX/host/ffx_types.h>
#include <windows.h>

#include <cmath>

#include "ffx_pacing_types.hpp"

namespace renodx::addons::dlss5::temporal_backend::ffx_pacing {

inline Receipt UnavailableReceipt(uint64_t generation, const Settings* settings) {
  return {.requested = (settings != nullptr ? *settings : Settings{}),
          .applied = {},
          .application_generation = generation,
          .result = (settings != nullptr ? Result::UNAVAILABLE : Result::INVALID_SETTINGS)};
}

// One state per real SDK swapchain; its owner serializes all access. Only the
// actual enable/disable transition can authoritatively change worker activity.
// The pinned setters are not synchronized with the vendor's pacing readers.
struct Application {
  Receipt receipt;
  bool workers_active = false;

  bool Begin(uint64_t generation, const Settings& requested, uint32_t fields) {
    if (generation == 0) {
      receipt = UnavailableReceipt(generation, &requested);
      return false;
    }
    const bool same_request = receipt.application_generation == generation && receipt.requested == requested;
    if (!same_request) {
      receipt.sdk_result = 0;
      receipt.sdk_result_valid = false;
    }
    receipt.requested = requested;
    receipt.application_generation = generation;
    receipt.supported_fields = fields;
    receipt.short_hybrid_spin = (fields & kHybridSpinUnits) != 0
                                && requested.hybrid_sleep && requested.hybrid_spin_units < 2;

    const auto& applied = receipt.applied;
    if (receipt.applied_fields == fields
        && applied.safety_margin_ms == requested.safety_margin_ms
        && applied.variance_factor == requested.variance_factor
        && ((fields & kHybridSleep) == 0 || applied.hybrid_sleep == requested.hybrid_sleep)
        && ((fields & kHybridSpinUnits) == 0 || applied.hybrid_spin_units == requested.hybrid_spin_units)
        && ((fields & kFenceEventWait) == 0 || applied.fence_event_wait == requested.fence_event_wait)) {
      receipt.result = Result::UNCHANGED;
      return false;
    }
    if (same_request && (receipt.result == Result::INVALID_SETTINGS || receipt.result == Result::SDK_REJECTED)) {
      return false;
    }
    static const double qpc_frequency = [] {
      LARGE_INTEGER frequency{};
      return QueryPerformanceFrequency(&frequency) ? static_cast<double>(frequency.QuadPart) : 0.0;
    }();
    if (!std::isfinite(requested.safety_margin_ms) || requested.safety_margin_ms < 0.f
        || !std::isfinite(requested.variance_factor)
        || requested.variance_factor < 0.f || requested.variance_factor > 1.f || qpc_frequency <= 0.0
        || (static_cast<double>(requested.safety_margin_ms) / 1000.0) * qpc_frequency >= 0x1p63) {
      // Match the conversion used by the SDK before it casts to signed QPC
      // ticks. The public setter itself does not validate these limits.
      receipt.result = Result::INVALID_SETTINGS;
      return false;
    }
    if (workers_active) {
      receipt.result = Result::WAITING_FOR_INACTIVE;
      return false;
    }
    return true;
  }

  void Accept() {
    receipt.applied = receipt.requested;
    constexpr Settings defaults;
    if ((receipt.supported_fields & kHybridSleep) == 0) {
      receipt.applied.hybrid_sleep = defaults.hybrid_sleep;
    }
    if ((receipt.supported_fields & kHybridSpinUnits) == 0) {
      receipt.applied.hybrid_spin_units = defaults.hybrid_spin_units;
    }
    if ((receipt.supported_fields & kFenceEventWait) == 0) {
      receipt.applied.fence_event_wait = defaults.fence_event_wait;
    }
    receipt.applied_fields = receipt.supported_fields;
    receipt.result = Result::APPLIED;
  }
};

inline Result ApplyDx12(Application* application, PfnFfxConfigure configure, ffxContext* swapchain_context,
                        uint64_t generation, const Settings& settings) {
  if (application == nullptr) return Result::UNAVAILABLE;
  if (configure == nullptr || swapchain_context == nullptr || *swapchain_context == nullptr) {
    application->receipt = UnavailableReceipt(generation, &settings);
    return application->receipt.result;
  }
  if (!application->Begin(generation, settings, kDx12Fields)) return application->receipt.result;
  FfxApiSwapchainFramePacingTuning tuning{
      .safetyMarginInMs = settings.safety_margin_ms,
      .varianceFactor = settings.variance_factor,
      .allowHybridSpin = settings.hybrid_sleep,
      .hybridSpinTime = settings.hybrid_spin_units,
      .allowWaitForSingleObjectOnFence = settings.fence_event_wait};
  const ffxConfigureDescFrameGenerationSwapChainKeyValueDX12 description{
      .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_KEYVALUE_DX12},
      .key = FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING,
      .ptr = &tuning};
  const auto result = configure(swapchain_context, &description.header);
  application->receipt.sdk_result = result;
  application->receipt.sdk_result_valid = true;
  if (result == FFX_API_RETURN_OK) {
    application->Accept();
  } else {
    application->receipt.result = Result::SDK_REJECTED;
  }
  return application->receipt.result;
}

// The pinned Vulkan C wrapper writes the setting but incorrectly returns
// INVALID_ARGUMENT. The existing Nexus Vulkan owner already has this public
// SDK object, so call its setter without treating that broken return as truth.
// This version implements only the first two tuning fields.
template <typename Swapchain>
Result ApplyVulkan(Application* application, Swapchain* swapchain, uint64_t generation,
                   const Settings& settings) {
  if (application == nullptr) return Result::UNAVAILABLE;
  if (swapchain == nullptr) {
    application->receipt = UnavailableReceipt(generation, &settings);
    return application->receipt.result;
  }
  if (!application->Begin(generation, settings, kVulkanFields)) return application->receipt.result;
  const FfxSwapchainFramePacingTuning tuning{
      .safetyMarginInMs = settings.safety_margin_ms,
      .varianceFactor = settings.variance_factor};
  swapchain->setFramePacingTuning(&tuning);
  application->Accept();
  return application->receipt.result;
}

}  // namespace renodx::addons::dlss5::temporal_backend::ffx_pacing
