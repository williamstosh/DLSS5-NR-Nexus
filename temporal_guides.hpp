/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

#include "output_framerate.hpp"
#include "present_frame_policy.hpp"

namespace renodx::addons::dlss5::temporal_guides {

namespace frame_policy = internal::present_frame_policy;

enum class Origin : uint8_t { UNKNOWN,
                              NEUTRAL,
                              NATIVE,
                              ESTIMATED };
enum class ClockKind : uint8_t { OBSERVED,
                                 MEDIA_PTS };
enum class Policy : uint8_t { ALLOW_ESTIMATED,
                              REQUIRE_NATIVE,
                              NEUTRAL_ONLY };
enum class Content : uint8_t { APPLICATION,
                               MEDIA,
                               GENERATED,
                               REPEATED };
enum class Observation : uint8_t { INVALID,
                                   NEW_FRAME,
                                   REPEATED,
                                   STALE,
                                   GENERATED };
enum class Encoding : uint8_t { SDR,
                                SCRGB,
                                PQ };

struct Rect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
  bool operator==(const Rect&) const = default;
};

struct Time {
  int64_t ticks = 0;
  uint32_t numerator = 1;
  uint32_t denominator = 1'000'000'000;
  ClockKind kind = ClockKind::OBSERVED;
  uintptr_t clock = 0;

  std::optional<long double> Seconds() const {
    if (numerator == 0 || denominator == 0) return std::nullopt;
    return static_cast<long double>(ticks) * numerator / denominator;
  }
};

struct Frame {
  output_framerate::OutputIdentity output;
  frame_policy::Frame source;
  Time time;
  Rect region;
  Encoding encoding = Encoding::SDR;
  Content content = Content::APPLICATION;
  bool discontinuity = false;
};

inline bool Known(const Frame& frame) {
  return frame.output && frame_policy::Known(frame.source)
         && frame.region.width != 0 && frame.region.height != 0 && frame.time.Seconds().has_value();
}

inline bool SameContent(const Frame& first, const Frame& second) {
  return first.output == second.output && frame_policy::SameProducer(first.source, second.source)
         && first.source.sequence == second.source.sequence;
}

inline bool SameSequence(const Frame& first, const Frame& second) {
  return first.output == second.output && frame_policy::SameProducer(first.source, second.source)
         && first.encoding == second.encoding && first.region == second.region
         && first.time.kind == second.time.kind && first.time.clock == second.time.clock;
}

struct Pair {
  Frame previous;
  Frame current;
  bool continuous = false;
};

// Present observations can include waits on the output queue.
inline float SourceIntervalMs(const Pair& pair) {
  if (!pair.continuous || pair.current.time.kind != ClockKind::MEDIA_PTS) return 0.f;
  const auto previous = pair.previous.time.Seconds();
  const auto current = pair.current.time.Seconds();
  if (!previous || !current || *current <= *previous) return 0.f;
  return static_cast<float>((*current - *previous) * 1000.L);
}

// Owned by a single output's source adapter. NR passes and physical Presents
// consume its current pair without advancing it.
struct Sequence {
  Pair pair;
  uint64_t accepted = 0;

  Observation Observe(const Frame& frame) {
    if (!Known(frame)) return Observation::INVALID;
    if (frame.content == Content::GENERATED) return Observation::GENERATED;
    if (frame.content == Content::REPEATED) return Observation::REPEATED;
    if (Known(pair.current) && SameContent(pair.current, frame)) return Observation::REPEATED;
    frame_policy::Clock classification{.frame = pair.current.source};
    if (Known(pair.current) && frame_policy::SameProducer(pair.current.source, frame.source)
        && pair.current.output == frame.output
        && frame_policy::Classify(classification, frame.source) == frame_policy::Claim::STALE) {
      return Observation::STALE;
    }
    const bool same_sequence = Known(pair.current) && SameSequence(pair.current, frame);
    const auto previous_time = pair.current.time.Seconds();
    const auto current_time = frame.time.Seconds();
    pair.previous = pair.current;
    pair.current = frame;
    pair.continuous = same_sequence && !frame.discontinuity && previous_time && current_time
                      && *current_time > *previous_time;
    ++accepted;
    return Observation::NEW_FRAME;
  }

  void Reset() { pair = {}; }
};

struct Signal {
  Origin origin = Origin::UNKNOWN;
  Frame frame;
  Rect region;
  bool ready = false;
};

inline bool Current(const Signal& signal, const Frame& frame) {
  return signal.ready && signal.origin != Origin::UNKNOWN && Known(frame)
         && SameContent(signal.frame, frame) && signal.region == frame.region;
}

struct Signals {
  Signal motion;
  Signal depth;
};

struct Demand {
  Policy nr_policy = Policy::ALLOW_ESTIMATED;
  bool nr = false;
  bool fg = false;
  bool fg_motion = true;
  bool fg_depth = true;
};

struct Selection {
  Origin motion = Origin::NEUTRAL;
  Origin depth = Origin::NEUTRAL;
  bool usable = true;
};

inline Selection Select(const Frame& frame, const Signals& native, const Signals& estimated, Policy policy) {
  Selection selection;
  if (policy == Policy::NEUTRAL_ONLY) return selection;
  const auto choose = [&](const Signal& actual, const Signal& inferred) {
    if (actual.origin == Origin::NATIVE && Current(actual, frame)) return Origin::NATIVE;
    if (policy == Policy::ALLOW_ESTIMATED && inferred.origin == Origin::ESTIMATED && Current(inferred, frame)) {
      return Origin::ESTIMATED;
    }
    return Origin::NEUTRAL;
  };
  selection.motion = choose(native.motion, estimated.motion);
  selection.depth = choose(native.depth, estimated.depth);
  selection.usable = policy != Policy::REQUIRE_NATIVE
                     || (selection.motion == Origin::NATIVE && selection.depth == Origin::NATIVE);
  return selection;
}

inline Selection Missing(const Frame& frame, const Signals& native, const Demand& demand) {
  const bool optional_nr = demand.nr && demand.nr_policy == Policy::ALLOW_ESTIMATED;
  return {.motion = ((optional_nr || (demand.fg && demand.fg_motion)) && !(native.motion.origin == Origin::NATIVE && Current(native.motion, frame))
                         ? Origin::ESTIMATED
                         : Origin::UNKNOWN),
          .depth = ((optional_nr || (demand.fg && demand.fg_depth)) && !(native.depth.origin == Origin::NATIVE && Current(native.depth, frame))
                        ? Origin::ESTIMATED
                        : Origin::UNKNOWN),
          .usable = optional_nr || demand.fg};
}

struct Motion {
  float x = 0.f, y = 0.f;
};

// The field is current -> previous in analysis-image pixels. The grid spacing
// determines where samples live, and is not another multiplier on displacement.
inline Motion ScaleMotion(Motion motion, uint32_t analysis_width, uint32_t analysis_height,
                          uint32_t consumer_width, uint32_t consumer_height) {
  if (analysis_width == 0 || analysis_height == 0 || !std::isfinite(motion.x) || !std::isfinite(motion.y)) return {};
  return {.x = motion.x * static_cast<float>(consumer_width) / analysis_width,
          .y = motion.y * static_cast<float>(consumer_height) / analysis_height};
}

struct Projection {
  float near_plane = 0.1f;
  float far_plane = 1000.f;
  float vertical_fov = 1.0471975512f;
  bool inverted = true;
};

inline std::optional<float> DeviceDepth(float relative_inverse_depth, const Projection& projection) {
  if (!std::isfinite(relative_inverse_depth) || !std::isfinite(projection.near_plane)
      || !std::isfinite(projection.far_plane) || projection.near_plane <= 0.f
      || projection.far_plane <= projection.near_plane) return std::nullopt;
  const double u = std::clamp(static_cast<double>(relative_inverse_depth), 0., 1.);
  const double n = projection.near_plane, f = projection.far_plane;
  const double inverse_z = (1. - u) / f + u / n;
  const double depth = std::clamp(f / (f - n) - f * n * inverse_z / (f - n), 0., 1.);
  return static_cast<float>(projection.inverted ? 1. - depth : depth);
}

struct ColorVersion {
  Frame frame;
  uint64_t version = 0;
  bool edited = false;
};

inline bool Matches(const ColorVersion& color, const Frame& frame) {
  return color.version != 0 && SameContent(color.frame, frame);
}

struct DisplaySlot {
  long double content_seconds = 0.;
  long double display_seconds = 0.;
  float fraction = 0.f;
};

inline std::optional<DisplaySlot> Interpolate(const Pair& pair, float fraction,
                                              long double clock_offset, long double now,
                                              long double ready_at) {
  if (!pair.continuous || !std::isfinite(fraction) || fraction <= 0.f || fraction >= 1.f) return std::nullopt;
  const auto first = pair.previous.time.Seconds();
  const auto second = pair.current.time.Seconds();
  if (!first || !second || *second <= *first) return std::nullopt;
  const auto content_time = *first + (*second - *first) * fraction;
  const auto display_time = content_time + clock_offset;
  if (display_time < now || ready_at > display_time) return std::nullopt;
  return DisplaySlot{.content_seconds = content_time, .display_seconds = display_time, .fraction = fraction};
}

}  // namespace renodx::addons::dlss5::temporal_guides
