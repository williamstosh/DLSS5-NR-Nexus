/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <chrono>
#include <cmath>
#include <thread>

#include "../adaptive_resolution.hpp"
#include "dlss_mfg_reflex_sync_cases.hpp"

namespace output_framerate_sdk_cases {
namespace adaptive = renodx::addons::dlss5::adaptive_resolution;
namespace rate = renodx::addons::dlss5::output_framerate;
namespace native_adapter = fg::native_options::internal;

struct ReflexFrameToken final : sl::FrameToken {
  uint32_t index = 0;
  operator uint32_t() const override { return index; }
};

inline void Run() {
  auto& now_ns = native_adapter::test_now_ns;
  now_ns = 10'000'000'000;
  constexpr uintptr_t owner = 0xAF001;
  ComPtr<ReceiptDeviceIdentity> buffer_face, source_face, device;
  buffer_face.Attach(new ReceiptDeviceIdentity());
  source_face.Attach(new ReceiptDeviceIdentity());
  device.Attach(new ReceiptDeviceIdentity());
  buffer_face->native_identity.Attach(new ReceiptDeviceIdentity());
  source_face->native_identity.Attach(new ReceiptDeviceIdentity());
  dlss_mfg_reflex_sync_cases::Run(buffer_face.Get(), buffer_face->native_identity.Get(), device.Get());
  const auto buffer = reinterpret_cast<uintptr_t>(buffer_face->native_identity.Get());
  const auto source = reinterpret_cast<uintptr_t>(source_face->native_identity.Get());
  const uintptr_t buffers[] = {buffer};
  ComPtr<ReceiptSwapchain> proxy;
  proxy.Attach(new ReceiptSwapchain(nullptr));
  const auto native_identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(proxy.Get()));
  rate::RegisterPresentOutput(owner, reinterpret_cast<uintptr_t>(device.Get()), native_identity, buffers);
  auto output = rate::MatchPresentOutput(owner, buffer);
  {
    namespace clock = renodx::addons::dlss5::temporal_backend::sl_game;
    {
      native_adapter::GameMfgViewport ada;
      ada.output = ada.support_output = output;
      ada.max_generated = 1;
      ada.dynamic_supported = false;
      sl::DLSSGOptions on;
      on.mode = sl::DLSSGMode::eOn;
      const auto prior = native_adapter::implicit_game_rate.exchange(+[]() noexcept { return true; });
      Check(ada.Select(output, on, 3, {})->multiplier == 2, "the default uses one reported interpolation on a limited device");
      native_adapter::implicit_game_rate.store(nullptr);
      Check(ada.Select(output, on, 3, {})->multiplier == 0 && ada.refused.multiplier == 3,
            "an explicit unsupported fixed rate cannot become an installed writer");
      ada.controlled = native_adapter::GameMfgRequest{2};
      Check(ada.Select(output, on, 4, {.enabled = true})->multiplier == 2 && ada.refused.dynamic.enabled,
            "negative dynamic support retains only the current confirmed fixed writer");
      ada.max_generated = 0;
      Check(ada.Select(output, on, 2, {})->multiplier == 0, "a reported zero does not mean that capability is pending");
      ada.max_generated.reset();
      ada.refused = {};
      Check(ada.Select(output, on, 3, {})->multiplier == 3, "an older state with no maximum is still unknown");
      native_adapter::implicit_game_rate.store(prior);
    }
    auto& reflex = native_adapter::reflex_sleep;
    const auto original_set_reflex = reflex.options;
    const auto original_sleep = reflex.sleep;
    const auto original_request = std::exchange(reflex.requested, std::nullopt);
    const auto original_refused = std::exchange(reflex.refused_limit, std::nullopt);
    const auto original_status = reflex.applied_limit.exchange({});
    const auto original_limit = clock::game_limit_us.load();
    const auto original_boost = clock::game_boost.load();
    const auto original_private = clock::output_reflex.exchange(false);
    const auto original_device_sleep = clock::device_sleep.exchange({});
    static std::optional<uint32_t> requested_limit, rejected_limit;
    static uint32_t reflex_calls, game_sleeps;
    static sl::ReflexOptions accepted_reflex;
    requested_limit = 16667;
    rejected_limit.reset();
    reflex_calls = game_sleeps = 0;
    reflex.options = +[](const sl::ReflexOptions& options) {
      ++reflex_calls;
      if (rejected_limit == options.frameLimitUs) return sl::Result::eErrorInvalidParameter;
      accepted_reflex = options;
      return sl::Result::eOk;
    };
    reflex.sleep = +[](const sl::FrameToken&) {
      ++game_sleeps;
      return sl::Result::eOk;
    };
    ReflexFrameToken token;
    const auto sleep = [&] {
      ++token.index;
      Check(native_adapter::HookedGameReflexSleep(token) == sl::Result::eOk, "original game Sleep succeeds");
    };
    const auto original = native_adapter::state.real;
    const auto original_get_state = native_adapter::state.get_state;
    static renodx::addons::dlss5::temporal_backend::dlss_mfg::DynamicOptions requested_dynamic;
    static sl::DLSSGOptions received;
    static uint32_t sdk_state_calls = 0;
    static uint32_t hardware_generated = 5;
    static float rejected_target = -1.f;
    static uint32_t requested_game_multiplier = 4;
    static uint32_t sdk_options_calls = 0;
    static uint32_t last_sdk_frames = 0;
    static bool sdk_reject = false;
    requested_game_multiplier = 4;
    requested_dynamic = {};
    sdk_options_calls = 0;
    sdk_state_calls = 0;
    native_adapter::state.get_state = +[](const sl::ViewportHandle&, sl::DLSSGState& state, const sl::DLSSGOptions*) {
      ++sdk_state_calls;
      state.numFramesActuallyPresented = 7;
      if (state.structVersion >= sl::kStructVersion2) state.numFramesToGenerateMax = hardware_generated;
      return sl::Result::eOk;
    };
    native_adapter::state.real = +[](const sl::ViewportHandle&, const sl::DLSSGOptions& options) {
      ++sdk_options_calls;
      last_sdk_frames = options.numFramesToGenerate;
      received = options;
      if (options.mode == sl::DLSSGMode::eDynamic && options.dynamicTargetFrameRate == rejected_target) {
        return sl::Result::eErrorFeatureNotSupported;
      }
      return sdk_reject ? sl::Result::eErrorInvalidParameter : sl::Result::eOk;
    };
    static bool accepted_late_present = false;
    static bool writes_startup_receipt = false;
    accepted_late_present = false;
    writes_startup_receipt = false;
    fg::native_options::ConfigureGameMfg(+[](IDXGISwapChain*) noexcept -> std::optional<uint32_t> {
      return accepted_late_present ? std::optional(requested_game_multiplier) : std::nullopt;
    }, +[](IDXGISwapChain*, const rate::OutputIdentity&, fg::native_options::GameMfgPresentPhase phase)
        noexcept -> std::optional<uint32_t> {
      if (phase == fg::native_options::GameMfgPresentPhase::ACCEPTED) {
        if (!writes_startup_receipt) return std::nullopt;
        accepted_late_present = true;
      }
      return requested_game_multiplier;
    }, +[]() noexcept { return requested_dynamic; }, +[]() noexcept { return requested_limit; });
    constexpr uint32_t untagged_view = 77;
    sl::DLSSGOptions requested;
    requested.mode = sl::DLSSGMode::eOn;
    const auto binding = rate::NativeBindingGeneration(output);
    Check(native_adapter::HookedSetOptions(sl::ViewportHandle(untagged_view), requested) == sl::Result::eOk,
          "game options arrive without a backbuffer tag");
    constexpr uint32_t other_view = 78;
    Check(native_adapter::HookedSetOptions(sl::ViewportHandle(other_view), requested) == sl::Result::eOk,
          "a second active untagged viewport is admitted by the original SDK");
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(!accepted_late_present && !fg::native_options::GameMfgAppliedMultiplier(output),
          "an unidentified viewport cannot take either of two active option records");
    auto inactive = requested;
    inactive.mode = sl::DLSSGMode::eOff;
    Check(native_adapter::HookedSetOptions(sl::ViewportHandle(other_view), inactive) == sl::Result::eOk,
          "the second viewport reports Off");
    // The options cache had no output, but the actual backbuffer tag
    // independently proved this view belongs to another chain.
    constexpr uintptr_t other_owner = 0xAF002;
    const uintptr_t other_buffer = reinterpret_cast<uintptr_t>(source_face->native_identity.Get());
    rate::RegisterPresentOutput(other_owner, reinterpret_cast<uintptr_t>(device.Get()), other_owner, {&other_buffer, 1});
    const auto tagged_other = rate::MatchPresentOutput(other_owner, other_buffer);
    rate::BindNativeOutput(tagged_other, untagged_view);
    Check(rate::NativeViewportOutput(untagged_view) == tagged_other, "the view belongs to the other physical chain");
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(!accepted_late_present && !fg::native_options::GameMfgAppliedMultiplier(output),
          "an untagged Present cannot change another output's proved options");
    rate::ReleaseNativeViewport(untagged_view);
    rate::DestroyPresentOutput(other_owner);
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(!accepted_late_present && fg::native_options::GameMfgAppliedMultiplier(output) == 4,
          "a missing startup receipt does not undo options already accepted by the SDK");
    sleep();
    Check(!reflex_calls && game_sleeps == 1, "a missed game Reflex contract is never synthesized");
    Check(reflex.CanHandOff(false) && !reflex.CanHandOff(true),
          "an active game wait requires the original cap before a private output can take over");
    sl::ReflexOptions game_reflex;
    game_reflex.mode = sl::ReflexMode::eLowLatencyWithBoost;
    game_reflex.frameLimitUs = 12000;
    game_reflex.idThread = 44;
    game_reflex.virtualKey = VK_F14;
    game_reflex.useMarkersToOptimize = true;
    Check(native_adapter::HookedGameReflexOptions(game_reflex) == sl::Result::eOk
              && accepted_reflex.frameLimitUs == 12000, "an unconfirmed writer leaves the game cap untouched");
    Check(reflex.CanHandOff(true) && clock::game_limit_us.load() == 12000,
          "a one-shot setter can precede the private output without losing its cap");
    requested_game_multiplier = 0;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(!accepted_late_present && fg::native_options::GameMfgAppliedMultiplier(output) == 0,
          "the proved output can turn Off even if recording its startup receipt failed");
    requested_game_multiplier = 4;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    const auto calls_after_apply = sdk_options_calls;
    writes_startup_receipt = true;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(sdk_options_calls == calls_after_apply, "retry only the failed startup receipt, not the SDK options");
    Check(accepted_late_present && fg::native_options::GameMfgAppliedMultiplier(output) == 4
              && !rate::NativeViewportOutput(untagged_view) && rate::NativeBindingGeneration(output) == binding,
          "the game writer accepts 4x without binding an untagged viewport to NR");
    const auto initial = fg::native_options::ReadGameMfgAppliedOptions(output);
    Check(initial && initial->history_epoch != 0, "accepted game options have an output history epoch");
    sleep();
    sleep();
    Check(reflex_calls == 2 && game_sleeps == 3 && accepted_reflex.frameLimitUs == 16667
              && accepted_reflex.mode == game_reflex.mode && accepted_reflex.idThread == 44
              && accepted_reflex.virtualKey == VK_F14 && accepted_reflex.useMarkersToOptimize
              && clock::game_limit_us.load() == 12000 && clock::game_boost.load(),
          "the game writer changes only the cap once without adding a second Sleep");
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    const auto steady = fg::native_options::ReadGameMfgAppliedOptions(output);
    Check(steady && steady->history_epoch == initial->history_epoch,
          "steady game Presents keep the previous real guide pair valid");
    requested_game_multiplier = 6;
    sdk_reject = true;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(last_sdk_frames == 5 && fg::native_options::GameMfgAppliedMultiplier(output) == 4,
          "rejected live request keeps the old accepted multiplier");
    sdk_reject = false;
    const auto calls_after_refusal = sdk_options_calls;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    const auto refused = fg::native_options::ReadGameMfgAppliedOptions(output);
    Check(sdk_options_calls == calls_after_refusal && refused && refused->multiplier == 4
              && refused->refused_multiplier == 6 && refused->history_epoch == initial->history_epoch
              && fg::native_options::GameMfgRejectedMultiplier(output) == 6,
          "an unchanged refusal preserves the old output without retrying every Present");
    requested_game_multiplier = 5;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    requested_game_multiplier = 6;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    const auto raised = fg::native_options::ReadGameMfgAppliedOptions(output);
    Check(raised && raised->multiplier == 6 && raised->refused_multiplier == 0 && raised->history_epoch == initial->history_epoch
              && last_sdk_frames == 5,
          "6x takes effect on the same output without throwing away the previous source");
    requested_game_multiplier = 2;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    const auto lowered = fg::native_options::ReadGameMfgAppliedOptions(output);
    Check(lowered && lowered->multiplier == 2 && lowered->history_epoch == initial->history_epoch
              && last_sdk_frames == 1,
          "2x takes effect on the same output after decreasing the multiplier");
    requested_game_multiplier = 0;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(fg::native_options::GameMfgAppliedMultiplier(output) == 0
              && !rate::NativeViewportOutput(untagged_view) && rate::NativeBindingGeneration(output) == binding,
          "the game writer accepts Off without invalidating an unrelated NR tag lifetime");
    sleep();
    Check(accepted_reflex.frameLimitUs == 12000, "FG Off restores the original game cap");
    requested_game_multiplier = 4;
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    const auto resumed = fg::native_options::ReadGameMfgAppliedOptions(output);
    Check(resumed && resumed->multiplier == 4 && resumed->history_epoch != initial->history_epoch
              && rate::NativeBindingGeneration(output) == binding,
          "resuming on one output without Evaluate retires the old game XeSS pair, not the NR binding");
    const auto device_identity = reinterpret_cast<uintptr_t>(device.Get());
    Check(fg::native_options::UniqueControlledGameMfgOutput(device_identity) == output,
          "the worker can use the current controlled output without a backbuffer tag");

    const sl::ViewportHandle game_view(untagged_view);
    const auto read_applied = [&] {
      const auto applied = fg::native_options::ReadGameMfgAppliedOptions(output);
      Check(applied.has_value(), "the game has an accepted rate on the current output");
      return *applied;
    };
    const auto present = [&] { native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0); };
    requested_limit = 0;
    sleep();
    Check(read_applied().reflex_limit_us == 12000 && accepted_reflex.frameLimitUs == 12000,
          "driver pacing relinquishes the Nexus cap without clearing the game's own interval");
    const auto held = reflex_calls;
    requested_limit = 6944;
    sleep();
    Check(reflex_calls == held && accepted_reflex.frameLimitUs == 12000,
          "a higher Nexus FPS choice cannot raise the game's stricter limit");
    rejected_limit = requested_limit = 20000;
    const auto before_rejection = reflex_calls;
    sleep();
    sleep();
    Check(reflex_calls == before_rejection + 1 && read_applied().reflex_limit_refused
              && read_applied().reflex_limit_us == 12000, "a denied hot change keeps the accepted cap and stops retrying");
    requested_limit = 22222;
    game_reflex.idThread = 55;
    game_reflex.frameLimitUs = 16000;
    game_reflex.mode = sl::ReflexMode::eOff;
    Check(native_adapter::HookedGameReflexOptions(game_reflex) == sl::Result::eOk
              && accepted_reflex.frameLimitUs == 22222 && accepted_reflex.mode == sl::ReflexMode::eOff
              && game_reflex.frameLimitUs == 16000 && !read_applied().reflex_limit_refused,
          "a new game contract preserves its mode and caller storage while overriding only the cap");
    requested_limit.reset();
    sleep();
    Check(read_applied().reflex_limit_us == 16000 && accepted_reflex.idThread == 55,
          "following the game replays its latest successful options");
    requested_limit = 6944;
    Check(native_adapter::HookedGameReflexOptions(game_reflex) == sl::Result::eOk
              && accepted_reflex.frameLimitUs == 16000 && read_applied().reflex_limit_us == 16000,
          "refreshing game options preserves a tighter game cap");
    requested_limit = rejected_limit;
    const auto before_setter = reflex_calls;
    Check(native_adapter::HookedGameReflexOptions(game_reflex) == sl::Result::eOk
              && reflex_calls == before_setter + 2 && read_applied().reflex_limit_refused
              && read_applied().reflex_limit_us == 16000, "a rejected interception returns the genuine fallback result");
    rejected_limit.reset();
    auto refreshed = game_reflex;
    ++refreshed.idThread;
    Check(native_adapter::HookedGameReflexOptions(refreshed) == sl::Result::eOk
              && accepted_reflex.frameLimitUs == 16000 && read_applied().reflex_limit_refused,
          "a statistics-only change does not retry a refused device setting");
    refreshed.mode = sl::ReflexMode::eLowLatency;
    Check(native_adapter::HookedGameReflexOptions(refreshed) == sl::Result::eOk
              && accepted_reflex.frameLimitUs == *requested_limit && !read_applied().reflex_limit_refused,
          "the same interval can be accepted when the game enables low latency");
    requested_limit.reset();
    Check(native_adapter::HookedGameReflexOptions(game_reflex) == sl::Result::eOk && accepted_reflex.frameLimitUs == 16000,
          "clearing the extra limit restores the game's next contract");
    requested_limit = 18000;
    const auto before_private = game_sleeps;
    clock::output_reflex.store(true);
    sleep();
    Check(game_sleeps == before_private && accepted_reflex.frameLimitUs == 16000,
          "the private host owns the wait and the game hook does not apply a second cap");
    clock::output_reflex.store(false);
    auto extended = game_reflex;
    extended.next = &game_reflex;
    Check(native_adapter::HookedGameReflexOptions(extended) == sl::Result::eOk && accepted_reflex.next == &game_reflex,
          "an extended option chain passes through without being copied for replay");
    const auto after_extension = reflex_calls;
    sleep();
    Check(reflex_calls == after_extension && !read_applied().reflex_limit_us, "an unsupported contract stays unknown");
    Check(native_adapter::HookedGameReflexOptions(game_reflex) == sl::Result::eOk
              && read_applied().reflex_limit_us == 18000, "a fresh game request permits control again");
    requested_dynamic = {.enabled = true};
    const auto before_dynamic = sdk_options_calls;
    present();
    sl::DLSSGState capability;
    capability.bIsDynamicMFGSupported = sl::eTrue;
    capability.structVersion = sl::kStructVersion3;
    native_adapter::HookedGetState(game_view, capability, nullptr);
    capability.structVersion = sl::kStructVersion4;
    native_adapter::HookedGetState(sl::ViewportHandle(other_view), capability, nullptr);
    capability.status = sl::DLSSGStatus::eFailReflexNotDetectedAtRuntime;
    native_adapter::HookedGetState(game_view, capability, nullptr);
    present();
    Check(sdk_options_calls == before_dynamic && !read_applied().dynamic_supported.has_value()
              && !read_applied().dynamic.enabled && read_applied().multiplier == 4,
          "unknown support, a short state, another viewport and failed status preserve the fixed game rate");
    capability.status = sl::DLSSGStatus::eOk;
    capability.bIsDynamicMFGSupported = sl::eFalse;
    native_adapter::HookedGetState(game_view, capability, nullptr);
    present();
    Check(sdk_options_calls == before_dynamic && read_applied().dynamic_supported == false,
          "a real negative capability remains distinguishable from unknown");
    capability.bIsDynamicMFGSupported = sl::eTrue;
    native_adapter::HookedGetState(game_view, capability, nullptr);
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), DXGI_PRESENT_TEST);
    Check(sdk_options_calls == before_dynamic && sdk_state_calls == 5 && capability.numFramesActuallyPresented == 7,
          "the application owns every GetState call and retains its full counter");
    present();
    present();
    Check(sdk_options_calls == before_dynamic + 1 && received.mode == sl::DLSSGMode::eDynamic
              && received.dynamicTargetFrameRate == 0.f && read_applied().dynamic == requested_dynamic
              && read_applied().history_epoch == resumed->history_epoch,
          "one supported auto-target transition preserves the existing guide pair");
    requested_dynamic.target_fps = 144;
    present();
    requested_game_multiplier = 5;
    present();
    Check(sdk_options_calls == before_dynamic + 2 && received.dynamicTargetFrameRate == 144.f
              && read_applied().dynamic == requested_dynamic,
          "a new target changes the mode once and dormant fixed-rate edits do not reset it");
    dlss_mfg_reflex_sync_cases::RunGame(proxy.Get(), device.Get(), output, &requested_dynamic);
    Check(sdk_options_calls == before_dynamic + 2, "ceiling changes do not reconfigure the Streamline mode or target");
    requested_game_multiplier = 4;
    requested_dynamic.target_fps = 240;
    rejected_target = 240.f;
    present();
    present();
    Check(sdk_options_calls == before_dynamic + 3 && read_applied().dynamic_refused
              && read_applied().dynamic.target_fps == 144 && read_applied().refused_multiplier == 0,
          "a rejected dynamic target retains its last accepted target without retrying each Present");
    requested.mvecDepthWidth = 1920;
    requested.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    Check(native_adapter::HookedSetOptions(game_view, requested) == sl::Result::eOk
              && sdk_options_calls == before_dynamic + 4 && received.mode == sl::DLSSGMode::eDynamic
              && received.dynamicTargetFrameRate == 144.f && received.mvecDepthWidth == requested.mvecDepthWidth
              && received.flags == requested.flags && requested.mode == sl::DLSSGMode::eOn,
          "per-frame game options retain their unrelated fields without repeating the denied target");
    requested_dynamic.target_fps = 120;
    rejected_target = 120.f;
    Check(native_adapter::HookedSetOptions(game_view, requested) == sl::Result::eOk
              && sdk_options_calls == before_dynamic + 6 && received.dynamicTargetFrameRate == 144.f
              && read_applied().dynamic_refused && read_applied().dynamic.target_fps == 144,
          "a refusal inside the game setter forwards the previously accepted mode and current descriptions");
    rejected_target = -1.f;
    requested_dynamic.target_fps = 116;
    present();
    Check(read_applied().dynamic == requested_dynamic && !read_applied().dynamic_refused,
          "a changed target clears the rejected request");
    namespace mfg = renodx::addons::dlss5::temporal_backend::dlss_mfg;
    static UINT game_present_interval, game_present_flags;
    static bool plugin_handles_present;
    plugin_handles_present = true;
    const auto original_present = std::exchange(native_adapter::state.present,
        +[](IDXGISwapChain*, UINT interval, UINT flags, bool& skip) -> HRESULT {
          game_present_interval = interval;
          game_present_flags = flags;
          skip = plugin_handles_present;
          return S_OK;
        });
    const auto original_present1 = std::exchange(native_adapter::state.present1,
        +[](IDXGISwapChain* chain, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS*, bool& skip) {
          return native_adapter::HookedPresent(chain, interval, flags, skip);
        });
    const auto submit_vrr = [&](UINT interval, UINT flags = 0, bool nested = false) {
      bool skip = false;
      const auto result = (nested ? native_adapter::HookedPresent1(proxy.Get(), interval, flags, nullptr, skip)
                                  : native_adapter::HookedPresent(proxy.Get(), interval, flags, skip));
      Check(result == S_OK && skip == plugin_handles_present, "game VRR Present preserves the plugin decision");
      sleep();
    };
    auto vrr = native_adapter::game_vrr.load();
    Check(vrr != nullptr, "only the configured game limiter owns VRR observations");
    const auto saved_limit = requested_limit;
    auto uncapped = game_reflex;
    uncapped.mode = sl::ReflexMode::eLowLatency;
    uncapped.frameLimitUs = 0;
    requested_limit = mfg::FrameLimitUs(116);
    Check(native_adapter::HookedGameReflexOptions(uncapped) == sl::Result::eOk
              && accepted_reflex.frameLimitUs == *requested_limit, "no unobserved automatic cap");
    vrr->test_hz = 120;
    vrr->test_driver = {.result = 0, .low_latency = true, .interval_us = 17230, .fullscreen_vrr = true, .dynamic = true};
    now_ns += 300'000'000;
    capability.bIsVsyncSupportAvailable = sl::eTrue;
    native_adapter::HookedGetState(game_view, capability, nullptr);
    submit_vrr(0, DXGI_PRESENT_ALLOW_TEARING);
    Check(!game_present_interval && game_present_flags == DXGI_PRESENT_ALLOW_TEARING,
          "an unknown or forced-off profile preserves the game Present");
    submit_vrr(1);
    Check(!read_applied().native_vrr_fps && accepted_reflex.frameLimitUs == *requested_limit,
          "interval one cannot override an unknown or forced-off profile");
    fg::native_options::ConfigureGameMfg(native_adapter::game_mfg_multiplier.load(), native_adapter::game_mfg_present.load(),
        native_adapter::game_mfg_dynamic.load(), native_adapter::game_mfg_limit.load(), true);
    vrr = native_adapter::game_vrr.load();
    vrr->test_hz = 120;
    vrr->test_driver = {.result = 0, .low_latency = true, .interval_us = 17230, .fullscreen_vrr = true, .dynamic = true};
    capability.structVersion = sl::kStructVersion1;
    native_adapter::HookedGetState(game_view, capability, nullptr);
    submit_vrr(0, DXGI_PRESENT_ALLOW_TEARING);
    Check(!game_present_interval && game_present_flags == DXGI_PRESENT_ALLOW_TEARING && !read_applied().native_vrr_fps,
          "a short state cannot grant V-Sync support");
    capability.structVersion = sl::kStructVersion2;
    native_adapter::HookedGetState(game_view, capability, nullptr);
    submit_vrr(0, DXGI_PRESENT_ALLOW_TEARING, true);
    Check(game_present_interval == 1 && !game_present_flags && read_applied().dynamic_supported == true,
          "a v2 receipt enables V-Sync across nested Present1 without replacing v4 dynamic support");
    Check(read_applied().native_vrr_fps == 116 && !accepted_reflex.frameLimitUs && received.dynamicTargetFrameRate == 116.f,
          "the exact 120 Hz preset relinquishes only the additional limit, not the dynamic target");
    requested_dynamic.target_fps = 240;
    rejected_target = 240.f;
    submit_vrr(0, DXGI_PRESENT_ALLOW_TEARING);
    Check(!game_present_interval && read_applied().dynamic_refused, "a failed mode change preserves the game Present");
    submit_vrr(0, DXGI_PRESENT_ALLOW_TEARING);
    Check(game_present_interval == 1 && !game_present_flags && read_applied().dynamic.target_fps == 116,
          "the retained mode still owns V-Sync after a target refusal");
    rejected_target = -1.f;
    requested_dynamic.target_fps = 116;
    vrr->test_driver.dynamic = false;
    now_ns += 300'000'000;
    submit_vrr(1);
    Check(read_applied().native_vrr_fps == 116 && !accepted_reflex.frameLimitUs,
          "a one-group delay in driver mode after accepted Dynamic does not restore the extra cap");
    vrr->test_driver.dynamic = true;
    RECT region{0, 0, 32, 32};
    const DXGI_PRESENT_PARAMETERS partial{.DirtyRectsCount = 1, .pDirtyRects = &region};
    bool handled = false;
    Check(native_adapter::HookedPresent1(proxy.Get(), 0, 0, &partial, handled) == S_OK
              && handled && !game_present_interval && !game_present_flags,
          "partial Present1 updates retain the original interval across a nested Present");
    submit_vrr(1);
    const auto before_repeat = reflex_calls;
    submit_vrr(1);
    Check(reflex_calls == before_repeat, "an unchanged automatic cap does not repeat the setter");
    requested_limit = mfg::FrameLimitUs(115);
    sleep();
    Check(accepted_reflex.frameLimitUs == *requested_limit, "a stricter limit remains in force");
    requested_limit = mfg::FrameLimitUs(116);
    auto own_cap = uncapped;
    own_cap.frameLimitUs = 7000;
    Check(native_adapter::HookedGameReflexOptions(own_cap) == sl::Result::eOk && accepted_reflex.frameLimitUs == 7000,
          "the game setter retains its own nonzero contract under automatic pacing");
    plugin_handles_present = false;
    submit_vrr(0, DXGI_PRESENT_ALLOW_TEARING);
    Check(game_present_interval == 1 && !game_present_flags && !read_applied().native_vrr_fps && accepted_reflex.frameLimitUs == *requested_limit,
          "a forwarded Present retains the game's original interval when deciding the Reflex limit");
    plugin_handles_present = true;
    vrr->test_driver.driver_vsync = true;
    now_ns += 300'000'000;
    submit_vrr(0);
    Check(read_applied().native_vrr_fps == 116 && accepted_reflex.frameLimitUs == 7000,
          "driver-forced V-Sync also qualifies with interval zero");
    requested_dynamic.enabled = false;
    present();
    sleep();
    Check(!read_applied().native_vrr_fps && accepted_reflex.frameLimitUs == *requested_limit,
          "the fixed transition discards the prior dynamic receipt");
    vrr->test_driver.dynamic = false;
    submit_vrr(0, DXGI_PRESENT_ALLOW_TEARING);
    Check(game_present_interval == 1 && !game_present_flags && read_applied().native_vrr_fps == 116
              && accepted_reflex.frameLimitUs == *requested_limit,
          "fixed mode reports VRR without releasing its explicit limit");
    vrr->test_driver.interval_us = 0;
    now_ns += 300'000'000;
    submit_vrr(0);
    Check(!read_applied().native_vrr_fps && accepted_reflex.frameLimitUs == *requested_limit,
          "no automatic pacing claim without an active driver interval");
    vrr->test_driver.interval_us = 17230;
    vrr->test_driver.dynamic = true;
    now_ns += 300'000'000;
    submit_vrr(0);
    Check(read_applied().native_vrr_fps == 116 && accepted_reflex.frameLimitUs == 7000,
          "a confirmed external DFG override also qualifies without a Nexus dynamic request");
    vrr->test_driver.fullscreen_vrr = false;
    now_ns += 300'000'000;
    submit_vrr(0);
    Check(!read_applied().native_vrr_fps && accepted_reflex.frameLimitUs == *requested_limit,
          "loss of fullscreen VRR restores the limit on the next game wait");
    vrr->test_driver.fullscreen_vrr = true;
    vrr->test_hz = 144;
    now_ns += 300'000'000;
    submit_vrr(0);
    Check(read_applied().native_vrr_fps == 138 && accepted_reflex.frameLimitUs == *requested_limit,
          "a different display cannot borrow the previous display's preset");
    requested_limit = mfg::FrameLimitUs(138);
    sleep();
    Check(accepted_reflex.frameLimitUs == 7000, "a new preset takes effect on the next wait");
    now_ns += 1'000'000'000;
    sleep();
    Check(!read_applied().native_vrr_fps && accepted_reflex.frameLimitUs == *requested_limit,
          "a stalled game owner cannot keep the additional limit suppressed indefinitely");
    requested_limit = saved_limit;
    native_adapter::state.present = original_present;
    native_adapter::state.present1 = original_present1;
    Check(native_adapter::HookedGameReflexOptions(game_reflex) == sl::Result::eOk,
          "restore the previous game settings for the remaining ownership checks");
    Check(received.mode == sl::DLSSGMode::eOn && received.numFramesToGenerate == 3 && !read_applied().dynamic.enabled
              && read_applied().history_epoch == resumed->history_epoch,
          "the saved fixed rate resumes without invalidating the game XeSS source pair");
    requested_dynamic.enabled = true;
    auto legacy = requested;
    legacy.structVersion = sl::kStructVersion4;
    Check(native_adapter::HookedSetOptions(game_view, legacy) == sl::Result::eOk
              && received.structVersion == sl::kStructVersion4 && received.mode == sl::DLSSGMode::eOn
              && read_applied().dynamic_supported == false,
          "an old game options layout never receives a synthetic v5 control");
    Check(native_adapter::HookedSetOptions(game_view, inactive) == sl::Result::eOk,
          "the game can turn off an adopted viewport");
    const auto after_game_off = sdk_options_calls;
    present();
    Check(sdk_options_calls == after_game_off && received.mode == sl::DLSSGMode::eOff && !read_applied().multiplier,
          "a dynamic request cannot turn a game-disabled feature back on");
    sleep();
    Check(accepted_reflex.frameLimitUs == 16000, "the game's own FG Off relinquishes the cap");
    Check(native_adapter::HookedSetOptions(game_view, requested) == sl::Result::eOk
              && received.mode == sl::DLSSGMode::eDynamic && read_applied().dynamic == requested_dynamic
              && read_applied().history_epoch != resumed->history_epoch && sdk_state_calls == 8,
          "only a new enabled game request resumes integration with a fresh guide history");

    const auto retired = output;
    rate::RegisterPresentOutput(owner, device_identity, native_identity, buffers);
    output = rate::MatchPresentOutput(owner, buffer);
    Check(output && retired != output && !rate::NativeSwapchain(retired)
              && !rate::NativeViewport(retired),
          "re-registration retires the old generation even on the same native swapchain");
    Check(!fg::native_options::UniqueControlledGameMfgOutput(device_identity)
              && !fg::native_options::GameMfgAppliedMultiplier(retired),
          "cached options cannot authorize a retired output on a worker");
    native_adapter::UpdateGameMfgBeforePresent(proxy.Get(), 0);
    Check(fg::native_options::UniqueControlledGameMfgOutput(device_identity) == output
              && fg::native_options::GameMfgAppliedMultiplier(output) == 4 && !read_applied().dynamic.enabled
              && !read_applied().dynamic_supported.has_value() && received.mode == sl::DLSSGMode::eOn,
          "the next accepted Present authorizes the new generation without inheriting the old capability");
    std::cout << "PASS game Streamline Dynamic MFG evidence=MOCK passive-state hot-switch fallback game-off\n";
    sleep();
    Check(accepted_reflex.frameLimitUs == 18000, "the new writer may own the cap after adoption");
    fg::native_options::ConfigureGameMfg(nullptr);
    Check(accepted_reflex.frameLimitUs == 16000 && accepted_reflex.idThread == 55,
          "disconnect restores the latest game request without depending on another Sleep");
    std::cout << "PASS game Streamline Reflex limit evidence=MOCK ownership hot-switch fallback restore\n";
    reflex.options = original_set_reflex;
    reflex.sleep = original_sleep;
    reflex.requested = original_request;
    reflex.refused_limit = original_refused;
    reflex.applied_limit.store(original_status);
    clock::game_limit_us.store(original_limit);
    clock::game_boost.store(original_boost);
    clock::output_reflex.store(original_private);
    clock::device_sleep.store(original_device_sleep);
    {
      std::unique_lock lock(native_adapter::game_mfg_options.mutex);
      native_adapter::game_mfg_options.viewports.erase(untagged_view);
      native_adapter::game_mfg_options.viewports.erase(other_view);
      native_adapter::PublishGameReflexOutputLocked();
    }
    rate::ReleaseNativeViewport(untagged_view);
    native_adapter::state.real = original;
    native_adapter::state.get_state = original_get_state;
  }
  sl::Resource back_buffer(sl::ResourceType::eTex2d, buffer_face.Get());
  sl::Resource source_texture(sl::ResourceType::eTex2d, source_face.Get());
  const sl::ResourceTag tags[] = {
      {&back_buffer, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent},
      {&source_texture, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate},
  };
  constexpr uint64_t resource_generation = 7;
  const rate::SourceIdentity framed_source{.handle = 11, .generation = 2,
      .device = reinterpret_cast<uintptr_t>(device.Get()), .resource = source, .resource_generation = resource_generation};
  auto reused_source = framed_source;
  ++reused_source.resource_generation;
  fg::native_options::ObserveBackBufferTags(7, tags, 2, 12, resource_generation);
  Check(output && rate::BindNativeTaggedSourceOutput(7, 12, framed_source)
            && rate::FindSourceOutput(framed_source) == output
            && !rate::BindNativeTaggedSourceOutput(7, 12, reused_source)
            && !rate::BindNativeTaggedSourceOutput(7, 11, framed_source),
        "successful framed Streamline tags resolve the actual viewport and canonical SR output resource");

  fg::native_options::ObserveBackBufferTags(7, tags + 1, 1, std::nullopt, resource_generation);
  Check(!rate::CaptureNativeLegacySourceTag(7), "a ScalingOutputColor tag alone supplies no output owner");
  fg::native_options::ObserveBackBufferTags(7, tags, 1);
  const auto legacy_tag = rate::CaptureNativeLegacySourceTag(7);
  const rate::SourceIdentity legacy_source{.handle = 1, .generation = 2,
      .device = reinterpret_cast<uintptr_t>(device.Get()), .resource = source,
      .resource_generation = resource_generation};
  Check(legacy_tag && rate::MatchNativeLegacySourceTag(*legacy_tag, source, resource_generation) == output
            && !rate::MatchNativeLegacySourceTag(*legacy_tag, source, resource_generation + 1)
            && rate::BindNativeLegacySourceOutput(legacy_source, *legacy_tag)
            && rate::FindSourceOutput(legacy_source) == output,
        "separately issued legacy tags prove the live SR resource generation");
  const sl::ResourceTag unbind(nullptr, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate);
  fg::native_options::ObserveBackBufferTags(7, &unbind, 1);
  Check(!rate::MatchNativeLegacySourceTag(*legacy_tag, source, resource_generation)
            && !rate::FindSourceOutput(legacy_source),
        "a legacy ScalingOutputColor unbind revokes its receipt and the proven SR relation");
  const sl::ResourceTag volatile_tags[] = {
      tags[0], {&source_texture, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eOnlyValidNow},
  };
  fg::native_options::ObserveBackBufferTags(7, volatile_tags, 2, std::nullopt, resource_generation);
  Check(!rate::CaptureNativeLegacySourceTag(7), "a volatile legacy SR tag supplies no later Evaluate proof");
  fg::native_options::ObserveBackBufferTags(7, tags, 2, std::nullopt, resource_generation);
  rate::ObservePresent(output, now_ns);
  const auto persistent_legacy_tag = rate::CaptureNativeLegacySourceTag(7);
  Check(persistent_legacy_tag && rate::BindNativeLegacySourceOutput(legacy_source, *persistent_legacy_tag),
        "legacy tag evidence survives Present and can prove the next Evaluate");

  native_adapter::state.real = +[](const sl::ViewportHandle&, const sl::DLSSGOptions&) { return sl::Result::eOk; };
  static uint32_t reported_frames;
  reported_frames = 120;
  native_adapter::state.get_state = +[](const sl::ViewportHandle&, sl::DLSSGState& result, const sl::DLSSGOptions*) {
    result.status = sl::DLSSGStatus::eOk;
    result.numFramesActuallyPresented = reported_frames;
    return sl::Result::eOk;
  };
  native_adapter::state.present = +[](IDXGISwapChain*, UINT, UINT, bool& skip) -> HRESULT {
    skip = false;
    return S_OK;
  };
  sl::DLSSGOptions options;
  options.mode = sl::DLSSGMode::eOn;
  const sl::ViewportHandle viewport(7);
  native_adapter::HookedSetOptions(viewport, options);
  const auto warm = [&](auto operation, std::chrono::milliseconds step) {
    const auto begin = std::chrono::steady_clock::now();
    for (auto index = 0; index <= 2400 / step.count(); ++index) {
      if (now_ns != 0) {
        now_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(step).count();
      } else {
        std::this_thread::sleep_until(begin + index * step);
      }
      operation();
    }
  };
  const auto sdk_marker = reinterpret_cast<fg::native_options::frame_source::SetMarker>(
      native_adapter::REFLEX_MARKER_HOOK[0].detour);
  const auto observe_marker = [&](uint32_t index) {
    ReflexFrameToken token;
    token.index = index;
    Check(sdk_marker(sl::PCLMarker::ePresentStart, token) == sl::Result::eOk,
          "the registered Reflex entry forwards a successful PresentStart");
  };
  native_adapter::reflex_marker.real = +[](sl::PCLMarker, const sl::FrameToken&) { return sl::Result::eOk; };
  uint32_t marker_index = 1'000'000;
  warm([&] {
    bool skip = true;
    rate::ObserveNativeEvaluation(output, 2, true, now_ns);
    observe_marker(++marker_index);
    Check(native_adapter::HookedPresent(proxy.Get(), 0, 0, skip) == S_OK && !skip,
          "outer Native SDK forwarding still returns the original routing decision");
  }, std::chrono::milliseconds(24));
  auto sample = rate::Read(output, now_ns);
  Check(!sample.available,
        "successful outer Native SDK wrapper calls with only Reflex diagnostics cannot supply the fixed estimate");
  std::cout << "NR_RELEASE_PARITY native-application-frame-count marker-only fixed-fps=unavailable\n";

  proxy->current_back_buffer = buffer_face.Get();
  uint32_t application_frame = 30;
  const auto send_tagged_present = [&](uint32_t frame) {
    // Tag only the current Backbuffer. The earlier paired SR tag is a
    // separate proof and must not be needed for application-frame counts.
    fg::native_options::ObserveBackBufferTags(7, tags, 1, frame);
    observe_marker(++marker_index);
    bool skip = true;
    Check(native_adapter::HookedPresent(proxy.Get(), 0, 0, skip) == S_OK && !skip,
          "Native SDK forwards the tagged current backbuffer through its outer Present wrapper");
  };
  warm([&] {
    rate::ObserveNativeEvaluation(output, 2, true, now_ns);
    send_tagged_present(++application_frame);
    send_tagged_present(application_frame);
  }, std::chrono::milliseconds(25));
  sample = rate::Read(output, now_ns);
  Check(sample.available && sample.source == rate::Source::NATIVE_FIXED && std::abs(sample.fps - 80.) < 0.001,
        "Backbuffer FrameTokens produce a deduplicated fixed estimate despite a conflicting diagnostic token");
  fg::native_options::ObserveBackBufferTags(7, tags, 1, ++application_frame);
  send_tagged_present(++application_frame);
  Check(!rate::Read(output, now_ns).available,
        "multiple FrameTokens for the current backbuffer cut coverage without a marker substitute");
  warm([&] {
    rate::ObserveNativeEvaluation(output, 2, true, now_ns);
    send_tagged_present(++application_frame);
  }, std::chrono::milliseconds(25));
  Check(rate::Read(output, now_ns).source == rate::Source::NATIVE_FIXED
            && rate::Read(output, now_ns).available, "unique tags reestablish coverage after ambiguity");
  proxy->current_back_buffer = source_face.Get();
  send_tagged_present(++application_frame);
  Check(!rate::Read(output, now_ns).available,
        "a FrameToken for a different backbuffer cannot extend the fixed estimate");
  std::cout << "NR_RELEASE_PARITY native-application-frame-count fixed-estimate"
               " source=NATIVE_FIXED fps=80 denominator-hz=40 multiplier=2"
               " duplicate=deduplicated conflicting-marker=ignored ambiguous/wrong-bb=unavailable\n";
  proxy->current_back_buffer = buffer_face.Get();
  warm([&] {
    sl::DLSSGState state;
    rate::ObserveNativeEvaluation(output, 2, true, now_ns);
    Check(native_adapter::HookedGetState(viewport, state, nullptr) == sl::Result::eOk,
          "passive GetState returns the application result");
  }, std::chrono::milliseconds(550));
  sample = rate::Read(output, now_ns);
  Check(sample.available && sample.source == rate::Source::NATIVE_STATE && !sample.multiplier_variable
            && sample.observed_multiplier == 0,
        "passive Native GetState becomes the preferred source and fixed counts need no denominator");
  const auto native_serial = sample.window_serial;
  const auto native_generation = rate::NativeBindingGeneration(output);
  const sl::Extent subrect{.width = 16, .height = 16};
  sl::Resource implicit_bb(sl::ResourceType::eTex2d, nullptr);
  const sl::ResourceTag extent_tags[] = {
      {&implicit_bb, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent, &subrect},
      {nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent, &subrect},
  };
  for (const auto& extent : extent_tags) {
    fg::native_options::ObserveBackBufferTags(7, tags, 1, ++application_frame);
    fg::native_options::ObserveBackBufferTags(7, &extent, 1, application_frame);
    Check(rate::Read(output, now_ns).window_serial == native_serial
              && rate::NativeBindingGeneration(output) == native_generation
              && !rate::TakeNativeApplicationFrame(output, native_generation, buffer, now_ns),
          "extent-only Backbuffer metadata preserves output and fixed SDK counts, with no application-frame proof");
  }
  Check(rate::CaptureNativeLegacySourceTag(7) && rate::BindNativeLegacySourceOutput(legacy_source, *persistent_legacy_tag),
        "global legacy evidence survives cadence staleness and later Evaluates until explicit replacement or release");
  options.numFramesToGenerate = 3;
  native_adapter::HookedSetOptions(sl::ViewportHandle(8), options);
  Check(rate::Read(output, now_ns).window_serial == native_serial,
        "another viewport's successful Native Options preserve the bound output");

  // Start a new viewport binding with no outer Present history. Only the SDK
  // responses supply FPS. Completed NR costs and delivery are MOCK inputs.
  const sl::ResourceTag remove_back_buffer(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent);
  fg::native_options::ObserveBackBufferTags(7, &remove_back_buffer, 1);
  Check(!rate::Read(output, now_ns).available && !rate::CaptureNativeLegacySourceTag(7)
            && !rate::FindSourceOutput(legacy_source),
        "explicit Backbuffer removal revokes the viewport association rather than acting as extent metadata");
  fg::native_options::ObserveBackBufferTags(7, tags, 2, 13, resource_generation);
  options.numFramesToGenerate = 1;
  Check(native_adapter::HookedSetOptions(viewport, options) == sl::Result::eOk
            && rate::BindNativeTaggedSourceOutput(7, 13, framed_source),
        "fixed SDK control starts with the live tagged output and accepted On options");
  constexpr adaptive::Settings target{.enabled = true, .target_fps = 100.f, .minimum_scale = 0.33f, .prepared_levels = 2};
  adaptive::Sizes upper{}, floor{};
  upper[0] = {.width = 1920, .height = 1080};
  floor[0] = {.width = 634, .height = 356};
  constexpr auto tick_interval = std::chrono::milliseconds(100);
  constexpr auto sdk_interval = std::chrono::milliseconds(1500);
  constexpr auto test_duration = std::chrono::milliseconds(22'500);
  constexpr double MOCK_UPPER_GPU_US = 3100.;
  constexpr double MOCK_LOWER_GPU_US = 2200.;
  const auto observe_mock_gpu = [&](adaptive::Session* session, uint64_t sequence, int64_t now_ns) {
    session->ObserveGpu({.generation = session->status.generation, .frame = sequence,
        .sequence = sequence, .context = 1, .recorded_ns = now_ns, .completed_ns = now_ns,
        .total_us = (session->active_level == 0 ? MOCK_UPPER_GPU_US : MOCK_LOWER_GPU_US),
        .valid = true, .stable = true, .sampling_generation = session->sampling_generation}, now_ns);
  };
  const auto prepare_from_sdk = [&](adaptive::Session* session, const rate::Snapshot& output_sample, int64_t now_ns) {
    session->Prepare(target, upper, floor, output_sample.output.generation,
        {.available = output_sample.available, .source = static_cast<uint64_t>(output_sample.source),
         .generation = output_sample.source_generation, .configuration = output_sample.configuration_generation,
         .serial = output_sample.window_serial, .begin_ns = output_sample.window_begin_ns,
         .end_ns = output_sample.window_end_ns, .fps = output_sample.fps, .mad = output_sample.fps_mad,
         .observed_multiplier = output_sample.observed_multiplier,
         .multiplier_variable = output_sample.multiplier_variable,
         .split_available = output_sample.split_available, .split_fps = output_sample.split_fps,
         .owner = output_sample.output.generation, .rate_multiplier = output_sample.rate_multiplier,
         .rate_comparable = output_sample.rate_comparable}, now_ns, true, false);
  };
  adaptive::Session controller;
  uint64_t low_generation = 0;
  int64_t last_read_ns = 0;
  bool accepted = false;
  for (int tick = 0; tick <= test_duration / tick_interval && !accepted; ++tick) {
    now_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(tick_interval).count();
    rate::ObserveNativeEvaluation(output, 2, true, now_ns);
    if (tick % (sdk_interval / tick_interval) == 0) {
      const bool full_low_interval = controller.active_level == 1 && controller.applied_ns <= last_read_ns;
      reported_frames = (full_low_interval ? 150u : 120u);
      sl::DLSSGState state;
      Check(native_adapter::HookedGetState(viewport, state, nullptr) == sl::Result::eOk,
            "fixed control receives each low-frequency count through the passive SDK wrapper");
      last_read_ns = now_ns;
    }
    sample = rate::Read(output, now_ns);
    observe_mock_gpu(&controller, static_cast<uint64_t>(tick + 1), now_ns);
    prepare_from_sdk(&controller, sample, now_ns);
    if (tick == 0) {
      controller.UpdatePreparation(controller.preparation_epoch, 2, 2, adaptive::Reason::PREPARING, now_ns);
    }
    if (controller.trial && low_generation == 0) {
      Check(sample.available && sample.output == output && sample.source == rate::Source::NATIVE_STATE
                && !sample.multiplier_variable && sample.observed_multiplier == 0
                && std::abs(sample.fps - 80.) < 2. && controller.status.ready_levels == 2
                && controller.level == 1 && controller.active_level == 0 && controller.status.applied == upper
                && sample.split_available && sample.split_fps == std::array{80., 80.},
            "fixed 80 FPS SDK counts without outer Presents request a ready lower tier automatically");
      low_generation = controller.status.generation;
    }
    if (controller.status.generation != controller.applied_generation) {
      controller.Applied(controller.status.generation, controller.status.requested, now_ns);
    }
    accepted = low_generation != 0 && !controller.trial;
  }
  Check(accepted && controller.level == 1 && controller.active_level == 1
            && controller.status.applied == floor
            && controller.applied_generation == low_generation && controller.status.reason == adaptive::Reason::OBSERVING
            && sample.available && sample.output == output && sample.source == rate::Source::NATIVE_STATE
            && !sample.multiplier_variable && sample.observed_multiplier == 0
            && std::abs(sample.fps - 100.) < 2. && sample.window_begin_ns >= controller.stable_after_ns
            && std::abs(controller.status.gpu_ms - MOCK_LOWER_GPU_US / 1000.) < 0.001,
        "fixed 100 FPS SDK counts hold the delivered lower tier while independent MOCK costs remain observable");
  std::cout << "PASS Native fixed low-frequency SDK counts request and accept the lower tier evidence=MOCK"
            << " baseline_fps=" << controller.baseline_fps << " accepted_fps=" << sample.fps << '\n';
  std::cout << "NR_RELEASE_PARITY native-application-frame-count fixed-state"
               " source=NATIVE_STATE intervals-ms=1500 denominator=unknown trial-fps=80 accepted-fps=100\n";

  rate::ReleaseNativeViewport(7);
  options.mode = sl::DLSSGMode::eAuto;
  fg::native_options::ObserveBackBufferTags(7, tags, 1);
  Check(native_adapter::HookedSetOptions(viewport, options) == sl::Result::eOk,
        "dynamic control starts on the same output under a new viewport binding");
  native_adapter::state.present1 = +[](IDXGISwapChain*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*, bool& skip)
      -> HRESULT {
    skip = false;
    return S_OK;
  };
  adaptive::Session dynamic;
  uint64_t sequence = 0;
  reported_frames = 120;
  const auto dynamic_interval = [&](uint32_t first_tag, uint32_t last_tag) {
    for (uint32_t frame = 0; frame < 60; ++frame) {
      now_ns += 25'000'000;
      observe_marker(++marker_index);
      if (frame >= first_tag && frame <= last_tag) {
        fg::native_options::ObserveBackBufferTags(7, tags, 1, ++application_frame);
      }
      bool skip = true;
      Check(native_adapter::HookedPresent1(proxy.Get(), 0, 0, nullptr, skip) == S_OK && !skip,
            "Native Present1 preserves the application's SDK result");
      if (frame == 59) {
        sl::DLSSGState state;
        Check(native_adapter::HookedGetState(viewport, state, nullptr) == sl::Result::eOk,
              "Native GetState returns the SDK count across the current coverage interval");
      }
      sample = rate::Read(output, now_ns);
      observe_mock_gpu(&dynamic, ++sequence, now_ns);
      prepare_from_sdk(&dynamic, sample, now_ns);
      dynamic.UpdatePreparation(dynamic.preparation_epoch, 2, 2, adaptive::Reason::PREPARING, now_ns);
      if (dynamic.status.generation != dynamic.applied_generation) {
        dynamic.Applied(dynamic.status.generation, dynamic.status.requested, now_ns);
      }
    }
  };
  for (int interval = 0; interval < 9; ++interval) {
    dynamic_interval(60, 0);
  }
  Check(sample.available && sample.source == rate::Source::NATIVE_STATE && sample.multiplier_variable
            && sample.observed_multiplier == 0 && std::abs(sample.fps - 80.) < 0.001
            && !dynamic.trial && dynamic.active_level == 0 && dynamic.status.reason == adaptive::Reason::COLLECTING,
        "dynamic SDK output stays at 80 FPS but diagnostic-only Presents cannot drive a trial");
  for (int interval = 0; interval < 9 && !dynamic.trial; ++interval) {
    dynamic_interval(0, 59);
  }
  Check(sample.available && sample.source == rate::Source::NATIVE_STATE && sample.multiplier_variable
            && std::abs(sample.observed_multiplier - 2.) < 0.001 && dynamic.trial && dynamic.active_level == 1,
        "full current-backbuffer token coverage restores dynamic sampling and requests the lower tier");
  const auto dynamic_low_generation = dynamic.applied_generation;
  const auto dynamic_low_applied_ns = dynamic.applied_ns;
  for (int frame = 0; frame < 60; ++frame) {
    now_ns += 25'000'000;
    if (frame == 0 || frame == 59) {
      send_tagged_present(++application_frame);
    } else {
      observe_marker(++marker_index);
      bool skip = true;
      Check(native_adapter::HookedPresent1(proxy.Get(), 0, 0, nullptr, skip) == S_OK && !skip,
            "unidentified SDK calls continue through the middle of the sample");
    }
  }
  sl::DLSSGState state;
  Check(native_adapter::HookedGetState(viewport, state, nullptr) == sl::Result::eOk,
        "SDK output count survives the middle coverage gap");
  sample = rate::Read(output, now_ns);
  prepare_from_sdk(&dynamic, sample, now_ns);
  Check(sample.available && sample.source == rate::Source::NATIVE_STATE && sample.observed_multiplier == 0
            && std::abs(sample.fps - 80.) < 0.001 && !dynamic.trial && dynamic.level == 1
            && dynamic.status.requested == floor && dynamic.status.applied == floor
            && dynamic.applied_generation == dynamic_low_generation && dynamic.applied_ns == dynamic_low_applied_ns
            && dynamic.status.reason == adaptive::Reason::COLLECTING,
        "fresh endpoint tags cannot bridge a middle gap and the already delivered lower tier remains active");
  for (int interval = 0; interval < 9 && dynamic.status.reason != adaptive::Reason::AT_MINIMUM; ++interval) {
    dynamic_interval(0, 59);
  }
  Check(sample.available && std::abs(sample.observed_multiplier - 2.) < 0.001
            && sample.window_begin_ns >= dynamic.stable_after_ns && sample.split_available
            && dynamic.status.reason == adaptive::Reason::AT_MINIMUM
            && dynamic.applied_generation == dynamic_low_generation && dynamic.applied_ns == dynamic_low_applied_ns,
        "a continuous new token window resumes FPS decisions on the same delivered minimum");
  const auto old_binding = rate::NativeBindingGeneration(output);
  static const sl::ResourceTag* replacement_binding_tag = nullptr;
  replacement_binding_tag = tags;
  native_adapter::state.present = +[](IDXGISwapChain*, UINT, UINT, bool& skip) -> HRESULT {
    rate::ReleaseNativeViewport(7);
    fg::native_options::ObserveBackBufferTags(9, replacement_binding_tag, 1);
    skip = false;
    return S_OK;
  };
  fg::native_options::ObserveBackBufferTags(7, tags, 1, ++application_frame);
  bool skip = true;
  Check(native_adapter::HookedPresent(proxy.Get(), 0, 0, skip) == S_OK && !skip
            && rate::NativeBindingGeneration(output) != old_binding,
        "the real SDK return crosses a newly bound viewport on the same output");
  {
    const std::shared_lock lock(rate::internal::state.mutex);
    Check(rate::internal::FindOutput(output)->native.applications == 0,
          "the old invocation cannot contribute an application frame to the new binding");
  }
  replacement_binding_tag = nullptr;
  std::cout << "PASS Native dynamic SDK coverage and recovery evidence=MOCK\n";
  std::cout << "NR_RELEASE_PARITY native-application-frame-count dynamic-state"
               " source=NATIVE_STATE fps=80 marker-only=collecting full-tags=trial"
               " middle-gap=kept-low full-window=at-minimum old-binding=discarded\n";

  rate::DestroyPresentOutput(owner);
  rate::ReleaseNative();
  native_adapter::state.real = nullptr;
  native_adapter::state.get_state = nullptr;
  native_adapter::state.present = nullptr;
  native_adapter::state.present1 = nullptr;
  now_ns = 0;
  native_adapter::reflex_marker.real = nullptr;
  proxy->current_back_buffer.Reset();

  const auto original_sdk = adapter::modules[0].real;
  const auto original_proxy = adapter::proxies[0].real;
  auto context = std::make_shared<adapter::Context>();
  context->device_identity.Attach(new ReceiptDeviceIdentity());
  context->proxy_identity = adapter::Identity(proxy.Get());
  static uint32_t xe_reported_frames;
  xe_reported_frames = 2;
  context->get_status = +[](void*, xefg::abi::PresentStatus* status) {
    *status = {.frames_presented = xe_reported_frames, .enabled = 1};
    return 0;
  };
  context->init.max_interpolated = 3;
  void* handle = context.get();
  adapter::state.contexts.emplace(handle, context);
  adapter::modules[0].real[5] = reinterpret_cast<void*>(+[](void*, uint32_t) { return 0; });
  adapter::modules[0].real[9] = reinterpret_cast<void*>(+[](void*, uint32_t) { return 0; });
  adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
  uint32_t id = 0;
  warm([&] {
    Check(Hooks::PresentId(handle, ++id) == 0 && adapter::ProxyHooks<0>::Present(proxy.Get(), 0, 0) == S_OK,
          "XeFG accepts a new application frame and completes its proxy Present");
    Check(Hooks::PresentId(handle, id) == 0 && adapter::ProxyHooks<0>::Present(proxy.Get(), 0, 0) == S_OK,
          "XeFG accepts a distinct outer Present of the same application frame");
  }, std::chrono::milliseconds(40));
  const auto xe_output = context->output_identity;
  sample = rate::Read(xe_output, rate::NowNs());
  Check(sample.available && sample.source == rate::Source::XEFG_STATUS
            && sample.observed_multiplier > 3.9 && sample.observed_multiplier < 4.1,
        "distinct outer XeFG calls of the same Present ID count only the extra output frames");
  Check(Hooks::NumInterpolated(handle, 1) == 0, "XeFG setter passes through its SDK result");
  const auto after_setter = rate::Read(xe_output, rate::NowNs());
  Check(after_setter.available && after_setter.source_generation == sample.source_generation
            && after_setter.window_serial == sample.window_serial && after_setter.requested_multiplier == 2,
        "XeFG setter metadata preserves the measured window from the real proxy");
  Check(adapter::ProxyHooks<0>::Present(proxy.Get(), 0, DXGI_PRESENT_TEST) == S_OK
            && rate::Read(xe_output, rate::NowNs()).window_serial == after_setter.window_serial,
        "a serialized XeFG TEST call does not consume application cadence or SDK output");
  auto late = adapter::BeginPresent(proxy.Get(), 0);
  adapter::BeforeResize(proxy.Get());
  adapter::EndPresent(&late, S_OK);
  Check(!rate::IsCurrentOutput(xe_output) && !context->output_identity,
        "XeFG never publishes an old invocation against the resized output");

  // Each successful SDK call contributes to its measured interval. Keep the
  // application cadence fixed while changing only the counts.
  constexpr int APP_FPS = 60;
  constexpr int SETTER_FRAME = 5 * APP_FPS;
  constexpr int COUNTS_CHANGE_FRAME = 6 * APP_FPS;
  adaptive::Session xe_controller;
  const auto xe_begin = rate::NowNs();
  int64_t counts_changed_ns = 0;
  uint64_t xe_low_generation = 0;
  double upper_fps = 0.;
  bool held_minimum = false;
  Check(Hooks::NumInterpolated(handle, 1) == 0, "XeFG fixed-cadence control starts with a successful 2x request");
  for (int frame = 0; frame <= 20 * APP_FPS && !held_minimum; ++frame) {
    rate::test_now_ns = xe_begin + frame * 1'000'000'000LL / APP_FPS;
    Check(Hooks::PresentId(handle, ++id) == 0 && adapter::ProxyHooks<0>::Present(proxy.Get(), 0, 0) == S_OK,
          "the XeFG proxy completes one application Present at 60 Hz with its own SDK count");
    const auto now_ns = rate::NowNs();
    observe_mock_gpu(&xe_controller, static_cast<uint64_t>(frame + 1), now_ns);
    sample = rate::Read(context->output_identity, now_ns);
    prepare_from_sdk(&xe_controller, sample, now_ns);
    if (frame == 0) {
      xe_controller.UpdatePreparation(xe_controller.preparation_epoch, 2, 2, adaptive::Reason::PREPARING, now_ns);
    }
    if (frame == SETTER_FRAME || frame == COUNTS_CHANGE_FRAME) {
      const auto expected_request = (frame == SETTER_FRAME ? 2u : 1u);
      Check(sample.available && sample.source == rate::Source::XEFG_STATUS
                && std::abs(sample.fps - 120.) < 4. && std::abs(sample.observed_multiplier - 2.) < 0.01
                && sample.requested_multiplier == expected_request && !xe_controller.trial
                && xe_controller.level == 0 && xe_controller.status.applied == upper
                && xe_controller.status.reason == adaptive::Reason::OBSERVING,
            "XeFG holds the confirmed upper tier at 120 FPS while only the successful request changes");
      if (frame == SETTER_FRAME) {
        upper_fps = sample.fps;
        Check(Hooks::NumInterpolated(handle, 0) == 0, "XeFG passes a 1x request through the real setter wrapper");
        const auto request_only = rate::Read(context->output_identity, rate::NowNs());
        Check(request_only.available && request_only.source_generation == sample.source_generation
                  && request_only.window_serial == sample.window_serial && request_only.requested_multiplier == 1,
              "the real XeFG setter leaves the 120 FPS window intact before the SDK count changes");
      } else {
        xe_reported_frames = 1;
        counts_changed_ns = now_ns;
      }
    }
    if (xe_controller.trial && xe_low_generation == 0) {
      Check(frame > COUNTS_CHANGE_FRAME && sample.available && sample.source == rate::Source::XEFG_STATUS
                && sample.window_begin_ns >= counts_changed_ns && sample.split_available
                && std::abs(sample.fps - 60.) < 2. && std::abs(sample.observed_multiplier - 1.) < 0.01
                && xe_controller.level == 1 && xe_controller.active_level == 0
                && xe_controller.status.applied == upper && xe_controller.status.ready_levels == 2,
            "only the changed XeFG SDK count requests the ready lower tier automatically");
      xe_low_generation = xe_controller.status.generation;
    }
    if (xe_low_generation != 0 && xe_controller.status.reason == adaptive::Reason::AT_MINIMUM) {
      Check(sample.available && sample.source == rate::Source::XEFG_STATUS
                && sample.window_begin_ns >= xe_controller.stable_after_ns
                && std::abs(sample.fps - 60.) < 2. && std::abs(sample.observed_multiplier - 1.) < 0.01
                && std::abs(xe_controller.status.gpu_ms - MOCK_LOWER_GPU_US / 1000.) < 0.001
                && xe_controller.level == 1 && xe_controller.active_level == 1
                && xe_controller.applied_generation == xe_low_generation && xe_controller.status.requested == floor,
            "full 60 FPS windows at both tiers hold the delivered minimum while independent MOCK costs remain observable");
      held_minimum = true;
    }
    if (xe_controller.status.generation != xe_controller.applied_generation) {
      xe_controller.Applied(xe_controller.status.generation, xe_controller.status.requested, now_ns);
    }
  }
  Check(held_minimum && xe_controller.active_level == 1 && xe_controller.status.applied == floor,
        "the XeFG controller remains at the automatically delivered minimum");
  std::cout << "PASS XeFG SDK counts drive descent and hold the minimum at fixed application cadence evidence=MOCK"
            << " upper_fps=" << upper_fps << " minimum_fps=" << sample.fps << '\n';
  rate::ReleaseXeFGOutput(context->output_identity);
  adapter::state.contexts.erase(handle);
  adapter::modules[0].real = original_sdk;
  adapter::proxies[0].real = original_proxy;
  rate::test_now_ns = 0;
  std::cout << "PASS output SDK callback ownership and count provenance evidence=MOCK\n";
}
}  // namespace output_framerate_sdk_cases
