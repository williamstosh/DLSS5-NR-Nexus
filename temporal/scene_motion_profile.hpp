/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp (TurnedReading, ReadingLayout,
// LearnedReading, KeepLearnedReading, HintFromEngine) and live_compose.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <dxgiformat.h>

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

#include "../bridge/scene_feedback.hpp"

#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"
#include "dev_xefg_stage_timing.hpp"
#include "scene_motion_reading.hpp"

namespace renodx::addons::dlss5::scene_feed {

namespace motion_policy = ::scene_feed::engine_motion;
namespace family_policy = ::scene_feed::live_policy;

// ReadingSignature describes a producer and its pass shape, never a
// resource address or an absolute resolution. Missing depth is allowed.
struct ReadingLayout {
  enum class Route : uint32_t { DX12 = 1, CARRIER, DX11, VULKAN, TAA_DX12 };
  Route route = Route::DX12;
  uint64_t pass = 0;
  // A live PSO can distinguish two recordings, but its address changes on
  // restart. The stored layout uses just the upstream graph shape.
  uint64_t local_pass = 0;
  DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
  bool same_grid = false, offset = false, upside_down = false;

  uint64_t Signature() const noexcept {
    return family_policy::ReadingSignature(static_cast<uint32_t>(route), local_pass ? local_pass : pass, depth, same_grid, offset);
  }

  uint64_t ScreenSignature() const noexcept {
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

// The alternate pass only compares encodings and edges. LumaCS clears
// its unused mover words every time. The primary audit uses them for the
// camera projection of this pair, alongside the four upstream object costs.
inline constexpr uint32_t CAMERA_OFFSET = MOVER_OFFSET + 4 + MOVER_OFFSET;

inline std::optional<double> CameraMotionPixels(uint32_t measured, const uint32_t* words) noexcept {
  if (measured == UINT32_MAX || !words[CAMERA_OFFSET]) return std::nullopt;
  const uint64_t sum = (uint64_t{words[CAMERA_OFFSET + 2]} << 32) | words[CAMERA_OFFSET + 1];
  return static_cast<double>(sum) / (65536. * words[CAMERA_OFFSET]);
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
  uint64_t screen_layout_ = 0;
  bool upside_down_ = false;

#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t started_ = 0;
  uint32_t expected_ = UINT32_MAX;
  const char* origin_ = "none";

  void Report(const char* event, const family_policy::Audit& audit) const noexcept {
    namespace timing = temporal_backend::xefg_stage_timing;
    if (!timing::Enabled()) return;
    TraceLoggingWrite(timing::Provider(), "SceneMotionReading", TraceLoggingLevel(5),
        TraceLoggingString(event, "Event"), TraceLoggingString(origin_, "Hint"),
        TraceLoggingUInt64(started_, "StartQpc"), TraceLoggingUInt64(timing::Qpc(), "ObservedQpc"),
        TraceLoggingUInt64(screen_layout_, "Layout"), TraceLoggingUInt32(current_.format, "Format"),
        TraceLoggingBool(upside_down_, "Turned"), TraceLoggingUInt32(expected_, "Expected"),
        TraceLoggingUInt32(audit.Best(), "Best"), TraceLoggingUInt32(audit.Pairs(), "Pairs"),
        TraceLoggingUInt32(audit.Skipped(), "Skipped"), TraceLoggingBool(audit.FlipKnown(), "FlipKnown"),
        TraceLoggingBool(audit.ByMovers(), "ByMovers"));
  }
#endif

 public:
  void Start(const MotionProfile& profile, family_policy::Audit& audit, DXGI_FORMAT format, uint32_t count,
             const family_policy::Hypothesis* readings, const ReadingLayout& layout,
             DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN) noexcept {
    current_ = {layout.Signature(), view == DXGI_FORMAT_UNKNOWN ? format : view, profile.family};
    screen_layout_ = layout.ScreenSignature();
    upside_down_ = layout.upside_down;
    profile.Start(audit, format, count, readings, upside_down_);
    if (!count || readings[0].declared) return;
    const auto local = current_ == saved_ ? motion_policy::IndexOf(readings, count, reading_) : count;
    const int learned = local < count ? -1 : LearnedReading(current_.format, screen_layout_, count, readings);
    if (local < count || learned >= 0) {
      const auto screen = local < count ? local : static_cast<uint32_t>(learned);
      audit.Hint(TurnedReading(screen, count, readings, upside_down_));
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    started_ = temporal_backend::xefg_stage_timing::Qpc();
    expected_ = audit.Measured();
    origin_ = local < count ? "stream" : learned >= 0 ? "config" : audit.Hinted() ? "engine" : "none";
    Report("start", audit);
#endif
  }

  void Keep(const family_policy::Audit& audit, uint32_t count, const family_policy::Hypothesis* readings) noexcept {
    if (!audit.FlipKnown() || audit.ByMovers() || audit.Best() >= count || readings[audit.Best()].declared) return;
    saved_ = current_;
    reading_ = readings[TurnedReading(audit.Best(), count, readings, upside_down_)];
#if defined(NR_NEXUS_DEV_CONTROL)
    Report("proven", audit);
#endif
    KeepLearnedReading(current_.format, screen_layout_, reading_);
  }

  void Add(family_policy::Audit& audit, const family_policy::AuditPair& pair, uint32_t count,
           const family_policy::Hypothesis* readings, std::optional<double> camera_pixels) noexcept {
    const bool known = audit.FlipKnown();
    const auto before = audit.Best();
    // live.cpp: without a measurement, do not count a neutral image
    // against a known reading. Informative pairs still reach Audit::Add.
    const bool moved = camera_pixels && *camera_pixels >= family_policy::kCameraMovedPixels;
    const auto state = audit.Add(pair, moved);
    if (state == family_policy::AuditState::eRejected || (known && !audit.FlipKnown())) {
#if defined(NR_NEXUS_DEV_CONTROL)
      Report("lost", audit);
#endif
      if (current_ == saved_) saved_ = {};
      return;
    }
    if (audit.FlipKnown() && (!known || before != audit.Best())) Keep(audit, count, readings);
  }
};

// The second AuditCS dispatch samples the same luma pair. Keep just the
// submitted identities and dimensions through readback, never a game view.
struct ComparedFields {
  uint64_t frame = 0, turn = 0, depth = 0, other_depth = 0, motion = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0, height = 0, count = 0;

  bool Alternative() const noexcept { return count || other_depth; }

  // MFG Unlocker live_compose.cpp's otherBlock constants. DX11 and DX12
  // have the same shader ABI, including independent origins for M and D.
  template <typename Constants>
  void Motion(Constants& other, const MotionProfile& profile, uint64_t key, DXGI_FORMAT view,
              uint32_t w, uint32_t h, uint32_t x, uint32_t y) noexcept {
    family_policy::Hypothesis readings[family_policy::kMaxHypotheses]{};
    format = view == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_FORMAT_R16G16_FLOAT : view;
    count = profile.Build(format, readings);
    if (!count) return;
    motion = key;
    width = w;
    height = h;
    other.sources[0] = w;
    other.sources[1] = h;
    other.origins[2] = x;
    other.origins[3] = y;
    other.modes[3] = count;
    for (uint32_t i = 0; i < count; ++i) {
      const auto decode = profile.Decode(readings[i], w, h);
      other.hypothesis[i] = {decode.biasX, decode.biasY, decode.scaleX * other.sources[2] / w,
                             decode.scaleY * other.sources[3] / h};
      other.flags[i] = {decode.marker, decode.flipped, decode.curve};
      other.grid[3] |= decode.marker;
    }
  }

  static void Edges(family_policy::AuditPair& pair, const uint32_t* words) noexcept {
    pair.orient.edges[0] = words[4];
    pair.orient.steps[0] = words[5];
    pair.orient.edges[1] = words[6];
    pair.orient.steps[1] = words[7];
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
    // Promotion takes effect on the frame that actually binds the winner.
    if (resources_.Take(key, width, height, format, image.layout, sequence, item.audit)) {
      item.learned.Keep(item.audit, item.count, item.readings);
      if (item.audit.FlipKnown() && !item.audit.ByMovers()) suggestion = item.learned;
    }
    item.last = sequence;
    return item;
  }

  void Add(Entry& item, const family_policy::AuditPair& pair, uint64_t frame,
           std::optional<double> camera_pixels) noexcept {
    const auto state = item.audit.State();
    const bool known = item.audit.FlipKnown();
    const auto before = item.audit.Best();
    item.learned.Add(item.audit, pair, item.count, item.readings, camera_pixels);
    if (state != item.audit.State()) {
      if (item.audit.State() == family_policy::AuditState::eRejected) {
        if (feedback_.key && feedback_.key != item.image.key) feedback_.other_rejected = feedback_.key;
        feedback_.key = item.image.key;
        feedback_.sequence = frame;
      } else if (item.audit.State() == family_policy::AuditState::eProven) {
        feedback_.accepted_motion = item.image.key;
        if (!feedback_.key) feedback_.sequence = frame;
      }
    }
    if (item.audit.FlipKnown() && !item.audit.ByMovers() && (!known || item.audit.Best() != before)) {
      suggestion = item.learned;
    } else if ((known && !item.audit.FlipKnown()) || item.audit.State() == family_policy::AuditState::eRejected) {
      suggestion = {};
    }
  }

  // live.cpp collects the main sample first, then adjudicates each
  // alternative independently. A depth-only receipt has no motion owner.
  void Compare(Entry* owner, family_policy::AuditPair main, const ComparedFields& fields,
               const uint32_t* words) noexcept {
    family_policy::AuditPair other{};
    other.alternative = true;
    if (fields.other_depth) {
      main.depthKey = fields.depth;
      other.depthKey = fields.other_depth;
      ComparedFields::Edges(other, words);
      if (const auto key = resources_.Depth(main, other)) {
        feedback_.accepted_depth = key;
        if (!feedback_.key) feedback_.sequence = fields.frame;
      }
    }
    if (!owner || !fields.count || !main.compared) return;
    main.velocityKey = owner->image.key;
    other.velocityKey = fields.motion;
    other.velocityFormat = fields.format;
    other.velocityWidth = fields.width;
    other.velocityHeight = fields.height;
    other.samples = words[0];
    other.noData = words[1];
    other.still = words[2];
    for (uint32_t i = 0; i < fields.count; ++i) other.warped[i] = words[8 + i];
    resources_.Own(owner->image.own);
    const auto turn = fields.turn ? fields.turn : fields.frame;
    if (const auto key = resources_.Motion(owner->audit, main, other, owner->image.layout, turn)) {
      feedback_.accepted_motion = key;
      if (!feedback_.key) feedback_.sequence = fields.frame;
    }
  }

  bool TakeFeedback(bridge::MotionFeedback& result, uint64_t sequence = 0) noexcept {
    const auto& current = Current();
    if (!sequence) sequence = current.last;
    if (std::exchange(reported_, sequence) != sequence && current.audit.State() == family_policy::AuditState::eProven) {
      feedback_.standing_motion = current.image.key;
      if (!feedback_.sequence) feedback_.sequence = sequence;
    }
    result = std::exchange(feedback_, {});
    return result.key || result.other_rejected || result.accepted_motion || result.accepted_depth || result.standing_motion;
  }

  bool TakeRejection(uint64_t& key, uint64_t& sequence) noexcept {
    if (!feedback_.key) return false;
    key = std::exchange(feedback_.key, uint64_t{});
    sequence = feedback_.sequence;
    return true;
  }

  bool TakeSelection(uint64_t& motion, uint64_t& depth) noexcept {
    motion = std::exchange(feedback_.accepted_motion, uint64_t{});
    depth = std::exchange(feedback_.accepted_depth, uint64_t{});
    return motion || depth;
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

  bool NeedsAlternate(uint64_t sequence) const noexcept {
    return Current().Learning() || Probe(sequence).watch;
  }

  // Discovery::Alternative already rotates the pool and pauses after a
  // successful vote. Producers without a Discovery use its same burst.
  static bool NeedsDepthAlternate(uint64_t sequence) noexcept {
    return sequence < 64 || sequence % 64 < 24;
  }

  LearnedMotion suggestion;

 private:
  family_policy::ResourceAudit resources_;
  bridge::MotionFeedback feedback_;
  uint64_t reported_ = 0;
  std::array<Entry, 4> entries_{};
  uint32_t active_ = 0;
  uint64_t serial_ = 0;
};

}  // namespace renodx::addons::dlss5::scene_feed
