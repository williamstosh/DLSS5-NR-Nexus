/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs_dlssd.h>

#include "render_size.hpp"

namespace renodx::addons::dlss5::sr {

// The RR hints name a different model family. Neither an application hint
// nor the process-wide SR override proves which model evaluated this frame.
struct RrRequest {
  GameMode game_mode = GameMode::UNKNOWN;
  int preset = -1;
};

inline RrRequest ReadRrRequest(const NVSDK_NGX_Parameter* parameters) {
  if (!parameters) return {};
  int mode = -1;
  if (NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &mode))
      && NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_EParameter_PerfQualityValue, &mode))) return {};
  constexpr std::array hints{
      NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance,
      NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced,
      NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
      NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance,
      NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality,
      NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA};
  if (mode < 0 || mode >= static_cast<int>(hints.size())) return {};
  RrRequest request{.game_mode = GameModeFor(Source::NATIVE, static_cast<uint32_t>(mode))};
  uint32_t hint = 0;
  if (NVSDK_NGX_SUCCEED(parameters->Get(hints[mode], &hint)) && hint <= NVSDK_NGX_RayReconstruction_Hint_Render_Preset_O) {
    request.preset = static_cast<int>(hint);
  }
  return request;
}

}  // namespace renodx::addons::dlss5::sr
