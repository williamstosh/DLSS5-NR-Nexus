/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <dxgiformat.h>

#include <cstdint>
#include <type_traits>

#include "scene_feedback.hpp"

namespace renodx::addons::dlss5::bridge {

// Optional source facts. Direction and row order describe the game
// resource. Transported D is always top-down and near = 1.
struct SceneSupplement {
  uint64_t reference = 0, other_depth_key = 0, other_motion_key = 0, other_reference = 0;
  uint32_t other_width = 0, other_height = 0;
  DXGI_FORMAT other_motion_format = DXGI_FORMAT_UNKNOWN;
  bool reversed_known = false, bottom_up = false;
  bool other_reversed = false, other_reversed_known = false, other_bottom_up = false;
  bool jitter_known = false, jitter_declared = false, jitter_mixed = false, reset = false;
  // The sampled depth is normalized independently. Selecting another D
  // cannot change the Z convention of a projection captured with the first.
  bool camera_direction_known = false, camera_reversed = false;
  // Residual orientation relative to C, after any transport row conversion.
  // Evaluated by the Carrier. An OpenGL source alone does not imply it.
  bool depth_flipped = false;
  uint32_t other_depth_width = 0, other_depth_height = 0;
  uint64_t depth_key = 0;
};

static_assert(std::is_trivially_copyable_v<SceneSupplement> && std::is_standard_layout_v<SceneSupplement>);

}  // namespace renodx::addons::dlss5::bridge
