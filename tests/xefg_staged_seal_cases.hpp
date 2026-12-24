/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "standalone_xefg_handoff_cases.hpp"

namespace xefg_staged_seal_cases {

template <typename Check>
void Run(const Check& check) {
  using standalone_xefg_handoff_cases::Await;
  using standalone_xefg_handoff_cases::Fixture;
  using Com = Fixture::Com;
  namespace backend = standalone_xefg_handoff_cases::backend;
  namespace adapter = backend::standalone_xefg_present;
  namespace sdk = backend::standalone_xefg;
  const auto require = [&](bool condition, std::string_view message) {
    check(condition, message);
    return condition;
  };
  Fixture fixture;
  constexpr DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  if (!require(SUCCEEDED(fixture.InitializeFixture(description)), "initialize the DX12 handoff fixture")) return;
  fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
  fixture.runtime->compatibility_capacity = 3;
  fixture.requested = 3;
  const backend::CreateWindowDx12 create{.queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(),
      .window = reinterpret_cast<HWND>(&fixture), .description = &description};
  sdk::ComPtr<IDXGISwapChain4> frontend;
  auto* previous = std::exchange(Fixture::active, &fixture);
  const auto close = [&](Fixture* state) {
    state->teardown.store(true);
    frontend.Reset();
    adapter::TryDestroy(state->owner);
    Fixture::active = previous;
  };
  const std::unique_ptr<Fixture, decltype(close)> scope(&fixture, close);
  if (!require(Fixture::Create(&create, &fixture.owner, &frontend) == backend::WindowResult::READY
                   && adapter::BeginResizeChecked(fixture.owner) == S_OK
                   && adapter::ResizeBuffers(fixture.owner, description.BufferCount, 40, 40,
                                             description.Format, description.Flags) == S_OK
                   && adapter::EndResize(fixture.owner, create.color_space) == backend::WindowResult::READY
                   && Fixture::Select(fixture.owner),
               "DX12 resize gives the retained chain to the host while the replacement starts")) return;
  auto& owner = *static_cast<adapter::Owner*>(fixture.owner);
  auto& handoff = *owner.handoff;
  if (!require(Await([&] { return handoff.ready.load(); }) && handoff.result >= 0 && !handoff.setup.managed_dx11_bridge,
               "the replacement DX12 receiver is ready to take back the same chain")) return;
  struct Session final : sdk::streamline::Session {
    using sdk::streamline::Session::CompleteProvider;
    using sdk::streamline::Session::EndProvider;
    HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
      return E_NOTIMPL;
    }
  };
  {
    Session retry;
    const sdk::streamline::ProviderBatch batch{.sequence = 8, .interpolations = 2, .reset = true};
    if (!require(retry.provider.Initialize(fixture.graphics_device.Get()) && retry.provider.Begin(batch),
                 "open an external batch for a rejected physical flip")) return;
    sdk::streamline::Receipt busy{.tagged = true, .enabled = true, .state_valid = true};
    const auto empty = retry.EndProvider(busy, DXGI_ERROR_WAS_STILL_DRAWING);
    retry.CompleteProvider(true, true, empty, busy, DXGI_ERROR_WAS_STILL_DRAWING);
    if (!require(!empty.incomplete && !retry.Unavailable() && retry.provider.Begin(batch),
                 "a clean busy zero leaves the same source available without suspending the session")) return;
    busy.presented = 1;
    check(!busy.EmptyRetry(DXGI_ERROR_WAS_STILL_DRAWING) && !retry.EndProvider(busy, S_OK).incomplete,
          "the retry can consume just B without reporting another empty attempt");
    busy.presented = 0;
    check(!busy.EmptyRetry(S_OK), "a successful flip with a zero delta is still ambiguous");
    busy.state_valid = false;
    if (!require(retry.provider.Begin(batch), "open the next zero-work check")) return;
    check(retry.EndProvider(busy, DXGI_ERROR_WAS_STILL_DRAWING).incomplete,
          "a missing state cannot certify zero callbacks even on a busy flip");
  }
  {
    Session delivery;
    backend::dlss_mfg::LiveRateStatus status;
    sdk::streamline::Submission group;
    group.host = {.presented = 1, .tagged = true, .enabled = true, .state_valid = true,
                  .dynamic = {.enabled = true, .target_fps = 116}};
    const auto rate = [&](HRESULT hr) {
      delivery.UpdateRate(&status, group, hr);
      return status.delivered;
    };
    check(rate(S_OK) == 1 && rate(DXGI_ERROR_WAS_STILL_DRAWING) == 0 && rate(E_FAIL) == 0
              && rate(DXGI_STATUS_OCCLUDED) == 0, "only an accepted physical B can confirm dynamic 1x");
    group.provider.rejected = 1;
    check(rate(S_OK) == 0, "a rejected callback prevents base-only confirmation");
    group.provider = {.incomplete = true};
    check(rate(S_OK) == 0, "an incomplete provider cannot confirm 1x");
    group.provider = {};
    group.host.result = sl::Result::eErrorInvalidState;
    group.host.stage = "PresentEnd";
    check(rate(S_OK) == 0, "a failed PCL marker cannot certify an otherwise empty 1x receipt");
    group.host.presented = 3;
    group.provider = {.evaluations = 2, .recorded_mask = 3, .feature_bound = true, .requested_phases = 2};
    group.interpolated = group.ConfirmedInterpolation(S_OK);
    check(group.interpolated && rate(S_OK) == 3 && !group.ConfirmedInterpolation(DXGI_ERROR_WAS_STILL_DRAWING),
          "a late marker failure cannot retract an accepted and independently verified 3x group");
    group.host.stage = "slDLSSGGetState";
    check(!group.ConfirmedInterpolation(S_OK), "failed SL accounting cannot authorize a generated group");
  }
  for (const auto failure : {sl::Result::eErrorNGXFailed, sl::Result::eErrorFeatureNotSupported}) {
    Session activation;
    activation.CompleteProvider(true, true, {}, {.presented = 1, .tagged = true, .enabled = true,
                                                  .reset = true, .state_valid = true});
    activation.CompleteProvider(true, true, {}, {.result = sl::Result::eErrorInvalidState, .stage = "frame_pending"});
    activation.CompleteProvider(true, true, {}, {.result = sl::Result::eWarnOutOfVRAM,
                                                  .activation_result = sl::Result::eWarnOutOfVRAM});
    check(!activation.Unavailable(), "warmup B, a pending token and a memory warning allow the next source");
    activation.CompleteProvider(true, true, {}, {.presented = 1, .tagged = true, .state_valid = true,
                                                  .result = failure, .activation_result = failure});
    check(activation.Unavailable(), "a failed DLSS-G activation suspends generation even after B was accepted");
  }
  {
    const sdk::streamline::Receipt refused{.presented = 1, .tagged = true, .state_valid = true,
        .result = sl::Result::eErrorInvalidParameter, .activation_result = sl::Result::eErrorInvalidParameter,
        .stage = "slDLSSGSetOptions"};
    Session live;
    live.EnableLiveMultiplier(true);
    live.CompleteProvider(true, true, {}, refused, S_OK, 4);
    check(!live.Unavailable() && live.TakeRejectedInterpolations() == 4 && live.TakeRejectedInterpolations() == 0,
        "a refused live rate that sent only B yields one recoverable refusal");
    Session retired;
    retired.CompleteProvider(true, true, {.evaluations = 2, .recorded_mask = 3, .feature_bound = true,
                                           .incomplete = true, .callbacks_retired = true, .requested_phases = 2},
                             {.presented = 2, .tagged = true, .enabled = true, .state_valid = true}, S_OK, 2, true);
    check(!retired.Unavailable(), "a physically incomplete group with every callback retired does not disable the session");
    live.CompleteProvider(true, true, {.incomplete = true}, refused, S_OK, 4);
    check(live.Unavailable(), "a late-provider hazard remains a terminal failure");
  }
  // Hold B inside physical Present until SelectBase has applied the requested
  // count and released the owner lock. This avoids timing the handoff wait.
  fixture.runtime->xefgSwapChainSetNumInterpolatedFrames = +[](xefg_swapchain_handle_t, uint32_t requested) {
    Fixture::active->sdk_interpolations = requested;
    Fixture::active->tail_boundary_entered.store(requested == 3);
    return XEFG_SWAPCHAIN_RESULT_SUCCESS;
  };
  fixture.proxy.Set(8, +[](Com* self, UINT interval, UINT flags) -> HRESULT {
    auto& state = Fixture::Get(self);
    ++state.old_physical_attempts;
    if (!Await([&] {
          return state.teardown.load() || (state.tail_boundary_entered.load()
              && std::shared_lock(static_cast<adapter::Owner*>(state.owner)->mutex, std::try_to_lock).owns_lock());
        })) return E_UNEXPECTED;
    return state.RecordPhysical(interval, flags, standalone_xefg_handoff_cases::Output::BASE);
  });
  constexpr std::array<UINT, 2> attempts{0, DXGI_PRESENT_DO_NOT_WAIT};
  for (const auto flags : attempts) {
    if (!require(handoff.replacement->ApplySettings({.interpolations = 2}).applied_interpolations == 2
                     && adapter::Present(fixture.owner, 0, 0, nullptr) == S_OK
                     && Await([&] { return fixture.old_physical_attempts == handoff.base_outputs; }),
                 "the ready receiver encounters an accepted host B still inside physical Present")) return;
    const bool host = Fixture::SelectWithFlags(fixture.owner, flags);
    if (!require(host && handoff.base_active
                     && Await([&] { return fixture.presented == handoff.base_outputs; }),
                 "a blocking or DO_NOT_WAIT handoff keeps B with the host until the current call returns")) return;
  }
  if (!require(Await([&] { return !Fixture::Select(fixture.owner); }),
               "the ready replacement takes ownership once the last host B retires")) return;
  check(owner.window != nullptr && owner.window->StagedPresenter() != nullptr && fixture.creations == 1
            && handoff.setup.retained_output->CanPresent(owner.window->StagedPresenter()) && fixture.presented == attempts.size(),
        "the replacement owns the same chain with exactly one host B per selection");
  if (owner.window == nullptr || owner.window->StagedPresenter() == nullptr) return;
  auto* old_writer = owner.window->StagedPresenter();
  std::atomic_bool submission_held = false, release_submission = false;
  std::thread blocker([&] {
    auto lock = handoff.setup.retained_output->LockSubmission();
    submission_held.store(lock.owns_lock());
    Await([&] { return release_submission.load(); });
  });
  const bool held = Await([&] { return submission_held.load(); });
  const bool moved = held && owner.window->TryHandoffTo(handoff.base.Get(), nullptr, true, true);
  release_submission.store(true);
  blocker.join();
  check(held && !moved && handoff.setup.retained_output->CanPresent(old_writer),
        "DO_NOT_WAIT leaves the old writer untouched while the actual physical submission lock is held");
}
}  // namespace xefg_staged_seal_cases
