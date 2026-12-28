/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp, live_d3d11.cpp and live_compose.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include "scene_inputs_dx11.hpp"
#include "scene_motion_profile.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/respawn_policy.h"

namespace renodx::addons::dlss5::scene_feed::dx11::internal {

namespace motion_policy = ::scene_feed::engine_motion;
namespace phase_policy = ::scene_feed::respawn_policy;


// Dunia's paired t0/t1 vectors can be full or half resolution. The current
// picture at t2 determines the scene size, even when the draw never reads Z.
inline uint32_t TemporalPartner(const Pass& pass, uint32_t* picture = nullptr) noexcept {
  if (pass.compute || pass.other_views || !pass.shader.reflected || pass.input_count > pass.inputs.size()) return UINT32_MAX;
  uint32_t partner = UINT32_MAX;
  motion_policy::PassRead reads[3]{};
  for (uint32_t i = 0; i < pass.input_count; ++i) {
    const auto& input = pass.inputs[i];
    if (input.slot >= 3) continue;
    if (!input.id || input.mip || reads[input.slot].id || !pass.shader.textures[input.slot]) return UINT32_MAX;
    if (input.slot == 1) partner = i;
    if (input.slot == 2 && picture) *picture = i;
    reads[input.slot] = {static_cast<uintptr_t>(input.id), input.width, input.height, input.format};
  }
  return motion_policy::TemporalVectors(reads, reads[2].width, reads[2].height) ? partner : UINT32_MAX;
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
      || graph.color >= pass.input_count || graph.color >= pass.inputs.size()
      || resources.view_offset > resources.view_bytes || resources.view_size > resources.view_bytes - resources.view_offset
      || (resources.view_offset | resources.view_size | resources.view_valid_bytes) % 16
      || resources.view_valid_bytes > resources.view_size || resources.view_valid_bytes > resources.view.size()
      || resources.view_valid_bytes < sizeof(values)) return {};
  std::memcpy(values.data(), resources.view.data(), sizeof(values));
  const auto& picture = pass.inputs[graph.color];
  return phase_policy::ReadPass(values.data(), phase_policy::kPassFloats, picture.width, picture.height);
}

inline MotionProfile ReadMotionProfile(const Pass& pass, const Resources& resources,
                                       phase_policy::Pass* offset = nullptr) noexcept {
  const auto& graph = pass.graph;
  const auto family = pass.frame.family;
  if (!graph.accepted || !graph.temporal || pass.input_count > pass.inputs.size() || graph.motion >= pass.input_count
      || graph.color >= pass.input_count) return {family, false};
  const auto& motion = pass.inputs[graph.motion];
  if (motion_policy::NeverVelocity(family, motion.format)) return {family, false};
  if (family == MotionFamily::eRespawn) {
    const auto pass_data = RespawnPass(pass, resources);
    if (offset) *offset = pass_data;
    return {family, pass_data.found && motion.format == DXGI_FORMAT_R16G16_FLOAT,
            pass_data.offsetX, pass_data.offsetY};
  }
  if (motion_policy::FromTemporalPass(family)) {
    return {family, motion.slot == 0 && pass.inputs[graph.color].slot == 2
                        && graph.motion_previous < pass.input_count
                        && graph.motion_previous == TemporalPartner(pass)};
  }
  return {family, true};
}

}  // namespace renodx::addons::dlss5::scene_feed::dx11::internal
