/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../temporal/standalone_xefg_dx12.hpp"
#include "standalone_xefg_handoff_cases.hpp"

namespace standalone_xefg_relay_lifetime_cases {
namespace backend = renodx::addons::dlss5::temporal_backend;
namespace sdk = backend::standalone_xefg;
using backend::PacingOwner;

template <typename Check>
void RunRelayGateHandoff(const Check& check) {
  namespace direct = sdk::sdk_direct;
  namespace handoff = standalone_xefg_handoff_cases;
  handoff::Fixture fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};
  direct::internal::Gate gate;
  const bool ready = SUCCEEDED(fixture.InitializeFixture(description))
      && gate.Initialize(fixture.graphics_device.Get(), fixture.application_queue.Get())
      && SUCCEEDED(fixture.application_queue->Wait(fixture.block_old.Get(), 1));
  check(ready, "the relay gate is on a WARP queue with a held GPU tail");
  if (!ready) return;
  const auto unblock = [](ID3D12Fence* fence) { fence->Signal(1); };
  const std::unique_ptr<ID3D12Fence, decltype(unblock)> hold(fixture.block_old.Get(), unblock);
  const auto ticket = gate.Arm(1, direct::Qpc(), 0, 3, 4, {});
  check(ticket != 0 && gate.HasOutstandingPass(ticket), "arm an actual gate before testing the handoff boundary");
  if (ticket == 0) return;
  check(handoff::Await([&] { return gate.TryOpenForHandoff(); })
            && gate.CanAdmit() && gate.HasOutstandingPass(ticket),
        "opening the old gate leaves admission live while its real GPU pass remains unretired");
  const auto retry_ticket = gate.Arm(1, direct::Qpc(), 0, 3, 4, {});
  check(retry_ticket > ticket && !gate.Retire(false) && !gate.CanAdmit(),
        "an uncommitted handoff allows another batch and only retirement seals its admission");
  check(SUCCEEDED(hold->Signal(1)) && handoff::Await([&] { return gate.Retire(false); }),
        "background retirement still waits for the actual GPU pass");
}

template <typename Check>
void Run(const Check& check) {
  const sdk::Receipt base{
      .present_status_valid = true,
      .sdk_present = {.framesPresented = 1},
      .present_result = S_OK};
  const sdk::Receipt generated{
      .resources_tagged = true,
      .interpolation_enabled = true,
      .present_status_valid = true,
      .sdk_present = {.framesPresented = 4, .frameGenResult = XEFG_SWAPCHAIN_RESULT_SUCCESS, .isFrameGenEnabled = 1},
      .present_result = S_OK,
      .present_id_result = XEFG_SWAPCHAIN_RESULT_SUCCESS};
  const sdk::Receipt missing{.interpolation_enabled = true, .present_result = S_OK};
  const sdk::Receipt busy{.present_result = DXGI_ERROR_WAS_STILL_DRAWING};

  sdk::RelayOutputProgress known;
  known.Observe(base, 3);
  known.Observe(generated, 3);
  check(known.ReadOwner(1) == PacingOwner::UNCONFIRMED && known.ReadOwner(2) == PacingOwner::INTEL_SDK,
        "SDK status alone does not label the owner before physical I1 acceptance");
  check(known.HasPendingOutput(4) && !known.MatchesCompleteOutput(4),
        "resize and handoff still owe B after all three interpolations physically submit");
  known.Observe(busy, 3);
  check(!known.HasPendingOutput(5) && known.MatchesCompleteOutput(5),
        "a busy retry does not add a second tail, so the physical B satisfies the original group");

  sdk::RelayOutputProgress unresolved;
  unresolved.Observe(generated, 3);
  unresolved.Observe(missing, 3);
  check(unresolved.HasPendingOutput(4) && !unresolved.MatchesCompleteOutput(4),
        "a missing status keeps both the known group and the newly accepted source in the retirement check");
  check(!unresolved.HasPendingOutput(5) && !unresolved.MatchesCompleteOutput(5),
        "an ambiguous physical prefix requires SDK lifetime retirement instead of a counter handoff");
  check(unresolved.MatchesCompleteOutput(8),
        "physical acceptance of the entire possible range permits the ordinary writer handoff");
  unresolved.Observe(generated, 3);
  check(unresolved.ReadOwner(8) == PacingOwner::UNCONFIRMED && unresolved.ReadOwner(9) == PacingOwner::INTEL_SDK,
        "only a submission beyond every earlier possible output recovers the owner after missing status");
  unresolved.ResetOwner();
  unresolved.Observe(base, 3);
  check(unresolved.ReadOwner(13) == PacingOwner::UNCONFIRMED,
        "a new setting and a subsequent base-only submission cannot inherit the previous owner");

  sdk::RelayOutputProgress cancelled;
  cancelled.ObserveUnconfirmed(false, 4);
  check(!cancelled.HasPendingOutput(0) && !cancelled.MatchesCompleteOutput(0),
        "a cancelled retry has no confirmed B and cannot authorize a counter handoff");

  struct SetterCalls {
    unsigned count = 0;
    uint32_t requested = 0;
  } calls;
  sdk::Runtime runtime;
  runtime.xefgSwapChainSetNumInterpolatedFrames = +[](xefg_swapchain_handle_t context, uint32_t count) {
    auto& calls = *reinterpret_cast<SetterCalls*>(context);
    ++calls.count;
    calls.requested = count;
    return XEFG_SWAPCHAIN_RESULT_SUCCESS;
  };
  const auto context = reinterpret_cast<xefg_swapchain_handle_t>(&calls);

  sdk::SettingsControl native_three_x;
  native_three_x.SetBounds(3, 3, 3, 2);
  check(native_three_x.status.initialized_max_interpolations == 2
            && native_three_x.status.applied_interpolations == 3 && calls.count == 0,
        "the native setter limit is separate from the initial SDK readback");
  native_three_x.ApplyInterpolation(runtime, context, 2, true);
  check(native_three_x.status.interpolation_state == sdk::SettingState::APPLIED
            && native_three_x.status.applied_interpolations == 2 && calls.count == 1 && calls.requested == 2,
        "the first native 3x selection issues exactly one SDK setter for two interpolations");
  native_three_x.ApplyInterpolation(runtime, context, 3, true);
  check(native_three_x.status.interpolation_state == sdk::SettingState::RECREATE_REQUIRED
            && native_three_x.status.applied_interpolations == 2 && calls.count == 1 && calls.requested == 2,
        "native 3x to 4x requests a new context instead of calling the setter after a higher readback");

  sdk::SettingsControl native_four_x;
  native_four_x.SetBounds(3, 3, 3, 3);
  native_four_x.ApplyInterpolation(runtime, context, 2, true);
  check(native_four_x.status.applied_interpolations == 2 && calls.count == 2 && calls.requested == 2,
        "a change within a native 4x initialization maximum can still use the setter");

  sdk::SettingsControl lower_readback;
  lower_readback.SetBounds(3, 2, 3, 3);
  lower_readback.ApplyInterpolation(runtime, context, 3, true);
  check(lower_readback.status.initialized_max_interpolations == 2
            && lower_readback.status.interpolation_state == sdk::SettingState::RECREATE_REQUIRED && calls.count == 2,
        "a native SDK readback below the submitted maximum also blocks the setter");

  sdk::SettingsControl legacy;
  legacy.SetBounds(3, 3, 3);
  legacy.ApplyInterpolation(runtime, context, 1, true);
  check(legacy.status.interpolation_state == sdk::SettingState::APPLIED
            && legacy.status.applied_interpolations == 1 && calls.count == 3 && calls.requested == 1,
        "the existing 2x context still selects its one interpolation on the shared profile");

  RunRelayGateHandoff(check);
}

}  // namespace standalone_xefg_relay_lifetime_cases
