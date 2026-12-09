/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

#include "../temporal/standalone_vfg_forecast.hpp"
#include "../temporal/standalone_vfg_opportunities.hpp"
#include "../temporal/standalone_vfg_schedule.hpp"

namespace standalone_vfg_pacing_cases {
namespace pacing = renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing;

inline void Run() {
  using namespace pacing;
  const auto check = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };
  const auto check_path = [&](const Plan& plan, const World& world, std::span<const uint8_t> expected,
                              const char* message) {
    const auto branch = std::ranges::find_if(plan.branches, [&](const Branch& candidate_branch) {
      return std::ranges::equal(std::span(candidate_branch.ready).first(expected.size()),
                                std::span(world.ready).first(expected.size()));
    });
    check(plan.first == expected.front() && branch != plan.branches.end()
              && std::ranges::equal(std::span(branch->actions).first(expected.size()), expected),
          message);
  };

  constexpr uint8_t I1 = 0, I2 = 1, I3 = 2, B1 = 3;
  constexpr ReadyMask BASE = ReadyMask{1} << B1;
  constexpr ReadyMask THROUGH_I1 = BASE | (ReadyMask{1} << I1);
  constexpr ReadyMask THROUGH_I2 = THROUGH_I1 | (ReadyMask{1} << I2);
  constexpr ReadyMask ALL = THROUGH_I2 | (ReadyMask{1} << I3);
  constexpr double REFRESH = 1000.0 / 120.0;
  constexpr std::array candidates{
      Candidate{.picture = {.source = 1, .phase = 1}, .nominal = REFRESH},
      Candidate{.picture = {.source = 1, .phase = 2}, .nominal = 2 * REFRESH},
      Candidate{.picture = {.source = 1, .phase = 3}, .nominal = 3 * REFRESH},
      Candidate{.picture = {.source = 1}, .nominal = 4 * REFRESH},
  };
  constexpr std::array reference{SourceKnot{.time = 0, .source = 0}, SourceKnot{.time = 4 * REFRESH, .source = 1}};
  std::array<Opportunity, 6> opportunities{};
  for (std::size_t slot = 0; slot < opportunities.size(); ++slot) {
    opportunities[slot] = {.time = (slot + 1) * REFRESH, .width = REFRESH};
  }
  const Input input{.multiplier = 4, .last = {.source = 0}, .candidates = candidates,
                    .reference = reference, .opportunities = opportunities};
  check(SameContinuousOpportunity(20.5, 20.501, REFRESH, 20.5, .001)
            && !SameContinuousOpportunity(20.5, 20.51, REFRESH, 20.5, .001)
            && !SameContinuousOpportunity(20.5, 20.501, REFRESH, 20., .001)
            && !SameContinuousOpportunity(20.5, 20.5 + REFRESH, REFRESH, 20.5, REFRESH),
        "VFG carries the live continuous slot through its own timer wake and discards unrelated or expired slots");

  const World on_time{.ready = {THROUGH_I1, THROUGH_I2, ALL, ALL, ALL, ALL}};
  check_path(Solve(input, std::span(&on_time, 1)), on_time, std::array{I1, I2, I3, B1, HOLD, HOLD},
             "VFG on-time phases fill their physical slots");
  auto immediate = input;
  constexpr std::array on_time_actions{I1, I2, I3, B1};
  for (std::size_t slot = 0; slot < on_time_actions.size(); ++slot) {
    immediate.opportunities = input.opportunities.subspan(slot);
    const uint8_t action = ChooseReady(immediate, on_time.ready[slot]);
    check(action == on_time_actions[slot], "VFG immediate fallback preserves each on-time phase and B");
    immediate.last = candidates[action].picture;
  }

  {
    const FixedOpportunityClock clock(0, 0., 120, 1);
    const auto refresh = clock.FirstAllowedAtOrAfter(5.);
    check(refresh == 1, "VFG 120 Hz schedules the first opportunity at 8.333 ms");
    const double scan = clock.TimeOf(*refresh);
    const double decision = FixedDecisionAt(scan, clock.PeriodMs(), .5, 0.);
    check(decision > 7.4 && std::abs(decision - (scan - .5)) < 1.e-9,
          "VFG does not lock the first refresh while only B is ready at 5 ms");
    const CandidateForecast published{.sampled_at = decision, .copy_tail = .5, .ready_at = 7.4};
    const auto ready = (CanReach(published, scan) ? THROUGH_I1 : BASE);
    immediate = input;
    immediate.opportunities = immediate.opportunities.first(1);
    check(ChooseReady(immediate, ready) == I1,
          "VFG I1 published at 7.4 ms still owns a reachable 8.333 ms opportunity");

    std::array<CandidateForecast, candidates.size()> forecasts{};
    forecasts[I1] = {.sampled_at = -3., .copy_tail = 2., .writable_at = 4.};
    forecasts[I1].stage_samples.Record(7.);
    const auto worlds = BuildWorlds(forecasts, input.opportunities, 0);
    check(worlds.View().size() == 1 && worlds.View()[0].ready[1] == (ReadyMask{1} << I1)
              && worlds.View()[0].ready[0] == 0,
          "VFG never substitutes a predicted I for a published one at the live opportunity");
    check(EarliestCompletion(forecasts[I1], 4.) == 6.,
          "VFG GPU preparation can overlap the wait for physical write ownership");
  }

  {
    constexpr std::array slots{
        Opportunity{.time = 10., .width = 4.},
        Opportunity{.time = 14., .width = .25},
        Opportunity{.time = 14.25, .width = 2.},
        Opportunity{.time = 16.25, .width = 2.},
    };
    CandidateForecast phase{.sampled_at = 10., .elapsed = 4., .copy_tail = .5};
    phase.stage_samples.Record(3.);
    phase.stage_samples.Record(6.);
    std::array<SampleHistory, 2> suffix;
    suffix[0].Record(1.5);
    suffix[0].Record(3.);
    suffix[1].Record(.25);
    suffix[1].Record(.75);
    phase.following_stages = suffix;

    const auto conditional = BuildWorlds(std::span(&phase, 1), slots, 0);
    const auto outcomes = conditional.View();
    check(outcomes.size() == 2 && outcomes[0].probability == .5 && outcomes[1].probability == .5
              && outcomes[0].ready[1] == 0 && outcomes[0].ready[2] == 1
              && outcomes[1].ready[2] == 0 && outcomes[1].ready[3] == 1,
          "VFG forecasts the remaining SDK time plus measured CUDA, verification and copy work");

    phase.elapsed = 6.;
    const auto elapsed = BuildWorlds(std::span(&phase, 1), slots, 0);
    check(elapsed.View().size() == 1 && elapsed.View().front().ready[3] == 0,
          "VFG cannot predict an unfinished SDK stage from exhausted samples");
    phase.elapsed = 4.;
    suffix[1] = {};
    const auto missing = BuildWorlds(std::span(&phase, 1), slots, 0);
    check(missing.View().size() == 1 && missing.View().front().ready[3] == 0,
          "VFG does not treat an unmeasured verification suffix as zero");
  }

  {
    auto tail_slots = input.opportunities.subspan(2);
    constexpr double PUBLISHED = 24.9;
    std::array<CandidateForecast, candidates.size()> forecasts{};
    forecasts[I3] = {.sampled_at = PUBLISHED, .copy_tail = 2., .ready_at = PUBLISHED};
    forecasts[B1] = {.sampled_at = PUBLISHED, .ready_at = PUBLISHED};
    const auto reachable = [&](double time) {
      ReadyMask mask = 0;
      for (const uint8_t index : {I3, B1}) {
        if (CanReach(forecasts[index], time)) {
          mask |= ReadyMask{1} << index;
        }
      }
      return mask;
    };
    constexpr ReadyMask PUBLISHED_MASK = BASE | (ReadyMask{1} << I3);
    const auto current_ready = reachable(tail_slots[0].time);
    const auto next_ready = reachable(tail_slots[1].time);
    check(current_ready == BASE && next_ready == PUBLISHED_MASK,
          "VFG 2 ms publication tail misses the 25 ms refresh but reaches the 33.333 ms refresh");

    // The forecast must apply the same tail even if its caller supplies a publication mask.
    const auto forecast_worlds = BuildWorlds(forecasts, tail_slots, PUBLISHED_MASK);
    const auto worlds_view = forecast_worlds.View();
    check(worlds_view.size() == 1 && worlds_view.front().ready[0] == current_ready
              && worlds_view.front().ready[1] == next_ready,
          "VFG forecast and immediate reachability agree across the missed refresh");

    auto tail_input = input;
    tail_input.last = candidates[I2].picture;
    tail_input.opportunities = tail_slots;
    const auto plan = Solve(tail_input, worlds_view);
    tail_input.opportunities = tail_slots.first(1);
    check(plan.first == B1 && ChooseReady(tail_input, current_ready) == plan.first,
          "VFG both paths send the reachable B at 25 ms instead of the published but late I3");
  }

  {
    const CandidateForecast first_base{.ready_at = 0.};
    const CandidateForecast second_base{.ready_at = 10.};
    const auto first_at_zero = ObserveBaseOpportunity({}, {}, first_base, 0.);
    check(first_at_zero == 0. && !ObserveBaseOpportunity({}, first_at_zero, first_base, 0.),
          "VFG shadow B queue assigns at most one base to the first opportunity");
    check(!ObserveBaseOpportunity({}, first_at_zero, second_base, 5.),
          "VFG shadow B queue cannot assign the successor before its actual readiness");

    // B1 has not been physically accepted, but its no-interpolation slot was already used in the shadow queue.
    const auto first_at_ten = ObserveBaseOpportunity(first_at_zero, {}, first_base, 10.);
    const auto second_at_ten = ObserveBaseOpportunity({}, first_at_ten, second_base, 10.);
    check(first_at_ten == 0. && second_at_ten == 10.,
          "VFG delayed B1 does not push a readable B2's original opportunity from 10 ms to 20 ms");
    const auto first_at_twenty = ObserveBaseOpportunity(first_at_ten, {}, first_base, 20.);
    const auto second_at_twenty = ObserveBaseOpportunity(second_at_ten, first_at_twenty, second_base, 20.);
    check(first_at_twenty == 0. && second_at_twenty == 10.,
          "VFG rolling forward preserves both original base debt boundaries");
  }

  const World late{.ready = {THROUGH_I1, THROUGH_I2, THROUGH_I2, THROUGH_I2, THROUGH_I2, ALL}};
  check_path(Solve(input, std::span(&late, 1)), late, std::array{I1, I2, B1, HOLD, HOLD, HOLD},
             "VFG sends B when late I3 cannot improve the remaining slots");
  opportunities[2].capacity = false;
  check_path(Solve(input, std::span(&on_time, 1)), on_time, std::array{I1, I2, HOLD, B1, HOLD, HOLD},
             "VFG uses neither B nor a ready phase while physical capacity is unavailable");

  auto hold_candidates = candidates;
  constexpr double HOLD_BASE_NOMINAL = 26;
  for (std::size_t i = 0; i < hold_candidates.size(); ++i) {
    hold_candidates[i].nominal = HOLD_BASE_NOMINAL * (i + 1) / 4;
  }
  constexpr std::array hold_reference{
      SourceKnot{.time = 0, .source = 0}, SourceKnot{.time = HOLD_BASE_NOMINAL, .source = 1}};
  for (std::size_t slot = 0; slot < opportunities.size(); ++slot) {
    opportunities[slot] = {.time = 10.0 * (slot + 1), .width = 10};
  }
  const Input hold_input{.multiplier = 4, .last = {.source = 0}, .candidates = hold_candidates,
                         .reference = hold_reference, .opportunities = opportunities};
  std::array worlds{
      World{.ready = {BASE, THROUGH_I2, ALL, ALL, ALL, ALL}, .probability = 0.5},
      World{.ready = {BASE, BASE, BASE, BASE, BASE, BASE}, .probability = 0.5},
  };
  const Plan conditional = Solve(hold_input, worlds);
  check_path(conditional, worlds[0], std::array{HOLD, I2, B1, HOLD, HOLD, HOLD},
             "VFG optional hold is redeemed by a useful same-source phase");
  check_path(conditional, worlds[1], std::array{HOLD, B1, HOLD, HOLD, HOLD, HOLD},
             "VFG optional hold has the same first action before observation and sends B after a miss");
  check(ChooseReady(hold_input, BASE) == B1, "VFG immediate fallback never waits for a forecast phase");

  worlds[0].probability = 0.1;
  worlds[1].probability = 0.9;
  check(Solve(hold_input, worlds).first == B1,
        "VFG rare forecast gain does not pay for an otherwise empty physical opportunity");
  worlds[1].probability = 1.0;
  check(Solve(hold_input, std::span(&worlds[1], 1)).first == B1,
        "VFG does not hold B for its nominal time when no new phase is available");

  constexpr uint8_t NEXT_I2 = 5, NEXT_I3 = 6, B2 = 7;
  constexpr ReadyMask SECOND_BASE = ReadyMask{1} << B2;
  constexpr ReadyMask BOTH_GROUPS = (SECOND_BASE << 1) - 1;
  const auto check_clock_replay = [&](std::span<const Opportunity> slots, const std::array<SourceKnot, 3>& knots,
                                      const World& world, std::span<const uint8_t> expected, const char* message) {
    std::array<Candidate, 8> replay_candidates{};
    for (std::size_t group = 0; group < 2; ++group) {
      for (uint32_t phase = 1; phase <= 4; ++phase) {
        const uint32_t picture_phase = (phase == 4 ? BASE_PHASE : phase);
        replay_candidates[group * 4 + phase - 1] = {
            .picture = {.source = knots[group + 1].source, .phase = picture_phase},
            .nominal = knots[group].time + (knots[group + 1].time - knots[group].time) * phase / 4,
        };
      }
    }
    replay_candidates[B1].first_base_opportunity = slots.front().time;
    Input replay{.multiplier = 4, .last = {.source = knots.front().source}, .candidates = replay_candidates,
                 .reference = knots, .opportunities = slots};
    check(Solve(replay, std::span(&world, 1)).first == expected.front(), message);

    for (std::size_t slot = 0; slot < expected.size(); ++slot) {
      replay.opportunities = slots.subspan(slot);
      if ((world.ready[slot] & SECOND_BASE) != 0 && !replay_candidates[B2].first_base_opportunity) {
        replay_candidates[B2].first_base_opportunity = slots[slot].time;
      }
      const uint8_t action = ChooseReady(replay, world.ready[slot]);
      check(action == expected[slot], message);
      replay.last = replay_candidates[action].picture;
    }
  };

  constexpr uint32_t OUTPUT_CAP = 80;
  const FixedOpportunityClock fixed_clock(0, 0, 120, 1, OUTPUT_CAP);
  constexpr std::array<int64_t, 8> refresh_ordinals{3, 5, 6, 8, 9, 11, 12, 14};
  std::array<Opportunity, refresh_ordinals.size() - 1> clock_slots{};
  auto ordinal = fixed_clock.FirstAllowedAtOrAfter(25);
  check(fixed_clock.FirstAtOrAfter(26.) == 4 && fixed_clock.FirstAllowedAtOrAfter(26.) == 5
            && fixed_clock.FirstAtOrAfter(42.) == fixed_clock.FirstAllowedAtOrAfter(42.),
        "VFG cap delay is the difference between available physical and entitled slots");
  for (std::size_t slot = 0; slot < clock_slots.size(); ++slot) {
    check(ordinal == refresh_ordinals[slot], "VFG 120 Hz / 80 FPS uses fractional refresh entitlement");
    const auto next = fixed_clock.NextAllowed(*ordinal);
    check(next == refresh_ordinals[slot + 1], "VFG fixed clock supplies a distinct trailing opportunity for slot width");
    const double time = fixed_clock.TimeOf(*ordinal);
    clock_slots[slot] = {.time = time, .width = fixed_clock.TimeOf(*next) - time};
    ordinal = next;
  }
  constexpr std::array fixed_knots{
      SourceKnot{.time = 7, .source = 0}, SourceKnot{.time = 32, .source = 1}, SourceKnot{.time = 57, .source = 2}};
  const World fixed{.ready = {ALL, BOTH_GROUPS, BOTH_GROUPS, BOTH_GROUPS, BOTH_GROUPS, BOTH_GROUPS, BOTH_GROUPS}};
  check_clock_replay(clock_slots, fixed_knots, fixed, std::array{B1, NEXT_I2, NEXT_I3, B2},
                     "VFG long and short capped refresh slots change the visible phase choice");


  FixedRefreshClassifier classifier;
  classifier.Reset(120, 1);
  constexpr double QPC_ORIGIN = 1000.;
  for (int64_t refresh = 0; refresh < 8; ++refresh) {
    check(!classifier.Observe(100 + refresh, QPC_ORIGIN + 10. * refresh, true) && !classifier.IsFixed(),
          "VFG advancing ordinals at real 10 ms steps do not confirm reported 120 Hz");
  }
  classifier.Reset(120, 1);
  check(!classifier.Observe(100, QPC_ORIGIN, true)
            && !classifier.Observe(101, QPC_ORIGIN + REFRESH, true)
            && classifier.Observe(102, QPC_ORIGIN + 2 * REFRESH, true) && classifier.IsFixed(),
        "VFG consistent ordinal and QPC observations confirm the 120 Hz fixed grid");
  check(!classifier.Observe(103, QPC_ORIGIN + 2 * REFRESH + 10., true) && !classifier.IsFixed(),
        "VFG real cadence shift invalidates the previously confirmed fixed grid");
  classifier.Reset(120, 1);
  for (int64_t refresh = 0; refresh < 3; ++refresh) {
    const auto time = QPC_ORIGIN + REFRESH * refresh;
    check(!classifier.Observe(100 + refresh, time, false),
          "VFG a nominal clock or unmatched feedback alone cannot prove fixed output");
    const auto matched = classifier.Observe(100 + refresh, time, true);
    check(matched == (refresh == 2),
          "VFG trusts matched fixed cadence without a SyncInterval request");
    check(classifier.Observe(100 + refresh, time, true) == matched,
          "VFG does not count a repeated read of the same refresh as evidence");
  }
  check(!classifier.Observe(103, QPC_ORIGIN + 2 * REFRESH + 10., false),
        "VFG a contrary physical clock sample invalidates an earlier fixed grid");

  VariableRefresh capped_vrr(4, REFRESH);
  constexpr double CAP_PERIOD = 1000. / OUTPUT_CAP;
  const auto observe_capped_interval = [&](double interval, bool queue_backed, bool cap_gap) {
    return CanObserveVariableRefresh(queue_backed, cap_gap) && capped_vrr.Observe(interval);
  };
  check(!observe_capped_interval(2 * CAP_PERIOD, true, true) && !observe_capped_interval(20., false, false)
            && capped_vrr.PeriodMs() == REFRESH && !capped_vrr.HasObservations(),
        "VFG cap idle and intervals without queue-backed evidence do not change the VRR seed");
  for (int refresh = 0; refresh < 5; ++refresh) {
    check(observe_capped_interval(20., true, false), "VFG an active cap admits real queue-backed refresh intervals");
  }
  check(capped_vrr.HasObservations() && capped_vrr.PeriodMs() == 20.
            && std::max(capped_vrr.PeriodMs(), CAP_PERIOD) == 20.,
        "VFG adjacent measured 50 Hz opportunities control pacing under an 80 FPS cap");

  VariableRefresh vrr(4, REFRESH);
  for (int refresh = 0; refresh < 20; ++refresh) {
    vrr.Observe(REFRESH);
  }
  vrr.Observe(20);
  check(std::abs(vrr.PeriodMs() - REFRESH) < 1e-9, "VFG VRR clock ignores an isolated long observation");
  for (int refresh = 0; refresh < 4; ++refresh) {
    vrr.Observe(20);
  }
  check(vrr.PeriodMs() == 20, "VFG VRR clock follows a sustained refresh change");
  const double period = vrr.PeriodMs();
  for (std::size_t slot = 0; slot < clock_slots.size(); ++slot) {
    clock_slots[slot] = {.time = slot * period, .width = period};
  }
  constexpr std::array vrr_knots{
      SourceKnot{.time = -28, .source = 0}, SourceKnot{.time = 5, .source = 1}, SourceKnot{.time = 38, .source = 2}};
  const World variable{
      .ready = {ALL, BOTH_GROUPS & ~SECOND_BASE, BOTH_GROUPS, BOTH_GROUPS, BOTH_GROUPS, BOTH_GROUPS, BOTH_GROUPS}};
  check_clock_replay(clock_slots, vrr_knots, variable, std::array{B1, NEXT_I3, B2},
                     "VFG VRR replay uses the observed slower scan before choosing B and the next legal phase");
}
}  // namespace standalone_vfg_pacing_cases
