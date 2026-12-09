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
    Clock::duration optional_base_delay{};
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
    // The current B's projected producer completion before a CPU-side wait.
    // It is measured from that source, so advancing `now` cannot extend it.
    std::optional<Clock::time_point> base_producer_at;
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
  };

  class Schedule {
   public:
    constexpr Schedule(Settings settings, Clock::time_point started) noexcept
        : settings_(settings), started_(started), anchor_(started) {
      if (settings_.scanned_base_at) {
        anchor_ = *settings_.scanned_base_at + settings_.scanned_base_to_previous;
      } else if (settings_.previous_base) {
        anchor_ = settings_.previous_base->display_at.value_or(settings_.previous_base->accepted_at);
      }
      nominal_base_ = Align(std::max(started, anchor_ + settings_.source_period));
      base_slack_ = std::max(settings_.optional_base_delay, settings_.refresh_period);
      if (base_slack_ <= Clock::duration{}) {
        base_slack_ = std::max({settings_.minimum_display_interval, settings_.output_interval,
                                settings_.source_period / std::max(1u, settings_.multiplier)});
      }
    }

    [[nodiscard]] constexpr Clock::time_point NominalPhaseTime(uint32_t phase) const noexcept {
      return anchor_ + settings_.source_period * phase / std::max(1u, settings_.multiplier);
    }

    constexpr void ObserveBaseScan(Clock::time_point projected_previous_base, Clock::time_point matched_scan) noexcept {
      if (anchor_ == projected_previous_base && settings_.refresh_anchor == matched_scan) return;
      anchor_ = projected_previous_base;
      settings_.refresh_anchor = matched_scan;
      nominal_base_ = Align(std::max(started_, anchor_ + settings_.source_period));
    }

    [[nodiscard]] constexpr Clock::time_point BaseBoundary(
        const Image& base, Clock::time_point earliest_base,
        std::optional<Clock::time_point> successor_due = {},
        Clock::time_point reserved_base_slot = {}) const noexcept {
      auto limit = nominal_base_ + base_slack_;
      if (base.base_producer_at) {
        const auto produced = *base.base_producer_at + base.prepare_cost + base.copy_cost
            + base.submit_cost + base.display_cost;
        // Do not add optional delay to the predecessor's forecast or scan.
        // Otherwise each group can compound delay introduced by the last.
        limit = std::max(nominal_base_, Align(produced) + base_slack_);
      }
      const auto boundary = std::max({limit, earliest_base, reserved_base_slot});
      // Leave a distinct slot for a successor whose source is ready. A
      // successor that can still scan on time leaves room for a useful I.
      return successor_due ? std::min(boundary, std::max(earliest_base, *successor_due - SlotInterval())) : boundary;
    }

    [[nodiscard]] constexpr Clock::duration SlotInterval() const noexcept {
      return std::max({Clock::duration{1}, settings_.refresh_period,
                       settings_.minimum_display_interval, settings_.output_interval});
    }

    // Reuse this schedule across retries and phase decisions for one real B.
    // A new capacity prediction can make B unavoidably late without granting
    // a fresh extension to I. Re-evaluate with the actual acceptance after a flip.
    [[nodiscard]] constexpr Decision Plan(Clock::time_point now, const Image& base,
                                          std::optional<Phase> phase = {},
                                          std::optional<Clock::time_point> successor_due = {},
                                          std::optional<Accepted> previous = {},
                                          Clock::time_point reserved_base_slot = {}) const noexcept {
      if (!previous) {
        previous = settings_.previous_base;
      }
      Decision result{.base = Place(now, base, previous, now)};
      if (!result.base || !phase || phase->index == 0 || phase->index >= settings_.multiplier
          || settings_.source_period <= Clock::duration{}) return result;
      const auto candidate = Place(now, phase->image, previous, phase->target.value_or(NominalPhaseTime(phase->index)));
      if (!candidate) return result;
      auto following_base = base;
      following_base.capacity_at = std::max(base.capacity_at, candidate->accepted_at);
      following_base.budget_at = std::max(base.budget_at, candidate->accepted_at + settings_.output_interval);
      const auto after = Place(now, following_base,
                               Accepted{.accepted_at = candidate->accepted_at, .display_at = candidate->display_at}, now);
      const auto boundary = BaseBoundary(base, result.base->display_at, successor_due, reserved_base_slot);
      if (after->display_at > boundary || candidate->display_at >= after->display_at) return result;
      result.phase = candidate;
      result.base_after_phase = after;
      return result;
    }

    [[nodiscard]] constexpr Clock::time_point ReserveLateBaseSlot(
        Clock::time_point now, const Image& base, const Phase& started_phase, Clock::duration phase_cost,
        std::optional<Clock::time_point> successor_due, std::optional<Accepted> previous) const noexcept {
      if (!base.base_producer_at || phase_cost <= Clock::duration{}) return {};
      const auto independent_base = *base.base_producer_at + base.prepare_cost + base.copy_cost
          + base.submit_cost + base.display_cost;
      // Allow the demonstrated model work and one physical opportunity,
      // subject to one source period and the successor's own display time.
      // This is a single upper bound, never the requested B submit time.
      const auto limit = Align(independent_base) + std::min(settings_.source_period, phase_cost + base_slack_);
      const auto possible = Plan(now, base, started_phase, successor_due, previous, limit);
      return (possible.phase ? limit : Clock::time_point{});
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
    Clock::time_point started_;
    Clock::time_point anchor_;
    Clock::time_point nominal_base_;
    Clock::duration base_slack_;
  };

};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
