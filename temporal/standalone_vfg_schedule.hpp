/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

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
};

struct SourceKnot {
  double time;
  uint64_t source;
};

struct Opportunity {
  double time;
  double width;
  bool capacity = true;
};

// Bit i refers to candidates[i]. Slot zero is the current observation.
struct World {
  std::array<ReadyMask, MAX_SLOTS> ready{};
  double probability = 1;
};

struct Input {
  uint32_t multiplier;
  Picture last;
  std::span<const Candidate> candidates;
  // A local clock in milliseconds, ordered by (time, source). Keep the
  // latest knot at or before the window and the already admitted knots after it.
  std::span<const SourceKnot> reference;
  std::span<const Opportunity> opportunities;
};

struct Branch {
  std::array<ReadyMask, MAX_SLOTS> ready{};
  std::array<uint8_t, MAX_SLOTS> actions{};
};

struct Plan {
  std::vector<Branch> branches;
  // Shared slot-zero action. For differing initial observations, use the
  // matching branch instead.
  uint8_t first = HOLD;
};

namespace internal {

inline constexpr double INFINITY_COST = std::numeric_limits<double>::infinity();
inline constexpr double TIME_EPSILON = 1e-8;

inline constexpr ReadyMask Bit(size_t index) { return ReadyMask{1} << index; }

inline double PhaseCoordinate(Picture picture, uint64_t origin, uint32_t multiplier) noexcept {
  const double sources = (picture.source >= origin ? static_cast<double>(picture.source - origin)
                                                   : -static_cast<double>(origin - picture.source));
  const double phase = (picture.IsBase() ? 0. : static_cast<double>(picture.phase) - multiplier);
  return sources * multiplier + phase;
}

struct PhaseError {
  double peak;
  double area;
};

struct PhaseMoments {
  double width;
  uint64_t source_origin;
  double cell_origin = 0.;
  double low = INFINITY_COST;
  double high = -INFINITY_COST;
  double first = 0.;
  double second = 0.;

  PhaseError Compare(Picture picture, uint32_t multiplier) const noexcept {
    const double phase = PhaseCoordinate(picture, source_origin, multiplier) - cell_origin;
    return {
        .peak = std::max(std::abs(low - phase), std::abs(high - phase)),
        .area = std::max(0., width * phase * phase - 2. * phase * first + second),
    };
  }
};

inline PhaseMoments HeldReference(const Input& input, const Opportunity& slot) noexcept {
  const auto reference = input.reference;
  auto next = std::upper_bound(reference.begin(), reference.end(), slot.time + TIME_EPSILON,
                               [](double time, const SourceKnot& knot) { return time < knot.time; });
  const uint64_t source_origin = (reference.empty()           ? input.last.source
                                  : next == reference.begin() ? next->source
                                                              : (next - 1)->source);
  PhaseMoments result{.width = slot.width, .source_origin = source_origin};
  const auto coordinate = [&](const SourceKnot& knot) {
    return PhaseCoordinate({.source = knot.source}, source_origin, input.multiplier);
  };
  const auto square_sum = [](double n) { return n * (n + 1.) * (2. * n + 1.) / 6.; };
  // Work in slot-local time and phase coordinates. Complete cells contribute
  // arithmetic sums, irrespective of the absolute source number or phase span.
  for (double offset = 0.; offset < slot.width;) {
    double end = slot.width;
    double start_phase = 0.;
    double end_phase = 0.;
    if (!reference.empty()) {
      if (next != reference.end()) {
        const double boundary = next->time - slot.time;
        if (next != reference.begin() && boundary <= offset + TIME_EPSILON) {
          ++next;
          continue;
        }
        end = std::min(end, boundary);
      }
      if (next == reference.begin()) {
        start_phase = end_phase = coordinate(*next);
      } else {
        const auto& previous = *(next - 1);
        start_phase = end_phase = coordinate(previous);
        if (next != reference.end() && next->source >= previous.source && next->time > previous.time) {
          const double from_knot = slot.time - previous.time;
          const double slope = (coordinate(*next) - start_phase) / (next->time - previous.time);
          end_phase += slope * (from_knot + end);
          start_phase += slope * (from_knot + offset);
        }
      }
    }
    const double duration = end - offset;
    if (duration > 0.) {
      const double first_cell = std::floor(start_phase + TIME_EPSILON);
      const double last_cell = std::max(first_cell, std::ceil(end_phase - TIME_EPSILON) - 1.);
      if (offset == 0.) {
        result.cell_origin = first_cell;
      }
      const double low = first_cell - result.cell_origin;
      const double high = last_cell - result.cell_origin;
      result.low = std::min(result.low, low);
      result.high = std::max(result.high, high);
      if (first_cell == last_cell || end_phase <= start_phase) {
        result.first += duration * low;
        result.second += duration * low * low;
      } else {
        const double period = duration / (end_phase - start_phase);
        const double front = std::max(0., (first_cell + 1. - start_phase) * period);
        const double tail = std::max(0., (end_phase - last_cell) * period);
        result.first += low * front + high * tail;
        result.second += low * low * front + high * high * tail;
        if (const double count = high - low - 1.; count > 0.) {
          result.first += (low + high) * count * period / 2.;
          result.second += (square_sum(high - 1.) - square_sum(low)) * period;
        }
      }
      offset = end;
    }
    if (next != reference.end()) {
      ++next;
    }
  }
  return result;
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
  double peak = 0.;
  double energy = 0.;
};

struct ShadowQueue {
  ReadyMask unserved = 0;
  ReadyMask recorded = 0;
  std::array<double, MAX_CANDIDATES> bounds{};

  ShadowQueue(std::span<const Candidate> candidates, ReadyMask active) noexcept {
    for (; active != 0; active &= active - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(active));
      const auto& candidate = candidates[index];
      if (!candidate.picture.IsBase()) continue;
      if (candidate.first_base_opportunity) {
        bounds[index] = std::max(*candidate.first_base_opportunity, candidate.nominal);
        recorded |= Bit(index);
      } else {
        unserved |= Bit(index);
      }
    }
  }

  void Advance(std::span<const Candidate> candidates, const Opportunity& slot, ReadyMask ready) noexcept {
    if (!slot.capacity || unserved == 0) return;
    auto head = static_cast<size_t>(std::countr_zero(unserved));
    for (ReadyMask rest = unserved & (unserved - 1); rest != 0; rest &= rest - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(rest));
      if (candidates[index].picture < candidates[head].picture) {
        head = index;
      }
    }
    if ((ready & Bit(head)) == 0) return;
    bounds[head] = std::max(slot.time, candidates[head].nominal);
    recorded |= Bit(head);
    unserved &= ~Bit(head);
  }

  BaseDebt Debt(ReadyMask pending, const Opportunity& slot, double tick) const noexcept {
    BaseDebt result;
    for (pending &= recorded; pending != 0; pending &= pending - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(pending));
      const double age = std::max(0., (slot.time - bounds[index] + slot.width) / tick);
      result.peak = std::max(result.peak, age);
      result.energy += age * age;
    }
    result.energy *= slot.width;
    return result;
  }
};

inline auto ActionPriority(std::span<const Candidate> candidates, uint8_t action) noexcept {
  if (action == HOLD) return std::tuple{2, Picture{.source = 0}};
  const Picture picture = candidates[action].picture;
  return std::tuple{(picture.IsBase() ? 0 : 1), picture};
}

}  // namespace internal

inline uint8_t ChooseReady(const Input& input, ReadyMask ready) noexcept {
  if (input.candidates.size() > MAX_CANDIDATES || input.opportunities.empty()) return HOLD;
  const auto& slot = input.opportunities.front();
  if (!slot.capacity || !(slot.width > 0.)) return HOLD;
  const auto eligible = internal::NextPair(input.candidates, input.last);
  ReadyMask options = ready & eligible.pair;
  if (options == 0) return HOLD;

  const auto reference = internal::HeldReference(input, slot);
  internal::ShadowQueue shadow(input.candidates, eligible.newer);
  shadow.Advance(input.candidates, slot, ready);
  auto best_cost = std::tuple{internal::INFINITY_COST, 0., 0., internal::ActionPriority(input.candidates, HOLD)};
  uint8_t best = HOLD;
  const auto compare = [&](uint8_t action, Picture picture) {
    const auto phase = reference.Compare(picture, input.multiplier);
    ReadyMask pending = ready & shadow.recorded;
    for (ReadyMask rest = pending; rest != 0; rest &= rest - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(rest));
      if (input.candidates[index].picture <= picture) {
        pending &= ~internal::Bit(index);
      }
    }
    const auto debt = shadow.Debt(pending, slot, slot.width);
    const double debt_energy = debt.energy / slot.width;
    const auto cost = std::tuple{
        std::max(phase.peak, debt.peak), phase.area / slot.width + debt_energy, debt_energy,
        internal::ActionPriority(input.candidates, action)};
    if (cost < best_cost) {
      best_cost = cost;
      best = action;
    }
  };
  if ((options & internal::Bit(eligible.base)) == 0) {
    compare(HOLD, input.last);
  }
  for (; options != 0; options &= options - 1) {
    const auto action = static_cast<uint8_t>(std::countr_zero(options));
    compare(action, input.candidates[action].picture);
  }
  return best;
}

inline Plan Solve(const Input& input, std::span<const World> worlds) {
  using namespace internal;
  const size_t slot_count = input.opportunities.size();
  const size_t candidate_count = input.candidates.size();
  if (candidate_count > MAX_CANDIDATES || slot_count == 0 || slot_count > MAX_SLOTS) return {};

  constexpr size_t INITIAL_PICTURE = MAX_CANDIDATES;
  constexpr size_t PICTURE_COUNT = MAX_CANDIDATES + 1;
  std::array<Picture, PICTURE_COUNT> pictures{};
  std::array<Eligible, PICTURE_COUNT> eligible{};
  for (size_t index = 0; index < candidate_count; ++index) {
    pictures[index] = input.candidates[index].picture;
    eligible[index] = NextPair(input.candidates, pictures[index]);
  }
  pictures[INITIAL_PICTURE] = input.last;
  eligible[INITIAL_PICTURE] = NextPair(input.candidates, input.last);

  std::array<double, MAX_SLOTS> widths{};
  std::array<std::array<PhaseError, PICTURE_COUNT>, MAX_SLOTS> errors{};
  for (size_t slot = 0; slot < slot_count; ++slot) {
    const auto& opportunity = input.opportunities[slot];
    if (!(opportunity.width > 0.)) return {};
    widths[slot] = opportunity.width;
    const auto reference = HeldReference(input, opportunity);
    for (size_t index = 0; index < candidate_count; ++index) {
      errors[slot][index] = reference.Compare(pictures[index], input.multiplier);
    }
    errors[slot][INITIAL_PICTURE] = reference.Compare(input.last, input.multiplier);
  }
  std::sort(widths.begin(), widths.begin() + slot_count);
  const double tick = (widths[(slot_count - 1) / 2] + widths[slot_count / 2]) / 2.;

  struct PreparedWorld {
    World world;
    std::array<std::array<BaseDebt, PICTURE_COUNT>, MAX_SLOTS> debt{};
  };
  std::vector<PreparedWorld> unique;
  std::map<std::array<ReadyMask, MAX_SLOTS>, size_t> signatures;
  for (const World& world : worlds) {
    if (!(world.probability > 0.)) continue;
    World observed{.probability = world.probability};
    for (size_t slot = 0; slot < slot_count; ++slot) {
      observed.ready[slot] = world.ready[slot] & eligible[INITIAL_PICTURE].newer;
    }
    const auto [found, inserted] = signatures.try_emplace(observed.ready, unique.size());
    if (!inserted) {
      unique[found->second].world.probability += observed.probability;
      continue;
    }
    auto& prepared = unique.emplace_back(PreparedWorld{.world = observed});
    ShadowQueue shadow(input.candidates, eligible[INITIAL_PICTURE].newer);
    for (size_t slot = 0; slot < slot_count; ++slot) {
      const auto& opportunity = input.opportunities[slot];
      const ReadyMask ready = observed.ready[slot];
      shadow.Advance(input.candidates, opportunity, ready);
      for (size_t index = 0; index < candidate_count; ++index) {
        prepared.debt[slot][index] = shadow.Debt(ready & eligible[index].newer, opportunity, tick);
      }
      prepared.debt[slot][INITIAL_PICTURE] = shadow.Debt(ready, opportunity, tick);
    }
  }
  if (unique.empty()) return {};

  using Group = std::vector<size_t>;
  struct Limits {
    double ordinary = INFINITY_COST;
    double gain = INFINITY_COST;
  };
  using Energy = std::array<double, 3>;
  struct Choice {
    Energy cost{INFINITY_COST, 0., 0.};
    size_t index = 0;
  };
  struct Choices {
    Choice ordinary;
    Choice gain;
  };
  struct Node {
    struct Edge {
      Node* tail;
      uint8_t action;
      bool requires_gain;
      double peak;
      Energy energy;
    };
    struct Observation {
      Node* tail;
      ReadyMask ready;
      double mass;
    };
    Limits limits;
    std::vector<Edge> actions;
    std::vector<Observation> split;
    ReadyMask observable = 0;
    double terminal_energy = 0.;
    std::optional<Choices> best;
  };
  std::map<Group, size_t> groups;
  std::map<std::tuple<size_t, size_t, size_t>, Node> states;
  Group all;
  for (size_t world = 0; world < unique.size(); ++world) {
    all.push_back(world);
  }

  // Pass one finds a single minimax limit shared by every conditional branch.
  const auto limit = [&](const auto& self, size_t slot, const Group& members, size_t last) -> Node* {
    const auto group = groups.try_emplace(members, groups.size()).first;
    const auto [entry, inserted] = states.try_emplace(std::tuple{slot, group->second, last});
    auto* node = &entry->second;
    if (!inserted) return node;
    const auto& world = unique[members.front()];
    if (slot == slot_count) {
      const auto debt = world.debt[slot - 1][last];
      node->limits.ordinary = debt.peak;
      node->terminal_energy = debt.energy;
      return node;
    }

    const Eligible visible = eligible[last];
    const ReadyMask observed = world.world.ready[slot] & visible.newer;
    const bool split = std::any_of(members.begin() + 1, members.end(), [&](size_t index) {
      return (unique[index].world.ready[slot] & visible.newer) != observed;
    });
    if (split) {
      std::vector<std::pair<ReadyMask, Group>> observations;
      double scale = 0.;
      for (size_t index : members) {
        const auto& sample = unique[index].world;
        scale += sample.probability;
        const ReadyMask ready = sample.ready[slot] & visible.newer;
        auto found = std::find_if(observations.begin(), observations.end(), [ready](const auto& observation) {
          return observation.first == ready;
        });
        if (found == observations.end()) {
          observations.emplace_back(ready, Group{index});
        } else {
          found->second.push_back(index);
        }
      }
      node->observable = visible.newer;
      node->limits.ordinary = 0.;
      for (const auto& [ready, branch] : observations) {
        auto* tail = self(self, slot, branch, last);
        double mass = 0.;
        for (size_t index : branch) {
          mass += unique[index].world.probability;
        }
        node->split.push_back({.tail = tail, .ready = ready, .mass = mass / scale});
        node->limits.ordinary = std::max(node->limits.ordinary, tail->limits.ordinary);
        node->limits.gain = std::min(node->limits.gain, tail->limits.gain);
      }
      node->limits.gain = std::max(node->limits.ordinary, node->limits.gain);
      return node;
    }

    const auto& opportunity = input.opportunities[slot];
    ReadyMask options = (opportunity.capacity ? observed & visible.pair : 0);
    const bool base_here = visible.base != HOLD && (options & Bit(visible.base)) != 0;
    bool wait_ok = !base_here;
    if (base_here) {
      double gain = 0.;
      for (size_t index : members) {
        const auto& sample = unique[index].world;
        double value = -opportunity.width / tick;
        for (size_t future = slot + 1; future < slot_count; ++future) {
          const auto& next = input.opportunities[future];
          const double extra = std::max(0., (next.time - opportunity.time - opportunity.width) / tick);
          const double old_rms = std::sqrt(errors[future][last].area / next.width);
          ReadyMask ready = sample.ready[future] & visible.pair & ~Bit(visible.base);
          for (; ready != 0; ready &= ready - 1) {
            const auto phase = static_cast<size_t>(std::countr_zero(ready));
            const double advance = old_rms - std::sqrt(errors[future][phase].area / next.width);
            if (advance > 0.) {
              value = std::max(value, advance * (next.width / tick) - extra);
            }
          }
        }
        gain += sample.probability * value;
      }
      wait_ok = gain >= -1e-12;
    }
    const auto add = [&](uint8_t action, size_t after) {
      const auto phase = errors[slot][after];
      const auto debt = world.debt[slot][after];
      const double peak = std::max(phase.peak, debt.peak);
      auto* tail = self(self, slot + 1, members, after);
      const bool hold = action == HOLD;
      const bool base = !hold && pictures[action].IsBase();
      const bool requires_gain = hold && base_here;
      const double ordinary = (requires_gain ? tail->limits.gain : tail->limits.ordinary);
      node->limits.ordinary = std::min(node->limits.ordinary, std::max(peak, ordinary));
      if (!base) {
        const double gain = (hold ? tail->limits.gain : tail->limits.ordinary);
        node->limits.gain = std::min(node->limits.gain, std::max(peak, gain));
      }
      node->actions.push_back({
          .tail = tail,
          .action = action,
          .requires_gain = requires_gain,
          .peak = peak,
          .energy = {phase.area + debt.energy, debt.energy,
                     (base ? opportunity.time - input.opportunities.front().time : 0.)},
      });
    };
    if (wait_ok) {
      add(HOLD, last);
    }
    for (; options != 0; options &= options - 1) {
      const auto action = static_cast<uint8_t>(std::countr_zero(options));
      add(action, action);
    }
    return node;
  };
  auto* root = limit(limit, 0, all, INITIAL_PICTURE);
  const double cutoff = root->limits.ordinary;

  // Pass two keeps the minimax bound fixed and minimizes weighted error area,
  // base debt and delivery time in that order.
  const auto best = [&](const auto& self, Node* node) -> const Choices& {
    if (node->best) return *node->best;
    auto& result = node->best.emplace();
    if (node->limits.ordinary > cutoff) return result;
    if (!node->split.empty()) {
      const auto weighted = [&](size_t witness) {
        Choice total{.cost = {}, .index = witness};
        for (size_t index = 0; index < node->split.size(); ++index) {
          const auto& observation = node->split[index];
          const auto& child = self(self, observation.tail);
          const auto& choice = (index == witness ? child.gain : child.ordinary);
          for (size_t term = 0; term < total.cost.size(); ++term) {
            total.cost[term] += observation.mass * choice.cost[term];
          }
        }
        return total;
      };
      result.ordinary = weighted(node->split.size());
      for (size_t witness = 0; witness < node->split.size(); ++witness) {
        if (node->split[witness].tail->limits.gain > cutoff) continue;
        const auto candidate = weighted(witness);
        if (candidate.cost < result.gain.cost) {
          result.gain = candidate;
        }
      }
      return result;
    }
    if (node->actions.empty()) {
      result.ordinary.cost = {node->terminal_energy, node->terminal_energy, 0.};
      return result;
    }
    const auto compare = [&](Choice* choice, const Choice& tail, size_t index) {
      if (tail.cost[0] == INFINITY_COST) return;
      const auto& edge = node->actions[index];
      Choice candidate{.cost = tail.cost, .index = index};
      for (size_t term = 0; term < candidate.cost.size(); ++term) {
        candidate.cost[term] += edge.energy[term];
      }
      if (candidate.cost < choice->cost
          || (candidate.cost == choice->cost
              && ActionPriority(input.candidates, edge.action)
                     < ActionPriority(input.candidates, node->actions[choice->index].action))) {
        *choice = candidate;
      }
    };
    for (size_t index = 0; index < node->actions.size(); ++index) {
      const auto& edge = node->actions[index];
      if (edge.peak > cutoff) continue;
      const auto& child = self(self, edge.tail);
      compare(&result.ordinary, (edge.requires_gain ? child.gain : child.ordinary), index);
      if (edge.action == HOLD) {
        compare(&result.gain, child.gain, index);
      } else if (!pictures[edge.action].IsBase()) {
        compare(&result.gain, child.ordinary, index);
      }
    }
    return result;
  };
  best(best, root);

  Plan plan;
  plan.branches.reserve(unique.size());
  for (const auto& world : unique) {
    Branch branch{.ready = world.world.ready};
    branch.actions.fill(HOLD);
    auto* node = root;
    bool gain = false;
    for (size_t slot = 0; slot < slot_count; ++slot) {
      while (!node->split.empty()) {
        const ReadyMask observed = branch.ready[slot] & node->observable;
        size_t index = 0;
        while (node->split[index].ready != observed) {
          ++index;
        }
        gain = gain && (index == node->best->gain.index);
        node = node->split[index].tail;
      }
      const auto& choice = (gain ? node->best->gain : node->best->ordinary);
      const auto& edge = node->actions[choice.index];
      branch.actions[slot] = edge.action;
      gain = edge.action == HOLD && (gain || edge.requires_gain);
      node = edge.tail;
    }
    plan.branches.push_back(branch);
  }
  plan.first = plan.branches.front().actions.front();
  for (const auto& branch : plan.branches) {
    if (branch.actions.front() != plan.first) {
      // The caller usually supplies one observed slot-zero mask. If the
      // input includes alternatives there as well, use the matching branch.
      plan.first = HOLD;
      break;
    }
  }
  return plan;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing
