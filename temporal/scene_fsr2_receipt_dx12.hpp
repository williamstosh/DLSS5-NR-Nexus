/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <memory>
#include <unordered_map>
#include "scene_fsr2_dx12.hpp"

namespace renodx::addons::dlss5::scene_feed::fsr2_dx12 {
struct Operation {
  enum Kind { WRITE, DRAW, READ, TRANSITION, UNKNOWN_STATE, COPY, ALIAS, MATCH } kind = WRITE;
  ID3D12Resource* resource = nullptr;
  ID3D12Resource* source = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  std::shared_ptr<const Match> match;
  ::scene_feed::order::Placement incoming;
};

struct Receipt {
  Match match;
  ID3D12Resource* picture = nullptr;
  bool motion_state_known = false, depth_state_known = false;
  std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> states;

  void Alias(ID3D12Resource* before, ID3D12Resource* after, auto&& placement_of) {
    if (before == after) return;
    if (before) {
      states.erase(before);
      Apply({.resource = before});
    }
    if (!after || (!picture && !match.motion.resource && !match.depth.resource)) return;
    const auto taken = placement_of(after);
    if (!taken.Known() || taken.own) return;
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
      match = *op.match;
      picture = match.output.resource;
      const auto motion_state = states.find(match.motion.resource);
      const auto depth_state = states.find(match.depth.resource);
      motion_state_known = motion_state != states.end();
      depth_state_known = depth_state != states.end();
      if (motion_state_known) match.motion.state = motion_state->second;
      if (depth_state_known) match.depth.state = depth_state->second;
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
        // A compute SRV actually used by the game establishes readability,
        // even if promotion or an earlier recording supplied the state.
        const auto known = states.find(op.resource);
        if (known != states.end() && (known->second & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) {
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