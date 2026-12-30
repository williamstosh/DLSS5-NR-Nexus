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
#include "scene_motion_encoding.hpp"
#include "scene_motion_reading.hpp"
#include "scene_rule.hpp"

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
  // Additional stable binding identity for producers which historically
  // supplied no pass to LearnedMotion. Preserve their @screen2 hints.
  uint64_t source_layout = 0;

  // Preserve all existing XY hints. A channel-only binding still learns
  // scale from images, but an old XY result cannot establish a YZ scale.
  uint64_t ForPass(uint64_t producer, bool yz) const noexcept {
    if (yz && producer) {
      producer = database::Layout({producer, 1u});
    }
    return family_policy::ReadingSignature(static_cast<uint32_t>(route), producer, depth, same_grid, offset);
  }

  uint64_t Signature(bool yz = false) const noexcept {
    return ForPass((local_pass ? local_pass : pass), yz);
  }

  uint64_t ScreenSignature(bool yz = false) const noexcept { return ForPass(pass, yz); }

  uint64_t RuleSignature(bool yz = false) const noexcept {
    const uint64_t producer = (source_layout ? source_layout : pass);
    return producer ? ForPass(producer, yz) : 0;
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
  MotionEncoding encoding;

  uint32_t Build(DXGI_FORMAT format, family_policy::Hypothesis* readings) const noexcept {
    if (!valid) return 0;
    if (encoding.Direct()) {
      readings[0] = encoding.Reading();
      return 1;
    }
    return family_policy::BuildHypotheses(format, readings, motion_policy::OwnEncoding(family));
  }

  void Start(family_policy::Audit& audit, DXGI_FORMAT format, uint32_t count,
             const family_policy::Hypothesis* readings, bool upside_down = false) const noexcept {
    audit.Start(count, readings);
    Hint(&audit, format, count, readings, upside_down);
  }

  void Hint(family_policy::Audit* audit, DXGI_FORMAT format, uint32_t count,
            const family_policy::Hypothesis* readings, bool upside_down = false, database::Key producer = {}) const noexcept {
    family_policy::Hypothesis usual;
    if (!count || readings[0].declared || !motion_policy::UsualReading(family, format, usual)) return;
    auto index = motion_policy::IndexOf(readings, count, usual);
    if (index >= count) return;
    if (producer.method && producer.format == static_cast<uint32_t>(format) && !encoding.yz) {
      // The Bridge family ID is stable. A zero route nibble keeps these
      // suggestions separate from every real producer's ReadingSignature.
      producer.layout = 0x004d464753454500ull | static_cast<uint32_t>(family);
      const auto hint = database::Lookup(producer);
      if (hint.Known() && !hint.recipe.count && !hint.recipe.value[sizeof(hint.recipe.value) - 1]) {
        if (const int match = ReadingIndex(hint.recipe.value, count, readings); match >= 0) {
          index = static_cast<uint32_t>(match);
        }
      }
    }
    // Even a verified reading for this family must win on the current pass.
    audit->Hint(TurnedReading(index, count, readings, upside_down));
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

// A stream or @screen2 suggestion must win on current images. Only a
// confirmed decoder for this producer may take the existing Carry path.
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
  database::Key rule_;
  uint32_t expected_screen_ = UINT32_MAX;
  bool waiting_ = false, direct_ = false, learning_rule_ = false;

#if defined(NR_NEXUS_DEV_CONTROL)
  database::Source source_ = database::Source::NONE;
  uint64_t started_ = 0;
  uint32_t expected_ = UINT32_MAX;
  const char* origin_ = "none";

  void Report(const char* event, const family_policy::Audit& audit) const noexcept {
    namespace timing = temporal_backend::xefg_stage_timing;
    if (!timing::Enabled()) return;
    TraceLoggingWrite(timing::Provider(), "SceneMotionReading", TraceLoggingLevel(5),
        TraceLoggingString(event, "Event"), TraceLoggingString(origin_, "Hint"),
        TraceLoggingUInt64(started_, "StartQpc"), TraceLoggingUInt64(timing::Qpc(), "ObservedQpc"),
        TraceLoggingUInt64(rule_.layout ? rule_.layout : screen_layout_, "Layout"),
        TraceLoggingUInt32(current_.format, "Format"),
        TraceLoggingBool(upside_down_, "Turned"), TraceLoggingUInt32(expected_, "Expected"),
        TraceLoggingUInt32(audit.Best(), "Best"), TraceLoggingUInt32(audit.Pairs(), "Pairs"),
        TraceLoggingUInt32(audit.Skipped(), "Skipped"), TraceLoggingBool(audit.FlipKnown(), "FlipKnown"),
        TraceLoggingBool(audit.ByMovers(), "ByMovers"));
  }
#endif

 public:
#if defined(NR_NEXUS_DEV_CONTROL)
  database::RuleUse Decoder() const noexcept {
    // A shader declaration or a local hypothesis can also bypass the
    // audit. Neither constitutes a database decoder lookup.
    if (!direct_ || source_ == database::Source::NONE) return {.start_qpc = started_};
    return {rule_.layout, rule_.format, database::RuleUse::Method::DECODE, source_, true, started_};
  }
#endif
  bool Direct() const noexcept { return direct_; }
  const database::Key& Rule() const noexcept { return rule_; }
  bool Matches(const database::Key& key) const noexcept {
    return rule_.layout == key.layout && rule_.format == key.format && rule_.route == key.route && rule_.api == key.api;
  }
  const database::Key* LearningRule() const noexcept { return learning_rule_ ? &rule_ : nullptr; }
  bool Waiting() const noexcept { return waiting_; }

  bool Lookup(family_policy::Audit& audit, uint32_t count, const family_policy::Hypothesis* readings,
              bool starting = false) noexcept {
    learning_rule_ = false;
    if (!rule_.layout) return false;
    waiting_ = !database::Ready();
    if (waiting_) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto lookup_started = temporal_backend::xefg_stage_timing::Qpc();
#endif
    const auto found = database::Lookup(rule_);
    if (!found.Known() || found.recipe.count || found.recipe.value[sizeof(found.recipe.value) - 1]) return false;
    const int match = ReadingIndex(found.recipe.value, count, readings);
    if (match < 0) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    source_ = found.source;
#endif
    learning_rule_ = found.state == database::State::LEARNING;
    expected_screen_ = static_cast<uint32_t>(match);
    const auto index = TurnedReading(expected_screen_, count, readings, upside_down_);
    // The database can finish loading after the current stream has
    // produced an independent result. Never overwrite that observation.
    if (!starting && audit.FlipKnown() && !audit.ByMovers()) {
      direct_ = found.Direct() && audit.Best() == index;
      return true;
    }
    direct_ = found.Direct();
    if (direct_) {
      audit.Carry(count, readings, index, true);
    } else {
      if (starting) {
        audit.Start(count, readings);
      }
      audit.Hint(index);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    expected_ = index;
    started_ = lookup_started;
    origin_ = (found.source == database::Source::LOCAL ? "local" : "database");
    Report(direct_ ? "direct" : "start", audit);
#endif
    return true;
  }

  void Start(const MotionProfile& profile, family_policy::Audit& audit, DXGI_FORMAT format, uint32_t count,
             const family_policy::Hypothesis* readings, const ReadingLayout& layout,
             DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN) noexcept {
    current_ = {layout.Signature(profile.encoding.yz), view == DXGI_FORMAT_UNKNOWN ? format : view, profile.family};
    screen_layout_ = layout.ScreenSignature(profile.encoding.yz);
    upside_down_ = layout.upside_down;
    waiting_ = direct_ = learning_rule_ = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    source_ = database::Source::NONE;
    started_ = 0;
#endif
    expected_screen_ = UINT32_MAX;
    rule_ = {};
    if (count && !readings[0].declared) {
      rule_ = {.field = database::Field::MOTION, .format = static_cast<uint32_t>(current_.format),
               .layout = layout.RuleSignature(profile.encoding.yz), .method = "motion.decode"};
      switch (layout.route) {
        case ReadingLayout::Route::DX11: rule_.api = database::Api::DX11; break;
        case ReadingLayout::Route::DX12:
        case ReadingLayout::Route::TAA_DX12: rule_.api = database::Api::DX12; break;
        case ReadingLayout::Route::VULKAN: rule_.api = database::Api::VULKAN; break;
        case ReadingLayout::Route::CARRIER: rule_.route = database::Route::CARRIER; break;
      }
      if (profile.encoding.Direct()) {
        // The matching shader declares both the channel and the reading.
        // It must not inherit an older image-based guess for this texture.
        direct_ = true;
        audit.Carry(count, readings, 0, true);
#if defined(NR_NEXUS_DEV_CONTROL)
        started_ = temporal_backend::xefg_stage_timing::Qpc();
        expected_ = 0;
        origin_ = "shader";
        Report("direct", audit);
#endif
        return;
      }
    }
    if (Lookup(audit, count, readings, true)) return;
    audit.Start(count, readings);
    if (!count || readings[0].declared) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    started_ = temporal_backend::xefg_stage_timing::Qpc();
#endif
    const auto local = current_ == saved_ ? motion_policy::IndexOf(readings, count, reading_) : count;
    const int learned = local < count ? -1 : LearnedReading(current_.format, screen_layout_, count, readings);
    if (local < count || learned >= 0) {
      const auto screen = local < count ? local : static_cast<uint32_t>(learned);
      audit.Hint(TurnedReading(screen, count, readings, upside_down_));
    } else {
      profile.Hint(&audit, format, count, readings, upside_down_, rule_);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    expected_ = audit.Measured();
    origin_ = local < count ? "stream" : learned >= 0 ? "config" : audit.Hinted() ? "engine" : "none";
    Report("start", audit);
#endif
  }

  void Keep(family_policy::Audit& audit, uint32_t count, const family_policy::Hypothesis* readings) noexcept {
    if (direct_ || !audit.FlipKnown() || audit.ByMovers() || audit.Best() >= count || readings[audit.Best()].declared) return;
    saved_ = current_;
    const auto screen = TurnedReading(audit.Best(), count, readings, upside_down_);
    reading_ = readings[screen];
#if defined(NR_NEXUS_DEV_CONTROL)
    Report("proven", audit);
#endif
    KeepLearnedReading(current_.format, screen_layout_, reading_);
    if (!rule_.layout || waiting_) return;
    database::Recipe recipe;
    if (expected_screen_ < count && screen != expected_screen_) {
      family_policy::DescribeHypothesis(readings[expected_screen_], recipe.value, sizeof(recipe.value));
      database::Record(rule_, recipe, database::Evidence::CONTRADICTION);
    }
    family_policy::DescribeHypothesis(reading_, recipe.value, sizeof(recipe.value));
    database::Record(rule_, recipe, database::Evidence::PROVEN);
    expected_screen_ = screen;
    Lookup(audit, count, readings);
  }

  void Add(family_policy::Audit& audit, const family_policy::AuditPair& pair, uint32_t count,
           const family_policy::Hypothesis* readings, std::optional<double> camera_pixels) noexcept {
    if (direct_) return;
    const bool known = audit.FlipKnown();
    const auto before = audit.Best();
    const auto losses = audit.Losses();
    // live.cpp: without a measurement, do not count a neutral image
    // against a known reading. Informative pairs still reach Audit::Add.
    const bool moved = camera_pixels && *camera_pixels >= family_policy::kCameraMovedPixels;
    const auto state = audit.Add(pair, moved);
    if (state == family_policy::AuditState::eRejected || (known && !audit.FlipKnown())) {
#if defined(NR_NEXUS_DEV_CONTROL)
      Report("lost", audit);
#endif
      if (audit.Losses() != losses && expected_screen_ < count
          && expected_screen_ == TurnedReading(before, count, readings, upside_down_)) {
        database::Recipe lost;
        family_policy::DescribeHypothesis(readings[expected_screen_], lost.value, sizeof(lost.value));
        database::Record(rule_, lost, database::Evidence::CONTRADICTION);
        expected_screen_ = UINT32_MAX;
        learning_rule_ = false;
      }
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
    format = MotionReadingFormat(view);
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
    MotionEncoding encoding;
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
    const family_policy::ProofMemory::Texture image{key, width, height, view, layout.Signature(profile.encoding.yz),
                                                    motion_policy::OwnEncoding(profile.family)};
    const bool database_ready = database::Ready();
    const auto rule_layout = (database_ready ? layout.RuleSignature(profile.encoding.yz) : 0);
    uint32_t index = 0;
    for (uint32_t i = 0; i < entries_.size(); ++i) {
      const auto& one = entries_[i];
      // One texture may alternate between two pass shapes. Reuse both
      // audits without carrying a confirmed decoder to the other pass.
      if (one.ticket && one.image.key == key && one.partner == partner && one.encoding == profile.encoding
          && (!database_ready || !one.count || one.learned.Rule().layout == rule_layout)) {
        index = i;
        break;
      }
      if (one.last < entries_[index].last) index = i;
    }
    active_ = index;
    auto& item = entries_[index];
    const auto& was = item.image;
    const bool same = was.key == key && item.partner == partner && item.encoding == profile.encoding
                      && was.width == width && was.height == height
                      && was.format == view && was.own == image.own
                      && family_policy::LayoutMemory::Follows(true, was.layout, image.layout)
                      && (database_ready ? !item.count || item.learned.Rule().layout == rule_layout
                                         : profile.encoding.Direct() || !item.learned.Direct());
    if (!same) {
      item = {};
      item.image = image;
      item.encoding = profile.encoding;
      item.partner = partner;
      item.ticket = ++serial_;
      item.count = profile.Build(format, item.readings);
      item.learned = suggestion;
      item.learned.Start(profile, item.audit, format, item.count, item.readings, layout, view);
    } else {
      if (item.learned.Waiting() && database_ready) {
        const bool proven = item.audit.FlipKnown() && !item.audit.ByMovers();
        item.learned.Lookup(item.audit, item.count, item.readings);
        if (proven) {
          item.learned.Keep(item.audit, item.count, item.readings);
        }
      }
      if (profile.family != motion_policy::Family::eNone && !item.audit.Hinted()
          && item.audit.State() == family_policy::AuditState::eLearning) {
        // Engine evidence can arrive after the first scene.
        profile.Hint(&item.audit, format, item.count, item.readings, layout.upside_down, item.learned.Rule());
      }
    }
    // Promotion takes effect on the frame that actually binds the winner.
    if (!item.learned.Direct() && resources_.Take(key, width, height, format, image.layout, sequence, item.audit)) {
      item.learned.Keep(item.audit, item.count, item.readings);
      if (item.audit.FlipKnown() && !item.audit.ByMovers()) suggestion = item.learned;
    }
    if (missing_.key.layout && (!item.learned.Matches(missing_.key) || item.audit.State() == family_policy::AuditState::eProven)) {
      missing_.Clear();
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
        // The image audit exhausted its informative pairs. A pause,
        // failed lookup or delayed result for a retired layout says nothing.
        const auto* rule = item.learned.LearningRule();
        if (rule && !missing_.key.layout && Current().learned.Matches(*rule)
            && Current().audit.State() != family_policy::AuditState::eProven) {
          missing_.key = *rule;
          database::Record(*rule, {}, database::Evidence::MISSING);
        }
        if (feedback_.key && feedback_.key != item.image.key) feedback_.other_rejected = feedback_.key;
        feedback_.key = item.image.key;
        feedback_.sequence = frame;
      } else if (item.audit.State() == family_policy::AuditState::eProven) {
        if (missing_.key.layout && item.learned.Matches(missing_.key)) {
          missing_.Clear();
        }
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
    if (!owner || owner->learned.Direct() || !fields.count || !main.compared) return;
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

  bool TakeFeedback(bridge::MotionFeedback& result, uint64_t sequence = 0, uint64_t* direct_motion = nullptr) noexcept {
    if (direct_motion) *direct_motion = 0;
    const auto& current = Current();
    if (!sequence) sequence = current.last;
    if (std::exchange(reported_, sequence) != sequence && current.audit.State() == family_policy::AuditState::eProven) {
      feedback_.standing_motion = current.image.key;
      if (current.learned.Direct() && !feedback_.accepted_motion && !feedback_.key && !feedback_.other_rejected) {
        feedback_.accepted_motion = current.image.key;
        if (direct_motion) *direct_motion = current.image.key;
      }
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
    const bool direct = Current().learned.Direct();
    uint32_t active = 1;
    bool seed = false, other_audit = false;
    for (const auto& item : entries_) {
      if (&item == &Current() || !item.ticket || sequence - item.last >= entries_.size()) continue;
      ++active;
      if (item.learned.Direct() || !item.count) continue;
      other_audit = true;
      seed |= item.Learning() && !item.paused;
    }
    // A rotating, still unknown attachment may need this colour as its
    // previous frame. Never compare the direct attachment itself.
    if (direct && !other_audit) return {};
    const auto phase = sequence % family_policy::kWatchEveryFrames;
    return {seed || phase < active, !direct && phase && phase <= active, active > 1};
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
  // A notice belongs to this live output, never to the copied learning
  // suggestion. Its lifetime ends with the layout, reset or stream.
  struct Missing {
    database::Key key;
    Missing() = default;
    Missing(Missing&& other) noexcept : key(std::exchange(other.key, {})) {}
    Missing& operator=(Missing&& other) noexcept {
      Clear();
      key = std::exchange(other.key, {});
      return *this;
    }
    ~Missing() { Clear(); }
    void Clear() noexcept {
      if (key.layout) {
        database::Record(std::exchange(key, {}), {}, database::Evidence::AVAILABLE);
      }
    }
  } missing_;
  family_policy::ResourceAudit resources_;
  bridge::MotionFeedback feedback_;
  uint64_t reported_ = 0;
  std::array<Entry, 4> entries_{};
  uint32_t active_ = 0;
  uint64_t serial_ = 0;
};

}  // namespace renodx::addons::dlss5::scene_feed
