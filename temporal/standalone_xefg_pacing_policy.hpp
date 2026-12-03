/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

class PacingPolicy {
 public:
  struct Slot {
    std::int64_t source_entry = 0;
    std::int64_t step = 0;
    unsigned position = 0;
    std::uint64_t batch = 0;
  };

  void Reset() noexcept { *this = {}; }

  // Entry is the application's CPU stamp. The caller resets on generation changes.
  void ObserveSource(std::int64_t entry, bool interpolating) noexcept {
    if (!interpolating) {
      Reset();
      return;
    }
    if (entry <= last_source_entry_) return;

    std::int64_t step = 0;
    if (last_source_entry_ != 0) {
      const auto period = entry - last_source_entry_;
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
    last_source_entry_ = entry;
    source_stamps_[next_source_] = {.entry = entry, .step = step};
    next_source_ = (next_source_ + 1) % source_stamps_.size();
  }

  // Only the caller inside the actual SDK Present supplies a scoped source.
  // For worker-only paths, measure the gap from callback return as before.
  [[nodiscard]] Slot Assign(std::int64_t arrival, std::int64_t scoped_source_entry = 0) noexcept {
    if (arrival <= 0 || scoped_source_entry > arrival) return {};
    const bool scoped = scoped_source_entry > 0;
    if (scoped && scoped_source_entry == batch_.source_entry) {
      if (batch_.position != 0) return {};
      batch_owned_ = true;
      batch_.position = 1;
      return batch_;
    }
    if (!scoped) {
      const auto burst_split = burst_period_ - burst_period_ / 4;
      bool follows = last_return_ != 0 && (burst_split == 0 || arrival - last_return_ <= burst_split);
      if (batch_owned_) {
        // The owned source expires after two base periods, even if no other
        // scoped callback arrives to close it.
        follows = burst_period_ > 0 && arrival >= batch_.source_entry && (arrival - batch_.source_entry) / 2 < burst_period_;
      }
      if (batch_.batch != 0 && batch_.position == 0 && follows) {
        batch_.position = 1;
        return batch_;
      }
      // An unscoped callback outside the owned batch's budget leaves the next
      // app stamp available for its actual scoped callback.
      if (batch_owned_) return {};
    }

    SourceStamp matched;
    const auto newest_entry = (scoped ? scoped_source_entry : arrival);
    for (std::size_t i = 0; i < source_stamps_.size(); ++i) {
      const auto index = (next_source_ + source_stamps_.size() - 1 - i) % source_stamps_.size();
      const auto& stamp = source_stamps_[index];
      if (stamp.entry <= consumed_source_) break;
      if (stamp.entry > newest_entry) continue;
      if (scoped && stamp.entry != scoped_source_entry) break;
      if (!scoped && base_period_ > 0 && (arrival - stamp.entry) / 2 >= base_period_) break;

      matched = stamp;
      break;
    }
    if (scoped && matched.entry == 0) return {};
    if (matched.entry != 0) {
      consumed_source_ = matched.entry;
    }
    batch_ = {.source_entry = matched.entry, .step = matched.step, .batch = batch_.batch + 1};
    batch_owned_ = scoped;
    last_return_ = 0;
    burst_period_ = base_period_;
    return batch_;
  }

  void Returned(std::uint64_t batch, std::int64_t returned) noexcept {
    if (batch != 0 && batch == batch_.batch && returned > last_return_) {
      last_return_ = returned;
    }
  }

  // Times are QPC ticks. The serialized worker supplies the matched GPU app
  // stamp, or zero when unavailable. Drain passes eligible=false.
  [[nodiscard]] std::int64_t Schedule(const Slot& slot, std::int64_t gpu_ready, std::int64_t now, bool eligible) noexcept {
    pending_target_ = 0;
    pending_step_ = 0;
    if (slot.batch == 0 || slot.batch < scheduled_batch_) return now;
    if (slot.batch != scheduled_batch_) {
      scheduled_batch_ = slot.batch;
      batch_base_ = 0;
    }
    if (slot.source_entry <= 0 || slot.source_entry > now ||
        slot.step <= 0 || slot.position >= SLOTS_PER_SOURCE) return now;

    if (batch_base_ == 0) {
      const auto period = slot.step * 2;
      const auto source_gap = slot.source_entry - last_timed_source_;
      const bool continuous = last_timed_source_ > 0 && source_gap >= slot.step && source_gap - slot.step <= period;
      if (!continuous) {
        gpu_offset_ = 0;
      }
      if (gpu_ready > 0) {
        batch_base_ = (gpu_ready > now ? now : gpu_ready);
        const auto offset = (batch_base_ > slot.source_entry ? batch_base_ - slot.source_entry : 0);
        gpu_offset_ = (gpu_offset_ > 0 ? gpu_offset_ + (offset - gpu_offset_) / 4 : offset);
      } else {
        const auto age = now - slot.source_entry;
        batch_base_ = slot.source_entry + (gpu_offset_ > age ? age : gpu_offset_);
      }
      if (continuous && batch_base_ >= last_timed_base_) {
        const auto phase_error = (batch_base_ - last_timed_base_) - period;
        if (phase_error >= -slot.step && phase_error <= slot.step) {
          // Follow the source cadence through small stamp jitter, then
          // reanchor on a discontinuity. No physical flip feeds this clock.
          const auto adjustment = -(phase_error / 2);
          const auto headroom = now - batch_base_;
          batch_base_ += (adjustment > headroom ? headroom : adjustment);
        }
      }
      last_timed_base_ = batch_base_;
      last_timed_source_ = slot.source_entry;
    }
    if (!eligible || catch_up_) return now;

    const auto offset = (slot.position == 0 ? 0 : slot.step);
    if (batch_base_ > (std::numeric_limits<std::int64_t>::max)() - offset) return now;
    pending_target_ = batch_base_ + offset;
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

  [[nodiscard]] std::int64_t BatchBase() const noexcept { return batch_base_; }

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
  static constexpr std::size_t SOURCE_HISTORY = 16;

  struct SourceStamp {
    std::int64_t entry = 0;
    std::int64_t step = 0;
  };

  std::array<SourceStamp, SOURCE_HISTORY> source_stamps_{};
  std::size_t next_source_ = 0;
  std::int64_t last_source_entry_ = 0;
  std::int64_t consumed_source_ = 0;
  std::int64_t base_period_ = 0;
  std::int64_t unmatched_period_ = 0;
  Slot batch_;
  bool batch_owned_ = false;
  std::int64_t burst_period_ = 0;
  std::int64_t last_return_ = 0;
  std::uint64_t scheduled_batch_ = 0;
  std::int64_t batch_base_ = 0;
  std::int64_t last_timed_base_ = 0;
  std::int64_t last_timed_source_ = 0;
  std::int64_t gpu_offset_ = 0;
  std::int64_t last_release_ = 0;
  std::int64_t pending_target_ = 0;
  std::int64_t pending_step_ = 0;
  bool catch_up_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
