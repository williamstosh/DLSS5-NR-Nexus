/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <optional>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_depth {

// Preserve the source convention independently of the view delivered to consumers.
// MFG Unlocker DepthDirection only changes on an informative clear of this image.
inline std::optional<bool> FromClear(float value, std::optional<bool> previous = {}) noexcept {
  ::scene_feed::live_policy::DepthDirection direction;
  direction.Cleared(value);
  return direction.known ? std::optional{direction.reversed} : previous;
}

// MFG Unlocker live.cpp and live_d3d11.cpp use known && reversed at the raw
// SDK/decoder boundary. This fallback supplies no evidence about the source.
constexpr bool RawInverted(std::optional<bool> reversed) noexcept {
  return reversed.value_or(false);
}

// A Nexus guide has already been decoded to near-one Z, even for forward input.
inline constexpr bool NORMALIZED_INVERTED = true;

}  // namespace renodx::addons::dlss5::scene_depth
