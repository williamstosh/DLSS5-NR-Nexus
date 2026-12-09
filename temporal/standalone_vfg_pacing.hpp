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
    Clock::duration display_interval{};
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
    std::optional<Clock::time_point> target;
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
    Clock::duration extra_base_age{};
  };

  class Schedule {
   public:
    constexpr Schedule(Settings settings, Clock::time_point started) noexcept
        : settings_(settings), anchor_(started) {
      if (settings_.scanned_base_at) {
        anchor_ = *settings_.scanned_base_at + settings_.scanned_base_to_previous;
      } else if (settings_.previous_base) {
        anchor_ = settings_.previous_base->display_at.value_or(settings_.previous_base->accepted_at);
      }
    }

    [[nodiscard]] constexpr Clock::time_point NominalPhaseTime(uint32_t phase) const noexcept {
      return anchor_ + settings_.source_period * phase / std::max(1u, settings_.multiplier);
    }

    constexpr void ObserveBaseScan(Clock::time_point projected_previous_base, Clock::time_point matched_scan) noexcept {
      if (anchor_ == projected_previous_base && settings_.refresh_anchor == matched_scan) return;
      anchor_ = projected_previous_base;
      settings_.refresh_anchor = matched_scan;
    }

    [[nodiscard]] constexpr Clock::duration SlotInterval() const noexcept {
      return std::max({Clock::duration{1}, settings_.refresh_period,
                       settings_.minimum_display_interval, settings_.output_interval});
    }

    // Price the extra age caused by this choice against the B that could
    // actually go next. The phase clock only sets a preferred slot.
    [[nodiscard]] constexpr Decision Plan(Clock::time_point now, const Image& base,
                                          std::optional<Phase> phase = {},
                                          std::optional<Clock::time_point> successor_due = {},
                                          std::optional<Accepted> previous = {},
                                          Clock::duration added_base_age = {}) const noexcept {
      if (!previous) {
        previous = settings_.previous_base;
      }
      Decision result{.base = Place(now, base, previous, now)};
      if (!result.base || !phase || phase->index == 0 || phase->index >= settings_.multiplier
          || settings_.source_period <= Clock::duration{}) return result;
      const auto interval = SlotInterval();
      const auto allowance = std::max(interval, settings_.display_interval);
      const auto try_slot = [&](Clock::time_point target) {
        const auto candidate = Place(now, phase->image, previous, target);
        if (!candidate) return;
        auto following_base = base;
        following_base.capacity_at = std::max(base.capacity_at, candidate->accepted_at);
        following_base.budget_at = std::max(base.budget_at, candidate->accepted_at + settings_.output_interval);
        const auto after = Place(now, following_base,
                                Accepted{.accepted_at = candidate->accepted_at, .display_at = candidate->display_at}, now);
        if (candidate->display_at >= after->display_at) return;

        const auto extra = std::max(Clock::duration{}, after->display_at - result.base->display_at);
        const auto successor_age = successor_due
            ? std::max(*successor_due, after->display_at + interval)
                - std::max(*successor_due, result.base->display_at + interval)
            : Clock::duration{};
        const auto phase_tail = phase->image.prepare_cost + phase->image.copy_cost
            + phase->image.submit_cost + phase->image.display_cost;
        if (extra > Clock::duration{} && added_base_age + extra + successor_age > allowance + phase_tail) return;
        result.phase = candidate;
        result.base_after_phase = after;
        result.extra_base_age = extra;
      };
      try_slot(phase->target.value_or(NominalPhaseTime(phase->index)));
      if (!result.phase && !phase->target) {
        try_slot(now);
      }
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
          // has not had a scan opportunity. A later predicted scan alone
          // does not reserve a distinct physical slot for this submission.
          submit = std::max({submit, previous_display,
                             previous_display + settings_.minimum_display_interval - tail});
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
  };

};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
