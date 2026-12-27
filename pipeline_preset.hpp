/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>

#include "fg_route_config.hpp"
#include "fg_route_recommendation.hpp"
#include "preset_store.hpp"
#include "scene_availability.hpp"

namespace renodx::addons::dlss5::pipeline_preset {

namespace routes = fg_route_recommendation;
using scene_feed::Availability;
enum class Adapter { UNKNOWN, NVIDIA, OTHER };

struct Evidence {
  Adapter adapter = Adapter::UNKNOWN;
  bool game_fg = false;
  Availability availability = Availability::UNKNOWN;
  bool vulkan = false;
  uint32_t streamline_max_generated = 5;
  routes::RouteCapabilities xess;
};

constexpr const char* InputHint(const Evidence& evidence) {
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
                         "NRDLSSMFGModel", "NRIndependentXeFGStreamline", "NRDLSSMFGMultiplier",
                         "NRDLSSMFGDynamic", "NRIndependentXeFGFrames", "NRIndependentXeFGDynamic",
                         fg_route_config::PENDING_EDIT}) {
    if (raw.contains(key)) return false;
  }
  return true;
}

struct Choice {
  routes::Algorithm algorithm;
  fg_route_config::Route route;
  routes::Recommendation output;
  bool dynamic = false;

  constexpr bool Streamline() const { return output.method == routes::Method::STREAMLINE; }
  constexpr uint32_t SavedRate() const {
    // The Intel setting counts interpolated frames. Streamline counts the real frame too.
    return Streamline() || output.multiplier == 0 ? output.multiplier : output.multiplier - 1;
  }
};

// Motion and depth availability affect the input notice, never the algorithm or output route.
inline std::optional<Choice> Recommend(const Evidence& evidence) {
  using enum routes::Support;
  if (evidence.game_fg || evidence.adapter == Adapter::UNKNOWN) return {};
  auto caps = evidence.xess;
  if (evidence.adapter != Adapter::NVIDIA || evidence.streamline_max_generated == 0)
    caps.streamline = {UNSUPPORTED, routes::Reason::DEVICE_OR_RUNTIME};
  if (evidence.vulkan) caps.intel_sdk = caps.nexus = {UNSUPPORTED, routes::Reason::WINDOW};

  auto result = routes::Recommend(routes::Algorithm::XESS, caps, {});
  if (result.support == UNSUPPORTED) return {};
  const bool streamline = result.method == routes::Method::STREAMLINE;
  const auto& capability = (streamline ? caps.streamline
      : result.method == routes::Method::INTEL_SDK ? caps.intel_sdk : caps.nexus);
  if (result.support == SUPPORTED) {
    const auto maximum = (streamline ? (std::min)(evidence.streamline_max_generated, capability.max_generated)
                                     : capability.max_generated);
    result.multiplier = maximum >= 2 ? 3u : 2u;
  }
  return Choice{
      .algorithm = routes::Algorithm::XESS,
      .route = {.backend = (streamline ? 3u : 1u), .model = 1u},
      .output = result,
      .dynamic = result.support == SUPPORTED && capability.dynamic == SUPPORTED};
}

inline presets::Json AutomaticSources() {
  return {{"NRSceneFeed", true}};
}

struct OfficialFgField {
  const char* key;
  uint32_t lite, balanced, maximum;
};

inline constexpr OfficialFgField OFFICIAL_FG_FIELDS[]{
    {"NRIndependentFG", 1u, 1u, 1u},
    {"NRFrameGenerationInput", 5u, 5u, 5u},
    {"NRIndependentVFGInferenceBackend", 1u, 1u, 1u},
    {"NRIndependentVFGModel", 1u, 1u, 2u},
    {"NRIndependentFGFrayxelHudProtection", 0u, 0u, 0u},
};

// With no receipt, leave the implicit XeSS route and its compatible fallback available.
// Never persist a speculative writer, or substitute pacing and FPS preferences.
inline presets::Json OfficialFgSettings(std::size_t index, const Evidence& evidence = {}) {
  if (index >= 3) throw std::invalid_argument("Invalid official profile");
  auto settings = presets::Json::object();
  for (const auto& field : OFFICIAL_FG_FIELDS)
    settings[field.key] = index == 0 ? field.lite : index == 1 ? field.balanced : field.maximum;
  if (evidence.game_fg) {
    settings.erase("NRIndependentFG");
    settings.erase("NRFrameGenerationInput");
    return settings;
  }
  const auto choice = Recommend(evidence);
  if (!choice || choice->output.support != routes::Support::SUPPORTED) return settings;
  settings["NRIndependentFGBackend"] = choice->route.backend;
  if (choice->Streamline()) settings["NRDLSSMFGModel"] = choice->route.model;
  settings[choice->Streamline() ? "NRDLSSMFGMultiplier" : "NRIndependentXeFGFrames"] = choice->SavedRate();
  settings[choice->Streamline() ? "NRDLSSMFGDynamic" : "NRIndependentXeFGDynamic"] = static_cast<uint32_t>(choice->dynamic);
  return settings;
}

}  // namespace renodx::addons::dlss5::pipeline_preset
