/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "../temporal_backend_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

struct AmdFlowPlan {
  struct Level {
    AnalysisExtent extent;
    AnalysisExtent windows;
    uint32_t step = 0;
  };
  std::array<Level, 5> levels;
  uint32_t coarsest = 0;
  uint64_t template_comparisons = 0;
  uint64_t guide_pixels = 0;
  AmdFlowFallback fallback = AmdFlowFallback::NONE;
};

constexpr bool SupportsAmdFlowCrop(AnalysisExtent analysis, AnalysisExtent source, AnalysisExtent visible) {
  // The ordinary analysis sampler's first and last bilinear footprints can
  // extend beyond a cropped axis when the analysis grid upsamples that axis.
  return (visible.width == source.width || analysis.width <= visible.width)
      && (visible.height == source.height || analysis.height <= visible.height);
}

constexpr AmdFlowPlan PlanAmdFlow(AnalysisExtent analysis, AnalysisExtent guide) {
  // Bound even a frame with rejected parents in every window and edges at
  // every guide pixel. Neither bound depends on the previous frame's timing.
  constexpr uint64_t max_template_comparisons = 48'000'000;
  constexpr uint64_t max_guide_pixels = 8u * 1024u * 1024u;
  constexpr uint32_t full_search_extent = 19;  // 3 template taps across, plus 8 offsets on either side.
  AmdFlowPlan plan{};
  const auto divide = [](AnalysisExtent extent, uint32_t step) -> AnalysisExtent {
    return {.width = (extent.width + step - 1) / step, .height = (extent.height + step - 1) / step};
  };
  for (uint32_t index = 0; index < plan.levels.size(); ++index) {
    const auto scale = 1u << index;
    const auto extent = divide(analysis, scale);
    if (extent.width < full_search_extent || extent.height < full_search_extent) break;
    plan.coarsest = index;
    const auto window_step = std::max(8u, scale * 4u);
    plan.levels[index] = {.extent = extent, .windows = divide(analysis, window_step), .step = window_step};
  }
  if (plan.coarsest == 0) {
    plan.fallback = AmdFlowFallback::UNSUPPORTED_GEOMETRY;
    return plan;
  }
  for (uint32_t index = 0; index <= plan.coarsest; ++index) {
    const auto& grid = plan.levels[index].windows;
    // Coarse: 17x17. Children: up to 17 seeds and two peaks with eight
    // directions in each round, once on the pyramid or three times at full size.
    const uint64_t candidates = (index == plan.coarsest ? 289 : index == 0 ? 65 : 33);
    plan.template_comparisons += uint64_t{grid.width} * grid.height * candidates * 9;
  }
  plan.guide_pixels = uint64_t{guide.width} * guide.height;
  if (plan.template_comparisons > max_template_comparisons || plan.guide_pixels > max_guide_pixels) {
    plan.fallback = AmdFlowFallback::WORK_BUDGET;
  }
  return plan;
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
