/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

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

struct AcceptedStatus {
  output_framerate::OutputIdentity output;
  uint64_t configuration = 0;
  int64_t recorded_ns = 0;
  PassStatuses passes{};
#if defined(NR_NEXUS_DEV_CONTROL)
  std::array<AcceptedPassReceipt, PassStatuses{}.size()> pass_receipts{};
#endif
};
inline std::mutex accepted_status_mutex;
inline std::array<AcceptedStatus, 8> accepted_statuses;
inline std::atomic_uint64_t status_generation{0};

inline void InvalidateAcceptedStatuses() {
  std::lock_guard lock(accepted_status_mutex);
  ++status_generation;
  accepted_statuses = {};
}

inline void PublishAcceptedStatus(const AcceptedStatus& sample, uint64_t generation) {
  std::lock_guard lock(accepted_status_mutex);
  if (generation != status_generation.load(std::memory_order_relaxed)) return;
  auto allocated = accepted_statuses.begin();
  for (auto it = accepted_statuses.begin(); it != accepted_statuses.end(); ++it) {
    if (it->output == sample.output) {
      if (it->configuration != sample.configuration || it->recorded_ns <= sample.recorded_ns) {
        // Render and post-SR can publish disjoint pass groups for one output.
        if (it->configuration != sample.configuration || sample.recorded_ns - it->recorded_ns > 300'000'000) {
          *it = sample;
        } else {
          for (size_t pass = 0; pass < sample.passes.size(); ++pass) {
            if (sample.passes[pass] != Status::NONE) {
              it->passes[pass] = sample.passes[pass];
#if defined(NR_NEXUS_DEV_CONTROL)
              it->pass_receipts[pass] = sample.pass_receipts[pass];
#endif
            }
          }
          it->recorded_ns = sample.recorded_ns;
        }
      }
      return;
    }
    if (it->recorded_ns < allocated->recorded_ns) allocated = it;
  }
  *allocated = sample;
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
    if (!sample.output || sample.configuration != configuration || sample.recorded_ns <= 0
        || now < sample.recorded_ns || now - sample.recorded_ns > 300'000'000 || sample.passes[pass] == Status::NONE) continue;
    if (selected != nullptr && selected->output != sample.output) {
      return Status::NONE;  // this panel has no proven selection between live owners
    }
    selected = &sample;
  }
  if (selected == nullptr) return Status::NONE;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (receipt != nullptr) {
    const auto& selected_pass = selected->pass_receipts[pass];
    if (selected_pass.recorded_ns <= 0 || now < selected_pass.recorded_ns
        || now - selected_pass.recorded_ns > 300'000'000) return Status::NONE;
    *receipt = selected_pass;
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
    AcceptedStatus accepted{.output = frame.output, .configuration = configuration,
        .recorded_ns = recorded_ns, .passes = statuses};
#if defined(NR_NEXUS_DEV_CONTROL)
    for (size_t pass = 0; pass < statuses.size(); ++pass) {
      if (statuses[pass] != Status::NONE) accepted.pass_receipts[pass] = {.frame = frame, .recorded_ns = recorded_ns};
    }
#endif
    PublishAcceptedStatus(accepted, ui_generation);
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
