/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "fg_physical_return_cadence.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

using Clock = std::chrono::steady_clock;

enum class PresentFeedback { UNKNOWN, QUEUED, DISPLAYED };

constexpr PresentFeedback ReadPresentFeedback(uint32_t ordinal, uint32_t present_count, uint32_t present_refresh) noexcept {
  if (ordinal == 0 || present_count == 0 || present_refresh == 0) return PresentFeedback::UNKNOWN;
  const uint32_t behind = ordinal - present_count;
  if (behind == 0) return PresentFeedback::DISPLAYED;
  return (behind < (1u << 31) ? PresentFeedback::QUEUED : PresentFeedback::UNKNOWN);
}

constexpr bool MatchesDisplayedPresent(uint32_t ordinal, uint32_t present_count, uint32_t present_refresh) noexcept {
  return ReadPresentFeedback(ordinal, present_count, present_refresh) == PresentFeedback::DISPLAYED;
}

constexpr bool MatchesPresentRefresh(uint32_t ordinal, uint32_t present_count,
                                     uint32_t present_refresh, uint32_t clock_refresh) noexcept {
  // DXGI can sample its clock on a different refresh from the one displaying B.
  return MatchesDisplayedPresent(ordinal, present_count, present_refresh) && present_refresh == clock_refresh;
}

constexpr bool InPhysicalPresentInterval(Clock::time_point scanned, Clock::time_point called,
                                         Clock::time_point sampled) noexcept {
  return called != Clock::time_point{} && scanned >= called && scanned <= sampled;
}

constexpr double Milliseconds(Clock::duration time) noexcept {
  return std::chrono::duration<double, std::milli>(time).count();
}

constexpr double Milliseconds(Clock::time_point time) noexcept {
  return Milliseconds(time.time_since_epoch());
}

inline Clock::time_point TimeAt(double milliseconds) noexcept {
  return Clock::time_point(std::chrono::ceil<Clock::duration>(std::chrono::duration<double, std::milli>(milliseconds)));
}

using fg_limit::PhysicalReturnCadence;
using fg_limit::SupportsDriverReturnClock;

class PhysicalPresentHistory {
 public:
  struct Entry {
    Clock::time_point called, display, reported_by;
    uint32_t ordinal = 0, phase = 0;
    uint64_t epoch = 0;
    bool matched = false;
    Clock::time_point preceding_report, returned;
    uint64_t driver_clock = 0;
    bool metered = false, base_source_pending = false;

    bool InDriverClock(uint64_t clock) const noexcept { return clock == driver_clock; }

    std::optional<Clock::duration> OrdinaryDriverTail() const noexcept {
      // A B accepted before the complete source was available can still hold
      // upstream GPU work. Its statistics are not a price for a ready B.
      if (!matched || metered || base_source_pending || returned == Clock::time_point{} || display <= returned) {
        return std::nullopt;
      }
      return display - returned;
    }
  };

  void SetDisplayEpoch(uint64_t epoch) noexcept { epoch_ = epoch; }

  Clock::time_point Earliest(uint32_t fps, std::optional<Clock::time_point> preceding = {},
                             std::optional<Clock::time_point> following = {},
                             std::optional<Clock::time_point> third = {}) const noexcept {
    if (fps == 0 || timing_only_) return {};
    const auto count = accepted_.size() + (preceding ? 1u : 0u) + (following ? 1u : 0u) + (third ? 1u : 0u);
    if (count < fps) return {};
    const auto index = count - fps;
    const auto called = (index < accepted_.size() ? accepted_[index].called
        : Upcoming(index - accepted_.size(), preceding, following, third));
    return called + std::chrono::seconds(1);
  }

  Clock::time_point DisplayCallFloor(uint32_t fps, Clock::duration tail,
                                     std::optional<Clock::time_point> preceding = {},
                                     std::optional<Clock::time_point> following = {},
                                     std::optional<Clock::time_point> third = {}) const noexcept {
    const auto count = accepted_.size() + (preceding ? 1u : 0u) + (following ? 1u : 0u) + (third ? 1u : 0u);
    if (fps == 0 || timing_only_ || count < fps) return {};
    const auto index = count - fps;
    if (index >= accepted_.size()) {
      return Upcoming(index - accepted_.size(), preceding, following, third) + std::chrono::seconds(1) - tail;
    }
    const auto& entry = accepted_[index];
    if (entry.epoch != epoch_) return entry.called + std::chrono::seconds(1);
    // SyncQPCTime may precede the presentation event even when the ordinal
    // matches. Once DXGI reports the ordinal, retire its rolling allowance
    // against the actual observation time. The next call has no guaranteed tail.
    if (entry.reported_by != Clock::time_point{}) return entry.reported_by + std::chrono::seconds(1);
    return entry.display + std::chrono::seconds(1) - tail;
  }

  Clock::time_point NthBatchFloor(uint32_t fps, size_t earlier, bool include_display, Clock::duration tail) const noexcept {
    // The batch has not issued those earlier calls yet. When it fits a
    // single rolling second, its limiting ordinal comes from real history.
    if (fps == 0 || timing_only_ || accepted_.size() + earlier < fps) return {};
    if (earlier >= fps) return Clock::time_point::max();
    const auto& old = accepted_[accepted_.size() + earlier - fps];
    const auto display = (include_display && old.epoch == epoch_
        ? (old.reported_by != Clock::time_point{} ? old.reported_by : old.display - tail) : old.called);
    return std::max(old.called, display) + std::chrono::seconds(1);
  }

  const Entry* ObserveDisplayed(uint32_t ordinal, Clock::time_point observed) noexcept {
    if (!ordinal || accepted_.empty() || !accepted_.back().ordinal) return nullptr;
    const uint32_t behind = accepted_.back().ordinal - ordinal;
    if (behind > accepted_.size()) return nullptr;
    auto i = accepted_.size() - behind;
    if (behind > 0) {
      auto& next = accepted_[i];
      if (next.ordinal == ordinal + 1 && next.epoch == epoch_ && next.reported_by == Clock::time_point{}
          && observed >= next.called) next.preceding_report = observed;
    }
    if (i == 0 || accepted_[i - 1].ordinal != ordinal) return nullptr;
    auto* reported = &accepted_[i - 1];
    if (reported->epoch != epoch_ || reported->reported_by != Clock::time_point{} || observed < reported->called) return nullptr;
    // Earlier accepted ordinals were either displayed by this receipt or
    // skipped. This is a quota bound only, not a claim that they were scanned.
    while (i > 0) {
      auto& entry = accepted_[--i];
      if (entry.epoch != epoch_ || entry.reported_by != Clock::time_point{} || observed < entry.called) break;
      entry.reported_by = observed;
    }
    return reported;
  }

  std::optional<Clock::time_point> LatestExactReport(uint32_t ordinal) const noexcept {
    if (!ordinal || accepted_.empty()) return std::nullopt;
    const auto& latest = accepted_.back();
    // The last entry can only be reported explicitly, not retired by a
    // report advancing past it. This is an observation bound, not a scan.
    if (latest.epoch != epoch_ || latest.ordinal != ordinal || latest.reported_by == Clock::time_point{}) {
      return std::nullopt;
    }
    return latest.reported_by;
  }

  const Entry* Match(uint32_t ordinal, Clock::time_point scan, Clock::time_point observed) noexcept {
    if (!ordinal || accepted_.empty() || !accepted_.back().ordinal) return nullptr;
    const uint32_t behind = accepted_.back().ordinal - ordinal;
    if (behind >= accepted_.size()) return nullptr;
    auto& entry = accepted_[accepted_.size() - 1 - behind];
    if (entry.epoch != epoch_ || entry.ordinal != ordinal || entry.matched
        || !InPhysicalPresentInterval(scan, entry.called, observed)) return nullptr;
    entry.display = scan;
    entry.matched = true;
    return &entry;
  }

  void Record(Clock::time_point called, uint32_t ordinal = 0, uint32_t phase = 0, Clock::duration predicted_tail = {},
              size_t recent_only = 0, Clock::time_point returned = {}, uint64_t driver_clock = 0,
              bool metered = false, bool base_source_pending = false) {
    if ((recent_only != 0) != timing_only_) {
      accepted_.clear();
      timing_only_ = recent_only != 0;
    }
    while (!accepted_.empty() && std::max(accepted_.front().display, accepted_.front().reported_by)
                                    + std::chrono::seconds(1) <= called) {
      accepted_.pop_front();
    }
    if (recent_only && accepted_.size() >= recent_only) accepted_.pop_front();
    accepted_.push_back({called, called + predicted_tail, {}, ordinal, phase, epoch_, false, {}, returned, driver_clock,
                         metered, base_source_pending});
  }

  void Reset() noexcept {
    accepted_.clear();
    timing_only_ = false;
  }

 private:
  static Clock::time_point Upcoming(size_t index, std::optional<Clock::time_point> first,
                                    std::optional<Clock::time_point> next,
                                    std::optional<Clock::time_point> third) noexcept {
    if (first && index-- == 0) return *first;
    if (next && index-- == 0) return *next;
    return third.value_or(Clock::time_point{});
  }

  // The same output and configured cap share one second of successful calls
  // across source changes. Failed attempts do not spend that budget.
  std::deque<Entry> accepted_;
  uint64_t epoch_ = 0;
  bool timing_only_ = false;
};

constexpr bool SourceBudgetOffer(Clock::time_point now, Clock::time_point due, bool wait_for_source) noexcept {
  return due != Clock::time_point{} && (wait_for_source || now >= due);
}

// Repay a timer wake's lateness on the next source. A late producer, a
// cancelled wait or a whole missed period starts a fresh cadence.
constexpr Clock::time_point SourcePeriodAnchor(Clock::time_point due, Clock::time_point returned,
                                               Clock::duration period, bool waited) noexcept {
  if (waited && returned >= due && returned - due < period) return due;
  return returned;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
