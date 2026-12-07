/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

#include "look_accumulation_timeline.hpp"

namespace renodx::addons::dlss5::look {

enum class ColorAcceptance : uint8_t { PENDING, ACCEPTED, REJECTED };
enum class Status : uint8_t { NONE, BUILDING, MISSING, NATIVE, AMD, NVIDIA, LOW_GRID_X2, TERMINAL_X2 };

inline Status CandidateStatus(const AccumulationCandidate& candidate) {
  if (!candidate.read_prior) return Status::BUILDING;
  switch (candidate.origin) {
    case AccumulationMotion::NATIVE: return Status::NATIVE;
    case AccumulationMotion::AMD: return Status::AMD;
    case AccumulationMotion::NVIDIA: return Status::NVIDIA;
    default: return Status::MISSING;
  }
}

struct ColorReceipt {
  std::atomic<ColorAcceptance> verdict{ColorAcceptance::PENDING};

  bool Resolve(bool color_accepted) {
    auto pending = ColorAcceptance::PENDING;
    return verdict.compare_exchange_strong(pending, color_accepted ? ColorAcceptance::ACCEPTED : ColorAcceptance::REJECTED);
  }
};

using PassStatuses = std::array<Status, 4>;
#if defined(NR_NEXUS_DEV_CONTROL)
struct AcceptedPassReceipt {
  temporal_guides::Frame frame;
  int64_t recorded_ns = 0;
};
#endif

inline constexpr int64_t kStatusFreshNs = 300'000'000;

inline bool RecentStatus(int64_t recorded_ns, int64_t now_ns) {
  return recorded_ns > 0 && now_ns >= recorded_ns && now_ns - recorded_ns <= kStatusFreshNs;
}

struct AcceptedMotionRun {
  temporal_guides::Frame last_frame;
  int64_t last_ns = 0;
  int64_t lost_since_ns = 0;
  bool established = false;

  void Observe(const temporal_guides::Frame& frame, int64_t recorded_ns, Status status) {
    // Startup, cuts, and unobserved intervals can look like motion loss. Only a
    // continuous series after a delivered use of history can start a warning.
    const bool continues = RecentStatus(last_ns, recorded_ns) && NextAccumulationFrame(last_frame, frame);
    if (status != Status::MISSING || !continues) {
      lost_since_ns = 0;
      established = status == Status::NATIVE || status == Status::AMD || status == Status::NVIDIA;
    } else if (established && lost_since_ns == 0) {
      lost_since_ns = recorded_ns;
    }
    last_frame = frame;
    last_ns = recorded_ns;
  }
};

struct AcceptedStatus {
  output_framerate::OutputIdentity output;
  uint64_t configuration = 0;
  int64_t recorded_ns = 0;
  PassStatuses passes{};
  std::array<AcceptedMotionRun, PassStatuses{}.size()> motion_runs{};
};
inline std::mutex accepted_status_mutex;
inline std::array<AcceptedStatus, 8> accepted_statuses;
inline std::atomic_uint64_t status_generation{0};

inline void InvalidateAcceptedStatuses() {
  std::lock_guard lock(accepted_status_mutex);
  ++status_generation;
  accepted_statuses = {};
}

inline void PublishAcceptedStatus(const temporal_guides::Frame& frame, uint64_t configuration, int64_t recorded_ns,
                                  const PassStatuses& statuses, uint64_t generation) {
  std::lock_guard lock(accepted_status_mutex);
  if (generation != status_generation.load(std::memory_order_relaxed)) return;
  auto it = std::ranges::find(accepted_statuses, frame.output, &AcceptedStatus::output);
  if (it == accepted_statuses.end()) {
    it = std::ranges::min_element(accepted_statuses, {}, &AcceptedStatus::recorded_ns);
  }
  const bool same_output = it->output == frame.output;
  if (same_output && (it->recorded_ns > recorded_ns || it->configuration > configuration)) return;
  const bool same_owner = same_output && it->configuration == configuration;
  // Render and post-SR can publish disjoint pass groups for one output.
  if (!same_owner || !RecentStatus(it->recorded_ns, recorded_ns)) {
    *it = {.output = frame.output, .configuration = configuration};
  }
  it->recorded_ns = recorded_ns;
  for (size_t pass = 0; pass < statuses.size(); ++pass) {
    const Status status = statuses[pass];
    if (status == Status::NONE) continue;
    it->passes[pass] = status;
    it->motion_runs[pass].Observe(frame, recorded_ns, status);
  }
}

struct MotionWaitStatus {
  bool waiting = false;
  double lost_seconds = 0.;
};

inline MotionWaitStatus ReadMotionWait(uint64_t configuration, int64_t now_ns) {
  std::lock_guard lock(accepted_status_mutex);
  MotionWaitStatus result;
  for (const auto& sample : accepted_statuses) {
    if (!sample.output || sample.configuration != configuration) continue;
    for (size_t pass = 0; pass < sample.passes.size(); ++pass) {
      const auto& run = sample.motion_runs[pass];
      if (!RecentStatus(run.last_ns, now_ns)) continue;
      const auto status = sample.passes[pass];
      result.waiting |= status == Status::BUILDING || status == Status::MISSING;
      if (run.lost_since_ns != 0) {
        result.lost_seconds = std::max(result.lost_seconds, (run.last_ns - run.lost_since_ns) / 1e9);
      }
    }
  }
  return result;
}

inline Status ReadAcceptedStatus(uint32_t pass, uint64_t configuration, int64_t now
#if defined(NR_NEXUS_DEV_CONTROL)
                                 , AcceptedPassReceipt* receipt = nullptr
#endif
) {
  std::lock_guard lock(accepted_status_mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (receipt != nullptr) *receipt = {};
#endif
  if (pass >= PassStatuses{}.size()) return Status::NONE;
  const AcceptedStatus* selected = nullptr;
  for (const auto& sample : accepted_statuses) {
    if (!sample.output || sample.configuration != configuration || !RecentStatus(sample.motion_runs[pass].last_ns, now)
        || sample.passes[pass] == Status::NONE) continue;
    if (selected != nullptr && selected->output != sample.output) {
      return Status::NONE;  // this panel has no proven selection between live owners
    }
    selected = &sample;
  }
  if (selected == nullptr) return Status::NONE;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (receipt != nullptr) {
    const auto& run = selected->motion_runs[pass];
    *receipt = {.frame = run.last_frame, .recorded_ns = run.last_ns};
  }
#endif
  return selected->passes[pass];
}

// Only the owner retaining this claim may accept a colour group. A forgotten
// early exit or retired output rejects pending observations even if those
// shaders had already written their candidate halves.
struct ColorDelivery {
  std::shared_ptr<ColorReceipt> receipt = std::make_shared<ColorReceipt>();
  temporal_guides::Frame frame;
  uint64_t configuration = 0;
  int64_t recorded_ns = 0;
  PassStatuses statuses{};
  const uint64_t ui_generation = status_generation.load(std::memory_order_relaxed);

  ColorDelivery() = default;
  ColorDelivery(const ColorDelivery&) = delete;
  ColorDelivery& operator=(const ColorDelivery&) = delete;
  ~ColorDelivery() { receipt->Resolve(false); }

  void Resolve(bool color_accepted) {
    if (!receipt->Resolve(color_accepted) || !color_accepted
        || !temporal_guides::Known(frame)
        || std::ranges::none_of(statuses, [](Status status) { return status != Status::NONE; })) return;
    PublishAcceptedStatus(frame, configuration, recorded_ns, statuses, ui_generation);
  }
};

struct PendingAccumulation {
  AccumulationCandidate candidate;
  std::shared_ptr<const ColorReceipt> receipt;
};

struct AccumulationHistory {
  AccumulationTimeline timeline;
  std::optional<PendingAccumulation> pending;
  AccumulationMotion accepted_motion = AccumulationMotion::NONE;

  // Called under the pass's runtime lock. The receipt is written by whichever
  // adapter actually owns the colour result, not by an individual dispatch.
  void Poll() {
    if (!pending.has_value()) return;
    const auto status = pending->receipt->verdict.load();
    if (status == ColorAcceptance::PENDING) return;
    const auto producer = pending->candidate.origin;
    const bool accepted = timeline.Resolve(pending->candidate, status == ColorAcceptance::ACCEPTED);
    accepted_motion = accepted ? producer : AccumulationMotion::NONE;
    pending.reset();
  }

  void Invalidate() {
    timeline.Invalidate();
    pending.reset();
    accepted_motion = AccumulationMotion::NONE;
  }
};

}  // namespace renodx::addons::dlss5::look
