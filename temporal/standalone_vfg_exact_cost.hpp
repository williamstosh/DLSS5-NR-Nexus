/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing::exact {

namespace internal {

// A QPC difference usually fits in one word. Clipped phase moments and
// weighted suffixes can combine coprime denominators beyond that word.
class Magnitude {
 public:
  Magnitude(uint64_t value = 0) : small_(value) {}

  bool IsZero() const { return large_.empty() && small_ == 0; }
  uint64_t Small() const { return small_; }

  size_t BitWidth() const {
    if (large_.empty()) return std::bit_width(small_);
    return 32 * (large_.size() - 1) + std::bit_width(large_.back());
  }

  friend bool operator==(const Magnitude&, const Magnitude&) = default;

  friend std::strong_ordering operator<=>(const Magnitude& left, const Magnitude& right) {
    if (left.large_.empty() && right.large_.empty()) return left.small_ <=> right.small_;
    if (const auto order = left.large_.size() <=> right.large_.size(); order != 0) return order;
    for (size_t i = left.large_.size(); i > 0; --i) {
      if (const auto order = left.large_[i - 1] <=> right.large_[i - 1]; order != 0) return order;
    }
    return std::strong_ordering::equal;
  }

  friend Magnitude operator+(const Magnitude& left, const Magnitude& right) {
    if (left.large_.empty() && right.large_.empty()
        && left.small_ <= (std::numeric_limits<uint64_t>::max)() - right.small_) {
      return left.small_ + right.small_;
    }
    std::vector<uint32_t> sum(std::max(left.Size(), right.Size()) + 1);
    uint64_t carry = 0;
    for (size_t i = 0; i < sum.size(); ++i) {
      carry += static_cast<uint64_t>(left.Word(i)) + right.Word(i);
      sum[i] = static_cast<uint32_t>(carry);
      carry >>= 32;
    }
    return Magnitude(std::move(sum));
  }

  // Subtraction is used with left >= right.
  friend Magnitude operator-(const Magnitude& left, const Magnitude& right) {
    if (left.large_.empty()) return left.small_ - right.small_;
    auto difference = left.large_;
    uint64_t borrow = 0;
    for (size_t i = 0; i < difference.size(); ++i) {
      const uint64_t subtrahend = static_cast<uint64_t>(right.Word(i)) + borrow;
      borrow = difference[i] < subtrahend;
      difference[i] = static_cast<uint32_t>(difference[i] - subtrahend);
    }
    return Magnitude(std::move(difference));
  }

  friend Magnitude operator*(const Magnitude& left, const Magnitude& right) {
    if (left.IsZero() || right.IsZero()) return 0;
    if (left.large_.empty() && right.large_.empty()
        && left.small_ <= (std::numeric_limits<uint64_t>::max)() / right.small_) {
      return left.small_ * right.small_;
    }
    std::vector<uint32_t> product(left.Size() + right.Size());
    for (size_t i = 0; i < left.Size(); ++i) {
      uint64_t carry = 0;
      for (size_t j = 0; j < right.Size(); ++j) {
        carry += static_cast<uint64_t>(left.Word(i)) * right.Word(j) + product[i + j];
        product[i + j] = static_cast<uint32_t>(carry);
        carry >>= 32;
      }
      product[i + right.Size()] = static_cast<uint32_t>(carry);
    }
    return Magnitude(std::move(product));
  }

  Magnitude ShiftLeft(size_t bits) const {
    if (IsZero() || bits == 0) return *this;
    if (large_.empty() && bits <= 64 - BitWidth()) return small_ << bits;
    const size_t words = bits / 32;
    const size_t shift = bits % 32;
    std::vector<uint32_t> result(words + Size() + 1);
    uint64_t carry = 0;
    for (size_t i = 0; i < Size(); ++i) {
      carry |= static_cast<uint64_t>(Word(i)) << shift;
      result[i + words] = static_cast<uint32_t>(carry);
      carry >>= 32;
    }
    result.back() = static_cast<uint32_t>(carry);
    return Magnitude(std::move(result));
  }

  static std::pair<Magnitude, Magnitude> Divide(const Magnitude& numerator, const Magnitude& denominator) {
    if (numerator < denominator) return {0, numerator};
    if (denominator == 1) return {numerator, 0};
    if (numerator.large_.empty()) {
      return {numerator.small_ / denominator.small_, numerator.small_ % denominator.small_};
    }

    std::vector<uint32_t> quotient(numerator.Size());
    Magnitude remainder;
    for (size_t i = numerator.BitWidth(); i > 0; --i) {
      const size_t bit = i - 1;
      remainder = remainder.ShiftLeft(1);
      if (((numerator.Word(bit / 32) >> (bit % 32)) & 1) != 0) {
        if (remainder.large_.empty()) {
          remainder.small_ |= 1;
        } else {
          remainder.large_.front() |= 1;
        }
      }
      if (remainder >= denominator) {
        remainder = remainder - denominator;
        quotient[bit / 32] |= uint32_t{1} << (bit % 32);
      }
    }
    return {Magnitude(std::move(quotient)), std::move(remainder)};
  }

  friend Magnitude operator/(const Magnitude& numerator, const Magnitude& denominator) {
    return Divide(numerator, denominator).first;
  }

  static Magnitude Gcd(Magnitude first, Magnitude second) {
    while (!second.IsZero()) {
      if (first.large_.empty() && second.large_.empty()) return std::gcd(first.small_, second.small_);
      auto [quotient, remainder] = Divide(first, second);
      first = std::move(second);
      second = std::move(remainder);
    }
    return first;
  }

 private:
  explicit Magnitude(std::vector<uint32_t> words) {
    while (!words.empty() && words.back() == 0) {
      words.pop_back();
    }
    if (words.size() > 2) {
      large_ = std::move(words);
    } else if (!words.empty()) {
      small_ = words[0];
      if (words.size() == 2) {
        small_ |= static_cast<uint64_t>(words[1]) << 32;
      }
    }
  }

  size_t Size() const {
    if (!large_.empty()) return large_.size();
    return small_ > (std::numeric_limits<uint32_t>::max)() ? 2 : 1;
  }

  uint32_t Word(size_t index) const {
    if (!large_.empty()) return index < large_.size() ? large_[index] : 0;
    return index < 2 ? static_cast<uint32_t>(small_ >> (index * 32)) : 0;
  }

  uint64_t small_ = 0;
  std::vector<uint32_t> large_;
};

}  // namespace internal

class Rational {
 public:
  Rational() = default;

  template <std::integral Integer>
  Rational(Integer value, uint64_t denominator = 1)
      : Rational(value < 0, value < 0 ? uint64_t{0} - static_cast<uint64_t>(value) : static_cast<uint64_t>(value),
                 denominator) {}

  // Exact ratio, decimal, or decimal with a base-10 exponent.
  static Rational FromString(std::string_view text) {
    const auto parse = [](std::string_view input) {
      const bool negative = input.starts_with('-');
      if (negative || input.starts_with('+')) {
        input.remove_prefix(1);
      }
      const size_t exponent_at = input.find_first_of("eE");
      int exponent = 0;
      if (exponent_at != std::string_view::npos) {
        auto power = input.substr(exponent_at + 1);
        if (power.starts_with('+')) {
          power.remove_prefix(1);
          if (power.starts_with('-')) throw std::invalid_argument("Invalid decimal exponent");
        }
        if (power.empty()) throw std::invalid_argument("Missing decimal exponent");
        const auto [end, error] = std::from_chars(power.data(), power.data() + power.size(), exponent);
        if (error != std::errc{} || end != power.data() + power.size()) {
          throw std::invalid_argument("Invalid decimal exponent");
        }
        input = input.substr(0, exponent_at);
      }

      Magnitude numerator;
      bool decimal = false;
      bool has_digit = false;
      int64_t scale = exponent;
      for (const char digit : input) {
        if (digit == '.' && !decimal) {
          decimal = true;
          continue;
        }
        if (digit < '0' || digit > '9') throw std::invalid_argument("Invalid rational digit");
        has_digit = true;
        numerator = numerator * 10 + static_cast<uint64_t>(digit - '0');
        if (decimal) {
          --scale;
        }
      }
      if (!has_digit) throw std::invalid_argument("Missing rational digits");
      if (numerator.IsZero()) return Rational{};

      Magnitude power = 1;
      for (int64_t count = scale < 0 ? -scale : scale; count > 0; --count) {
        power = power * 10;
      }
      if (scale < 0) return Rational(negative, std::move(numerator), std::move(power));
      return Rational(negative, numerator * power, 1);
    };

    const size_t separator = text.find('/');
    if (separator == std::string_view::npos) return parse(text);
    return parse(text.substr(0, separator)) / parse(text.substr(separator + 1));
  }

  // Exactly preserves a finite binary64 value when it is itself the input.
  static Rational FromBinary64(double value) {
    if (!std::isfinite(value)) throw std::invalid_argument("Expected a finite rational input");
    if (value == 0.) return {};
    int exponent = 0;
    const double mantissa = std::frexp(std::abs(value), &exponent);
    constexpr int precision = std::numeric_limits<double>::digits;
    const Magnitude numerator = static_cast<uint64_t>(std::ldexp(mantissa, precision));
    exponent -= precision;
    if (exponent >= 0) return Rational(value < 0., numerator.ShiftLeft(exponent), 1);
    return Rational(value < 0., numerator, Magnitude(1).ShiftLeft(-exponent));
  }

  // Legacy replay values only. Match the reference's simplest fraction within
  // two ULP of the input, or retain its shortest round-trip decimal. Real QPC
  // samples and refresh ratios have their own exact inputs.
  static Rational FromLegacyMilliseconds(double value) {
    if (!std::isfinite(value)) throw std::invalid_argument("Expected finite milliseconds");
    if (value == 0.) return {};

    char buffer[32];
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general);
    if (error != std::errc{}) throw std::invalid_argument("Unrepresentable milliseconds");
    const Rational decimal = FromString(std::string_view(buffer, static_cast<size_t>(end - buffer)));
    constexpr uint64_t MAX_DENOMINATOR = 1'000'000;
    if (decimal.denominator_ <= MAX_DENOMINATOR) return decimal;

    Magnitude numerator = decimal.numerator_;
    Magnitude denominator = decimal.denominator_;
    Magnitude p0 = 0, q0 = 1;
    Magnitude p1 = 1, q1 = 0;
    for (;;) {
      auto [whole, remainder] = Magnitude::Divide(numerator, denominator);
      Magnitude next_denominator = q0 + whole * q1;
      if (next_denominator > MAX_DENOMINATOR) break;
      p0 = std::exchange(p1, p0 + whole * p1);
      q0 = std::exchange(q1, std::move(next_denominator));
      numerator = std::exchange(denominator, std::move(remainder));
    }
    const Magnitude scale = (Magnitude(MAX_DENOMINATOR) - q0) / q1;
    const Rational bound(decimal.negative_, p0 + scale * p1, q0 + scale * q1);
    const Rational convergent(decimal.negative_, p1, q1);
    const auto& closest = (Abs(convergent - decimal) <= Abs(bound - decimal) ? convergent : bound);
    const double magnitude = std::abs(value);
    const double previous = std::nextafter(magnitude, 0.);
    const double next = std::nextafter(magnitude, (std::numeric_limits<double>::infinity)());
    const double ulp = (std::isfinite(next) ? next - magnitude : magnitude - previous);
    return std::abs(closest.ToDouble() - value) <= 2. * ulp ? closest : decimal;
  }

  double ToDouble() const {
    if (numerator_.IsZero()) return 0.;
    const auto magnitude_bits = static_cast<int64_t>(numerator_.BitWidth())
                                - static_cast<int64_t>(denominator_.BitWidth());
    const bool below_power = (magnitude_bits >= 0
                                  ? numerator_ < denominator_.ShiftLeft(magnitude_bits)
                                  : numerator_.ShiftLeft(-magnitude_bits) < denominator_);
    const int64_t exponent = magnitude_bits - below_power;
    if (exponent >= std::numeric_limits<double>::max_exponent) {
      return negative_ ? -(std::numeric_limits<double>::infinity)() : (std::numeric_limits<double>::infinity)();
    }

    constexpr int mantissa_bits = std::numeric_limits<double>::digits - 1;
    constexpr int smallest_exponent = std::numeric_limits<double>::min_exponent - 1 - mantissa_bits;
    const int scale = static_cast<int>(std::max<int64_t>(smallest_exponent, exponent - mantissa_bits));
    const Magnitude numerator = (scale < 0 ? numerator_.ShiftLeft(-scale) : numerator_);
    const Magnitude denominator = (scale > 0 ? denominator_.ShiftLeft(scale) : denominator_);
    const auto [whole, remainder] = Magnitude::Divide(numerator, denominator);
    const auto halfway = remainder.ShiftLeft(1) <=> denominator;
    uint64_t significand = whole.Small();
    if (halfway > 0 || (halfway == 0 && (significand & 1) != 0)) {
      ++significand;
    }
    return std::ldexp(negative_ ? -static_cast<double>(significand) : static_cast<double>(significand), scale);
  }

  Rational Floor() const {
    if (denominator_ == 1) return *this;
    auto [whole, remainder] = Magnitude::Divide(numerator_, denominator_);
    if (negative_ && !remainder.IsZero()) {
      whole = whole + 1;
    }
    return Rational(negative_, std::move(whole), 1);
  }

  Rational Ceil() const { return -(-*this).Floor(); }

  friend Rational Abs(Rational value) {
    value.negative_ = false;
    return value;
  }

  Rational operator-() const {
    Rational result = *this;
    result.negative_ = !negative_ && !numerator_.IsZero();
    return result;
  }

  friend bool operator==(const Rational&, const Rational&) = default;

  friend std::strong_ordering operator<=>(const Rational& left, const Rational& right) {
    if (left.negative_ != right.negative_) {
      return left.negative_ ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    const auto order = (left.denominator_ == right.denominator_
                            ? left.numerator_ <=> right.numerator_
                            : left.numerator_ * right.denominator_ <=> right.numerator_ * left.denominator_);
    return left.negative_ ? 0 <=> order : order;
  }

  friend Rational operator+(const Rational& left, const Rational& right) {
    if (left.numerator_.IsZero()) return right;
    if (right.numerator_.IsZero()) return left;
    const Magnitude common = Magnitude::Gcd(left.denominator_, right.denominator_);
    const Magnitude scale_left = right.denominator_ / common;
    const Magnitude scale_right = left.denominator_ / common;
    Magnitude denominator = left.denominator_ * scale_left;
    const Magnitude scaled_left = left.numerator_ * scale_left;
    const Magnitude scaled_right = right.numerator_ * scale_right;
    if (left.negative_ == right.negative_) {
      return Rational(left.negative_, scaled_left + scaled_right, std::move(denominator));
    }
    if (scaled_left >= scaled_right) {
      return Rational(left.negative_, scaled_left - scaled_right, std::move(denominator));
    }
    return Rational(right.negative_, scaled_right - scaled_left, std::move(denominator));
  }

  friend Rational operator-(const Rational& left, const Rational& right) { return left + (-right); }

  friend Rational operator*(const Rational& left, const Rational& right) {
    return Rational(left.negative_ != right.negative_, left.numerator_ * right.numerator_,
                    left.denominator_ * right.denominator_);
  }

  friend Rational operator/(const Rational& left, const Rational& right) {
    return Rational(left.negative_ != right.negative_, left.numerator_ * right.denominator_,
                    left.denominator_ * right.numerator_);
  }

 private:
  using Magnitude = internal::Magnitude;
  friend struct PhaseMoments;

  Rational(bool negative, Magnitude numerator, Magnitude denominator)
      : negative_(negative && !numerator.IsZero()), numerator_(std::move(numerator)), denominator_(std::move(denominator)) {
    if (denominator_.IsZero()) throw std::invalid_argument("Zero rational denominator");
    if (numerator_.IsZero()) {
      denominator_ = 1;
    } else if (denominator_ != 1) {
      const Magnitude divisor = Magnitude::Gcd(numerator_, denominator_);
      if (divisor != 1) {
        numerator_ = numerator_ / divisor;
        denominator_ = denominator_ / divisor;
      }
    }
  }

  bool negative_ = false;
  Magnitude numerator_;
  Magnitude denominator_ = 1;
};

inline Rational FromQpc(int64_t ticks, int64_t origin_ticks, uint64_t frequency) {
  // Unsigned subtraction preserves the full difference even across the
  // signed 64-bit endpoints.
  const uint64_t delta = static_cast<uint64_t>(ticks) - static_cast<uint64_t>(origin_ticks);
  if (ticks < origin_ticks) return -Rational(uint64_t{0} - delta, frequency) * 1000;
  return Rational(delta, frequency) * 1000;
}

struct SourceKnot {
  Rational time;
  uint64_t source;
};

inline Rational PhaseCoordinate(uint64_t source, uint64_t origin, uint32_t multiplier) {
  const Rational distance = (source >= origin ? Rational(source - origin) : -Rational(origin - source));
  return distance * multiplier;
}

struct PhaseError {
  Rational peak;
  Rational area;
};

struct PhaseMoments {
  PhaseMoments(uint64_t source_origin, uint32_t multiplier, const Rational& phase_origin,
               const Rational& low, const Rational& high, const Rational& width,
               const Rational& first, const Rational& second)
      : source_origin_(source_origin), multiplier_(multiplier), phase_origin_(phase_origin), low_(low), high_(high) {
    const auto common_denominator = [](const internal::Magnitude& left, const internal::Magnitude& right) {
      return left * (right / internal::Magnitude::Gcd(left, right));
    };
    const auto denominator = common_denominator(common_denominator(width.denominator_, first.denominator_),
                                                second.denominator_);
    const auto scale = [&](const Rational& moment) {
      return Rational(moment.negative_, moment.numerator_ * (denominator / moment.denominator_), 1);
    };
    denominator_ = Rational(false, denominator, 1);
    width_ = scale(width);
    first_ = scale(first);
    second_ = scale(second);
  }

  // A base uses phase_offset=0. I_k belonging to that base uses k-M.
  PhaseError Compare(uint64_t source, int64_t phase_offset = 0) const {
    const Rational phase = PhaseCoordinate(source, source_origin_, multiplier_) + phase_offset - phase_origin_;
    const Rational area_numerator = ((width_ * phase) - 2 * first_) * phase + second_;
    return {
        .peak = std::max(Abs(low_ - phase), Abs(high_ - phase)),
        .area = area_numerator / denominator_,
    };
  }

 private:
  uint64_t source_origin_;
  uint32_t multiplier_;
  Rational phase_origin_;
  Rational low_;
  Rational high_;
  Rational denominator_;
  Rational width_;
  Rational first_;
  Rational second_;
};

// Knots are ordered by (time, source). Times share a QPC origin. The interval
// is half-open, so a phase crossed exactly at the right edge belongs to the
// following slot. Before/after the known knots, keep the nearest endpoint.
inline PhaseMoments HeldReference(std::span<const SourceKnot> reference, uint64_t fallback_source,
                                  uint32_t multiplier, const Rational& left, const Rational& width) {
  auto next = std::upper_bound(reference.begin(), reference.end(), left,
                               [](const Rational& time, const SourceKnot& knot) { return time < knot.time; });
  const uint64_t source_origin = (reference.empty()           ? fallback_source
                                  : next == reference.begin() ? next->source
                                                              : (next - 1)->source);
  const auto square_sum = [](const Rational& phase) {
    return phase * (phase + 1) * (2 * phase + 1) / 6;
  };

  Rational phase_origin;
  Rational low;
  Rational high;
  Rational first;
  Rational second;
  for (Rational offset; offset < width;) {
    Rational end = width;
    Rational start_phase;
    Rational end_phase;
    if (next != reference.end()) {
      const Rational boundary = next->time - left;
      if (boundary <= offset) {
        ++next;
        continue;
      }
      end = std::min(end, boundary);
    }
    if (!reference.empty()) {
      const auto& knot = (next == reference.begin() ? *next : *(next - 1));
      start_phase = end_phase = PhaseCoordinate(knot.source, source_origin, multiplier);
      if (next != reference.end() && next != reference.begin() && next->source >= knot.source
          && next->time > knot.time && next->source != knot.source) {
        const Rational from_knot = left - knot.time;
        const Rational slope = Rational(next->source - knot.source) * multiplier / (next->time - knot.time);
        end_phase = end_phase + slope * (from_knot + end);
        start_phase = start_phase + slope * (from_knot + offset);
      }
    }

    const Rational duration = end - offset;
    const Rational first_cell = start_phase.Floor();
    const Rational last_cell = std::max(first_cell, end_phase.Ceil() - 1);
    if (offset == 0) {
      phase_origin = first_cell;
    }
    const Rational start_cell = first_cell - phase_origin;
    const Rational end_cell = last_cell - phase_origin;
    low = std::min(low, start_cell);
    high = std::max(high, end_cell);
    if (first_cell == last_cell) {
      first = first + duration * start_cell;
      second = second + duration * start_cell * start_cell;
    } else {
      // Only the two edge cells are partial. Sum the full interior cells
      // analytically, even if source ordinals have a gap.
      const Rational period = duration / (end_phase - start_phase);
      const Rational front = (first_cell + 1 - start_phase) * period;
      const Rational tail = (end_phase - last_cell) * period;
      const Rational count = end_cell - start_cell - 1;
      const Rational interior_first = (start_cell + end_cell) * count * period / 2;
      const Rational interior_second = (square_sum(end_cell - 1) - square_sum(start_cell)) * period;
      first = first + start_cell * front + end_cell * tail + interior_first;
      second = second + start_cell * start_cell * front + end_cell * end_cell * tail + interior_second;
    }
    offset = std::move(end);
    if (next != reference.end()) {
      ++next;
    }
  }
  return PhaseMoments(source_origin, multiplier, phase_origin, low, high, width, first, second);
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing::exact
