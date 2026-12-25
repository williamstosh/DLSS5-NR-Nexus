/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "fg_route_config.hpp"
#include "fg_route_recommendation.hpp"

namespace renodx::addons::dlss5::fg_route_demand {

struct Selection {
  fg_route_recommendation::Demand demand;
  bool independent = false;
};

inline Selection Read(const fg_route_config::Raw& raw, fg_route_config::Route route,
                      fg_route_recommendation::Algorithm algorithm) {
  using fg_route_config::Number;
  using fg_route_recommendation::Algorithm;
  if (algorithm == Algorithm::FSR) return {{2}};
  const bool xe = algorithm == Algorithm::XESS;
  const bool vfg = algorithm == Algorithm::VFG;
  const auto count = Number(raw, "NRIndependentXeFGFrames", 1, 5);
  const auto local_fixed = (xe ? (count ? std::optional(*count + 1) : std::nullopt)
                               : Number(raw, "NRIndependentVFGMultiplier", 2, 8));
  const auto local_auto = Number(raw, xe ? "NRIndependentXeFGDynamic" : "NRIndependentVFGDynamic", 0, 1);
  // All models in B=3 share the active SL rate group. Dormant independent
  // Auto/fixed settings must not redirect a model switch to another writer.
  if ((xe || vfg) && route.backend != 3) {
    const bool dynamic = local_auto.value_or(0) != 0;
    const auto maximum = Number(raw, xe ? "NRIndependentXeFGDynamicMaxMultiplier" : "NRIndependentVFGDynamicMaxMultiplier",
                                2, xe ? 6u : 8u);
    return {{dynamic ? maximum.value_or(0) : local_fixed.value_or(0), dynamic, dynamic}, true};
  }
  const auto preference = fg_route_config::MfgRate(raw);
  return {{Number(raw, preference.dynamic ? "NRDLSSMFGDynamicMaximum" : "NRDLSSMFGMultiplier", 2, 6).value_or(0),
           preference.dynamic, false, preference.implicit_auto}};
}

inline fg_route_recommendation::Demand ForMethod(const fg_route_config::Raw& raw, fg_route_recommendation::Algorithm algorithm,
                                               fg_route_recommendation::Method method) {
  const uint32_t family = (algorithm == fg_route_recommendation::Algorithm::VFG ? 2u
      : algorithm == fg_route_recommendation::Algorithm::FRAYXEL ? 3u : 1u);
  return Read(raw, {.backend = (method == fg_route_recommendation::Method::STREAMLINE ? 3u : family), .model = family}, algorithm).demand;
}

// A recommendation may compare two writers, but neither adopts the other's controls.
inline bool Matches(const fg_route_config::Raw& raw, fg_route_config::Route prior,
                    fg_route_recommendation::Algorithm algorithm, fg_route_recommendation::Method method,
                    uint32_t current_max_generated = 0) {
  using namespace fg_route_recommendation;
  const auto wanted = Read(raw, prior, algorithm);
  const bool local = method != Method::STREAMLINE;
  if (wanted.independent == local || wanted.demand.implicit_dynamic) return true;
  const auto effective = ForMethod(raw, algorithm, method);
  if (wanted.demand.software_auto && !local) return false;
  if (wanted.demand.dynamic != effective.dynamic) return false;
  if (effective.dynamic) {
    if (wanted.demand.multiplier && wanted.demand.multiplier != effective.multiplier) return false;
    const auto target = [&](bool independent) {
      return fg_route_config::Number(raw, independent ? "NRIndependentFGDynamicTargetFps" : "NRDLSSMFGDynamicTarget",
                                     0, independent ? 1'000'000u : 1000u).value_or(0);
    };
    return target(local) == target(!local);
  }
  if (!wanted.demand.multiplier) return true;
  if (effective.multiplier) return effective.multiplier == wanted.demand.multiplier;
  if (local) return wanted.demand.multiplier == 2;
  // The implicit SL default is 3x, bounded to 2x on a device with one generated slot.
  if (!current_max_generated) return wanted.demand.multiplier == 2 || wanted.demand.multiplier == 3;
  return wanted.demand.multiplier == (current_max_generated == 1 ? 2u : 3u);
}

// The ordinary selector may recommend only a method that can keep both saved rate groups intact.
inline fg_route_recommendation::RouteCapabilities RecommendationCapabilities(
    const fg_route_config::Raw& raw, fg_route_config::Route prior, fg_route_recommendation::Algorithm algorithm,
    fg_route_recommendation::RouteCapabilities caps) {
  using namespace fg_route_recommendation;
  if (algorithm != Algorithm::XESS && algorithm != Algorithm::VFG) return caps;
  const auto limit = caps.streamline.max_generated;
  const auto check = [&](Method method, Capability& cell) {
    if (!Offers(algorithm, method) || cell.support == Support::UNSUPPORTED) return;
    if (!Matches(raw, prior, algorithm, method, limit)) {
      cell = {Support::UNSUPPORTED, Reason::MULTIPLIER};
      return;
    }
    const auto target = Check(algorithm, method, caps, ForMethod(raw, algorithm, method));
    if (target.support != Support::SUPPORTED) cell = {target.support, target.reason};
  };
  check(Method::STREAMLINE, caps.streamline);
  check(Method::INTEL_SDK, caps.intel_sdk);
  check(Method::NEXUS, caps.nexus);
  return caps;
}

}  // namespace renodx::addons::dlss5::fg_route_demand
