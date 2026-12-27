/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp, live_d3d11.cpp and live_compose.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include "scene_inputs_dx11.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/respawn_policy.h"

namespace renodx::addons::dlss5::scene_feed::dx11::internal {

namespace motion_policy = ::scene_feed::engine_motion;
namespace phase_policy = ::scene_feed::respawn_policy;
namespace family_policy = ::scene_feed::live_policy;

// The compact SRV array is not indexed by shader register. Dunia's pair must
// be t0/t1, and t2 must be the current picture. Half-size vectors need a
// different coordinate transform and cannot enter this full-resolution audit.
inline uint32_t TemporalPartner(const Pass& pass, uint32_t width, uint32_t height) noexcept {
  if (pass.compute || pass.other_views || !pass.shader.reflected || pass.input_count > pass.inputs.size()) return UINT32_MAX;
  uint32_t partner = UINT32_MAX;
  motion_policy::PassRead reads[3]{};
  for (uint32_t i = 0; i < pass.input_count; ++i) {
    const auto& input = pass.inputs[i];
    if (input.slot >= 3) continue;
    if (!input.id || input.mip || reads[input.slot].id || !pass.shader.textures[input.slot]) return UINT32_MAX;
    if (input.slot == 1) partner = i;
    reads[input.slot] = {static_cast<uintptr_t>(input.id), input.width, input.height, input.format};
  }
  return motion_policy::TemporalVectors(reads, width, height) == 1 ? partner : UINT32_MAX;
}

// Include both actual generations in learned routes. The graph independently
// requires that the previous picture's t0 has become this picture's t1.
inline std::array<uint64_t, 2> MotionIdentity(const Pass& pass) noexcept {
  const auto current = pass.inputs[pass.graph.motion].id;
  if (pass.graph.motion_previous >= pass.input_count) return {current, 0};
  const auto other = pass.inputs[pass.graph.motion_previous].id;
  return {std::min(current, other), std::max(current, other)};
}

// Read only this turn's observed PS b1 update, already sliced at the D3D11.1
// binding offset. A missing update or an opaque write map gives no phase.
inline phase_policy::Pass RespawnPass(const Pass& pass, const Resources& resources) noexcept {
  static_assert(phase_policy::kPassSlot == 1);
  std::array<float, phase_policy::kPassFloats> values{};
  const auto& graph = pass.graph;
  if (pass.frame.family != MotionFamily::eRespawn || pass.compute || resources.constants_compute
      || pass.other_views || !pass.shader.reflected || !pass.shader.buffers[phase_policy::kPassSlot]
      || pass.shader.view_registers < values.size() / 4
      || pass.shader.view_registers > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT
      || graph.width != pass.frame.width || graph.height != pass.frame.height
      || resources.view_offset > resources.view_bytes || resources.view_size > resources.view_bytes - resources.view_offset
      || (resources.view_offset | resources.view_size | resources.view_valid_bytes) % 16
      || resources.view_valid_bytes > resources.view_size || resources.view_valid_bytes > resources.view.size()
      || resources.view_valid_bytes < sizeof(values)) return {};
  std::memcpy(values.data(), resources.view.data(), sizeof(values));
  const auto result = phase_policy::ReadPass(values.data(), phase_policy::kPassFloats, graph.width, graph.height);
  if (result.partWidth != graph.width || result.partHeight != graph.height) return {};
  return result;
}

struct MotionProfile {
  MotionFamily family;
  bool valid;
  float offset_x = 0, offset_y = 0;

  uint32_t Build(DXGI_FORMAT format, family_policy::Hypothesis* readings) const noexcept {
    return valid ? family_policy::BuildHypotheses(format, readings, motion_policy::OwnEncoding(family)) : 0;
  }

  void Start(family_policy::Audit& audit, DXGI_FORMAT format, uint32_t count,
             const family_policy::Hypothesis* readings) const noexcept {
    audit.Start(count, readings);
    family_policy::Hypothesis usual;
    if (!count || readings[0].declared || !motion_policy::UsualReading(family, format, usual)) return;
    const auto index = motion_policy::IndexOf(readings, count, usual);
    if (index < count) audit.Hint(index);
  }

  family_policy::Decode Decode(const family_policy::Hypothesis& reading, uint32_t width, uint32_t height) const noexcept {
    return family_policy::DecodeOf(reading, width, height, offset_x, offset_y);
  }
};

inline MotionProfile ReadMotionProfile(const Pass& pass, const Resources& resources) noexcept {
  const auto& graph = pass.graph;
  const auto family = pass.frame.family;
  if (!graph.accepted || !graph.temporal || pass.input_count > pass.inputs.size() || graph.motion >= pass.input_count
      || graph.color >= pass.input_count) return {family, false};
  const auto& motion = pass.inputs[graph.motion];
  if (motion_policy::NeverVelocity(family, motion.format)) return {family, false};
  if (family == MotionFamily::eRespawn) {
    const auto pass_data = RespawnPass(pass, resources);
    return {family, pass_data.found && motion.format == DXGI_FORMAT_R16G16_FLOAT,
            pass_data.offsetX, pass_data.offsetY};
  }
  if (motion_policy::FromTemporalPass(family)) {
    return {family, motion.slot == 0 && pass.inputs[graph.color].slot == 2
                        && graph.motion_previous < pass.input_count
                        && graph.motion_previous == TemporalPartner(pass, graph.width, graph.height)};
  }
  return {family, true};
}

}  // namespace renodx::addons::dlss5::scene_feed::dx11::internal
