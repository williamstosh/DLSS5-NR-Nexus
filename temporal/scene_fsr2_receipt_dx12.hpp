/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <vector>
#include "scene_fsr2_dx12.hpp"

namespace renodx::addons::dlss5::scene_feed::fsr2_dx12 {
struct Operation {
  enum Kind { WRITE, DRAW, READ, TRANSITION, UNKNOWN_STATE, COPY, ALIAS, MATCH, BEGIN_POST, POST } kind = WRITE;
  ID3D12Resource* resource = nullptr;
  ID3D12Resource* source = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  std::shared_ptr<const Match> match;
  ::scene_feed::order::Placement incoming;
};

struct Receipt {
  Match match;
  ID3D12Resource* picture = nullptr;
  bool motion_state_known = false, depth_state_known = false, linked = false;
  std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> states;
  // A tone map or compositor may leave several derivatives in flight.
  // Only the actual back buffer can settle which branch was displayed.
  std::vector<ID3D12Resource*> derivatives;

  bool Reaches(ID3D12Resource* resource) const noexcept {
    return resource && (picture == resource || std::ranges::find(derivatives, resource) != derivatives.end());
  }

  void Alias(ID3D12Resource* before, ID3D12Resource* after, auto&& placement_of) {
    if (before == after) return;
    if (before) {
      states.erase(before);
      Apply({.resource = before});
    }
    if (!after || (!picture && derivatives.empty() && !match.motion.resource && !match.depth.resource)) return;
    const auto taken = placement_of(after);
    if (!taken.Known() || taken.own) return;
    std::erase_if(derivatives, [&](auto* held) {
      if (held == after) return false;
      const auto place = placement_of(held);
      return place.Known() && !::scene_feed::order::Apart(place, taken);
    });
    for (auto* held : {picture, match.motion.resource, match.depth.resource}) {
      if (!held || held == after) continue;
      const auto place = placement_of(held);
      if (place.Known() && !::scene_feed::order::Apart(place, taken)) {
        states.erase(held);
        Apply({.resource = held});
      }
    }
  }

  void Apply(const Operation& op) {
    if (op.kind == Operation::MATCH) {
      auto current = *op.match;
      // A late auxiliary pass cannot take ownership away from a full
      // temporal resolve. Conversely, earlier guides may fill a missing
      // field only along the same displayed branch and in the same view.
      if (current.temporal && current.guides_only && !match.guides_only && (picture || !derivatives.empty())) return;
      if (current.temporal && match.temporal && (linked || Reaches(current.color.resource))
          && current.x == match.x && current.y == match.y
          && current.numbers.renderWidth == match.numbers.renderWidth
          && current.numbers.renderHeight == match.numbers.renderHeight) {
        if (!current.depth.resource && depth_state_known) {
          current.depth = match.depth;
          current.reversed = match.reversed;
        }
        if (!current.motion.resource && motion_state_known) {
          current.motion = match.motion;
          current.motion_encoding = match.motion_encoding;
        }
        if (!current.phase && match.phase) {
          current.phase = true;
          current.numbers.jitterX = match.numbers.jitterX;
          current.numbers.jitterY = match.numbers.jitterY;
        }
        if (!current.world_to_clip) current.world_to_clip = match.world_to_clip;
      }
      linked = false;
      derivatives.clear();
      match = current;
      picture = match.output.resource;
      const auto motion_state = states.find(match.motion.resource);
      const auto depth_state = states.find(match.depth.resource);
      motion_state_known = motion_state != states.end();
      depth_state_known = depth_state != states.end();
      if (motion_state_known) match.motion.state = motion_state->second;
      if (depth_state_known) match.depth.state = depth_state->second;
      return;
    }
    if (op.kind == Operation::BEGIN_POST) {
      linked = false;
      return;
    }
    if (op.kind == Operation::POST) {
      if ((match.temporal || match.guides_only) && (op.source ? Reaches(op.source) : linked) && !Reaches(op.resource)) {
        derivatives.push_back(op.resource);
      }
      return;
    }
    if (op.kind == Operation::UNKNOWN_STATE) {
      states.erase(op.resource);
      if (match.motion.resource == op.resource) motion_state_known = false;
      if (match.depth.resource == op.resource) depth_state_known = false;
      return;
    }
    if (op.kind == Operation::TRANSITION || op.kind == Operation::READ) {
      auto state = op.state;
      if (op.kind == Operation::READ) {
        if (op.source && Reaches(op.source)) linked = true;
        // An SRV actually used by the game establishes readability,
        // even if promotion or an earlier recording supplied the state.
        const auto known = states.find(op.resource);
        if (known != states.end() && (known->second & op.state) == op.state) {
          state = known->second;
        }
      }
      states.insert_or_assign(op.resource, state);
      if (match.motion.resource == op.resource) {
        match.motion.state = state;
        motion_state_known = true;
      }
      if (match.depth.resource == op.resource) {
        match.depth.state = state;
        depth_state_known = true;
      }
      return;
    }
    if (match.motion.resource == op.resource) match.motion.resource = nullptr;
    if (match.depth.resource == op.resource) match.depth.resource = nullptr;
    if (op.kind != Operation::DRAW && !derivatives.empty()) std::erase(derivatives, op.resource);
    if ((match.temporal || match.guides_only) && op.kind == Operation::COPY && Reaches(op.source)) {
      if (!Reaches(op.resource)) derivatives.push_back(op.resource);
      return;
    }
    if (op.kind == Operation::COPY && picture && op.source == picture) {
      picture = op.resource;
    } else if (picture == op.resource && op.kind != Operation::DRAW) {
      picture = nullptr;
    }
  }
};

// The FSR counter is an internal temporal epoch, not a bridge reference
// sequence. First discovery or a gap in observations does not assert a reset.
struct SubmittedClock {
  std::optional<uint32_t> last;
  uint64_t sequence = 0;
  bool Advance(const Constants& values, uint64_t current) noexcept {
    const auto counter = values.frame_index;
    const bool reset = counter && (*counter == 0
        || (last && sequence + 1 == current && *last + 1 != *counter));
    last = counter;
    sequence = current;
    return reset;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::fsr2_dx12
