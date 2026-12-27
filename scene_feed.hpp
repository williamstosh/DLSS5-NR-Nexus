/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include "scene_availability.hpp"
#include "temporal_backend_api.hpp"
#include "temporal_guides.hpp"

namespace renodx::addons::dlss5::scene_feed {

using temporal_guides::Frame;
using temporal_guides::Policy;
using temporal_guides::Rect;
using output_framerate::OutputIdentity;

enum class Source : uint8_t { NONE, GAME, DISCOVERED, RECONSTRUCTED, AMD, NVOF, PLANE, NEUTRAL };
enum class Consumer : uint8_t { NR, SR, FG, GUIDES, GAME_TAA };

constexpr const char* Name(Source source) {
  switch (source) {
    case Source::GAME: return "game";
    case Source::DISCOVERED: return "discovered";
    case Source::RECONSTRUCTED: return "reconstructed";
    case Source::AMD: return "amd";
    case Source::NVOF: return "nvof";
    case Source::PLANE: return "plane";
    case Source::NEUTRAL: return "neutral";
    default: return "none";
  }
}

constexpr bool Native(Source source) {
  return source == Source::GAME || source == Source::DISCOVERED;
}

// NRPresentGuides is the persisted encoding, including explicit values in old slots.
// Decode it independently of which stage owns the NR read.
constexpr Policy NrPolicy(uint32_t value) {
  return value == 1 ? Policy::REQUIRE_NATIVE
       : value == 2 ? Policy::NEUTRAL_ONLY : Policy::ALLOW_ESTIMATED;
}

struct NrInputs {
  bool usable = false;
  Source motion = Source::NONE;
  Source depth = Source::NONE;
};

constexpr Source NrFallbackDepth(Policy policy) {
  return policy == Policy::NEUTRAL_ONLY ? Source::NEUTRAL : Source::PLANE;
}

// The owner supplies only fields valid at this read point. A neutral choice
// affects NR's private bindings, never the resources given to the game's SR.
constexpr NrInputs SelectNr(Policy policy, Source motion, Source depth, bool prefer_estimated = false) {
  if (policy == Policy::NEUTRAL_ONLY) return {true, Source::NEUTRAL, Source::NEUTRAL};
  if (policy == Policy::REQUIRE_NATIVE && !Native(motion)) return {};
  const bool flow = motion == Source::AMD || motion == Source::NVOF;
  const bool use_motion = flow || ((policy == Policy::REQUIRE_NATIVE || !prefer_estimated)
                                   && (Native(motion) || motion == Source::RECONSTRUCTED));
  return {true, use_motion ? motion : Source::NEUTRAL,
          Native(depth) || depth == Source::RECONSTRUCTED ? depth : NrFallbackDepth(policy)};
}

constexpr Source MotionSource(temporal_backend::MotionSourceDx12 value) {
  using enum temporal_backend::MotionSourceDx12;
  switch (value) {
    case NATIVE: return Source::GAME;
    case AMD_ESTIMATED: return Source::AMD;
    case NV_ESTIMATED: return Source::NVOF;
    default: return Source::NONE;
  }
}

// The GPU view is a subrect of an allocation. Its extent may differ from
// both the source color and the field's displacement units.
struct Mapping {
  Rect view;
  uint32_t width = 0, height = 0;

  explicit operator bool() const {
    return view.width && view.height && view.width <= width && view.height <= height
        && view.x <= width - view.width && view.y <= height - view.height;
  }

  bool BindMotion(temporal_backend::FrameDx12* frame, ID3D12Resource* motion,
                  float scale_x, float scale_y, bool jittered) const {
    if (!*this || !motion || !std::isfinite(scale_x) || !std::isfinite(scale_y)
        || scale_x == 0.f || scale_y == 0.f || (jittered && !frame->native_jitter_known)) return false;
    frame->native_motion = motion;
    frame->motion_view_scale_x = static_cast<float>(view.width) / width;
    frame->motion_view_scale_y = static_cast<float>(view.height) / height;
    frame->motion_view_offset_x = static_cast<float>(view.x) / width;
    frame->motion_view_offset_y = static_cast<float>(view.y) / height;
    frame->motion_to_uv_x = scale_x / view.width;
    frame->motion_to_uv_y = scale_y / view.height;
    frame->motion_includes_jitter = jittered;
    return true;
  }

  bool BindDepth(temporal_backend::FrameDx12* frame, ID3D12Resource* depth, bool inverted) const {
    if (!*this || !depth) return false;
    frame->native_depth = depth;
    frame->native_depth_inverted = inverted;
    frame->depth_view_scale_x = static_cast<float>(view.width) / width;
    frame->depth_view_scale_y = static_cast<float>(view.height) / height;
    frame->depth_view_offset_x = static_cast<float>(view.x) / width;
    frame->depth_view_offset_y = static_cast<float>(view.y) / height;
    return true;
  }
};

// A color-only generator never contributes a guide request. A Present SR
// consumer may need its own flow even when another reader can use game MV.
struct Demand {
  bool nr = false;
  Policy nr_policy = Policy::ALLOW_ESTIMATED;
  bool sr = false;
  bool fg = false;
  bool allow_estimation = false;
  bool prefer_estimated_motion = false;
  bool sr_requires_flow = false;

  bool NeedsNrData() const { return nr && nr_policy != Policy::NEUTRAL_ONLY; }
  bool Any() const { return NeedsNrData() || sr || fg; }
  bool WantsGameMotion() const {
    if (nr && nr_policy == Policy::REQUIRE_NATIVE) return true;
    return (NeedsNrData() || fg || (sr && !sr_requires_flow)) && !(allow_estimation && prefer_estimated_motion);
  }
};

// Supplied at the API's actual read point, after associating the view and
// checking recording, ordering, resource lifetime and encoding per field.
// An intermediate accepted for one reader need not prove FG suitability.
struct Evidence {
  bool motion = false;
  bool depth = false;
  bool jitter = false;
  bool exact_view = false;
  Source motion_source = Source::GAME;
  Source depth_source = Source::GAME;
  bool confirmed_absent = false;
};

struct Plan {
  Demand demand;
  Evidence evidence;
  bool native_motion = false;
  bool native_depth = false;
  bool reconstructed_motion = false;
  bool estimate_motion = false;
  bool reliable_pair = false;
  bool nr_usable = false;
  bool forced_flow = false;
  Availability availability = Availability::UNKNOWN;
};

inline Plan Resolve(const Frame& frame, Demand demand, Evidence evidence) {
  Plan plan{.demand = demand};
  if (!temporal_guides::Known(frame) || frame.content == temporal_guides::Content::GENERATED
      || frame.content == temporal_guides::Content::REPEATED) return plan;
  // The media owner has identified a decoded picture. Game guides cannot
  // belong to this base. A missing match on a game frame is inconclusive.
  if (frame.content == temporal_guides::Content::MEDIA) evidence = {.confirmed_absent = true};
  plan.evidence = evidence;
  const bool motion = evidence.motion && Native(evidence.motion_source);
  const bool depth = evidence.depth && Native(evidence.depth_source);
  const bool guided = demand.Any();
  // A single base may need two motions. Required applies to NR alone. An
  // explicit flow preference can still apply to FG on the same submission.
  const bool optional = (demand.nr && demand.nr_policy == Policy::ALLOW_ESTIMATED)
      || demand.fg || (demand.sr && !demand.sr_requires_flow);
  plan.forced_flow = optional && demand.allow_estimation && demand.prefer_estimated_motion;
  plan.native_motion = motion && demand.WantsGameMotion();
  plan.reconstructed_motion = evidence.motion && evidence.motion_source == Source::RECONSTRUCTED
      && optional && !plan.forced_flow && !frame.discontinuity;
  plan.native_depth = depth && guided;
  plan.estimate_motion = demand.allow_estimation && (plan.forced_flow || (demand.sr && demand.sr_requires_flow)
      || (optional && !plan.native_motion && !plan.reconstructed_motion));
  plan.nr_usable = demand.nr && SelectNr(demand.nr_policy,
      plan.native_motion ? evidence.motion_source : Source::NONE,
      plan.native_depth ? evidence.depth_source : Source::NONE).usable;
  plan.reliable_pair = motion && depth && evidence.jitter && evidence.exact_view && !frame.discontinuity;
  if (plan.reliable_pair) {
    plan.availability = Availability::VALID;
  } else if (motion != depth || plan.reconstructed_motion) {
    plan.availability = Availability::PARTIAL;
  } else if (!motion && !depth && evidence.confirmed_absent) {
    plan.availability = Availability::ABSENT;
  } else if (guided || motion || depth) {
    plan.availability = Availability::INSUFFICIENT;
  }
  return plan;
}

struct Receipt {
  uint64_t sequence = 0, count = 0;
  Source motion = Source::NONE, depth = Source::NONE;
};

inline constexpr int64_t MAX_AGE_NS = 250'000'000;

struct ObservedBase {
  uint64_t sequence = 0;
  int64_t observed_ns = 0;
};

// Metadata only. The API owner retains every resource, fence and lifetime.
// Nothing in this history authorizes a resource read or an FG route change.
struct Snapshot {
  Frame frame;
  uint64_t epoch = 0;
  int64_t observed_ns = 0;
  Plan plan;
  std::array<Receipt, 5> consumers{};
  std::array<ObservedBase, temporal_backend::RING_SIZE> bases{};

  // Advancing after a long pause must not refresh a previous reader's age.
  bool Recent(Consumer reader, int64_t now_ns) const {
    const auto sequence = consumers[static_cast<size_t>(reader)].sequence;
    const auto& base = bases[sequence % bases.size()];
    return sequence && sequence == base.sequence && now_ns >= base.observed_ns && now_ns - base.observed_ns <= MAX_AGE_NS;
  }

  // The conditional GPU writer can complete after this output has advanced.
  // Only its own history can confirm delivery or fallback on that frame.
  bool LatestGameTaa() const {
    const auto sequence = consumers[static_cast<size_t>(Consumer::GAME_TAA)].sequence;
    return sequence && sequence > consumers[static_cast<size_t>(Consumer::SR)].sequence
        && sequence <= frame.source.sequence && Recent(Consumer::GAME_TAA, observed_ns);
  }
};

struct Diagnostics {
  std::shared_mutex mutex;
  std::array<Snapshot, temporal_backend::RING_SIZE> outputs{};
};

inline Diagnostics diagnostics;

inline void Observe(const Frame& frame, uint64_t epoch, const Plan& plan, int64_t now_ns) {
  if (!epoch || now_ns <= 0 || !temporal_guides::Known(frame)
      || frame.content == temporal_guides::Content::GENERATED || frame.content == temporal_guides::Content::REPEATED) return;
  const std::unique_lock lock(diagnostics.mutex);
  auto& outputs = diagnostics.outputs;
  auto it = std::ranges::find_if(outputs, [&](const Snapshot& slot) { return slot.frame.output == frame.output; });
  if (it == outputs.end()) {
    it = std::ranges::min_element(outputs, {}, &Snapshot::observed_ns);
    *it = {};
  }
  auto& slot = *it;
  if (slot.observed_ns > now_ns) return;
  if (slot.epoch != epoch || !temporal_guides::SameSequence(slot.frame, frame) || frame.discontinuity) {
    slot = {};
  } else if (temporal_guides::frame_policy::Classify({.frame = slot.frame.source}, frame.source)
             != temporal_guides::frame_policy::Claim::NEW_FRAME) {
    return;
  }
  const bool had_pair = slot.plan.reliable_pair || slot.plan.availability == Availability::LOST;
  slot.frame = frame;
  slot.epoch = epoch;
  slot.observed_ns = now_ns;
  slot.plan = plan;
  if (had_pair && !plan.reliable_pair && plan.availability != Availability::ABSENT) {
    slot.plan.availability = Availability::LOST;
  }
  slot.bases[frame.source.sequence % slot.bases.size()] = {frame.source.sequence, now_ns};
}

// Actual resource ordering is sometimes known only at the SR/NR/FG read
// site. Never infer a verified pair by combining two partial observations.
inline void Refine(const OutputIdentity& output, uint64_t epoch, uint64_t sequence, Evidence current) {
  if (!output || !sequence || !epoch) return;
  const std::unique_lock lock(diagnostics.mutex);
  for (auto& slot : diagnostics.outputs) {
    if (slot.frame.output != output || slot.epoch != epoch || slot.frame.source.sequence != sequence
        || slot.frame.content != temporal_guides::Content::APPLICATION) continue;
    const auto& prior = slot.plan.evidence;
    if (auto verified = Resolve(slot.frame, slot.plan.demand, current); verified.reliable_pair) {
      // Upgrade a verified pair as a unit, never by splicing unrelated views.
      if (!slot.plan.reliable_pair || (current.motion_source == Source::GAME && current.depth_source == Source::GAME)) {
        slot.plan = verified;
      }
      return;
    }
    if (slot.plan.reliable_pair) return;
    const auto rank = [](Source source) {
      return source == Source::GAME ? 3 : source == Source::DISCOVERED ? 2 : source == Source::RECONSTRUCTED ? 1 : 0;
    };
    if (prior.motion && (!current.motion || rank(prior.motion_source) > rank(current.motion_source))) {
      current.motion = true;
      current.motion_source = prior.motion_source;
      current.exact_view = false;
    }
    if (prior.depth && (!current.depth || rank(prior.depth_source) > rank(current.depth_source))) {
      current.depth = true;
      current.depth_source = prior.depth_source;
      current.exact_view = false;
    }
    const bool lost = slot.plan.availability == Availability::LOST;
    slot.plan = Resolve(slot.frame, slot.plan.demand, current);
    if (lost && !slot.plan.reliable_pair && slot.plan.availability != Availability::ABSENT) {
      slot.plan.availability = Availability::LOST;
    }
    return;
  }
}

inline void Record(const OutputIdentity& output, uint64_t epoch, uint64_t sequence,
                   Consumer consumer, Source motion, Source depth) {
  if (!output || !sequence || !epoch) return;
  const std::unique_lock lock(diagnostics.mutex);
  for (auto& slot : diagnostics.outputs) {
    if (slot.frame.output != output || slot.epoch != epoch
        || slot.bases[sequence % slot.bases.size()].sequence != sequence) continue;
    auto& receipt = slot.consumers[static_cast<size_t>(consumer)];
    if (receipt.sequence > sequence && slot.frame.source.sequence != sequence) return;
    receipt = {.sequence = sequence, .count = receipt.count + (receipt.sequence != sequence),
               .motion = motion, .depth = depth};
    return;
  }
}

inline Snapshot Read(const OutputIdentity& output) {
  const std::shared_lock lock(diagnostics.mutex);
  for (const auto& slot : diagnostics.outputs) {
    if (slot.frame.output == output) return slot;
  }
  return {};
}

inline Availability AvailabilityAt(const Snapshot& slot, int64_t now_ns) {
  if (!slot.frame.output || slot.observed_ns <= 0 || now_ns < slot.observed_ns) return Availability::UNKNOWN;
  if (now_ns - slot.observed_ns <= MAX_AGE_NS) return slot.plan.availability;
  return slot.plan.reliable_pair || slot.plan.availability == Availability::LOST ? Availability::LOST : Availability::UNKNOWN;
}

inline bool HasReliableNativePair(const OutputIdentity& output, int64_t now_ns) {
  return AvailabilityAt(Read(output), now_ns) == Availability::VALID;
}

inline void Forget(const OutputIdentity& output) {
  if (!output) return;
  const std::unique_lock lock(diagnostics.mutex);
  for (auto& slot : diagnostics.outputs) {
    if (slot.frame.output == output) slot = {};
  }
}

}  // namespace renodx::addons::dlss5::scene_feed
