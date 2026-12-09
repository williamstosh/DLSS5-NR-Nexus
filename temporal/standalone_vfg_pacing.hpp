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

class OutputLimiter {
 public:
  constexpr void SetFps(uint32_t fps) noexcept {
    constexpr int64_t NANOS_PER_SECOND = 1'000'000'000;
    interval_ = (fps == 0 ? Clock::duration{} : std::chrono::ceil<Clock::duration>(
        std::chrono::nanoseconds((NANOS_PER_SECOND + fps - 1) / fps)));
  }

  [[nodiscard]] constexpr Clock::duration Interval() const noexcept { return interval_; }

  [[nodiscard]] constexpr Clock::time_point Earliest(Clock::time_point now) const noexcept {
    if (interval_ == Clock::duration{} || !last_accepted_) return now;
    return std::max(now, *last_accepted_ + interval_);
  }

  // Call for each physically accepted B or I, including B-only turns.
  // TEST and busy returns keep the same unpaid physical slot.
  constexpr void RecordSuccess(Clock::time_point accepted) noexcept { last_accepted_ = accepted; }

  constexpr void Reset() noexcept { last_accepted_.reset(); }

 private:
  Clock::duration interval_{};
  std::optional<Clock::time_point> last_accepted_;
};

class GamePacing {
 public:
  struct Accepted {
    Clock::time_point accepted_at;
    // A matching scan or an estimate for this specific image; empty uses acceptance.
    std::optional<Clock::time_point> display_at;
  };

  struct Settings {
    Clock::duration source_period{};
    uint32_t multiplier = 1;
    std::optional<Accepted> previous_base;
    // An older matching B scan can be projected to the current previous B.
    std::optional<Clock::time_point> scanned_base_at;
    Clock::duration scanned_base_to_previous{};
    // Supply the period only for fixed-refresh presentation. An absent
    // anchor leaves opportunities unquantized until matching feedback exists.
    std::optional<Clock::time_point> refresh_anchor;
    Clock::duration refresh_period{};
    Clock::duration minimum_display_interval{};
    Clock::duration output_interval{};
  };

  struct Image {
    // Actual readiness or an estimate from work with a known completion path.
    std::optional<Clock::time_point> readable_at;
    Clock::time_point capacity_at{};
    Clock::time_point budget_at{};
    Clock::duration prepare_cost{};
    Clock::duration copy_cost{};
    Clock::duration submit_cost{};
    Clock::duration display_cost{};
  };

  struct Phase {
    uint32_t index = 0;
    Image image;
  };

  struct Opportunity {
    Clock::time_point copy_at;
    Clock::time_point submit_at;
    Clock::time_point accepted_at;
    Clock::time_point display_at;
    Clock::time_point submit_by;
    Clock::time_point readable_by;
  };

  struct Decision {
    std::optional<Opportunity> base;
    std::optional<Opportunity> phase;
    std::optional<Opportunity> base_after_phase;
  };

  class Schedule {
   public:
    constexpr Schedule(Settings settings, Clock::time_point started, const Image& base) noexcept
        : settings_(settings), anchor_(started) {
      if (settings_.scanned_base_at) {
        anchor_ = *settings_.scanned_base_at + settings_.scanned_base_to_previous;
      } else if (settings_.previous_base) {
        anchor_ = settings_.previous_base->display_at.value_or(settings_.previous_base->accepted_at);
      }
      const auto nominal_base = Align(std::max(started, anchor_ + settings_.source_period));
      const auto initial_base = Place(started, base, settings_.previous_base, started);
      const auto first_boundary = (initial_base ? std::max(nominal_base, initial_base->display_at) : nominal_base);
      const auto next_opportunity = (settings_.refresh_period > Clock::duration{} ? settings_.refresh_period
          : std::max({settings_.minimum_display_interval, settings_.output_interval,
                      settings_.source_period / std::max(1u, settings_.multiplier)}));
      // Reserve only one optional B extension for the group, independent of
      // how many phases become ready or need retries.
      base_boundary_ = first_boundary + next_opportunity;
    }

    [[nodiscard]] constexpr Clock::time_point NominalPhaseTime(uint32_t phase) const noexcept {
      return anchor_ + settings_.source_period * phase / std::max(1u, settings_.multiplier);
    }

    [[nodiscard]] constexpr Clock::time_point BaseBoundary() const noexcept { return base_boundary_; }

    // Reuse this schedule across retries and phase decisions for one real B.
    // A new capacity prediction can make B unavoidably late without granting
    // a fresh extension to I. Re-evaluate with the actual acceptance after a flip.
    [[nodiscard]] constexpr Decision Plan(Clock::time_point now, const Image& base,
                                          std::optional<Phase> phase = {},
                                          std::optional<Clock::time_point> next_base_ready = {},
                                          std::optional<Accepted> previous = {}) const noexcept {
      if (!previous) {
        previous = settings_.previous_base;
      }
      Decision result{.base = Place(now, base, previous, now)};
      if (!result.base || !phase || phase->index == 0 || phase->index >= settings_.multiplier
          || settings_.source_period <= Clock::duration{}) return result;
      const auto candidate = Place(now, phase->image, previous, NominalPhaseTime(phase->index));
      if (!candidate) return result;
      auto following_base = base;
      following_base.budget_at = std::max(base.budget_at, candidate->accepted_at + settings_.output_interval);
      const auto after = Place(now, following_base,
                               Accepted{.accepted_at = candidate->accepted_at, .display_at = candidate->display_at}, now);
      auto boundary = std::max(base_boundary_, result.base->display_at);
      if (next_base_ready) {
        // Once the next true source is waiting, spend only capacity that does
        // not further delay it. A ready I may still fit in front of a delayed B.
        boundary = std::min(boundary, std::max(result.base->display_at, *next_base_ready));
      }
      if (after->display_at > boundary || candidate->display_at >= after->display_at) return result;
      result.phase = candidate;
      result.base_after_phase = after;
      return result;
    }

   private:
    [[nodiscard]] constexpr Clock::time_point Align(Clock::time_point time) const noexcept {
      if (!settings_.refresh_anchor || settings_.refresh_period <= Clock::duration{}) return time;
      const auto offset = time - *settings_.refresh_anchor;
      const auto period = settings_.refresh_period;
      const auto remaining = offset % period;
      if (remaining == Clock::duration{}) return time;
      return time + (remaining > Clock::duration{} ? period - remaining : -remaining);
    }

    [[nodiscard]] constexpr std::optional<Opportunity> Place(Clock::time_point now, const Image& image,
                                                            std::optional<Accepted> previous,
                                                            Clock::time_point nominal) const noexcept {
      if (!image.readable_at) return std::nullopt;
      const auto prepared_at = std::max(now, *image.readable_at) + image.prepare_cost;
      const auto copy_at = std::max(prepared_at, image.capacity_at);
      const auto tail = image.submit_cost + image.display_cost;
      auto submit = std::max({copy_at + image.copy_cost, image.budget_at, nominal - tail});
      auto previous_display = now;
      if (previous) {
        submit = std::max(submit, previous->accepted_at);
        previous_display = previous->display_at.value_or(previous->accepted_at);
        if (settings_.refresh_period <= Clock::duration{}) {
          // Unsynchronized replacement may discard the predecessor if it
          // has not yet had its current scan opportunity.
          submit = std::max(submit, previous_display);
        }
      }
      auto display = submit + tail;
      if (previous) {
        const auto distinct_interval = std::max({Clock::duration{1}, settings_.refresh_period,
                                                settings_.minimum_display_interval});
        display = std::max(display, previous_display + distinct_interval);
      }
      display = Align(display);
      const auto submit_by = display - tail;
      return Opportunity{.copy_at = submit - image.copy_cost, .submit_at = submit,
                         .accepted_at = submit + image.submit_cost, .display_at = display,
                         .submit_by = submit_by, .readable_by = submit_by - image.copy_cost - image.prepare_cost};
    }

    Settings settings_;
    Clock::time_point anchor_;
    Clock::time_point base_boundary_;
  };

  struct DeferredTail {
    Clock::time_point generated;
    Clock::time_point base_probe;
    Clock::time_point base_limit;
  };

  constexpr GamePacing(Clock::time_point arrival, Clock::time_point base_anchor, Clock::duration source_period,
                       Clock::duration refresh_period, uint32_t multiplier, bool synchronized,
                       bool async_intake = false) noexcept
      : spacing_(synchronized ? std::max(source_period / multiplier, refresh_period) : source_period / multiplier),
        minimum_spacing_(refresh_period > Clock::duration::zero() ? std::min(refresh_period, spacing_) : spacing_),
        first_target_(std::max(arrival, base_anchor + spacing_)),
        nominal_base_(std::min(arrival + source_period, arrival + spacing_ * (multiplier - 1))),
        source_limit_(arrival + source_period),
        // Unsynchronized Present can use the tail of the source period for
        // a ready phase. Its base slot is reserved after that phase instead.
        phase_deadline_(source_limit_ - (synchronized ? minimum_spacing_ : Clock::duration::zero())),
        base_limit_(async_intake ? source_limit_ : phase_deadline_ + minimum_spacing_) {}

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
    return std::min(base_limit_, std::max(nominal, last_generated + minimum_spacing_));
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
    const auto finished = std::min(end, base_limit_);
    return std::max(Clock::duration::zero(), finished - started);
  }

 private:
  Clock::duration spacing_;
  Clock::duration minimum_spacing_;
  Clock::time_point first_target_;
  Clock::time_point nominal_base_;
  Clock::time_point source_limit_;
  Clock::time_point phase_deadline_;
  Clock::time_point base_limit_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
