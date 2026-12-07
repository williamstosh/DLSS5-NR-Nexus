/* SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

// Timing only. All times are nanoseconds on the same monotonic clock.
class SoftwareBatchPacing {
 public:
  void Reset() noexcept { *this = {}; }

  int64_t SelectSlot(int64_t slot, int64_t interval, uint32_t outputs, uint32_t position,
                     bool vsync, int64_t previous_base_accept, bool retry_anchor, bool successor_queued) noexcept {
    const bool first = position == 0;
    const bool base = position + 1 == outputs;
    if (first) {
      late_interpolation_ = false;
      base_target_ = next_first_floor_ = 0;
      // The prior B must both pass through this worker and have a matched
      // successful native Present. Neither observation identifies scanout.
      if (!vsync && !retry_anchor && interval > 0 && outputs == base_outputs_ &&
          previous_base_accept > 0 && previous_opening_ > 0) {
        first_target_ = (std::max)(slot, (std::max)(previous_opening_, previous_base_accept) + MinimumSpacing(interval));
      } else {
        first_target_ = 0;
      }
      base_outputs_ = 0;
    }
    if (retry_anchor) {
      base_target_ = first_target_ = next_first_floor_ = 0;
      if (!first) {
        late_interpolation_ = true;
      }
    }
    if (slot <= 0 || vsync || retry_anchor || (!base && !late_interpolation_)) return slot;
    if (base_target_ > 0 && late_interpolation_ && (successor_queued || next_first_floor_ > 0)) {
      // Divide outstanding phase error over every remaining gap. Bound the
      // reduction by the same minimum gap the normal first output uses.
      const auto remaining_gaps = outputs - position;
      const auto distance = (std::max)(int64_t{0}, base_target_ - previous_opening_);
      if (distance >= MinimumSpacing(interval) * remaining_gaps) {
        const auto spacing = (distance + remaining_gaps - 1) / remaining_gaps;
        return (std::min)(slot, previous_opening_ + spacing);
      }
    }
    if (base && !late_interpolation_) {
      // A prediction for the next group cannot take away an on-time B's trim.
      return slot - (std::min)(interval / 10, int64_t{1'000'000});
    }
    return slot;
  }

  void ObserveOpening(int64_t slot, int64_t opening, int64_t earliest_open, int64_t copy_ready, int64_t source_entry,
                      int64_t interval, uint32_t outputs, uint32_t position, bool vsync, bool expedited) noexcept {
    const bool base = position + 1 == outputs;
    if (expedited) {
      first_target_ = base_target_ = next_first_floor_ = 0;
    }
    if (position == 0) {
      const bool sample_valid = interval > 0 && !vsync && !expedited && source_entry > 0 && copy_ready > source_entry;
      if (outputs != learned_outputs_ || !sample_valid) {
        first_copy_delay_ = 0;
        learned_outputs_ = outputs;
      }
      if (sample_valid) {
        const auto observed = copy_ready - source_entry;
        first_copy_delay_ = (first_copy_delay_ > 0 ? first_copy_delay_ + (observed - first_copy_delay_) / 8 : observed);
      }
      if (first_target_ > 0 && interval > 0) {
        // Leave one gap for the next group's predicted first copy. A new
        // copy-ready sample can move the estimate, never certify readiness.
        const auto remaining = (outputs - 1) * interval;
        if (first_copy_delay_ > 0) {
          next_first_floor_ = source_entry + first_copy_delay_ + remaining;
        }
        base_target_ = (std::max)(first_target_ + remaining, next_first_floor_);
      }
    }
    if (!base && (slot <= 0 || earliest_open > slot || expedited)) {
      late_interpolation_ = true;
    }
    previous_opening_ = opening;
    base_outputs_ = (base && !vsync && !expedited ? outputs : 0);
  }

  int64_t BaseTarget() const noexcept { return base_target_; }
  bool LateInterpolation() const noexcept { return late_interpolation_; }

 private:
  static int64_t MinimumSpacing(int64_t interval) noexcept { return interval - interval / 10; }

  int64_t previous_opening_ = 0;
  int64_t first_target_ = 0;
  int64_t base_target_ = 0;
  int64_t next_first_floor_ = 0;
  int64_t first_copy_delay_ = 0;
  uint32_t base_outputs_ = 0;
  uint32_t learned_outputs_ = 0;
  bool late_interpolation_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
