/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../fg_route_disk.hpp"
#include "../fg_route_demand.hpp"

namespace fg_route_tests {

template <class Check>
void CheckRawCompatibility(Check check) {
  using namespace renodx::addons::dlss5::fg_route_config;
  {
    namespace routes = renodx::addons::dlss5::fg_route_recommendation;
    namespace demand = renodx::addons::dlss5::fg_route_demand;
    const Raw raw{{"NRIndependentVFGMultiplier", "4"}, {"NRDLSSMFGMultiplier", "2"}};
    const routes::Capability yes{routes::Support::SUPPORTED, routes::Reason::NONE, 5, routes::Support::SUPPORTED};
    const routes::RouteCapabilities actual{.streamline = yes, .nexus = yes};
    const auto algorithm = routes::Algorithm::VFG;
    const Route prior{.backend = 3, .model = 1};
    const auto wanted = demand::Read(raw, prior, algorithm).demand;
    const auto compatible = demand::RecommendationCapabilities(raw, prior, algorithm, actual);
    check(routes::Recommend(algorithm, compatible, wanted).method == routes::Method::NEXUS
              && routes::Check(algorithm, routes::Method::STREAMLINE, actual, demand::ForMethod(raw, algorithm, routes::Method::STREAMLINE)).support == routes::Support::SUPPORTED,
          "recommendation keeps the saved VFG 4x and SL 2x groups separate; explicit Streamline remains available");
  }
  {
    Raw source{{"NRIndependentFGBackend", "0"}, {"NRIndependentVFGMultiplier", "8"}};
    source[PENDING_EDIT] = PendingEdit(source, 2, "current-game");
    const auto reload = Decode(source, "current-game");
    check(reload.pending_algorithm == 2 && reload.route.backend == 0
              && source.at("NRIndependentVFGMultiplier") == "8", "a pending VFG selection survives a cold load without forcing a route or rate");
    check(!Decode(source, "other-game").pending_algorithm, "another executable cannot inherit an unfinished selection");
    for (const auto* field : {"NRIndependentFGBackend", "NRFrameGenerationInput", "NRDLSSMFGModel",
                              "NRIndependentVFGMultiplier"}) {
      auto changed = source;
      changed[field] = "1";
      check(!Decode(changed, "current-game").pending_algorithm && SupersededPendingEdit(changed, "current-game")
                && !SupersededPendingEdit(changed, "other-game"), "only the owning executable retires an externally superseded edit");
    }
    source["NRIndependentFG"] = "1";
    check(Decode(source, "current-game").pending_algorithm == 2 && !SupersededPendingEdit(source, "current-game"),
          "enabling FG preserves the algorithm selected before enabling");
    source.erase(PENDING_EDIT);
    check(!Decode(source, "current-game").pending_algorithm, "canceling pending selection preserves the last committed method");
  }
  Raw raw{{"NRIndependentFGBackend", "2"}, {"NRDLSSMFGModel", "0"}, {"NRDLSSMFGDynamic", "1"},
          {"NRIndependentXeFGStreamline", "1"}, {"NRIndependentVFGPreferDriverPacing", "1"}};
  check(Decode(raw).route.backend == 2 && !Decode(raw).legacy_xefg_streamline, "B=2 always preserves independent VFG");
  raw["NRIndependentFGBackend"] = "1";
  raw["NRIndependentXeFGFrames"] = "3";
  raw["NRIndependentXeFGDynamic"] = "1";
  raw["NRIndependentXeFGDynamicMaxMultiplier"] = "5";
  raw["NRIndependentXeLLOutputFps"] = "116";
  raw["NRDLSSMFGMultiplier"] = "6";
  auto intent = Decode(raw);
  check(intent.legacy_xefg_streamline && intent.candidate.multiplier == 4 && intent.candidate.dynamic
            && intent.candidate.dynamic_maximum == 5 && intent.candidate.limit_fps == 0,
        "legacy MFG candidate uses XeFG generated count and never copies XeLL or dormant MFG values");
  raw["NRIndependentFGOutputFps"] = "110";
  check(Decode(raw).candidate.limit_fps == 110, "explicit active software limit is representable by Reflex");
  raw["NRStreamlineLimiter"] = "0";
  check(Decode(raw).candidate.limit_fps == 0 && Decode(raw).candidate.limiter_present,
        "explicit Reflex zero suppresses inheritance");
  raw.erase("NRStreamlineLimiter");
  raw["NRIndependentXeFGDynamicTargetLimit"] = "1";
  raw["NRIndependentFGDynamicTargetFps"] = "119";
  check(Decode(raw).candidate.linked_limit_fps == 119 && Decode(raw).candidate.limit_fps == 0,
        "software target needs output-owner confirmation before becoming a hard limit");
  const auto linked = Decode(raw).candidate;
  check(WithVerifiedLinkedLimit(linked, 119, true, true).limit_fps == 119
            && !WithVerifiedLinkedLimit(linked, 116, true, true).limit_fps
            && !WithVerifiedLinkedLimit(linked, 119, false, true).limit_fps
            && !WithVerifiedLinkedLimit(linked, 119, true, false).limit_fps,
        "only a linked receipt for the same cap without external competition transfers a dynamic output limit");
  raw["NRIndependentFGBackend"] = "3";
  check(Decode(raw).explicit_route && !Decode(raw).legacy_xefg_streamline, "explicit MFG cannot use legacy fallback");
  check(!Decode({}).explicit_route && Decode({{"NRDLSSMFGModel","1"}}).explicit_route
            && !Decode({{"NRIndependentFGBackend","2.5"},{"NRDLSSMFGModel","1"}}).explicit_route,
        "missing, explicit and malformed route IDs remain distinct");
  const Raw before{{"NRIndependentFGBackend","2"}};
  Raw selected = before;
  Overlay(&selected, {{"NRIndependentFGBackend","3"}, {"NRDLSSMFGModel","2"}});
  check(MayWrite(before, selected, {.raw=before,.writable=true}, ROUTE, 9)
            && !MayWrite(before, selected, {.raw={{"NRIndependentFGBackend","0"}},.writable=true}, ROUTE, 9)
            && !MayWrite(before, selected, {.raw={{"ConfigVersion","42"}},.writable=true}, ROUTE, 9)
            && !MayWrite(before, selected, {.raw=before,.writable=false}, ROUTE, 9),
        "unflushed own edits are allowed; external, future and read-only files are protected");
}

}  // namespace fg_route_tests
