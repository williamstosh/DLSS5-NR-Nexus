/*
 * Copyright (c) 2026 GreatDanish
 * Copyright (c) 2026 Scott Dinwiddie
 * SPDX-License-Identifier: MIT
 *
 * Adapted from VisageDLSS and StrayDLSS src/upscaler11.cpp. See
 * third_party/visage-dlss/LICENSE and third_party/stray-dlss/LICENSE.
 */
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "scene_inputs_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11::ue4 {

// Verified Stray 4.27 TAA and temporal upsampling permutations.
inline constexpr uint32_t SHADER_CRC32 = 0x3DE48FAEu;
inline constexpr uint32_t TAAU_SHADER_CRC32 = 0x0F76BA02u;

namespace internal {

inline bool IsHdrColor(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_R16G16B16A16_FLOAT || format == DXGI_FORMAT_R11G11B10_FLOAT;
}

inline bool IsVelocityFormat(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_R16G16_UNORM || format == DXGI_FORMAT_R16G16B16A16_UNORM;
}

// VisageDLSS IsTaa: UE 4.24 puts history at t4. A stencil input moves it
// to t5 in the second layout. Diaphragm DOF can declare the same slots but
// use half-size color with full-size depth. Recheck on every dispatch.
inline bool IsTaa(const Pass& pass) noexcept {
  const auto& d = pass.inputs;
  const auto& out = pass.outputs[0];
  const auto n = pass.input_count;
  if (n != 5 && n != 6) return false;
  const auto& history = d[n - 1];
  return d[0].width == 1 && d[0].height == 1 && IsHdrColor(d[1].format)
      && d[2].storage == DXGI_FORMAT_R32G8X24_TYPELESS && IsVelocityFormat(d[3].format)
      && d[1].width == d[2].width && d[1].height == d[2].height
      && d[3].width == d[2].width && d[3].height == d[2].height
      && IsHdrColor(history.format) && IsHdrColor(out.format)
      && out.width >= d[1].width && out.height >= d[1].height;
}

// The last register consumed by the decoder is c135 (pre-exposure).
inline constexpr uint32_t VIEW_REGISTERS = 136;
inline constexpr uint32_t PACKED_REGISTERS = 26;
using ViewRegisters = std::array<std::array<float, 4>, VIEW_REGISTERS>;
using Globals = std::array<std::array<float, 4>, 29>;

// Some native TAA permutations pack the image extent at c28, without
// explicit pixel offsets. The five normalized cross weights are ordered
// top, left, centre, right, bottom. Only the observed Gaussian is supported:
// exp(-alpha * distance^2), alpha = 1 / (2 sigma^2), sigma ~= 0.4673 px.
inline bool GaussianPhase(const Globals& globals, float* x, float* y) noexcept {
  constexpr double ALPHA = 2.29;
  std::array<double, 5> weights;
  double sum = 0;
  for (size_t i = 0; i < weights.size(); ++i) {
    const double value = globals[10 + i][0];
    if (!(value > 0 && value < 1)) return false;
    weights[i] = value;
    sum += value;
  }
  if (std::abs(sum - 1) > 1.e-5) return false;
  const auto axis = [&](double low, double high, float* phase) {
    const double centre = weights[2];
    const double alpha = -.5 * std::log(low * high / (centre * centre));
    if (!(std::abs(alpha - ALPHA) < 1.e-5)) return false;
    const double offset = std::log(high / low) / (4 * alpha);
    if (!(std::abs(offset) <= .50001)) return false;
    *phase = static_cast<float>(offset);
    return true;
  };
  if (!axis(weights[1], weights[3], x) || !axis(weights[0], weights[4], y)) return false;
  // Divide out the common distance to the centre before normalizing.
  const std::array offsets{-*y, -*x, *x, *y};
  std::array<double, 4> ratios;
  double total = 1;
  for (size_t i = 0; i < ratios.size(); ++i) {
    ratios[i] = std::exp(ALPHA * (2 * offsets[i] - 1));
    total += ratios[i];
  }
  if (std::abs(weights[2] - 1 / total) > 1.e-5) return false;
  for (size_t i = 0; i < ratios.size(); ++i) {
    if (std::abs(weights[i < 2 ? i : i + 1] - ratios[i] / total) > 1.e-5) return false;
  }
  return true;
}

// A shader's declared slots are only the first filter. The graph owner
// has to establish the history feedback, unique display and active viewport.
inline bool EngineEvidence(const Pass& pass) noexcept {
  const auto& graph = pass.graph;
  const auto& shader = pass.shader;
  return graph.accepted && graph.temporal && graph.layout && shader.generation
      && shader.taa_srvs == pass.input_count && IsTaa(pass)
      && (shader.globals_registers == PACKED_REGISTERS || shader.globals_registers >= 29)
      && shader.globals_registers <= D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT
      && shader.view_registers >= VIEW_REGISTERS && shader.view_registers <= D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT
      && graph.color == 1 && graph.depth == 2 && graph.motion == 3
      && graph.history == pass.input_count - 1 && graph.output == 0
      && graph.width >= 16 && graph.height >= 16
      && graph.width <= pass.inputs[1].width && graph.height <= pass.inputs[1].height
      && graph.width <= pass.frame.width && graph.height <= pass.frame.height;
}

inline bool BoundConstants(const Shader& shader, const Resources& resources) noexcept {
  return resources.globals_buffer && resources.globals_buffer != resources.view_buffer
      && resources.globals_offset <= resources.globals_bytes
      && resources.globals_size <= resources.globals_bytes - resources.globals_offset
      && resources.globals_size >= shader.globals_registers * 16
      && resources.view_size >= shader.view_registers * 16;
}

// Both upstream titles locate the same b1 registers. A different layout
// would also need matching GPU reconstruction and write-back constants.
inline constexpr size_t VIEW_TO_CLIP_JITTER_ROW = 480 / 16;
inline constexpr size_t CLIP_TO_PREV_CLIP = 1952 / 16;
inline constexpr size_t TEMPORAL_AA_JITTER = 2016 / 16;
inline constexpr size_t VIEW_RECT_MIN = 2064 / 16;
inline constexpr size_t VIEW_SIZE = 2080 / 16;

struct RasterPhase {
  float x, y, previous_x, previous_y;
};

inline bool ViewLayoutOk(const ViewRegisters& view, bool inferred, RasterPhase* phase) noexcept {
  const auto& jitter = view[TEMPORAL_AA_JITTER];
  const auto& row = view[VIEW_TO_CLIP_JITTER_ROW];
  const auto& size = view[VIEW_SIZE];
  std::array<uint32_t, 2> origin;
  std::memcpy(origin.data(), view[VIEW_RECT_MIN].data(), sizeof(origin));
  if (row[0] != jitter[0] || row[1] != jitter[1] || origin[0] || origin[1]
      || (inferred && !(size[0] >= 16 && size[1] >= 16))) return false;
  // An actual rapid turn can move the diagonal away from one. Validate
  // the full matrix and perspective projection instead of a search heuristic.
  for (size_t i = 0; i < 4; ++i) {
    for (float value : view[CLIP_TO_PREV_CLIP + i]) {
      if (!std::isfinite(value)) return false;
    }
  }
  *phase = {jitter[0] * size[0] * .5f, -jitter[1] * size[1] * .5f,
            jitter[2] * size[0] * .5f, -jitter[3] * size[1] * .5f};
  const float limit = inferred ? .50001f : 1.f;
  return std::abs(phase->x) <= limit && std::abs(phase->y) <= limit
      && std::abs(phase->previous_x) <= limit && std::abs(phase->previous_y) <= limit;
}

}  // namespace internal
}  // namespace renodx::addons::dlss5::scene_feed::dx11::ue4
