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
  AnalysisExtent flow_cells;
  uint64_t template_comparisons = 0;
  uint64_t base_template_comparisons = 0;
  uint64_t guide_pixels = 0;
  uint64_t guide_tiles = 0;
  uint64_t search_scratch_bytes = 0;
  uint32_t restart_limit = 0;
  uint32_t contour_pixel_limit = 0;
  uint32_t guide_revisit_limit = 0;
  AmdFlowFallback fallback = AmdFlowFallback::NONE;
};

constexpr bool SupportsAmdFlowCrop(AnalysisExtent analysis, AnalysisExtent source, AnalysisExtent visible) {
  // The ordinary analysis sampler's first and last bilinear footprints can
  // extend beyond a cropped axis when the analysis grid upsamples that axis.
  return (visible.width == source.width || analysis.width <= visible.width)
      && (visible.height == source.height || analysis.height <= visible.height);
}

inline constexpr uint64_t AMD_FLOW_TEMPLATE_COMPARISON_LIMIT = 48'000'000;
inline constexpr uint32_t AMD_FLOW_RESTART_COMPARISONS = 8 * 9;
inline constexpr uint32_t AMD_FLOW_CONTOUR_PIXEL_LIMIT = 1u << 20;
inline constexpr uint32_t AMD_FLOW_GUIDE_TAP_LIMIT = 32u << 20;

constexpr AmdFlowPlan PlanAmdFlow(AnalysisExtent analysis, AnalysisExtent guide,
                                 uint64_t comparison_limit = AMD_FLOW_TEMPLATE_COMPARISON_LIMIT,
                                 uint32_t contour_pixel_limit = AMD_FLOW_CONTOUR_PIXEL_LIMIT) {
  // Reserve one complete guide write. Child restarts share the remaining
  // template comparison budget across levels.
  // Contour tiles, thin and wide taps, and repeated guide work have separate GPU limits.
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
    plan.levels[index].extent = extent;
  }
  if (plan.coarsest == 0) {
    plan.fallback = AmdFlowFallback::UNSUPPORTED_GEOMETRY;
    return plan;
  }
  plan.guide_pixels = uint64_t{guide.width} * guide.height;
  if (plan.guide_pixels > max_guide_pixels) {
    plan.fallback = AmdFlowFallback::WORK_BUDGET;
    return plan;
  }
  plan.flow_cells = divide(analysis, 8u);
  uint64_t restart_windows = 0;
  // The analysis images and the SDK flow keep the requested grid. If the
  // independent search alone cannot fit, spread its windows farther apart.
  // Every remaining window still evaluates both peaks and the same offsets.
  for (uint32_t minimum_step = 8u;; minimum_step += std::max(4u, (minimum_step / 16u) * 4u)) {
    plan.base_template_comparisons = 0;
    restart_windows = 0;
    for (uint32_t index = 0; index <= plan.coarsest; ++index) {
      auto& layer = plan.levels[index];
      layer.step = std::max(minimum_step, 4u << index);
      layer.windows = divide(analysis, layer.step);
      const uint64_t windows = uint64_t{layer.windows.width} * layer.windows.height;
      const bool coarse = index == plan.coarsest;
      // Coarse: 17x17. Children: zero and eight parent candidates, then
      // eight directions per peak in one pyramid round or three fine rounds.
      const uint64_t candidates = (coarse ? 289 : index == 0 ? 57 : 25);
      plan.base_template_comparisons += windows * candidates * 9;
      if (!coarse) restart_windows += windows;
    }
    if (plan.base_template_comparisons <= comparison_limit) break;
    if (minimum_step >= std::max(analysis.width, analysis.height)) {
      plan.fallback = AmdFlowFallback::WORK_BUDGET;
      return plan;
    }
  }
  plan.template_comparisons = plan.base_template_comparisons + restart_windows * AMD_FLOW_RESTART_COMPARISONS;
  const uint64_t remaining = comparison_limit - plan.base_template_comparisons;
  plan.restart_limit = static_cast<uint32_t>(std::min(restart_windows, remaining / AMD_FLOW_RESTART_COMPARISONS));
  const auto guide_tiles = divide(guide, 8);
  plan.guide_tiles = uint64_t{guide_tiles.width} * guide_tiles.height;
  plan.contour_pixel_limit = static_cast<uint32_t>(std::min<uint64_t>(plan.guide_pixels, contour_pixel_limit));
  // Matches the allocation header, per-group prefixes and per-window
  // parent scores in amd_flow_search_budget.hlsli. The finest child has
  // the most windows, and each stage reuses the same storage.
  const auto child_windows = plan.levels[0].windows;
  const auto child_groups = divide(child_windows, 8);
  const auto contour_groups = divide(guide_tiles, 8);
  const uint64_t contour_words = 8 * uint64_t{contour_groups.width} * contour_groups.height;
  const uint64_t child_words = (plan.restart_limit < restart_windows
      ? 8 * uint64_t{child_groups.width} * child_groups.height + 10 * uint64_t{child_windows.width} * child_windows.height
      : 0);
  plan.search_scratch_bytes = sizeof(uint32_t) * (16 + std::max(contour_words, child_words));
  // Keep the measured 960x544 limit as a ceiling. Dense replay writes guide
  // pixels, so a larger search grid does not warrant a larger replay budget.
  constexpr uint64_t reference_analysis_pixels = 960u * 544u;
  constexpr uint64_t base_revisits = 2u << 20;
  constexpr uint64_t minimum_revisits = 1u << 20;
  const uint64_t analysis_pixels = std::min(uint64_t{analysis.width} * analysis.height, reference_analysis_pixels);
  const uint64_t revisits = minimum_revisits + (base_revisits - minimum_revisits) * analysis_pixels / reference_analysis_pixels;
  plan.guide_revisit_limit = static_cast<uint32_t>(std::min(plan.guide_pixels, revisits));
  return plan;
}

constexpr bool FitsFixedAmdFlowBudget(const AmdFlowPlan& plan) {
  return plan.fallback == AmdFlowFallback::NONE
      && plan.template_comparisons - plan.base_template_comparisons
            <= uint64_t{plan.restart_limit} * AMD_FLOW_RESTART_COMPARISONS;
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
