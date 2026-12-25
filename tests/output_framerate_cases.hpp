/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cmath>

#include "output_framerate.hpp"

template <typename Check>
void RunOutputFramerateCases(const Check& check) {
  namespace rate = renodx::addons::dlss5::output_framerate;
  constexpr int64_t start = 1'000'000'000;
  constexpr int64_t step = 10'000'000;
  {
    rate::AcceptedOutputRate accepted;
    constexpr int64_t tick = 50'000'000;
    accepted.Observe(0, start);
    accepted.Observe(4, start + tick);
    accepted.Observe(8, start + tick * 2);
    accepted.Observe(12, start + tick * 3);
    check(!accepted.Read(start + tick * 3), "accepted output warms on its own clock");
    accepted.Observe(16, start + tick * 4);
    check(accepted.Read(start + tick * 4) == 80., "accepted output includes all cumulative increments");
    accepted.Observe(18, start + tick * 5);
    check(accepted.Read(start + tick * 5) == 70., "an asynchronous tail contributes without another app Present");
    accepted.Observe(18, start + tick * 6);
    accepted.Observe(18, start + tick * 7);
    accepted.Observe(18, start + tick * 8);
    accepted.Observe(18, start + tick * 9);
    check(accepted.Read(start + tick * 9) == 0., "repeated successful polls prove that accepted output stopped");
    (void)accepted.Read(start + tick * 12);
    check(!accepted.Read(start + tick * 15), "rereading a cached zero cannot renew its validity");
    accepted.Observe(1, start + tick * 10);
    check(!accepted.Read(start + tick * 10), "counter rollback resets the accepted-output baseline");
    accepted = {};
    check(!accepted.Read(start + tick * 11), "replacement owner does not inherit any accepted output");
  }
  {
    // Two IDs between samples say how many were submitted, not which became
    // visible. Only an observed sequence without missing IDs counts display.
    rate::PresenterCadence counters;
    constexpr int64_t tick = 100'000'000;
    for (uint64_t i = 0; i <= 3; ++i) {
      const auto now = start + static_cast<int64_t>(i) * tick;
      counters.submitted.Observe(100 + 2 * i, now, false);
      counters.displayed.Observe(100 + 2 * i, now, true);
    }
    check(std::abs(counters.submitted.Read(start + 3 * tick) - 20.) < 0.001
          && counters.displayed.Read(start + 3 * tick) == 0.,
        "missing display IDs do not turn physical submissions into a displayed FPS");
    for (uint64_t i = 1; i <= 3; ++i) {
      counters.displayed.Observe(106 + i, start + (3 + static_cast<int64_t>(i)) * tick, true);
    }
    check(std::abs(counters.displayed.Read(start + 6 * tick) - 10.) < 0.001,
        "a continuous physical display sequence is independently measurable");
    counters.displayed.Observe(109, start + 7 * tick, true);
    check(std::abs(counters.displayed.Read(start + 7 * tick) - 10.) < 0.001
          && counters.displayed.Read(start + 6 * tick + rate::PresenterCadence::STALE_NS + 1) == 0.,
        "a repeated presentation statistic does not extend a stale output result");
    counters.displayed.Observe({}, start + 8 * tick, true);
    check(counters.displayed.Read(start + 8 * tick) == 0.,
        "unavailable statistics revoke the display measurement");
  }
  {
    rate::PresenterCadence rates;
    constexpr int64_t tick = 20'000'000;
    for (uint64_t i = 0; i <= 25; ++i) {
      const auto now = start + static_cast<int64_t>(i) * tick;
      // A scheduled generation with no extra accepted output stays unconfirmed.
      rates.accepted.Observe(100 + i, 200 + i, now, true);
    }
    check(rates.accepted.Read(start + 25 * tick) == 0., "a generation request is not an accepted multiplier");
    for (uint64_t i = 1; i <= 25; ++i) {
      const auto now = start + static_cast<int64_t>(25 + i) * tick;
      rates.accepted.Observe(125 + i, 225 + 2 * i, now, true);
    }
    check(rates.accepted.Read(start + 50 * tick) == 2. && rates.displayed.Read(start + 50 * tick) == 0.,
        "a real extra native output gives the accepted multiplier, not displayed FPS");
    rates.accepted.Observe(151, 0, start + 51 * tick, true);
    check(rates.accepted.Read(start + 51 * tick) == 0., "lost exact presenter identity revokes the accepted multiplier");
    for (uint64_t i = 0; i <= 25; ++i) {
      const auto now = start + static_cast<int64_t>(52 + i) * tick;
      rates.accepted.Observe(200 + i, 300 + 2 * i, now, false);
    }
    check(rates.accepted.Read(start + 77 * tick) == 0., "an unassociated output count cannot claim FG");
  }
  {
    rate::NativeDisplayCadence display;
    constexpr int64_t qpc_frequency = 10'000'000;
    constexpr int64_t observed_delay = 100'000;
    for (uint32_t i = 0; i <= 30; ++i) {
      const rate::NativeDisplayStamp stamp{.present = 40u + i, .display_refresh = 80u + i,
          .clock_refresh = 80u + i, .clock_qpc = i * 100'000 + qpc_frequency};
      // Variable observer delay, duplicate polls and the backend submission
      // counter have no bearing on intervals between displayed images.
      display.Observe(stamp, stamp.clock_qpc + observed_delay + i * 2'000, qpc_frequency);
      display.Observe(stamp, stamp.clock_qpc + observed_delay + i * 2'000 + 1, qpc_frequency);
    }
    check(std::abs(display.Read(13'100'000, qpc_frequency) - 100.) < .001,
        "corresponding display and clock refreshes yield the real physical cadence");
    display.Observe({.present = 70, .display_refresh = 110, .clock_refresh = 112, .clock_qpc = 13'100'000},
                    13'200'000, qpc_frequency);
    check(std::abs(display.Read(13'200'000, qpc_frequency) - 100.) < .001,
        "later scheduler clock samples for an unchanged displayed image are not counted");
    display.Observe({.present = 71, .display_refresh = 111, .clock_refresh = 112, .clock_qpc = 13'100'000},
                    13'200'000, qpc_frequency);
    check(std::abs(display.Read(13'300'000, qpc_frequency) - 100.) < .001,
        "a different clock refresh cannot time a new frame or erase the previous measurement");
    check(display.Read(21'000'000, qpc_frequency) == 0.,
        "a missing clock pairing cannot refresh measured displayed FPS");
    auto reset = display;
    reset.Observe({.present = 12, .display_refresh = 13, .clock_refresh = 13, .clock_qpc = 13'500'000},
                  13'600'000, qpc_frequency);
    check(reset.Read(13'600'000, qpc_frequency) == 0., "a display counter reset revokes the previous measurement");
    for (uint32_t i = 0; i <= 30; ++i) {
      display.Observe({.present = 71u + 2u * i, .display_refresh = 111u + i, .clock_refresh = 111u + i,
                       .clock_qpc = 14'000'000 + i * 100'000},
                      14'100'000 + i * 100'000, qpc_frequency);
    }
    check(std::abs(display.Read(17'100'000, qpc_frequency) - 100.) < .001,
        "unsampled present IDs preserve the prior rate without measuring skipped frames");
    check(display.Read(21'000'000, qpc_frequency) == 0., "unsampled present IDs cannot extend a measured sample");
    for (uint32_t i = 1; i <= 30; ++i) {
      const int64_t qpc = 17'000'000 + i * 200'000;
      display.Observe({.present = 131u + i, .display_refresh = 141u + i, .clock_refresh = 141u + i,
                       .clock_qpc = qpc}, qpc + 100'000, qpc_frequency);
    }
    check(std::abs(display.Read(23'100'000, qpc_frequency) - 50.) < .001,
        "a fresh contiguous physical sequence replaces the previous display rate");
  }
  {
    rate::NativeDisplayCadence display;
    // Each new present ordinal has a matching refresh pair, but several
    // adjacent ordinals refer to an already reported display instant.
    constexpr int64_t qpc_hz = 10'000'000, tick = 125'000;
    uint32_t ordinal = 6000;
    for (uint32_t i = 0; i <= 40; ++i) {
      const auto time = qpc_hz + static_cast<int64_t>(i) * tick;
      const auto refresh = 9000u + i;
      display.Observe({++ordinal, refresh, refresh, time}, time + 100, qpc_hz);
      if (i % 4 == 0) {
        const auto measured_ns = display.samples.measured_ns;
        display.Observe({++ordinal, refresh, refresh, time}, time + 200, qpc_hz);
        check(display.samples.measured_ns == measured_ns,
            "an advancing DXGI ordinal with the same paired clock is not a new timed frame");
      }
    }
    const auto now = qpc_hz + 40 * tick + 500;
    check(std::abs(display.Read(now, qpc_hz) - 80.) < .001 && display.samples.measured_ns == 1'500'000'000,
        "continuous distinct display clocks yield fresh true rate despite aliased ordinals");
    const auto fresh = display.samples.measured_ns;
    display.Observe({ordinal + 2, 9040, 9040, qpc_hz + 40 * tick}, now + 100, qpc_hz);
    display.Observe({ordinal + 3, 9041, 9041, qpc_hz + 41 * tick}, now + tick, qpc_hz);
    check(display.samples.measured_ns == fresh && display.samples.anchor_ns == 1'512'500'000,
        "a missing ordinal still re-anchors even when the next seen ordinal is aliased");
    display.Observe({ordinal + 4, 9039, 9039, qpc_hz + 39 * tick}, now + 2 * tick, qpc_hz);
    check(display.Read(now + 2 * tick, qpc_hz) == 0.,
        "a true paired clock rollback revokes existing display FPS");
  }
  {
    rate::NativeDisplayCadence display;
    constexpr int64_t qpc_hz = 1'000'000'000, ms = 1'000'000;
    const auto observe = [&](uint32_t present, uint32_t refresh, int64_t offset, uint32_t clock_refresh_delta = 0) {
      const auto qpc = start + offset * ms;
      display.Observe({present, refresh, refresh + clock_refresh_delta, qpc}, qpc + 1, qpc_hz);
    };
    observe(1, 1, 0);
    check(!display.ReadIntervals(start, qpc_hz), "one displayed image cannot measure an interval");
    observe(2, 2, 4);
    observe(2, 2, 8, 1);
    observe(3, 3, 14);
    observe(4, 4, 20);
    observe(5, 5, 40);
    const auto first = display.ReadIntervals(start + 40 * ms, qpc_hz);
    check(first && first->samples == 4 && first->p50_ms == 6. && first->p95_ms == 20.,
        "display intervals use matched timestamps and ignore repeated polling of the same image");

    observe(6, 6, 40);
    observe(7, 7, 50);
    observe(8, 8, 60);
    observe(9, 9, 65, 1);
    observe(10, 10, 70);
    observe(11, 11, 75);
    observe(13, 13, 100);
    observe(14, 14, 110);
    display.Observe({}, 0, qpc_hz);
    observe(15, 15, 115);
    observe(16, 16, 119);
    const auto recovered = display.ReadIntervals(start + 119 * ms, qpc_hz);
    check(recovered && recovered->samples == 8 && recovered->p50_ms == 6. && recovered->p95_ms == 20.,
        "aliases, missing IDs, unmatched clocks and absent observations break interval adjacency");
    check(!display.ReadIntervals(start + 119 * ms + rate::PresenterCadence::STALE_NS + 1, qpc_hz),
        "rereading a displayed interval snapshot never renews its age");
    observe(1, 1, 130);
    check(!display.ReadIntervals(start + 130 * ms, qpc_hz), "counter rollback discards interval history");
    observe(2, 2, 134);
    display = {};
    check(!display.ReadIntervals(start + 134 * ms, qpc_hz), "a new display binding or disjoint has no prior intervals");
  }
  {
    rate::NativeDisplayCadence display;
    constexpr int64_t qpc_hz = 1'000'000'000, ms = 1'000'000;
    for (uint32_t i = 1; i <= 3; ++i) {
      const auto qpc = start + static_cast<int64_t>(i - 1) * 300 * ms;
      display.Observe({i, i, i, qpc}, qpc, qpc_hz);
    }
    const auto recent = display.ReadIntervals(start + 1200 * ms, qpc_hz);
    check(recent && recent->samples == 1 && recent->p95_ms == 300.,
        "both endpoints must lie inside the recent interval horizon");

    constexpr uint32_t total = static_cast<uint32_t>(rate::NativeDisplayCadence::INTERVAL_CAPACITY) + 10;
    display = {};
    for (uint32_t i = 1; i <= total; ++i) {
      const auto qpc = start + static_cast<int64_t>(i) * 2 * ms;
      display.Observe({i, i, i, qpc}, qpc, qpc_hz);
    }
    const auto bounded = display.ReadIntervals(start + total * 2 * ms, qpc_hz);
    check(bounded && bounded->samples == rate::NativeDisplayCadence::INTERVAL_CAPACITY && bounded->p50_ms == 2.,
        "display interval storage retains a bounded number of recent pairs");
  }
  {
    constexpr int64_t lag = 100'000'000;
    const rate::OutputIdentity output{.swapchain = 1, .device = 2, .view = 3, .generation = 4};
    rate::MonitorPresenterSample sample{.output = output, .configuration = 7, .read_ns = start};
    sample.cadence.displayed = {.measured_ns = start - rate::PresenterCadence::STALE_NS + 3, .fps = 80.};
    const auto* on_contention = sample.Read(output, 7, start + 2, lag);
    check(on_contention != nullptr && on_contention->displayed.Read(start + 2) == 80.,
        "busy monitor can reuse a still-fresh measurement of the same output");
    check(on_contention != nullptr && on_contention->displayed.Read(start + 4) == 0.
          && sample.Read(output, 7, start + lag + 1, lag) == nullptr,
        "monitor reuse neither extends the sample timestamp nor the contention window");
    auto resized = output;
    ++resized.generation;
    check(sample.Read(resized, 7, start, lag) == nullptr && sample.Read(output, 8, start, lag) == nullptr
          && sample.Read({}, 7, start, lag) == nullptr,
        "resize, changed configuration, and cleared owner cannot reuse display FPS");
  }
  {
    rate::PresenterCadence cadence;
    cadence.displayed.PublishDisplay(90., 0, start);
    cadence.displayed.PublishDisplay(90., 700'000'000, start + 700'000'000);
    check(cadence.displayed.measured_ns == start && cadence.displayed.Read(start + 750'000'001) == 0.,
        "republishing retained physical FPS cannot extend its original expiration");
    cadence.displayed.PublishDisplay(93., 10'000'000, start + 800'000'000);
    check(cadence.displayed.Read(start + 850'000'000) == 93., "genuine new physical sample renews publication");
    cadence.displayed.PublishDisplay(0., -1, start + 810'000'000);
    check(cadence.displayed.Read(start + 810'000'000) == 0., "occlusion or invalid physical identity withdraws displayed FPS");
    cadence.displayed.PublishDisplay(93., rate::PresenterCadence::STALE_NS + 1, start + 850'000'000);
    check(cadence.displayed.Read(start + 850'000'000) == 0., "expired publication cannot revive display FPS");
    cadence.displayed.PublishDisplay(96., 0, start + 900'000'000);
    cadence = {.application_generation = 2};
    check(cadence.displayed.Read(start + 900'000'001) == 0., "new application generation clears the old published measurement");
  }
  rate::Stream stream;
  for (int64_t index = 0; index <= 200; ++index) {
    stream.Observe(rate::Source::XEFG_STATUS, 1, 2, start + index * step, 3, 4, 3);
  }
  auto snapshot = stream.Read(start + 200 * step);
  check(snapshot.available && std::abs(snapshot.fps - 300) < 0.001
          && snapshot.window_begin_ns == start && snapshot.window_end_ns == start + 200 * step
          && snapshot.fps_mad == 0 && snapshot.requested_multiplier == 4 && snapshot.observed_multiplier == 3
          && snapshot.identity == 1 && snapshot.split_available
          && snapshot.split_fps[0] == 300. && snapshot.split_fps[1] == 300.,
      "SDK counts establish four complete output bins independently of requested multiplier");
  const auto generation = snapshot.source_generation;
  stream.Observe(rate::Source::XEFG_STATUS, 1, 3, start + 201 * step, 4, 4, 4);
  check(!stream.Read(start + 201 * step).available && stream.snapshot.source_generation > generation,
      "configuration changes discard the previous output window");
  for (int64_t index = 202; index <= 401; ++index) {
    stream.Observe(rate::Source::XEFG_STATUS, 1, 3, start + index * step, 0, 4, 0);
  }
  snapshot = stream.Read(start + 401 * step);
  check(snapshot.available && snapshot.fps == 0 && snapshot.observed_multiplier == 0
          && snapshot.split_available && snapshot.split_fps[0] == 0. && snapshot.split_fps[1] == 0.,
      "zero SDK frames remain a valid measured zero rather than missing telemetry");
  check(!stream.Read(start + 502 * step).available, "stale output samples are unavailable");
  stream.Reset(rate::Reason::kDUPLICATE);
  check(!stream.snapshot.available && !stream.snapshot.split_available && stream.snapshot.reason == rate::Reason::kDUPLICATE,
      "duplicate application frames clear the output window");
  stream.Observe(rate::Source::PRESENT, 2, 3, start + 503 * step, 1, 1, 1);
  check(stream.snapshot.source == rate::Source::PRESENT && !stream.snapshot.available,
      "source changes warm a fresh window instead of retaining SDK counts");
  stream.Observe(rate::Source::PRESENT, 2, 3, start + 503 * step, 1, 1, 1);
  check(!stream.snapshot.available, "non-monotonic observations cannot complete a window");
  rate::Stream fractional;
  for (int64_t index = 0; index <= 200; ++index) {
    fractional.Observe(rate::Source::XEFG_STATUS, 1, 1, start + index * step,
        (index % 10 < 7 ? 4 : 3), 4);
  }
  check(std::abs(fractional.Read(start + 200 * step).observed_multiplier - 3.7) < 0.001,
      "observed XeFG multiplier is the full-window output to application count ratio");

  rate::Stream sdk_off;
  for (int64_t index = 0; index <= 200; ++index) {
    sdk_off.Observe(rate::Source::XEFG_STATUS, 77, 9, start + index * step, 1, 3, 1, false, 4, true);
  }
  snapshot = sdk_off.Read(start + 200 * step);
  check(snapshot.available && snapshot.identity == 77 && snapshot.source == rate::Source::XEFG_STATUS
          && snapshot.fg_off && std::abs(snapshot.fps - 100.) < 0.001 && snapshot.observed_multiplier == 1.
          && snapshot.requested_multiplier == 3,
      "SDK Off counts retain the output context identity and SDK source independently of its requested multiplier");
  sdk_off.Observe(rate::Source::XEFG_STATUS, 78, 9, start + 201 * step, 1, 3, 1, false, 4, true);
  snapshot = sdk_off.Read(start + 201 * step);
  check(!snapshot.available && snapshot.identity == 78 && snapshot.fg_off,
      "a different SDK context exposes its own identity and cannot inherit the preceding FPS window");
  snapshot = sdk_off.Read(start + 302 * step);
  check(!snapshot.available && !snapshot.fg_off,
      "stale SDK output cannot retain positive Off sample metadata");

  const uintptr_t native_back_buffers[] = {90, 91};
  rate::RegisterPresentOutput(9, 1, 900, native_back_buffers);
  const auto native_output = rate::MatchPresentOutput(9, 90);
  const auto observe_state = [](uint32_t viewport, uint32_t frames, int64_t now) {
    rate::ObserveNativeState(rate::BeginNativeState(viewport), true, frames, now);
  };
  const auto observe_application = [&](uint32_t frame, int64_t now) {
    rate::ObserveNativePresent(native_output, true, now, false, std::nullopt,
        rate::NativeApplicationFrame{.generation = 1, .index = frame});
  };
  {
    constexpr uint32_t viewport = 701;
    rate::BindNativeOutput(native_output, viewport);
    rate::ObserveNativeOptions(viewport, 5, 3, 0);
    observe_application(0, start);
    observe_state(viewport, 6, start + 1);
    check(rate::Read(native_output, start + 1).sdk_group_multiplier == 0,
        "the first SDK read has no interval and cannot confirm a mode");
    uint32_t index = 0;
    for (const uint32_t count : {4u, 1u, 2u, 6u}) {
      const auto now = start + ++index * step;
      observe_application(index, now);
      observe_application(index, now + 1);
      observe_state(viewport, count, now + 2);
      const auto group = rate::Read(native_output, now + 2);
      check(!group.available && group.sdk_group_multiplier == count && group.observed_multiplier == 0.,
          "an exact group including base-only can change before the first complete FPS window");
    }
    const auto end = start + index * step + 2;
    check(rate::Read(native_output, end + rate::PresenterCadence::STALE_NS + 1).sdk_group_multiplier == 0,
        "a group expires independently of the SDK FPS window");
    observe_application(5, start + 5 * step);
    observe_application(6, start + 6 * step);
    observe_state(viewport, 5, start + 6 * step + 1);
    check(rate::Read(native_output, start + 6 * step + 1).sdk_group_multiplier == 0,
        "five SDK frames over two bases are not a single 5x group");
    observe_application(7, start + 7 * step);
    observe_state(viewport, 3, start + 7 * step + 1);
    rate::ObserveNativeOptions(viewport, 5, 1, 4);
    check(rate::Read(native_output, start + 7 * step + 1).sdk_group_multiplier == 0,
        "a mode change clears prior evidence without confirming its requested count");
    observe_application(8, start + 8 * step);
    observe_state(viewport, 2, start + 8 * step + 1);
    check(rate::Read(native_output, start + 8 * step + 1).sdk_group_multiplier == 2,
        "the real SDK count can disagree with a fixed request");
    rate::ObserveNativeState(rate::BeginNativeState(viewport), false, 4, start + 8 * step + 2);
    check(rate::Read(native_output, start + 8 * step + 2).sdk_group_multiplier == 0,
        "a failed state read withdraws the group's confirmation");
    rate::ReleaseNativeViewport(viewport);
  }
  {
    constexpr uint32_t viewport = 702;
    rate::BindNativeOutput(native_output, viewport);
    rate::ObserveNativeOptions(viewport, 5, 1, 3, native_output);
    for (uint32_t i = 0; i < 200; ++i) {
      observe_application(i, start + i * step);
      observe_state(viewport, 3, start + i * step + 1);
    }
    const auto at = start + 200 * step;
    observe_application(200, at);
    const auto target = [&](float fps) { rate::ObserveNativeOptions(viewport, 5, 3, 0, native_output, fps); };
    target(120.f);
    observe_state(viewport, 3, at + 1);
    const auto interval = rate::Read(native_output, at + 1);
    check(interval.available && std::abs(interval.fps - 300.) < .001 && interval.sdk_group_multiplier == 0,
        "a late fixed group contributes to SDK FPS without confirming the new dynamic setting");

    const auto group = [&](int64_t now) { return rate::Read(native_output, now).sdk_group_multiplier; };
    observe_application(201, at + step);
    target(120.f);
    observe_state(viewport, 1, at + step + 1);
    target(120.f);
    check(group(at + step + 1) == 1, "identical game options preserve pending and confirmed dynamic groups");
    target(144.f);
    check(group(at + step + 1) == 0, "a new target clears the last confirmed group");
    observe_application(202, at + 2 * step);
    target(165.f);
    observe_state(viewport, 4, at + 2 * step + 1);
    check(group(at + 2 * step + 1) == 0, "a delayed SDK read cannot carry the previous target into the next one");

    const auto present = [&](uint32_t index, int64_t now, uint32_t maximum) {
      const auto call = rate::BeginNativeOutputPresent(native_output, 1, now);
      rate::ObserveNativePresent(native_output, true, now, true, call.binding,
          rate::NativeApplicationFrame{.generation = 1, .index = index},
          {.call = call.serial, .sdk_thread = 1, .registered_scope = true, .physical_call = call.physical_serial,
           .driver_maximum = maximum, .driver_target_fps = 165});
    };
    present(203, at + 3 * step, 4);
    observe_state(viewport, 3, at + 3 * step + 1);
    present(203, at + 3 * step + 2, 4);
    check(group(at + 3 * step + 2) == 3, "a repeated accepted driver ceiling preserves its group");
    present(203, at + 3 * step + 3, 2);
    check(group(at + 3 * step + 3) == 0, "a changed accepted ceiling cannot reuse the previous application's count");
    present(204, at + 4 * step, 2);
    observe_state(viewport, 2, at + 4 * step + 1);
    check(group(at + 4 * step + 1) == 2, "the next accepted base can confirm the new ceiling");
    rate::ReleaseNativeViewport(viewport);
  }
  rate::BindNativeOutput(native_output, 7);
  rate::ObserveNativeOptions(7, 5, 1, 2);
  constexpr int64_t fixed_step = 25'000'000;
  for (int64_t index = 0; index <= 80; ++index) {
    const auto now = start + index * fixed_step;
    rate::ObserveNativeEvaluation(native_output, 2, true, now);
    observe_application(static_cast<uint32_t>(index), now);
  }
  snapshot = rate::Read(native_output, start + 80 * fixed_step);
  check(snapshot.available && snapshot.source == rate::Source::NATIVE_FIXED
          && std::abs(snapshot.fps - 80) < 0.001 && snapshot.observed_multiplier == 0,
      "matched fixed native mode estimates 80 FPS from 40 identified application frames");
  const auto fixed_generation = snapshot.source_generation;
  const auto fixed_end = start + 80 * fixed_step;
  check(!rate::Read(native_output, fixed_end + rate::Stream::STALE_NS + 1).available,
      "fixed estimate expires with its active execution and application cadence");
  rate::ObserveNativeOptions(8, 5, 1, 5);
  observe_state(8, 100, fixed_end);
  check(rate::Read(native_output, fixed_end).source_generation == fixed_generation,
      "another viewport's Options and GetState leave fixed evidence on this output intact");
  rate::ObserveNativeEvaluation(native_output, 4, true, fixed_end + 1);
  snapshot = rate::Read(native_output, fixed_end + 1);
  check(!snapshot.available && snapshot.reason == rate::Reason::kUNKNOWN_FG
          && snapshot.source_generation > fixed_generation,
      "conflicting successful native declaration immediately revokes the fixed estimate");
  rate::ObserveNativeEvaluation(native_output, 1, true, fixed_end + 2);
  observe_application(81, fixed_end + 2);
  check(!rate::Read(native_output, fixed_end + 2).available,
      "a successful one-frame declaration cannot retain a multi-frame fixed estimate");
  rate::ObserveNativeOptions(7, 5, 3, 4);
  observe_application(82, fixed_end + step);
  check(!rate::Read(native_output, fixed_end + step).available
          && rate::Read(native_output, fixed_end + step).reason == rate::Reason::kUNKNOWN_FG,
      "dynamic mode cannot fall back to a fixed multiplier");
  for (int64_t index = 0; index <= 200; ++index) {
    observe_state(7, 2, fixed_end + (2 + index) * step);
  }
  snapshot = rate::Read(native_output, fixed_end + 202 * step);
  check(snapshot.available && snapshot.source == rate::Source::NATIVE_STATE && snapshot.dynamic
          && std::abs(snapshot.fps - 200) < 0.001 && snapshot.multiplier_variable
          && snapshot.observed_multiplier == 0,
      "passive SDK output counts support dynamic FG independently of its request");
  const auto sdk_serial = snapshot.window_serial;
  const auto sdk_generation = snapshot.source_generation;
  rate::ObserveNativeOptions(8, 5, 1, 7);
  observe_state(8, 100, fixed_end + 203 * step);
  rate::ObserveNativeOptions(7, 5, 3, 6);
  snapshot = rate::Read(native_output, fixed_end + 203 * step);
  check(snapshot.available && snapshot.window_serial == sdk_serial && snapshot.source_generation == sdk_generation
          && snapshot.requested_multiplier == 6,
      "same-path native request and another viewport's observations preserve the actual counts");

  const auto xe_output = rate::RegisterXeFGOutput(10, 1, 11, 0);
  rate::ObserveXeFGMetadata(xe_output, 4, 0);
  rate::ObserveXeFG(xe_output, 1, start, false, true, 4, true, false);
  check(!rate::Read(xe_output, start).available,
      "failed or occluded proxy Present cannot publish the SDK count");
  for (uint64_t index = 0; index <= 200; ++index) {
    rate::ObserveXeFG(xe_output, index + 2, start + static_cast<int64_t>(index) * step, true, true,
        (index % 10 < 7 ? 4u : 3u), true, false);
  }
  snapshot = rate::Read(xe_output, start + 200 * step);
  check(snapshot.available && snapshot.requested_multiplier == 0 && snapshot.maximum_multiplier == 4
          && std::abs(snapshot.observed_multiplier - 3.7) < 0.001,
      "XeFG without optional setter retains observed multiplier and separate init ceiling");
  rate::ObserveXeFGMetadata(xe_output, 4, 2);
  rate::ObserveXeFG(xe_output, 202, start + 201 * step, true, true, 123, false, false);
  const auto unchanged = rate::Read(xe_output, start + 201 * step);
  check(unchanged.available && unchanged.window_serial == snapshot.window_serial
          && unchanged.source_generation == snapshot.source_generation && unchanged.requested_multiplier == 2,
      "independent XeFG request metadata and an already-accounted result preserve the measured window");
  rate::ReleaseXeFGOutput(xe_output);
  const auto xe_replacement = rate::RegisterXeFGOutput(10, 1, 11, 0);
  rate::ObserveXeFG(xe_output, 203, start + 202 * step, true, true, 100, true, false);
  check(xe_replacement != xe_output && !rate::IsCurrentOutput(xe_output)
          && rate::Read(xe_replacement, start + 202 * step).source == rate::Source::NONE,
      "a late receipt cannot warm the replacement XeFG generation");
  for (uint64_t index = 0; index <= 200; ++index) {
    rate::ObserveXeFG(xe_replacement, index + 1, start + static_cast<int64_t>(index) * step,
        true, true, 2, index % 2 == 0, false);
  }
  snapshot = rate::Read(xe_replacement, start + 200 * step);
  check(snapshot.available && std::abs(snapshot.fps - 200) < 0.001
          && std::abs(snapshot.observed_multiplier - 4) < 0.001,
      "separate successful XeFG Presents of the same application frame increase only output count");
  rate::ReleaseXeFGOutput(xe_replacement);

  {
    constexpr uintptr_t owner = 0xA101, native = 0xA102, receiver = 0xA103, view = 0xA104, proxy = 0xA105;
    constexpr uintptr_t buffers[] = {0xA106, 0xA107};
    // Stand-in for the adapter's authoritative current lease. The policy
    // neither owns the SDK route nor caches the result of that query.
    static uintptr_t active_receiver = 0, active_frontend = 0;
    const rate::XeFGInputOwner input{.receiver = receiver,
        .is_yielded = [](uintptr_t sdk_receiver, uintptr_t frontend) {
          return sdk_receiver == active_receiver && frontend == active_frontend;
        }};
    rate::RegisterPresentOutput(owner, 1, native, buffers);
    const auto physical = rate::MatchPresentOutput(owner, buffers[0]);
    for (int64_t i = 0; i <= 200; ++i) {
      rate::ObservePresent(physical, start + i * step);
    }
    const auto end = start + 200 * step;
    const auto previous = rate::Read(physical, end);
    active_receiver = receiver;
    active_frontend = native;
    const auto sdk = rate::RegisterXeFGOutput(proxy, 1, view, native, input);
    rate::ObserveXeFGOutputLink(sdk, owner, native);
    const auto current = rate::Read(physical, end);
    check(previous.available && current.available && current.window_serial == previous.window_serial
              && rate::MatchPresentOutput(owner, buffers[1]) == physical,
        "the yielded receiver registration and SDK source link preserve the real application cadence");
    active_receiver = receiver + 1;
    check(rate::MatchPresentOutput(owner, buffers[0]) == sdk, "another live receiver cannot hide this SDK output");
    active_receiver = receiver;
    active_frontend = native + 1;
    check(rate::MatchPresentOutput(owner, buffers[1]) == sdk, "another frontend cannot hide this SDK output");
    active_frontend = native;
    check(rate::MatchPresentOutput(owner, buffers[0]) == physical, "valid current ownership restores the application output");
    active_receiver = 0;
    check(rate::MatchPresentOutput(owner, buffers[1]) == sdk, "withdrawn input ownership immediately restores SDK attribution");
    rate::ReleaseXeFGOutput(sdk);
    rate::DestroyPresentOutput(owner);
    active_frontend = 0;
  }

  const uintptr_t back_buffers_a[] = {30, 31};
  const uintptr_t back_buffers_b[] = {32, 33};
  rate::RegisterPresentOutput(21, 1, 210, back_buffers_a);
  rate::RegisterPresentOutput(22, 1, 220, back_buffers_b);
  const auto output_a = rate::MatchPresentOutput(21, 30);
  const auto output_b = rate::MatchPresentOutput(22, 32);
  check(!rate::MatchPresentOutput(21, 32) && rate::MatchPresentOutput(21, 31) == output_a,
      "different chains and rotating buffers resolve by actual resource and lifecycle");
  const rate::SourceIdentity source{.handle = 99, .generation = 1, .device = 1,
      .resource = 35, .resource_generation = 1};
  rate::BindSourceOutput(source, output_a);
  auto reused_resource = source;
  ++reused_resource.resource_generation;
  check(rate::FindSourceOutput(source) == output_a && !rate::FindSourceOutput(reused_resource),
      "a new SR resource at the same address must establish its own output relation");
  rate::BindSourceOutput(reused_resource, output_b);
  check(rate::FindSourceOutput(reused_resource) == output_b && rate::FindSourceOutput(source) == output_a,
      "only the actual SR resource generation supplies an output identity");
  rate::ObserveNativeOptions(91, 5, 0, 0);
  rate::ObserveNativeOptions(92, 5, 0, 0);
  check(rate::BindNativeOutputFromSource(91, source) && rate::NativeMode(output_a) == 0
            && !rate::BindNativeOutputFromSource(91, reused_resource)
            && !rate::BindNativeOutputFromSource(92, source) && !rate::NativeMode(output_b)
            && rate::BindNativeOutputFromSource(91, source),
      "confirmed Off follows the live SR relation without a Backbuffer tag and preserves conflicting owners");
  auto direct_back_buffer = source;
  direct_back_buffer.resource = back_buffers_b[0];
  check(rate::BindNativeOutputFromSource(92, direct_back_buffer) && rate::NativeMode(output_b) == 0,
      "the exact current SR backbuffer independently links an unbound viewport");
  const rate::SourceIdentity local_source{.handle = 100, .generation = 1, .device = 1,
      .resource = 37, .resource_generation = 2};
  const auto local_owner = rate::FindPresentOwner(local_source.device, back_buffers_a[0]);
  check(local_owner == output_a && !rate::BindNativeLocalSourceOutput(92, local_source, local_owner)
            && rate::BindNativeLocalSourceOutput(91, local_source, local_owner)
            && rate::FindSourceOutput(local_source) == local_owner && !rate::CaptureNativeLegacySourceTag(91),
      "a successful local tag pair binds its exact output without creating global tags or moving another viewport");
  for (int64_t index = 0; index <= 200; ++index) {
    rate::ObservePresent(output_a, start + index * step);
    if (index % 50 == 0) {
      rate::ObservePresent(output_b, start + index * step);
    }
  }
  snapshot = rate::Read(output_a, start + 200 * step);
  rate::DestroyPresentOutput(22);
  rate::ObserveNativeOptions(8, 5, 1, 5);
  const auto after_side = rate::Read(output_a, start + 200 * step);
  check(snapshot.available && snapshot.source == rate::Source::PRESENT && snapshot.fps == 100
          && after_side.window_begin_ns == snapshot.window_begin_ns
          && after_side.source_generation == snapshot.source_generation
          && after_side.window_serial == snapshot.window_serial && !rate::IsCurrentOutput(output_b),
      "side-chain Presents, destruction and unrelated Native requests leave the main output window intact");
  rate::RegisterPresentOutput(22, 1, 220, back_buffers_b);
  const auto replacement_b = rate::MatchPresentOutput(22, 32);
  for (int64_t index = 0; index <= 200; ++index) {
    rate::ObservePresent(replacement_b, start + (320 + index) * step);
  }
  check(replacement_b != output_b && rate::Read(replacement_b, start + 520 * step).available
          && !rate::Read(output_a, start + 520 * step).available,
      "a warmed replacement chain cannot provide the former main output's stale sample");
  rate::DestroyPresentOutput(21);
  rate::RegisterPresentOutput(21, 1, 210, back_buffers_a);
  check(rate::MatchPresentOutput(21, 30) != output_a && !rate::IsCurrentOutput(output_a)
            && !rate::FindSourceOutput(local_source) && !rate::BindNativeLocalSourceOutput(91, local_source, local_owner),
      "resize retires the old output even when swapchain and resource addresses are reused");
  rate::DestroyPresentOutput(21);
  rate::DestroyPresentOutput(22);

  rate::Stream slow_sdk;
  constexpr int64_t sdk_period = 1'050'000'000;
  for (int64_t index = 0; index <= 4; ++index) {
    slow_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start + index * sdk_period, 105);
  }
  snapshot = slow_sdk.Read(start + 4 * sdk_period + 1'100'000'000);
  check(snapshot.available && std::abs(snapshot.fps - 100.) < 0.001
          && snapshot.window_end_ns - snapshot.window_begin_ns == 4 * sdk_period,
      "native SDK intervals slightly slower than 1 Hz retain complete intervals and a fresh window");
  check(!slow_sdk.Read(start + 4 * sdk_period + 2'000'000'001).available,
      "native SDK observations still expire after the bounded two-second interval");
  rate::Stream uneven_sdk;
  uneven_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start, 0);
  uneven_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start + 500'000'000, 20);
  uneven_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start + 2'000'000'000, 90);
  uneven_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start + 2'750'000'000, 60);
  check(!uneven_sdk.Read(start + 2'750'000'000).split_available, "three completed intervals leave the split unavailable");
  uneven_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start + 4'000'000'000, 125);
  snapshot = uneven_sdk.Read(start + 4'000'000'000);
  check(snapshot.available && snapshot.split_available && snapshot.window_begin_ns == start
          && snapshot.window_end_ns == start + 4'000'000'000 && snapshot.fps == 73.75
          && snapshot.split_fps[0] == 55. && snapshot.split_fps[1] == 92.5,
      "each SDK half uses complete chronological counts divided by covered time");
  uneven_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start + 4'500'000'000, 5);
  snapshot = uneven_sdk.Read(start + 4'500'000'000);
  check(snapshot.available && snapshot.split_available && snapshot.window_begin_ns == start + 500'000'000
          && snapshot.window_end_ns == start + 4'500'000'000 && snapshot.fps == 70.
          && std::abs(snapshot.split_fps[0] - 150. / 2.25) < 0.001
          && std::abs(snapshot.split_fps[1] - 130. / 1.75) < 0.001,
      "the rolling ring still reports chronological weighted halves after the oldest bucket is replaced");
  rate::Stream fast_present;
  for (int64_t index = 0; index <= 200; ++index) {
    fast_present.Observe(rate::Source::PRESENT, 1, 1, start + index * step, 1);
  }
  check(!fast_present.Read(start + 200 * step + 1'100'000'000).available,
      "the longer SDK allowance does not extend ordinary Present freshness");

  rate::ReleaseNative();
  rate::BindNativeOutput(native_output, 7);
  rate::ObserveNativeOptions(7, 5, 3, 4);
  for (int64_t index = 0; index <= 400; ++index) {
    const int64_t now = start + index * step;
    rate::ObserveNativePresent(native_output, true, now);
    observe_state(7, 2, now);
  }
  snapshot = rate::Read(native_output, start + 400 * step);
  check(snapshot.available && snapshot.fps == 200. && snapshot.multiplier_variable && snapshot.observed_multiplier == 0.,
      "successful outer SDK calls without frame identity preserve output counts and leave the dynamic denominator unknown");

  rate::ReleaseNative();
  rate::BindNativeOutput(native_output, 7);
  rate::ObserveNativeOptions(7, 5, 3, 4);
  observe_application(0, start);
  observe_state(7, 0, start + 1);
  constexpr int64_t multiplier_change_frame = 840;
  bool saw_native_ratio = false;
  uint32_t queued_frames = 0;
  for (int64_t index = 1; index <= 2200; ++index) {
    const int64_t now = start + index * step;
    observe_application(static_cast<uint32_t>(index), now);
    observe_application(static_cast<uint32_t>(index), now + 1);
    queued_frames += (index > multiplier_change_frame ? 4u : 2u);
    if (index % 105 == 0) {
      observe_state(7, queued_frames, now + 1);
      queued_frames = 0;
    }
    if (index == multiplier_change_frame) {
      const auto sample = rate::Read(native_output, now + 1);
      saw_native_ratio = sample.available && std::abs(sample.observed_multiplier - 2.) < 0.001;
    }
  }
  snapshot = rate::Read(native_output, start + 2200 * step + 1);
  check(saw_native_ratio && snapshot.available && snapshot.source == rate::Source::NATIVE_STATE
          && std::abs(snapshot.observed_multiplier - 4.) < 0.001 && std::abs(snapshot.fps - 400.) < 0.001,
      "identified Native frames and their same-frame redeliveries preserve coverage across a measured 2x to 4x change");
  const auto native_generation = snapshot.source_generation;
  rate::ObserveNativePresent(native_output, true, start + 2201 * step);
  snapshot = rate::Read(native_output, start + 2201 * step);
  check(snapshot.available && snapshot.observed_multiplier == 0 && snapshot.source_generation == native_generation,
      "losing the frame identity withdraws the observed ratio while preserving the measured SDK FPS");
  rate::ObserveNativePresent(native_output, false, start + 2201 * step);
  snapshot = rate::Read(native_output, start + 2201 * step);
  check(!snapshot.available && snapshot.source_generation > native_generation,
      "a matched application Present failure invalidates the old SDK multiplier window");
  rate::ReleaseNative();
  rate::BindNativeOutput(native_output, 7);
  rate::ObserveNativeOptions(7, 5, 1, 2);
  constexpr int64_t interval_ns = 1'500'000'000;
  bool measured_80 = false;
  for (int64_t index = 0; index <= 2400; ++index) {
    const int64_t ns = start + index * step;
    rate::ObserveNativeEvaluation(native_output, 2, true, ns);
    if ((index * step) % interval_ns == 0) {
      observe_state(7, index <= 1200 ? 120u : 150u, ns);
    }
    if (index == 1200) {
      const auto sample = rate::Read(native_output, ns);
      measured_80 = sample.available && sample.fps == 80. && !sample.multiplier_variable && sample.rate_comparable
          && sample.observed_multiplier == 0.;
    }
  }
  snapshot = rate::Read(native_output, start + 2400 * step);
  check(measured_80 && snapshot.available && snapshot.fps == 100. && !snapshot.multiplier_variable && snapshot.rate_comparable
          && snapshot.observed_multiplier == 0. && snapshot.split_available
          && snapshot.split_fps[0] == 100. && snapshot.split_fps[1] == 100.,
      "fixed SDK counts retain both measured cadences and complete halves without a denominator");
  constexpr int64_t fixed_state_end = start + 2400 * step;
  for (int64_t index = 1; index <= 8; ++index) {
    const int64_t now = fixed_state_end + index * (interval_ns / 2);
    rate::ObserveNativeEvaluation(native_output, 2, true, now);
    if (index % 2 == 0) {
      observe_state(7, 0, now);
    }
  }
  snapshot = rate::Read(native_output, fixed_state_end + 4 * interval_ns);
  check(snapshot.available && snapshot.rate_comparable && snapshot.fps == 0.
          && snapshot.observed_multiplier == 0. && snapshot.rate_multiplier == 2.,
      "fixed Native evidence permits a complete measured zero-FPS window without a denominator");

  rate::ReleaseNative();
  rate::BindNativeOutput(native_output, 7);
  rate::ObserveNativeOptions(7, 5, 3, 4);
  constexpr uint32_t applications_per_interval = 30;
  constexpr int64_t application_period_ns = interval_ns / applications_per_interval;
  observe_application(0, start);
  observe_state(7, 0, start);
  for (uint32_t application = 1; application <= 8 * applications_per_interval; ++application) {
    const int64_t now = start + application * application_period_ns;
    observe_application(application, now);
    if (application % applications_per_interval != 0) continue;
    const uint32_t interval = application / applications_per_interval;
    observe_state(7, (interval <= 4 && interval % 2 == 0 ? 120u : 60u), now);
    snapshot = rate::Read(native_output, now);
    if (interval == 4) {
      check(snapshot.available && snapshot.source == rate::Source::NATIVE_STATE && snapshot.multiplier_variable
              && snapshot.fps == 60. && snapshot.observed_multiplier == 3.
              && snapshot.split_available && snapshot.split_fps[0] == 60. && snapshot.split_fps[1] == 60.
              && !snapshot.rate_comparable,
          "alternating Native 2x and 4x intervals retain their measured FPS and reject adaptive comparison");
    } else if (interval == 7) {
      check(snapshot.available && !snapshot.rate_comparable,
          "Native comparison remains blocked while the last 4x interval is in the window");
    } else if (interval == 8) {
      check(snapshot.available && snapshot.rate_comparable && snapshot.fps == 40. && snapshot.observed_multiplier == 2.,
          "four stable Native intervals restore adaptive comparison");
    }
  }

  rate::Stream frequent_sdk;
  constexpr int64_t sdk_step_ns = rate::Stream::BIN_NS / 2;
  frequent_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, start, 0);
  for (int64_t read = 1; read <= 16; ++read) {
    const int64_t now = start + read * sdk_step_ns;
    const double frames = (read % 2 != 0 ? 10. : (read <= 8 ? 20. : 11.));
    frequent_sdk.Observe(rate::Source::NATIVE_STATE, 1, 1, now, frames, 0, 0, false, 0, false, 5);
    if (read == 8) {
      snapshot = frequent_sdk.Read(now);
      check(snapshot.available && snapshot.fps == 60. && snapshot.fps_mad == 0. && !snapshot.rate_comparable,
          "Native SDK reads that alternate within every bin are incomparable despite identical bin rates");
    }
  }
  snapshot = frequent_sdk.Read(start + 16 * sdk_step_ns);
  check(snapshot.available && snapshot.rate_comparable && snapshot.fps == 42.,
      "Native SDK intervals within ten percent remain comparable");

  rate::ReleaseNative();
  rate::BindNativeOutput(native_output, 7);
  rate::ObserveNativeOptions(7, 5, 3, 2);
  uint32_t next_application = 0;
  for (int64_t index = 0; index <= 600; ++index) {
    const int64_t ns = start + index * step;
    if (index < 210 || index > 340) {
      observe_application(next_application++, ns);
    }
    if ((index * step) % interval_ns == 0) {
      observe_state(7, 120, ns);
    }
  }
  snapshot = rate::Read(native_output, start + 600 * step);
  check(snapshot.available && snapshot.fps == 80 && snapshot.multiplier_variable && !snapshot.rate_comparable
          && snapshot.observed_multiplier == 0,
      "fresh application endpoints cannot cover a missing middle segment of a variable-rate SDK interval");
  for (int64_t index = 601; index <= 1200; ++index) {
    const int64_t ns = start + index * step;
    observe_application(next_application++, ns);
    if ((index * step) % interval_ns == 0) {
      observe_state(7, 120, ns);
    }
  }
  snapshot = rate::Read(native_output, start + 1200 * step);
  check(snapshot.available && snapshot.multiplier_variable && snapshot.rate_comparable
          && std::abs(snapshot.observed_multiplier - 0.8) < 0.001,
      "complete subsequent intervals restore the observed variable-rate ratio");

  rate::ReleaseNative();
  rate::BindNativeOutput(native_output, 7);
  rate::ObserveNativeOptions(7, 5, 3, 2);
  next_application = 0;
  for (int64_t index = 0; index <= 600; ++index) {
    const int64_t ns = start + index * step;
    if (index >= 210 && index <= 340) {
      observe_application(next_application - 1, ns);
    } else {
      observe_application(next_application++, ns);
    }
    if ((index * step) % interval_ns == 0) {
      observe_state(7, 120, ns);
    }
  }
  snapshot = rate::Read(native_output, start + 600 * step);
  check(snapshot.available && snapshot.fps == 80 && snapshot.multiplier_variable
          && std::abs(snapshot.observed_multiplier - 480. / 469.) < 0.001,
      "known same-frame redeliveries keep the interval covered without adding denominator frames");

  const auto late_query = rate::BeginNativeState(7);
  rate::DestroyPresentOutput(9);
  rate::RegisterPresentOutput(9, 1, 900, native_back_buffers);
  const auto replacement = rate::MatchPresentOutput(9, 90);
  rate::BindNativeOutput(replacement, 7);
  rate::ObserveNativeState(late_query, true, 120, start + 1300 * step);
  check(replacement != native_output && rate::Read(replacement, start + 1300 * step).source == rate::Source::NONE,
      "an old SDK read cannot be relabeled with a replacement output generation");

  const uintptr_t side_back_buffers[] = {100, 101};
  rate::RegisterPresentOutput(10, 1, 1000, side_back_buffers, 5000);
  const auto native_side = rate::MatchPresentOutput(10, 100);
  constexpr uintptr_t main_feature = 701, side_feature = 801, replacement_feature = 702;
  rate::BindNativeOutput(native_side, 8);
  rate::ObserveNativeOptions(7, 5, 1, 2);
  rate::ObserveNativeOptions(8, 5, 3, 4);
  const int64_t feature_start = start + 1400 * step;
  const int64_t feature_end = feature_start + 200 * step;
  for (int64_t index = 0; index <= 200; ++index) {
    const int64_t ns = feature_start + index * step;
    rate::ObserveNativeEvaluation(replacement, 2, true, ns, main_feature);
    rate::ObserveNativeEvaluation(native_side, 0, true, ns, side_feature);
    observe_state(7, 2, ns);
    observe_state(8, 1, ns);
  }
  const auto main_before_release = rate::Read(replacement, feature_end);
  const auto side_before_release = rate::Read(native_side, feature_end);
  const auto main_binding = rate::NativeBindingGeneration(replacement);
  check(main_before_release.available && main_before_release.fps == 200
            && side_before_release.available && side_before_release.fps == 100
            && rate::NativeFeatureOutput(main_feature) == replacement
            && rate::NativeFeatureOutput(side_feature) == native_side,
        "different Native features and viewports have independent windows on the same device");
  rate::ReleaseNativeFeature(side_feature);
  const auto main_after_release = rate::Read(replacement, feature_end);
  check(!rate::NativeFeatureOutput(side_feature) && !rate::Read(native_side, feature_end).available
            && main_after_release.available && main_after_release.window_serial == main_before_release.window_serial
            && main_after_release.source_generation == main_before_release.source_generation
            && rate::NativeBindingGeneration(replacement) == main_binding && rate::NativeMode(replacement) == 1,
        "releasing a Native feature clears only its output and preserves the other viewport's window");

  const auto old_feature_query = rate::BeginNativeState(7);
  const int64_t feature_change = feature_end + step;
  rate::ObserveNativeEvaluation(replacement, 2, true, feature_change, replacement_feature);
  const auto replacement_binding = rate::NativeBindingGeneration(replacement);
  rate::ReleaseNativeFeature(main_feature);
  rate::ObserveNativeState(old_feature_query, true, 200, feature_change + 1);
  check(!rate::NativeFeatureOutput(main_feature) && rate::NativeFeatureOutput(replacement_feature) == replacement
            && replacement_binding != main_binding && rate::NativeBindingGeneration(replacement) == replacement_binding
            && rate::NativeMode(replacement) == 1 && !rate::Read(replacement, feature_change + 1).available,
        "changing only the Native feature on a viewport withdraws the old window and rejects its late receipt");
  const int64_t new_feature_start = feature_change + step;
  for (int64_t index = 0; index <= 200; ++index) {
    const int64_t ns = new_feature_start + index * step;
    rate::ObserveNativeEvaluation(replacement, 2, true, ns, replacement_feature);
    observe_state(7, 2, ns);
  }
  const auto new_feature_sample = rate::Read(replacement, new_feature_start + 200 * step);
  check(new_feature_sample.available && new_feature_sample.fps == main_before_release.fps
            && new_feature_sample.source_generation > main_before_release.source_generation
            && new_feature_sample.window_begin_ns == new_feature_start,
        "the new Native feature warms its own window even when viewport, FPS and multiplier agree");
  // A declared group is not evidence of the game's actual native model.
  const auto original_start = new_feature_start + 201 * step;
  const auto original_binding = rate::BeginNativeEvaluation(replacement, replacement_feature, true);
  rate::ObserveNativeEvaluation(replacement, 3, true, original_start, replacement_feature, original_binding,
      rate::NativeEvaluationPhase{.count = 2, .index = 1, .frame = 72, .source = 101, .thread = 3, .streamline = true});
  check(rate::Read(replacement, original_start).native_original_multiplier == 0,
      "an incomplete real NGX group does not identify native frame generation");
  rate::ObserveNativeEvaluation(replacement, 3, true, original_start + 1, replacement_feature, original_binding,
      rate::NativeEvaluationPhase{.count = 2, .index = 2, .frame = 72, .source = 101, .thread = 3});
  check(rate::Read(replacement, original_start + 1).native_original_multiplier == 3
            && rate::Read(replacement, original_start + 1).native_original_streamline
            && rate::Read(native_side, original_start + 1).native_original_multiplier == 0,
      "complete real NGX phases identify only their physical output and SDK scope");
  rate::ObserveNativeEvaluation(replacement, 3, true, original_start + 2, replacement_feature, original_binding,
      rate::NativeEvaluationPhase{});
  check(rate::Read(replacement, original_start + 2).native_original_multiplier == 0,
      "a wrapper substitute cannot inherit the previous native producer receipt");
  rate::ObserveNativeEvaluation(replacement, 2, true, original_start + 3, replacement_feature, original_binding,
      rate::NativeEvaluationPhase{.count = 1, .index = 1, .frame = 73, .source = 101, .thread = 3});
  check(rate::Read(replacement, original_start + 3).native_original_multiplier == 2
            && !rate::Read(replacement, original_start + 3).native_original_streamline,
      "a real native 2x group is independent of an unconfirmed SDK pacing scope");
  rate::ObserveNativeOptions(7, 6, 0, 2);
  rate::ObserveNativeEvaluation(replacement, 2, true, original_start + 4, replacement_feature, original_binding,
      rate::NativeEvaluationPhase{.count = 1, .index = 1, .frame = 74, .source = 101, .thread = 3});
  check(rate::Read(replacement, original_start + 4).native_original_multiplier == 0,
      "Off retires the native receipt and rejects a late evaluation from the prior binding");
  // Passive game FSR: configuration is never an actual generator receipt.
  check(rate::ObserveNativeFsrConfiguration(11, 802, 9000, true, false, 76, 5000, 2) == 0,
      "a proxy cannot associate a physical output on the wrong device");
  const auto proxy_epoch = rate::ObserveNativeFsrConfiguration(11, 802, 9000, true, false, 76, 5000, 1);
  check(proxy_epoch != 0 && rate::ObserveNativeFsrConfiguration(11, 802, 9000, true, false, 77) == proxy_epoch,
      "SDK proxy maps once to its unique current HWND and native device");
  rate::ObserveNativeFsrConfiguration(11, 802, 9000, false, false, 77);
  rate::ObserveNativeFsrConfiguration(12, 800, 1000, true, false, 77);
  check(rate::Read(native_side, original_start + 5).native_fsr_multiplier == 0,
      "native FSR configure alone exposes no model");
  const auto fsr_ticket = rate::BeginNativeFsrGenerate(12, 800, false, 343, 77);
  check(fsr_ticket != 0 && rate::BeginNativeFsrGenerate(12, 800, false, 343, 76) == 0,
      "native FSR generation requires the current configured frame and output");
  auto fsr_submission = std::make_shared<renodx::addons::dlss5::submission::PassiveNativeForward>();
  rate::ObserveNativeFsrGenerate(fsr_ticket, 1, original_start + 5, fsr_submission);
  check(!rate::Read(native_side, original_start + 5).native_fsr_submitted,
      "a successful Generate awaiting actual forward has no submission receipt");
  const bool reserved = fsr_submission->Reserve();
  fsr_submission->Complete(true);
  check(reserved && rate::Read(native_side, original_start + 5).native_fsr_submitted
            && rate::Read(native_side, original_start + 5).native_fsr_multiplier == 2
            && !rate::Read(native_side, original_start + 5).native_fsr30
            && rate::Read(replacement, original_start + 5).native_fsr_multiplier == 0,
      "real accepted FSR 3.1 generation belongs only to its configured physical output");
  rate::ObserveNativeFsrConfiguration(12, 800, 1000, false, false, 78);
  rate::ObserveNativeFsrGenerate(fsr_ticket, 1, original_start + 6);
  check(rate::Read(native_side, original_start + 6).native_fsr_multiplier == 0,
      "FSR off rejects late Generate from retired binding");
  rate::ObserveNativeFsrConfiguration(13, 801, 1000, true, true, 0);
  check(rate::BeginNativeFsrGenerate(13, 0, true, 343, 0) != 0,
      "an SDK 3.0 module's unique configured physical context owns a private source alias");
  const auto legacy_ticket = rate::BeginNativeFsrGenerate(13, 0, true, 100, 0);
  rate::ObserveNativeFsrGenerate(legacy_ticket, 1, original_start + 7);
  check(legacy_ticket != 0 && rate::Read(native_side, original_start + 7).native_fsr_multiplier == 2
            && rate::Read(native_side, original_start + 7).native_fsr30,
      "legacy FSR Generate identifies the matching configured physical output");
  rate::InvalidateNativeFsrGenerate(13, 801, true);
  rate::ObserveNativeFsrGenerate(legacy_ticket, 1, original_start + 8);
  check(rate::Read(native_side, original_start + 8).native_fsr_multiplier == 0,
      "legacy skipped presentation revokes the preceding Generate receipt");
  const auto native_md = rate::MatchNativeFsrConfiguredOutput(1000, 0, 0);
  auto pending_md = std::make_shared<renodx::addons::dlss5::submission::PassiveNativeForward>();
  rate::ObserveNativeMdSubmission(native_md, pending_md);
  check(native_md == native_side && !rate::NativeMdConfirmed(native_md) && !rate::NativeMdConfirmed(replacement),
      "a passive native guide dispatch is pending and belongs only to the configured output");
  check(pending_md->Reserve(), "native guide recording forwarded");
  pending_md->Complete(true);
  check(rate::NativeMdConfirmed(native_md) && !rate::NativeMdConfirmed(replacement),
      "actual submitted native M+D is confirmed only for its output");
  auto tag_submit = std::make_shared<renodx::addons::dlss5::submission::PassiveNativeForward>();
  rate::NativeMdTagPair tags{.output = replacement, .present_id = 34,
      .motion = {.identity = 11, .through_present = true},
      .depth = {.identity = 12, .submitted = tag_submit}};
  check(!tags.Matches(replacement, 34), "XeSS ONLY_NOW guide is not confirmed before forwarding");
  check(tag_submit->Reserve(), "XeSS original tagged recording forwards");
  tag_submit->Complete(true);
  check(tags.Matches(replacement, 34) && !tags.Matches(replacement, 35) && !tags.Matches(native_md, 34),
      "only one matched real SDK Present ID/output can use both successful native tags");
  rate::ObservePresentedNativeMd(replacement);
  check(rate::NativeMdConfirmed(replacement), "successful matching XeSS present establishes the output recommendation");
  rate::DestroyPresentOutput(10);
  check(!rate::NativeMdConfirmed(native_md), "retired native guide output cannot be reused");
  rate::DestroyPresentOutput(9);
  rate::ReleaseNative();
}
