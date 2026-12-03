/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <limits>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

class PacingPolicy {
 public:
  struct Slot {
    std::int64_t source_entry = 0;
    std::int64_t step = 0;
    unsigned position = 0;
  };

  void Reset() noexcept { *this = {}; }

  // Entry is the application's CPU stamp. The caller resets on generation changes.
  void ObserveSource(std::int64_t entry, bool interpolating) noexcept {
    if (!interpolating) {
      Reset();
      return;
    }
    if (entry <= source_.source_entry) return;

    std::int64_t step = 0;
    if (source_.source_entry != 0) {
      const auto period = entry - source_.source_entry;
      const auto agrees_with = [period](std::int64_t reference) {
        const auto difference = period - reference;
        return reference > 0 && difference >= -(reference / 4) && difference <= reference / 4;
      };
      if (agrees_with(base_period_)) {
        base_period_ += (period - base_period_) / 4;
        unmatched_period_ = 0;
        step = base_period_ / 2;
      } else if (agrees_with(unmatched_period_)) {
        // Confirm a new cadence with two intervals. A single hitch gets no hold.
        base_period_ = unmatched_period_ + (period - unmatched_period_) / 2;
        unmatched_period_ = 0;
        step = base_period_ / 2;
      } else {
        unmatched_period_ = period;
      }
    }
    previous_source_ = source_;
    source_ = {.source_entry = entry, .step = step};
  }

  // Call in admission order. Positions describe timing only. Keep one prior
  // source for arrivals stamped before the latest source took the caller's lock.
  [[nodiscard]] Slot Assign(std::int64_t arrival) noexcept {
    auto& batch = (arrival >= source_.source_entry ? source_ : previous_source_);
    if (batch.source_entry == 0 || arrival < batch.source_entry || batch.position >= SLOTS_PER_SOURCE) return {};
    // A stalled source cannot open or extend a batch two base periods later.
    if (batch.step > 0 && (arrival - batch.source_entry) / 4 >= batch.step) return {};
    const auto slot = batch;
    ++batch.position;
    return slot;
  }

  // Times are QPC ticks. The serialized worker supplies the matched GPU app
  // stamp, or zero when unavailable. Drain passes eligible=false.
  [[nodiscard]] std::int64_t Schedule(const Slot& slot, std::int64_t gpu_ready, std::int64_t now, bool eligible) noexcept {
    pending_target_ = 0;
    pending_step_ = 0;
    if (!eligible || catch_up_ || slot.source_entry <= 0 || slot.source_entry > now ||
        slot.step <= 0 || slot.position >= SLOTS_PER_SOURCE) return now;

    // An absolute source anchor prevents a late Present from shifting later
    // batches. The worker may have sampled now just before the GPU stamp arrived.
    const auto source_stamp = (gpu_ready > 0 ? gpu_ready : slot.source_entry);
    const auto anchor = (source_stamp > now ? now : source_stamp);
    const auto offset = (slot.position == 0 ? 0 : slot.step);
    if (anchor > (std::numeric_limits<std::int64_t>::max)() - offset) return now;
    pending_target_ = anchor + offset;
    // After a late flip, keep half a slot between eligible outputs. The
    // next source still uses its own anchor, and capacity pressure bypasses it.
    const auto minimum_gap = slot.step / 2;
    if (last_release_ > 0 && last_release_ <= now
        && last_release_ <= (std::numeric_limits<std::int64_t>::max)() - minimum_gap
        && last_release_ + minimum_gap > pending_target_) {
      pending_target_ = last_release_ + minimum_gap;
    }
    pending_step_ = slot.step;
    return (pending_target_ > now ? pending_target_ : now);
  }

  // Entry is the physical Present call's time. A full-source overrun or
  // actual backpressure lets the next accepted output catch up without a hold.
  void OnSent(std::int64_t entry, bool accepted, bool backpressured) noexcept {
    if (backpressured) {
      catch_up_ = true;
    } else if (accepted) {
      catch_up_ = pending_target_ != 0 && entry > pending_target_ && (entry - pending_target_) / 2 >= pending_step_;
      last_release_ = entry;
    }
    pending_target_ = 0;
    pending_step_ = 0;
  }

 private:
  static constexpr unsigned SLOTS_PER_SOURCE = 2;

  Slot source_;
  Slot previous_source_;
  std::int64_t base_period_ = 0;
  std::int64_t unmatched_period_ = 0;
  std::int64_t last_release_ = 0;
  std::int64_t pending_target_ = 0;
  std::int64_t pending_step_ = 0;
  bool catch_up_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
