/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../ui/independent_fg_panel.hpp"

namespace native_streamline_capability_cases {
template <class Check>
void Run(Check check) {
  using namespace renodx::addons::dlss5;
  namespace panel = ui::independent_fg_panel;
  namespace rec = fg_route_recommendation;
  panel::Runtime actual{.route_api = panel::Runtime::Api::DX12, .current_output = true,
      .owner = panel::Owner::NEXUS_DLSS_MFG, .installed_engine = panel::Engine::NVIDIA_DLSS_MFG,
      .dlss = panel::DlssMfgChoice{1, 4},
      .dlss_rate = temporal_backend::dlss_mfg::LiveRateStatus{
          .delivered = 4, .dynamic_supported = true, .device_max_generated = 5,
          .dynamic_capability_known = 1, .capability_mark = 0xd6},
      .dlss_game_streamline = true};
  check(actual.StreamlineCapability(1).support == rec::Support::UNKNOWN,
      "a generated group alone cannot admit the game's model capability");
  actual.ObserveNativeStreamlineCapability(1u, 5u, true, 5u);
  for (const auto multiplier : std::array<std::optional<uint32_t>, 4>{4u, std::nullopt, 1u, 4u}) {
    actual.dlss = multiplier ? std::optional(panel::DlssMfgChoice{1, *multiplier}) : std::nullopt;
    actual.dlss_rate = std::nullopt;
    actual.generated_submitted = multiplier.value_or(0) > 1;
    const auto capability = actual.StreamlineCapability(1);
    check(capability.support == rec::Support::SUPPORTED && capability.max_generated == 5
              && capability.dynamic == rec::Support::SUPPORTED,
          "native admitted capacity survives a missing or base-only generated-group receipt");
    check(actual.generated_submitted == (multiplier.value_or(0) > 1),
          "capability observation never manufactures generated submission");
  }
  check(actual.StreamlineCapability(0).support == rec::Support::UNKNOWN
            && actual.StreamlineCapability(2).support == rec::Support::UNKNOWN,
        "another requested algorithm never inherits the current native model's capability");
  actual.ObserveNativeStreamlineCapability(1u, 5u, true, 1u);
  check(actual.StreamlineCapability(1).max_generated == 1,
      "native XeSS can offer no more generated slots than its admitted recorder supports");
  actual.ObserveNativeStreamlineCapability(1u, 1u, false, 5u);
  const auto fixed = actual.StreamlineCapability(1);
  check(fixed.max_generated == 1 && fixed.dynamic == rec::Support::UNSUPPORTED,
      "current SDK's smaller physical limit and actual dynamic denial remain authoritative");
  actual.ObserveNativeStreamlineCapability(1u, 5u, std::nullopt, 5u);
  check(actual.StreamlineCapability(1).dynamic == rec::Support::UNKNOWN,
      "unwritten SDK dynamic support remains unknown");
  actual.ObserveNativeStreamlineCapability(1u, std::nullopt, true, 5u);
  check(actual.StreamlineCapability(1).support == rec::Support::UNKNOWN,
      "unwritten SDK capacity remains unknown rather than inferred from the initialized model");
  actual.ObserveNativeStreamlineCapability(1u, UINT32_MAX, true, 5u);
  check(actual.StreamlineCapability(1).support == rec::Support::UNKNOWN,
      "the SDK unwritten maximum sentinel cannot be clamped into a false 6x confirmation");
  actual.ObserveNativeStreamlineCapability(1u, 0u, true, 5u);
  check(actual.StreamlineCapability(1).support == rec::Support::UNSUPPORTED,
      "explicit zero SDK capacity still excludes Streamline");
  actual.ObserveNativeStreamlineCapability(std::nullopt, 5u, true);
  check(!actual.dlss_game_admitted_model && actual.StreamlineCapability(1).support == rec::Support::UNKNOWN,
      "no current admitted native model cannot borrow a previous model or SDK receipt");
  actual.ObserveNativeStreamlineCapability(0u, 5u, true);
  check(actual.StreamlineCapability(0).support == rec::Support::SUPPORTED
            && actual.StreamlineCapability(1).support == rec::Support::UNKNOWN,
      "native DLSS own capability never confirms XeSS");
  actual.owner = panel::Owner::GAME;
  check(actual.StreamlineCapability(0).support == rec::Support::UNKNOWN,
      "a different window owner cannot use a previously admitted native model capability");
  actual.owner = panel::Owner::NEXUS_DLSS_MFG;
  actual.installed_engine = panel::Engine::INTEL_XEFG;
  check(actual.StreamlineCapability(0).support == rec::Support::UNKNOWN,
      "native model capability remains bound to the Streamline engine");
  actual.installed_engine = panel::Engine::NVIDIA_DLSS_MFG;
  actual.current_output = false;
  check(actual.StreamlineCapability(0).support == rec::Support::UNKNOWN,
      "a stale output cannot supply current native model capability");

  actual.current_output = true;
  actual.dlss_game_streamline = false;
  actual.dlss = panel::DlssMfgChoice{2, 3};
  actual.dlss_rate = temporal_backend::dlss_mfg::LiveRateStatus{
      .device_max_generated = 5, .dynamic_capability_known = 1, .capability_mark = 0xd6};
  check(actual.StreamlineCapability(2).support == rec::Support::SUPPORTED
            && actual.StreamlineCapability(0).support == rec::Support::UNKNOWN,
        "private Streamline keeps its own installed model and marked SDK capability");
  check(rec::StreamlineMaximumGenerated(5u, 1u) == 1u
            && rec::StreamlineMaximumGenerated(1u, 5u) == 1u
            && rec::StreamlineMaximumGenerated(0u, 5u) == 0u
            && rec::StreamlineMaximumGenerated(7u, 7u) == 5u,
        "effective Streamline capacity is bounded by the admitted model, the SDK and the public API limit");
  actual.dlss->model = 1;
  actual.dlss_rate->device_max_generated = static_cast<uint8_t>(rec::StreamlineMaximumGenerated(5u, 1u));
  const rec::RouteCapabilities bounded{.streamline = actual.StreamlineCapability(1)};
  check(rec::Check(rec::Algorithm::XESS, rec::Method::STREAMLINE, bounded, {.multiplier = 2}).support == rec::Support::SUPPORTED
            && rec::Check(rec::Algorithm::XESS, rec::Method::STREAMLINE, bounded, {.multiplier = 3}).support == rec::Support::UNSUPPORTED,
        "private XeSS reports its admitted 2x limit rather than the host's 6x limit");
  actual.dlss->model = 2;
  actual.dlss_rate->capability_mark = 0;
  check(actual.StreamlineCapability(2).support == rec::Support::UNKNOWN,
      "private Streamline with an unmarked SDK capability remains unknown");
}
}  // namespace native_streamline_capability_cases
