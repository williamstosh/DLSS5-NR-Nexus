/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdio>
#include <memory>
#include <string_view>

#include "standalone_xefg_handoff_cases.hpp"

namespace standalone_xefg_selection_cases {
namespace handoff = standalone_xefg_handoff_cases;
namespace adapter = handoff::adapter;
namespace backend = handoff::backend;
namespace dxgi = handoff::dxgi;
namespace sdk = handoff::sdk;
using handoff::ComPtr;
using handoff::Output;

struct Selection {
  std::string_view name;
  UINT interpolations;
  sdk::PacingMode mode;
  backend::PacingOwner available_owner;
};

inline constexpr Selection LEGACY{"2x", 1, sdk::PacingMode::DRIVER_PREFERRED, backend::PacingOwner::NEXUS};
inline constexpr std::array SELECTIONS{
    LEGACY,
    Selection{"3x Intel", 2, sdk::PacingMode::INTEL_SDK, backend::PacingOwner::INTEL_SDK},
    Selection{"3x NVIDIA", 2, sdk::PacingMode::NVIDIA_DRIVER, backend::PacingOwner::UNCONFIRMED},
    Selection{"4x Intel", 3, sdk::PacingMode::INTEL_SDK, backend::PacingOwner::INTEL_SDK},
    Selection{"4x NVIDIA", 3, sdk::PacingMode::NVIDIA_DRIVER, backend::PacingOwner::UNCONFIRMED},
};

struct Fixture : handoff::Fixture {
  decltype(sdk::Runtime::xefgSwapChainD3D12InitFromSwapChainDesc) mock_init = nullptr;
  ComPtr<ID3D12CommandQueue> native_producer;
  ComPtr<ID3D12CommandQueue> sdk_init_queue;
};

template <typename Check>
bool Run(const Check& check) {
  const auto run = [&](const Selection& from, const Selection& to, bool check_refusal) {
    Fixture fixture;
    handoff::Fixture::active = &fixture;
    fixture.simulate_interpolation = true;
    fixture.old_callbacks = handoff::OldCallbacks::CONFIGURED_GROUP;
    fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
    fixture.runtime->compatibility_capacity = 3;

    const DXGI_SWAP_CHAIN_DESC1 description{
        .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    constexpr D3D12_COMMAND_QUEUE_DESC direct{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    if (FAILED(fixture.InitializeFixture(description))
        || FAILED(fixture.graphics_device->CreateCommandQueue(&direct, IID_PPV_ARGS(&fixture.native_producer)))) {
      return false;
    }
    fixture.proxy.Set(20, +[](handoff::cases::Mock::Com* object, HWND* window) -> HRESULT {
      *window = reinterpret_cast<HWND>(&handoff::Fixture::Get(object));
      return S_OK;
    });
    fixture.mock_init = fixture.runtime->xefgSwapChainD3D12InitFromSwapChainDesc;
    fixture.runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
        +[](xefg_swapchain_handle_t handle, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* queue, IDXGIFactory2* factory,
            const xefg_swapchain_d3d12_init_params_t* init) {
          auto& state = static_cast<Fixture&>(*handoff::Fixture::active);
          state.sdk_init_queue = queue;
          auto* producer = (queue == state.application_queue.Get() ? state.native_producer.Get() : queue);
          return state.mock_init(handle, hwnd, desc, fullscreen, producer, factory, init);
        };

    constexpr backend::WindowFunctionsDx12 functions{
        .create = +[](const backend::CreateWindowDx12* info, void** context, IDXGISwapChain4** chain) noexcept {
          const auto result = handoff::Fixture::Create(info, context, chain);
          if (result == backend::WindowResult::READY && *context != nullptr) {
            auto& owner = *static_cast<adapter::Owner*>(*context);
            if (owner.handoff != nullptr) {
              // WARP can exercise the retained route without NVIDIA adapter detection.
              owner.handoff->native_application_queue = info->queue;
              owner.handoff->reload_compatibility = true;
            }
          }
          return result;
        },
        .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
          return adapter::Prepare(owner, frame, receipt);
        }, .disable = &adapter::Disable, .observe_present = &adapter::ObservePresent,
        .begin_resize = &adapter::BeginResize, .end_resize = &adapter::EndResize, .query = &adapter::Query,
        .destroy = &adapter::Destroy, .present = &adapter::Present};
    const dxgi::CreateFrontendDx12 info{
        .window = {.queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(),
                   .window = reinterpret_cast<HWND>(static_cast<handoff::Fixture*>(&fixture)), .description = &description},
        .functions = functions,
        .callbacks = {.prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void*) noexcept {
          auto& state = *handoff::Fixture::active;
          frame->source_epoch = source->buffer_generation;
          frame->source_sequence = ++state.app_sources;
          frame->color_version = source->application_attempt;
          frame->motion = state.motion_texture.Get();
          frame->depth = state.depth_texture.Get();
          frame->enabled = true;
          frame->nr_edited = true;
          return true;
        }, .submitted = +[](const dxgi::Dx12SourceFrame*, const backend::WindowReceiptDx12* receipt,
                            HRESULT result, void*) noexcept {
          auto& state = *handoff::Fixture::active;
          ++state.app_submissions;
          if (result == S_OK && receipt->source_sequence == state.app_sources) {
            ++state.accepted_app_submissions;
          }
          state.scheduled_interpolation = result == S_OK && receipt->generation_scheduled;
        }}};
    ComPtr<IDXGISwapChain4> frontend;
    auto* create = new dxgi::FrontendDx12(info);
    frontend.Attach(create);
    // No vendor code is loaded. Keep the attachment flag scoped to this fake runtime.
    fixture.runtime->direct_attached = true;
    const auto detach_mock = [](sdk::Runtime* runtime) { runtime->direct_attached = false; };
    std::unique_ptr<sdk::Runtime, decltype(detach_mock)> mock_attachment(fixture.runtime.get(), detach_mock);
    auto* owner = static_cast<adapter::Owner*>(fixture.owner);
    if (!create->initialized || owner == nullptr || owner->handoff == nullptr) return false;
    const auto physical = owner->window->RetainPhysicalOutput();
    if (physical == nullptr) return false;
    auto* const original_queue = physical->DisplayQueue();
    auto* const original_chain = physical->Chain();
    UINT drained = 0;

    const auto submit_source = [&] {
      const UINT first_output = fixture.presented.load();
      const UINT prior_source = fixture.accepted_app_submissions;
      if (frontend->Present(0, 0) != S_OK || fixture.accepted_app_submissions != prior_source + 1) return false;
      const auto diagnostics = adapter::QueryDiagnostics(owner);
      const UINT interpolations = (fixture.scheduled_interpolation ? diagnostics.settings.applied_interpolations : 0);
      const UINT expected = first_output + interpolations + 1;
      if (!handoff::Await([&] { return fixture.presented.load() >= expected; })
          || FAILED(original_queue->Signal(fixture.display_progress.Get(), ++drained))
          || !handoff::Await([&] { return fixture.display_progress->GetCompletedValue() >= drained; })) return false;
      if (fixture.creations != 1 || physical->Chain() != original_chain || physical->DisplayQueue() != original_queue
          || fixture.presented.load() != expected) return false;
      for (UINT position = 0; position < interpolations; ++position) {
        if (fixture.physical_outputs[first_output + position] != Output::NEW_INTERPOLATION) return false;
      }
      const auto last = fixture.physical_outputs[expected - 1];
      return last == (interpolations > 0 ? Output::NEW_SDK_BASE : Output::BASE);
    };

    const auto select = [&](const Selection& selection) {
      fixture.requested = selection.interpolations;
      fixture.requested_pacing = selection.mode;
      // The retained host may submit B during asynchronous context replacement.
      for (unsigned source = 0; source < 5; ++source) {
        if (!submit_source()) return false;
        if (owner->handoff->base_active) {
          if (!handoff::Await([&] { return owner->handoff->ready.load(); })) return false;
          continue;
        }
        const auto diagnostics = adapter::QueryDiagnostics(owner);
        if (diagnostics.settings.applied_interpolations != selection.interpolations
            || diagnostics.settings.requested.pacing_mode != selection.mode) continue;
        const bool native = selection.interpolations > 1;
        if (owner->window->UsesNativeOutput() != native || owner->window->RetainPhysicalOutput() != physical
            || physical->CanPresent(owner->handoff->base.Get())) return false;
        if (native) {
          if (fixture.sdk_init_queue.Get() != fixture.application_queue.Get()
              || fixture.generation_queue.Get() != fixture.native_producer.Get()
              || fixture.sdk_chain.Get() == original_chain || original_queue == fixture.sdk_init_queue.Get()
              || original_queue == fixture.generation_queue.Get() || owner->window->CanResizeNativeInPlace()
              || !physical->CanPresent(owner->window.get())) return false;
        } else if (owner->window->StagedPresenter() == nullptr || fixture.sdk_init_queue == nullptr
                   || !physical->CanPresent(owner->window->StagedPresenter())) {
          return false;
        }
        if (selection.mode == sdk::PacingMode::NVIDIA_DRIVER) {
          return !fixture.scheduled_interpolation && diagnostics.pacing_owner == backend::PacingOwner::UNCONFIRMED;
        }
        if (fixture.scheduled_interpolation && diagnostics.pacing_owner == selection.available_owner) return true;
      }
      return false;
    };

    if (!select(LEGACY) || !select(from) || !select(to)) return false;
    if (!check_refusal) return true;
    const auto refusal = adapter::QueryDiagnostics(owner);
    return refusal.settings.pacing_unavailable && refusal.settings.pacing_attempt == sdk::PacingAttempt::DRIVER_UNAVAILABLE
        && submit_source() && !fixture.scheduled_interpolation
        && adapter::QueryDiagnostics(owner).pacing_owner == backend::PacingOwner::UNCONFIRMED
        && select(from) && select(to);
  };

  bool directed_passed = true;
  for (const auto& from : SELECTIONS) {
    for (const auto& to : SELECTIONS) {
      if (&from == &to) continue;
      const bool passed = run(from, to, false);
      if (!passed) {
        std::printf("FAIL selection %.*s -> %.*s\n",
                    static_cast<int>(from.name.size()), from.name.data(), static_cast<int>(to.name.size()), to.name.data());
        directed_passed = false;
      }
      check(passed, "directed XeFG selection preserves physical output and routes the selected source");
    }
  }
  check(run(SELECTIONS[1], SELECTIONS[2], true), "unavailable strict NVIDIA keeps B and retries after reselecting 3x Intel");
  check(run(SELECTIONS[3], SELECTIONS[4], true), "unavailable strict NVIDIA keeps B and retries after reselecting 4x Intel");
  check(run(SELECTIONS[2], {"3x Auto", 2, sdk::PacingMode::DRIVER_PREFERRED, backend::PacingOwner::INTEL_SDK}, false),
        "automatic 3x uses Intel after an unavailable strict NVIDIA selection");
  check(run(SELECTIONS[4], {"4x Auto", 3, sdk::PacingMode::DRIVER_PREFERRED, backend::PacingOwner::INTEL_SDK}, false),
        "automatic 4x uses Intel after an unavailable strict NVIDIA selection");
  return directed_passed;
}

}  // namespace standalone_xefg_selection_cases
