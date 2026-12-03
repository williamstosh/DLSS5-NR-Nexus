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
  const auto first = policy.Assign(330);
  policy.ObserveSource(300, true);
  policy.ObserveSource(299, true);
  policy.Returned(first.batch, 392);
  policy.ObserveSource(400, true);
  const auto second = policy.Assign(410);
  check(first.batch != 0 && first.batch == second.batch && first.source_entry == 300 && second.source_entry == 300 &&
            first.position == 0 && second.position == 1 && first.step == 50 && second.step == 50,
        "a short return-to-arrival gap retains the original source across a newer app stamp");
  check(policy.Schedule(first, 370, 393, true) == 393 && policy.BatchBase() == 370,
        "the first slot freezes the app GPU base");
  policy.OnSent(394, true, false);
  check(policy.Schedule(second, 408, 411, true) == 420 && policy.BatchBase() == 370,
        "the second slot uses the same base even when given a different GPU stamp");
  check(policy.Schedule(second, 0, 412, false) == 412 && policy.BatchBase() == 370,
        "cancel removes the hold and preserves the batch's frozen base");
  policy.OnSent(412, true, false);
  policy.Returned(second.batch, 413);
  const auto third = policy.Assign(414);
  check(third.batch == first.batch + 1 && third.position == 0 && third.source_entry == 400,
        "a third arrival starts a new burst and consumes the previously unused source");

  start_stable();
  const auto scoped_head = policy.Assign(301, 300);
  policy.Returned(scoped_head.batch, 303);
  policy.ObserveSource(400, true);
  const auto wide_follower = policy.Assign(410);
  policy.Returned(wide_follower.batch, 411);
  const auto next_scoped = policy.Assign(412, 400);
  check(scoped_head.batch != 0 && wide_follower.batch == scoped_head.batch && wide_follower.position == 1 &&
            wide_follower.source_entry == 300 && wide_follower.step == scoped_head.step,
        "a delayed unscoped follower keeps the owned source after a new app stamp");
  check(next_scoped.batch == scoped_head.batch + 1 && next_scoped.source_entry == 400 && next_scoped.position == 0,
        "the scoped callback starts its own batch instead of following the nearby callback");

  start_stable();
  const auto lone_scoped = policy.Assign(301, 300);
  policy.Returned(lone_scoped.batch, 390);
  policy.ObserveSource(400, true);
  const auto close_scoped = policy.Assign(401, 400);
  check(close_scoped.batch == lone_scoped.batch + 1 && close_scoped.source_entry == 400 && close_scoped.position == 0,
        "an exact newer stamp opens a new batch even within the ordinary split");
  check(policy.Assign(402, 399).batch == 0, "an unmatched scoped stamp cannot claim a slot");
  const auto inline_follower = policy.Assign(403, 400);
  check(inline_follower.batch == close_scoped.batch && inline_follower.position == 1 && inline_follower.source_entry == 400,
        "two callbacks in the same scope share the batch and source stamp");
  check(policy.Assign(404, 400).batch == 0, "a third callback in the same scope is unpaced");

  start_stable();
  const auto expired_owner = policy.Assign(301, 300);
  policy.ObserveSource(400, true);
  policy.ObserveSource(500, true);
  check(policy.Assign(500).batch == 0, "an owned batch expires at two base periods");
  const auto after_expiry = policy.Assign(501, 500);
  check(after_expiry.batch == expired_owner.batch + 1 && after_expiry.source_entry == 500 && after_expiry.position == 0,
        "an expired unscoped callback leaves the next exact stamp available");

  start_stable();
  const auto short_batch = policy.Assign(301);
  policy.Returned(short_batch.batch, 315);
  policy.ObserveSource(400, true);
  const auto after_gap = policy.Assign(401);
  check(after_gap.batch == short_batch.batch + 1 && after_gap.position == 0 && after_gap.source_entry == 400,
        "a gap beyond three quarters of a base period opens a fresh batch");
  policy.Returned(after_gap.batch, 402);
  policy.Returned(short_batch.batch, 470);
  policy.ObserveSource(500, true);
  const auto unmatched = policy.Assign(480);
  check(unmatched.batch == after_gap.batch + 1 && unmatched.source_entry == 0,
        "a stale return cannot extend the current batch and no consumed or future source is assigned");
  policy.Returned(unmatched.batch, 481);
  const auto unmatched_second = policy.Assign(501);
  check(unmatched_second.batch == unmatched.batch && unmatched_second.position == 1 && unmatched_second.source_entry == 0,
        "a newer source does not stamp the second slot of an unmatched batch");
  check(policy.Schedule(unmatched_second, 0, 501, true) == 501 && policy.BatchBase() == 0,
        "an unmatched batch drains without a timing target");
  check(policy.Assign(502).source_entry == 500, "the next batch can claim the now-current unused source");

  start_stable();
  check(policy.Assign(500).source_entry == 0, "an old unused stamp expires after a source stall");

  start_stable();
  const auto early_head = policy.Assign(305, 300);
  const auto early_follow = policy.Assign(306, 300);
  check(policy.Schedule(early_head, 0, 326, true) == 326 && policy.BatchBase() == 300,
        "a batch without a completed GPU observation can send its head using the CPU source");
  policy.OnSent(326, true, false);
  check(policy.Schedule(early_follow, 329, 330, true) == 351 && policy.BatchBase() == 300,
        "an observation arriving after the first send leaves the same batch anchor and minimum gap");

  start_stable();
  const auto measured = policy.Assign(301);
  policy.Returned(measured.batch, 303);
  const auto measured_second = policy.Assign(304);
  check(policy.Schedule(measured, 320, 322, true) == 322 && policy.BatchBase() == 320,
        "the first measured batch anchors on GPU time");
  policy.OnSent(322, true, false);
  check(policy.Schedule(measured_second, 0, 323, true) == 370, "a missing second stamp leaves the measured base intact");
  policy.OnSent(370, true, false);
  policy.ObserveSource(400, true);
  const auto fallback = policy.Assign(402);
  policy.Returned(fallback.batch, 403);
  const auto fallback_second = policy.Assign(405);
  check(policy.Schedule(fallback, 0, 425, true) == 425 && policy.BatchBase() == 420,
        "a missing GPU stamp uses the CPU stamp plus the observed GPU offset");
  policy.OnSent(425, true, false);
  check(policy.Schedule(fallback_second, 430, 435, true) == 470 && policy.BatchBase() == 420,
        "a late GPU stamp does not move a batch already anchored by fallback");
  policy.OnSent(470, true, false);
  policy.ObserveSource(500, true);
  const auto jittered = policy.Assign(502);
  check(policy.Schedule(jittered, 535, 540, true) == 540 && policy.BatchBase() == 528,
        "small GPU stamp jitter adjusts the phase without inheriting physical send time");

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
  policy.Returned(drain_first.batch, 301);
  const auto drain_second = policy.Assign(302);
  check(policy.Schedule(drain_first, 315, 316, true) == 316, "a queue can reach its first hold normally");
  policy.OnSent(316, true, false);
  check(policy.Schedule(drain_second, 315, 320, true) == 365, "the second slot has an outstanding hold");
  check(policy.Schedule(drain_second, 315, 321, false) == 321, "drain cancels an outstanding hold");
  policy.OnSent(321, true, false);
  policy.ObserveSource(400, true);
  const auto resumed_first = policy.Assign(401);
  policy.Returned(resumed_first.batch, 401);
  const auto resumed_second = policy.Assign(402);
  check(policy.Schedule(resumed_first, 410, 411, true) == 411, "the next batch resumes after drain");
  policy.OnSent(411, true, false);
  check(policy.Schedule(resumed_second, 410, 412, true) == 461, "drain leaves no timing debt");

  start_stable();
  const auto blocked_first = policy.Assign(301);
  policy.Returned(blocked_first.batch, 301);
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
  policy.Returned(late_first.batch, 301);
  const auto late_second = policy.Assign(302);
  check(policy.Schedule(late_first, 310, 350, true) == 350, "a late first slot goes out immediately");
  policy.OnSent(350, true, false);
  check(policy.Schedule(late_second, 310, 351, true) == 375, "the next scheduled flip leaves half a slot after a late release");
  check(policy.Schedule(late_second, 310, 351, false) == 351, "capacity pressure removes the spacing after a late release");

  start_stable();
  const auto stalled_first = policy.Assign(301);
  policy.Returned(stalled_first.batch, 301);
  const auto stalled_second = policy.Assign(302);
  check(policy.Schedule(stalled_first, 310, 412, true) == 412, "a source-sized stall goes out immediately");
  policy.OnSent(412, true, false);
  check(policy.Schedule(stalled_second, 310, 413, true) == 413, "a stalled source does not build up more delay");
}

}  // namespace standalone_xefg_pacing_cases
