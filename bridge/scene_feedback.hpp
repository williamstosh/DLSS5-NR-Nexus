/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::bridge {

// Original source frame of a completed audit, independent of the slot
// which returns it. A standing selection is not another observation.
struct MotionFeedback {
  uint64_t key = 0, sequence = 0;
  uint64_t accepted_motion = 0, accepted_depth = 0;
  uint64_t standing_motion = 0, other_rejected = 0;
};

}  // namespace renodx::addons::dlss5::bridge
