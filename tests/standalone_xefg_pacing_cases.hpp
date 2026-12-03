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

  check(policy.Assign(99).source_entry == 0, "pacing needs an observed source");
  policy.ObserveSource(100, true);
  check(policy.Assign(101).step == 0, "pacing starts without a measured cadence");
  policy.ObserveSource(200, true);
  const auto warming = policy.Assign(201);
  check(warming.source_entry == 200 && warming.step == 0 && policy.Schedule(warming, 0, 201, true) == 201,
        "pacing passes through while cadence settles");

  start_stable();
  const auto first = policy.Assign(302);
  policy.ObserveSource(300, true);
  policy.ObserveSource(299, true);
  const auto second = policy.Assign(303);
  check(first.source_entry == 300 && first.step == 50 && first.position == 0 &&
            second.source_entry == 300 && second.step == 50 && second.position == 1,
        "duplicate and out-of-order CPU stamps preserve the two FIFO slots");
  check(policy.Assign(304).source_entry == 0, "a third arrival has no slot in the same source batch");
  check(policy.Schedule(first, 315, 317, true) == 317, "the first slot goes out when its GPU anchor has arrived");
  policy.OnSent(323, true, false);
  check(policy.Schedule(second, 315, 324, true) == 365, "the second slot uses the GPU anchor plus half the base period");
  check(policy.Schedule(second, 0, 324, true) == 350, "without GPU time the second slot uses the source CPU stamp");
  check(policy.Schedule(second, 325, 324, true) == 374, "a stamp newer than the worker's clock sample still caps the hold at one step");
  check(policy.Schedule(second, 315, 366, true) == 366, "an overdue slot adds no wait");
  policy.OnSent(370, true, false);

  policy.ObserveSource(400, true);
  const auto next_first = policy.Assign(403);
  const auto next_second = policy.Assign(404);
  check(policy.Schedule(next_first, 400, 405, true) == 405, "the next source starts from its own anchor");
  policy.OnSent(405, true, false);
  check(policy.Schedule(next_second, 400, 406, true) == 450, "send jitter does not accumulate across batches");

  start_stable();
  check(policy.Assign(302).position == 0, "a source can begin with a single output");
  policy.ObserveSource(400, true);
  const auto prior = policy.Assign(399);
  const auto newest = policy.Assign(401);
  check(prior.source_entry == 300 && prior.position == 1 && newest.source_entry == 400 && newest.position == 0,
        "a pre-source arrival keeps its prior batch without shifting the next batch");
  policy.ObserveSource(500, true);
  check(policy.Assign(501).position == 0, "a one-output batch leaves the next source's first slot available");
  check(policy.Assign(700).source_entry == 0, "pacing stops associating arrivals after a source stall");

  start_stable();
  policy.ObserveSource(600, true);
  check(policy.Assign(601).step == 0, "one hitch does not schedule a large hold");
  policy.ObserveSource(700, true);
  check(policy.Assign(701).step == 50, "the established cadence survives one hitch");
  policy.ObserveSource(850, true);
  check(policy.Assign(851).step == 0, "the first changed interval is unpaced");
  policy.ObserveSource(1000, true);
  check(policy.Assign(1001).step == 75, "two similar changed intervals establish the new half period");
  policy.ObserveSource(1150, false);
  check(policy.Assign(1151).source_entry == 0, "leaving 2x clears all source slots");
  policy.ObserveSource(1250, true);
  check(policy.Assign(1251).step == 0, "returning to 2x learns cadence afresh");

  start_stable();
  const auto drain_first = policy.Assign(301);
  const auto drain_second = policy.Assign(302);
  check(policy.Schedule(drain_first, 315, 316, true) == 316, "a queue can reach its first hold normally");
  policy.OnSent(316, true, false);
  check(policy.Schedule(drain_second, 315, 320, true) == 365, "the second slot has an outstanding hold");
  check(policy.Schedule(drain_second, 315, 321, false) == 321, "drain cancels an outstanding hold");
  policy.OnSent(321, true, false);
  policy.ObserveSource(400, true);
  const auto resumed_first = policy.Assign(401);
  const auto resumed_second = policy.Assign(402);
  check(policy.Schedule(resumed_first, 410, 411, true) == 411, "the next batch resumes after drain");
  policy.OnSent(411, true, false);
  check(policy.Schedule(resumed_second, 410, 412, true) == 460, "drain leaves no timing debt");

  start_stable();
  const auto blocked_first = policy.Assign(301);
  const auto blocked_second = policy.Assign(302);
  check(policy.Schedule(blocked_first, 310, 311, true) == 311, "the first output can attempt a physical Present");
  policy.OnSent(311, false, true);
  check(policy.Schedule(blocked_first, 310, 312, true) == 312, "a rejected head can retry immediately during catch-up");
  policy.OnSent(312, false, false);
  check(policy.Schedule(blocked_first, 310, 313, true) == 313, "catch-up is retained across a rejected retry");
  policy.OnSent(313, true, false);
  check(policy.Schedule(blocked_second, 310, 314, true) == 360, "an accepted retry restores normal pacing");

  start_stable();
  const auto late_first = policy.Assign(301);
  const auto late_second = policy.Assign(302);
  check(policy.Schedule(late_first, 310, 350, true) == 350, "a late first slot goes out immediately");
  policy.OnSent(350, true, false);
  check(policy.Schedule(late_second, 310, 351, true) == 375, "the next scheduled flip leaves half a slot after a late release");
  check(policy.Schedule(late_second, 310, 351, false) == 351, "capacity pressure removes the spacing after a late release");

  start_stable();
  const auto stalled_first = policy.Assign(301);
  const auto stalled_second = policy.Assign(302);
  check(policy.Schedule(stalled_first, 310, 412, true) == 412, "a source-sized stall goes out immediately");
  policy.OnSent(412, true, false);
  check(policy.Schedule(stalled_second, 310, 413, true) == 413, "a stalled source does not build up more delay");
}

}  // namespace standalone_xefg_pacing_cases
