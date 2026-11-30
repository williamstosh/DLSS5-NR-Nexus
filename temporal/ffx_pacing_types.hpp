/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <type_traits>

namespace renodx::addons::dlss5::temporal_backend::ffx_pacing {

struct Settings {
  float safety_margin_ms = 0.1f;
  float variance_factor = 0.1f;
  bool hybrid_sleep = false;
  uint32_t hybrid_spin_units = 2;
  bool fence_event_wait = false;

  bool operator==(const Settings&) const = default;
};

inline constexpr uint32_t kSafetyMargin = 1u << 0;
inline constexpr uint32_t kVarianceFactor = 1u << 1;
inline constexpr uint32_t kHybridSleep = 1u << 2;
inline constexpr uint32_t kHybridSpinUnits = 1u << 3;
inline constexpr uint32_t kFenceEventWait = 1u << 4;
inline constexpr uint32_t kVulkanFields = kSafetyMargin | kVarianceFactor;
inline constexpr uint32_t kDx12Fields = kVulkanFields | kHybridSleep | kHybridSpinUnits | kFenceEventWait;

enum class Result : uint32_t {
  NOT_APPLIED,
  APPLIED,
  UNCHANGED,
  INVALID_SETTINGS,
  UNAVAILABLE,
  SDK_REJECTED,
  WAITING_FOR_INACTIVE,
};

struct Receipt {
  Settings requested;
  Settings applied;
  uint64_t application_generation = 0;
  Result result = Result::NOT_APPLIED;
  uint32_t supported_fields = 0;
  uint32_t applied_fields = 0;
  uint32_t sdk_result = 0;
  bool sdk_result_valid = false;
  bool short_hybrid_spin = false;
};

static_assert(std::is_standard_layout_v<Settings> && std::is_trivially_copyable_v<Settings>);
static_assert(std::is_standard_layout_v<Receipt> && std::is_trivially_copyable_v<Receipt>);

}  // namespace renodx::addons::dlss5::temporal_backend::ffx_pacing
