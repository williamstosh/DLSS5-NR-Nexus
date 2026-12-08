/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

#include <temporal/standalone_xefg_direct.hpp>
#include <temporal/standalone_xefg_direct_gate_pacing.hpp>
#include <temporal/standalone_xefg_present_adapter.hpp>

namespace standalone_xefg_direct_cases {
namespace sdk = renodx::addons::dlss5::temporal_backend::standalone_xefg;
namespace direct = renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct;
namespace adapter = renodx::addons::dlss5::temporal_backend::standalone_xefg_present;

template <typename Check>
void RunPacingSelection(const Check& check) {
  using sdk::PacingAdmission;
  using sdk::PacingAttempt;
  using sdk::PacingMode;
  using direct::BatchPacingOwner;
  sdk::PacingSelection selected;
  check(selected.Admission(1) == PacingAdmission::NEXUS && selected.Admission(2) == PacingAdmission::TRY_DRIVER,
        "the default uses Nexus at 2x and prefers the driver at 3x");
  selected.Select(PacingMode::DRIVER_PREFERRED, 3);
  selected.RecordAttempt(PacingAttempt::DRIVER_REJECTED);
  check(!selected.StrictBlock(), "automatic pacing leaves later Intel SDK batches available after driver refusal");
  selected.Select(PacingMode::INTEL_SDK, 3);
  check(selected.Admission(3) == PacingAdmission::INTEL_SDK && selected.Admission(1) == PacingAdmission::NEXUS,
        "Intel SDK selection does not attempt the driver and leaves the independent 2x path with Nexus");

  selected.Select(PacingMode::NVIDIA_DRIVER, 3);
  const auto next_source = [&](bool driver_path_available = true) {
    return sdk::StrictPacingSourceBlock(PacingMode::NVIDIA_DRIVER, 3, driver_path_available, selected.StrictBlock());
  };
  check(selected.Admission(3) == PacingAdmission::REQUIRE_DRIVER && !next_source(),
        "strict NVIDIA admits initial high-multiplier sources to the real driver attempt");
  selected.RecordAttempt(PacingAttempt::WARMUP);
  check(!next_source(), "warmup leaves the next strict source eligible to establish cadence");
  selected.RecordAttempt(PacingAttempt::DRIVER_NOT_CONFIRMED);
  direct::BatchPacing admitted{.gate = 7};
  check(!admitted.CanSkipSdkPace()
            && admitted.OnFirstPresent(true) == BatchPacingOwner::NVIDIA_DRIVER && admitted.CanSkipSdkPace()
            && !next_source(),
        "strict NVIDIA can confirm when the accepted driver gate's first I actually submits");

  direct::BatchPacing started;
  selected.RecordAttempt(PacingAttempt::DRIVER_REJECTED);
  check(started.OnFirstPresent(true) == BatchPacingOwner::INTEL_SDK && !started.CanSkipSdkPace(),
        "the already-started rejected batch retains Intel submission and pacing");
  check(next_source() == PacingAttempt::DRIVER_REJECTED && !selected.Select(PacingMode::NVIDIA_DRIVER, 3)
            && next_source() == PacingAttempt::DRIVER_REJECTED,
        "subsequent strict admissions stay base-only during the retry delay");
  check(next_source(false) == PacingAttempt::DRIVER_UNAVAILABLE
            && !sdk::StrictPacingSourceBlock(PacingMode::NVIDIA_DRIVER, 1, false, selected.StrictBlock()),
        "missing driver output blocks strict high-multiplier I and leaves 2x unaffected");

  selected.Select(PacingMode::NVIDIA_DRIVER, 2);
  check(!selected.StrictBlock() && !next_source(), "changing multiplier allows a new strict attempt");
  selected.RecordAttempt(PacingAttempt::DRIVER_REJECTED);
  selected.Select(PacingMode::INTEL_SDK, 2);
  selected.Select(PacingMode::NVIDIA_DRIVER, 2);
  check(!selected.StrictBlock() && !next_source(), "switching away and back allows a new strict attempt");

  sdk::PacingSelection recovery;
  const sdk::PacingSelection::Clock::time_point start{};
  const auto retry_at = start + std::chrono::seconds(2);
  recovery.Select(PacingMode::NVIDIA_DRIVER, 2, start);
  recovery.RecordAttempt(PacingAttempt::DRIVER_UNAVAILABLE, start);
  check(!recovery.Select(PacingMode::NVIDIA_DRIVER, 2, retry_at - std::chrono::milliseconds(1))
            && recovery.StrictBlock() == PacingAttempt::DRIVER_UNAVAILABLE,
        "strict cold-start failure keeps following sources base-only until the retry boundary");
  check(!recovery.Select(PacingMode::NVIDIA_DRIVER, 2, retry_at) && !recovery.StrictBlock(),
        "the same strict selection can retry without resetting the current SDK batch");
  recovery.RecordAttempt(PacingAttempt::WARMUP, retry_at);
  check(!recovery.StrictBlock(), "warming the new strict attempt leaves the next source eligible");
  recovery.RecordAttempt(PacingAttempt::DRIVER_REJECTED, retry_at);
  check(recovery.StrictBlock() == PacingAttempt::DRIVER_REJECTED
            && recovery.Select(PacingMode::NVIDIA_DRIVER, 3, retry_at) && !recovery.StrictBlock(),
        "a refused retry stays base-only until another probe or an effective count change");

  adapter::Owner managed;
  managed.window.reset();
  managed.handoff = std::make_unique<adapter::Handoff>();
  auto& handoff = *managed.handoff;
  handoff.base_active = true;
  handoff.replacement = std::make_unique<sdk::Window>();
  handoff.setup.settings = {.interpolations = 2, .pacing_mode = PacingMode::NVIDIA_DRIVER};
  handoff.result = XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
  handoff.ready.store(true);
  const bool kept_base = adapter::SelectBase(&managed, handoff.setup.settings);
  check(kept_base && !handoff.worker.joinable(), "a rejected replacement is not rebuilt each source for the same request");

  const sdk::Settings intel{.interpolations = 2, .pacing_mode = PacingMode::INTEL_SDK};
  const bool kept_base_on_change = adapter::SelectBase(&managed, intel);
  const bool retried_policy = handoff.worker.joinable();
  if (retried_policy) handoff.worker.join();
  check(kept_base_on_change && retried_policy && handoff.setup.settings.pacing_mode == PacingMode::INTEL_SDK,
        "a policy-only change can retry replacement while the host retains B");

  handoff.result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
  handoff.ready.store(true);
  const bool kept_base_while_busy = adapter::SelectBase(&managed, intel);
  const bool retried_busy = handoff.worker.joinable();
  if (retried_busy) handoff.worker.join();
  check(kept_base_while_busy && retried_busy,
        "transient retirement or initialization can retry on the next source without a setting change");
}

template <typename Check>
void RunFirstPresentOwnership(const Check& check) {
  RunPacingSelection(check);
  for (UINT interval = 0; interval <= 4; ++interval) {
    check(direct::DriverMeter::SupportsPresent(interval, 0)
              && direct::DriverMeter::SupportsPresent(interval, DXGI_PRESENT_ALLOW_TEARING) == (interval == 0)
              && !direct::DriverMeter::SupportsPresent(interval, DXGI_PRESENT_TEST)
              && !direct::DriverMeter::SupportsPresent(interval, DXGI_PRESENT_DO_NOT_WAIT),
          "driver metering accepts the original DXGI sync interval and ordinary flip flags");
  }
  check(!direct::DriverMeter::SupportsPresent(5, 0), "invalid DXGI sync interval cannot start driver metering");
  using Meter = direct::DriverMeter;
  using ResetState = Meter::ResetState;
  constexpr UINT no_independent_flip = direct::nvapi::FLIP_CONFIG_FEEDBACK_NO_IFLIP;
  check(Meter::Receipt{.called = true, .accepted = true}.ResetResult() == ResetState::COMPLETE,
        "a confirmed zero-frame request clears the reset state");
  check(Meter::Receipt{.called = true, .feedback = no_independent_flip}.ResetResult()
            == ResetState::WAITING_FOR_INDEPENDENT_FLIP,
        "a zero-frame NO_IFLIP leaves the target pending with a distinct retry state");
  check(Meter::Receipt{.called = true, .feedback = no_independent_flip | 2u}.ResetResult() == ResetState::FAILED
            && Meter::Receipt{.called = true, .status = direct::nvapi::INVALID_ARGUMENT,
                              .feedback = no_independent_flip}.ResetResult() == ResetState::FAILED,
        "a combined feedback mask or a failed NVAPI call does not qualify for a same-target probe");
  check(!Meter::Receipt{.called = true, .feedback = no_independent_flip}.AddsResetTarget()
            && Meter::Receipt{.called = true, .accepted = true}.AddsResetTarget()
            && Meter::Receipt{.called = true, .feedback = no_independent_flip | 2u}.AddsResetTarget(),
        "cold NO_IFLIP alone creates no reset obligation; admitted and ambiguous configurations still do");
  using direct::BatchPacingOwner;
  direct::BatchPacing metered{.gate = 7};
  check(!metered.CanSkipSdkPace(), "a queued gate alone cannot skip Intel Pace");
  check(metered.OnFirstPresent(true) == BatchPacingOwner::NVIDIA_DRIVER && metered.CanSkipSdkPace(),
        "accepted first I and its gate transfer pacing to NVIDIA");

  direct::BatchPacing rejected{.gate = 8};
  check(!rejected.OnFirstPresent(false).has_value() && !rejected.CanSkipSdkPace(),
        "a rejected first I publishes no pacing owner and leaves Intel Pace enabled");
  direct::BatchPacing sdk_fallback;
  check(sdk_fallback.OnFirstPresent(true) == BatchPacingOwner::INTEL_SDK && !sdk_fallback.CanSkipSdkPace(),
        "an accepted first I without a gate stays with the Intel SDK");
  direct::BatchPacing resetting{.gate = 9, .reset_pending = true};
  check(resetting.OnFirstPresent(true) == BatchPacingOwner::UNCONFIRMED && !resetting.CanSkipSdkPace(),
        "a pending driver reset cannot publish NVIDIA ownership or bypass SDK pacing");

  const bool no_controller = !direct::internal::current_controller.load();
  check(no_controller, "the hook fixture starts without an SDK owner");
  if (!no_controller) return;

  struct OriginalCalls {
    unsigned first = 0;
    unsigned base = 0;
    unsigned pace = 0;
    bool arguments_correct = true;
    bool reject_generated = true;
  } calls;
  const auto old_present = std::exchange(direct::internal::original_present,
      +[](void* presenter, UINT interval, UINT flags, uint64_t frame, const DXGI_PRESENT_PARAMETERS* parameters,
          ID3D12Resource* const* images, bool generated) -> HRESULT {
        auto* calls = static_cast<OriginalCalls*>(presenter);
        calls->arguments_correct &= interval == 1 && flags == 0 && frame == 12 && parameters != nullptr
            && images == nullptr && GetLastError() == ERROR_SUCCESS;
        if (generated) {
          ++calls->first;
          if (calls->reject_generated) {
            SetLastError(ERROR_RETRY);
            return DXGI_ERROR_WAS_STILL_DRAWING;
          }
          return S_OK;
        }
        ++calls->base;
        return S_OK;
      });
  const auto old_pace = std::exchange(direct::internal::original_pace,
      +[](void* presenter, const void* bundle, uint8_t first_fence, const void* summary, uint32_t index) {
        auto* calls = static_cast<OriginalCalls*>(presenter);
        ++calls->pace;
        calls->arguments_correct &= bundle == presenter && first_fence == 1 && summary == nullptr && index == 1;
        return true;
      });
  const DXGI_PRESENT_PARAMETERS parameters{};
  SetLastError(ERROR_SUCCESS);
  const auto first_result = direct::internal::HookPresent(&calls, 1, 0, 12, &parameters, nullptr, true);
  const auto first_error = GetLastError();
  const bool pace_result = direct::internal::HookPace(&calls, &calls, 1, nullptr, 1);
  SetLastError(ERROR_SUCCESS);
  const auto base_result = direct::internal::HookPresent(&calls, 1, 0, 12, &parameters, nullptr, false);
  check(first_result == DXGI_ERROR_WAS_STILL_DRAWING && first_error == ERROR_RETRY && pace_result && base_result == S_OK
            && calls.first == 1 && calls.pace == 1 && calls.base == 1 && calls.arguments_correct,
        "unowned hooks forward failed I, Intel Pace and B to the original entries exactly once");

  sdk::PacingSelection strict;
  strict.Select(sdk::PacingMode::NVIDIA_DRIVER, 3);
  calls.reject_generated = false;
  const auto present_source = [&](bool refuse_driver) {
    const bool admitted = !sdk::StrictPacingSourceBlock(sdk::PacingMode::NVIDIA_DRIVER, 3, true, strict.StrictBlock());
    bool submitted = true;
    for (unsigned position = 0; admitted && position < 3; ++position) {
      if (position == 0 && refuse_driver) {
        strict.RecordAttempt(sdk::PacingAttempt::DRIVER_REJECTED);
      }
      SetLastError(ERROR_SUCCESS);
      submitted &= direct::internal::HookPresent(&calls, 1, 0, 12, &parameters, nullptr, true) == S_OK;
    }
    SetLastError(ERROR_SUCCESS);
    return direct::internal::HookPresent(&calls, 1, 0, 12, &parameters, nullptr, false) == S_OK && submitted;
  };
  check(present_source(true) && calls.first == 4 && calls.base == 2,
        "the source admitted before refusal forwards all three I and one B to the SDK");
  check(present_source(false) && present_source(false) && calls.first == 4 && calls.base == 4,
        "two sources after a strict refusal forward one base each and no generated submits");
  strict.Select(sdk::PacingMode::INTEL_SDK, 3);
  strict.Select(sdk::PacingMode::NVIDIA_DRIVER, 3);
  check(present_source(false) && calls.first == 7 && calls.base == 5 && calls.arguments_correct,
        "reselecting the driver admits the next full source group");
  direct::internal::original_pace = old_pace;
  direct::internal::original_present = old_present;
}

template <typename Check>
void RunFirstGateFeedback(const Check& check) {
  {
    using direct::retrace::OutputRetraceObserver;
    OutputRetraceObserver observer;
    const auto exit_requested = std::make_shared<std::atomic<bool>>(false);
    const auto wait_until = [](auto predicate) {
      const auto deadline = GetTickCount64() + 1500;
      while (!predicate() && GetTickCount64() < deadline) {
        Sleep(1);
      }
      return predicate();
    };
    for (const auto failure : {DXGI_STATUS_OCCLUDED, DXGI_ERROR_NOT_CURRENTLY_AVAILABLE, E_FAIL}) {
      exit_requested->store(false);
      const bool started = observer.Start(1, [exit_requested, failure] {
        Sleep(1);
        return (exit_requested->load() ? failure : S_OK);
      });
      check(started && wait_until([&] { return observer.Read().has_value(); }),
            "a retrace observer publishes fresh waits on the same binding");
      check(!observer.CanStart() && !observer.Start(1, [] { return E_FAIL; }),
            "a retrace wait already running cannot be replaced");
      exit_requested->store(true);
      const bool retired = wait_until([&] { return observer.CanStart(); });
      check(retired && !observer.Running() && !observer.Read().has_value(),
            "a failed retrace invalidates its samples and allows a same-binding restart once retired");
    }
  }

  constexpr int64_t MS = 1'000'000;
  using namespace direct::retrace;
  check(Eligible(true, 0, DXGI_PRESENT_ALLOW_TEARING)
            && !Eligible(true, 0, 0) && !Eligible(true, 1, 0)
            && !Eligible(false, 0, DXGI_PRESENT_ALLOW_TEARING),
        "each strict DX11 gate takes retrace evidence only with its own qualifying Present arguments");
  const Source next_batch{7, 51, 81, 1};
  const Base base{{7, 50, 80, 1}, 233, 100};
  const Statistics stats{1, 233, 114, 116, 105, 19, 19};
  const Retrace prior{1, 6, 101, 106};
  const Retrace next{1, 7, 106, 120};
  check(MayOpenBeforeSchedule(next_batch, base, stats, prior, next, 121, 130, true)
            && !MayOpenBeforeSchedule(next_batch, base, stats, prior, next, 121, 130, false)
            && !MayOpenBeforeSchedule(next_batch, base, stats, prior, next, 119, 130, true),
        "an early first gate requires a completed copy and the next measured retrace after B statistics");
  auto stale = stats;
  ++stale.binding;
  auto other_base = base;
  ++other_base.ordinal;
  auto missed_retrace = next;
  ++missed_retrace.sequence;
  check(!MayOpenBeforeSchedule(next_batch, base, stale, prior, next, 121, 130, true)
            && !MayOpenBeforeSchedule(next_batch, other_base, stats, prior, next, 121, 130, true)
            && !MayOpenBeforeSchedule(next_batch, base, stats, prior, missed_retrace, 121, 130, true),
        "a stale binding, unknown base ordinal, or discontinuous refresh cannot advance the first gate");
  BaseFrameFeedback feedback;
  feedback.Reset(1);
  feedback.Accept(base);
  feedback.Sample(feedback.Pending(), stats);
  check(feedback.Proof().has_value(), "the monitor records exact B statistics");
  feedback.Reset(2);
  feedback.Sample(base, stats);
  check(!feedback.Proof().has_value(), "retirement withdraws B evidence before an old poll can return");

  direct::FirstGateClock clock;
  const direct::SourceHandoff first_source{.generation = 1, .epoch = 7, .sequence = 50, .sdk_present_id = 80,
      .sdk_native_frame = 200, .outputs = 4, .handoff_ns = 100 * MS, .continuity = 1};
  auto first = clock.Begin(1, 1, 8, 4, first_source.handoff_ns, 101 * MS, 24 * MS, first_source);
  check(first.signal_ns == 107 * MS && !first.PollBeforeOpen(102 * MS, false),
        "the initial first-I gate has a bounded wait while the producer is not ready");
  check(first.PollBeforeOpen(103 * MS, true)
            && first.PollAfterOpen(103 * MS, 103 * MS, true, false, false, false)
                == direct::ReadyFeedback::BEFORE_OPEN
            && clock.FinishFeedback(first, direct::ReadyFeedback::BEFORE_OPEN, 103 * MS, 103 * MS),
        "ready first I opens early and supplies a matched feedback observation");

  const direct::SourceHandoff next_source{.generation = 1, .epoch = 7, .sequence = 51, .sdk_present_id = 81,
      .sdk_native_frame = 201, .outputs = 4, .handoff_ns = 124 * MS, .continuity = 1};
  auto late = clock.Begin(1, 2, 8, 4, next_source.handoff_ns, 125 * MS, 24 * MS, next_source);
  const auto early_open = late.signal_ns;
  check(late.source_period_ns == 24 * MS && late.PollBeforeOpen(early_open, false)
            && late.PollAfterOpen(early_open, early_open, false, false, false, false)
                == direct::ReadyFeedback::WAITING,
        "opening a gate is not proof of I readiness and does not train the next period by itself");
  const auto late_ready = early_open + 3 * MS;
  const auto late_observation = late.PollAfterOpen(late_ready, early_open, true, false, false, false);
  check(late_observation == direct::ReadyFeedback::AFTER_OPEN
            && clock.FinishFeedback(late, late_observation, late_ready, early_open),
        "late readiness is learned only from the actual matching first-I observation");

  const auto retired = clock.Begin(1, 3, 8, 4, 148 * MS, 149 * MS, 24 * MS, {});
  const auto replacement = clock.Begin(2, 3, 8, 3, 170 * MS, 171 * MS, 24 * MS, {});
  check(!clock.FinishFeedback(retired, direct::ReadyFeedback::AFTER_OPEN, 174 * MS, 173 * MS)
            && clock.Current(replacement) && replacement.source_period_ns == 0 && replacement.slot_ns == 0,
        "stale feedback with the same gate value cannot carry the old 4x timing into a new 3x generation");

  const auto expired = replacement.PollAfterOpen(replacement.signal_ns + direct::FirstGatePlan::POST_READY_LIMIT_NS,
                                                  replacement.signal_ns, false, false, false, false);
  check(expired == direct::ReadyFeedback::TIMEOUT
            && !clock.FinishFeedback(replacement, expired, 0, replacement.signal_ns)
            && !clock.Current(replacement) && clock.Interval() == 0 && clock.NextSlot() == 0,
        "missing first-I readiness expires and leaves no abandoned timing debt");
}

}  // namespace standalone_xefg_direct_cases
