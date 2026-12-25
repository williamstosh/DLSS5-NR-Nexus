/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_2.h>
#include <sl.h>
#include <sl_dlss_g.h>

#include <algorithm>
#include <cstdint>
#include <memory>

#include "../fg_route_recommendation.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

// One implicit XeSS factory request. The SDK excludes a mode before CreateOutput;
// only the session owner can subsequently confirm shutdown after checking shared NGX leases.
struct InitialXeSSAdmission {
  using Reason = fg_route_recommendation::Reason;
  using Support = fg_route_recommendation::Support;
  fg_route_recommendation::Demand demand;
  fg_route_recommendation::Algorithm algorithm = fg_route_recommendation::Algorithm::XESS;
  bool streamline_matches = true, independent_matches = true, streamline_default = false;
  bool automatic_vfg_fallback = false;
  uint32_t model_maximum = 0;
  Reason excluded = Reason::NONE;
  bool retired = false;
  std::weak_ptr<void> sdk, session;

  static constexpr bool DeviceExcluded(sl::Result result) noexcept {
    switch (result) {
      case sl::Result::eErrorDriverOutOfDate:
      case sl::Result::eErrorOSOutOfDate:
      case sl::Result::eErrorOSDisabledHWS:
      case sl::Result::eErrorNoSupportedAdapterFound:
      case sl::Result::eErrorAdapterNotSupported:
      case sl::Result::eErrorFeatureNotSupported:
      case sl::Result::eErrorFeatureMissing: return true;
      default: return false;
    }
  }

  Reason CheckState(const sl::DLSSGState& state, const DXGI_SWAP_CHAIN_DESC1& desc) const noexcept {
    using namespace fg_route_recommendation;
    if ((desc.SampleDesc.Count && desc.SampleDesc.Count != 1) || (desc.Width && desc.Width < state.minWidthOrHeight)
        || (desc.Height && desc.Height < state.minWidthOrHeight)) return Reason::FORMAT;
    if (state.structVersion < sl::kStructVersion2 || state.numFramesToGenerateMax == UINT32_MAX) return Reason::NONE;
    if (!state.numFramesToGenerateMax) return Reason::DEVICE_OR_RUNTIME;
    RouteCapabilities caps;
    Support dynamic = Support::UNKNOWN;
    if (state.structVersion >= sl::kStructVersion4 &&
        (state.bIsDynamicMFGSupported == sl::eTrue || state.bIsDynamicMFGSupported == sl::eFalse)) {
      dynamic = (state.bIsDynamicMFGSupported == sl::eTrue ? Support::SUPPORTED : Support::UNSUPPORTED);
    }
    caps.streamline = {Support::SUPPORTED, Reason::NONE, (std::min)(state.numFramesToGenerateMax, model_maximum), dynamic};
    if (streamline_default && demand.multiplier &&
        demand.multiplier != ((std::min)(3u, state.numFramesToGenerateMax + 1))) return Reason::MULTIPLIER;
    const auto checked = Check(algorithm, Method::STREAMLINE, caps, demand);
    return (checked.support == Support::UNSUPPORTED ? checked.reason : Reason::NONE);
  }

  HRESULT Exclude(Reason reason) noexcept {
    excluded = reason;
    return DXGI_ERROR_UNSUPPORTED;
  }

  void ObserveShutdown(HRESULT result) noexcept {
    retired = result == S_OK;
  }

  bool CanSelectIndependent(bool same_request, bool competing) const noexcept {
    return same_request && !competing && retired && excluded != Reason::NONE && sdk.expired() && session.expired();
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
