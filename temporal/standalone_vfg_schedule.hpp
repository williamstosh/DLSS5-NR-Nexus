/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <new>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

#include "standalone_vfg_exact_cost.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing {

inline constexpr uint32_t BASE_PHASE = 255;
using ReadyMask = uint32_t;
inline constexpr size_t MAX_CANDIDATES = 16;
inline constexpr size_t MAX_SLOTS = 11;
inline constexpr uint8_t HOLD = 255;

struct Picture {
  uint64_t source;
  uint32_t phase = BASE_PHASE;

  auto operator<=>(const Picture&) const = default;
  constexpr bool IsBase() const { return phase == BASE_PHASE; }
};

struct Candidate {
  Picture picture;
  double nominal;
  // Previously observed B-only shadow slot. A missing value lets the shadow
  // queue find the first such slot within this window.
  std::optional<double> first_base_opportunity;
  std::optional<exact::Rational> exact_nominal = std::nullopt;
  std::optional<exact::Rational> exact_first_base_opportunity = std::nullopt;
};

struct SourceKnot {
  double time;
  uint64_t source;
  std::optional<exact::Rational> exact_time = std::nullopt;
};

struct Opportunity {
  double time;
  double width;
  bool capacity = true;
  std::optional<exact::Rational> exact_time = std::nullopt;
  std::optional<exact::Rational> exact_width = std::nullopt;
};

// Bit i refers to candidates[i]. Slot zero is the current observation.
struct World {
  std::array<ReadyMask, MAX_SLOTS> ready{};
  double probability = 1;
  std::optional<exact::Rational> exact_probability = std::nullopt;
};

struct Input {
  uint32_t multiplier;
  Picture last;
  std::span<const Candidate> candidates;
  // Times are milliseconds relative to one origin. Explicit exact values
  // take precedence over legacy fields. Order knots by (time, source). Keep the
  // latest knot at or before the window and the already admitted knots after it.
  std::span<const SourceKnot> reference;
  std::span<const Opportunity> opportunities;
  // Successor already admitted when last (a B) was accepted by the physical chain.
  std::optional<uint64_t> next_base_was_pending = std::nullopt;
  // The host has evidence that the root picture can remain visible.
  bool last_can_be_kept = true;
};

enum class HoldKind : uint8_t {
  NONE,
  NO_BASE,             // No B can be sent at this opportunity.
  KEEP_VISIBLE,        // Continue a picture already advanced by this playout.
  WAIT_FOR_NEW_PHASE,  // Spend an available B slot on a proven conditional payoff.
};

struct Branch {
  std::array<ReadyMask, MAX_SLOTS> ready{};
  std::array<uint8_t, MAX_SLOTS> actions{};
  std::array<HoldKind, MAX_SLOTS> hold_kinds{};
};

struct ReadyDecision {
  uint8_t action = HOLD;
  HoldKind hold_kind = HoldKind::NO_BASE;
  size_t slot_count = 0;
};

struct Plan {
  std::vector<Branch> branches;
  // Shared slot-zero action. For differing initial observations, use the
  // matching branch instead.
  uint8_t first = HOLD;
};

namespace internal {

using exact::PhaseError;
using exact::Rational;

inline constexpr ReadyMask Bit(size_t index) { return ReadyMask{1} << index; }

inline Rational ScoringTime(const std::optional<Rational>& precise, double legacy) {
  return (precise ? *precise : Rational::FromLegacyMilliseconds(legacy));
}

struct SlotTime {
  Rational time;
  Rational width;
};

inline SlotTime ScoringTime(const Opportunity& slot) {
  return {.time = ScoringTime(slot.exact_time, slot.time), .width = ScoringTime(slot.exact_width, slot.width)};
}

struct ReferenceClock {
  ReferenceClock(std::span<const SourceKnot> knots, const Rational& left, const Rational& right) {
    if (knots.empty()) return;
    const auto before_knot = [](const Rational& time, const SourceKnot& knot) {
      return time < ScoringTime(knot.exact_time, knot.time);
    };
    auto first = std::upper_bound(knots.begin(), knots.end(), left, before_knot);
    if (first != knots.begin()) {
      --first;
    }
    auto end = std::upper_bound(first, knots.end(), right, before_knot);
    if (end != knots.end()) {
      ++end;
    }
    count = static_cast<size_t>(end - first);
    if (count > local.size()) {
      overflow.resize(count);
    }
    auto* output = (overflow.empty() ? local.data() : overflow.data());
    for (; first != end; ++first, ++output) {
      *output = {.time = ScoringTime(first->exact_time, first->time), .source = first->source};
    }
  }

  std::span<const exact::SourceKnot> View() const noexcept {
    return {(overflow.empty() ? local.data() : overflow.data()), count};
  }

  std::array<exact::SourceKnot, MAX_CANDIDATES + 1> local{};
  std::vector<exact::SourceKnot> overflow;
  size_t count = 0;
};

inline PhaseError CompareHeld(const exact::PhaseMoments& reference, Picture picture, uint32_t multiplier) {
  return reference.Compare(picture.source, (picture.IsBase() ? 0 : static_cast<int64_t>(picture.phase) - multiplier));
}

struct Eligible {
  ReadyMask newer = 0;
  ReadyMask pair = 0;
  uint8_t base = HOLD;
};

inline Eligible NextPair(std::span<const Candidate> candidates, Picture last) noexcept {
  Eligible result;
  uint64_t source = 0;
  for (size_t index = 0; index < candidates.size(); ++index) {
    const Picture picture = candidates[index].picture;
    if (picture <= last) continue;
    result.newer |= Bit(index);
    if (picture.IsBase() && (result.base == HOLD || picture.source < source)) {
      result.base = static_cast<uint8_t>(index);
      source = picture.source;
    }
  }
  if (result.base == HOLD) return result;
  for (ReadyMask remaining = result.newer; remaining != 0; remaining &= remaining - 1) {
    const auto index = static_cast<size_t>(std::countr_zero(remaining));
    if (candidates[index].picture.source == source) {
      result.pair |= Bit(index);
    }
  }
  return result;
}

struct BaseDebt {
  Rational peak;
  Rational energy;
};

struct ShadowQueue {
  std::span<const Candidate> candidates;
  ReadyMask unserved = 0;
  ReadyMask recorded = 0;
  std::array<Rational, MAX_CANDIDATES> nominal{};
  std::array<Rational, MAX_CANDIDATES> bounds{};

  ShadowQueue(std::span<const Candidate> candidates, ReadyMask active) : candidates(candidates) {
    for (; active != 0; active &= active - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(active));
      const auto& candidate = candidates[index];
      if (!candidate.picture.IsBase()) continue;
      nominal[index] = ScoringTime(candidate.exact_nominal, candidate.nominal);
      if (candidate.exact_first_base_opportunity) {
        bounds[index] = std::max(*candidate.exact_first_base_opportunity, nominal[index]);
        recorded |= Bit(index);
      } else if (candidate.first_base_opportunity) {
        bounds[index] = std::max(Rational::FromLegacyMilliseconds(*candidate.first_base_opportunity), nominal[index]);
        recorded |= Bit(index);
      } else {
        unserved |= Bit(index);
      }
    }
  }

  void Advance(bool capacity, const Rational& time, ReadyMask ready) {
    if (!capacity || unserved == 0) return;
    auto head = static_cast<size_t>(std::countr_zero(unserved));
    for (ReadyMask rest = unserved & (unserved - 1); rest != 0; rest &= rest - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(rest));
      if (candidates[index].picture < candidates[head].picture) {
        head = index;
      }
    }
    if ((ready & Bit(head)) == 0) return;
    bounds[head] = std::max(time, nominal[head]);
    recorded |= Bit(head);
    unserved &= ~Bit(head);
  }

  BaseDebt Debt(ReadyMask pending, const SlotTime& slot, const Rational& tick) const {
    BaseDebt result;
    pending &= recorded;
    if (pending == 0) return result;
    const auto end = slot.time + slot.width;
    for (; pending != 0; pending &= pending - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(pending));
      if (end <= bounds[index]) continue;
      const auto age = (end - bounds[index]) / tick;
      result.peak = std::max(result.peak, age);
      result.energy = result.energy + age * age;
    }
    result.energy = result.energy * slot.width;
    return result;
  }
};

inline auto ActionPriority(std::span<const Candidate> candidates, uint8_t action) noexcept {
  if (action == HOLD) return std::tuple{2, Picture{.source = 0}};
  const Picture picture = candidates[action].picture;
  return std::tuple{(picture.IsBase() ? 0 : 1), picture};
}

inline bool CanKeepVisible(const Input& input, Picture visible, Picture base) noexcept {
  if (visible == input.last && !input.last_can_be_kept) return false;
  if (!visible.IsBase()) return visible.source == base.source;
  // A simulated delivery has already admitted all sources in this search.
  return visible.source < base.source
         && (visible != input.last || input.next_base_was_pending == base.source);
}

inline bool PhaseCostLess(const PhaseError& a, const PhaseError& b) noexcept {
  return std::tie(a.peak, a.area) < std::tie(b.peak, b.area);
}

struct HoldPolicy {
  HoldKind kind = HoldKind::NONE;
  ReadyMask payoff = 0;
};

struct ScheduleCosts {
  static constexpr size_t INITIAL = MAX_CANDIDATES;
  static constexpr size_t PICTURE_COUNT = MAX_CANDIDATES + 1;

  const Input& input;
  std::array<Picture, PICTURE_COUNT> pictures{};
  std::array<Eligible, PICTURE_COUNT> eligible{};
  std::array<SlotTime, MAX_SLOTS> slots{};
  std::array<std::array<PhaseError, PICTURE_COUNT>, MAX_SLOTS> errors{};
  Rational tick;

  explicit ScheduleCosts(const Input& input) : input(input) {
    const size_t slot_count = input.opportunities.size();
    std::array<Rational, MAX_SLOTS> widths{};
    for (size_t slot = 0; slot < slot_count; ++slot) {
      slots[slot] = ScoringTime(input.opportunities[slot]);
      if (slots[slot].width <= 0) return;
      widths[slot] = slots[slot].width;
    }
    std::sort(widths.begin(), widths.begin() + slot_count);
    tick = (widths[(slot_count - 1) / 2] + widths[slot_count / 2]) / 2;

    const auto candidates = input.candidates;
    for (size_t index = 0; index < candidates.size(); ++index) {
      pictures[index] = candidates[index].picture;
      eligible[index] = NextPair(candidates, pictures[index]);
    }
    pictures[INITIAL] = input.last;
    eligible[INITIAL] = NextPair(candidates, input.last);

    const auto& final = slots[slot_count - 1];
    const ReferenceClock reference(input.reference, slots.front().time, final.time + final.width);
    for (size_t slot = 0; slot < slot_count; ++slot) {
      const auto& opportunity = slots[slot];
      const auto held = exact::HeldReference(reference.View(), input.last.source, input.multiplier,
                                             opportunity.time, opportunity.width);
      for (size_t index = 0; index < candidates.size(); ++index) {
        errors[slot][index] = CompareHeld(held, pictures[index], input.multiplier);
      }
      errors[slot][INITIAL] = CompareHeld(held, input.last, input.multiplier);
    }
  }

  ReadyMask Options(size_t slot, size_t last, ReadyMask ready) const noexcept {
    return (input.opportunities[slot].capacity ? ready & eligible[last].pair : 0);
  }

  struct Transition {
    uint8_t action;
    size_t after;
    ReadyMask promise;
    HoldKind hold_kind = HoldKind::NONE;
  };

  template <typename EachWorld>
  HoldPolicy Hold(size_t slot, size_t last, ReadyMask options, const EachWorld& each_world) const {
    const auto& visible = eligible[last];
    if (visible.base == HOLD || (options & Bit(visible.base)) == 0) return {HoldKind::NO_BASE};
    if (CanKeepVisible(input, pictures[last], pictures[visible.base])) return {HoldKind::KEEP_VISIBLE};

    const auto& current = slots[slot];
    const auto& stay = errors[slot][last];
    ReadyMask useful_now = 0;
    for (ReadyMask phases = options & ~Bit(visible.base); phases != 0; phases &= phases - 1) {
      const auto phase = static_cast<size_t>(std::countr_zero(phases));
      if (!PhaseCostLess(stay, errors[slot][phase])) {
        useful_now |= Bit(phase);
      }
    }
    const ReadyMask potential = visible.pair & ~Bit(visible.base) & ~useful_now;
    if (potential == 0) return {};

    const size_t slot_count = input.opportunities.size();
    std::array<ReadyMask, MAX_SLOTS> forecast{};
    each_world([&](const auto& ready, double) {
      for (size_t future = slot + 1; future < slot_count; ++future) {
        forecast[future] |= ready[future] & potential;
      }
    });
    std::array<ReadyMask, MAX_SLOTS> useful_later{};
    std::array<std::array<double, MAX_CANDIDATES>, MAX_SLOTS> estimates{};
    ReadyMask useful_anywhere = 0;
    for (size_t future = slot + 1; future < slot_count; ++future) {
      if (forecast[future] == 0 || !input.opportunities[future].capacity) continue;
      const auto& next = slots[future];
      const auto extra_time = std::max(Rational{}, next.time - current.time - current.width);
      const double extra = (extra_time / tick).ToDouble();
      const double scale = (next.width / tick).ToDouble();
      const auto& old_area = errors[future][last].area;
      const double old_rms = std::sqrt((old_area / next.width).ToDouble());
      for (ReadyMask phases = forecast[future]; phases != 0; phases &= phases - 1) {
        const auto phase = static_cast<size_t>(std::countr_zero(phases));
        const auto& new_area = errors[future][phase].area;
        if (new_area >= old_area) continue;
        const double new_rms = std::sqrt((new_area / next.width).ToDouble());
        const double advance = ((old_area - new_area) / next.width).ToDouble() / (old_rms + new_rms);
        if (advance > 1e-12) {
          estimates[future][phase] = advance * scale - extra;
          useful_later[future] |= Bit(phase);
        }
      }
      useful_anywhere |= useful_later[future];
    }
    if (useful_anywhere == 0) return {};

    ReadyMask payoff = 0;
    const double no_payoff = -(current.width / tick).ToDouble();
    double gain = 0.;
    double correction = 0.;
    double mass = 0.;
    each_world([&](const auto& ready, double probability) {
      double value = no_payoff;
      for (size_t future = slot + 1; future < slot_count; ++future) {
        const ReadyMask reachable = ready[future] & useful_later[future];
        payoff |= reachable;
        for (ReadyMask phases = reachable; phases != 0; phases &= phases - 1) {
          const auto phase = static_cast<size_t>(std::countr_zero(phases));
          value = std::max(value, estimates[future][phase]);
        }
      }
      const double add = probability * value - correction;
      const double total = gain + add;
      correction = (total - gain) - add;
      gain = total;
      mass += probability;
    });
    // Only the square-root forecast uses floating point. The eventual
    // witness and the score comparisons use the exact held-picture areas.
    if (payoff != 0 && gain >= -1e-12 * mass) return {HoldKind::WAIT_FOR_NEW_PHASE, payoff};
    return {};
  }

  template <typename EachTransition>
  void Transitions(size_t slot, size_t last, ReadyMask promise, ReadyMask options,
                   HoldPolicy hold, const EachTransition& visit) const {
    if (hold.kind == HoldKind::WAIT_FOR_NEW_PHASE) {
      const ReadyMask owed = (promise == 0 ? hold.payoff : promise & hold.payoff);
      if (owed != 0) {
        visit(Transition{.action = HOLD, .after = last, .promise = owed, .hold_kind = hold.kind});
      }
    } else if (hold.kind != HoldKind::NONE) {
      visit(Transition{.action = HOLD, .after = last, .promise = promise, .hold_kind = hold.kind});
    }
    for (; options != 0; options &= options - 1) {
      const auto action = static_cast<uint8_t>(std::countr_zero(options));
      if (promise != 0 && pictures[action].IsBase()) continue;
      const bool pays = ((promise & Bit(action)) != 0 && errors[slot][action].area < errors[slot][last].area);
      visit(Transition{.action = action, .after = action, .promise = (pays ? 0 : promise)});
    }
  }
};

using Readiness = decltype(World::ready);

struct ScenarioCosts {
  Readiness ready;
  Rational probability;
  double estimated_probability = 1.;
  std::array<std::array<BaseDebt, ScheduleCosts::PICTURE_COUNT>, MAX_SLOTS> debt{};

  ScenarioCosts(const ScheduleCosts& schedule, const ShadowQueue& shadow_seed,
                const Readiness& ready, const Rational& probability) : ready(ready), probability(probability) {
    const auto& input = schedule.input;
    auto shadow = shadow_seed;
    for (size_t slot = 0; slot < input.opportunities.size(); ++slot) {
      const auto& opportunity = schedule.slots[slot];
      const ReadyMask observed = ready[slot];
      shadow.Advance(input.opportunities[slot].capacity, opportunity.time, observed);
      const ReadyMask recorded = observed & shadow.recorded;
      const BaseDebt current = shadow.Debt(recorded, opportunity, schedule.tick);
      debt[slot][ScheduleCosts::INITIAL] = current;
      for (size_t index = 0; index < input.candidates.size(); ++index) {
        const ReadyMask pending = recorded & schedule.eligible[index].newer;
        debt[slot][index] = (pending == recorded ? current : shadow.Debt(pending, opportunity, schedule.tick));
      }
    }
  }
};

using Energy = std::array<Rational, 3>;

struct StepCost {
  Rational peak;
  Energy energy;
};

inline StepCost ScoreStep(const ScheduleCosts& schedule, const ScenarioCosts& scenario, size_t slot,
                          const ScheduleCosts::Transition& transition) {
  const auto& phase = schedule.errors[slot][transition.after];
  const auto& debt = scenario.debt[slot][transition.after];
  const bool base = (transition.action != HOLD && schedule.pictures[transition.action].IsBase());
  return {
      .peak = std::max(phase.peak, debt.peak),
      .energy = {phase.area + debt.energy, debt.energy,
                 (base ? schedule.slots[slot].time - schedule.slots.front().time : Rational{})},
  };
}

}  // namespace internal

// Beyond the current slot, supply only opportunities with known timing.
// If supplied, confirmed_slots is indexed from the current slot and only
// narrows eligibility of real ready pixels. End the table at its last mask.
// continuation receives the bounded branch only when the decision spends this
// opportunity on a new phase. Its slot count includes the current slot.
inline ReadyDecision ChooseReadyDecision(const Input& input, ReadyMask ready, Branch* continuation = nullptr,
                                         bool allow_hold = true, std::span<const ReadyMask> confirmed_slots = {}) noexcept {
  using namespace internal;
  if (input.candidates.size() > MAX_CANDIDATES || input.opportunities.empty()) return {};
  const auto& slot = input.opportunities.front();
  ReadyDecision best{.slot_count = 1};
  if (!slot.capacity) return best;
  const auto eligible = NextPair(input.candidates, input.last);
  const ReadyMask observed_ready = ready & eligible.newer;
  const ReadyMask root_ready = (confirmed_slots.empty() ? observed_ready : observed_ready & confirmed_slots.front());
  const ReadyMask options = root_ready & eligible.pair;
  if (options == 0) return best;
  const ReadyMask base = Bit(eligible.base);
  const bool base_here = ((options & base) != 0);
  if (base_here || !allow_hold) {
    best.action = (base_here ? eligible.base : static_cast<uint8_t>(std::countr_zero(options)));
    best.hold_kind = HoldKind::NONE;
  }

  try {
    const auto time = ScoringTime(slot);
    if (time.width <= 0) return {};
    const bool keep_visible = base_here && CanKeepVisible(input, input.last, input.candidates[eligible.base].picture);
    if (std::has_single_bit(options) && (!allow_hold || (base_here && !keep_visible))) return best;

    const ReferenceClock reference(input.reference, time.time, time.time + time.width);
    const auto held = exact::HeldReference(reference.View(), input.last.source, input.multiplier, time.time, time.width);
    const auto kept = CompareHeld(held, input.last, input.multiplier);
    const ShadowQueue shadow_seed(input.candidates, eligible.newer);
    auto shadow = shadow_seed;
    shadow.Advance(slot.capacity, time.time, root_ready);
    using Rank = std::tuple<Rational, Rational, Rational, decltype(ActionPriority(input.candidates, HOLD))>;
    std::optional<Rank> best_cost;
    const auto compare = [&](uint8_t action, Picture picture, const PhaseError& phase, HoldKind kind) {
      ReadyMask pending = root_ready & shadow.recorded;
      for (ReadyMask rest = pending; rest != 0; rest &= rest - 1) {
        const auto index = static_cast<size_t>(std::countr_zero(rest));
        if (input.candidates[index].picture <= picture) {
          pending &= ~Bit(index);
        }
      }
      const auto debt = shadow.Debt(pending, time, time.width);
      auto cost = Rank{std::max(phase.peak, debt.peak), phase.area + debt.energy, debt.energy,
                       ActionPriority(input.candidates, action)};
      if (!best_cost || cost < *best_cost) {
        best_cost = std::move(cost);
        best.action = action;
        best.hold_kind = kind;
      }
    };
    if (allow_hold && (!base_here || keep_visible)) {
      compare(HOLD, input.last, kept, (keep_visible ? HoldKind::KEEP_VISIBLE : HoldKind::NO_BASE));
    }
    bool all_early = allow_hold && base_here && options != base;
    for (ReadyMask rest = options; rest != 0; rest &= rest - 1) {
      const auto action = static_cast<uint8_t>(std::countr_zero(rest));
      const Picture picture = input.candidates[action].picture;
      const auto phase = CompareHeld(held, picture, input.multiplier);
      all_early = all_early && PhaseCostLess(kept, phase);
      compare(action, picture, phase, HoldKind::NONE);
    }
    if (!all_early) return best;

    constexpr size_t MAX_READY_SLOTS = 4;
    size_t slot_count = std::min(input.opportunities.size(), MAX_READY_SLOTS);
    if (!confirmed_slots.empty()) {
      slot_count = std::min(slot_count, confirmed_slots.size());
    }
    if (slot_count < 2) return best;
    const auto opportunities = input.opportunities.first(slot_count);

    // A single ready snapshot and at most four slots keep the exceptional
    // comparison bounded while reusing the same hold and payoff rules.
    Input nearby = input;
    nearby.opportunities = opportunities;
    const ScheduleCosts schedule(nearby);
    if (schedule.tick <= 0) return best;
    Readiness observed{};
    for (size_t index = 0; index < slot_count; ++index) {
      observed[index] = (confirmed_slots.empty() ? observed_ready : observed_ready & confirmed_slots[index]);
    }
    const ScenarioCosts scenario(schedule, shadow_seed, observed, 1);
    Branch current{.ready = observed};
    Branch chosen;
    std::optional<std::tuple<Rational, Energy>> chosen_cost;
    std::array<Energy, MAX_READY_SLOTS> slot_energy{};
    const auto search = [&](const auto& self, size_t index, size_t last, ReadyMask promise, const Rational& peak) -> void {
      if (chosen_cost && peak > std::get<0>(*chosen_cost)) return;
      if (index == opportunities.size()) {
        if (promise != 0) return;
        const auto& debt = scenario.debt[index - 1][last];
        Energy energy{debt.energy, debt.energy, 0};
        for (size_t step = index; step != 0; --step) {
          for (size_t term = 0; term < energy.size(); ++term) {
            energy[term] = energy[term] + slot_energy[step - 1][term];
          }
        }
        auto cost = std::tuple{std::max(peak, debt.peak), std::move(energy)};
        const bool earlier_action = (chosen_cost && cost == *chosen_cost && std::lexicographical_compare(
            current.actions.begin(), current.actions.begin() + index, chosen.actions.begin(),
            chosen.actions.begin() + index, [&](uint8_t a, uint8_t b) {
              return ActionPriority(input.candidates, a) < ActionPriority(input.candidates, b);
            }));
        if (!chosen_cost || cost < *chosen_cost || earlier_action) {
          chosen_cost = std::move(cost);
          chosen = current;
        }
        return;
      }
      const ReadyMask available = schedule.Options(index, last, observed[index]);
      const auto hold = schedule.Hold(index, last, available, [&](const auto& visit) { visit(observed, 1.); });
      schedule.Transitions(index, last, promise, available, hold, [&](const ScheduleCosts::Transition& transition) {
        auto cost = ScoreStep(schedule, scenario, index, transition);
        slot_energy[index] = std::move(cost.energy);
        current.actions[index] = transition.action;
        current.hold_kinds[index] = transition.hold_kind;
        self(self, index + 1, transition.after, transition.promise, std::max(peak, cost.peak));
      });
    };
    search(search, 0, ScheduleCosts::INITIAL, 0, 0);
    if (!chosen_cost) return best;
    if (continuation != nullptr && chosen.hold_kinds.front() == HoldKind::WAIT_FOR_NEW_PHASE) {
      std::fill(chosen.actions.begin() + opportunities.size(), chosen.actions.end(), HOLD);
      *continuation = chosen;
    }
    return {.action = chosen.actions.front(), .hold_kind = chosen.hold_kinds.front(), .slot_count = opportunities.size()};
  } catch (const std::bad_alloc&) {
    return best;
  } catch (const std::invalid_argument&) {
    return best;
  }
}

inline uint8_t ChooseReady(const Input& input, ReadyMask ready) noexcept {
  return ChooseReadyDecision(input, ready).action;
}

inline Plan Solve(const Input& input, std::span<const World> worlds) {
  using namespace internal;
  const size_t slot_count = input.opportunities.size();
  if (input.candidates.size() > MAX_CANDIDATES || slot_count == 0 || slot_count > MAX_SLOTS) return {};
  const ScheduleCosts schedule(input);
  if (schedule.tick <= 0) return {};
  constexpr size_t INITIAL = ScheduleCosts::INITIAL;

  const auto& initial = schedule.eligible[INITIAL];
  const ShadowQueue shadow_seed(input.candidates, initial.newer);
  std::vector<ScenarioCosts> unique;
  unique.reserve(worlds.size());
  std::map<Readiness, size_t> signatures;
  for (const World& world : worlds) {
    if (!world.exact_probability && !(world.probability > 0. && std::isfinite(world.probability))) continue;
    const auto probability = ScoringTime(world.exact_probability, world.probability);
    if (probability <= 0) continue;
    Readiness observed{};
    for (size_t slot = 0; slot < slot_count; ++slot) {
      observed[slot] = world.ready[slot] & initial.newer;
    }
    const auto [entry, inserted] = signatures.try_emplace(observed, unique.size());
    if (inserted) {
      unique.emplace_back(schedule, shadow_seed, observed, probability);
    } else {
      auto& mass = unique[entry->second].probability;
      mass = mass + probability;
    }
  }
  if (unique.empty()) return {};
  for (auto& world : unique) {
    world.estimated_probability = world.probability.ToDouble();
  }

  using Group = std::vector<size_t>;
  struct Choice {
    Energy energy{};
    size_t index = 0;
  };
  struct Node {
    struct Action {
      Node* tail;
      StepCost cost;
      uint8_t action;
      HoldKind hold_kind;
    };
    struct Observation {
      Node* ordinary;
      Node* promised;
      ReadyMask ready;
      Rational mass;
    };
    std::optional<Rational> limit;
    Rational terminal_energy;
    std::vector<Action> actions;
    std::vector<Observation> observations;
    ReadyMask observable = 0;
    std::optional<Choice> best;
  };

  std::map<Group, size_t> groups;
  std::map<std::tuple<size_t, size_t, size_t, ReadyMask>, Node> states;
  std::map<std::tuple<size_t, size_t, size_t>, HoldPolicy> holds;
  Group all;
  all.reserve(unique.size());
  for (size_t world = 0; world < unique.size(); ++world) {
    all.push_back(world);
  }

  // At an observation split, constrain one path to pay the promise and
  // permit the other paths to continue with their ordinary legal actions.
  const auto limit = [&](const auto& self, size_t slot, const Group& members, size_t last, ReadyMask promise) -> Node* {
    const auto group = groups.try_emplace(members, groups.size()).first;
    const auto [entry, inserted] = states.try_emplace(std::tuple{slot, group->second, last, promise});
    auto* node = &entry->second;
    if (!inserted) return node;
    const auto& representative = unique[members.front()];
    if (slot == slot_count) {
      if (promise == 0) {
        const auto& debt = representative.debt[slot - 1][last];
        node->limit = debt.peak;
        node->terminal_energy = debt.energy;
      }
      return node;
    }

    const ReadyMask observable = schedule.eligible[last].newer;
    const ReadyMask observed = representative.ready[slot] & observable;
    const bool split = std::any_of(members.begin() + 1, members.end(), [&](size_t index) {
      return (unique[index].ready[slot] & observable) != observed;
    });
    if (split) {
      struct ObservationGroup {
        ReadyMask ready;
        Group members;
        Rational mass;
      };
      std::vector<ObservationGroup> observations;
      Rational total_mass;
      for (const size_t index : members) {
        const auto& world = unique[index];
        const ReadyMask ready = world.ready[slot] & observable;
        auto found = std::find_if(observations.begin(), observations.end(),
                                 [ready](const auto& observation) { return observation.ready == ready; });
        if (found == observations.end()) {
          found = observations.insert(observations.end(), {.ready = ready, .members = {}, .mass = {}});
        }
        found->members.push_back(index);
        found->mass = found->mass + world.probability;
        total_mass = total_mass + world.probability;
      }
      node->observable = observable;
      Rational ordinary_limit;
      std::optional<Rational> promised_limit;
      for (const auto& branch : observations) {
        auto* ordinary = self(self, slot, branch.members, last, 0);
        auto* promised = (promise != 0 ? self(self, slot, branch.members, last, promise) : ordinary);
        node->observations.push_back({
            .ordinary = ordinary, .promised = promised, .ready = branch.ready, .mass = branch.mass / total_mass});
        const auto& branch_limit = *ordinary->limit;
        ordinary_limit = std::max(ordinary_limit, branch_limit);
        if (promised->limit && (!promised_limit || *promised->limit < *promised_limit)) {
          promised_limit = promised->limit;
        }
      }
      if (promised_limit) {
        node->limit = std::max(ordinary_limit, *promised_limit);
      }
      return node;
    }

    const ReadyMask options = schedule.Options(slot, last, observed);
    auto [hold, new_hold] = holds.try_emplace(std::tuple{slot, group->second, last});
    if (new_hold) {
      hold->second = schedule.Hold(slot, last, options, [&](const auto& visit) {
        for (const size_t index : members) {
          const auto& world = unique[index];
          visit(world.ready, world.estimated_probability);
        }
      });
    }
    schedule.Transitions(slot, last, promise, options, hold->second, [&](const ScheduleCosts::Transition& step) {
      auto* tail = self(self, slot + 1, members, step.after, step.promise);
      if (!tail->limit) return;
      auto cost = ScoreStep(schedule, representative, slot, step);
      const auto& maximum = std::max(cost.peak, *tail->limit);
      if (!node->limit || maximum < *node->limit) {
        node->limit = maximum;
      }
      node->actions.push_back({.tail = tail, .cost = std::move(cost), .action = step.action, .hold_kind = step.hold_kind});
    });
    return node;
  };
  auto* root = limit(limit, 0, all, INITIAL, 0);
  if (!root->limit) return {};
  const auto& cutoff = *root->limit;

  // Once the worst error is fixed, optimize exact expected area, then
  // base debt and real B delivery time, under the same shared bound.
  const auto best = [&](const auto& self, Node* node) -> const Choice* {
    if (!node->limit || *node->limit > cutoff) return nullptr;
    if (node->best) return &*node->best;
    if (!node->observations.empty()) {
      Choice ordinary{.index = node->observations.size()};
      for (const auto& observation : node->observations) {
        const auto& child = *self(self, observation.ordinary);
        for (size_t term = 0; term < ordinary.energy.size(); ++term) {
          ordinary.energy[term] = ordinary.energy[term] + observation.mass * child.energy[term];
        }
      }
      if (node->observations.front().ordinary == node->observations.front().promised) {
        return &node->best.emplace(std::move(ordinary));
      }
      for (size_t witness = 0; witness < node->observations.size(); ++witness) {
        const auto& observation = node->observations[witness];
        const auto* promised = self(self, observation.promised);
        if (promised == nullptr) continue;
        const auto& ordinary_child = *observation.ordinary->best;
        Choice candidate{.energy = ordinary.energy, .index = witness};
        for (size_t term = 0; term < candidate.energy.size(); ++term) {
          const auto difference = promised->energy[term] - ordinary_child.energy[term];
          candidate.energy[term] = candidate.energy[term] + observation.mass * difference;
        }
        if (!node->best || candidate.energy < node->best->energy) {
          node->best = std::move(candidate);
        }
      }
      return &*node->best;
    }
    if (node->actions.empty()) {
      return &node->best.emplace(Choice{.energy = {node->terminal_energy, node->terminal_energy, 0}});
    }
    for (size_t index = 0; index < node->actions.size(); ++index) {
      const auto& edge = node->actions[index];
      if (edge.cost.peak > cutoff) continue;
      const auto* child = self(self, edge.tail);
      if (child == nullptr) continue;
      Choice candidate{.energy = child->energy, .index = index};
      for (size_t term = 0; term < candidate.energy.size(); ++term) {
        candidate.energy[term] = candidate.energy[term] + edge.cost.energy[term];
      }
      if (!node->best || candidate.energy < node->best->energy
          || (candidate.energy == node->best->energy
              && ActionPriority(input.candidates, edge.action)
                     < ActionPriority(input.candidates, node->actions[node->best->index].action))) {
        node->best = std::move(candidate);
      }
    }
    return &*node->best;
  };
  best(best, root);

  Plan plan;
  plan.branches.reserve(unique.size());
  for (const auto& world : unique) {
    Branch branch{.ready = world.ready};
    branch.actions.fill(HOLD);
    auto* node = root;
    for (size_t slot = 0; slot < slot_count; ++slot) {
      while (!node->observations.empty()) {
        const ReadyMask observed = branch.ready[slot] & node->observable;
        size_t index = 0;
        while (node->observations[index].ready != observed) {
          ++index;
        }
        const auto& observation = node->observations[index];
        node = (index == node->best->index ? observation.promised : observation.ordinary);
      }
      const auto& edge = node->actions[node->best->index];
      branch.actions[slot] = edge.action;
      branch.hold_kinds[slot] = edge.hold_kind;
      node = edge.tail;
    }
    plan.branches.push_back(branch);
  }
  plan.first = plan.branches.front().actions.front();
  for (const auto& branch : plan.branches) {
    if (branch.actions.front() != plan.first) {
      // Slot-zero alternatives must be matched against the real observation.
      plan.first = HOLD;
      break;
    }
  }
  return plan;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing
