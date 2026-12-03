/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../temporal/standalone_xefg_pacing_policy.hpp"

namespace standalone_xefg_pacing_cases {

template <typename Check>
void Run(Check check) {
  using renodx::addons::dlss5::temporal_backend::standalone_xefg_output::PacingPolicy;
  PacingPolicy policy;
  const auto start_stable = [&]() {
    policy.Reset();
    policy.ObserveSource(100, true);
    policy.ObserveSource(200, true);
    policy.ObserveSource(300, true);
  };
  const auto send_first = [&]() {
    start_stable();
    static_cast<void>(policy.Schedule(300, true));
    policy.OnSent(300, true, false);
  };

  policy.ObserveSource(100, true);
  check(policy.Schedule(100, true) == 100, "pacing starts without a source period");
  policy.OnSent(100, true, false);
  policy.ObserveSource(200, true);
  check(policy.Schedule(201, true) == 201, "pacing needs more than one source interval");
  policy.OnSent(201, true, false);
  policy.ObserveSource(300, true);
  check(policy.Schedule(300, true) == 300, "pacing sends an overdue output immediately");

  start_stable();
  check(policy.Schedule(300, true) == 300, "pacing sends the first output immediately even with stable cadence");
  policy.OnSent(300, true, false);
  check(policy.Schedule(301, true) == 350, "pacing schedules one head within half a source period");
  policy.OnSent(352, true, false);
  check(policy.Schedule(360, true) == 402, "pacing anchors to actual send after slight timer overshoot");

  send_first();
  check(policy.Schedule(351, true) == 351, "pacing sends a late arrival immediately");
  policy.OnSent(351, true, false);
  check(policy.Schedule(352, true) == 352, "pacing does not hold an output following a miss");
  policy.OnSent(352, true, false);
  check(policy.Schedule(353, true) == 402, "pacing resumes from actual progress without phase debt");

  send_first();
  check(policy.Schedule(310, true) == 350, "pacing offers a deadline before a timer miss");
  policy.OnSent(365, true, false);
  check(policy.Schedule(366, true) == 366, "pacing skips the following hold after a substantial timer miss");

  send_first();
  policy.ObserveSource(450, true);
  check(policy.Schedule(450, true) == 450, "pacing releases immediately on a changed source period");
  policy.OnSent(450, true, false);
  check(policy.Schedule(590, true) == 590, "pacing delivers new outputs while cadence settles");
  policy.OnSent(590, true, false);
  policy.ObserveSource(600, true);
  check(policy.Schedule(601, true) == 665, "pacing uses the new half period once cadence stabilizes");

  send_first();
  check(policy.Schedule(320, false) == 320, "pacing bypasses VSync and other ineligible calls");
  policy.OnSent(320, true, false);
  check(policy.Schedule(321, true) == 370, "a successful ineligible send supplies the next head's anchor");
  policy.OnSent(370, true, false);
  check(policy.Schedule(371, true) == 420, "the next deadline follows the real send");
  policy.ObserveSource(400, false);
  check(policy.Schedule(401, true) == 401, "pacing forgets the period outside active 2x");

  send_first();
  check(policy.Schedule(310, true) == 350, "pacing has an active deadline before backpressure");
  policy.OnSent(311, false, true);
  check(policy.Schedule(312, true) == 312, "pacing releases the next head after backpressure");
  policy.OnSent(312, true, false);
  check(policy.Schedule(313, true) == 362, "pacing reanchors after backpressure");

  send_first();
  check(policy.Schedule(360, false) == 360, "a late application-thread output always sends immediately");
  policy.OnSent(360, true, false);
  check(policy.Schedule(361, true) == 361, "the head after a late application-thread output does not wait");

  send_first();
  check(policy.Schedule(330, false) == 330, "pacing can attempt a nonblocking output immediately");
  policy.OnSent(330, false, false);
  check(policy.Schedule(331, true) == 350, "pacing preserves the accepted anchor after rejection");

  send_first();
  check(policy.Schedule(495, true) == 495, "pacing releases a late output near the source age limit");
  policy.OnSent(495, true, false);
  check(policy.Schedule(496, true) == 496, "pacing releases the follower after that late output");
  policy.OnSent(496, true, false);
  check(policy.Schedule(500, true) == 500, "pacing stops using a stale source cadence");
}

}  // namespace standalone_xefg_pacing_cases
