/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

#include "standalone_vfg_playout.hpp"
#include "vfg_configuration.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

struct FlipMeterPlan {
  uint32_t outputs = 0;
  float batch_ms = 0.f;
  double first_display = 0., base_due = 0.;
  bool fixed = false;
  std::array<double, vfg::MAX_MULTIPLIER> fixed_slots{};
  uint64_t external_clock = 0;
  bool external_tearing = false, uncapped_tearing = false;

  double Step() const noexcept { return static_cast<double>(batch_ms) / outputs; }

  double DisplayAt(uint32_t phase) const noexcept {
    const auto index = (phase == 0 ? outputs - 1 : phase - 1);
    return fixed ? fixed_slots[index] : first_display + index * Step();
  }

  bool ReanchorFirst(double projected) noexcept {
    if (fixed) return projected <= first_display;
    const auto first = std::max(first_display, projected);
    if (first + (outputs - 1) * Step() > base_due) return false;
    first_display = first;
    return true;
  }
};

inline std::optional<FlipMeterPlan> PlanFlipMeter(
    uint32_t outputs, double first_display, double preferred_step, double physical_minimum,
    double base_due, std::span<const pacing::playout::Phase> phases, std::span<const double> earliest_outputs,
    std::span<const pacing::playout::Opportunity> fixed_slots = {},
    std::optional<double> continuing_first_display = {}, bool external_tearing = false,
    bool uncapped_tearing = false) noexcept {
  using pacing::playout::PhaseState;
  const bool fixed = !fixed_slots.empty();
  if (!fixed && continuing_first_display) first_display = *continuing_first_display;
  if (outputs < vfg::MIN_MULTIPLIER || outputs > vfg::MAX_MULTIPLIER || phases.size() != outputs - 1
      || earliest_outputs.size() != outputs || phases.front().state != PhaseState::READABLE
      || !(preferred_step > 0.) || !std::isfinite(preferred_step) || !std::isfinite(first_display)
      || !std::isfinite(base_due) || !std::isfinite(physical_minimum)) return std::nullopt;
  auto minimum = std::max(0., physical_minimum);
  if (external_tearing || uncapped_tearing) {
    // Each projected output supplies a lower bound on the configurable
    // spacing. A slower B tail must not reject an otherwise feasible batch.
    for (uint32_t index = 1; index < outputs; ++index) {
      minimum = std::max(minimum, (earliest_outputs[index] - first_display) / index);
    }
  }
  const auto maximum = (base_due - first_display) / (outputs - 1);
  if (maximum <= 0. || maximum < minimum) return std::nullopt;
  // The driver takes a float batch period. Project exactly the spacing we
  // request, including which side of a consecutive physical window it lands on.
  const auto desired = std::min(std::max(preferred_step, minimum), maximum);
  auto batch_ms = static_cast<float>(desired * outputs);
  if (static_cast<double>(batch_ms) / outputs > (fixed ? desired : maximum)) {
    batch_ms = std::nextafter(batch_ms, 0.f);
  }
  // On the fixed grid a sub-tick representation of an exact period still
  // requires distinct allowed refreshes. Do not round that slot up by a refresh.
  if (!fixed && static_cast<double>(batch_ms) / outputs < minimum) {
    batch_ms = std::nextafter(batch_ms, std::numeric_limits<float>::infinity());
    if (static_cast<double>(batch_ms) / outputs > maximum) return std::nullopt;
  }
  FlipMeterPlan plan{.outputs = outputs, .batch_ms = batch_ms,
                     .first_display = first_display, .base_due = base_due, .fixed = fixed,
                     .external_tearing = external_tearing, .uncapped_tearing = uncapped_tearing};
  auto slot = fixed_slots.begin();
  for (uint32_t index = 0; index < outputs; ++index) {
    const auto target = first_display + index * plan.Step();
    auto display = target;
    if (fixed) {
      slot = std::find_if(slot, fixed_slots.end(), [target](const auto& candidate) { return candidate.display_at >= target; });
      if (slot == fixed_slots.end()) return std::nullopt;
      display = (slot++)->display_at;
      plan.fixed_slots[index] = display;
      // The first picture has already been assigned a specific software slot.
      if (index == 0 && display != first_display) return std::nullopt;
    }

    if (display > base_due || earliest_outputs[index] > display) return std::nullopt;
    if (index == 0 || index == outputs - 1) continue;
    const auto& phase = phases[index];
    if (phase.index != index + 1 || phase.state == PhaseState::UNAVAILABLE || !phase.readable_at) return std::nullopt;
    // This combined path has already projected when copies can start and
    // how they overlap the driver wait. Do not also charge the compositor tail.
    if (!external_tearing && !uncapped_tearing && *phase.readable_at + phase.tail_ms > display) return std::nullopt;
  }
  return plan;
}

inline double FlipMeterDisplayAfterCall(double call, double tail, double submit, double accepted_floor) noexcept {
  // FRL's wait is already included in the acceptance floor, not in tail.
  return (accepted_floor > 0. ? std::max(call + tail, accepted_floor + std::max(0., tail - submit)) : call + tail);
}

struct FlipMeterHandoff {
  double now, call_floor, base_due, base_tail, base_call_floor, base_call_tail;
  double accepted_floor = 0., base_accepted_floor = 0., base_submit = 0.;
  std::optional<double> first_scan_floor;
  double wake_tail_ms = 0.;
  pacing::playout::PresentationWork image_copy, base_copy;
  double copy_queue_ready_at = -std::numeric_limits<double>::infinity();
  std::optional<double> prepared_copy_ready_at;
};

inline std::optional<pacing::playout::Choice> ContinueFlipMeter(
    const FlipMeterPlan& plan, uint32_t next_phase, const FlipMeterHandoff& handoff,
    std::span<const pacing::playout::Phase> phases, const pacing::playout::DriverReturnBudget* external_grants = nullptr,
    std::optional<double>* latest_meter_call = nullptr) noexcept {
  using namespace pacing::playout;
  const auto due = std::min(plan.base_due, handoff.base_due);
  if (plan.external_tearing) {
    if (external_grants == nullptr) return std::nullopt;
    const auto& grants = *external_grants;
    if (next_phase == plan.outputs) {
      // B is already next. Clearing the meter cannot buy an earlier FRL
      // grant for this same B. Submit it at the first legal opportunity.
      const auto base = grants.Project(grants.base, handoff.now, handoff.call_floor, grants.last_return);
      return Choice{.action = Action::BASE, .display_at = base.display_at, .call_at = base.submit_at};
    }
    if (phases.empty() || phases.front().index != next_phase) return std::nullopt;
    const auto& phase = phases.front();
    const auto work = grants.image.WithCopyProgress(phase.copy_enqueued, phase.copy_retired);
    // A configured batch owns the spacing after admission. Preserve the
    // terminal B by reserving its own recopy and the intervening grants,
    // instead of expiring an already readable I at a nominal scan time.
    const auto following_image = grants.Project(grants.image, 0., 0., 0.).accepted_at;
    const auto following_base = grants.Project(grants.base, 0., 0., 0.).display_at;
    const auto last_return = due - following_base - (plan.outputs - next_phase - 1) * following_image;
    const auto latest_call = last_return - work.submit_ms;
    const auto latest_record = latest_call - work.record_ms;
    const auto image = grants.Project(work, handoff.now, handoff.call_floor, grants.last_return);
    if (image.accepted_at > last_return || image.display_at > due) return std::nullopt;
    if (phase.state == PhaseState::IN_FLIGHT && handoff.now < latest_record) {
      return Choice{.wake_at = latest_record};
    }
    if (phase.state != PhaseState::READABLE) return std::nullopt;
    if (latest_meter_call != nullptr) *latest_meter_call = latest_call;
    return Choice{.action = Action::IMAGE, .phase = next_phase, .display_at = image.display_at, .call_at = image.submit_at};
  }
  if (plan.uncapped_tearing) {
    // There is no independent FRL in this mode. Offer each ready picture
    // against the batch's own source cadence. Sending all ready pictures
    // together can beat the reported flip targets, even with a live meter.
    if (next_phase == plan.outputs) {
      const auto scan = std::min(plan.DisplayAt(0), due);
      const auto latest = due - handoff.base_copy.submit_ms;
      const auto recorded = handoff.now + handoff.base_copy.record_ms;
      const auto gpu_ready = handoff.prepared_copy_ready_at.value_or(
          std::max(recorded, handoff.copy_queue_ready_at) + handoff.base_copy.gpu_copy_ms);
      // B is already owed by this hardware batch. The source target can
      // move its offer within the window, but cannot disqualify a ready B.
      const auto call = std::max({recorded, handoff.call_floor, handoff.base_call_floor,
                                 scan - handoff.base_call_tail - handoff.wake_tail_ms});
      if (call > latest || gpu_ready > due) return std::nullopt;
      if (latest_meter_call != nullptr) *latest_meter_call = latest;
      return Choice{.action = Action::BASE, .display_at = std::max({scan, call + handoff.base_copy.submit_ms, gpu_ready}),
                    .call_at = call};
    }
    if (phases.empty() || phases.front().index != next_phase) return std::nullopt;
    const auto& phase = phases.front();
    uint32_t expected = next_phase;
    for (const auto& remaining : phases) {
      if (remaining.index != expected++ || remaining.state == PhaseState::UNAVAILABLE) return std::nullopt;
    }
    if (expected != plan.outputs) return std::nullopt;
    const auto record_work = [](const Phase& image) {
      return std::max(0., image.submit_tail_ms.value_or(image.physical_submit_ms) - image.physical_submit_ms);
    };
    const auto call_tail = [&](const Phase& image) {
      // The ordinary composition path is not this hardware queue's timing.
      return image.physical_submit_ms + handoff.image_copy.display_ms;
    };
    const auto record = record_work(phase);
    const auto recorded = std::max(handoff.now, phase.readable_at.value_or(handoff.now)) + record;
    const auto start = std::max(recorded, handoff.call_floor);
    const auto first_gpu_ready = handoff.prepared_copy_ready_at.value_or(
        std::max(recorded, handoff.copy_queue_ready_at) + handoff.image_copy.gpu_copy_ms);
    const auto no_floor = -std::numeric_limits<double>::infinity();
    const auto finish_batch = [&](double first_call, double gpu_ready, bool use_observed_times) {
      auto returned = first_call + phase.physical_submit_ms;
      auto scan = std::max(first_call + call_tail(phase), gpu_ready + handoff.image_copy.display_ms);
      for (const auto& later : phases.subspan(1)) {
        const auto release = (use_observed_times ? later.readable_at.value_or(handoff.now) : no_floor);
        const auto submitted = std::max(returned, release) + record_work(later);
        returned = submitted + later.physical_submit_ms;
        gpu_ready = std::max(gpu_ready, submitted) + handoff.image_copy.gpu_copy_ms;
        scan = std::max({scan, submitted + call_tail(later), gpu_ready + handoff.image_copy.display_ms});
      }
      const auto base_recorded = returned + handoff.base_copy.record_ms;
      const auto base_call = std::max(base_recorded, use_observed_times ? handoff.base_call_floor : no_floor);
      gpu_ready = std::max(gpu_ready, base_recorded) + handoff.base_copy.gpu_copy_ms;
      return std::max({scan, base_call + handoff.base_call_tail, gpu_ready + handoff.base_copy.display_ms});
    };
    // The copies serialize on the physical queue. The earlier copy's GPU
    // work can run during a CPU wait, but B cannot overtake that work.
    if (finish_batch(start, first_gpu_ready, true) > due) return std::nullopt;
    // With releases held fixed, any delay on the current CPU call reaches B
    // through this same chain. The zero-origin projection gives that margin.
    const auto latest = due - finish_batch(0., no_floor, false);
    if (phase.state == PhaseState::IN_FLIGHT) {
      const auto last_record = due - finish_batch(0., handoff.image_copy.gpu_copy_ms, false) - record;
      if (handoff.now < last_record) return Choice{.wake_at = last_record};
      return std::nullopt;
    }
    // An already queued first copy and observed release times are independent
    // of its call. Within the resulting window the source slot is a preference.
    const auto scan = std::min(plan.DisplayAt(next_phase), latest + call_tail(phase));
    const auto call = std::max(start, scan - call_tail(phase) - handoff.wake_tail_ms);
    if (call > latest) return std::nullopt;
    if (latest_meter_call != nullptr) *latest_meter_call = latest;
    return Choice{.action = Action::IMAGE, .phase = next_phase,
                  .display_at = std::max({scan, call + call_tail(phase), first_gpu_ready + handoff.image_copy.display_ms}),
                  .call_at = call};
  }
  const auto base_slot = plan.DisplayAt(0);
  if (handoff.first_scan_floor && *handoff.first_scan_floor > plan.DisplayAt(next_phase == plan.outputs ? 0u : next_phase)) {
    return std::nullopt;
  }
  // A rolling write allowance holds the call, not recording or execution of
  // the copy. Fixed refresh retains its existing writable-slot rules.
  const auto now = (plan.fixed ? std::max(handoff.now, handoff.call_floor) : handoff.now);
  const auto call_at = (plan.fixed ? std::nullopt : std::optional(handoff.call_floor));
  const auto base_limit = (plan.fixed ? due : base_slot);
  if (base_slot > due || now + handoff.base_tail > base_limit
      || (!plan.fixed && FlipMeterDisplayAfterCall(std::max(now, handoff.base_call_floor),
                handoff.base_call_tail, handoff.base_submit, handoff.base_accepted_floor) > base_slot)) return std::nullopt;
  if (next_phase == plan.outputs) {
    if (now + handoff.base_tail > base_slot) return std::nullopt;
    return Choice{.action = Action::BASE, .display_at = base_slot, .call_at = call_at};
  }
  if (phases.empty() || phases.front().index != next_phase) return std::nullopt;
  const auto& phase = phases.front();
  const auto scan = plan.DisplayAt(next_phase);
  const auto latest = std::min(scan - phase.tail_ms, base_limit - handoff.base_tail);
  const auto call = std::max(now, handoff.call_floor);
  const auto accepted = (handoff.accepted_floor > 0. ? std::max(call + phase.physical_submit_ms, handoff.accepted_floor)
                                                     : call + phase.physical_submit_ms);
  if (call_at && (FlipMeterDisplayAfterCall(call, std::max(phase.call_to_scan_ms, phase.physical_submit_ms),
                                          phase.physical_submit_ms, handoff.accepted_floor) > scan
                  || accepted + handoff.base_tail > base_limit)) return std::nullopt;
  if (const auto fps = static_cast<uint32_t>(plan.external_clock); fps != 0) {
    // A late current acceptance moves the following external grants. Test B
    // from that acceptance, not from the earlier, unwritten schedule.
    const auto base_grant = accepted + (plan.outputs - next_phase) * (1000. / fps);
    if (FlipMeterDisplayAfterCall(std::max(accepted, handoff.base_call_floor), handoff.base_call_tail,
                                 handoff.base_submit, base_grant) > base_slot) return std::nullopt;
  }
  if (phase.state == PhaseState::READABLE && now <= latest) {
    return Choice{.action = Action::IMAGE, .phase = next_phase, .display_at = scan, .call_at = call_at};
  }
  if (phase.state == PhaseState::IN_FLIGHT && now < latest) return Choice{.wake_at = latest};
  return std::nullopt;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
