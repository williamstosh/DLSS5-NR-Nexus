/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

#include "../temporal_fg_api.hpp"
#include "standalone_xefg_direct_clock.hpp"
#include "standalone_xefg_direct_source_cadence.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct {

using BatchPacingOwner = PacingOwner;

struct BatchPacing {
  uint64_t gate = 0;
  bool reset_pending = false;
  bool first_submitted = false;

  std::optional<BatchPacingOwner> OnFirstPresent(bool submitted) noexcept {
    first_submitted = submitted;
    if (!submitted) return std::nullopt;
    if (reset_pending) return BatchPacingOwner::UNCONFIRMED;
    return gate != 0 ? BatchPacingOwner::NVIDIA_DRIVER : BatchPacingOwner::INTEL_SDK;
  }

  bool CanSkipSdkPace() const noexcept { return first_submitted && gate != 0 && !reset_pending; }
};

enum class ReadyFeedback : uint32_t { WAITING, BEFORE_OPEN, AFTER_OPEN, CANCELLED, TIMEOUT, REMOVED, INVALID_CLOCK, RELEASE_FAILED };

struct FirstGatePlan {
  static constexpr int64_t POST_READY_LIMIT_NS = 250'000'000;
  static constexpr int64_t METERED_FIRST_LEAD_NS = 500'000;

  uint64_t generation;
  uint64_t value;
  uint32_t outputs;
  int64_t handoff_ns;
  int64_t armed_ns;
  int64_t slot_ns;
  int64_t committed_ns;
  int64_t signal_ns;
  SourceHandoff source;
  int64_t source_period_ns;
  uint32_t buffers;
  int64_t ready_before_ns = 0;
  bool clock_valid = true;

  bool PollBeforeOpen(int64_t now_ns, bool fence_ready) noexcept {
    if (now_ns <= 0 || now_ns < armed_ns) {
      clock_valid = false;
      return true;
    }
    if (fence_ready && ready_before_ns == 0) {
      ready_before_ns = now_ns;
      if (slot_ns == 0) {
        signal_ns = (std::min)(signal_ns, now_ns);
      } else {
        committed_ns = (std::min)(committed_ns, now_ns + MeteredBatchClock::MAXIMUM_HOLD_NS);
        signal_ns = (std::max)(armed_ns, committed_ns - METERED_FIRST_LEAD_NS);
      }
    }
    return now_ns >= signal_ns;
  }

  ReadyFeedback PollAfterOpen(int64_t now_ns, int64_t opened_ns, bool fence_ready,
                              bool cancelled, bool removed, bool expired) const noexcept {
    if (cancelled) return ReadyFeedback::CANCELLED;
    if (removed) return ReadyFeedback::REMOVED;
    if (opened_ns <= 0 || now_ns < opened_ns || opened_ns < armed_ns) return ReadyFeedback::INVALID_CLOCK;
    if (ready_before_ns != 0) return ReadyFeedback::BEFORE_OPEN;
    if (expired || now_ns - opened_ns >= POST_READY_LIMIT_NS) return ReadyFeedback::TIMEOUT;
    return fence_ready ? ReadyFeedback::AFTER_OPEN : ReadyFeedback::WAITING;
  }
};

class FirstGateClock {
 public:
  FirstGatePlan Begin(uint64_t generation, uint64_t value, uint32_t buffers, uint32_t outputs,
                      int64_t handoff_ns, int64_t armed_ns, int64_t estimated_batch_ns,
                      const SourceHandoff& source) noexcept {
    if (generation_ != generation) {
      Reset();
      generation_ = generation;
    }
    current_value_ = value;
    const auto slot = clock_.NextFirstSlot();
    const auto budget = (std::clamp)(estimated_batch_ns, int64_t{0}, MeteredBatchClock::MAXIMUM_HOLD_NS);
    // Without a slot, use the R3 one-output bound for the initial signal only.
    const auto fallback = (outputs >= 2 ? budget / outputs : 0);
    const auto committed = (slot > 0 ? (std::clamp)(slot, armed_ns, armed_ns + budget) : 0);
    const auto signal = committed > 0
        ? (std::max)(armed_ns, committed - FirstGatePlan::METERED_FIRST_LEAD_NS) : armed_ns + fallback;
    return {.generation = generation, .value = value, .outputs = outputs, .handoff_ns = handoff_ns,
            .armed_ns = armed_ns, .slot_ns = slot, .committed_ns = committed, .signal_ns = signal, .source = source,
            .source_period_ns = MeanSourcePeriodNs(last_trained_source_, source), .buffers = buffers};
  }

  bool FinishFeedback(const FirstGatePlan& plan, ReadyFeedback observation, int64_t ready_ns, int64_t opened_ns) noexcept {
    if (!Current(plan)) return false;
    const bool before = observation == ReadyFeedback::BEFORE_OPEN
        && ready_ns == plan.ready_before_ns && ready_ns <= opened_ns;
    const bool after = observation == ReadyFeedback::AFTER_OPEN && plan.ready_before_ns == 0
        && ready_ns >= opened_ns && ready_ns - opened_ns < FirstGatePlan::POST_READY_LIMIT_NS;
    if (!plan.clock_valid || (!before && !after) || plan.handoff_ns <= 0 || plan.armed_ns < plan.handoff_ns
        || ready_ns < plan.armed_ns || opened_ns < plan.armed_ns || plan.outputs < 2
        || opened_ns <= last_open_ns_) {
      Reset();
      return false;
    }
    // The intended flip slot and an early CPU signal are different events.
    // Keep the actual opening for backpressure and recover an overrun on the next ready observation.
    const auto anchor = (std::max)(plan.committed_ns, opened_ns);
    clock_.Observe(ready_ns, plan.handoff_ns, last_open_ns_, anchor, plan.source_period_ns, plan.outputs, plan.buffers);
    last_trained_source_ = plan.source;
    last_open_ns_ = opened_ns;
    current_value_ = 0;
    return true;
  }

  bool Current(const FirstGatePlan& plan) const noexcept {
    return current_value_ != 0 && current_value_ == plan.value && generation_ == plan.generation;
  }

  void Reset() noexcept {
    clock_.Reset();
    last_open_ns_ = 0;
    current_value_ = 0;
    last_trained_source_ = {};
  }

  int64_t Interval() const noexcept { return clock_.Interval(); }
  int64_t NextSlot() const noexcept { return clock_.NextFirstSlot(); }

 private:
  MeteredBatchClock clock_;
  uint64_t generation_ = 0;
  uint64_t current_value_ = 0;
  int64_t last_open_ns_ = 0;
  SourceHandoff last_trained_source_{};
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct
