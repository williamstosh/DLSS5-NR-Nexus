/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>

#include "look_accumulation.hpp"
#include "temporal_guides.hpp"

namespace renodx::addons::dlss5::look {

struct AccumulationLayout {
  uint64_t edit_definition = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pass = 0;
  uint32_t color_role = 0;
  uint32_t stage = 0;
  float reference_white = 1.f;
  AccumulationMode mode = AccumulationMode::OFF;
  bool mask = false;
  uint32_t chain_passes = 0;  // Zero for the per-model lattice.
  bool operator==(const AccumulationLayout&) const = default;
};

enum class AccumulationOperation : uint8_t { OBSERVE, TRANSPORT };
enum class AccumulationMotion : uint8_t { NONE, NATIVE, AMD, NVIDIA };

struct AccumulationCandidate {
  uint64_t epoch = 0;
  uint64_t serial = 0;
  uint32_t write_half = 0;
  temporal_guides::Frame frame;
  AccumulationOperation operation = AccumulationOperation::OBSERVE;
  AccumulationMotion origin = AccumulationMotion::NONE;
  bool read_prior = false;
  uint32_t read_version = 0;
  uint32_t write_version = 0;
  float history_weight = 0.f;
};

inline bool NextAccumulationFrame(const temporal_guides::Frame& previous, const temporal_guides::Frame& current) {
  if (!temporal_guides::Known(previous) || !temporal_guides::Known(current)
      || !temporal_guides::SameSequence(previous, current) || current.discontinuity) {
    return false;
  }
  const auto period = previous.source.sequence_period;
  if (period != 0 && previous.source.sequence == period) return current.source.sequence == 1;
  return current.source.sequence > previous.source.sequence && current.source.sequence - previous.source.sequence == 1;
}

// Lives with the Pass and color role. Callers hold their existing runtime
// lock and take the pair from the current color/source owner, not from a late
// submission receipt. This ledger grants neither permission to write color
// nor GPU queue order; the recorder still owns the lifetime of both halves.
struct AccumulationTimeline {
  uint64_t epoch = 0;
  uint64_t serial = 0;
  uint32_t written = 0;
  uint64_t pending = 0;
  uint64_t published = 0;
  AccumulationLayout layout;
  temporal_guides::Frame latest_request;
  temporal_guides::Frame spatial;
  temporal_guides::Frame observation;

  void Invalidate() {
    ++epoch;
    pending = 0;
    published = 0;
    latest_request = {};
    spatial = {};
    observation = {};
  }

  bool NeedsNewPhysicalHistory() const { return serial == UINT32_MAX; }

  std::optional<AccumulationCandidate> Prepare(
      const AccumulationLayout& next_layout, const temporal_guides::Pair& pair,
      AccumulationOperation operation, AccumulationMotion origin, float response_ms) {
    const auto& frame = pair.current;
    if (!temporal_guides::Known(frame) || frame.content == temporal_guides::Content::GENERATED
        || frame.content == temporal_guides::Content::REPEATED) {
      return std::nullopt;
    }
    if (temporal_guides::Known(latest_request) && temporal_guides::SameContent(latest_request, frame)) {
      return std::nullopt;
    }
    if (!(layout == next_layout)) {
      Invalidate();
      layout = next_layout;
    }
    if (layout.mode == AccumulationMode::OFF || layout.width == 0 || layout.height == 0
        || !std::isfinite(layout.reference_white) || layout.reference_white <= 0.f) {
      return std::nullopt;
    }
    if (temporal_guides::Known(latest_request) && !temporal_guides::SameSequence(latest_request, frame)) {
      Invalidate();
    }
    if (internal::present_frame_policy::Classify({.frame = latest_request.source}, frame.source)
        != internal::present_frame_policy::Claim::NEW_FRAME) {
      return std::nullopt;
    }
    latest_request = frame;
    if (origin == AccumulationMotion::NONE || pending != 0 || NeedsNewPhysicalHistory()) return std::nullopt;
    const bool can_read = pair.continuous && NextAccumulationFrame(pair.previous, frame)
        && temporal_guides::SameContent(spatial, pair.previous) && published != 0;
    float weight = 0.f;
    if (can_read) {
      const auto current_at = frame.time.Seconds();
      const auto observed_at = observation.time.Seconds();
      if (current_at.has_value() && observed_at.has_value() && *current_at > *observed_at) {
        weight = AccumulationWeight(static_cast<float>(*current_at - *observed_at), response_ms);
      }
    }
    pending = ++serial;
    return AccumulationCandidate{
        .epoch = epoch,
        .serial = serial,
        .write_half = written ^ 1u,
        .frame = frame,
        .operation = operation,
        .origin = origin,
        .read_prior = weight > 0.f,
        .read_version = weight > 0.f ? static_cast<uint32_t>(published) : 0u,
        .write_version = static_cast<uint32_t>(serial),
        .history_weight = weight,
    };
  }

  bool Resolve(const AccumulationCandidate& candidate, bool ordered_color_accepted) {
    if (candidate.epoch != epoch || candidate.serial == 0 || candidate.serial != pending) return false;
    pending = 0;
    if (!ordered_color_accepted) {
      published = 0;
      spatial = {};
      observation = {};
      return false;
    }
    if (candidate.operation == AccumulationOperation::TRANSPORT && !candidate.read_prior) {
      published = 0;
      spatial = {};
      observation = {};
      return false;
    }
    published = candidate.serial;
    written = candidate.write_half;
    spatial = candidate.frame;
    if (candidate.operation == AccumulationOperation::OBSERVE) {
      observation = candidate.frame;
    }
    return true;
  }
};

}  // namespace renodx::addons::dlss5::look
