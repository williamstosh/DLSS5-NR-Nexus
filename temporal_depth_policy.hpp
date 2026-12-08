/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend {

enum class DepthPolicy : uint32_t {
  FIXED_PLANE = 0,
  EVERY_FRAME = 1,
  INTERMITTENT = 2,
};

enum class DepthModelInput : uint32_t {
  ORIGINAL = 0,
  HD = 1,
  FULL_HD = 2,
  ULTRA_HD = 3,
};

struct DepthModelExtent {
  uint32_t width;
  uint32_t height;
};

// DA2 accepts whole 14-pixel patches. Align the conventional raster
// dimensions independently to the nearest supported patch boundary.
inline constexpr std::array DEPTH_MODEL_EXTENTS{
    DepthModelExtent{518, 294},
    DepthModelExtent{1274, 714},
    DepthModelExtent{1918, 1078},
    DepthModelExtent{3836, 2156},
};

constexpr bool ValidDepthModelInput(uint32_t input) {
  return input < DEPTH_MODEL_EXTENTS.size();
}

}  // namespace renodx::addons::dlss5::temporal_backend
