/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp (TurnedReading, ReadingLayout,
// LearnedReading, KeepLearnedReading, HintFromEngine) and live_compose.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <dxgiformat.h>

#include <cstdint>

#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"

namespace renodx::addons::dlss5::scene_feed {

namespace motion_policy = ::scene_feed::engine_motion;
namespace family_policy = ::scene_feed::live_policy;

// ReadingSignature describes a producer and its pass shape, never a
// resource address or an absolute resolution. Missing depth is allowed.
struct ReadingLayout {
  enum class Route : uint32_t { DX12 = 1, CARRIER, DX11, VULKAN, TAA_DX12 };
  Route route = Route::DX12;
  uint64_t pass = 0;
  DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
  bool same_grid = false, offset = false, upside_down = false;

  uint64_t Signature() const noexcept {
    return family_policy::ReadingSignature(static_cast<uint32_t>(route), pass, depth, same_grid, offset);
  }
};

// A reading against an upside-down picture has the other row order and
// Y sign. The stored reading is always relative to the displayed picture.
inline uint32_t TurnedReading(uint32_t index, uint32_t count,
                              const family_policy::Hypothesis* readings, bool upside_down) noexcept {
  if (!upside_down || index >= count) return index;
  uint32_t map[family_policy::kMaxHypotheses];
  return family_policy::MirrorMap(readings, count, map) ? map[index] : index;
}

struct MotionProfile {
  motion_policy::Family family;
  bool valid;
  float offset_x = 0, offset_y = 0;

  uint32_t Build(DXGI_FORMAT format, family_policy::Hypothesis* readings) const noexcept {
    return valid ? family_policy::BuildHypotheses(format, readings, motion_policy::OwnEncoding(family)) : 0;
  }

  void Start(family_policy::Audit& audit, DXGI_FORMAT format, uint32_t count,
             const family_policy::Hypothesis* readings, bool upside_down = false) const noexcept {
    audit.Start(count, readings);
    Hint(&audit, format, count, readings, upside_down);
  }

  void Hint(family_policy::Audit* audit, DXGI_FORMAT format, uint32_t count,
            const family_policy::Hypothesis* readings, bool upside_down = false) const noexcept {
    family_policy::Hypothesis usual;
    if (!count || readings[0].declared || !motion_policy::UsualReading(family, format, usual)) return;
    const auto index = motion_policy::IndexOf(readings, count, usual);
    if (index < count) {
      audit->Hint(TurnedReading(index, count, readings, upside_down));
    }
  }

  family_policy::Decode Decode(const family_policy::Hypothesis& reading, uint32_t width, uint32_t height) const noexcept {
    return family_policy::DecodeOf(reading, width, height, offset_x, offset_y);
  }
};

// One soft suggestion per live observer. The current images must win the
// normal GPU comparison again. Keep no resources, costs or proof state.
class LearnedMotion {
  struct Key {
    uint64_t layout = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    motion_policy::Family family = motion_policy::Family::eNone;
    bool operator==(const Key&) const = default;
  };
  Key current_, saved_;
  family_policy::Hypothesis reading_;
  bool upside_down_ = false;

 public:
  void Start(const MotionProfile& profile, family_policy::Audit& audit, DXGI_FORMAT format, uint32_t count,
             const family_policy::Hypothesis* readings, const ReadingLayout& layout,
             DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN) noexcept {
    current_ = {layout.Signature(), view == DXGI_FORMAT_UNKNOWN ? format : view, profile.family};
    upside_down_ = layout.upside_down;
    profile.Start(audit, format, count, readings, upside_down_);
    if (current_ != saved_ || !count || readings[0].declared) return;
    const auto index = motion_policy::IndexOf(readings, count, reading_);
    if (index < count) audit.Hint(TurnedReading(index, count, readings, upside_down_));
  }

  void Add(family_policy::Audit& audit, const family_policy::AuditPair& pair, uint32_t count,
           const family_policy::Hypothesis* readings) noexcept {
    const bool known = audit.FlipKnown();
    const auto before = audit.Best();
    const auto state = audit.Add(pair);
    if (state == family_policy::AuditState::eRejected || (known && !audit.FlipKnown())) {
      if (current_ == saved_) saved_ = {};
      return;
    }
    if (!audit.FlipKnown() || audit.ByMovers() || (known && before == audit.Best())
        || audit.Best() >= count || readings[audit.Best()].declared) return;
    const auto best = TurnedReading(audit.Best(), count, readings, upside_down_);
    saved_ = current_;
    reading_ = readings[best];
  }
};

}  // namespace renodx::addons::dlss5::scene_feed
