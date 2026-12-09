/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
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

class PhysicalPresentHistory {
 public:
  struct Entry {
    Clock::time_point called, display;
    uint32_t ordinal = 0, phase = 0;
    bool matched = false;
  };

  Clock::time_point Earliest(uint32_t fps, std::optional<Clock::time_point> preceding = {}) const noexcept {
    if (fps == 0) return {};
    const auto count = accepted_.size() + (preceding ? 1u : 0u);
    if (count < fps) return {};
    const auto index = count - fps;
    return (index == accepted_.size() ? *preceding : accepted_[index].called) + std::chrono::seconds(1);
  }

  Clock::time_point DisplayCallFloor(uint32_t fps, Clock::duration tail,
                                     std::optional<Clock::time_point> preceding_display = {}) const noexcept {
    const auto count = accepted_.size() + (preceding_display ? 1u : 0u);
    if (fps == 0 || count < fps) return {};
    const auto index = count - fps;
    const auto display = index == accepted_.size() ? *preceding_display : accepted_[index].display;
    return display + std::chrono::seconds(1) - tail;
  }

  const Entry* Match(uint32_t ordinal, Clock::time_point scan, Clock::time_point observed) noexcept {
    if (!ordinal || accepted_.empty() || !accepted_.back().ordinal) return nullptr;
    const uint32_t behind = accepted_.back().ordinal - ordinal;
    if (behind >= accepted_.size()) return nullptr;
    auto& entry = accepted_[accepted_.size() - 1 - behind];
    if (entry.ordinal != ordinal || entry.matched || !InPhysicalPresentInterval(scan, entry.called, observed)) return nullptr;
    entry.display = scan;
    entry.matched = true;
    return &entry;
  }

  void Record(Clock::time_point called, uint32_t ordinal = 0, uint32_t phase = 0, Clock::duration predicted_tail = {}) {
    while (!accepted_.empty() && accepted_.front().display + std::chrono::seconds(1) <= called) {
      accepted_.pop_front();
    }
    accepted_.push_back({called, called + predicted_tail, ordinal, phase});
  }

  void Reset() noexcept { accepted_.clear(); }

 private:
  // The same output and configured cap share one second of successful calls
  // across source changes. Failed attempts do not spend that budget.
  std::deque<Entry> accepted_;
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
