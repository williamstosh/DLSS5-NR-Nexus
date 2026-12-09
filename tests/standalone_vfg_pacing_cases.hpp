/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <chrono>

#include "../temporal/standalone_vfg_pacing.hpp"

namespace standalone_vfg_pacing_cases {
namespace vfg = renodx::addons::dlss5::temporal_backend::standalone_vfg;
using namespace std::chrono_literals;

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  constexpr auto source_period = std::chrono::duration_cast<vfg::Clock::duration>(25ms);
  constexpr vfg::GamePacing::Settings settings{.source_period = source_period, .multiplier = 3,
      .previous_base = vfg::GamePacing::Accepted{.accepted_at = start - 3ms},
      .scanned_base_at = start - 50ms, .scanned_base_to_previous = 50ms};
  constexpr vfg::GamePacing::Schedule projected(settings, start);
  constexpr vfg::GamePacing::Schedule fallback(
      {.source_period = source_period, .multiplier = 3, .previous_base = settings.previous_base}, start);
  return projected.NominalPhaseTime(2) == start + source_period * 2 / 3
         && fallback.NominalPhaseTime(2) == start - 3ms + source_period * 2 / 3;
}(), "Use a projected matching scan or physical B acceptance, preserving the model phase.");

static_assert([] {
  constexpr vfg::Clock::time_point arrival{100ms};
  constexpr vfg::GamePacing::Accepted estimated{.accepted_at = arrival - 5ms, .display_at = arrival + 20ms};
  vfg::GamePacing::Schedule schedule({.source_period = 24ms, .multiplier = 3, .previous_base = estimated}, arrival);
  const auto before = schedule.NominalPhaseTime(1);
  schedule.ObserveBaseScan(arrival + 2ms, arrival + 2ms);
  return before == arrival + 28ms && schedule.NominalPhaseTime(1) == arrival + 10ms
         && schedule.NominalPhaseTime(2) == arrival + 18ms;
}(), "An earlier matching scan moves the existing schedule's nominal phase times.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  constexpr vfg::GamePacing::Image base{.readable_at = start};
  constexpr vfg::GamePacing::Schedule schedule({.source_period = 24ms, .multiplier = 3}, start);
  constexpr auto late = start + 17ms;
  constexpr auto absent = schedule.Plan(late, base, vfg::GamePacing::Phase{.index = 1});
  constexpr auto reachable = schedule.Plan(late, base, vfg::GamePacing::Phase{.index = 1,
      .image = {.readable_at = late, .capacity_at = late + 2ms, .prepare_cost = 1ms,
                .copy_cost = 1ms, .submit_cost = 1ms, .display_cost = 1ms}});
  return absent.base && absent.base->submit_at == late && !absent.phase
         && reachable.phase && reachable.phase->copy_at == late + 2ms
         && reachable.phase->submit_at == late + 3ms && reachable.phase->accepted_at == late + 4ms
         && reachable.phase->display_at == late + 5ms && reachable.phase->readable_by == late + 1ms
         && reachable.base_after_phase && reachable.base_after_phase->display_at <= start + 24ms;
}(), "No estimated phase leaves B early. A late phase can use an actual remaining slot.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  constexpr auto now = start + 18ms;
  constexpr vfg::GamePacing::Image base{.readable_at = start};
  constexpr vfg::GamePacing::Schedule schedule(
      {.source_period = 24ms, .multiplier = 3, .refresh_anchor = start, .refresh_period = 8ms}, start);
  constexpr vfg::GamePacing::Accepted first{.accepted_at = start + 12ms, .display_at = start + 16ms};
  constexpr vfg::GamePacing::Phase second{.index = 2, .image = {.readable_at = now}};
  constexpr auto spare = schedule.Plan(now, base, second, {}, first);
  constexpr auto queued = schedule.Plan(now, base, second, now, first);
  constexpr auto no_capacity = schedule.Plan(start + 25ms, base, second, {}, first);
  return spare.phase && spare.phase->display_at == start + 24ms
         && spare.base_after_phase && spare.base_after_phase->display_at == start + 32ms
         && queued.base && queued.base->display_at == start + 24ms && !queued.phase
         && no_capacity.base && no_capacity.base->display_at == start + 32ms && !no_capacity.phase;
}(), "A late I can move B by one refresh, subject to already-ready sources and a fixed B boundary.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  constexpr auto now = start + 24ms;
  constexpr vfg::GamePacing::Image base{.readable_at = now};
  constexpr vfg::GamePacing::Schedule schedule(
      {.source_period = 24ms, .multiplier = 3, .minimum_display_interval = 8ms}, start);
  constexpr vfg::GamePacing::Phase phase{.index = 1, .image = {.readable_at = now}};
  constexpr auto next_has_room = schedule.Plan(now, base, phase, start + 40ms);
  constexpr auto next_would_wait = schedule.Plan(now, base, phase, start + 32ms);
  return next_has_room.phase && next_has_room.phase->display_at == now
         && next_has_room.base_after_phase && next_has_room.base_after_phase->display_at == start + 32ms
         && next_would_wait.base && next_would_wait.base->display_at == now && !next_would_wait.phase;
}(), "A GPU-ready successor leaves its own slot while a useful I and the current B fit before it.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  constexpr auto now = start + 26ms;
  constexpr vfg::GamePacing::Image initial_base{.readable_at = start};
  constexpr vfg::GamePacing::Schedule schedule({.source_period = 24ms, .multiplier = 3,
      .minimum_display_interval = 8ms}, start);
  constexpr vfg::GamePacing::Phase ready_i{.index = 2, .image = {.readable_at = now}};
  constexpr auto already_readable = schedule.Plan(now, initial_base, ready_i, now);
  constexpr vfg::GamePacing::Image pending_base{.readable_at = start + 35ms};
  constexpr auto pending = schedule.Plan(now, pending_base, ready_i, now);
  return already_readable.base && !already_readable.phase && pending.phase && pending.base_after_phase
         && pending.phase->display_at == now && pending.base->display_at == start + 35ms
         && pending.base_after_phase->display_at == pending.base->display_at;
}(), "A readable I can use the pending complete B producer's remaining time without delaying B.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  constexpr vfg::GamePacing::Image base{.readable_at = start};
  constexpr vfg::GamePacing::Schedule schedule({.source_period = 24ms, .multiplier = 3,
      .minimum_display_interval = 8ms}, start);
  constexpr auto run = start + 16100us;
  constexpr auto read = start + 17ms;
  constexpr auto late = schedule.Plan(run, base, vfg::GamePacing::Phase{.index = 1, .image = {.readable_at = read}});
  constexpr auto missing = schedule.Plan(run, base, vfg::GamePacing::Phase{.index = 1});
  return late.phase && late.phase->submit_at == read && late.base_after_phase
         && late.base_after_phase->submit_at == start + 25ms && missing.base && missing.base->submit_at == run;
}(), "An I that becomes readable after the old cutoff can still precede B. A missing I leaves B free.");

static_assert([] {
  constexpr vfg::Clock::time_point now{100ms};
  constexpr vfg::GamePacing::Image image{.readable_at = now, .submit_cost = 1ms, .display_cost = 1ms};
  constexpr vfg::GamePacing::Schedule schedule({.source_period = 24ms, .multiplier = 3,
      .minimum_display_interval = 8ms}, now);
  constexpr vfg::GamePacing::Accepted previous{.accepted_at = now - 3ms, .display_at = now - 1ms};
  constexpr auto base = schedule.Plan(now, image, {}, {}, previous).base;
  return base && base->submit_at == now + 5ms && base->display_at == now + 7ms;
}(), "Sync-zero leaves distinct submission opportunities as well as estimated display times.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  vfg::OutputLimiter limiter;
  limiter.SetFps(120);
  const auto interval = limiter.Interval();
  if (interval < 8'333'334ns || limiter.Earliest(start) != start) return false;
  limiter.RecordSuccess(start);
  if (limiter.Earliest(start + 2ms) != start + interval
      || limiter.Earliest(start + 7ms) != start + interval) return false;
  const auto after_idle = limiter.Earliest(start + 90ms);
  if (after_idle != start + 90ms) return false;
  limiter.RecordSuccess(after_idle);
  if (limiter.Earliest(after_idle) != after_idle + interval) return false;
  limiter.SetFps(0);
  if (limiter.Earliest(after_idle) != after_idle) return false;
  limiter.RecordSuccess(after_idle + 1ms);
  limiter.SetFps(50);
  if (limiter.Earliest(after_idle + 1ms) != after_idle + 21ms) return false;
  limiter.Reset();
  return limiter.Earliest(after_idle) == after_idle;
}(), "All physical images share one interval. Polling, busy, and idle do not bank credit.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  vfg::OutputLimiter limiter;
  limiter.SetFps(100);
  constexpr vfg::GamePacing::Image base{.readable_at = start};
  const vfg::GamePacing::Schedule schedule(
      {.refresh_anchor = start, .refresh_period = 8ms, .output_interval = limiter.Interval()}, start);
  auto accepted = vfg::GamePacing::Accepted{.accepted_at = start, .display_at = start};
  limiter.RecordSuccess(accepted.accepted_at);
  auto capped = base;
  for (const auto& display : {start + 16ms, start + 24ms, start + 32ms, start + 40ms, start + 56ms}) {
    capped.budget_at = limiter.Earliest(accepted.accepted_at);
    const auto next = schedule.Plan(accepted.accepted_at, capped, {}, {}, accepted).base;
    if (!next || next->submit_at != capped.budget_at || next->display_at != display) return false;
    accepted = {.accepted_at = next->accepted_at, .display_at = next->display_at};
    limiter.RecordSuccess(accepted.accepted_at);
  }
  return true;
}(), "A non-dividing final cap permits mixed fixed-refresh scan gaps in B-only mode.");

static_assert([] {
  constexpr vfg::Clock::time_point start{100ms};
  vfg::OutputLimiter limiter;
  limiter.SetFps(100);
  limiter.RecordSuccess(start);
  const vfg::GamePacing::Image base{.readable_at = start, .budget_at = limiter.Earliest(start)};
  const vfg::GamePacing::Schedule schedule(
      {.source_period = 40ms, .multiplier = 4, .output_interval = limiter.Interval()}, start);
  const auto turn = schedule.Plan(start, base, vfg::GamePacing::Phase{.index = 1,
      .image = {.readable_at = start, .budget_at = limiter.Earliest(start), .submit_cost = 1ms}});
  return turn.base && turn.base->submit_at == start + 10ms
         && turn.phase && turn.phase->submit_at == start + 10ms && turn.phase->accepted_at == start + 11ms
         && turn.base_after_phase && turn.base_after_phase->submit_at == start + 21ms;
}(), "A 4x I and the following B share one final-output interval measured from acceptance.");

static_assert([] {
  constexpr vfg::Clock::time_point arrival{100ms};
  constexpr vfg::GamePacing::Accepted predecessor{.accepted_at = arrival - 10ms, .display_at = arrival + 16ms};
  constexpr vfg::GamePacing::Schedule schedule({.source_period = 18ms, .multiplier = 4,
      .previous_base = predecessor, .minimum_display_interval = 4500us, .optional_base_delay = 8ms}, arrival + 3ms);
  constexpr vfg::GamePacing::Image base{.readable_at = arrival + 33ms, .base_producer_at = arrival + 33ms};
  constexpr auto model_ready = arrival + 35ms;
  constexpr vfg::GamePacing::Phase first{.index = 1, .image = {.readable_at = model_ready}};
  constexpr auto paced = schedule.Plan(model_ready, base, first);
  constexpr auto no_phase = schedule.Plan(model_ready, base);
  constexpr auto stale = schedule.Plan(arrival + 39ms, base, first);
  constexpr auto successor_ready = schedule.Plan(model_ready, base, first, model_ready);
  return schedule.NominalPhaseTime(1) == arrival + 20500us
         && paced.phase && paced.phase->display_at == model_ready
         && paced.base_after_phase && paced.base_after_phase->display_at == arrival + 39500us
         && no_phase.base && no_phase.base->display_at == model_ready
         && stale.base && stale.base->display_at == arrival + 39ms && !stale.phase
         && successor_ready.base && !successor_ready.phase;
}(), "A GPU-late B admits a late I once, while retries and ready successors preserve the earliest B.");

static_assert([] {
  constexpr vfg::Clock::time_point arrival{100ms};
  constexpr vfg::GamePacing::Schedule schedule({.source_period = 18ms, .multiplier = 4,
      .previous_base = vfg::GamePacing::Accepted{.accepted_at = arrival, .display_at = arrival + 26ms},
      .minimum_display_interval = 4500us, .optional_base_delay = 8ms}, arrival + 3ms);
  constexpr vfg::GamePacing::Image base{.readable_at = arrival + 33ms, .base_producer_at = arrival + 33ms};
  constexpr auto now = arrival + 42ms;
  constexpr vfg::GamePacing::Phase first{.index = 1, .image = {.readable_at = now}};
  constexpr auto decision = schedule.Plan(now, base, first);
  return decision.base && decision.base->display_at == now && !decision.phase;
}(), "A predecessor's late scan does not authorize another optional delay of B.");

static_assert([] {
  using vfg::Clock;
  using vfg::GamePacing;
  constexpr Clock::time_point arrival{100ms};
  // Replay Stray source 2859's relative input, Run and old close times.
  // The test supplies independently known B and verification opportunities.
  constexpr auto sdk_entry = arrival + 38811us;
  constexpr auto old_close = arrival + 41075us;
  constexpr auto sdk_return = arrival + 43665us;
  constexpr auto verified = arrival + 46300us;
  constexpr GamePacing::Accepted predecessor{.accepted_at = arrival + 19931us, .display_at = arrival + 22911us};
  constexpr GamePacing::Schedule schedule({.source_period = 20713us, .multiplier = 4, .previous_base = predecessor,
      .minimum_display_interval = 5178us, .optional_base_delay = 8333us}, arrival + 3ms);
  constexpr GamePacing::Image base{.readable_at = old_close, .copy_cost = 350us, .submit_cost = 165us,
      .display_cost = 2200us, .base_producer_at = old_close};
  constexpr GamePacing::Phase pending{.index = 1, .image = {.readable_at = verified, .copy_cost = 250us,
      .submit_cost = 170us, .display_cost = 900us}};
  constexpr auto unreserved = schedule.Plan(old_close, base, pending, {}, predecessor);
  constexpr auto cost = verified - sdk_entry;
  constexpr auto reserved = schedule.ReserveLateBaseSlot(old_close, base, pending, cost, {}, predecessor);
  constexpr auto before_publish = schedule.Plan(sdk_return, base, {}, {}, predecessor, reserved);
  constexpr auto after_publish = schedule.Plan(verified, base, pending, {}, predecessor, reserved);
  constexpr auto successor_needs_slot = schedule.ReserveLateBaseSlot(
      old_close, base, pending, cost, arrival + 51ms, predecessor);
  return sdk_entry < old_close && old_close < sdk_return && sdk_return < verified
         && !unreserved.phase && reserved != Clock::time_point{} && !before_publish.phase
         && before_publish.base && before_publish.base->submit_at == sdk_return + base.copy_cost
         && after_publish.phase && after_publish.base_after_phase
         && after_publish.phase->display_at < after_publish.base_after_phase->display_at
         && after_publish.base_after_phase->display_at <= reserved && successor_needs_slot == Clock::time_point{};
}(), "A measured in-flight phase can use a later real B slot; an occupied successor slot keeps B early.");
}  // namespace standalone_vfg_pacing_cases
