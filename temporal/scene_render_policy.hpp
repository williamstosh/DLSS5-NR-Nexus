/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker's live.cpp (PlanJitterLocked and MipBiasLocked).
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <cstdint>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::render {

struct Request {
  bool delivered = false;
  bool game_jitter = false, game_taa = false, game_upscaler = false, optiscaler = false;
  bool unreal = false, allow_jitter = true;
  uint32_t render_width = 0, render_height = 0, output_width = 0, output_height = 0;
};

// Only the next raster is adjustable. A missed or mixed frame never changes
// which existing guides a consumer can use or whether it can run.
class JitterPlanner {
 public:
  bool Next(const Request& request, bool mixed = false) noexcept {
    if (mixed && running_ && mixed_stops_ < ::scene_feed::live_policy::kDlssMixedStops) ++mixed_stops_;
    running_ = request.delivered && request.allow_jitter && !request.game_jitter && !request.game_taa
        && !request.game_upscaler && !request.optiscaler && mixed_stops_ < ::scene_feed::live_policy::kDlssMixedStops;
    return running_;
  }

  void Reset() noexcept { *this = {}; }

 private:
  uint32_t mixed_stops_ = 0;
  bool running_ = false;
};

struct Plan {
  bool jitter = false;
  float x = 0.f, y = 0.f;
  int32_t bias = 0;
};

class Planner {
 public:
  Plan Next(const Request& request, bool mixed = false) noexcept {
    namespace live = ::scene_feed::live_policy;
    namespace mip = ::scene_feed::mip_bias;
    Plan plan;
    plan.jitter = jitter_.Next(request, mixed);
    if (plan.jitter) {
      const auto offset = live::JitterAt(index_++, live::JitterPhases(request.render_width, request.output_width));
      plan.x = offset.x;
      plan.y = offset.y;
    }
    const auto decision = mip::Decide({
        .dlssRunning = request.delivered,
        .upscaling = request.render_width < request.output_width && request.render_height < request.output_height,
        .renderWidth = request.render_width, .renderHeight = request.render_height,
        .outputWidth = request.output_width, .outputHeight = request.output_height,
        .optiScaler = request.optiscaler, .gameUpscaler = request.game_upscaler, .unreal = request.unreal});
    // A transition back to a game-controlled route must release immediately.
    if (decision.why != mip::Why::eApplied) bias_.Reset();
    plan.bias = bias_.Update(decision.centi);
    return plan;
  }

 private:
  JitterPlanner jitter_;
  uint64_t index_ = 0;
  ::scene_feed::mip_bias::Settle bias_;
};

}  // namespace renodx::addons::dlss5::scene_feed::render
