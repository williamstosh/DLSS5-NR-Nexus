/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "dynamic_fg_policy.hpp"

namespace renodx::addons::dlss5::temporal_backend::dynamic_fg {

// All durations use the same output clock. Keep explicit physical proxies
// separate from scans; changing the evidence layer starts a new window.
class FeedbackWindow {
 public:
  struct Group {
    double elapsed_ms = 0., source_interval_ms = 0., source_wait_ms = 0., base_age_ms = 0.;
    std::span<const double> gaps_ms;
    uint32_t accepted_mask = 0, readable_mask = 0, missing_base = 0, pacing_mask = 0;
  };

  void Reset() noexcept { *this = {}; }
  [[nodiscard]] bool Empty() const noexcept { return halves_[0].sources == 0; }

  std::optional<Sample> Record(const Group& group, uint32_t multiplier, Evidence evidence) noexcept {
    if (!(group.elapsed_ms > 0.) || !(group.source_interval_ms > 0.) || evidence == Evidence::NONE) return std::nullopt;
    if (multiplier_ != multiplier || evidence_ != evidence) {
      Reset();
      multiplier_ = multiplier;
      evidence_ = evidence;
    }
    auto& half = halves_[half_];
    half.elapsed_ms += group.elapsed_ms;
    half.source_ms += group.source_interval_ms;
    half.wait_ms += std::clamp(group.source_wait_ms, 0., group.source_interval_ms);
    ++half.sources;
    half.accepted += std::popcount(group.accepted_mask);
    half.missing_base += group.missing_base;
    if ((group.accepted_mask & 3u) == 3u) {
      ++half.paired_first;
    }
    half.pacing_mask |= group.pacing_mask;
    for (uint32_t phase = 0; phase < multiplier_; ++phase) {
      half.accepted_phases[phase] += (group.accepted_mask >> phase) & 1u;
      half.readable_phases[phase] += (group.readable_mask >> phase) & 1u;
    }
    if (!group.missing_base) half.ages.Record(group.base_age_ms);
    for (const auto gap : group.gaps_ms) half.gaps.Record(gap);
    if (half.elapsed_ms < 1000.) return std::nullopt;
    if (half_ == 0) {
      half_ = 1;
      return std::nullopt;
    }
    const auto& left = halves_[0];
    const auto& right = halves_[1];
    const auto err = [](auto a, auto b) { return (a && b ? std::max(1., std::abs(*a - *b) / 2.) : 1.); };
    const double sources = left.sources + right.sources;
    const auto supply = EstimateSource((left.source_ms + right.source_ms) / sources,
                                       (left.wait_ms + right.wait_ms) / sources);
    const double left_fps = 1000. * left.accepted / left.elapsed_ms;
    const double right_fps = 1000. * right.accepted / right.elapsed_ms;
    Sample sample{.multiplier = multiplier_, .evidence = evidence_,
        .seconds = (left.elapsed_ms + right.elapsed_ms) / 1000.,
        .shown = static_cast<double>(left.accepted + right.accepted),
        .left_fps = left_fps, .right_fps = right_fps,
        .source_fps = supply.observed, .possible_source_fps = supply.possible,
        .base_age_p95 = left.ages.P95(&right.ages), .gap_p95 = left.gaps.P95(&right.gaps),
        .age_error = err(left.ages.P95(), right.ages.P95()),
        .hold_error = err(ExcessHoldP95(left.gaps.P95(), left_fps), ExcessHoldP95(right.gaps.P95(), right_fps)),
        .missing_base = left.missing_base + right.missing_base, .groups = left.sources + right.sources,
        .pacing_mask = left.pacing_mask | right.pacing_mask,
        .comparable = (multiplier_ != MIN_MULTIPLIER || left.paired_first + right.paired_first != 0)};
    for (uint32_t phase = 0; phase < multiplier_; ++phase) {
      sample.accepted_phases[phase] = left.accepted_phases[phase] + right.accepted_phases[phase];
      sample.readable_phases[phase] = left.readable_phases[phase] + right.readable_phases[phase];
      if (phase != 0 && left.accepted_phases[phase] + 1 < left.sources
          && right.accepted_phases[phase] + 1 < right.sources) sample.late_phase_mask |= 1u << phase;
    }
    // Subsequent decisions require fresh intervals, not the same samples
    // counted twice as independent votes.
    Reset();
    return sample;
  }

 private:
  struct Hist {
    static constexpr size_t BINS = 256;
    std::array<uint32_t, BINS> bins{};
    uint32_t count = 0;
    double longest = 0.;

    void Record(double value) noexcept {
      if (!(value >= 0.) || !std::isfinite(value)) return;
      ++bins[static_cast<size_t>(std::min<double>(value, BINS - 1))];
      ++count;
      longest = std::max(longest, value);
    }

    std::optional<double> P95(const Hist* other = nullptr) const noexcept {
      const auto size = count + (other != nullptr ? other->count : 0u);
      if (size < 20) return std::nullopt;
      const auto rank = size - size / 20;
      uint32_t seen = 0;
      for (size_t i = 0; i + 1 < BINS; ++i) {
        seen += bins[i] + (other != nullptr ? other->bins[i] : 0u);
        if (seen >= rank) return static_cast<double>(i + 1);
      }
      return std::max(longest, other != nullptr ? other->longest : 0.);
    }
  };

  struct Half {
    Hist ages, gaps;
    double elapsed_ms = 0., source_ms = 0., wait_ms = 0.;
    uint32_t sources = 0, accepted = 0, missing_base = 0, pacing_mask = 0, paired_first = 0;
    std::array<uint32_t, MAX_MULTIPLIER> accepted_phases{}, readable_phases{};
  };

  std::array<Half, 2> halves_;
  size_t half_ = 0;
  uint32_t multiplier_ = 0;
  Evidence evidence_ = Evidence::NONE;
};

}  // namespace renodx::addons::dlss5::temporal_backend::dynamic_fg
