/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp (HintFromEngine) and live_compose.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <dxgiformat.h>

#include <cstdint>

#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"

namespace renodx::addons::dlss5::scene_feed {

namespace motion_policy = ::scene_feed::engine_motion;
namespace family_policy = ::scene_feed::live_policy;

struct MotionProfile {
  motion_policy::Family family;
  bool valid;
  float offset_x = 0, offset_y = 0;

  uint32_t Build(DXGI_FORMAT format, family_policy::Hypothesis* readings) const noexcept {
    return valid ? family_policy::BuildHypotheses(format, readings, motion_policy::OwnEncoding(family)) : 0;
  }

  void Start(family_policy::Audit& audit, DXGI_FORMAT format, uint32_t count,
             const family_policy::Hypothesis* readings) const noexcept {
    audit.Start(count, readings);
    Hint(&audit, format, count, readings);
  }

  void Hint(family_policy::Audit* audit, DXGI_FORMAT format, uint32_t count,
            const family_policy::Hypothesis* readings) const noexcept {
    family_policy::Hypothesis usual;
    if (!count || readings[0].declared || !motion_policy::UsualReading(family, format, usual)) return;
    const auto index = motion_policy::IndexOf(readings, count, usual);
    if (index < count) {
      audit->Hint(index);
    }
  }

  family_policy::Decode Decode(const family_policy::Hypothesis& reading, uint32_t width, uint32_t height) const noexcept {
    return family_policy::DecodeOf(reading, width, height, offset_x, offset_y);
  }
};

}  // namespace renodx::addons::dlss5::scene_feed
