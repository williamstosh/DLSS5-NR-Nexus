/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../temporal/legacy_xefg_handoff.hpp"

namespace legacy_xefg_handoff_cases {

template <class Check>
void Run(Check&& check) {
  using namespace renodx::addons::dlss5::temporal_backend::legacy_xefg;
  constexpr Identity original{7, 2, 11};
  constexpr Retirement clean{Creation::RETIRED, Delivery::NONE, false};
  Attempt delivered(original);
  check(!delivered.Confirm(original, Delivery::BASE_ONLY), "a base frame does not confirm XeFG migration");
  check(!delivered.Confirm({7, 3, 11}, Delivery::INTERPOLATED), "a different window generation cannot confirm XeFG migration");
  check(!delivered.Confirm({7, 2, 12}, Delivery::INTERPOLATED), "a changed request invalidates the old inserted callback");
  check(delivered.Confirm(original, Delivery::INTERPOLATED), "first owned inserted frame confirms the old XeFG request");
  check(!delivered.Confirm(original, Delivery::INTERPOLATED) && !delivered.TakeFallback(original, clean),
        "a confirmed writer cannot repeat persistence or fall back on runtime failure");
  Attempt creation(original);
  check(!creation.TakeFallback(original, {}), "unknown creation and delivery wait for ownership proof");
  check(!creation.TakeFallback(original, {Creation::RETIRED, Delivery::NONE, true}), "external and pending writers preclude fallback");
  check(!creation.TakeFallback(original, {Creation::OUTSTANDING, Delivery::NONE, false}), "outstanding fence or session retains the candidate");
  check(!creation.TakeFallback(original, {Creation::RETIRED, Delivery::BASE_ONLY, false}), "an accepted base precludes fallback");
  check(!creation.TakeFallback({8, 2, 11}, clean), "fallback may not reuse another window's request");
  check(creation.TakeFallback(original, clean) && !creation.TakeFallback(original, clean), "fully retired startup may try Intel exactly once");
  Attempt unavailable(original);
  check(unavailable.TakeFallback(original, {Creation::NO_RESOURCES, Delivery::NONE, false}),
        "preflight rejection with no resources and no competing writer may try Intel");
}

}  // namespace legacy_xefg_handoff_cases
