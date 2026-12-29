/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include "scene_availability.hpp"
#include "temporal/dev_xefg_stage_timing.hpp"
#include "temporal/scene_options.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "temporal/scene_rule.hpp"
#endif
#include "temporal_backend_api.hpp"
#include "temporal_guides.hpp"

namespace renodx::addons::dlss5::internal {
#if defined(NR_NEXUS_DEV_CONTROL) || defined(NR_NEXUS_TEST_SCENE_INPUTS)
// Process-local comparisons only. Neither INI nor a player preset can set it.
inline std::atomic_uint32_t scene_motion_comparison{0};
#endif
}  // namespace renodx::addons::dlss5::internal

namespace renodx::addons::dlss5::scene_feed {

using temporal_guides::Frame;
using temporal_guides::Rect;
using output_framerate::OutputIdentity;

// This switch belongs to discovery. SDK imports, flow, and the FG input
// protocol keep their own owners. Never reuse a candidate across off/on.
inline std::atomic_uint64_t discovery_generation{1};

inline uint64_t Generation() noexcept { return discovery_generation.load(std::memory_order_acquire); }

// Optional Scene Feed metadata accompanies a delivered base. Toggling
// discovery invalidates this estimate only, never the application's guides.
inline const temporal_backend::SceneGeneratorCameraDx12& GeneratorCamera(
    const temporal_backend::SceneGeneratorCameraDx12& value) noexcept {
  static const temporal_backend::SceneGeneratorCameraDx12 empty{};
  return Enabled() && value.discovery_generation == Generation() ? value : empty;
}

inline void SupplyGeneratorLens(temporal_backend::SceneGeneratorCameraDx12& camera, float focal) noexcept {
  using Source = temporal_backend::GeneratorCameraSourceDx12;
  if (!(focal > 0.f) || !std::isfinite(focal) || !Enabled()) return;
  if (camera.discovery_generation && camera.discovery_generation != Generation()) camera = {};
  if (camera.lens == Source::CONFIGURED) return;
  camera.discovery_generation = Generation();
  camera.vertical_fov = 2.f * std::atan(1.f / focal);
  camera.lens = Source::GAME;
}

inline bool UsePictureMotion() noexcept {
#if defined(NR_NEXUS_DEV_CONTROL) || defined(NR_NEXUS_TEST_SCENE_INPUTS)
  if (internal::scene_motion_comparison.load(std::memory_order_relaxed) != 0) return false;
#endif
  return Enabled();
}

#if defined(NR_NEXUS_DEV_CONTROL)
// Process totals. Binding a field and publishing a clean image are
// different observations from SDK evaluation or a displayed frame.
struct RefinementCounts {
  std::atomic_uint64_t picture_requests{0}, layered_bindings{0};
  std::atomic_uint64_t hudless_submissions{0}, standing_submissions{0};
  std::atomic_uint64_t masked_submissions{0}, masked_compositions{0};

  void Bound(bool used, const temporal_backend::SceneCompositionDx12& result) noexcept {
    if (used && result.layered) layered_bindings.fetch_add(1, std::memory_order_relaxed);
  }
};
inline RefinementCounts refinements;
#endif

// Resolve the player's setting in the add-on. The companion has its own
// module statics. Never retry a failed recording through a second export.
template <typename Api>
inline bool RecordSceneComposition(const Api& api, void* owner, const temporal_backend::FrameDx12* frame,
    const temporal_backend::SceneMotionDx12* scene, uint64_t discovery_generation,
    temporal_backend::SceneCompositionDx12* output, const temporal_backend::SparseMotionDx12* sparse,
    temporal_backend::CompositionSourceDx12 source, uint32_t source_flags = 0) noexcept {
  if (api.record_scene_compose_options) {
    const uint32_t flags = source_flags | (PictureLayers() ? temporal_backend::SCENE_COMPOSE_PICTURE_LAYERS : 0u);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (flags & temporal_backend::SCENE_COMPOSE_PICTURE_LAYERS) {
      refinements.picture_requests.fetch_add(1, std::memory_order_relaxed);
    }
#endif
    return api.record_scene_compose_options(owner, frame, scene, discovery_generation, output, sparse, source, flags);
  }
  return api.record_scene_compose && api.record_scene_compose(owner, frame, scene, discovery_generation, output, sparse, source);
}

inline void SetEnabled(bool value) noexcept {
  if (enabled.exchange(value, std::memory_order_acq_rel) != value) {
    discovery_generation.fetch_add(1, std::memory_order_release);
  }
}

enum class Source : uint8_t { NONE, GAME, DISCOVERED, RECONSTRUCTED, AMD, NVOF, PLANE, NEUTRAL };
enum class Consumer : uint8_t { NR, SR, FG, GUIDES, GAME_TAA };
inline constexpr std::array CONSUMER_NAMES{"nr", "sr", "fg", "guides", "game_taa"};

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

struct Inputs {
  bool usable = false;
  Source motion = Source::NONE;
  Source depth = Source::NONE;
};

// Only submit candidates already matched to the consumer's frame, view and
// coordinate system. An explicit flow preference leaves depth untouched.
// NR tolerates missing fields. Other readers must opt in to a plane locally
// and cannot acquire a synthetic motion vector from another consumer.
constexpr Inputs Select(Consumer consumer, Source motion, Source depth, bool prefer_estimated = false) {
  const bool flow = motion == Source::AMD || motion == Source::NVOF;
  if (!flow && (prefer_estimated || (!Native(motion) && motion != Source::RECONSTRUCTED))) motion = Source::NONE;
  if (!Native(depth) && depth != Source::RECONSTRUCTED && depth != Source::PLANE) depth = Source::NONE;
  if (consumer == Consumer::NR) {
    if (motion == Source::NONE) motion = Source::NEUTRAL;
    if (depth == Source::NONE) depth = Source::PLANE;
  }
  return {motion != Source::NONE && depth != Source::NONE, motion, depth};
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

// A color-only generator contributes no guide request. An in-engine SR
// call cannot consume motion estimated later at Present.
struct Demand {
  bool nr = false;
  bool sr = false;
  bool fg = false;
  bool allow_estimation = false;
  bool prefer_estimated_motion = false;
  bool sr_at_present = false;

  bool Any() const { return nr || sr || fg; }
  bool WantsGameMotion() const {
    return Any() && !(allow_estimation && prefer_estimated_motion);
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
#if defined(NR_NEXUS_DEV_CONTROL)
  database::RuleUses rules;
#endif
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
  plan.forced_flow = guided && demand.allow_estimation && demand.prefer_estimated_motion;
  plan.native_motion = motion && demand.WantsGameMotion();
  // The producer already matched the game's history. A reader can reset
  // its own history without replacing that frame's de-jittered motion.
  plan.reconstructed_motion = evidence.motion && evidence.motion_source == Source::RECONSTRUCTED
      && demand.WantsGameMotion();
  plan.native_depth = depth && guided;
  // An in-engine SR call has already read its inputs by Present. A missing
  // motion proof for later readers cannot trigger flow for that call.
  plan.estimate_motion = demand.allow_estimation && (demand.nr || demand.fg || (demand.sr && demand.sr_at_present))
      && !plan.native_motion && !plan.reconstructed_motion;
  plan.nr_usable = demand.nr;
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

struct SrSize {
  uint32_t render_width = 0, render_height = 0, output_width = 0, output_height = 0;

  bool Valid() const {
    return render_width && render_height && render_width <= output_width && render_height <= output_height;
  }
  bool NativeSize() const { return Valid() && render_width == output_width && render_height == output_height; }
};

struct Receipt {
  uint64_t sequence = 0, count = 0;
  Source motion = Source::NONE, depth = Source::NONE;
};

inline constexpr int64_t MAX_AGE_NS = 250'000'000;

struct ObservedBase {
  uint64_t sequence = 0;
  int64_t observed_ns = 0;
  uint32_t width = 0, height = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  database::RuleUses rules;

  // An SDK plane, a camera reconstruction and an optical-flow fallback
  // can each supersede a valid discovery on this very same application base.
  database::RuleUses Consumed(Consumer consumer, Source motion, Source depth) const noexcept {
    if (consumer == Consumer::GAME_TAA) return {};
    database::RuleUses selected;
    if (motion == Source::DISCOVERED) {
      if (rules.motion.layout) selected.motion = rules.motion;
      selected.decode = rules.decode;
    } else if (motion == Source::RECONSTRUCTED && rules.object_input && rules.motion.layout) {
      selected.motion = rules.motion;
      selected.object_input = true;
    }
    if (depth == Source::DISCOVERED && rules.depth.layout) selected.depth = rules.depth;
    return selected;
  }
#endif
};

// Metadata only. The API owner retains every resource, fence and lifetime.
// Nothing in this history authorizes a resource read or an FG route change.
struct Snapshot {
  Frame frame;
  uint64_t epoch = 0;
  int64_t observed_ns = 0;
  Plan plan;
  std::array<Receipt, 5> consumers{};
  std::array<uint64_t, 5> active_since{};
  SrSize sr_size;
  SrSize rejected_input;
  std::array<ObservedBase, temporal_backend::RING_SIZE> bases{};

  // An output can keep advancing for other readers. Preserve historical
  // counters but don't revive an earlier admission after a toggle or a
  // change between an in-game pass and the final output.
  void UpdateReaders(const Demand& next, uint64_t sequence) {
    const std::array active{next.nr, next.sr, next.fg, next.Any(), next.sr && !next.sr_at_present};
    for (size_t index = 0; index < active.size(); ++index) {
      if (!active[index]) {
        active_since[index] = 0;
      } else if (!active_since[index] || (index == static_cast<size_t>(Consumer::SR)
                 && next.sr_at_present != plan.demand.sr_at_present)) {
        active_since[index] = sequence;
      }
    }
  }

  // Advancing after a long pause must not refresh a previous reader's age.
  bool Recent(Consumer reader, int64_t now_ns) const {
    const auto index = static_cast<size_t>(reader);
    const auto sequence = consumers[index].sequence;
    if (!active_since[index] || sequence < active_since[index]) return false;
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
  slot.UpdateReaders(plan.demand, frame.source.sequence);
  slot.plan = plan;
  if (had_pair && !plan.reliable_pair && plan.availability != Availability::ABSENT) {
    slot.plan.availability = Availability::LOST;
  }
  slot.bases[frame.source.sequence % slot.bases.size()] = {
      frame.source.sequence, now_ns, frame.region.width, frame.region.height};
#if defined(NR_NEXUS_DEV_CONTROL)
  slot.bases[frame.source.sequence % slot.bases.size()].rules = plan.evidence.rules;
#endif
}

// Actual resource ordering is sometimes known only at the SR/NR/FG read
// site. Never infer a verified pair by combining two partial observations.
inline void Refine(const OutputIdentity& output, uint64_t epoch, uint64_t sequence, Evidence current) {
  if (!output || !sequence || !epoch) return;
  const std::unique_lock lock(diagnostics.mutex);
  for (auto& slot : diagnostics.outputs) {
    if (slot.frame.output != output || slot.epoch != epoch || slot.frame.source.sequence != sequence
        || slot.frame.content != temporal_guides::Content::APPLICATION) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
    // A Carrier can decode motion after the base has been observed.
    if (current.motion && current.motion_source == Source::DISCOVERED
        && (current.rules.decode.layout || current.rules.decode.start_qpc)) {
      slot.bases[sequence % slot.bases.size()].rules.decode = current.rules.decode;
    }
#endif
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
                   Consumer consumer, Source motion, Source depth, SrSize size = {}) {
  if (!output || !sequence || !epoch) return;
  std::unique_lock lock(diagnostics.mutex);
  for (auto& slot : diagnostics.outputs) {
    if (slot.frame.output != output || slot.epoch != epoch
        || slot.bases[sequence % slot.bases.size()].sequence != sequence) continue;
    auto& receipt = slot.consumers[static_cast<size_t>(consumer)];
    if (receipt.sequence > sequence && slot.frame.source.sequence != sequence) return;
    if (consumer == Consumer::SR) {
      const auto& base = slot.bases[sequence % slot.bases.size()];
      // A Present edit operates at the final input size. In-game sizes
      // belong to the confirmed writer, which may finish several frames late.
      if (slot.plan.demand.sr_at_present && !size.Valid()) {
        size = {base.width, base.height, base.width, base.height};
      }
      slot.sr_size = size;
    } else if (consumer == Consumer::GAME_TAA) {
      slot.rejected_input = size;
    }
    receipt = {.sequence = sequence, .count = receipt.count + (receipt.sequence != sequence),
               .motion = motion, .depth = depth};
#if defined(NR_NEXUS_DEV_CONTROL)
    // Trace the committed consumer fields, including repeated reads of one
    // base frame. The snapshot counter still counts distinct frames.
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      const auto rules = slot.bases[sequence % slot.bases.size()].Consumed(consumer, motion, depth);
      lock.unlock();
      TraceLoggingWrite(trace::Provider(), "SceneConsumer", TraceLoggingLevel(5),
          TraceLoggingUInt64(output.swapchain, "Output"), TraceLoggingUInt64(output.device, "OutputDevice"),
          TraceLoggingUInt64(output.view, "OutputView"), TraceLoggingUInt64(output.generation, "OutputGeneration"),
          TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
          TraceLoggingString(CONSUMER_NAMES[static_cast<size_t>(consumer)], "Consumer"),
          TraceLoggingString(Name(motion), "Motion"), TraceLoggingString(Name(depth), "Depth"),
          TraceLoggingString(rules.motion.layout ? "motion" : "", "MotionField"),
          TraceLoggingString(rules.motion.MethodName(), "MotionMethod"),
          TraceLoggingUInt64(rules.motion.layout, "MotionLayout"),
          TraceLoggingUInt32(rules.motion.format, "MotionFormat"),
          TraceLoggingString(rules.motion.SourceName(), "MotionSource"),
          TraceLoggingBool(rules.motion.direct, "MotionDirect"),
          TraceLoggingBool(rules.object_input, "ObjectInput"),
          TraceLoggingString(rules.depth.layout ? "depth" : "", "DepthField"),
          TraceLoggingString(rules.depth.MethodName(), "DepthMethod"),
          TraceLoggingUInt64(rules.depth.layout, "DepthLayout"),
          TraceLoggingUInt32(rules.depth.format, "DepthFormat"),
          TraceLoggingString(rules.depth.SourceName(), "DepthSource"),
          TraceLoggingBool(rules.depth.direct, "DepthDirect"),
          TraceLoggingString(rules.decode.layout ? "motion" : "", "DecodeField"),
          TraceLoggingString(rules.decode.MethodName(), "DecodeMethod"),
          TraceLoggingUInt64(rules.decode.layout, "DecodeLayout"),
          TraceLoggingUInt32(rules.decode.format, "DecodeFormat"),
          TraceLoggingString(rules.decode.SourceName(), "DecodeSource"),
          TraceLoggingBool(rules.decode.direct, "DecodeDirect"),
          TraceLoggingUInt64(rules.decode.start_qpc, "DecodeStartQpc"),
          TraceLoggingUInt32(size.render_width, "RenderWidth"), TraceLoggingUInt32(size.render_height, "RenderHeight"),
          TraceLoggingUInt32(size.output_width, "OutputWidth"), TraceLoggingUInt32(size.output_height, "OutputHeight"));
    }
#endif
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
