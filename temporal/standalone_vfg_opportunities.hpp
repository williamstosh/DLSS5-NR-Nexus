#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>

#include "standalone_vfg_exact_cost.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing {

[[nodiscard]] constexpr double FixedDecisionAt(double scan, double refresh_period, double remaining_work,
                                                double timer_latency) noexcept {
  return (std::max)(scan - refresh_period, scan - remaining_work - timer_latency);
}

[[nodiscard]] inline bool SameContinuousOpportunity(
    double planned, double live, double width, double waited_for, double observed_lateness) noexcept {
  return planned == waited_for && observed_lateness >= 0. && live >= planned && live < planned + width
      && live <= std::nextafter(planned + observed_lateness, std::numeric_limits<double>::infinity());
}

class FixedOpportunityClock {
 public:
  FixedOpportunityClock() = default;

  FixedOpportunityClock(int64_t anchor_ordinal, double anchor_ms,
                        uint32_t refresh_numerator, uint32_t refresh_denominator,
                        uint32_t cap_fps = 0, double phase = 0.) {
    Reset(anchor_ordinal, anchor_ms, refresh_numerator, refresh_denominator, cap_fps, phase);
  }

  // The phase is local to the trusted anchor. Pass zero cap when another owner
  // enforces the output budget. Keep the clock across source pairs and misses.
  bool Reset(int64_t anchor_ordinal, double anchor_ms,
             uint32_t refresh_numerator, uint32_t refresh_denominator,
             uint32_t cap_fps = 0, double phase = 0.,
             std::optional<exact::Rational> exact_anchor = std::nullopt) {
    if (refresh_numerator == 0 || refresh_denominator == 0
        || !std::isfinite(anchor_ms) || !(phase >= 0. && phase < 1.)) {
      refresh_span_ms_ = 0.;
      return false;
    }

    anchor_ordinal_ = anchor_ordinal;
    anchor_ms_ = anchor_ms;
    exact_anchor_ms_ = std::move(exact_anchor);
    refresh_span_ms_ = 1000. * refresh_denominator;
    refresh_numerator_ = refresh_numerator;

    const uint64_t cap_numerator = static_cast<uint64_t>(cap_fps) * refresh_denominator;
    if (cap_numerator == 0 || cap_numerator >= refresh_numerator) {
      entitlement_numerator_ = 1;
      entitlement_denominator_ = 1;
      phase_ticks_ = 0;
      return true;
    }

    const uint32_t rate = static_cast<uint32_t>(cap_numerator);
    const uint32_t divisor = std::gcd(rate, refresh_numerator);
    entitlement_numerator_ = rate / divisor;
    entitlement_denominator_ = refresh_numerator / divisor;

    // On integer refresh ordinals, only the phase's rational bucket affects
    // floor(j*a + phase). Compare to the representable boundary so PhaseAt()
    // can re-anchor the same rate without losing a bucket to roundoff.
    phase_ticks_ = static_cast<uint32_t>(std::round(phase * entitlement_denominator_));
    if (phase < static_cast<double>(phase_ticks_) / entitlement_denominator_) {
      --phase_ticks_;
    }
    return true;
  }

  bool IsValid() const { return refresh_span_ms_ > 0.; }

  double PeriodMs() const { return refresh_span_ms_ / refresh_numerator_; }

  double TimeOf(int64_t ordinal) const {
    if (!IsValid()) return std::numeric_limits<double>::quiet_NaN();

    // Difference in the integer domain preserves adjacent slots even when the
    // absolute trusted ordinal is large. Unsigned subtraction permits either end
    // of the signed ordinal range.
    const auto unsigned_ordinal = static_cast<uint64_t>(ordinal);
    const auto unsigned_anchor = static_cast<uint64_t>(anchor_ordinal_);
    const double offset = (ordinal >= anchor_ordinal_
                               ? static_cast<double>(unsigned_ordinal - unsigned_anchor)
                               : -static_cast<double>(unsigned_anchor - unsigned_ordinal));
    return anchor_ms_ + ((offset * refresh_span_ms_) / refresh_numerator_);
  }

  exact::Rational ExactTimeOf(int64_t ordinal) const {
    const auto anchor = (exact_anchor_ms_ ? *exact_anchor_ms_ : exact::Rational::FromLegacyMilliseconds(anchor_ms_));
    const exact::Rational period(static_cast<uint64_t>(refresh_span_ms_), refresh_numerator_);
    const auto slot = static_cast<uint64_t>(ordinal);
    const auto anchor_slot = static_cast<uint64_t>(anchor_ordinal_);
    return (ordinal >= anchor_ordinal_ ? anchor + period * (slot - anchor_slot)
                                      : anchor - period * (anchor_slot - slot));
  }

  bool Allowed(int64_t ordinal) const {
    return IsValid() && EntitlementRemainder(ordinal) < entitlement_numerator_;
  }

  // An equivalent entitlement phase for re-anchoring at the same active rate.
  double PhaseAt(int64_t ordinal) const {
    if (!IsValid()) return 0.;
    return static_cast<double>(EntitlementRemainder(ordinal)) / entitlement_denominator_;
  }

  std::optional<int64_t> NextAllowed(int64_t after) const {
    if (!IsValid()) return std::nullopt;

    const uint32_t remaining = entitlement_denominator_ - EntitlementRemainder(after);
    const int64_t offset = 1 + ((remaining - 1) / entitlement_numerator_);
    if (after > (std::numeric_limits<int64_t>::max)() - offset) return std::nullopt;
    return after + offset;
  }

  std::optional<int64_t> FirstAllowedAtOrAfter(double time_ms) const {
    const auto ordinal = FirstAtOrAfter(time_ms);
    if (!ordinal || Allowed(*ordinal)) return ordinal;
    return NextAllowed(*ordinal);
  }

  std::optional<int64_t> FirstAtOrAfter(double time_ms) const {
    if (!IsValid() || !std::isfinite(time_ms)) return std::nullopt;
    constexpr auto MIN_ORDINAL = (std::numeric_limits<int64_t>::min)();
    constexpr auto MAX_ORDINAL = (std::numeric_limits<int64_t>::max)();
    constexpr double SIGNED_ORDINAL_LIMIT = 0x1p63;
    const double estimate = static_cast<double>(anchor_ordinal_)
                            + std::ceil((time_ms - anchor_ms_) / PeriodMs());
    if (estimate >= -SIGNED_ORDINAL_LIMIT && estimate < SIGNED_ORDINAL_LIMIT) {
      auto ordinal = static_cast<int64_t>(estimate);
      if (ordinal > MIN_ORDINAL && TimeOf(ordinal - 1) >= time_ms) {
        --ordinal;
      } else if (ordinal < MAX_ORDINAL && TimeOf(ordinal) < time_ms) {
        ++ordinal;
      }
      if ((ordinal == MIN_ORDINAL || TimeOf(ordinal - 1) < time_ms) && TimeOf(ordinal) >= time_ms) {
        return ordinal;
      }
    }

    // Use the forward clock as the authority for ties and for extreme ordinals
    // where the time-to-ordinal estimate loses integer precision.
    if (TimeOf(MAX_ORDINAL) < time_ms) return std::nullopt;
    int64_t low = MIN_ORDINAL;
    int64_t high = MAX_ORDINAL;
    while (low < high) {
      const int64_t middle = std::midpoint(low, high);
      if (TimeOf(middle) < time_ms) {
        low = middle + 1;
      } else {
        high = middle;
      }
    }
    return low;
  }

 private:
  uint32_t EntitlementRemainder(int64_t ordinal) const {
    const int64_t denominator = entitlement_denominator_;
    // Reduce the signed offset before multiplying; no accumulated refresh
    // time or entitlement depends on the length of the session.
    int64_t offset = ((ordinal % denominator) - (anchor_ordinal_ % denominator)) % denominator;
    if (offset < 0) {
      offset += denominator;
    }
    const uint64_t entitlement = static_cast<uint64_t>(offset) * entitlement_numerator_ + phase_ticks_;
    return static_cast<uint32_t>(entitlement % entitlement_denominator_);
  }

  int64_t anchor_ordinal_ = 0;
  double anchor_ms_ = 0.;
  std::optional<exact::Rational> exact_anchor_ms_;
  double refresh_span_ms_ = 0.;
  uint32_t refresh_numerator_ = 1;
  uint32_t entitlement_numerator_ = 1;
  uint32_t entitlement_denominator_ = 1;
  uint32_t phase_ticks_ = 0;
};

class FixedRefreshClassifier {
 public:
  void Reset(uint32_t refresh_numerator, uint32_t refresh_denominator) {
    refresh_numerator_ = refresh_numerator;
    refresh_denominator_ = refresh_denominator;
    candidate_clock_ = {};
    aligned_intervals_ = 0;
    last_matched_.reset();
  }

  // Clock-only samples may contradict the grid. Confirm it with new scans
  // matched to this chain's own presents, regardless of the requested sync.
  bool Observe(int64_t ordinal, double qpc_ms, bool matches_present) {
    if (!std::isfinite(qpc_ms)) return IsFixed();
    if (candidate_clock_.IsValid()) {
      if (ordinal < last_ordinal_ || (ordinal > last_ordinal_ && qpc_ms <= last_qpc_ms_)) return IsFixed();
      if (ordinal == last_ordinal_ && (!matches_present || last_matched_ == ordinal)) return IsFixed();

      // Compare against the same measured anchor, even across missed polls.
      // A narrow phase band allows timestamp jitter without matching a
      // different cadence by rounding each isolated interval to a grid cell.
      const double phase_error_ms = std::abs(qpc_ms - candidate_clock_.TimeOf(ordinal));
      if (phase_error_ms <= candidate_clock_.PeriodMs() / 8.) {
        if (matches_present && aligned_intervals_ < REQUIRED_INTERVALS) {
          ++aligned_intervals_;
        }
      } else {
        candidate_clock_ = {};
        aligned_intervals_ = 0;
      }
    }
    if (!candidate_clock_.IsValid() && matches_present) {
      candidate_clock_.Reset(ordinal, qpc_ms, refresh_numerator_, refresh_denominator_);
      aligned_intervals_ = 0;
    }
    if (matches_present) last_matched_ = ordinal;
    last_ordinal_ = ordinal;
    last_qpc_ms_ = qpc_ms;
    return IsFixed();
  }

  bool IsFixed() const { return aligned_intervals_ == REQUIRED_INTERVALS; }

 private:
  static constexpr unsigned int REQUIRED_INTERVALS = 2;
  FixedOpportunityClock candidate_clock_;
  uint32_t refresh_numerator_ = 0;
  uint32_t refresh_denominator_ = 0;
  int64_t last_ordinal_ = 0;
  double last_qpc_ms_ = 0.;
  unsigned int aligned_intervals_ = 0;
  std::optional<int64_t> last_matched_;
};

// Only feed adjacent, actual same-chain intervals. A configured cap can
// coexist with an observation when it caused no idle gap in that interval.
inline bool CanObserveVariableRefresh(bool queue_backed_interval, bool cap_gap_in_interval) {
  return queue_backed_interval && !cap_gap_in_interval;
}

class VariableRefresh {
 public:
  explicit VariableRefresh(uint32_t multiplier = 2, double seed_ms = 0.) {
    Reset(multiplier, seed_ms);
  }

  void Reset(uint32_t multiplier, double seed_ms = 0.) {
    const double half_life = (std::max)(2., (std::clamp<uint32_t>(multiplier, 2, 8) + 1.) / 2.);
    decay_ = std::exp2(-1. / half_life);
    seed_ms_ = (std::isfinite(seed_ms) && seed_ms > 0. ? seed_ms : 0.);
    period_ms_ = seed_ms_;
    next_sample_ = 0;
    sample_count_ = 0;
  }

  // The caller supplies an actual, same-chain opportunity interval. Capacity
  // gaps, cap skips and predicted intervals never update this history.
  bool Observe(double interval_ms) {
    if (!std::isfinite(interval_ms) || interval_ms <= 0.) return false;
    intervals_[next_sample_] = interval_ms;
    next_sample_ = (next_sample_ + 1) % intervals_.size();
    sample_count_ = (std::min)(sample_count_ + 1, intervals_.size());

    struct Vote {
      double interval_ms;
      double weight;
    };
    std::array<Vote, HISTORY_SIZE + 1> votes;
    std::size_t vote_count = 0;
    double weight = 1. - decay_;
    double total = 0.;
    for (std::size_t age = 0; age < sample_count_ && weight >= 1e-12; ++age) {
      const std::size_t index = (next_sample_ + intervals_.size() - 1 - age) % intervals_.size();
      votes[vote_count++] = {.interval_ms = intervals_[index], .weight = weight};
      total += weight;
      weight *= decay_;
    }
    if (seed_ms_ > 0. && total < 0.5) {
      votes[vote_count++] = {.interval_ms = seed_ms_, .weight = 1. - total};
      total = 1.;
    }

    const auto end = votes.begin() + vote_count;
    std::sort(votes.begin(), end, [](const Vote& a, const Vote& b) {
      return a.interval_ms < b.interval_ms;
    });
    const double midpoint = total / 2.;
    double cumulative = 0.;
    for (auto vote = votes.begin(); vote != end; ++vote) {
      cumulative += vote->weight;
      if (cumulative >= midpoint) {
        period_ms_ = vote->interval_ms;
        break;
      }
    }
    return true;
  }

  // Zero means there is no estimate yet.
  double PeriodMs() const { return period_ms_; }
  bool HasObservations() const { return sample_count_ != 0; }

 private:
  // Even at 8x (half-life 4.5 opportunities), the omitted mass is below 1e-12.
  static constexpr std::size_t HISTORY_SIZE = 192;
  std::array<double, HISTORY_SIZE> intervals_{};
  std::size_t next_sample_ = 0;
  std::size_t sample_count_ = 0;
  double decay_ = 0.;
  double seed_ms_ = 0.;
  double period_ms_ = 0.;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing
