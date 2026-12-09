/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <optional>
#include <span>

#include "standalone_vfg_schedule.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing {

inline constexpr std::size_t MAX_FORECAST_SAMPLES = 16;
inline constexpr std::size_t MAX_FORECAST_WORLDS =
    1 + (MAX_FORECAST_SAMPLES * (MAX_FORECAST_SAMPLES - 1) / 2);

class SampleHistory {
 public:
  void Record(double duration) noexcept {
    if (!std::isfinite(duration) || duration <= 0.) return;
    durations_[next_] = duration;
    next_ = (next_ + 1) % durations_.size();
    count_ = std::min(count_ + 1, durations_.size());
  }

  [[nodiscard]] std::span<const double> Durations() const noexcept {
    return {durations_.data(), count_};
  }

 private:
  std::array<double, MAX_FORECAST_SAMPLES> durations_{};
  std::size_t count_ = 0;
  std::size_t next_ = 0;
};

struct CandidateForecast {
  // Comparable durations from the current milestone to usable publication.
  // A measured total preserves the stage overlap and dependencies of that path.
  SampleHistory stage_samples;
  double sampled_at = 0.;
  double elapsed = 0.;
  // Only costs after publication belong here.
  double copy_tail = 0.;
  std::optional<double> ready_at;
  // Private generation can finish before this physical copy window opens.
  std::optional<double> writable_at;
  // Absolute lower bound for a display opportunity, such as a proven media time.
  std::optional<double> not_before;
  // Exclusive upper bound. A currently ready phase can lose future eligibility.
  std::optional<double> expires_before;
};

[[nodiscard]] inline double EarliestCompletion(const CandidateForecast& candidate, double publication) noexcept {
  return std::max({candidate.sampled_at, publication, candidate.writable_at.value_or(candidate.sampled_at)})
      + candidate.copy_tail;
}

[[nodiscard]] inline bool CanReach(const CandidateForecast& candidate, double opportunity) noexcept {
  if (!candidate.ready_at || !std::isfinite(candidate.copy_tail) || candidate.copy_tail < 0.) return false;
  if (candidate.not_before && opportunity < *candidate.not_before) return false;
  if (candidate.expires_before && opportunity >= *candidate.expires_before) return false;
  return EarliestCompletion(candidate, *candidate.ready_at) <= opportunity;
}

[[nodiscard]] inline std::optional<double> ObserveBaseOpportunity(std::optional<double> observed,
    std::optional<double> preceding_base, const CandidateForecast& base, double slot) noexcept {
  if (observed) return observed;
  if ((preceding_base && *preceding_base >= slot) || !CanReach(base, slot)) return std::nullopt;
  return slot;
}

struct WorldSet {
  std::array<World, MAX_FORECAST_WORLDS> worlds{};
  std::size_t count = 0;

  [[nodiscard]] std::span<const World> View() const noexcept {
    return {worlds.data(), count};
  }
};

[[nodiscard]] inline WorldSet BuildWorlds(
    std::span<const CandidateForecast> candidates,
    std::span<const Opportunity> opportunities,
    ReadyMask root_ready, bool forecast_first = false) {
  WorldSet result;
  if (opportunities.empty()) return result;

  const auto candidate_count = std::min(candidates.size(), std::size_t{MAX_CANDIDATES});
  const auto slot_count = std::min(opportunities.size(), std::size_t{MAX_SLOTS});
  for (std::size_t i = 0; i < candidate_count; ++i) {
    if (!CanReach(candidates[i], opportunities[0].time)) {
      root_ready &= ~(ReadyMask{1} << i);
    }
  }

  struct ReadyTimes {
    std::array<double, MAX_FORECAST_SAMPLES> sorted{};
    std::size_t count = 0;
  };

  std::array<ReadyTimes, MAX_CANDIDATES> times{};
  std::array<bool, MAX_FORECAST_SAMPLES + 1> counts_seen{};
  for (std::size_t i = 0; i < candidate_count; ++i) {
    if ((root_ready & (ReadyMask{1} << i)) != 0) continue;

    const auto& candidate = candidates[i];
    const auto not_before = candidate.not_before.value_or(-std::numeric_limits<double>::infinity());
    if (!std::isfinite(candidate.copy_tail) || candidate.copy_tail < 0.
        || (candidate.not_before && !std::isfinite(not_before))) continue;

    auto& ready = times[i];
    if (candidate.ready_at) {
      if (std::isfinite(*candidate.ready_at)) {
        ready.sorted[ready.count++] = std::max(not_before, EarliestCompletion(candidate, *candidate.ready_at));
      }
    } else if (std::isfinite(candidate.sampled_at) && std::isfinite(candidate.elapsed) && candidate.elapsed >= 0.) {
      for (const auto duration : candidate.stage_samples.Durations()) {
        if (duration <= candidate.elapsed) continue;
        const auto publication = candidate.sampled_at + (duration - candidate.elapsed);
        ready.sorted[ready.count++] = std::max(not_before, EarliestCompletion(candidate, publication));
      }
    }
    std::sort(ready.sorted.begin(), ready.sorted.begin() + ready.count);
    counts_seen[ready.count] = true;
  }

  // Every j/n is exact on this scale, so coincident rank breaks share one cut.
  constexpr auto RANK_SCALE = [] {
    std::size_t scale = 1;
    for (std::size_t n = 2; n <= MAX_FORECAST_SAMPLES; ++n) {
      scale = std::lcm(scale, n);
    }
    return scale;
  }();
  std::array<std::size_t, MAX_FORECAST_WORLDS + 1> cuts{};
  std::size_t cut_count = 1;
  for (std::size_t n = 2; n < counts_seen.size(); ++n) {
    if (!counts_seen[n]) continue;
    for (std::size_t j = 1; j < n; ++j) {
      cuts[cut_count++] = j * (RANK_SCALE / n);
    }
  }
  cuts[cut_count++] = RANK_SCALE;
  std::sort(cuts.begin(), cuts.begin() + cut_count);

  for (std::size_t i = 1; i < cut_count; ++i) {
    const auto lo = cuts[i - 1];
    const auto hi = cuts[i];
    if (lo == hi) continue;

    World world{};
    world.ready[0] = root_ready;
    for (std::size_t j = (forecast_first ? 0 : 1); j < slot_count; ++j) {
      world.ready[j] = root_ready;
      for (std::size_t c = 0; c < candidate_count; ++c) {
        const auto bit = ReadyMask{1} << c;
        const auto expires_before = candidates[c].expires_before;
        if (expires_before && opportunities[j].time >= *expires_before) {
          world.ready[j] &= ~bit;
          continue;
        }

        const auto& ready = times[c];
        if (ready.count == 0) continue;

        // Marginal histories share a workload rank when no joint history is available.
        const auto predicted = ready.sorted[(lo * ready.count) / RANK_SCALE];
        if (predicted <= opportunities[j].time) {
          world.ready[j] |= bit;
        }
      }
    }
    world.probability = static_cast<double>(hi - lo) / RANK_SCALE;
    world.exact_probability.emplace(hi - lo, RANK_SCALE);

    // Higher workload ranks can only remove readiness at a given slot, so all
    // worlds with the same observable sequence are contiguous.
    if (result.count != 0 && result.worlds[result.count - 1].ready == world.ready) {
      result.worlds[result.count - 1].probability += world.probability;
      auto& exact_mass = *result.worlds[result.count - 1].exact_probability;
      exact_mass = exact_mass + *world.exact_probability;
    } else {
      result.worlds[result.count++] = world;
    }
  }
  return result;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing
