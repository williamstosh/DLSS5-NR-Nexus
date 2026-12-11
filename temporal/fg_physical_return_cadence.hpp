/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>

#include "fg_source_limit.hpp"

namespace renodx::addons::dlss5::temporal_backend::fg_limit {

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

}  // namespace renodx::addons::dlss5::temporal_backend::fg_limit
