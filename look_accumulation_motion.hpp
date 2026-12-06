/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "look_accumulation_timeline.hpp"

namespace renodx::addons::dlss5::look {

enum class MotionDisplacement : uint8_t { GRID_PIXELS, FULL_SOURCE_UV };
enum class MotionRaster : uint8_t { JITTERED, UNJITTERED };

struct AccumulationMotionInput {
  AccumulationMotion origin = AccumulationMotion::NONE;
  MotionDisplacement units = MotionDisplacement::GRID_PIXELS;
  MotionRaster sample_raster = MotionRaster::JITTERED;
  MotionRaster displacement_raster = MotionRaster::UNJITTERED;
  MotionRaster color_raster = MotionRaster::UNJITTERED;
  temporal_guides::Rect sampled_region;
  temporal_guides::Rect visible_source;
  std::array<uint32_t, 2> texture_size{};
  std::array<uint32_t, 2> full_source_size{};
  std::array<uint32_t, 2> work_size{};
  std::array<float, 2> velocity_scale{1.f, 1.f};
  // Jitter in normalized visible source coordinates. Zero is explicit for a
  // known unjittered source; unknown jitter is not a default of zero.
  std::optional<std::array<float, 2>> current_jitter;
  std::optional<std::array<float, 2>> previous_jitter;
};

struct AccumulationMotionMap {
  std::array<uint32_t, 2> base;
  std::array<uint32_t, 2> grid;
  std::array<float, 2> scale;
  std::array<float, 2> sample_bias;
  std::array<float, 2> displacement_bias;
};

inline bool Within(temporal_guides::Rect rect, const std::array<uint32_t, 2>& extent) {
  return rect.width != 0 && rect.height != 0
      && uint64_t{rect.x} + rect.width <= extent[0] && uint64_t{rect.y} + rect.height <= extent[1];
}

inline std::optional<AccumulationMotionMap> MapAccumulationMotion(const AccumulationMotionInput& in) {
  if (in.origin == AccumulationMotion::NONE || in.work_size[0] == 0 || in.work_size[1] == 0
      || !Within(in.sampled_region, in.texture_size) || !Within(in.visible_source, in.full_source_size)) {
    return std::nullopt;
  }
  const auto raster_sign = [](MotionRaster raster) { return raster == MotionRaster::JITTERED ? 1.f : 0.f; };
  const float sample_shift = raster_sign(in.sample_raster) - raster_sign(in.color_raster);
  const float displacement_shift = raster_sign(in.color_raster) - raster_sign(in.displacement_raster);
  if ((sample_shift != 0.f && !in.current_jitter.has_value())
      || (displacement_shift != 0.f && (!in.current_jitter.has_value() || !in.previous_jitter.has_value()))) {
    return std::nullopt;
  }
  const std::array<uint32_t, 2> visible{in.visible_source.width, in.visible_source.height};
  AccumulationMotionMap result{.base = {in.sampled_region.x, in.sampled_region.y},
      .grid = {in.sampled_region.width, in.sampled_region.height}};
  for (uint32_t axis = 0; axis < 2; ++axis) {
    if (!std::isfinite(in.velocity_scale[axis]) || in.velocity_scale[axis] == 0.f) return std::nullopt;
    result.scale[axis] = in.velocity_scale[axis] * static_cast<float>(in.work_size[axis])
        / static_cast<float>(in.units == MotionDisplacement::GRID_PIXELS ? result.grid[axis] : visible[axis]);
    if (in.units == MotionDisplacement::FULL_SOURCE_UV) {
      result.scale[axis] *= static_cast<float>(in.full_source_size[axis]);
    }
    if (sample_shift != 0.f) {
      result.sample_bias[axis] = sample_shift * (*in.current_jitter)[axis] * static_cast<float>(result.grid[axis]);
    }
    if (displacement_shift != 0.f) {
      result.displacement_bias[axis] = displacement_shift * ((*in.previous_jitter)[axis] - (*in.current_jitter)[axis])
          * static_cast<float>(in.work_size[axis]);
    }
    if (!std::isfinite(result.scale[axis]) || !std::isfinite(result.sample_bias[axis])
        || !std::isfinite(result.displacement_bias[axis])) return std::nullopt;
  }
  return result;
}
}  // namespace renodx::addons::dlss5::look
