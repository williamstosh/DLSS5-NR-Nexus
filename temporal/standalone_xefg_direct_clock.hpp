/* SPDX-License-Identifier: MIT
 *
 * Adapted from MFG Unlocker, source/native/xess/sdk_pacing_meter.h,
 * commit d3cf74c23621671a1a5ca4ffbddeb8dc43d5f9f7.
 * Copyright (c) 2026 Michael Robles
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct {

// The Intel callback gates only the first output. NVIDIA owns the spacing of
// the other outputs. The clock uses a GPU ready observation to anchor that
// batch and learns its rate only from verified source continuity.
class MeteredBatchClock {
 public:
  static constexpr int64_t MAXIMUM_HOLD_NS = 100'000'000;

  int64_t NextFirstSlot() const noexcept {
    return (interval_ns_ > 0 ? last_slot_ns_ + static_cast<int64_t>(0.9 * interval_ns_) : 0);
  }

  int64_t Interval() const noexcept { return interval_ns_; }

  void Reset() noexcept { *this = {}; }

  void Observe(int64_t ready_ns, int64_t handoff_ns, int64_t previous_open_ns, int64_t anchor_ns,
               int64_t source_period_ns, uint32_t outputs, uint32_t buffers) noexcept {
    constexpr int64_t minimum_interval_ns = 1'000'000;
    constexpr double rate_gain = 0.125;
    constexpr uint32_t hitch_spacing = 8;
    constexpr uint32_t hitch_run = 3;
    const bool on_time = interval_ns_ > 0 && ready_ns <= last_slot_ns_ + interval_ns_;
    if (outputs_ != 0 && outputs != outputs_) {
      rate_ns_ = rate_ns_ * outputs_ / outputs;
      pending_rate_ns_ = pending_rate_ns_ * outputs_ / outputs;
    }
    deep_run_ = (phase_correction_ >= 0.025 ? deep_run_ + 1 : 0);
    const bool learn = source_period_ns != 0;
    const bool deep = deep_run_ >= 3 && last_hold_ns_ >= 250'000
        && source_period_ns >= 0.9 * static_cast<double>(interval_ns_) * outputs_;
    bool decayed = false;
    if (learn) {
      if (last_handoff_ns_ == 0 || source_period_ns < minimum_interval_ns || source_period_ns > 250'000'000) {
        rate_ns_ = 0;
        interval_ns_ = 0;
        consecutive_hitches_ = 0;
        deep_run_ = 0;
        pending_rate_ns_ = 0;
      } else if (on_time && rate_ns_ > 0.0 && deep) {
        rate_ns_ = (std::max)(rate_ns_ - rate_ns_ / 32.0, (std::min)(double{minimum_interval_ns}, rate_ns_));
        consecutive_hitches_ = 0;
        decayed = true;
      } else {
        const bool hitch = rate_ns_ > 0.0 && 2.0 * source_period_ns > 3.0 * rate_ns_ * outputs;
        const bool isolated = since_long_ > hitch_spacing;
        since_long_ = (hitch ? 0 : (std::min)(since_long_ + 1, hitch_spacing + 1));
        if (hitch) {
          ++consecutive_hitches_;
        }
        if (!hitch || !isolated || consecutive_hitches_ >= hitch_run) {
          const bool lasting = hitch && consecutive_hitches_ >= hitch_run;
          auto sample_ns = static_cast<double>(source_period_ns) / outputs;
          if (hitch && !lasting) {
            sample_ns = (std::min)(sample_ns, rate_ns_ * 2.0);
          }
          if (rate_ns_ > 0.0 || pending_rate_ns_ > 0.0) {
            if (rate_ns_ <= 0.0) {
              sample_ns = (std::min)(sample_ns, pending_rate_ns_);
              pending_rate_ns_ = 0;
            }
            rate_ns_ = (rate_ns_ > 0.0 && !lasting ? rate_ns_ + rate_gain * (sample_ns - rate_ns_) : sample_ns);
            rate_ns_ = (std::max)(rate_ns_, double{minimum_interval_ns});
            if (!hitch || lasting) {
              consecutive_hitches_ = 0;
            }
          } else {
            pending_rate_ns_ = sample_ns;
          }
        }
      }
      const bool pinned = rate_ns_ > 0.0 && rate_ns_ <= minimum_interval_ns * 1.01
          && source_period_ns > 1.5 * minimum_interval_ns * outputs;
      floor_run_ = (pinned ? floor_run_ + 1 : 0);
    }
    if (floor_run_ >= 60) {
      rate_ns_ = 0;
      interval_ns_ = 0;
      consecutive_hitches_ = 0;
      deep_run_ = 0;
      floor_run_ = 0;
      pending_rate_ns_ = 0;
    }
    last_handoff_ns_ = handoff_ns;
    outputs_ = outputs;
    phase_correction_ = 0.0;

    const auto ceiling = [this] {
      return capacity_ns_ + ProductionP90();
    };
    if (rate_ns_ > 0.0) {
      const auto batch_ns = rate_ns_ * outputs;
      const auto buffers_available = (buffers > outputs + 3 ? buffers - outputs - 2 : 1);
      capacity_ns_ = static_cast<int64_t>(buffers != 0 ? buffers_available * rate_ns_ : 1.5 * batch_ns);
      base_target_ns_ = (std::min)(static_cast<int64_t>(0.5 * batch_ns), capacity_ns_);
      target_ns_ = (std::clamp)(target_ns_, base_target_ns_, ceiling());
      if (interval_ns_ > 0) {
        const auto slot_delay_ns = last_slot_ns_ + interval_ns_ - handoff_ns;
        const auto error = (std::clamp)(static_cast<double>(slot_delay_ns - target_ns_) / batch_ns, -1.0, 1.0);
        phase_correction_ = (std::clamp)(0.05 * error, -0.04, 0.04);
      }
      interval_ns_ = static_cast<int64_t>(rate_ns_);
    }
    if (target_ns_ != 0) {
      constexpr int64_t production_margin_ns = 2'000'000;
      constexpr int64_t relax_step_ns = 100'000;
      const auto production_ns = ready_ns - handoff_ns;
      const bool sample = !decayed && production_ns > 0 && production_ns < MAXIMUM_HOLD_NS
          && (previous_open_ns <= 0 || ready_ns > previous_open_ns + 1'500'000);
      if (sample) {
        production_[production_next_] = production_ns;
        production_next_ = (production_next_ + 1) % production_.size();
        production_count_ = (std::min)(production_count_ + 1, production_.size());
      }
      if (sample && production_ns + production_margin_ns > target_ns_) {
        target_ns_ = (std::min)(production_ns + production_margin_ns, ceiling());
      } else {
        const auto need_ns = (production_count_ == 0 ? base_target_ns_
            : (std::max)(base_target_ns_, ProductionP90() + production_margin_ns));
        const auto step_ns = (std::max)(relax_step_ns, (target_ns_ - need_ns) / 8);
        target_ns_ = (std::max)(base_target_ns_, target_ns_ - step_ns);
      }
    }
    // Late batches continue from the observed GPU-ready point, within the
    // existing bound on a committed hold. Only the first output has a gate.
    const auto release_ns = (std::clamp)(anchor_ns, ready_ns, ready_ns + MAXIMUM_HOLD_NS);
    last_hold_ns_ = release_ns - ready_ns;
    last_slot_ns_ = release_ns + static_cast<int64_t>(outputs - 1) * interval_ns_;
  }

 private:
  int64_t ProductionP90() const noexcept {
    if (production_count_ == 0) return 0;
    auto sorted = production_;
    const auto rank = static_cast<size_t>(0.9 * static_cast<double>(production_count_ - 1) + 0.5);
    std::nth_element(sorted.begin(), sorted.begin() + rank, sorted.begin() + production_count_);
    return sorted[rank];
  }

  double rate_ns_ = 0.0;
  double pending_rate_ns_ = 0.0;
  double phase_correction_ = 0.0;
  int64_t interval_ns_ = 0;
  int64_t last_handoff_ns_ = 0;
  int64_t last_slot_ns_ = 0;
  int64_t last_hold_ns_ = 0;
  int64_t target_ns_ = 0;
  int64_t base_target_ns_ = 0;
  int64_t capacity_ns_ = 0;
  uint32_t outputs_ = 0;
  uint32_t deep_run_ = 0;
  uint32_t floor_run_ = 0;
  uint32_t consecutive_hitches_ = 0;
  uint32_t since_long_ = 9;
  std::array<int64_t, 64> production_{};
  size_t production_next_ = 0;
  size_t production_count_ = 0;
};

class WaitMargin {
 public:
  void Add(int64_t late_ns) noexcept {
    late_ns = (std::clamp)(late_ns, int64_t{0}, int64_t{5'000'000});
    late_ns_ += (late_ns - late_ns_) / 16;
    const auto deviation = (late_ns > late_ns_ ? late_ns - late_ns_ : late_ns_ - late_ns);
    deviation_ns_ += (deviation - deviation_ns_) / 16;
  }

  int64_t Margin() const noexcept {
    return (std::clamp)(late_ns_ + 2 * deviation_ns_, int64_t{100'000}, int64_t{1'500'000});
  }

 private:
  int64_t late_ns_ = 500'000;
  int64_t deviation_ns_ = 250'000;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct
