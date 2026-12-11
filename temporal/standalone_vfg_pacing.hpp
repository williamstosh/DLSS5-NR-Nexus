/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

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

constexpr bool SupportsDriverReturnClock(uint32_t sync, bool tearing) noexcept {
  return (sync == 0 && tearing) || (sync == 1 && !tearing);
}

// The applied foreground profile is a hint, not a clock. Confirm its period
// on this physical window: both B and I must actually be held to the same
// returns despite different arrival times. No diagnosis from frame rate alone.
class PhysicalReturnCadence {
 public:
  template <typename Duration>
  static constexpr Duration MinimumObservableHold(Duration period) noexcept { return period / 8; }

  static Clock::duration Period(uint32_t fps) noexcept {
    if (fps == 0) return {};
    return std::chrono::round<Clock::duration>(std::chrono::duration<double>(1. / fps));
  }

  static Clock::duration Tolerance(Clock::duration period, Clock::duration scan_period = {}) noexcept {
    const auto normal = period / 16;
    if (scan_period <= Clock::duration{}) return normal;
    // A synchronized caller can also return on a refresh (or a multiple).
    // Only accept the band closer to the profile than that refresh timing.
    const auto scans = std::max<Clock::duration::rep>(1, (period + scan_period / 2) / scan_period);
    return std::min(normal, std::chrono::abs(period - scans * scan_period) / 2);
  }

  Clock::duration Observe(uint32_t fps, Clock::time_point previous, Clock::time_point called,
                          Clock::time_point returned, uint32_t phase, bool learn = true,
                          Clock::duration scan_period = {}) noexcept {
    const auto service = returned - called;
    if (fps != configured_) {
      *this = {};
      configured_ = fps;
    }
    if (!fps || previous == Clock::time_point{} || called < previous || service <= Clock::duration{}) return service;
    const auto period = Period(fps);
    const auto tolerance = Tolerance(period, scan_period);
    if (tolerance <= Clock::duration{}) return service;
    const auto interval = returned - previous;
    if (learn && called >= previous + period && service < MinimumObservableHold(period)) {
      // The profile is not observable as throttle when these native calls
      // already arrived after the predicted grant and did not have to wait.
      unblocked_phases_ |= (phase == 0 ? 1u : 2u);
    }
    if (interval + tolerance < period) {
      if (++early_ >= 2) {
        held_ = {};
        confirmed_ = false;
        if (!learn) {
          // Recheck on the independent, unmetered path.
          early_ = 0;
          unblocked_phases_ = 0;
        }
      }
    } else if (std::chrono::abs(interval - period) <= tolerance) {
      early_ = 0;
      if (learn && service >= MinimumObservableHold(period)) {
        held_[next_] = {.service = service, .grant_offset = interval - period, .base = phase == 0};
        next_ = (next_ + 1) % held_.size();
        auto lo = service, hi = service;
        bool base = false, image = false;
        for (const auto& h : held_) {
          lo = std::min(lo, h.service);
          hi = std::max(hi, h.service);
          base |= h.base;
          image |= !h.base;
        }
        if (lo > Clock::duration{} && base && image && hi - lo > period / 4) confirmed_ = true;
      }
    }
    // Late arrivals do not wait for another whole interval. Keep only
    // actual remaining service, never charge the driver-owned wait twice.
    return confirmed_ ? std::max(Clock::duration{}, returned - std::max(called, previous + period)) : service;
  }

  // Early calls expose where this driver actually releases its next permit.
  // A voluntarily late entry isn't a measurement of that boundary.
  [[nodiscard]] Clock::duration ObservedGrantLateness() const noexcept {
    Clock::duration late{};
    if (confirmed_) {
      for (const auto& h : held_) late = std::max(late, h.grant_offset);
    }
    return late;
  }

  // A profile value alone is not evidence that its limit applies here.
  [[nodiscard]] bool ReadyForFlipMeter(uint32_t profile) const noexcept {
    return profile == 0 || (profile == configured_ && (confirmed_ || early_ >= 2 || unblocked_phases_ == 3u));
  }

  [[nodiscard]] uint32_t ConfiguredFps() const noexcept { return configured_; }
  [[nodiscard]] uint32_t OutputFps() const noexcept { return confirmed_ ? configured_ : 0; }

 private:
  struct Held { Clock::duration service{}, grant_offset{}; bool base = false; };
  std::array<Held, 4> held_{};
  size_t next_ = 0;
  uint32_t configured_ = 0, early_ = 0, unblocked_phases_ = 0;
  bool confirmed_ = false;
};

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
