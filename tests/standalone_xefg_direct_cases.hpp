/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

#include <temporal/standalone_xefg_direct.hpp>
#include <temporal/standalone_xefg_present_adapter.hpp>

namespace standalone_xefg_direct_cases {
namespace sdk = renodx::addons::dlss5::temporal_backend::standalone_xefg;
namespace direct = renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct;
namespace adapter = renodx::addons::dlss5::temporal_backend::standalone_xefg_present;

template <typename Check>
void RunPacingSelection(const Check& check) {
  using sdk::PacingAdmission;
  using sdk::PacingMode;
  check(sdk::ResolvePacingAdmission(PacingMode::AUTO, 1) == PacingAdmission::NEXUS
            && sdk::ResolvePacingAdmission(PacingMode::AUTO, 2) == PacingAdmission::SDK_PREFERRED
            && sdk::ResolvePacingAdmission(PacingMode::INTEL_SDK, 2) == PacingAdmission::INTEL_SDK
            && sdk::ResolvePacingAdmission(PacingMode::NEXUS_SOFTWARE, 2) == PacingAdmission::NEXUS,
        "2x remains on Nexus and the high-rate preferred, strict SDK and Nexus requests stay distinct");
  adapter::Owner managed;
  managed.window.reset();
  managed.handoff = std::make_unique<adapter::Handoff>();
  auto& handoff = *managed.handoff;
  handoff.base_active = true;
  handoff.replacement = std::make_unique<sdk::Window>();
  handoff.setup.settings = {.interpolations = 2, .pacing_mode = PacingMode::NEXUS_SOFTWARE};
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

  direct::internal::original_pace = old_pace;
  direct::internal::original_present = old_present;
}

}  // namespace standalone_xefg_direct_cases
