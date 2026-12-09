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

class GamePacing {
 public:
  struct DeferredTail {
    Clock::time_point generated;
    Clock::time_point base_probe;
    Clock::time_point base_limit;
  };

  constexpr GamePacing(Clock::time_point arrival, Clock::time_point base_anchor, Clock::duration source_period,
                       Clock::duration refresh_period, uint32_t multiplier, bool synchronized) noexcept
      : spacing_(synchronized ? std::max(source_period / multiplier, refresh_period) : source_period / multiplier),
        minimum_spacing_(refresh_period > Clock::duration::zero() ? std::min(refresh_period, spacing_) : spacing_),
        first_target_(std::max(arrival, base_anchor + spacing_)),
        nominal_base_(std::min(arrival + source_period, arrival + spacing_ * (multiplier - 1))),
        source_limit_(arrival + source_period),
        // Unsynchronized Present can use the tail of the source period for
        // a ready phase. Its base slot is reserved after that phase instead.
        phase_deadline_(source_limit_ - (synchronized ? minimum_spacing_ : Clock::duration::zero())) {}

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

  [[nodiscard]] constexpr Clock::time_point PhaseFeedbackTime(
      uint32_t phase_offset, Clock::time_point previous_generated) const noexcept {
    return std::max(first_target_ + spacing_ * phase_offset, previous_generated);
  }

  [[nodiscard]] constexpr Clock::time_point PhaseDeadline() const noexcept {
    return phase_deadline_;
  }

  [[nodiscard]] constexpr bool MissedWhileBusy(Clock::time_point now, Clock::time_point later_target) const noexcept {
    return now >= later_target && now + minimum_spacing_ >= phase_deadline_;
  }

  [[nodiscard]] constexpr Clock::time_point BaseTarget(Clock::time_point last_generated) const noexcept {
    // Keep one pacing slot for B once an I is actually accepted. The last
    // unsynchronized phase can move B by at most one slot past the source period.
    const auto nominal = std::min(nominal_base_, last_generated + spacing_);
    return std::min(phase_deadline_ + minimum_spacing_, std::max(nominal, last_generated + minimum_spacing_));
  }

  [[nodiscard]] constexpr Clock::time_point BaseFeedbackTime(Clock::time_point last_generated) const noexcept {
    return std::max(nominal_base_, last_generated);
  }

  [[nodiscard]] constexpr std::optional<DeferredTail> BalanceDeferredTail(Clock::time_point predecessor_observed) const noexcept {
    // Keep the B limit from an immediate tail submission. Share the time until
    // its second ordinary feedback probe with the already readable last I.
    const auto first_probe = BaseFeedbackTime(predecessor_observed);
    const auto base_limit = BaseTarget(predecessor_observed);
    if (first_probe >= base_limit) return std::nullopt;
    const auto base_probe = first_probe + (base_limit - first_probe) / 2;
    const auto generated = predecessor_observed + (base_probe - predecessor_observed) / 2;
    const auto delay = generated - predecessor_observed;
    // Leave at least as much time to submit or retry as the optional wait uses.
    if (delay <= Clock::duration::zero() || PhaseDeadline() - generated < delay) return std::nullopt;
    return DeferredTail{.generated = generated, .base_probe = base_probe, .base_limit = base_limit};
  }

  [[nodiscard]] constexpr std::optional<DeferredTail> QueueDeferredTail(
      Clock::time_point now, Clock::time_point generated) const noexcept {
    // Queue only inside B's existing delivery budget. If there is no useful
    // separation, let the synchronous path observe the predecessor instead.
    const auto base = std::min(source_limit_, BaseTarget(generated));
    if (generated <= now || generated >= PhaseDeadline() || base - generated < minimum_spacing_) return std::nullopt;
    return DeferredTail{.generated = generated, .base_limit = base};
  }

  [[nodiscard]] constexpr Clock::duration UnusedLatePhaseWait(
      Clock::time_point begin, Clock::time_point end, Clock::time_point observed_input_ready) const noexcept {
    // Time overlapped by the GPU producing the final color is still part of
    // the source cadence. Only charge optional waits after color is readable.
    if (observed_input_ready == Clock::time_point{}) return {};
    const auto started = std::max({begin, observed_input_ready, source_limit_ - minimum_spacing_});
    const auto finished = std::min(end, phase_deadline_);
    return std::max(Clock::duration::zero(), finished - started);
  }

  [[nodiscard]] constexpr Clock::duration LateBaseWait(Clock::time_point begin, Clock::time_point end) const noexcept {
    const auto started = std::max(begin, source_limit_);
    const auto finished = std::min(end, phase_deadline_ + minimum_spacing_);
    return std::max(Clock::duration::zero(), finished - started);
  }

 private:
  Clock::duration spacing_;
  Clock::duration minimum_spacing_;
  Clock::time_point first_target_;
  Clock::time_point nominal_base_;
  Clock::time_point source_limit_;
  Clock::time_point phase_deadline_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
