/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

using Clock = std::chrono::steady_clock;

class GamePacing {
 public:
  constexpr GamePacing(Clock::time_point arrival, Clock::time_point base_anchor, Clock::duration source_period,
                       Clock::duration refresh_period, uint32_t multiplier, bool synchronized) noexcept
      : spacing_(synchronized ? std::max(source_period / multiplier, refresh_period) : source_period / multiplier),
        minimum_spacing_(refresh_period > Clock::duration::zero() ? std::min(refresh_period, spacing_) : spacing_),
        first_target_(std::max(arrival, base_anchor + spacing_)),
        nominal_base_(arrival + spacing_ * (multiplier - 1)),
        base_limit_(arrival + source_period) {}

  [[nodiscard]] constexpr bool Valid() const noexcept {
    return spacing_ > Clock::duration::zero() && first_target_ < PhaseDeadline();
  }

  [[nodiscard]] constexpr Clock::time_point Earliest(
      uint32_t phase_offset, Clock::time_point previous_generated) const noexcept {
    const auto target = first_target_ + spacing_ * phase_offset;
    if (previous_generated == Clock::time_point{}) return target;
    // Catch up to the nominal cadence after a late phase while preserving
    // the minimum gap between physical submissions.
    return std::max(target, previous_generated + minimum_spacing_);
  }

  [[nodiscard]] constexpr Clock::time_point PhaseDeadline() const noexcept {
    return base_limit_ - minimum_spacing_;
  }

  [[nodiscard]] constexpr Clock::time_point BaseTarget(Clock::time_point last_generated) const noexcept {
    // Keep one pacing slot for B. Use the extra time only for a phase that
    // was accepted, with at most one source period between arrival and B.
    const auto nominal = std::min(nominal_base_, last_generated + spacing_);
    return std::min(base_limit_, std::max(nominal, last_generated + minimum_spacing_));
  }

 private:
  Clock::duration spacing_;
  Clock::duration minimum_spacing_;
  Clock::time_point first_target_;
  Clock::time_point nominal_base_;
  Clock::time_point base_limit_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
