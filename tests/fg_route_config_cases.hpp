/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../fg_route_disk.hpp"
#include "../fg_route_demand.hpp"
#include "../temporal/frayxel_configuration.hpp"

namespace fg_route_tests {

template <class Check>
void CheckRawCompatibility(Check check) {
  using namespace renodx::addons::dlss5::fg_route_config;
  {
    namespace input = renodx::addons::dlss5::fg::input;
    const Raw empty;
    check(Decode(empty).input == input::Request::AUTO && !empty.contains(input::kKey),
          "missing input requests automatic admission without writing a key");
    for (uint32_t i = 0; i <= input::kLastSource; ++i) {
      const Raw manual{{input::kKey, std::to_string(i)}};
      check(Decode(manual).input == static_cast<input::Request>(i), "old input values stay explicit");
      check(input::InitialSource(Decode(manual).input) == static_cast<input::Source>(i),
            "explicit input keeps its active source");
    }
    namespace panel = renodx::addons::dlss5::ui::independent_fg_panel;
    panel::Settings settings;
    settings.ObserveInput(input::Request::AUTO, input::Request::AUTO, true);
    check(!settings.input.NeedsRestart() && std::string_view(panel::InputLabel(input::ReadRequest(settings.input.requested))) == "Auto",
          "automatic admission reports the saved request without prompting for a restart");
    settings.ObserveInput(input::Request::AUTO, input::Request::NEXUS, true);
    check(settings.input.NeedsRestart(), "a manual override differs from an automatic choice of the same protocol");
    settings.ObserveInput(input::Request::NEXUS, input::Request::AUTO, true);
    check(!settings.input.NeedsRestart(), "a disabled hook route cannot change the saved Auto request at startup");
    settings.input.adopted.reset();
    settings.ObserveInput(input::Request::NEXUS, input::Request::AUTO, true);
    check(settings.input.NeedsRestart(), "restoring automatic startup differs from a manual request");
    const Raw automatic{{input::kKey, "5"}};
    check(Decode(automatic).input == input::Request::AUTO, "input 5 round-trips as Auto");
    check(Decode({{input::kKey, "5.0"}}).input == input::Request::NEXUS,
          "invalid legacy input cannot authorize automatic ownership");
    check(PendingEdit(empty, 0, "game") != PendingEdit(automatic, 0, "game"),
          "pending edit distinguishes a missing input from explicitly saved Auto");
  }
  {
    namespace input = renodx::addons::dlss5::fg::input;
    using enum input::Source;
    input::Router routing;
    routing.Configure(input::Request::AUTO);
    const bool was_visible = (input::available.load() & (1u << static_cast<uint32_t>(DLSS_G))) != 0;
    input::Expose(DLSS_G);
    check(routing.Selected() == NEXUS && !routing.AutomaticAdmitted() && !routing.Begin(DLSS_G, 0, 11, 12),
          "exposure alone cannot select an automatic route or suppress a writer");
    input::Expose(DLSS_G, was_visible);
    check(!routing.AdoptAutomatic({.source = DLSS_G, .frontend = 10, .window = 11}),
          "a swapchain candidate is not an admitted native route");
    check(!routing.AdoptAutomatic({.frontend = 10, .window = 11, .game_owned = true})
              && !routing.AdoptAutomatic({.frontend = 10, .window = 11, .context = 0u}),
          "an independent input cannot claim a game receiver or borrow a viewport");
    const input::AutomaticAdmission original{.source = DLSS_G, .frontend = 10, .window = 11,
                                             .native_output = 12, .game_owned = true};
    check(routing.AdoptAutomatic(original) && routing.AutomaticAdmitted()
              && routing.Adopted() == DLSS_G && routing.Adopted(12) == DLSS_G
              && routing.Adopted(0) == NEXUS && routing.Adopted(13) == NEXUS
              && routing.AutomaticGameOwner(10) && !routing.AutomaticGameOwner(13),
          "only a matching output can display the observed protocol");
    check(routing.Selected() == NEXUS && routing.FactorySource() == NEXUS
              && routing.ForFrontend(10) == NEXUS && routing.ForFrontend(13) == NEXUS,
          "a passive observer cannot authorize SDK interception, factory reentry or game tags on another window");
    check(!routing.Begin(DLSS_G, 0, 11, 12) && !routing.Current(),
          "automatic observation cannot ask an existing game writer to yield");
    routing.Detach(10, true);
    check(routing.AutomaticGameOwner(10) && !routing.AdoptAutomatic(original),
          "resize cannot switch protocols within the same frontend");
    routing.Detach(10);
    check(routing.Selected() == NEXUS && !routing.AutomaticGameOwner(10) && !routing.AutomaticAdmitted(),
          "destroy clears the adopted input");
    const input::AutomaticAdmission handoff{.source = DLSS_G, .frontend = 10, .window = 11,
                                            .native_output = 12, .context = 0u};
    check(routing.AdoptAutomatic(handoff) && routing.ForFrontend(10) == DLSS_G
              && routing.ForFrontend(13) == NEXUS && routing.FactorySource() == NEXUS,
          "an exact authorized context admits a handoff only for its own frontend");
    check(!routing.Begin(DLSS_G, 1, 11, 12) && !routing.Begin(DLSS_G, 0, 11, 13),
          "a wrong viewport or native output cannot yield");
    const auto ticket = routing.Begin(DLSS_G, 0, 11, 12);
    check(static_cast<bool>(ticket), "Streamline viewport zero is a valid, confirmed context");
    routing.Complete(ticket, true, true);
    check(routing.Current() == ticket, "only successful yield activates the input lease");
    routing.Forget(DLSS_G, 0);
    check(!routing.Current() && !routing.Begin(DLSS_G, 0, 11, 12),
          "a destroyed context cannot regain an automatic output lease by reusing its identity");
    routing.Detach(10);
    const input::AutomaticAdmission independent{.frontend = 20, .window = 21};
    check(routing.AdoptAutomatic(independent) && routing.AutomaticAdmitted() && !routing.AdoptAutomatic(original),
          "an admitted independent output cannot change to a late provider");
    routing.Configure(input::Request::FSR_FG);
    check(routing.Selected() == FSR_FG && routing.FactorySource() == FSR_FG && !routing.AdoptAutomatic(original),
          "automatic evidence cannot replace a manual request");
    routing.Attach(20, 21);
    check(static_cast<bool>(routing.Begin(FSR_FG, 22, 21)), "the existing manual route remains usable");
  }
  {
    namespace routes = renodx::addons::dlss5::fg_route_recommendation;
    namespace demand = renodx::addons::dlss5::fg_route_demand;
    const auto read = [&](const Raw& raw) {
      return demand::Read(raw, Decode(raw).route, routes::Algorithm::FRAYXEL).demand;
    };
    const auto fresh = read({});
    check(fresh.dynamic && fresh.implicit_dynamic && !fresh.software_auto && fresh.multiplier == 0,
          "missing rate group defaults to native Auto, not software Auto");
    for (const auto raw : {Raw{{"NRDLSSMFGDynamic","0"}}, Raw{{"NRDLSSMFGMultiplier","3"}},
                           Raw{{"NRDLSSMFGDynamic","bad"}}, Raw{{"NRDLSSMFGDynamicTarget","120"}}}) {
      const auto old = read(raw);
      check(!old.dynamic && !old.implicit_dynamic, "saved historical/invalid rate never silently opts into Auto");
    }
    const auto explicit_dynamic = read({{"NRDLSSMFGDynamic","1"}});
    check(explicit_dynamic.dynamic && !explicit_dynamic.implicit_dynamic, "explicit dynamic remains a requirement");
    check(!MfgRate({{"NRIndependentFGBackend","1"},{"NRIndependentXeFGStreamline","1"}}).implicit_auto,
          "legacy XeFG transition retains its own mode");
    for (const auto support : {routes::Support::UNSUPPORTED, routes::Support::UNKNOWN, routes::Support::SUPPORTED}) {
      const routes::RouteCapabilities caps{.streamline={routes::Support::SUPPORTED,routes::Reason::NONE,1,support}};
      const auto selected=routes::Check(routes::Algorithm::FRAYXEL,routes::Method::STREAMLINE,caps,fresh);
      check(selected.support==routes::Support::SUPPORTED && selected.multiplier==2,
            "implicit Auto keeps confirmed fixed 2x Streamline even without confirmed native Dynamic");
      const auto explicit_choice=routes::Check(routes::Algorithm::FRAYXEL,routes::Method::STREAMLINE,caps,explicit_dynamic);
      check(explicit_choice.support==support,"explicit dynamic still respects actual support");
    }
  }
  {
    namespace routes = renodx::addons::dlss5::fg_route_recommendation;
    namespace demand = renodx::addons::dlss5::fg_route_demand;
    const Raw raw{{"NRIndependentFGBackend", "3"}, {"NRDLSSMFGModel", "3"}, {"NRDLSSMFGDynamic", "1"},
                  {"NRDLSSMFGDynamicMaximum", "6"}, {"NRIndependentFGFrayxelQuality", "2"}};
    const auto route = Decode(raw);
    check(route.explicit_route && route.route == Route{3, 3}
              && Number(raw, "NRIndependentFGFrayxelQuality", 0, 2) == 2
              && Groups("NRIndependentFGFrayxelQuality") == MFG,
          "Frayxel keeps its append-only saved ID and quality in the MFG transaction");
    const auto wanted = demand::Read(raw, route.route, routes::Algorithm::FRAYXEL);
    constexpr auto fallback = renodx::addons::dlss5::temporal_backend::frayxel::DEFAULT_HUD_PROTECTION;
    constexpr const char* hud_key = "NRIndependentFGFrayxelHudProtection";
    check(Number(raw, hud_key, 0, 1).value_or(fallback) == 0u, "absent enhancement keeps the light default");
    auto legacy = raw;
    legacy[hud_key] = "1";
    check(Number(legacy, hud_key, 0, 1).value_or(fallback) == 1u,
          "explicit legacy enhancement is not replaced by the new default");
    auto toggled = raw;
    toggled["NRIndependentFGFrayxelHudProtection"] = "0";
    check(Groups("NRIndependentFGFrayxelHudProtection") == MFG
              && Number(toggled,"NRIndependentFGFrayxelHudProtection",0,1) == 0
              && Decode(toggled).route == route.route
              && PendingEdit(toggled, 2, "owner") == PendingEdit(raw, 2, "owner"),
          "Frayxel live HUD preference belongs to MFG without changing route or pending handoff identity");
    toggled["NRIndependentFGFrayxelHudProtection"] = "2";
    check(!Number(toggled,"NRIndependentFGFrayxelHudProtection",0,1), "invalid HUD preference rejected");
    check(wanted.demand.dynamic && wanted.demand.multiplier == 6 && !wanted.independent,
          "Frayxel uses the shared native dynamic rate rather than software Auto");
  }
  {
    namespace routes = renodx::addons::dlss5::fg_route_recommendation;
    namespace demand = renodx::addons::dlss5::fg_route_demand;
    const Raw raw{{"NRIndependentVFGMultiplier", "4"}, {"NRDLSSMFGMultiplier", "2"}};
    const routes::Capability yes{routes::Support::SUPPORTED, routes::Reason::NONE, 5, routes::Support::SUPPORTED};
    const routes::RouteCapabilities actual{.streamline = yes, .nexus = yes};
    const auto algorithm = routes::Algorithm::VFG;
    const Route prior{.backend = 2, .model = 1};
    const auto wanted = demand::Read(raw, prior, algorithm).demand;
    const auto compatible = demand::RecommendationCapabilities(raw, prior, algorithm, actual);
    check(routes::Recommend(algorithm, compatible, wanted).method == routes::Method::NEXUS
              && routes::Check(algorithm, routes::Method::STREAMLINE, actual, demand::ForMethod(raw, algorithm, routes::Method::STREAMLINE)).support == routes::Support::SUPPORTED,
          "recommendation keeps the saved VFG 4x and SL 2x groups separate; explicit Streamline remains available");
  }
  {
    namespace routes = renodx::addons::dlss5::fg_route_recommendation;
    namespace demand = renodx::addons::dlss5::fg_route_demand;
    // Reproduce switching from XeSS SL to VFG SL with a dormant VFG software
    // Auto group, then reading the unfinished selection at cold startup.
    Raw raw{{"NRIndependentFGBackend", "3"}, {"NRDLSSMFGModel", "1"},
            {"NRDLSSMFGMultiplier", "3"}, {"NRIndependentVFGMultiplier", "3"},
            {"NRIndependentVFGDynamic", "1"}, {"NRIndependentXeFGFrames", "2"}};
    const auto prior = Decode(raw).route;
    const auto vfg = routes::Algorithm::VFG;
    const auto wanted = demand::Read(raw, prior, vfg);
    check(!wanted.independent && wanted.demand.multiplier == 3 && !wanted.demand.software_auto
          && demand::Matches(raw, prior, vfg, routes::Method::STREAMLINE),
          "SL model switch keeps shared fixed rate instead of dormant VFG software Auto");
    const routes::Capability yes{routes::Support::SUPPORTED, routes::Reason::NONE, 5, routes::Support::SUPPORTED};
    const routes::RouteCapabilities unknown_sl{.nexus = yes};
    auto best = routes::Recommend(vfg, unknown_sl, wanted.demand);
    check(best.method == routes::Method::STREAMLINE && best.support == routes::Support::UNKNOWN,
          "unobserved target SL capability remains a pending recommendation, not a lower saved route");
    const routes::RouteCapabilities confirmed_sl{.streamline = yes, .nexus = yes};
    best = routes::Recommend(vfg, demand::RecommendationCapabilities(raw, prior, vfg, confirmed_sl), wanted.demand);
    check(best.method == routes::Method::STREAMLINE && best.support == routes::Support::SUPPORTED,
          "supported target SL wins when switching models");
    raw[PENDING_EDIT] = PendingEdit(raw, 2, "current-game");
    const auto restart = Decode(raw, "current-game");
    check(restart.pending_algorithm == 2 && demand::Matches(raw, restart.route, vfg, routes::Method::STREAMLINE),
          "cold startup preserves the selected algorithm and SL trial routing");
    Overlay(&raw, {{PENDING_EDIT, std::nullopt}, {"NRIndependentFGBackend", "3"}, {"NRDLSSMFGModel", "2"}});
    const auto completed = Decode(raw, "current-game");
    check(completed.explicit_route && !completed.pending_algorithm && completed.route == Route{3,2}
          && raw.at("NRIndependentVFGDynamic") == "1",
          "saved VFG SL survives reload and retains independent software Auto");
    raw["NRIndependentFGBackend"] = "2";
    const auto local = demand::Read(raw, Decode(raw).route, vfg);
    check(local.independent && local.demand.software_auto,
          "explicit independent VFG continues using its own software Auto group");
  }
  {
    namespace rec = renodx::addons::dlss5::fg_route_recommendation;
    namespace demand = renodx::addons::dlss5::fg_route_demand;
    const Raw raw{{"NRIndependentFGBackend", "3"}, {"NRDLSSMFGModel", "2"},
                  {"NRDLSSMFGMultiplier", "3"}, {"NRIndependentXeFGFrames", "2"},
                  {"NRIndependentXeFGDynamic", "0"}};
    const auto route = Decode(raw).route;
    const auto wanted = demand::Read(raw, route, rec::Algorithm::XESS).demand;
    const rec::Capability supported{rec::Support::SUPPORTED, rec::Reason::NONE, 5, rec::Support::SUPPORTED};
    const rec::RouteCapabilities confirmed{supported, supported, supported, {}};
    const auto eligible = demand::RecommendationCapabilities(raw, route, rec::Algorithm::XESS, confirmed);
    check(rec::Check(rec::Algorithm::XESS, rec::Method::INTEL_SDK, eligible, wanted).support == rec::Support::SUPPORTED
              && rec::Check(rec::Algorithm::XESS, rec::Method::NEXUS, eligible, wanted).support == rec::Support::SUPPORTED
              && rec::Recommend(rec::Algorithm::XESS, eligible, wanted).method == rec::Method::STREAMLINE,
          "XeSS prefers confirmed Streamline even when both independent writers can preserve the exact same rate");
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
