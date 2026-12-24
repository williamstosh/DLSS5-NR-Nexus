/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#if defined(_WIN32)
#include <d3d12.h>
#include <wrl/client.h>

#include <bit>
#include <cstring>

#include "../temporal_backend_api.hpp"
#include "standalone_xefg_virtual_camera.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_camera {

inline constexpr size_t MAX_SAMPLES = 192;

struct FrameId {
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  bool operator==(const FrameId&) const = default;
};

// Coordinates are in the active render rectangle, not the backing texture.
// A native sample carries reverse device depth (near = 1). An estimated
// sample carries decoded relative inverse depth, in model units.
struct Sample {
  float current_u = 0.f, current_v = 0.f;
  float previous_u = 0.f, previous_v = 0.f;
  float current_depth = 0.f, previous_depth = 0.f;
  float confidence = 0.f;
  float visible = 0.f;
};
static_assert(sizeof(Sample) == 8 * sizeof(float));

struct Projection {
  // Focal scales and optical center are in D3D NDC, without jitter.
  float focal_x = 0.f, focal_y = 0.f;
  float center_x = 0.f, center_y = 0.f;
  // Camera depth units: Z = inverse_numerator / (depth + inverse_offset).
  // A zero offset means infinite far plane; units may be an estimated gauge.
  float inverse_offset = 0.f, inverse_numerator = 0.f;
  bool operator==(const Projection&) const = default;
};

struct Pair {
  FrameId previous;
  FrameId current;
  uint32_t width = 0, height = 0;
  std::span<const Sample> samples;
  // These pointers denote independently measured, matching projection
  // parameters, never generic fallback FOV or near/far values.
  const Projection* previous_projection = nullptr;
  const Projection* current_projection = nullptr;
  bool inverted_depth = true;
  bool discontinuity = false;
  bool relative_inverse_depth = false;
};

enum class ResultCode : uint8_t {
  READY,
  NO_PAIR,
  TOO_FEW_MATCHES,
  DEGENERATE_GEOMETRY,
  UNOBSERVABLE_CALIBRATION,
  NON_RIGID_GEOMETRY,
  INCONSISTENT_PROJECTION,
  HELD_OUT_MISMATCH
};

enum class ProjectionFailure : uint8_t {
  NONE, MEASURED_PARAMETERS, ESTIMATED_INVERSE_GAUGE, CLIP_PARAMETERS, RELATIVE_DEPTH_NOT_CURRENT_VIEW
};

enum class ProjectionSource : uint8_t { UNKNOWN,
                                        MEASURED,
                                        RECONSTRUCTED };

struct DeviceDepthMap {
  float scale = 1.f;
  float bias = 0.f;
  bool Needed() const { return scale != 1.f || bias != 0.f; }
  bool Valid() const {
    return std::isfinite(bias) && bias <= 0.f && std::isfinite(scale) && scale == 1.f - bias;
  }

  float Convert(float inverse_depth) const {
    return (inverse_depth == 0.f ? 0.f : inverse_depth + (inverse_depth - 1.f) * -bias);
  }
};

inline std::optional<std::array<float, 2>> MotionDejitterCorrection(
    const std::array<float, 2>& previous_jitter_pixels, const std::array<float, 2>& current_jitter_pixels,
    const std::array<float, 2>& current_motion_scale, const std::array<uint32_t, 2>& previous_extent,
    const std::array<uint32_t, 2>& current_extent) {
  std::array<float, 2> correction{};
  for (size_t i = 0; i < 2; ++i) {
    if (previous_extent[i] == 0 || current_extent[i] == 0 || current_motion_scale[i] == 0.f) {
      return std::nullopt;
    }
    // The input uses current-to-previous vectors. The previous jitter must
    // refer to the current guide grid; the declared scale converts raw MV
    // values to pixels, as in the existing native pre-FG guide conversion.
    const float previous_on_current_grid = previous_jitter_pixels[i] * static_cast<float>(current_extent[i])
        / static_cast<float>(previous_extent[i]);
    correction[i] = (current_jitter_pixels[i] - previous_on_current_grid) / current_motion_scale[i];
    if (!std::isfinite(correction[i])) return std::nullopt;
  }
  return correction;
}

struct DepthRect {
  uint32_t x = 0, y = 0, width = 0, height = 0;

  bool Fits(uint32_t texture_width, uint32_t texture_height) const {
    return width != 0 && height != 0 && x <= texture_width && y <= texture_height
           && width <= texture_width - x && height <= texture_height - y;
  }
  bool operator==(const DepthRect&) const = default;
};

inline DepthRect MapDepthRect(const DepthRect& source, uint32_t source_width, uint32_t source_height,
                              uint32_t depth_width, uint32_t depth_height) {
  if (!source.Fits(source_width, source_height) || depth_width == 0 || depth_height == 0) return {};
  const uint64_t x = static_cast<uint64_t>(source.x) * depth_width;
  const uint64_t y = static_cast<uint64_t>(source.y) * depth_height;
  const uint64_t width = static_cast<uint64_t>(source.width) * depth_width;
  const uint64_t height = static_cast<uint64_t>(source.height) * depth_height;
  if (x % source_width != 0 || y % source_height != 0 || width % source_width != 0 || height % source_height != 0) return {};
  return {.x = static_cast<uint32_t>(x / source_width), .y = static_cast<uint32_t>(y / source_height),
          .width = static_cast<uint32_t>(width / source_width), .height = static_cast<uint32_t>(height / source_height)};
}

struct DepthDomain {
  FrameId frame;
  DepthRect active;
  uint64_t known = 0, unknown = 0, invalid = 0;
  float minimum = std::numeric_limits<float>::infinity();
  float maximum = 0.f;

  bool Admits(FrameId expected, const DeviceDepthMap& map) const {
    const uint64_t pixels = static_cast<uint64_t>(active.width) * active.height;
    if (frame != expected || expected.epoch == 0 || expected.sequence == 0 || known == 0
        || invalid != 0 || known + unknown != pixels || !map.Valid()
        || !(minimum > 0.f && maximum >= minimum && maximum <= 1.f)) return false;
    // The shader's map is monotone, anchored at q = 1, and never increases q.
    // The lower endpoint must remain a nonzero R16_FLOAT value after the three
    // float32 operations (guard their combined rounding, not scene depth).
    const double weight = -static_cast<double>(map.bias);
    const double rounding = 4. * std::numeric_limits<float>::epsilon() * (minimum + weight);
    const double lower = std::fma(static_cast<double>(minimum) - 1., weight, minimum) - rounding;
    return lower >= 0x1p-24;
  }
};

struct Result {
  FrameId frame;
  FrameId previous;
  ResultCode code = ResultCode::NO_PAIR;
  ProjectionFailure projection_failure = ProjectionFailure::NONE;
  ProjectionSource projection_source = ProjectionSource::UNKNOWN;
  Projection parameters;
  Projection previous_parameters;
  DeviceDepthMap device_depth;
  DeviceDepthMap previous_device_depth;
  std::array<float, 16> view{};
  std::array<float, 16> projection{};
  std::array<float, 16> previous_view{};
  std::array<float, 16> previous_projection{};
  uint32_t fit_matches = 0, fit_inliers = 0;
  uint32_t held_out_matches = 0, held_out_inliers = 0;
  float held_out_p50_px = 0.f, held_out_p80_px = 0.f;
  float held_out_p80_depth = 0.f;
  bool reset_history = true;

  explicit operator bool() const { return code == ResultCode::READY; }
};

namespace internal {

using Vec3 = std::array<double, 3>;
using Matrix3 = std::array<Vec3, 3>;
using Vec4 = std::array<double, 4>;
using Projective = std::array<Vec4, 4>;

inline constexpr Matrix3 IDENTITY{{{1., 0., 0.}, {0., 1., 0.}, {0., 0., 1.}}};

struct Pose {
  Matrix3 rotation = IDENTITY;
  Vec3 translation{};
};

struct Track {
  Vec4 input;
  Vec3 target;
  double weight = 0.;
};

struct Normalization {
  double input_center = 0., input_scale = 1.;
  double output_center = 0., output_scale = 1.;
};

inline double Dot(const Vec3& a, const Vec3& b) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline Matrix3 Multiply(const Matrix3& a, const Matrix3& b) {
  Matrix3 out{};
  for (size_t row = 0; row < 3; ++row) {
    for (size_t col = 0; col < 3; ++col) {
      out[row][col] = a[row][0] * b[0][col] + a[row][1] * b[1][col] + a[row][2] * b[2][col];
    }
  }
  return out;
}

inline Vec3 Apply(const Matrix3& matrix, const Vec3& point) {
  return {Dot(matrix[0], point), Dot(matrix[1], point), Dot(matrix[2], point)};
}

inline bool Valid(const Projection& parameters) {
  return std::isfinite(parameters.focal_x) && parameters.focal_x > 0.f
         && std::isfinite(parameters.focal_y) && parameters.focal_y > 0.f
         && std::isfinite(parameters.center_x) && std::isfinite(parameters.center_y)
         && std::isfinite(parameters.inverse_offset) && parameters.inverse_offset >= 0.f
         && std::isfinite(parameters.inverse_numerator) && parameters.inverse_numerator > 0.f;
}

inline bool FitDepthValid(Projection p, bool relative_inverse_depth) {
  // The unit endpoint for normalized device depth does not constrain the
  // offset of an unbounded relative inverse-depth fit.
  if (!std::isfinite(p.inverse_offset) || (!relative_inverse_depth && p.inverse_offset <= -1.f + 1.e-6f)) return false;
  p.inverse_offset = 0.f;
  return Valid(p);
}
inline Projection DeviceDepthProjection(const Projection& raw, DeviceDepthMap* map) {
  *map = {};
  if (raw.inverse_offset >= 0.f) return raw;
  const auto offset = static_cast<double>(raw.inverse_offset);
  const auto bias = static_cast<float>(offset / (1. + offset));
  const float scale = 1.f - bias;
  *map = {.scale = scale, .bias = bias};
  auto device = raw;
  device.inverse_offset = 0.f;
  device.inverse_numerator *= scale;
  return device;
}

inline std::array<float, 16> SdkView(const Pose& pose) {
  std::array<float, 16> result{};
  // The solver uses column vectors; DirectX/SDK matrices are row-vector matrices.
  for (size_t row = 0; row < 3; ++row) {
    for (size_t col = 0; col < 3; ++col) {
      result[4 * row + col] = static_cast<float>(pose.rotation[col][row]);
    }
    result[12 + row] = static_cast<float>(pose.translation[row]);
  }
  result[15] = 1.f;
  return result;
}

inline std::array<float, 16> SdkProjection(const Projection& calibration, bool inverted) {
  const float z_scale = (inverted ? -calibration.inverse_offset : 1.f + calibration.inverse_offset);
  const float z_offset = (inverted ? calibration.inverse_numerator : -calibration.inverse_numerator);
  return {calibration.focal_x, 0.f, 0.f, 0.f,
          0.f, calibration.focal_y, 0.f, 0.f,
          calibration.center_x, calibration.center_y, z_scale, 1.f,
          0.f, 0.f, z_offset, 0.f};
}

inline std::optional<float> RelativeDeviceDepthScale(std::span<const float, 16> projection) {
  // For a row-vector perspective matrix, device Z is A + C / distance
  // along the viewing axis. A real projection can have either handedness.
  if (!std::ranges::all_of(projection, [](float value) { return std::isfinite(value); })
      || projection[2] != 0.f || projection[3] != 0.f || projection[6] != 0.f || projection[7] != 0.f
      || projection[11] == 0.f || projection[15] != 0.f) return {};
  const double offset = static_cast<double>(projection[10]) / projection[11];
  const double scale = static_cast<double>(projection[14]) / std::abs(projection[11]);
  if (offset > 0.0 || scale <= 0.0) return {};
  // The relative q=0.5 plane normally lies at one scene unit. If that
  // distance is clipped, use the midpoint of the admitted device range.
  const double unit_depth = offset + scale;
  return (unit_depth >= 0x1p-14 && unit_depth < 1.0 ? static_cast<float>(unit_depth) : .5f);
}

template <size_t UNKNOWNS>
inline bool SolveNormal(std::array<std::array<double, UNKNOWNS + 1>, UNKNOWNS>* matrix,
                        double minimum_pivot, std::array<double, UNKNOWNS>* output) {
  auto& normal = *matrix;
  auto& solution = *output;
  for (size_t row = 0; row < UNKNOWNS; ++row) {
    for (size_t col = 0; col < row; ++col) {
      normal[row][col] = normal[col][row];
    }
  }
  for (size_t col = 0; col < UNKNOWNS; ++col) {
    size_t pivot = col;
    for (size_t row = col + 1; row < UNKNOWNS; ++row) {
      if (std::abs(normal[row][col]) > std::abs(normal[pivot][col])) {
        pivot = row;
      }
    }
    if (std::abs(normal[pivot][col]) < minimum_pivot) return false;
    if (pivot != col) {
      std::swap(normal[col], normal[pivot]);
    }
    for (size_t row = col + 1; row < UNKNOWNS; ++row) {
      const double scale = normal[row][col] / normal[col][col];
      for (size_t j = col + 1; j <= UNKNOWNS; ++j) {
        normal[row][j] -= scale * normal[col][j];
      }
    }
  }
  for (size_t row = UNKNOWNS; row-- != 0;) {
    double value = normal[row][UNKNOWNS];
    for (size_t col = row + 1; col < UNKNOWNS; ++col) {
      value -= normal[row][col] * solution[col];
    }
    solution[row] = value / normal[row][row];
    if (!std::isfinite(solution[row])) return false;
  }
  return true;
}

inline bool Fit(const std::array<Track, MAX_SAMPLES>& tracks, std::span<const uint32_t> selection,
                const Normalization& normalization, Projective* transform) {
  // Fit three numerators and the common denominator of clip coordinate
  // reprojection. The denominator at the normalization center fixes scale.
  constexpr size_t UNKNOWNS = 15;
  std::array<std::array<double, UNKNOWNS + 1>, UNKNOWNS> normal{};
  for (const auto index : selection) {
    const auto& sample = tracks[index];
    auto input = sample.input;
    auto target = sample.target;
    input[2] = (input[2] - normalization.input_center) / normalization.input_scale;
    target[2] = (target[2] - normalization.output_center) / normalization.output_scale;
    for (size_t component = 0; component < 3; ++component) {
      const double value = target[component];
      const std::array<size_t, 7> column{4 * component, 4 * component + 1, 4 * component + 2,
                                         4 * component + 3, 12, 13, 14};
      const std::array<double, 7> coefficient{input[0], input[1], input[2], 1.,
                                              -value * input[0], -value * input[1], -value * input[2]};
      for (size_t i = 0; i < column.size(); ++i) {
        const double weighted = coefficient[i] * sample.weight;
        for (size_t j = i; j < column.size(); ++j) {
          normal[column[i]][column[j]] += weighted * coefficient[j];
        }
        normal[column[i]][UNKNOWNS] += weighted * value;
      }
    }
  }
  std::array<double, UNKNOWNS> solution{};
  if (!SolveNormal(&normal, static_cast<double>(selection.size()) * 1.e-10, &solution)) return false;
  for (size_t component = 0; component < 4; ++component) {
    auto& row = (*transform)[component];
    row = {solution[4 * component], solution[4 * component + 1], solution[4 * component + 2],
           (component == 3 ? 1. : solution[4 * component + 3])};
    row[2] /= normalization.input_scale;
    row[3] -= row[2] * normalization.input_center;
  }
  for (size_t col = 0; col < 4; ++col) {
    (*transform)[2][col] = normalization.output_scale * (*transform)[2][col]
                           + normalization.output_center * (*transform)[3][col];
  }
  return true;
}

struct Residual {
  double px = std::numeric_limits<double>::infinity();
  double depth = std::numeric_limits<double>::infinity();
};

inline Residual Measure(const Projective& map, const Track& sample, double pixels_per_unit) {
  const auto row = [&](size_t i) {
    const auto& a = map[i];
    const auto& p = sample.input;
    return a[0] * p[0] + a[1] * p[1] + a[2] * p[2] + a[3];
  };
  const double denominator = row(3);
  if (std::abs(denominator) < 1.e-7) return {};
  const double dx = row(0) / denominator - sample.target[0];
  const double dy = row(1) / denominator - sample.target[1];
  return {.px = pixels_per_unit * std::hypot(dx, dy), .depth = std::abs(row(2) / denominator - sample.target[2])};
}

inline double Score(const Projective& map, const std::array<Track, MAX_SAMPLES>& tracks,
                    std::span<const uint32_t> selection, double pixels_per_unit,
                    double pixel_tolerance, double depth_tolerance) {
  double score = 0.;
  for (const auto i : selection) {
    const auto error = Measure(map, tracks[i], pixels_per_unit);
    const double residual = std::max(error.px / pixel_tolerance, error.depth / depth_tolerance);
    score += tracks[i].weight * std::max(0., 1. - residual * residual);
  }
  return score;
}

}  // namespace internal

// One tracker belongs to one presentation generation. The caller supplies
// completed, exact frame-pair samples; this code never waits on a GPU fence.
class Tracker {
 public:
  void Reset() { anchor_ = {}; }

  bool HasAnchor(FrameId frame, uint32_t width, uint32_t height, bool inverted_depth = true) const {
    return anchor_.frame == frame && anchor_.width == width && anchor_.height == height
           && anchor_.inverted_depth == inverted_depth;
  }

  // The predecessor missed its presentation cutoff, not necessarily the
  // current fit's cutoff. Use its completed tracks only to recover the gauge.
  bool RecoverCompletedPredecessor(FrameId expected, const Pair& completed, const DepthDomain& depth) {
    if (completed.current != expected
        || (anchor_.frame.epoch == expected.epoch && anchor_.frame.sequence >= expected.sequence)) return false;
    const auto previous_anchor = anchor_;
    const auto fit = Solve(completed);
    if (!fit || (fit.device_depth.Needed() && !depth.Admits(expected, fit.device_depth))) {
      anchor_ = previous_anchor;
      return false;
    }
    return true;
  }

  Result Solve(const Pair& pair) {
    using namespace internal;
    Result result{.frame = pair.current, .previous = pair.previous};
    if (pair.discontinuity || pair.current.epoch == 0 || pair.previous.epoch != pair.current.epoch
        || pair.previous.sequence == 0 || pair.current.sequence <= pair.previous.sequence
        || pair.current.sequence - pair.previous.sequence != 1 || pair.width == 0 || pair.height == 0) {
      Reset();
      return result;
    }
    if ((pair.previous_projection != nullptr && !Valid(*pair.previous_projection))
        || (pair.current_projection != nullptr && !Valid(*pair.current_projection))
        || (pair.relative_inverse_depth && (pair.previous_projection != nullptr || pair.current_projection != nullptr))) {
      result.code = ResultCode::INCONSISTENT_PROJECTION;
      result.projection_failure = ProjectionFailure::MEASURED_PARAMETERS;
      return result;
    }
    const double aspect = static_cast<double>(pair.width) / pair.height;
    const double pixels_per_unit = pair.height * 0.5;
    std::array<Track, MAX_SAMPLES> tracks{};
    std::array<uint32_t, MAX_SAMPLES> fit_indices{}, validation_indices{};
    size_t count = 0, fit_count = 0, validation_count = 0;
    double current_sum = 0., previous_sum = 0., current_squares = 0., previous_squares = 0.;
    const auto valid_depth = [&](float depth) {
      return depth > 0.f && (pair.relative_inverse_depth ? std::isfinite(depth) : depth < 1.f);
    };
    for (size_t i = 0; i < std::min(pair.samples.size(), MAX_SAMPLES); ++i) {
      const auto& sample = pair.samples[i];
      const auto uv = [](float v) { return std::isfinite(v) && v >= 0.f && v <= 1.f; };
      if (!(sample.visible > 0.f && sample.confidence >= 0.35f) || !uv(sample.current_u) || !uv(sample.current_v)
          || !uv(sample.previous_u) || !uv(sample.previous_v)
          || !valid_depth(sample.current_depth) || !valid_depth(sample.previous_depth)) continue;
      tracks[count] = {.input = {(2. * sample.current_u - 1.) * aspect, 1. - 2. * sample.current_v, sample.current_depth, 1.},
                       .target = {(2. * sample.previous_u - 1.) * aspect, 1. - 2. * sample.previous_v, sample.previous_depth},
                       .weight = std::min(static_cast<double>(sample.confidence), 1.)};
      if ((i * 7 + 3) % 5 == 0) {
        validation_indices[validation_count++] = static_cast<uint32_t>(count);
      } else {
        fit_indices[fit_count++] = static_cast<uint32_t>(count);
        current_sum += sample.current_depth;
        previous_sum += sample.previous_depth;
        current_squares += static_cast<double>(sample.current_depth) * sample.current_depth;
        previous_squares += static_cast<double>(sample.previous_depth) * sample.previous_depth;
      }
      ++count;
    }
    result.fit_matches = static_cast<uint32_t>(fit_count);
    result.held_out_matches = static_cast<uint32_t>(validation_count);
    if (fit_count < 18 || validation_count < 8) {
      result.code = ResultCode::TOO_FEW_MATCHES;
      return result;
    }
    const double n = static_cast<double>(fit_count);
    const double current_mean = current_sum / n, previous_mean = previous_sum / n;
    const double current_scale = std::sqrt(std::max(0., current_squares / n - current_mean * current_mean));
    const double previous_scale = std::sqrt(std::max(0., previous_squares / n - previous_mean * previous_mean));
    if (current_scale < 1.e-6 || previous_scale < 1.e-6) {
      result.code = ResultCode::DEGENERATE_GEOMETRY;
      return result;
    }
    const Normalization normalization{current_mean, current_scale, previous_mean, previous_scale};
    const auto fitting = std::span(fit_indices).first(fit_count);
    const double pixel_tolerance = std::max(1.5, pair.height / 540.);
    const double depth_tolerance = std::max(2.e-6, 0.15 * previous_scale);
    Projective map{};
    double score = -1.;
    Projective candidate{};
    if (Fit(tracks, fitting, normalization, &candidate)) {
      score = Score(candidate, tracks, fitting, pixels_per_unit, pixel_tolerance, depth_tolerance);
      map = candidate;
    }
    // Keep the hypothesis budget fixed. Distributed flow samples give the
    // dominant rigid background a chance despite a moving foreground.
    uint32_t random = 0x4f7a3d85u;
    for (size_t hypothesis = 0; hypothesis < 96 && score < 0.86 * fit_count; ++hypothesis) {
      std::array<uint32_t, 6> subset{};
      for (size_t i = 0; i < subset.size(); ++i) {
        do {
          random ^= random << 13;
          random ^= random >> 17;
          random ^= random << 5;
          subset[i] = fit_indices[random % fit_count];
        } while (std::find(subset.begin(), subset.begin() + i, subset[i]) != subset.begin() + i);
      }
      if (!Fit(tracks, subset, normalization, &candidate)) continue;
      const double support = Score(candidate, tracks, fitting, pixels_per_unit, pixel_tolerance, depth_tolerance);
      if (support > score) {
        score = support;
        map = candidate;
      }
    }
    std::array<uint32_t, MAX_SAMPLES> inliers{};
    size_t inlier_count = 0;
    if (score > 0.) {
      for (const auto i : fitting) {
        const auto e = Measure(map, tracks[i], pixels_per_unit);
        if (e.px <= pixel_tolerance && e.depth <= depth_tolerance) {
          inliers[inlier_count++] = i;
        }
      }
    }
    if (inlier_count >= 16 && Fit(tracks, std::span(inliers).first(inlier_count), normalization, &map)) {
      inlier_count = 0;
      for (const auto i : fitting) {
        const auto e = Measure(map, tracks[i], pixels_per_unit);
        if (e.px <= pixel_tolerance && e.depth <= depth_tolerance) {
          inliers[inlier_count++] = i;
        }
      }
    }
    result.fit_inliers = static_cast<uint32_t>(inlier_count);
    if (inlier_count < 16 || inlier_count * 5 < fit_count * 3
        || !Fit(tracks, std::span(inliers).first(inlier_count), normalization, &map)) {
      result.code = ResultCode::DEGENERATE_GEOMETRY;
      return result;
    }

    const bool anchored = !pair.relative_inverse_depth && HasAnchor(pair.previous, pair.width, pair.height, pair.inverted_depth)
                          && (pair.previous_projection == nullptr || anchor_.calibration == *pair.previous_projection);
    const auto* previous_calibration = (pair.previous_projection != nullptr ? pair.previous_projection
                                                                            : (anchored ? &anchor_.calibration : nullptr));
    const auto& old_depth = map[2];
    const auto& denominator = map[3];
    double previous_offset = 0.;
    if (previous_calibration != nullptr) {
      previous_offset = previous_calibration->inverse_offset;
    } else {
      const double directional = denominator[0] * denominator[0] + denominator[1] * denominator[1];
      // Without yaw/pitch the depth intercept is not visible in the two
      // directional coefficients. Another pair or a measured projection is needed.
      if (directional < 1.e-6) {
        result.code = ResultCode::UNOBSERVABLE_CALIBRATION;
        return result;
      }
      previous_offset = -(old_depth[0] * denominator[0] + old_depth[1] * denominator[1]) / directional;
    }
    const double depth_scale = old_depth[2] + previous_offset * denominator[2];
    if (std::abs(depth_scale) < 1.e-7) {
      result.code = ResultCode::UNOBSERVABLE_CALIBRATION;
      return result;
    }
    const double recovered_offset = (old_depth[3] + previous_offset * denominator[3]) / depth_scale;
    const double current_offset = (pair.current_projection == nullptr ? recovered_offset
                                                                      : static_cast<double>(pair.current_projection->inverse_offset));
    if (!std::isfinite(current_offset) || !std::isfinite(previous_offset)
        || (!pair.relative_inverse_depth && (current_offset <= -1. + 1.e-6 || previous_offset <= -1. + 1.e-6))) {
      result.code = ResultCode::INCONSISTENT_PROJECTION;
      result.projection_failure = ProjectionFailure::ESTIMATED_INVERSE_GAUGE;
      return result;
    }
    Matrix3 camera_map{};
    Vec3 displacement{};
    constexpr std::array<size_t, 3> CAMERA_ROWS{0, 1, 3};
    for (size_t row = 0; row < 3; ++row) {
      const auto& h = map[CAMERA_ROWS[row]];
      camera_map[row] = {h[0], h[1], h[3] - current_offset * h[2]};
      displacement[row] = h[2];
    }
    const auto& homography = camera_map;
    const double det = homography[0][0] * (homography[1][1] * homography[2][2] - homography[1][2] * homography[2][1])
                       - homography[0][1] * (homography[1][0] * homography[2][2] - homography[1][2] * homography[2][0])
                       + homography[0][2] * (homography[1][0] * homography[2][1] - homography[1][1] * homography[2][0]);
    const double scale = std::cbrt(det);
    // A known zoom changes det(K_current)/det(K_previous).
    const bool two_known = previous_calibration != nullptr && pair.current_projection != nullptr;
    const double ratio = (two_known ? (static_cast<double>(pair.current_projection->focal_x) * pair.current_projection->focal_y)
                                          / (static_cast<double>(previous_calibration->focal_x) * previous_calibration->focal_y)
                                    : 1.);
    const double metric_scale = scale * std::cbrt(ratio);
    if (!(metric_scale > 1.e-6 && depth_scale > 1.e-7)) {
      result.code = ResultCode::NON_RIGID_GEOMETRY;
      return result;
    }
    for (auto& row : camera_map) {
      for (auto& value : row) {
        value /= metric_scale;
      }
    }
    Projection perspective{};
    if (previous_calibration != nullptr) {
      perspective = *previous_calibration;
    } else if (pair.current_projection != nullptr) {
      perspective = *pair.current_projection;
    } else {
      // For a centered square-pixel camera in height-normalized coordinates,
      // A=K R K^-1, so A^T diag(1,1,f²) A = diag(1,1,f²).
      double xy = 0., yy = 0.;
      for (size_t i = 0; i < 3; ++i) {
        for (size_t j = i; j < 3; ++j) {
          const double x = homography[0][i] * homography[0][j] + homography[1][i] * homography[1][j] - ((i == j && i < 2) ? 1. : 0.);
          const double y = homography[2][i] * homography[2][j] - ((i == 2 && j == 2) ? 1. : 0.);
          xy += x * y;
          yy += y * y;
        }
      }
      const double focal_squared = -xy / yy;
      if (!(yy > 1.e-6 && focal_squared > 0.) || !std::isfinite(focal_squared)) {
        result.code = ResultCode::UNOBSERVABLE_CALIBRATION;
        return result;
      }
      const auto focal = static_cast<float>(std::sqrt(focal_squared));
      perspective = {.focal_x = focal / static_cast<float>(aspect), .focal_y = focal};
    }
    Projection old = (previous_calibration != nullptr ? *previous_calibration : perspective);
    Projection current = (pair.current_projection != nullptr ? *pair.current_projection : perspective);
    old.inverse_offset = static_cast<float>(previous_offset);
    if (previous_calibration == nullptr) {
      old.inverse_numerator = (pair.current_projection == nullptr ? 1.f
                                                                  : static_cast<float>(pair.current_projection->inverse_numerator * depth_scale / metric_scale));
    }
    current.inverse_offset = static_cast<float>(current_offset);
    if (pair.current_projection == nullptr) {
      current.inverse_numerator = static_cast<float>(old.inverse_numerator * metric_scale / depth_scale);
    }
    if (!FitDepthValid(old, pair.relative_inverse_depth) || !FitDepthValid(current, pair.relative_inverse_depth)) {
      result.code = ResultCode::INCONSISTENT_PROJECTION;
      result.projection_failure = ProjectionFailure::CLIP_PARAMETERS;
      return result;
    }
    const auto intrinsics = [&](const Projection& p) {
      return Matrix3{{{p.focal_x * aspect, 0., p.center_x * aspect},
                      {0., p.focal_y, p.center_y},
                      {0., 0., 1.}}};
    };
    const auto current_k = intrinsics(current);
    const auto old_k = intrinsics(old);
    const Matrix3 old_inverse{{{1. / old_k[0][0], 0., -old_k[0][2] / old_k[0][0]},
                               {0., 1. / old_k[1][1], -old_k[1][2] / old_k[1][1]},
                               {0., 0., 1.}}};
    const auto rotation = Multiply(Multiply(old_inverse, camera_map), current_k);
    double rigidity_error = 0.;
    for (size_t i = 0; i < 3; ++i) {
      for (size_t j = i; j < 3; ++j) {
        rigidity_error = std::max(rigidity_error, std::abs(Dot(rotation[i], rotation[j]) - (i == j ? 1. : 0.)));
      }
    }
    if (!(rigidity_error <= 0.035)) {
      result.code = ResultCode::NON_RIGID_GEOMETRY;
      return result;
    }
    Pose current_to_previous;
    current_to_previous.rotation = rotation;
    auto& x = current_to_previous.rotation[0];
    auto& y = current_to_previous.rotation[1];
    const auto normalize = [](Vec3* value) {
      const double length = std::sqrt(Dot(*value, *value));
      for (auto& v : *value) {
        v /= length;
      }
    };
    normalize(&x);
    const double overlap = Dot(x, y);
    for (size_t i = 0; i < 3; ++i) {
      y[i] -= x[i] * overlap;
    }
    normalize(&y);
    current_to_previous.rotation[2] = {x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    current_to_previous.translation = Apply(old_inverse, displacement);
    for (auto& v : current_to_previous.translation) {
      v *= current.inverse_numerator / metric_scale;
    }

    // The projective fit uses approximate depth to initialize calibration.
    // Refine the pose against screen correspondence, then check depth on
    // independent points; the estimated depth cannot vote itself correct.
    for (uint32_t iteration = 0; iteration < 4; ++iteration) {
      std::array<std::array<double, 7>, 6> normal{};
      for (const auto index : std::span(inliers).first(inlier_count)) {
        const auto& point = tracks[index];
        const double current_disparity = point.input[2] + current.inverse_offset;
        const double old_disparity = point.target[2] + old.inverse_offset;
        if (current_disparity <= 1.e-7 || old_disparity <= 1.e-7) continue;
        const double z = current.inverse_numerator / current_disparity;
        const Vec3 ray{(point.input[0] - current_k[0][2]) / current_k[0][0] * z,
                       (point.input[1] - current_k[1][2]) / current_k[1][1] * z, z};
        auto observed = Apply(current_to_previous.rotation, ray);
        for (size_t i = 0; i < 3; ++i) {
          observed[i] += current_to_previous.translation[i];
        }
        const auto [ox, oy, oz] = observed;
        if (oz <= 1.e-7) continue;
        const std::array<double, 2> measurement{old_k[0][0] * ox / oz + old_k[0][2],
                                                old_k[1][1] * oy / oz + old_k[1][2]};
        const double weight = point.weight * std::min(1., pixel_tolerance / std::max(1.e-8, pixels_per_unit * std::hypot(measurement[0] - point.target[0], measurement[1] - point.target[1])));
        for (size_t axis = 0; axis < 2; ++axis) {
          const double inverse_z_focal = old_k[axis][axis] / oz;
          const double dz = -inverse_z_focal * observed[axis] / oz;
          const double dx = (axis == 0 ? inverse_z_focal : 0.);
          const double dy = (axis == 1 ? inverse_z_focal : 0.);
          const std::array derivative{-dy * oz + dz * oy, dx * oz - dz * ox, -dx * oy + dy * ox, dx, dy, dz};
          for (size_t a = 0; a < derivative.size(); ++a) {
            const double weighted = derivative[a] * weight;
            for (size_t b = a; b < derivative.size(); ++b) {
              normal[a][b] += weighted * derivative[b];
            }
            normal[a][6] += weighted * (point.target[axis] - measurement[axis]);
          }
        }
      }
      std::array<double, 6> update{};
      if (!SolveNormal(&normal, 1.e-9, &update)) break;
      const Vec3 omega{update[0], update[1], update[2]};
      const double angle = std::sqrt(Dot(omega, omega));
      if (angle > 0.03) break;  // This is a local adjustment, not a new pose hypothesis.
      auto increment = IDENTITY;
      if (angle > 1.e-10) {
        const Matrix3 skew{{{0., -omega[2], omega[1]}, {omega[2], 0., -omega[0]}, {-omega[1], omega[0], 0.}}};
        const auto square = Multiply(skew, skew);
        const double a = std::sin(angle) / angle, b = (1. - std::cos(angle)) / (angle * angle);
        for (size_t i = 0; i < 3; ++i) {
          for (size_t j = 0; j < 3; ++j) {
            increment[i][j] += a * skew[i][j] + b * square[i][j];
          }
        }
      }
      current_to_previous.rotation = Multiply(increment, current_to_previous.rotation);
      current_to_previous.translation = Apply(increment, current_to_previous.translation);
      for (size_t i = 0; i < 3; ++i) {
        current_to_previous.translation[i] += update[i + 3];
      }
    }

    std::array<double, MAX_SAMPLES> image_errors{}, depth_errors{};
    uint32_t quadrant_mask = 0;
    for (size_t i = 0; i < validation_count; ++i) {
      const auto& p = tracks[validation_indices[i]];
      image_errors[i] = depth_errors[i] = std::numeric_limits<double>::infinity();
      const double current_disparity = p.input[2] + current.inverse_offset;
      const double old_disparity = p.target[2] + old.inverse_offset;
      if (current_disparity <= 1.e-7 || old_disparity <= 1.e-7) continue;
      const double z = current.inverse_numerator / current_disparity;
      const Vec3 xyz{(p.input[0] - current_k[0][2]) / current_k[0][0] * z,
                     (p.input[1] - current_k[1][2]) / current_k[1][1] * z, z};
      auto old_xyz = Apply(current_to_previous.rotation, xyz);
      for (size_t axis = 0; axis < 3; ++axis) {
        old_xyz[axis] += current_to_previous.translation[axis];
      }
      if (old_xyz[2] <= 1.e-7) continue;
      const double px = old_k[0][0] * old_xyz[0] / old_xyz[2] + old_k[0][2];
      const double py = old_k[1][1] * old_xyz[1] / old_xyz[2] + old_k[1][2];
      const double q = old.inverse_numerator / old_xyz[2] - old.inverse_offset;
      image_errors[i] = pixels_per_unit * std::hypot(px - p.target[0], py - p.target[1]);
      depth_errors[i] = std::abs(q - p.target[2]);
      if (image_errors[i] <= pixel_tolerance && depth_errors[i] <= depth_tolerance) {
        ++result.held_out_inliers;
        quadrant_mask |= 1u << ((p.input[0] >= 0. ? 1u : 0u) | (p.input[1] >= 0. ? 2u : 0u));
      }
    }
    std::sort(image_errors.begin(), image_errors.begin() + validation_count);
    std::sort(depth_errors.begin(), depth_errors.begin() + validation_count);
    result.held_out_p50_px = static_cast<float>(image_errors[validation_count / 2]);
    result.held_out_p80_px = static_cast<float>(image_errors[(validation_count * 4 - 1) / 5]);
    result.held_out_p80_depth = static_cast<float>(depth_errors[(validation_count * 4 - 1) / 5]);
    if (result.held_out_inliers * 5 < validation_count * 3
        || quadrant_mask == 0 || (quadrant_mask & (quadrant_mask - 1u)) == 0) {
      result.code = ResultCode::HELD_OUT_MISMATCH;
      return result;
    }

    if (pair.relative_inverse_depth) {
      // Even a successful sparse fit cannot certify dense history warped
      // from an older view without recomputing the surface's current Z.
      result.code = ResultCode::INCONSISTENT_PROJECTION;
      result.projection_failure = ProjectionFailure::RELATIVE_DEPTH_NOT_CURRENT_VIEW;
      return result;
    }

    const auto& old_pose = (anchored ? anchor_.pose : Pose{});
    Matrix3 inverse_rotation{};
    for (size_t row = 0; row < 3; ++row) {
      for (size_t col = 0; col < 3; ++col) {
        inverse_rotation[row][col] = current_to_previous.rotation[col][row];
      }
    }
    Vec3 delta{};
    for (size_t i = 0; i < 3; ++i) {
      delta[i] = old_pose.translation[i] - current_to_previous.translation[i];
    }
    const Pose pose{.rotation = Multiply(inverse_rotation, old_pose.rotation), .translation = Apply(inverse_rotation, delta)};
    result.code = ResultCode::READY;
    result.projection_source = (pair.current_projection != nullptr ? ProjectionSource::MEASURED : ProjectionSource::RECONSTRUCTED);
    result.parameters = DeviceDepthProjection(current, &result.device_depth);
    result.previous_parameters = DeviceDepthProjection(old, &result.previous_device_depth);
    if (!Valid(result.parameters) || !Valid(result.previous_parameters)
        || (!pair.inverted_depth && (result.device_depth.Needed() || result.previous_device_depth.Needed()))) {
      result.code = ResultCode::INCONSISTENT_PROJECTION;
      result.projection_failure = ProjectionFailure::CLIP_PARAMETERS;
      return result;
    }
    result.view = SdkView(pose);
    result.projection = SdkProjection(result.parameters, pair.inverted_depth);
    result.previous_view = SdkView(old_pose);
    result.previous_projection = SdkProjection(result.previous_parameters, pair.inverted_depth);
    result.reset_history = !anchored;
    anchor_ = {.frame = pair.current, .width = pair.width, .height = pair.height, .inverted_depth = pair.inverted_depth, .calibration = current, .pose = pose};
    return result;
  }

 private:
  struct Anchor {
    FrameId frame;
    uint32_t width = 0, height = 0;
    bool inverted_depth = true;
    Projection calibration;
    internal::Pose pose;
  } anchor_;
};

#if defined(_WIN32)

// The recorder stages sparse correspondences in the two source viewports.
struct GatherConstants {
  std::array<float, 4> current_visible{};
  std::array<float, 4> previous_visible{};
  uint32_t transfer_function = 0;
  uint32_t previous_transfer_function = 0;
  uint32_t current_depth_is_estimated = 0;
  uint32_t previous_depth_is_estimated = 0;
  std::array<float, 2> current_raster_jitter_uv{};
  std::array<float, 2> previous_raster_jitter_uv{};
  std::array<float, 2> motion_to_raster_uv{};
};
inline constexpr uint32_t GATHER_CONSTANT_COUNT = 18;
static_assert(sizeof(GatherConstants) == GATHER_CONSTANT_COUNT * sizeof(uint32_t));

struct TextureRead {
  ID3D12Resource* resource = nullptr;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct GatherInputs {
  CameraSampleFrameDx12 previous;
  CameraSampleFrameDx12 current;
  GatherConstants constants;
  TextureRead motion, current_depth, previous_depth, confidence, current_color, previous_color;
};

inline FrameId SampleFrameId(const CameraSampleFrameDx12& frame) { return {frame.epoch, frame.sequence}; }

struct SampleBatch {
  FrameId previous, current;
  CameraSampleDepthDx12 previous_depth, current_depth;
  std::array<Sample, MAX_SAMPLES> tracks;
};

enum class Readback : uint8_t { NOT_RECORDED,
                                PENDING,
                                WRONG_FRAME,
                                READY,
                                FAILED };

// The window records private XeFG guide passes in a slot it can reuse only
// after that slot's actual GPU consumer fence completes.
class D3D12DeviceDepth {
 public:
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    Microsoft::WRL::ComPtr<ID3D12Resource> bounds, readback;
    DepthRect active;
    UINT tile_count = 0;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> dilate_heap;
    Microsoft::WRL::ComPtr<ID3D12Resource> dilated_motion;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> dejitter_heap;
    Microsoft::WRL::ComPtr<ID3D12Resource> dejittered_motion;
  };

  bool Initialize(ID3D12Device* device, std::span<const std::byte> shader) {
    if (device == nullptr || pipeline_ != nullptr || shader.empty()) return false;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT format{.Format = DXGI_FORMAT_R16_FLOAT};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format, sizeof(format)))
        || (format.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) return false;
    format = {.Format = DXGI_FORMAT_R16G16_FLOAT};
    dilate_supported_ = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format, sizeof(format)))
        && (format.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
    device_ = device;
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 2}};
    const D3D12_ROOT_PARAMETER parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {0, 0, 12}, .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {2, ranges}, .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
    const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 2, .pParameters = parameters};
    Microsoft::WRL::ComPtr<ID3DBlob> bytes;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, nullptr))
        || FAILED(device_->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&root_)))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{.pRootSignature = root_.Get(), .CS = {shader.data(), shader.size()}};
    return SUCCEEDED(device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)));
  }

  // Source mip 0 is already shader-readable. Only the small tile records
  // are read back, under the source submission's existing fence.
  bool RecordBounds(ID3D12GraphicsCommandList* commands, const TextureRead& source,
                    const DepthRect& active, Slot* slot) {
    if (slot == nullptr) return false;
    slot->active = {};
    slot->tile_count = 0;
    if (commands == nullptr || pipeline_ == nullptr || source.resource == nullptr) return false;
    const auto desc = source.resource->GetDesc();
    if (!ValidSource(desc, source.format, active)) return false;
    const auto groups_x = (active.width + 31) / 32;
    const auto groups_y = (active.height + 31) / 32;
    const auto tile_count = groups_x * groups_y;
    const auto bytes = static_cast<uint64_t>(tile_count) * sizeof(Tile);
    if (slot->bounds == nullptr || slot->readback == nullptr || slot->bounds->GetDesc().Width < bytes) {
      D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1,
                                 .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0},
                                 .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      const D3D12_HEAP_PROPERTIES gpu{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_HEAP_PROPERTIES cpu{.Type = D3D12_HEAP_TYPE_READBACK};
      Microsoft::WRL::ComPtr<ID3D12Resource> bounds, readback;
      if (FAILED(device_->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &buffer,
                                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&bounds)))) return false;
      buffer.Flags = D3D12_RESOURCE_FLAG_NONE;
      if (FAILED(device_->CreateCommittedResource(&cpu, D3D12_HEAP_FLAG_NONE, &buffer,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return false;
      slot->bounds = std::move(bounds);
      slot->readback = std::move(readback);
    }
    if (!Bind(commands, source, active, Mode::BOUNDS, 0.f, nullptr, tile_count, slot)) return false;
    commands->Dispatch(groups_x, groups_y, 1);
    D3D12_RESOURCE_BARRIER copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                .Transition = {.pResource = slot->bounds.Get(), .Subresource = 0,
                                               .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                               .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    commands->ResourceBarrier(1, &copy);
    commands->CopyBufferRegion(slot->readback.Get(), 0, slot->bounds.Get(), 0, bytes);
    std::swap(copy.Transition.StateBefore, copy.Transition.StateAfter);
    commands->ResourceBarrier(1, &copy);
    slot->active = active;
    slot->tile_count = tile_count;
    return true;
  }

  bool ReadBounds(const Slot& slot, FrameId frame, DepthDomain* output) const {
    if (output == nullptr || slot.tile_count == 0 || slot.readback == nullptr) return false;
    const D3D12_RANGE range{0, slot.tile_count * sizeof(Tile)};
    void* data = nullptr;
    if (FAILED(slot.readback->Map(0, &range, &data)) || data == nullptr) return false;
    DepthDomain domain{.frame = frame, .active = slot.active};
    const auto* cursor = static_cast<const Tile*>(data);
    for (UINT i = 0; i < slot.tile_count; ++i) {
      const auto& tile = cursor[i];
      domain.minimum = std::min(domain.minimum, std::bit_cast<float>(tile.minimum));
      domain.maximum = std::max(domain.maximum, std::bit_cast<float>(tile.maximum));
      domain.known += tile.known;
      domain.unknown += tile.unknown;
      domain.invalid += tile.invalid;
    }
    const D3D12_RANGE no_write{};
    slot.readback->Unmap(0, &no_write);
    *output = domain;
    return true;
  }

  // Native rebasing takes the admitted map of this source and active rect.
  // Relative depth uses the admitted camera's normalized inverse-depth scale. The window owns
  // the private R16_FLOAT UAV and its compute-write -> SDK-read transition.
  bool RecordDeviceDepth(ID3D12GraphicsCommandList* commands, const TextureRead& source,
                         const DepthRect& active, const DeviceDepthMap& map, bool relative_depth,
                         std::optional<float> relative_device_scale,
                         ID3D12Resource* destination, Slot* slot) {
    if (commands == nullptr || pipeline_ == nullptr || source.resource == nullptr || destination == nullptr
        || slot == nullptr || source.resource == destination
        || (!relative_depth && (!map.Needed() || !map.Valid()))) return false;
    const auto input = source.resource->GetDesc();
    const auto output = destination->GetDesc();
    if (!ValidSource(input, source.format, active) || !ValidSource(output, DXGI_FORMAT_R16_FLOAT, active)
        || output.Width != input.Width || output.Height != input.Height
        || (output.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) return false;
    // A + C / far cancels. Substitute r = 4q / (1 - q) in C * inverse_z.
    constexpr float RELATIVE_TO_DEVICE_SCALE = VirtualCamera::DEPTH_SCALE * (4.f * VirtualCamera::INVERSE_DEPTH_SCALE);
    const auto mode = (relative_depth ? Mode::RELATIVE_DEPTH : Mode::REBASE);
    const auto depth_parameter = (relative_depth ? relative_device_scale.value_or(RELATIVE_TO_DEVICE_SCALE) : map.bias);
    if (!Bind(commands, source, active, mode, depth_parameter, destination, 0, slot)) return false;
    commands->Dispatch((static_cast<UINT>(input.Width) + 7) / 8, (input.Height + 7) / 8, 1);
    return true;
  }

  // Both inputs must be shader-readable on this list, on an identical grid
  // and active rect. Pass the device-depth direction of the SDK input. The
  // window retains the sources and slot through execution. The output is readable
  // after this dispatch and has the same grid and motion units as the input.
  ID3D12Resource* RecordDilate(ID3D12GraphicsCommandList* commands, const TextureRead& motion,
                               const TextureRead& depth, const DepthRect& active, Slot* slot,
                               bool inverted_depth = true) {
    if (commands == nullptr || pipeline_ == nullptr || !dilate_supported_ || slot == nullptr
        || motion.resource == nullptr || depth.resource == nullptr || motion.resource == slot->dilated_motion.Get()) return nullptr;
    const auto motion_desc = motion.resource->GetDesc();
    const auto depth_desc = depth.resource->GetDesc();
    if (!ValidSource(motion_desc, motion.format, active, DXGI_FORMAT_R16G16_FLOAT)
        || (depth_desc.Format != DXGI_FORMAT_R16_FLOAT && depth_desc.Format != DXGI_FORMAT_R32_FLOAT)
        || !ValidSource(depth_desc, depth.format, active, depth_desc.Format)
        || motion_desc.Width != depth_desc.Width || motion_desc.Height != depth_desc.Height) return nullptr;

    auto& output = slot->dilated_motion;
    constexpr auto READ_STATE = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const auto allocation = (output != nullptr ? output->GetDesc() : D3D12_RESOURCE_DESC{});
    if (allocation.Width != motion_desc.Width || allocation.Height != motion_desc.Height) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC target{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                       .Width = motion_desc.Width, .Height = motion_desc.Height,
                                       .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R16G16_FLOAT,
                                       .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      Microsoft::WRL::ComPtr<ID3D12Resource> replacement;
      if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &target, READ_STATE,
                                                   nullptr, IID_PPV_ARGS(&replacement)))) return nullptr;
      output = std::move(replacement);
    }
    if (!Bind(commands, depth, active, Mode::DILATE, (inverted_depth ? 1.f : 0.f), nullptr, 0, slot, motion.resource)) return nullptr;
    D3D12_RESOURCE_BARRIER writable{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Transition = {.pResource = output.Get(), .Subresource = 0,
                                                   .StateBefore = READ_STATE,
                                                   .StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS}};
    commands->ResourceBarrier(1, &writable);
    commands->Dispatch((static_cast<UINT>(motion_desc.Width) + 7) / 8, (motion_desc.Height + 7) / 8, 1);
    std::swap(writable.Transition.StateBefore, writable.Transition.StateAfter);
    commands->ResourceBarrier(1, &writable);
    return output.Get();
  }

  // The correction is in the already-declared raw motion-vector units.
  // Read the source as-is, preserve its grid and format, and write only an
  // owned texture. The caller retains the slot until its recording retires.
  ID3D12Resource* RecordDejitter(ID3D12GraphicsCommandList* commands, const TextureRead& motion,
                                 const DepthRect& active, const std::array<float, 2>& correction, Slot* slot) {
    if (!commands || !pipeline_ || !slot || !motion.resource || motion.resource == slot->dejittered_motion.Get()
        || !std::isfinite(correction[0]) || !std::isfinite(correction[1])) return nullptr;
    const auto desc = motion.resource->GetDesc();
    if ((desc.Format != DXGI_FORMAT_R16G16_FLOAT && desc.Format != DXGI_FORMAT_R32G32_FLOAT)
        || !ValidSource(desc, motion.format, active, desc.Format)) return nullptr;
    auto& output = slot->dejittered_motion;
    const auto allocation = (output ? output->GetDesc() : D3D12_RESOURCE_DESC{});
    constexpr auto READ_STATE = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (allocation.Width != desc.Width || allocation.Height != desc.Height || allocation.Format != desc.Format) {
      D3D12_FEATURE_DATA_FORMAT_SUPPORT format{.Format = desc.Format};
      if (FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format, sizeof(format)))
          || (format.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) return nullptr;
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      D3D12_RESOURCE_DESC target{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = desc.Width,
          .Height = desc.Height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = desc.Format,
          .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      Microsoft::WRL::ComPtr<ID3D12Resource> replacement;
      if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &target, READ_STATE,
                                                    nullptr, IID_PPV_ARGS(&replacement)))) return nullptr;
      output = std::move(replacement);
    }
    if (!Bind(commands, motion, active, Mode::DEJITTER, 0.f, nullptr, 0, slot, motion.resource, correction)) return nullptr;
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = output.Get(), .Subresource = 0,
                       .StateBefore = READ_STATE, .StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS}};
    commands->ResourceBarrier(1, &barrier);
    commands->Dispatch((static_cast<UINT>(desc.Width) + 7) / 8, (desc.Height + 7) / 8, 1);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
    return output.Get();
  }

 private:
  enum class Mode : uint32_t { BOUNDS, REBASE, DILATE, RELATIVE_DEPTH, DEJITTER };

  struct Tile {
    uint32_t minimum, maximum, known, unknown, invalid;
  };
  static_assert(sizeof(Tile) == 5 * sizeof(uint32_t));

  static bool ValidSource(const D3D12_RESOURCE_DESC& desc, DXGI_FORMAT format, const DepthRect& active,
                          DXGI_FORMAT expected = DXGI_FORMAT_R16_FLOAT) {
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1
           && desc.DepthOrArraySize == 1 && desc.Format == expected
           && (format == DXGI_FORMAT_UNKNOWN || format == expected)
           && (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0
           && desc.Width <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
           && active.Fits(static_cast<UINT>(desc.Width), desc.Height);
  }

  bool Bind(ID3D12GraphicsCommandList* commands, const TextureRead& source, const DepthRect& active,
            Mode mode, float depth_parameter, ID3D12Resource* destination, UINT tiles, Slot* slot,
            ID3D12Resource* motion = nullptr, const std::array<float, 2>& correction = {}) {
    // Separate heaps preserve each pass's descriptors until the list executes.
    const bool dilate = mode == Mode::DILATE;
    const bool dejitter = mode == Mode::DEJITTER;
    auto& heap = (dejitter ? slot->dejitter_heap : dilate ? slot->dilate_heap : slot->heap);
    if (heap == nullptr) {
      const D3D12_DESCRIPTOR_HEAP_DESC description{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 5,
                                                     .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      if (FAILED(device_->CreateDescriptorHeap(&description, IID_PPV_ARGS(&heap)))) return false;
    }
    const auto step = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto descriptor = heap->GetCPUDescriptorHandleForHeapStart();
    const auto size = source.resource->GetDesc();
    D3D12_SHADER_RESOURCE_VIEW_DESC src{.Format = size.Format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                        .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1}};
    if (dejitter) {
      src.Format = DXGI_FORMAT_R16_FLOAT;
    }
    device_->CreateShaderResourceView(dejitter ? nullptr : source.resource, &src, descriptor);
    descriptor.ptr += step;
    src.Format = (dejitter ? size.Format : DXGI_FORMAT_R16G16_FLOAT);
    device_->CreateShaderResourceView(motion, &src, descriptor);
    descriptor.ptr += step;
    const D3D12_UNORDERED_ACCESS_VIEW_DESC bounds{.Format = DXGI_FORMAT_UNKNOWN, .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
                                                 .Buffer = {.NumElements = std::max(tiles, 1u), .StructureByteStride = sizeof(Tile)}};
    device_->CreateUnorderedAccessView(tiles == 0 ? nullptr : slot->bounds.Get(), nullptr, &bounds, descriptor);
    descriptor.ptr += step;
    D3D12_UNORDERED_ACCESS_VIEW_DESC texture{.Format = DXGI_FORMAT_R16_FLOAT, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
                                             .Texture2D = {}};
    device_->CreateUnorderedAccessView(destination, nullptr, &texture, descriptor);
    descriptor.ptr += step;
    texture.Format = (dejitter ? size.Format : DXGI_FORMAT_R16G16_FLOAT);
    device_->CreateUnorderedAccessView(dejitter ? slot->dejittered_motion.Get()
        : dilate ? slot->dilated_motion.Get() : nullptr, nullptr, &texture, descriptor);
    ID3D12DescriptorHeap* heaps[]{heap.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(root_.Get());
    commands->SetPipelineState(pipeline_.Get());
    const std::array constants{active.x, active.y, active.width, active.height, static_cast<uint32_t>(size.Width), size.Height,
                               static_cast<uint32_t>(mode), std::bit_cast<uint32_t>(depth_parameter),
                               std::bit_cast<uint32_t>(correction[0]), std::bit_cast<uint32_t>(correction[1]), 0u, 0u};
    commands->SetComputeRoot32BitConstants(0, static_cast<UINT>(constants.size()), constants.data(), 0);
    commands->SetComputeRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    return true;
  }

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_;
  bool dilate_supported_ = false;
};


// The caller provides the real associated submission fence and retains this
// recorder until its submitted lists retire. Record is the last compute pass
// on the list, or the caller rebinds its own compute descriptors afterwards.
// The six textures must already be accessible in a compute-read state.
class D3D12Gather {
 public:
  static constexpr uint32_t SLOT_COUNT = 4;

  bool Initialize(ID3D12Device* device, std::span<const std::byte> shader,
                  CameraDeviceIdentityDx12 identify = nullptr) {
    if (device == nullptr || pipeline_ != nullptr || shader.empty()) return false;
    device_ = device;
    identify_device_ = identify;
    if (identify_device_ != nullptr) {
      device_identity_ = identify_device_(device_.Get());
      if (device_identity_ == nullptr) return false;
    }
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, SRV_COUNT, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0}};
    const D3D12_ROOT_PARAMETER parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {0, 0, GATHER_CONSTANT_COUNT}, .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &ranges[0]}, .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &ranges[1]}, .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
    const D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                            .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .MaxAnisotropy = 1,
                                            .ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS,
                                            .MaxLOD = D3D12_FLOAT32_MAX,
                                            .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL};
    const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 3, .pParameters = parameters, .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
    Microsoft::WRL::ComPtr<ID3DBlob> bytes;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, nullptr))
        || FAILED(device_->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&root_)))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{.pRootSignature = root_.Get(), .CS = {shader.data(), shader.size()}};
    const D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                          .NumDescriptors = SLOT_COUNT * (SRV_COUNT + 1),
                                          .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)))
        || FAILED(device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&heap_)))) return false;
    step_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const D3D12_HEAP_PROPERTIES gpu{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_HEAP_PROPERTIES cpu{.Type = D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = BUFFER_SIZE, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    for (auto& slot : slots_) {
      buffer.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      if (FAILED(device_->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &buffer,
                                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&slot.samples)))) return false;
      buffer.Flags = D3D12_RESOURCE_FLAG_NONE;
      if (FAILED(device_->CreateCommittedResource(&cpu, D3D12_HEAP_FLAG_NONE, &buffer,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&slot.readback)))) return false;
    }
    ready_ = true;
    return true;
  }

  bool Record(uint32_t index, ID3D12GraphicsCommandList* commands, const GatherInputs& input,
              bool* resource_mismatch = nullptr) {
    if (resource_mismatch != nullptr) *resource_mismatch = false;
    if (!ready_ || index >= SLOT_COUNT || commands == nullptr || input.current.epoch == 0
        || input.previous.epoch != input.current.epoch || input.previous.sequence == 0
        || input.current.sequence <= input.previous.sequence || input.current.sequence - input.previous.sequence != 1) return false;
    auto& slot = slots_[index];
    if (slot.current.sequence != 0 && !slot.consumed) return false;
    const auto valid_region = [](const std::array<float, 4>& r) {
      return r[0] > 0.f && r[1] > 0.f && r[2] >= 0.f && r[3] >= 0.f
             && r[0] + r[2] <= 1.00001f && r[1] + r[3] <= 1.00001f;
    };
    if (!valid_region(input.constants.current_visible) || !valid_region(input.constants.previous_visible)) return false;
    const std::array reads{input.motion, input.current_depth, input.previous_depth,
                           input.confidence, input.current_color, input.previous_color};
    for (const auto& read : reads) {
      if (read.resource == nullptr) return false;
      const auto desc = read.resource->GetDesc();
      if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1
          || desc.DepthOrArraySize != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) return false;
      Microsoft::WRL::ComPtr<ID3D12Device> resource_device;
      if (FAILED(read.resource->GetDevice(IID_PPV_ARGS(&resource_device))) || resource_device == nullptr
          || (resource_device.Get() != device_.Get()
              && (identify_device_ == nullptr || identify_device_(resource_device.Get()) != device_identity_))) {
        if (resource_mismatch != nullptr) *resource_mismatch = true;
        return false;
      }
    }
    auto descriptor = heap_->GetCPUDescriptorHandleForHeapStart();
    auto active = heap_->GetGPUDescriptorHandleForHeapStart();
    const auto start = static_cast<size_t>(index) * (SRV_COUNT + 1) * step_;
    descriptor.ptr += start;
    active.ptr += start;
    for (size_t i = 0; i < reads.size(); ++i) {
      const auto& read = reads[i];
      const D3D12_SHADER_RESOURCE_VIEW_DESC view{
          .Format = (read.format == DXGI_FORMAT_UNKNOWN ? read.resource->GetDesc().Format : read.format),
          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1}};
      device_->CreateShaderResourceView(read.resource, &view, descriptor);
      slot.textures[i] = read.resource;
      descriptor.ptr += step_;
    }
    const D3D12_UNORDERED_ACCESS_VIEW_DESC uav{.Format = DXGI_FORMAT_UNKNOWN, .ViewDimension = D3D12_UAV_DIMENSION_BUFFER, .Buffer = {.FirstElement = 0, .NumElements = static_cast<UINT>(MAX_SAMPLES), .StructureByteStride = sizeof(Sample)}};
    device_->CreateUnorderedAccessView(slot.samples.Get(), nullptr, &uav, descriptor);
    ID3D12DescriptorHeap* heaps[]{heap_.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(root_.Get());
    commands->SetPipelineState(pipeline_.Get());
    const auto settings = std::bit_cast<std::array<uint32_t, GATHER_CONSTANT_COUNT>>(input.constants);
    commands->SetComputeRoot32BitConstants(0, static_cast<UINT>(settings.size()), settings.data(), 0);
    commands->SetComputeRootDescriptorTable(1, active);
    active.ptr += SRV_COUNT * step_;
    commands->SetComputeRootDescriptorTable(2, active);
    commands->Dispatch(2, 3, 1);
    D3D12_RESOURCE_BARRIER copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                .Transition = {.pResource = slot.samples.Get(), .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    commands->ResourceBarrier(1, &copy);
    commands->CopyBufferRegion(slot.readback.Get(), 0, slot.samples.Get(), 0, BUFFER_SIZE);
    std::swap(copy.Transition.StateBefore, copy.Transition.StateAfter);
    commands->ResourceBarrier(1, &copy);
    slot.previous = input.previous;
    slot.current = input.current;
    slot.consumed = false;
    return true;
  }

  bool Submitted(uint32_t index, FrameId current, ID3D12Fence* fence, uint64_t value) {
    if (index >= SLOT_COUNT || current.sequence == 0 || fence == nullptr || value == 0) return false;
    auto& slot = slots_[index];
    if (SampleFrameId(slot.current) != current || slot.consumed || slot.fence != nullptr) return false;
    slot.fence = fence;
    slot.value = value;
    return true;
  }

  bool HasSubmission(uint32_t index, FrameId current) const {
    if (index >= SLOT_COUNT || current.sequence == 0) return false;
    const auto& slot = slots_[index];
    return SampleFrameId(slot.current) == current && !slot.consumed && slot.fence != nullptr;
  }

  // A null output retires an obsolete, completed slot without mapping it.
  struct ReadPoint {
    ID3D12Fence* fence = nullptr;
    uint64_t value = 0, completed = 0;
  };
  Readback Read(uint32_t index, FrameId expected, SampleBatch* output, ReadPoint* point = nullptr) {
    if (point != nullptr) *point = {};
    if (index >= SLOT_COUNT) return Readback::NOT_RECORDED;
    auto& slot = slots_[index];
    if (slot.current.sequence == 0 || slot.consumed) return Readback::NOT_RECORDED;
    if (SampleFrameId(slot.current) != expected) return Readback::WRONG_FRAME;
    auto state = Completion(slot, point);
    if (state == Readback::PENDING) return state;
    if (state == Readback::READY && output != nullptr) {
      if (CopyTracks(slot, output->tracks.data())) {
        output->previous = SampleFrameId(slot.previous);
        output->current = SampleFrameId(slot.current);
        output->previous_depth = slot.previous.depth;
        output->current_depth = slot.current.depth;
      } else {
        state = Readback::FAILED;
      }
    }
    // Retire solve ownership at completion. The CPU readback remains intact
    // until Record reuses this slot, so history can still inspect it.
    slot.consumed = (state == Readback::READY);
    if (!slot.consumed) {
      slot.current = {};
    }
    slot.fence.Reset();
    slot.textures = {};
    return state;
  }

  bool Peek(uint64_t epoch, uint64_t before_sequence, CameraSamplesDx12* output) const {
    if (epoch == 0 || before_sequence <= 1 || output == nullptr) return false;
    const Slot* newest = nullptr;
    for (const auto& slot : slots_) {
      if (slot.current.epoch == epoch && slot.current.sequence < before_sequence
          && (newest == nullptr || slot.current.sequence > newest->current.sequence)
          && Completion(slot) == Readback::READY) {
        newest = &slot;
      }
    }
    if (newest == nullptr || !CopyTracks(*newest, output->samples)) return false;
    output->current = newest->current;
    output->previous = newest->previous;
    return true;
  }

  // Only for a command list that was discarded without execution.
  void Discard(uint32_t index, FrameId current) {
    if (index >= SLOT_COUNT) return;
    auto& slot = slots_[index];
    if (SampleFrameId(slot.current) != current || slot.consumed || slot.fence != nullptr) return;
    slot.current = {};
    slot.textures = {};
  }

 private:
  static constexpr UINT SRV_COUNT = 6;
  static constexpr size_t BUFFER_SIZE = MAX_SAMPLES * sizeof(Sample);
  static_assert(BUFFER_SIZE == sizeof(CameraSamplesDx12::samples));
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D12Resource> samples, readback;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, SRV_COUNT> textures;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
    CameraSampleFrameDx12 previous, current;
    bool consumed = false;
  };

  static Readback Completion(const Slot& slot, ReadPoint* point = nullptr) {
    if (slot.consumed) return Readback::READY;
    if (slot.fence == nullptr) return Readback::PENDING;
    const auto completed = slot.fence->GetCompletedValue();
    if (point != nullptr) *point = {slot.fence.Get(), slot.value, completed};
    if (completed == std::numeric_limits<uint64_t>::max()) return Readback::FAILED;
    return (completed >= slot.value ? Readback::READY : Readback::PENDING);
  }

  static bool CopyTracks(const Slot& slot, void* output) {
    const D3D12_RANGE range{0, BUFFER_SIZE};
    void* data = nullptr;
    if (FAILED(slot.readback->Map(0, &range, &data)) || data == nullptr) return false;
    std::memcpy(output, data, BUFFER_SIZE);
    const D3D12_RANGE no_write{};
    slot.readback->Unmap(0, &no_write);
    return true;
  }

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  // Borrowed identity of the held device, not an adapter-wide LUID.
  CameraDeviceIdentityDx12 identify_device_ = nullptr;
  const void* device_identity_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
  std::array<Slot, SLOT_COUNT> slots_;
  UINT step_ = 0;
  bool ready_ = false;
};

#endif  // defined(_WIN32)
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_camera
