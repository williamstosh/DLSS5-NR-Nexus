/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cmath>
#include <limits>

#include "../temporal/standalone_xefg_camera.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_camera::tests {

template <typename Check>
void CheckCameraDepthBoundary(const Check& check) {
  constexpr uint32_t WIDTH = 1664, HEIGHT = 986;
  constexpr double FOCAL_Y = 1.72;
  constexpr double FOCAL_X = FOCAL_Y * HEIGHT / WIDTH;
  const auto cosine = std::cos(0.13);
  const auto sine = std::sin(0.13);
  std::array<Sample, MAX_SAMPLES> native_tracks{}, decoded_tracks{};
  uint32_t random = 50467;
  for (size_t i = 0; i < native_tracks.size(); ++i) {
    const double u = (static_cast<double>(i % 16) + .5) / 16.;
    const double v = (static_cast<double>(i / 16) + .5) / 12.;
    random = random * 1664525u + 1013904223u;
    const double z = 1. + 2.5 * static_cast<double>(random >> 8) / 16777216.;
    const double x = (2. * u - 1.) * z / FOCAL_X;
    const double y = (1. - 2. * v) * z / FOCAL_Y;
    const double previous_z = cosine * z - sine * x + .11;
    native_tracks[i] = {.current_u = static_cast<float>(u), .current_v = static_cast<float>(v),
                        .previous_u = static_cast<float>((1. + FOCAL_X * (cosine * x + sine * z + .07) / previous_z) * .5),
                        .previous_v = static_cast<float>((1. - FOCAL_Y * (y - .035) / previous_z) * .5),
                        .current_depth = static_cast<float>(.6 / z - .02),
                        .previous_depth = static_cast<float>(.6 / previous_z - .02),
                        .confidence = .92f, .visible = 1.f};
    decoded_tracks[i] = native_tracks[i];
    // In this synthetic scene q = (4 / Z) / ((4 / Z) + 4).
    const float current_q = static_cast<float>(1. / (1. + z));
    const float previous_q = static_cast<float>(1. / (1. + previous_z));
    decoded_tracks[i].current_depth = 4.f * current_q / (1.f - current_q);
    decoded_tracks[i].previous_depth = 4.f * previous_q / (1.f - previous_q);
  }

  Tracker tracker;
  const Pair native{.previous = {7, 1}, .current = {7, 2}, .width = WIDTH, .height = HEIGHT, .samples = native_tracks};
  const auto measured = tracker.Solve(native);
  check(measured && !measured.device_depth.Needed() && tracker.HasAnchor(native.current, WIDTH, HEIGHT),
        "native samples fit in their own reverse device-depth domain");

  const Pair estimated{.previous = {7, 2}, .current = {7, 3}, .width = WIDTH, .height = HEIGHT,
                       .samples = decoded_tracks, .relative_inverse_depth = true};
  const auto modeled = tracker.Solve(estimated);
  check(!modeled && modeled.projection_failure == ProjectionFailure::RELATIVE_DEPTH_NOT_CURRENT_VIEW
            && modeled.held_out_inliers >= 24 && modeled.projection == std::array<float, 16>{},
        "decoded model units above one fit but cannot certify dense current-view device depth");
  check(tracker.HasAnchor(native.current, WIDTH, HEIGHT) && !tracker.HasAnchor(estimated.current, WIDTH, HEIGHT),
        "relative inverse-depth diagnostics neither use nor replace the native camera gauge");
  check(!tracker.RecoverCompletedPredecessor(estimated.current, estimated, {})
            && tracker.HasAnchor(native.current, WIDTH, HEIGHT),
        "history cannot recover a projection from a relative inverse-depth fit");

  const DeviceDepthMap map{.scale = 1.25f, .bias = -.25f};
  DepthDomain domain{.frame = native.current, .active = {.width = 2, .height = 2},
                     .known = 4, .minimum = .3f, .maximum = 1.f};
  check(domain.Admits(native.current, map) && !domain.Admits(estimated.current, map),
        "a proven depth map belongs to exactly one frame");
  domain.minimum = .19f;
  check(!domain.Admits(native.current, map), "an out-of-range active pixel rejects the affine depth map");
  domain.minimum = .3f;
  domain.maximum = std::numeric_limits<float>::infinity();
  check(!domain.Admits(native.current, map), "nonfinite active depth rejects the affine depth map");
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_camera::tests
