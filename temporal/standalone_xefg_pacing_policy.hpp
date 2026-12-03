/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <limits>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

class PacingPolicy {
 public:
  void Reset() noexcept { *this = {}; }

  // Feed only unique, accepted source frames. Interpolating means active 2x.
  void ObserveSource(std::int64_t entry, bool interpolating) noexcept {
    if (!interpolating || entry <= 0) {
      Reset();
      return;
    }
    if (entry <= source_entry_) {
      Reset();
    }
    if (source_entry_ != 0) {
      const auto period = entry - source_entry_;
      const auto shorter = (period < source_period_ ? period : source_period_);
      const auto longer = (period > source_period_ ? period : source_period_);
      // Two adjacent intervals must agree within one eighth of the shorter one.
      stable_period_ = (longer - shorter <= shorter / 8 ? period : 0);
      source_period_ = period;
    }
    source_entry_ = entry;
  }

  // All times are QPC ticks. The caller serializes state and passes only the FIFO
  // head. An identical return value means send immediately. The caller can
  // cancel a deadline by rescheduling that head as ineligible.
  [[nodiscard]] std::int64_t Schedule(std::int64_t now, bool eligible) noexcept {
    pending_eligible_ = eligible;
    pending_deadline_ = 0;
    pending_late_ = false;
    const auto step = stable_period_ / 2;
    if (!eligible || skip_next_hold_ || step == 0 || last_sent_entry_ <= 0 ||
        now < last_sent_entry_ || now < source_entry_ ||
        last_sent_entry_ > (std::numeric_limits<std::int64_t>::max)() - step) {
      return now;
    }
    // Stop extrapolating through a source stall.
    if ((now - source_entry_) / 2 >= stable_period_) return now;

    pending_deadline_ = last_sent_entry_ + step;
    pending_late_ = now > pending_deadline_;
    return (now < pending_deadline_ ? pending_deadline_ : now);
  }

  // Entry is the time the output entered the real Present call. Report the
  // result for this head before scheduling another one.
  void OnSent(std::int64_t entry, bool accepted, bool backpressured) noexcept {
    if (backpressured) {
      last_sent_entry_ = 0;
      skip_next_hold_ = false;
    } else if (accepted) {
      // Allow normal timer wake-up jitter. A late arrival or substantial
      // overshoot forfeits the next hold, so a following output can catch up.
      const bool overslept = pending_deadline_ != 0 && entry > pending_deadline_ &&
                            entry - pending_deadline_ > (pending_deadline_ - last_sent_entry_) / 4;
      skip_next_hold_ = pending_late_ || overslept;
      last_sent_entry_ = (pending_eligible_ ? entry : 0);
    }
    pending_eligible_ = false;
    pending_deadline_ = 0;
    pending_late_ = false;
  }

 private:
  std::int64_t source_entry_ = 0;
  std::int64_t source_period_ = 0;
  std::int64_t stable_period_ = 0;
  std::int64_t last_sent_entry_ = 0;
  std::int64_t pending_deadline_ = 0;
  bool pending_eligible_ = false;
  bool pending_late_ = false;
  bool skip_next_hold_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
