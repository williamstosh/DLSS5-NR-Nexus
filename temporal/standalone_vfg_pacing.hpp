/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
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

// Repay a timer wake's lateness on the next source. A late producer, a
// cancelled wait or a whole missed period starts a fresh cadence.
constexpr Clock::time_point SourcePeriodAnchor(Clock::time_point due, Clock::time_point returned,
                                               Clock::duration period, bool waited) noexcept {
  if (waited && returned >= due && returned - due < period) return due;
  return returned;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
