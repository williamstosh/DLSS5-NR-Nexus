/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

#include "fg_route_config.hpp"
#include "fg_route_recommendation.hpp"
#include "preset_store.hpp"
#include "scene_availability.hpp"

namespace renodx::addons::dlss5::pipeline_preset {

namespace routes = fg_route_recommendation;
using scene_feed::Availability;
enum class Goal { LOW_LATENCY, BALANCED, SMOOTH };
enum class Adapter { UNKNOWN, NVIDIA, OTHER };

struct Evidence {
  Adapter adapter = Adapter::UNKNOWN;
  bool game_fg = false;
  Availability availability = Availability::UNKNOWN;
  bool estimated_only = false;
  bool vulkan = false;
  bool dlss_sr = false;
  bool dlaa = false;
  bool hdr_sdr_output = false;
  uint32_t streamline_max_generated = 5;
  routes::RouteCapabilities xess;
  routes::RouteCapabilities vfg;
};

constexpr const char* InputHint(const Evidence& evidence) {
  if (evidence.estimated_only) return "Estimated only";
  switch (evidence.availability) {
    case Availability::VALID: return nullptr;
    case Availability::LOST: return "Input lost";
    case Availability::ABSENT: return "No game motion or depth";
    case Availability::PARTIAL: return "Incomplete game inputs";
    case Availability::INSUFFICIENT: return "Waiting for evidence";
    default: return "Checking game inputs";
  }
}

// Do not turn an explicit default, a pending edit, or a partial legacy route into a fresh installation.
inline bool FirstEnable(bool empty_install, const fg_route_config::Raw& raw) {
  if (!empty_install) return false;
  for (const auto key : {"NRIndependentFG", "NRFrameGenerationInput", "NRIndependentFGBackend",
                         "NRDLSSMFGModel", "NRIndependentXeFGStreamline", fg_route_config::PENDING_EDIT}) {
    if (raw.contains(key)) return false;
  }
  return true;
}

struct Choice {
  routes::Algorithm algorithm;
  fg_route_config::Route route;
  routes::Recommendation output;
  bool dynamic = false;
};

inline std::optional<Choice> Recommend(const Evidence& evidence, Goal goal) {
  using enum routes::Algorithm;
  using enum routes::Support;
  if (evidence.game_fg || goal == Goal::LOW_LATENCY || evidence.adapter == Adapter::UNKNOWN) return {};
  const bool native = evidence.availability == Availability::VALID && !evidence.estimated_only;
  const auto preferred = (native ? XESS : VFG);
  for (auto algorithm : {preferred, (native ? VFG : XESS)}) {
    auto caps = (algorithm == XESS ? evidence.xess : evidence.vfg);
    if (evidence.adapter != Adapter::NVIDIA || evidence.streamline_max_generated == 0) {
      caps.streamline = {UNSUPPORTED, routes::Reason::DEVICE_OR_RUNTIME};
      if (algorithm == VFG && evidence.adapter != Adapter::NVIDIA) continue;
    }
    if (evidence.vulkan) {
      caps.intel_sdk = caps.nexus = {UNSUPPORTED, routes::Reason::WINDOW};
    }
    auto result = routes::Recommend(algorithm, caps, {});
    if (result.support == UNSUPPORTED) continue;
    const bool streamline = result.method == routes::Method::STREAMLINE;
    const auto& capability = (streamline ? caps.streamline
        : result.method == routes::Method::INTEL_SDK ? caps.intel_sdk : caps.nexus);
    // A not-yet-created writer has no receipt. Ask for 2x and display the pending state.
    const auto maximum = (streamline ? (std::min)(evidence.streamline_max_generated, capability.max_generated)
                                    : capability.max_generated);
    const bool smooth = goal == Goal::SMOOTH;
    result.multiplier = (smooth && maximum >= 2 ? 3u : 2u);
    return Choice{
        .algorithm = algorithm,
        .route = {.backend = (streamline ? 3u : algorithm == VFG ? 2u : 1u),
                  .model = (algorithm == VFG ? 2u : 1u)},
        .output = result,
        .dynamic = smooth && result.support == SUPPORTED && capability.dynamic == SUPPORTED};
  }
  return {};
}

inline presets::Json AutomaticSources() {
  return {{"NRSceneMotionPolicy", 0u}, {"NRTemporalGuideEstimation", true}, {"NRPresentGuides", 0u}};
}

// Resolve only on an explicit action. Full documents are sparse: absent keys retain their existing value.
inline presets::Json Settings(Goal goal, const Evidence& evidence, const std::optional<Choice>& choice) {
  auto settings = AutomaticSources();
  const bool low_latency = goal == Goal::LOW_LATENCY;
  if (evidence.adapter == Adapter::NVIDIA) {
    settings["NeuralUplift"] = !low_latency;
    if (!evidence.dlaa) {
      settings["NRUnifiedDLSSSR"] = evidence.dlss_sr;
      settings["NRVideoSRMode"] = (!evidence.dlss_sr && goal == Goal::BALANCED ? 1u : 0u);
    }
  }
  if (evidence.hdr_sdr_output) settings["NRHdrBackend"] = (low_latency ? 0u : 1u);
  if (evidence.game_fg) return settings;
  if (low_latency) settings["NRIndependentFG"] = 0u;
  if (!choice) return settings;
  settings["NRIndependentFG"] = 1u;
  settings["NRIndependentFGBackend"] = choice->route.backend;
  const auto dynamic = static_cast<uint32_t>(choice->dynamic);
  switch (choice->route.backend) {
    case 3:
      settings["NRDLSSMFGModel"] = choice->route.model;
      settings["NRDLSSMFGMultiplier"] = choice->output.multiplier;
      settings["NRDLSSMFGDynamic"] = dynamic;
      settings["NRStreamlineLimiter"] = 0u;  // Reflex. Keep the player's FPS cap.
      break;
    case 2:
      settings["NRIndependentVFGMultiplier"] = choice->output.multiplier;
      settings["NRIndependentVFGDynamic"] = dynamic;
      break;
    case 1:
      settings["NRIndependentXeFGFrames"] = choice->output.multiplier - 1;
      settings["NRIndependentXeFGDynamic"] = dynamic;
      settings["NRIndependentXeFGHighMultiplierPacing"] =
          (choice->output.method == routes::Method::NEXUS ? 3u : 1u);
      break;
  }
  return settings;
}

}  // namespace renodx::addons::dlss5::pipeline_preset
