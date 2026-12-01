/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <span>

#include "standalone_xefg_camera.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source {

using Matrix = std::array<float, 16>;
using standalone_xefg_camera::FrameId;
using standalone_xefg_camera::Sample;

enum class DepthDirection { FORWARD,
                            REVERSED };

struct DeviceProjection {
  Matrix matrix{};
  DepthDirection direction = DepthDirection::FORWARD;
  float near_plane = 0.f;
  float far_plane = 0.f;
  float forward_sign = 0.f;
  bool operator==(const DeviceProjection&) const = default;
};

namespace internal {

inline Matrix Transpose(const Matrix& matrix) {
  Matrix result;
  for (size_t row = 0; row < 4; ++row) {
    for (size_t col = 0; col < 4; ++col) {
      result[row * 4 + col] = matrix[col * 4 + row];
    }
  }
  return result;
}

enum class ViewHandedness { PRESERVE,
                            ALLOW_CHANGE };

// An explicit world-to-view transform can change coordinate handedness.
inline bool IsRigidView(const Matrix& m, ViewHandedness handedness = ViewHandedness::PRESERVE) {
  if (std::abs(m[3]) > 1e-5f || std::abs(m[7]) > 1e-5f || std::abs(m[11]) > 1e-5f
      || std::abs(m[15] - 1.f) > 1e-5f) return false;
  for (size_t row = 0; row < 3; ++row) {
    for (size_t col = row; col < 3; ++col) {
      const float dot = (m[row * 4] * m[col * 4]) + (m[row * 4 + 1] * m[col * 4 + 1])
                        + (m[row * 4 + 2] * m[col * 4 + 2]);
      if (std::abs(dot - (row == col ? 1.f : 0.f)) > 2e-4f) return false;
    }
  }
  const float det = m[0] * ((m[5] * m[10]) - (m[6] * m[9]))
                    - m[1] * ((m[4] * m[10]) - (m[6] * m[8]))
                    + m[2] * ((m[4] * m[9]) - (m[5] * m[8]));
  const float expected_det = (handedness == ViewHandedness::ALLOW_CHANGE && det < 0.f ? -1.f : 1.f);
  return std::abs(det - expected_det) <= 3e-4f
         && std::ranges::all_of(m, [](float value) { return std::isfinite(value); });
}

inline std::optional<DeviceProjection> ReadPerspectiveProjection(const Matrix& m) {
  if (m[0] <= 0.f || m[5] <= 0.f || std::abs(std::abs(m[11]) - 1.f) > 1e-5f) return {};
  for (const size_t i : {1u, 2u, 3u, 4u, 6u, 7u, 12u, 13u, 15u}) {
    if (std::abs(m[i]) > 1e-6f) return {};
  }
  const float sign = (m[11] > 0.f ? 1.f : -1.f);
  const double scale = static_cast<double>(m[10]) * sign;
  const bool reversed = m[14] > 0.f;
  const double near_depth = (reversed ? 1. : 0.);
  const double far_depth = 1. - near_depth;
  const double near_plane = m[14] / (near_depth - scale);
  const double far_plane = (far_depth == scale ? std::numeric_limits<double>::infinity() : m[14] / (far_depth - scale));
  if (!(near_plane > 0. && near_plane < std::numeric_limits<float>::max() && far_plane > near_plane)
      || (std::isfinite(far_plane) && far_plane > std::numeric_limits<float>::max())) return {};
  return DeviceProjection{.matrix = m,
                          .direction = (reversed ? DepthDirection::REVERSED : DepthDirection::FORWARD),
                          .near_plane = static_cast<float>(near_plane),
                          .far_plane = static_cast<float>(far_plane),
                          .forward_sign = sign};
}

struct CameraMatrices {
  Matrix view{};
  DeviceProjection projection;
  bool operator==(const CameraMatrices&) const = default;
};

struct ReprojectionScore {
  unsigned points = 0, matches = 0;
  bool diverse = false;
  bool Fits() const { return diverse && points >= 24 && matches * 5 >= points * 4; }
};

// Tracks must come from actual device depth and use the unjittered coordinates
// of the two viewport rectangles. Raw values allow the candidate to establish
// depth direction independently of the gatherer.
inline ReprojectionScore Reproject(const CameraMatrices& current, const CameraMatrices& previous,
                                   float width, float height, std::span<const Sample> samples, bool raw_native_depth) {
  const auto direction = current.projection.direction;
  if (previous.projection.direction != direction || previous.projection.forward_sign != current.projection.forward_sign) return {};
  const auto& cp = current.projection.matrix;
  const auto& pp = previous.projection.matrix;
  const float sign = current.projection.forward_sign;
  const auto device_depth = [direction, raw_native_depth](float value) -> double {
    return (raw_native_depth || direction == DepthDirection::REVERSED ? value : 1. - value);
  };
  const double clear_depth = (direction == DepthDirection::REVERSED ? 0. : 1.);
  ReprojectionScore score;
  unsigned quadrants = 0;
  double min_z = std::numeric_limits<double>::infinity(), max_z = 0.;
  const auto valid_unit = [](float v) { return v >= 0.f && v <= 1.f; };
  for (const Sample& s : samples) {
    if (s.visible < 0.5f || !std::isfinite(s.visible) || s.confidence < 0.65f || !std::isfinite(s.confidence)
        || !valid_unit(s.current_u) || !valid_unit(s.current_v) || !valid_unit(s.previous_u) || !valid_unit(s.previous_v)
        || !valid_unit(s.current_depth) || !valid_unit(s.previous_depth)
        || device_depth(s.current_depth) == clear_depth || device_depth(s.previous_depth) == clear_depth) continue;
    ++score.points;
    const double z = cp[14] / (device_depth(s.current_depth) - (cp[10] * sign));
    if (!(z > 0. && std::isfinite(z))) continue;
    const double view_z = sign * z;
    const std::array current_point{
        ((((2. * s.current_u) - 1.) * z) - (view_z * cp[8])) / cp[0],
        (((1. - (2. * s.current_v)) * z) - (view_z * cp[9])) / cp[5], view_z};
    std::array<double, 3> world{};
    std::array<double, 3> prev{previous.view[12], previous.view[13], previous.view[14]};
    for (size_t i = 0; i < 3; ++i) {
      for (size_t j = 0; j < 3; ++j) {
        world[i] += (current_point[j] - current.view[12 + j]) * current.view[(4 * i) + j];
      }
    }
    for (size_t i = 0; i < 3; ++i) {
      for (size_t j = 0; j < 3; ++j) {
        prev[i] += world[j] * previous.view[(4 * j) + i];
      }
    }
    const double w = sign * prev[2];
    if (!(w > 0. && std::isfinite(w))) continue;
    const double u = 0.5 * (1. + (((prev[0] * pp[0]) + (prev[2] * pp[8])) / w));
    const double v = 0.5 * (1. - (((prev[1] * pp[5]) + (prev[2] * pp[9])) / w));
    const double depth = ((prev[2] * pp[10]) + pp[14]) / w;
    const double measured_depth = device_depth(s.previous_depth);
    const double depth_tolerance = std::max(0.00006, 0.025 * std::abs(measured_depth - (pp[10] * sign)));
    if (std::hypot((u - s.previous_u) * width, (v - s.previous_v) * height) > 1.5
        || !(std::abs(depth - measured_depth) <= depth_tolerance)) continue;
    ++score.matches;
    min_z = std::min(min_z, z);
    max_z = std::max(max_z, z);
    quadrants |= 1u << ((s.current_u >= 0.5f ? 1u : 0u) + (s.current_v >= 0.5f ? 2u : 0u));
  }
  score.diverse = max_z >= min_z * 1.2 && std::popcount(quadrants) >= 3;
  return score;
}

}  // namespace internal
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source
