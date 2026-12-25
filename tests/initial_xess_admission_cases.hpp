/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../fg_route_demand.hpp"
#include "../temporal/xefg_streamline_admission.hpp"
#include "../temporal/dlss_mfg_live_rate.hpp"
#include "../temporal/vfg_generator_dx12_abi.hpp"

namespace initial_xess_admission_cases {

template <class Check>
void Run(Check&& check) {
  using namespace renodx::addons::dlss5;
  using Admission = temporal_backend::standalone_xefg::streamline::InitialXeSSAdmission;
  using Reason = Admission::Reason;
  using Result = sl::Result;
  namespace rate = temporal_backend::dlss_mfg;
  constexpr rate::DynamicOptions auto_default{true, 0, 0};
  check(rate::ResolveNativeDynamicIntent(auto_default, true, true) == auto_default
      && rate::ResolveNativeDynamicIntent(auto_default, true, std::nullopt) == auto_default,
      "known supported and unknown implicit Auto retain the native request");
  check(rate::ResolveNativeDynamicIntent(auto_default, true, false) == rate::DynamicOptions{},
      "known unsupported implicit Auto uses the actual fixed writer rather than on-demand generation");
  check(rate::ResolveNativeDynamicIntent({true, 90, 4}, false, false) == rate::DynamicOptions{true, 90, 4},
      "an explicit native Dynamic request keeps its refusal feedback");
  using fg_route_config::Decode;
  using fg_route_config::AUTO_NATIVE_MD;
  check(Decode({}).ImplicitVfg(), "unobserved native guides use the color-only VFG default");
  check(Decode({{AUTO_NATIVE_MD, "1"}}).ImplicitXeSS(), "confirmed game or add-on M/D selects XeSS");
  check(Decode({{"NRTemporalGuideEstimation", "1"}}).ImplicitVfg(), "estimated M/D does not imply game motion/depth");
  check(Decode({{AUTO_NATIVE_MD, "invalid"}}).ImplicitVfg(), "invalid evidence does not impersonate native M/D");
  check(Decode({}, {}, true).ImplicitXeSS(), "confirmed unavailable VFG allows XeSS instead");
  check(Decode({{"NRIndependentFGBackend", "3"}, {"NRDLSSMFGModel", "2"}, {AUTO_NATIVE_MD, "1"}}, {}, true).route.model == 2,
        "VFG unavailability or native guides do not override an explicit VFG decision");
  check(Decode({{"NRIndependentFGBackend", "3"}}).route.model == 1,
        "historical explicit B=3 with absent M keeps its prior XeSS meaning");
  check(Decode({{"NRFrameGenerationInput","1"}}).ImplicitXeSS(), "explicit game protocol excludes color-only VFG");
  namespace vfg = temporal_backend::vfg::internal;
  check(!vfg::SupportsModelComputeCapability(7,5) && !vfg::SupportsModelComputeCapability(8,6)
      && vfg::SupportsModelComputeCapability(8,9) && vfg::SupportsModelComputeCapability(12,0),
        "default adapter admission and actual generator share the same compute-capability requirement");
  using fg_route_config::UsesImplicitXeSSEstimation;
  fg_route_config::Raw fallback{{"NRIndependentFG", "1"}};
  check(UsesImplicitXeSSEstimation(fallback, Decode(fallback, {}, true), true),
        "VFG-excluded active FG with absent optical-flow preference uses the existing estimates");
  check(!UsesImplicitXeSSEstimation(fallback, Decode(fallback), false)
      && !UsesImplicitXeSSEstimation({}, Decode({}, {}, true), true),
        "compatible VFG or disabled FG does not enable estimation");
  fallback["NRTemporalGuideEstimation"] = "0";
  check(!UsesImplicitXeSSEstimation(fallback, Decode(fallback, {}, true), true),
        "explicit optical-flow Off is not overridden");
  fallback["NRTemporalGuideEstimation"] = "1";
  check(!UsesImplicitXeSSEstimation(fallback, Decode(fallback, {}, true), true),
        "explicit optical-flow On already follows its existing route");
  fallback["NRIndependentFG"] = "2";
  for (const auto* setting : {"0", "1"}) {
    fallback["NRTemporalGuideEstimation"] = setting;
    check(!UsesImplicitXeSSEstimation(fallback, Decode(fallback, {}, true), true),
          "native-only request preserves explicit estimation preference");
  }
  fallback.erase("NRTemporalGuideEstimation");
  check(!UsesImplicitXeSSEstimation(fallback, Decode(fallback, {}, true), true),
        "native-only request does not silently start estimation");
  check(!fg_route_config::AllowsEstimatedFgRequest(0) && fg_route_config::AllowsEstimatedFgRequest(1)
        && !fg_route_config::AllowsEstimatedFgRequest(2),
        "native-only FG cannot consume estimated guides even when NR uses optical flow");
  using fg_route_recommendation::SelectImplicitOutputModel;
  using fg_route_recommendation::VfgAdapterAdmissions;
  using DeviceSupport = fg_route_recommendation::Support;
  for (bool a_first : {false, true}) {
    VfgAdapterAdmissions adapters;
    const uint64_t a = 11, b = 22;
    adapters.Remember(a_first ? a : b, a_first ? DeviceSupport::UNSUPPORTED : DeviceSupport::SUPPORTED);
    adapters.Remember(a_first ? b : a, a_first ? DeviceSupport::SUPPORTED : DeviceSupport::UNSUPPORTED);
    check(SelectImplicitOutputModel(true, 2, adapters.Find(a)).model == 1
        && SelectImplicitOutputModel(true, 2, adapters.Find(b)).model == 2,
        "adapter order never changes another output's implicit model");
    adapters.Remember(33, DeviceSupport::UNKNOWN);
    check(SelectImplicitOutputModel(true, 2, adapters.Find(33)).model == 2,
        "unknown adapter preserves requested default");
    adapters.Remember(33, DeviceSupport::UNSUPPORTED);
    check(SelectImplicitOutputModel(true, 2, adapters.Find(33)).vfg_fallback
        && SelectImplicitOutputModel(false, 2, adapters.Find(33)).model == 2
        && SelectImplicitOutputModel(true, 2, adapters.Find(b)).model == 2,
        "a later matched unsupported adapter selects only its own implicit XeSS choice");
  }
  fg_route_config::AutoNativeMdSaveState saves;
  check(saves.Begin(10, 1) && !saves.Begin(11, 1),
        "one pending recommendation while profile worker owns the save");
  saves.Finish(false, 20);
  check(!saves.Begin(1019, 1) && saves.Begin(1020, 1),
        "queue rejection and asynchronous cancellation release for a bounded idle retry");
  saves.Skip(2);
  check(!saves.Begin(2020, 2) && saves.Begin(2020, 3),
        "explicit or already saved route skipped until a new settings revision");
  saves.Finish(true, 2021);
  check(saves.Begin(2021, 4), "successful worker completion permits verifying the saved route");
  saves.Skip(4);
  check(!saves.Begin(5000, 4), "stable persisted hint does not cause repeated checks");
  const fg_route_recommendation::NativeMdEvidence game_proof{
      .motion = 1, .depth = 2, .color = 3, .motion_device = 7, .depth_device = 7, .output_device = 7,
      .matched_output = true, .valid_motion = true, .valid_depth = true};
  check(game_proof.Confirmed(), "successful matched native M+D qualifies");
  auto unrelated = game_proof;
  unrelated.matched_output = false;
  check(!unrelated.Confirmed(), "unmatched game output cannot recommend XeSS");
  auto mismatched_device = game_proof;
  mismatched_device.depth_device = 8;
  check(!mismatched_device.Confirmed(), "auxiliary device depth cannot recommend XeSS");
  auto rgba = game_proof;
  rgba.valid_motion = false;
  check(!rgba.Confirmed(), "non-motion format cannot recommend XeSS");
  auto estimated = game_proof;
  estimated.motion = 0;
  check(!estimated.Confirmed(), "missing native motion cannot recommend XeSS");
  auto duplicated = game_proof;
  duplicated.depth = duplicated.motion;
  check(!duplicated.Confirmed(), "two aliases of one image cannot recommend XeSS");
  check(fg_route_config::MfgRate({{AUTO_NATIVE_MD,"1"}}).implicit_auto
      && fg_route_config::MfgRate({}).implicit_auto,
        "new route evidence preserves native Dynamic Auto default");
  check(!fg_route_config::Decode({{"NRIndependentFGBackend", "3"}}).ImplicitXeSS()
        && !fg_route_config::Decode({{"NRDLSSMFGModel", "1"}}).ImplicitXeSS(),
        "explicit B3 or M1 is not the implicit candidate even when numerically identical");
  check(!fg_route_config::Decode({{"NRIndependentFGBackend", "1"}, {"NRIndependentXeFGStreamline", "1"}}).ImplicitXeSS(),
        "legacy handoff is separate from first-time XeSS admission");
  check(Admission::DeviceExcluded(Result::eErrorAdapterNotSupported)
        && Admission::DeviceExcluded(Result::eErrorFeatureNotSupported)
        && !Admission::DeviceExcluded(Result::eErrorNGXFailed)
        && !Admission::DeviceExcluded(Result::eErrorNotInitialized)
        && !Admission::DeviceExcluded(Result::eOk), "only typed device or runtime exclusions select another presenter");

  using fg_route_recommendation::Algorithm;
  using fg_route_recommendation::Method;
  const fg_route_config::Route fsr{0, 0}, xess_sl{3, 1};
  fg_route_config::Raw groups{{"NRDLSSMFGMultiplier", "3"}, {"NRIndependentVFGMultiplier", "8"}};
  check(fg_route_demand::Read(groups, fsr, Algorithm::VFG).demand.multiplier == 8
      && !fg_route_demand::Matches(groups, fsr, Algorithm::VFG, Method::STREAMLINE)
      && fg_route_demand::Matches(groups, fsr, Algorithm::VFG, Method::NEXUS),
      "cold VFG selection preserves its 8x, not the other MFG group's 3x");
  groups["NRIndependentVFGDynamic"] = "1";
  groups["NRIndependentVFGDynamicMaxMultiplier"] = "7";
  const auto switched = fg_route_demand::Read(groups, xess_sl, Algorithm::VFG);
  check(!switched.independent && !switched.demand.dynamic && !switched.demand.software_auto
      && switched.demand.multiplier == 3
      && fg_route_demand::Matches(groups, xess_sl, Algorithm::VFG, Method::STREAMLINE)
      && !fg_route_demand::Matches(groups, xess_sl, Algorithm::VFG, Method::NEXUS),
      "switching models in B3 retains the active Streamline group, not dormant independent Auto");
  const fg_route_config::Route vfg_nexus{2, 0};
  const auto local = fg_route_demand::Read(groups, vfg_nexus, Algorithm::VFG);
  const auto independent_method = fg_route_demand::ForMethod(groups, Algorithm::VFG, Method::NEXUS);
  check(local.independent && local.demand.dynamic && local.demand.software_auto && local.demand.multiplier == 7
      && independent_method.dynamic && independent_method.software_auto && independent_method.multiplier == 7
      && fg_route_demand::Matches(groups, vfg_nexus, Algorithm::VFG, Method::NEXUS)
      && !fg_route_demand::Matches(groups, vfg_nexus, Algorithm::VFG, Method::STREAMLINE),
      "the independent VFG software Auto and ceiling survive the model switch for an explicit B2 selection");
  groups = {{"NRDLSSMFGDynamic", "1"}, {"NRDLSSMFGDynamicMaximum", "5"}, {"NRDLSSMFGMultiplier", "2"}};
  const auto native = fg_route_demand::Read(groups, xess_sl, Algorithm::XESS);
  check(!native.independent && native.demand.dynamic && native.demand.multiplier == 5
      && !fg_route_demand::Matches(groups, xess_sl, Algorithm::XESS, Method::INTEL_SDK),
      "native Auto checks its ceiling, not its dormant fixed multiplier, and never overwrites Intel settings");
  groups = {{"NRIndependentVFGMultiplier", "2"}};
  check(fg_route_demand::Matches(groups, fsr, Algorithm::VFG, Method::STREAMLINE, 1)
      && !fg_route_demand::Matches(groups, fsr, Algorithm::VFG, Method::STREAMLINE, 5),
      "only the real two-slot-output default keeps an explicitly requested 2x without a cross-group write");
  Admission probe{.model_maximum = 5};
  DXGI_SWAP_CHAIN_DESC1 display{.Width = 1920, .Height = 1080, .SampleDesc = {1, 0}};
  sl::DLSSGState state{};
  state.numFramesToGenerateMax = 1;
  state.minWidthOrHeight = 256;
  check(probe.CheckState(state, display) == Reason::NONE, "implicit rate retains SL on a 2x-only device");
  probe.demand.multiplier = 3;
  check(probe.CheckState(state, display) == Reason::MULTIPLIER, "fixed 3x needs two generated frames");
  state.numFramesToGenerateMax = 5;
  check(probe.CheckState(state, display) == Reason::NONE, "same fixed request fits a different current device");
  probe.algorithm = Algorithm::VFG;
  probe.streamline_default = true;
  probe.demand.multiplier = 2;
  check(probe.CheckState(state, display) == Reason::MULTIPLIER, "a 3x SL default does not commit a pending VFG 2x");
  state.numFramesToGenerateMax = 1;
  check(probe.CheckState(state, display) == Reason::NONE, "this adapter bounds the same pending VFG default to 2x");
  state.numFramesToGenerateMax = 5;
  probe.algorithm = Algorithm::XESS;
  probe.streamline_default = false;
  probe.demand.multiplier = 3;
  probe.model_maximum = 1;
  check(probe.CheckState(state, display) == Reason::MULTIPLIER, "actual model capacity also bounds the request");
  probe.model_maximum = 5;
  probe.demand = {.dynamic = true};
  state.bIsDynamicMFGSupported = sl::eFalse;
  check(probe.CheckState(state, display) == Reason::DYNAMIC, "current fixed-only SL session rejects dynamic");
  const auto explicit_request = probe.demand;
  probe.demand = {.dynamic = true, .implicit_dynamic = true};
  check(probe.CheckState(state, display) == Reason::NONE, "new-install Auto retains a fixed-only Streamline session");
  probe.demand = explicit_request;
  state.bIsDynamicMFGSupported = sl::eInvalid;
  check(probe.CheckState(state, display) == Reason::NONE, "unwritten dynamic support is pending");
  state.bIsDynamicMFGSupported = sl::eTrue;
  check(probe.CheckState(state, display) == Reason::NONE, "reported dynamic support keeps SL");
  probe.demand = {.multiplier = 6};
  check(probe.CheckState(state, display) == Reason::NONE,
        "an unlocked five-slot Streamline runtime admits fixed 6x");
  probe.demand = {.multiplier = 6, .dynamic = true};
  check(probe.CheckState(state, display) == Reason::NONE,
        "an unlocked five-slot Streamline runtime admits dynamic 6x");
  probe.demand = {.multiplier = 7};
  check(probe.CheckState(state, display) == Reason::MULTIPLIER,
        "the Streamline public five-phase limit still rejects 7x");
  probe.demand = {.multiplier = 6};
  display.Width = 128;
  check(probe.CheckState(state, display) == Reason::FORMAT, "actual small window is excluded");
  display.Width = 0;
  check(probe.CheckState(state, display) == Reason::NONE, "implicit DXGI window extent is not a known undersize");
  state.numFramesToGenerateMax = 0;
  check(probe.CheckState(state, display) == Reason::DEVICE_OR_RUNTIME, "reported zero capacity excludes SL");
  state.structVersion = sl::kStructVersion1;
  check(probe.CheckState(state, display) == Reason::NONE, "legacy state has no capacity field");
  state.structVersion = sl::kStructVersion4;
  state.numFramesToGenerateMax = UINT32_MAX;
  check(probe.CheckState(state, display) == Reason::NONE, "unwritten capacity is not zero");
  check(!probe.CanSelectIndependent(true, false), "ordinary creation failure and unknown capability have no exclusion");
  probe.Exclude(Reason::DYNAMIC);
  check(!probe.CanSelectIndependent(true, false), "live game SR/NR lease delays shutdown even after a typed exclusion");
  probe.ObserveShutdown(E_FAIL);
  check(!probe.CanSelectIndependent(true, false), "failed shutdown keeps the other writer out");
  probe.ObserveShutdown(S_OK);
  auto sdk = std::make_shared<int>(), session = std::make_shared<int>();
  probe.sdk = sdk;
  probe.session = session;
  check(!probe.CanSelectIndependent(true, false), "provisional SDK and SL leases must both retire");
  sdk.reset();
  check(!probe.CanSelectIndependent(true, false), "an outstanding private session still owns admission");
  session.reset();
  check(!probe.CanSelectIndependent(false, false) && !probe.CanSelectIndependent(true, true),
        "superseded window/request or foreign writer blocks same-algorithm selection");
  check(probe.CanSelectIndependent(true, false), "fresh definitive exclusion and full retirement admit independent XeSS");
}

}  // namespace initial_xess_admission_cases
