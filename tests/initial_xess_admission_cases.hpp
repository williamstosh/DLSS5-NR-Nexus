/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../fg_route_config.hpp"
#include "../temporal/xefg_streamline_admission.hpp"

namespace initial_xess_admission_cases {

template <class Check>
void Run(Check&& check) {
  using namespace renodx::addons::dlss5;
  using Admission = temporal_backend::standalone_xefg::streamline::InitialXeSSAdmission;
  using Reason = Admission::Reason;
  using Result = sl::Result;
  check(fg_route_config::Decode({}).ImplicitXeSS(), "missing B/M uses current-device admission");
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
  probe.model_maximum = 1;
  check(probe.CheckState(state, display) == Reason::MULTIPLIER, "actual model capacity also bounds the request");
  probe.model_maximum = 5;
  probe.demand = {.dynamic = true};
  state.bIsDynamicMFGSupported = sl::eFalse;
  check(probe.CheckState(state, display) == Reason::DYNAMIC, "current fixed-only SL session rejects dynamic");
  state.bIsDynamicMFGSupported = sl::eInvalid;
  check(probe.CheckState(state, display) == Reason::NONE, "unwritten dynamic support is pending");
  state.bIsDynamicMFGSupported = sl::eTrue;
  check(probe.CheckState(state, display) == Reason::NONE, "reported dynamic support keeps SL");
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
