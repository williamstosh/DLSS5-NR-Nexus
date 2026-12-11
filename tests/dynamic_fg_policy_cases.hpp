/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>

#include "../temporal/dynamic_fg_feedback.hpp"

namespace dynamic_fg_policy_cases {

namespace dyn = renodx::addons::dlss5::temporal_backend::dynamic_fg;

inline void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

inline void Run() {
  using dyn::Action;
  constexpr auto legal = 0x1cu;  // 2x through 4x.
  constexpr dyn::Options custom{.enabled = true, .maximum = 4, .target_fps = 116};
  const auto output_limited = dyn::ResolveGoal(custom, {.external_output = 116});
  const auto capped = dyn::ResolveGoal(custom, {.nexus_output = 100});
  const auto uncapped = dyn::ResolveGoal(custom, {});
  Check(output_limited.effective == 116 && capped.requested == 116 && capped.effective == 100
      && uncapped.effective == 116, "dynamic target remains a separate setting");
  Check(dyn::ResolveGoal(custom, {.external_source = 40, .refresh_hz = 90., .display = dyn::DisplayMode::TEARING})
                .effective == 116
      && dyn::ResolveGoal(custom, {.refresh_hz = 90., .display = dyn::DisplayMode::FIXED_FULL_SCAN}).effective == 90,
      "only independent same-layer capacity limits G");
  constexpr dyn::Options automatic{.enabled = true};
  Check(dyn::ResolveGoal(automatic, {.refresh_hz = 120., .display = dyn::DisplayMode::VRR}).requested == 116
      && dyn::ResolveGoal(automatic, {.refresh_hz = 144., .display = dyn::DisplayMode::VRR}).requested == 138
      && dyn::ResolveGoal(automatic, {}).source == dyn::GoalSource::UNAVAILABLE, "auto chooses from observed display facts");
  Check(dyn::ResolveGoal(automatic, {.nexus_output = 116, .external_output = 100, .refresh_hz = 144.,
                                   .display = dyn::DisplayMode::VRR}).requested == 100, "auto honors true final limiter first");

  auto linked = custom;
  linked.target_as_limit = true;
  Check(dyn::SelectLinkedOutputLimit(custom, 105, {.fps = 116, .fresh = true}).fps == 105
            && dyn::SelectLinkedOutputLimit(linked, 105).fps == 116,
        "the optional manual link overrides the active local cap, never the stored value");
  Check(dyn::SelectLinkedOutputLimit(linked, 0, {.external = true}).fps == 0
            && dyn::SelectLinkedOutputLimit(linked, 105, {.external = true}).fps == 105,
        "even a manual linked target adds no second cap to a proven external limiter and keeps an existing independent cap");
  linked.enabled = false;
  Check(dyn::SelectLinkedOutputLimit(linked, 105, {.fps = 120, .fresh = true}).fps == 105,
        "the linked target is dormant in a fixed mode");
  linked.enabled = true;
  linked.target_fps = 0;
  dyn::AutoOutputReference reference;
  auto display = dyn::Limits{.refresh_hz = 120., .display = dyn::DisplayMode::VRR};
  reference.Observe(display, {}, true, true);
  Check(dyn::SelectLinkedOutputLimit(linked, 0, reference.value).fps == 0,
        "unknown profile zero cannot seed an automatic hard limit");
  reference.Observe(display, 0, true, true);
  Check(dyn::SelectLinkedOutputLimit(linked, 0, reference.value).fps == 116
            && dyn::SelectLinkedOutputLimit(linked, 105, reference.value).fps == 105,
        "confirmed 120 Hz VRR supplies the independent Auto target, unless an independent cap already applies");
  reference.Observe({.nexus_output = 116}, {}, false, false);
  Check(dyn::SelectLinkedOutputLimit(linked, 0, reference.value).fps == 0
            && dyn::SelectLinkedOutputLimit(linked, 0, reference.value, 116).fps == 116,
        "a transient missing observation retains an active link but cannot start a new cap from an old reference");
  auto driver = display;
  driver.external_output = 116;
  reference.Observe(driver, 116, true, true);
  reference.Observe(display, 116, true, true);
  Check(dyn::SelectLinkedOutputLimit(linked, 0, reference.value, 116).fps == 0,
        "external driver limiting never stacks another automatic cap");
  reference.Observe({.nexus_output = 116}, 0, false, false);
  Check(reference.value.fps == 0, "the previously applied cap cannot be its own verified Auto reference");
  auto manual = linked;
  manual.target_fps = 100;
  dyn::AutoOutputReference configured;
  configured.Observe(display, 116, true, true);
  Check(!configured.value.external && !dyn::SelectLinkedOutputLimit(manual, 0, configured.value).linked
            && dyn::SelectLinkedOutputLimit(manual, 105, configured.value).fps == 105,
        "a positive profile reading blocks a new manual link without claiming the driver actually paces");
  configured.Observe(display, {}, false, true);
  Check(!dyn::SelectLinkedOutputLimit(manual, 0, configured.value).linked,
        "one missing observation does not erase a known configured external limit");
  configured.Observe(display, 0, true, true);
  Check(dyn::SelectLinkedOutputLimit(manual, 0, configured.value).fps == 100,
        "a verified profile with no limiter permits the opted-in concrete cap again");

  const auto unknown = dyn::EstimateSource(40., 8.);
  const auto overlapping = dyn::EstimateSource(40., 8., 3.);
  const auto exclusive = dyn::EstimateSource(40., 8., 8.);
  Check(unknown.observed == 25. && unknown.estimate == 25. && unknown.possible == 31.25
      && std::abs(overlapping.estimate - 1000. / 37.) < 1e-9 && overlapping.possible == overlapping.estimate
      && exclusive.estimate == 31.25, "only actual exclusive delay changes the supply estimate");
  Check(dyn::EstimateSource(40., 8., 35.).possible == 31.25 && dyn::EstimateSource(40., 8., -5.).possible == 25.,
      "exclusive interval cannot exceed the attributed wait or reverse time");

  const auto window = [](uint32_t m, double rate, double source, double age = 40., double gap = 0.) {
    return dyn::Sample{.multiplier = m, .evidence = dyn::Evidence::PHYSICAL, .seconds = 2., .shown = rate * 2.,
                       .left_fps = rate, .right_fps = rate, .source_fps = source,
                       .base_age_p95 = age, .gap_p95 = (gap > 0. ? gap : 1000. / rate + 1.),
                       .age_error = 0.5, .hold_error = 0.5, .comparable = true};
  };
  dyn::Controller slow, fast;
  slow.Reset(4, legal);
  fast.Reset(4, legal);
  const auto identical = window(4, 116., 29.);
  auto a = slow.Observe(identical, output_limited);
  auto b = fast.Observe(identical, output_limited);
  Check(a.action == Action::HOLD && a.multiplier == b.multiplier, "identical prefix with hidden supply is not inferred");
  a = slow.Observe(identical, output_limited, {.changes_lost = 10.});
  b = fast.Observe(identical, output_limited, {.changes_lost = 10.});
  Check(a.action == Action::PROBE_DOWN && a.multiplier == 3 && b.action == a.action && b.multiplier == a.multiplier,
      "both identical external-cap prefixes take the same bounded first probe");
  Check(slow.Observe(window(3, 87., 29., 35.), output_limited).action == Action::RESTORE && slow.Desired() == 4,
      "restore 4x if 3x cannot sustain the target without future source-rate knowledge");
  Check(fast.Observe(window(3, 116., 116. / 3., 34.), output_limited).action == Action::ACCEPT_TRIAL,
      "retain actual lower multiplier with unchanged throughput and fresher B");
  fast.Observe(window(3, 116., 116. / 3., 34.), output_limited);
  Check(fast.Observe(window(3, 116., 116. / 3., 34.), output_limited).multiplier == 2
      && fast.Observe(window(2, 116., 58., 29.), output_limited).action == Action::ACCEPT_TRIAL,
      "each lower neighbor must earn its own trial");
  slow.Observe(identical, output_limited);
  for (int i = 0; i != 4; ++i) Check(slow.Observe(identical, output_limited).multiplier == 4, "failed trial has backoff");

  dyn::Controller varying;
  varying.Reset(2, legal);
  Check(varying.Observe(window(2, 116., 58.), uncapped).multiplier == 2, "stable two-times at 58 B/s");
  Check(varying.Observe(window(2, 78., 39.), uncapped).multiplier == 2, "first lower window does not switch");
  Check(varying.Observe(window(2, 116., 58.), uncapped).multiplier == 2, "isolated short dip does not switch");
  varying.Observe(window(2, 78., 39.), uncapped);
  Check(varying.Observe(window(2, 78., 39.), uncapped).multiplier == 3, "persistence can request three-times");
  Check(varying.Observe(window(3, 117., 39.), uncapped).action == Action::ACCEPT_TRIAL, "soft goal allows 117");
  varying.Observe(window(3, 87., 29.), uncapped);
  Check(varying.Observe(window(3, 87., 29.), uncapped).multiplier == 4
      && varying.Observe(window(4, 116., 29.), uncapped).action == Action::ACCEPT_TRIAL, "sustained 29 prefers four-times");

  const auto phase_counts = [](uint32_t multiplier, uint32_t left, uint32_t left_tail, uint32_t right, uint32_t right_tail) {
    dyn::FeedbackWindow feedback;
    std::optional<dyn::Sample> complete;
    for (const auto [sources, full] : std::array{std::pair{left, left_tail}, std::pair{right, right_tail}}) {
      uint32_t elapsed = 0;
      for (uint32_t n = 0; n < sources; ++n) {
        const auto interval = (n + 1 == sources ? 1000 - elapsed : 1000 / sources);
        elapsed += interval;
        const auto mask = (1u << (n < full ? multiplier : multiplier - 1)) - 1;
        const auto shown = std::popcount(mask);
        std::array<double, dyn::MAX_MULTIPLIER> gaps{};
        gaps.fill(static_cast<double>(interval) / shown);
        complete = feedback.Record({.elapsed_ms = static_cast<double>(interval),
            .source_interval_ms = static_cast<double>(interval), .base_age_ms = 40.,
            .gaps_ms = std::span<const double>(gaps).first(shown), .accepted_mask = mask},
            multiplier, dyn::Evidence::PHYSICAL);
      }
    }
    Check(complete && complete->Valid(), "actual phase counts close both independent one-second windows");
    return *complete;
  };
  const auto steady_three = phase_counts(3, 38, 38, 38, 38);
  const auto one_half_spike = phase_counts(3, 42, 30, 38, 38);
  Check(steady_three.Fps() == 114. && one_half_spike.Fps() == 114. && one_half_spike.source_fps == 40.
            && steady_three.Error() == one_half_spike.Error() && one_half_spike.late_phase_mask == 0,
        "one busier half carries the same actual output and no persistent missing-phase evidence");
  dyn::Controller transient;
  transient.Reset(3, legal);
  const auto replay_three = [&](const dyn::Sample* sample = nullptr) {
    return transient.Observe(sample != nullptr ? *sample : steady_three, output_limited);
  };
  Check(replay_three().action == Action::HOLD && replay_three().action == Action::PROBE_UP
            && transient.Observe(phase_counts(4, 28, 28, 28, 28), output_limited).action == Action::RESTORE,
        "the 112 FPS four-times trial fails against a sustained 114 FPS three-times baseline");
  replay_three();
  Check(replay_three().action == Action::HOLD && replay_three().action == Action::PROBE_DOWN
            && transient.Observe(phase_counts(2, 43, 43, 43, 43), output_limited).action == Action::RESTORE,
        "the known failed upper neighbor does not block a first legal lower trial, which also fails at 86 FPS");
  replay_three();
  Check(replay_three(&one_half_spike).action == Action::HOLD && replay_three().action == Action::HOLD
            && replay_three().action == Action::HOLD,
        "a temporary B-rate change in one half cannot erase both measured failures or restart 3x to 4x");
  const auto opposite = phase_counts(3, 36, 36, 36, 36);
  Check(replay_three(&one_half_spike).action == Action::HOLD && replay_three(&opposite).action == Action::HOLD
            && replay_three().action == Action::HOLD && replay_three().action == Action::HOLD,
        "faster and slower fluctuations are not consecutive evidence of a new supply regime");
  Check(replay_three(&one_half_spike).action == Action::HOLD && replay_three(&one_half_spike).action == Action::PROBE_UP,
        "a repeated real change reopens a rejected neighbor within the original two decision votes");
  Check(transient.Observe(phase_counts(4, 29, 29, 29, 29), output_limited).action == Action::ACCEPT_TRIAL,
        "fresh sustained 116 FPS can now establish the new four-times mode");

  dyn::Controller burden;
  burden.Reset(4, legal);
  const auto heavy = window(4, 100., 25., 46.);
  burden.Observe(heavy, uncapped);
  Check(burden.Observe(heavy, uncapped).action == Action::PROBE_DOWN
      && burden.Observe(window(3, 111., 37., 35.), uncapped, {.changes_lost = 10.}).action == Action::ACCEPT_TRIAL,
      "3x can improve real deliverable output over the division by capped observed 25");
  burden.Reset(4, legal);
  burden.Observe(heavy, uncapped);
  burden.Observe(heavy, uncapped);
  Check(burden.Observe(window(3, 111., 37., 35.), uncapped, {.changes_lost = 60.}).action == Action::RESTORE,
      "a measured transition loss must be amortized");
  burden.Reset(4, legal);
  burden.Observe(heavy, capped);
  Check(burden.Observe(heavy, capped).action == Action::PROBE_DOWN
      && burden.Observe(window(3, 100., 100. / 3., 33.), capped).action == Action::ACCEPT_TRIAL,
      "a paid cap can hide a faster source; trial keeps the identical cap");

  dyn::Controller range;
  range.Reset(4, 0x3cu);
  range.Observe(heavy, uncapped);
  Check(range.Observe(heavy, uncapped).multiplier == 5, "first offer can try the untested higher mode");
  Check(range.Observe(window(5, 95., 19., 46.), uncapped).action == Action::RESTORE, "higher observation was worse");
  dyn::Controller::NeighborCosts different_directions;
  different_directions[5].changes_lost = 60.;
  different_directions[3].changes_lost = 8.;
  range.Observe(heavy, uncapped, {}, &different_directions);
  range.Observe(heavy, uncapped, {}, &different_directions);
  Check(range.Observe(heavy, uncapped, {}, &different_directions).multiplier == 3
      && range.Observe(window(3, 111., 37., 35.), uncapped, {.changes_lost = 8.}).action == Action::ACCEPT_TRIAL,
      "an expensive higher transition cannot price the rewarding lower trial");

  dyn::Controller same_rate;
  same_rate.Reset(4, legal);
  same_rate.Observe(identical, output_limited);
  same_rate.Observe(identical, output_limited);
  Check(same_rate.Observe(window(3, 116., 116. / 3., 34.), output_limited, {.changes_lost = 60.}).action == Action::RESTORE,
      "an equal-output trial still has to repay a measured transition cost");

  same_rate.Reset(4, legal);
  same_rate.Observe(identical, output_limited);
  same_rate.Observe(identical, output_limited);
  Check(same_rate.Observe(window(3, 116., 116. / 3.), output_limited).action == Action::RESTORE,
      "an exact tie did not earn a lower-mode trial");
  for (int n = 0; n < 6; ++n) {
    Check(same_rate.Observe(identical, output_limited).multiplier == 4,
          "the unchanged rejected tie is not reconsidered as a known favorable mode");
  }

  const auto low_goal = dyn::ResolveGoal({.enabled = true, .maximum = 3, .target_fps = 24}, {.nexus_output = 116});
  dyn::Controller floor;
  floor.Reset(1, 0x6u);  // Ignore an old 1x bit even when supplied as a legacy anchor.
  const auto two = window(2, 72., 36., 29., 17.);
  for (int n = 0; n < 5; ++n) {
    Check(floor.Observe(two, low_goal).multiplier == 2, "low soft target never selects a multiplier below 2x");
  }
  Check(floor.Refused(2).multiplier == 2 && !floor.Changing(),
        "refusal at an independent 2x request does not trigger an upward trial or a lower policy");

  const auto compare_low_target = [&](dyn::Sample after) {
    dyn::Controller trial;
    trial.Reset(3, legal);
    const auto before = window(3, 95., 95. / 3., 54., 16.);
    Check(trial.Observe(before, low_goal).action == Action::HOLD
        && trial.Observe(before, low_goal).action == Action::PROBE_DOWN, "a low target can test the legal lower mode");
    return trial.Observe(after, low_goal, {.changes_lost = 5.}).action;
  };
  Check(compare_low_target(two) == Action::ACCEPT_TRIAL, "the lower mode's nominal wider cadence is not an extra hold");
  auto stalled = two;
  stalled.gap_p95 = 37.;
  Check(compare_low_target(stalled) == Action::RESTORE, "a true excess hold still rejects the closer mode");
  auto missing_base = two;
  missing_base.missing_base = 1;
  Check(compare_low_target(missing_base) == Action::RESTORE, "missing B still rejects the closer mode");
  auto stale_base = two;
  stale_base.base_age_p95 = 66.;
  Check(compare_low_target(stale_base) == Action::RESTORE, "stale B still rejects the closer mode");

  dyn::Controller failed_tail;
  failed_tail.Reset(4, legal);
  auto tail = window(4, 90., 30.);
  tail.late_phase_mask = 1u << 3;
  failed_tail.Observe(tail, output_limited);
  Check(failed_tail.Observe(tail, output_limited).multiplier == 3 && output_limited.effective == 116,
      "missed terminal phase is a supply signal, not a 90 fps target");
  dyn::Sample unknown_trial{.multiplier = 3, .seconds = 2.03};
  Check(failed_tail.Observe(unknown_trial, output_limited).action == Action::RESTORE,
      "an interval without comparable evidence does not pass a trial");
  failed_tail.Reset(4, legal);
  failed_tail.Observe(identical, output_limited);
  failed_tail.Observe(identical, output_limited);
  Check(failed_tail.Observe(identical, output_limited).multiplier == 3, "late old group does not close trial");
  auto not_applied = identical;
  not_applied.request_unapplied = true;
  Check(failed_tail.Observe(not_applied, output_limited).action == Action::RESTORE && failed_tail.Desired() == 4,
      "an unresolved request is bounded by real newer attempts, not retired resources or old feeds");
  dyn::Controller fresh;
  fresh.Reset(2, legal);
  for (int n = 0; n < 4; ++n) {
    const dyn::Sample based{.multiplier = 2, .seconds = 4. + n, .request_unapplied = true};
    Check(fresh.Observe(based, output_limited).action == Action::HOLD && fresh.Desired() == 2,
          "elapsed B-only attempts never infer a successful or failed neighboring mode");
  }
  Check(fresh.Refused(2).multiplier == 2
        && fresh.Observe(window(2, 60., 30.), output_limited).multiplier == 2,
        "a real 2x refusal is not a new capability even if higher modes exist");
  fresh.Reset(3, legal);
  fresh.Observe(window(3, 116., 116. / 3.), output_limited);
  Check(fresh.Observe(window(3, 116., 116. / 3.), output_limited).action == Action::PROBE_DOWN,
        "confirmed 3x can still test its lower neighbor");
  const dyn::Sample unavailable{.multiplier = 3, .seconds = 2.1, .request_unapplied = true};
  Check(fresh.Observe(unavailable, output_limited).action == Action::RESTORE && fresh.Desired() == 3,
        "inconclusive 2x trial returns to its own confirmed baseline, unlike an independent 2x request");
  failed_tail.Reset(8, legal);
  Check(failed_tail.Desired() == 4 && failed_tail.Refused(4).multiplier == 3, "entry clamps and a specific refusal is retained");
}

}  // namespace dynamic_fg_policy_cases
