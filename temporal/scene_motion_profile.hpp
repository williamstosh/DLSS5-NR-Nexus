/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp (TurnedReading, ReadingLayout,
// LearnedReading, KeepLearnedReading, HintFromEngine) and live_compose.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <dxgiformat.h>

#include <array>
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

// MFG Unlocker live_compose.cpp: an async AuditCS readback measures
// the reading that was active at submission, even if learning has moved
// on. These words precede the second set of sums used for raster phase.
inline constexpr uint32_t MOVER_OFFSET = 8 + family_policy::kMaxHypotheses;

inline void ReadMoverCosts(family_policy::AuditPair& pair, uint32_t measured, const uint32_t* words) noexcept {
  if (measured == UINT32_MAX) return;
  pair.moverReading = measured;
  pair.movers = words[MOVER_OFFSET];
  pair.moverStill = words[MOVER_OFFSET + 1];
  pair.moverRead = words[MOVER_OFFSET + 2];
  pair.moverCamera = words[MOVER_OFFSET + 3];
}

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

// live.cpp keeps one proof per texture in ProofMemory. A rotating render
// target can change on every frame, before even the first pair comes back.
// Keep the same four texture slots during learning too. No image is retained.
struct NoMotionData {};
template <class Data = NoMotionData>
class MotionAudits {
 public:
  struct Entry : Data {
    family_policy::ProofMemory::Texture image;
    uint64_t partner = 0, ticket = 0, last = 0;
    family_policy::Audit audit;
    LearnedMotion learned;
    family_policy::Hypothesis readings[family_policy::kMaxHypotheses]{};
    uint32_t count = 0;
    bool paused = false;

    bool Learning() const noexcept {
      return audit.State() == family_policy::AuditState::eLearning || audit.FlipOpen();
    }
  };

  auto& Entries() noexcept { return entries_; }
  const Entry& Current() const noexcept { return entries_[active_]; }
  Entry* Find(uint64_t ticket) noexcept {
    for (auto& item : entries_) {
      if (item.ticket == ticket && ticket) return &item;
    }
    return nullptr;
  }

  Entry& Select(uint64_t sequence, uint64_t key, uint64_t partner, uint32_t width, uint32_t height,
                DXGI_FORMAT view, DXGI_FORMAT format, const ReadingLayout& layout, const MotionProfile& profile) noexcept {
    const family_policy::ProofMemory::Texture image{key, width, height, view, layout.Signature(),
                                                    motion_policy::OwnEncoding(profile.family)};
    uint32_t index = 0;
    for (uint32_t i = 0; i < entries_.size(); ++i) {
      const auto& one = entries_[i];
      if (one.ticket && one.image.key == key && one.partner == partner) {
        index = i;
        break;
      }
      if (one.last < entries_[index].last) index = i;
    }
    active_ = index;
    auto& item = entries_[index];
    const auto& was = item.image;
    const bool same = was.key == key && item.partner == partner && was.width == width && was.height == height
                      && was.format == view && was.own == image.own
                      && family_policy::LayoutMemory::Follows(true, was.layout, image.layout);
    if (!same) {
      item = {};
      item.image = image;
      item.partner = partner;
      item.ticket = ++serial_;
      item.count = profile.Build(format, item.readings);
      item.learned = suggestion;
      item.learned.Start(profile, item.audit, format, item.count, item.readings, layout, view);
    } else if (profile.family != motion_policy::Family::eNone && !item.audit.Hinted()
               && item.audit.State() == family_policy::AuditState::eLearning) {
      // Engine evidence can arrive after the first scene.
      profile.Hint(&item.audit, format, item.count, item.readings, layout.upside_down);
    }
    item.last = sequence;
    return item;
  }

  void Add(Entry& item, const family_policy::AuditPair& pair) noexcept {
    const bool known = item.audit.FlipKnown();
    const auto before = item.audit.Best();
    item.learned.Add(item.audit, pair, item.count, item.readings);
    if (item.audit.FlipKnown() && !item.audit.ByMovers() && (!known || item.audit.Best() != before)) {
      suggestion = item.learned;
    } else if ((known && !item.audit.FlipKnown()) || item.audit.State() == family_policy::AuditState::eRejected) {
      suggestion = {};
    }
  }

  // Seed the next candidate's adjacent pair even if this one is settled
  // or at rest. One fixed watch phase always hits the same ping-pong slot.
  struct Window {
    bool seed, watch, rotating;
  };
  Window Probe(uint64_t sequence) const noexcept {
    uint32_t active = 1;
    bool seed = false;
    for (const auto& item : entries_) {
      if (&item == &Current() || !item.ticket || sequence - item.last >= entries_.size()) continue;
      ++active;
      seed |= item.Learning() && !item.paused;
    }
    const auto phase = sequence % family_policy::kWatchEveryFrames;
    return {seed || phase < active, phase && phase <= active, active > 1};
  }

  LearnedMotion suggestion;

 private:
  std::array<Entry, 4> entries_{};
  uint32_t active_ = 0;
  uint64_t serial_ = 0;
};

}  // namespace renodx::addons::dlss5::scene_feed
