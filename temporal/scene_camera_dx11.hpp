/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Temporal-pass observations adapted from MFG Unlocker's live_d3d11.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <utility>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_inputs_dx11.hpp"
#include "scene_family_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11 {

struct SceneCameraEvidence {
  bool continuous = false;
  uint32_t history_frames = 0;
  ::scene_feed::live_policy::GameJitterFind jitter;
  // Raster displacement in render pixels, +right and +down as depth is stored.
  bool phase_known = false;
  float jitter_x = 0, jitter_y = 0, previous_jitter_x = 0, previous_jitter_y = 0;
  // A mathematical candidate only. Neither the camera's agreement with the
  // scene nor the jitter convention of the game's vectors follows from this.
  bool camera_pair = false;
  std::array<float, 11> clip_to_previous{};
  // Row-major, column vectors and raw device depth. Includes z for visibility.
  std::array<double, 16> clip_to_previous_full{};
  // Adjacent history images survive a missing CB mirror. They do not
  // establish a camera, a raster phase or a velocity convention.
  bool image_history = false;
};

class SceneCameraHistory {
  using Camera = ::scene_feed::live_policy::SceneCamera;
  using Jitter = ::scene_feed::live_policy::GameJitterFind;
  static constexpr uint32_t FRAMES = 160;
  static constexpr uint32_t GLOBALS = sizeof(Resources::globals) / sizeof(float);
  static constexpr uint32_t STRIDE = GLOBALS + sizeof(Resources::view) / sizeof(float);
  static_assert(GLOBALS % 4 == 0 && STRIDE % 4 == 0);

  struct Range {
    uint32_t bytes = 0, offset = 0, size = 0, floats = 0;
    bool operator==(const Range&) const = default;
  };
  struct Route {
    uint64_t epoch, shader, layout, depth;
    std::array<uint64_t, 2> motion;
    uint32_t width, height, output_width, output_height;
    bool compute;
    std::optional<bool> reversed;
    Range globals, view;
    MotionFamily family;
    bool operator==(const Route&) const = default;
  };

  Route route_{};
  uint64_t sequence_ = 0, output_ = 0, qpc_ = 0;
  std::unique_ptr<float[]> rows_;
  uint32_t next_ = 0, count_ = 0;
  Jitter jitter_, remembered_;
  ::scene_feed::live_policy::UnrealView unreal_;
  ::scene_feed::respawn_policy::Pass respawn_;

  static Range ReadRange(bool declared, uint32_t registers, uint32_t bytes, uint32_t offset,
                         uint32_t size, uint32_t available, uint32_t capacity) noexcept {
    if (!declared || !registers || registers > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT
        || offset > bytes || size > bytes - offset || (size | offset | available) % 16
        || !available || available > size || available > capacity) return {};
    return {bytes, offset, size, std::min(available, registers * 16) / 4};
  }

  const float* Before(uint32_t back) const noexcept {
    return rows_.get() + ((next_ + FRAMES - 1 - back) % FRAMES) * STRIDE;
  }

  void Learn(const float* row) noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (jitter_.found) {
      const auto* prior = Before(jitter_.period);
      const uint32_t i = jitter_.index;
      if (policy::SameBits(row[i], prior[i]) && policy::SameBits(row[i + 1], prior[i + 1])) return;
      // This pass has CPU bytes for the current frame. Even a single miss
      // invalidates its phase. Keep only the location to accelerate a refind.
      remembered_ = jitter_;
      jitter_ = {};
      next_ = count_ = 0;
      return;
    }
    if (remembered_.found && count_ == std::clamp(3 * remembered_.period, 16u, FRAMES)) {
      jitter_ = policy::RefindGameJitter(rows_.get(), count_, STRIDE, remembered_, route_.width, route_.height);
      if (jitter_.found) return;
    }
    if (count_ < FRAMES) return;
    // The b0/b1 boundary is register aligned. The upstream finder excludes
    // pairs spanning registers and compares delayed copies across both slots.
    jitter_ = policy::FindGameJitter(rows_.get(), count_, STRIDE, STRIDE, route_.width, route_.height);
    if (!jitter_.found) next_ = count_ = 0;
  }

  bool MatchPeriod(uint32_t base, uint32_t floats, const Camera& current, Camera* previous) const noexcept {
    namespace policy = ::scene_feed::live_policy;
    const uint32_t start = base + current.offset;
    if (current.turnOnly || !policy::SquarePixels(current)
        || (jitter_.index + 1 >= start && jitter_.index < start + policy::CameraFloats(current.form))) return false;
    // A matrix entry can itself repeat. Require an independent pair outside
    // that matrix and the same per-axis sign through a whole period.
    bool x = true, minus_x = true, y = true, minus_y = true;
    for (uint32_t back = 0; back < jitter_.period; ++back) {
      const auto* row = Before(back);
      const auto camera = back == 0 ? current : policy::SceneCameraAt(row + base, floats, current.offset,
          current.columns, route_.width, route_.height, current.form);
      if (!policy::SquarePixels(camera) || camera.turnOnly) return false;
      if (back == 1) *previous = camera;
      const float dx = row[jitter_.index] * jitter_.scaleX;
      const float dy = row[jitter_.index + 1] * jitter_.scaleY;
      constexpr float TOLERANCE = 0.01f;  // float32 projection precision in render pixels
      x &= std::abs(dx - camera.jitterX) <= TOLERANCE;
      minus_x &= std::abs(dx + camera.jitterX) <= TOLERANCE;
      y &= std::abs(dy - camera.jitterY) <= TOLERANCE;
      minus_y &= std::abs(dy + camera.jitterY) <= TOLERANCE;
      if ((!x && !minus_x) || (!y && !minus_y)) return false;
    }
    return x != minus_x && y != minus_y;
  }

  // MFG Unlocker ReadView: ViewToClip minus ViewToClipNoAA supplies the
  // phase. Require the exact full-size view, TemporalAAJitter echo, known
  // matrix layout and this pass's own adjacent history before publishing.
  bool ReadUnreal(const float* values, SceneCameraEvidence* result) noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (route_.family != MotionFamily::eUnreal4
        || route_.view.floats < policy::kUnrealViewBytes / sizeof(float)) return false;
    const auto prior = std::exchange(unreal_, policy::UnrealView{});
    policy::SceneRegion region;
    if (!policy::UnrealViewRegion(values, route_.view.floats, route_.width, route_.height, region)
        || region.part || region.x || region.y) return false;
    const auto view = policy::ReadUnrealView(values, route_.view.floats, route_.width, route_.height, prior);
    if (!view.found || !view.withoutOffset || !view.cameraKnown || view.cameraRow < 0 || view.jitterRow < 0) return false;
    unreal_ = view;
    if (!result->continuous || !prior.found) return true;
    if (view.cameraRow != prior.cameraRow || view.projection != prior.projection
        || !policy::SameBits(values[4 * view.jitterRow + 2], prior.clipX)
        || !policy::SameBits(values[4 * view.jitterRow + 3], prior.clipY)) {
      result->image_history = false;
      return true;
    }
    result->phase_known = true;
    result->jitter_x = view.pixelsX;
    result->jitter_y = view.pixelsY;
    result->previous_jitter_x = prior.pixelsX;
    result->previous_jitter_y = prior.pixelsY;
    if (!route_.reversed.has_value()) return true;
    const auto* matrix = values + 4 * view.cameraRow;
    if (matrix[15] <= 1.e-6f) return true;
    std::copy_n(view.camera, result->clip_to_previous.size(), result->clip_to_previous.begin());
    for (unsigned i = 0; i < 16; ++i) {
      result->clip_to_previous_full[4 * (i % 4) + i / 4] = double(matrix[i]) / matrix[15];
    }
    result->camera_pair = true;
    return true;
  }

  void Resolve(SceneCameraEvidence* result) const noexcept {
    namespace policy = ::scene_feed::live_policy;
    Camera current, previous;
    const auto inspect = [&](uint32_t base, uint32_t floats) {
      Camera candidates[4];
      const auto count = policy::FindSceneCameras(Before(0) + base, floats, route_.width, route_.height,
                                                 candidates, static_cast<uint32_t>(std::size(candidates)));
      // At the pass there are no per-camera draw counts to break a tie.
      if (count == std::size(candidates)) return false;
      for (uint32_t i = 0; i < count; ++i) {
        Camera prior;
        if (!MatchPeriod(base, floats, candidates[i], &prior)) continue;
        if (current.found && (!policy::SameSceneCamera(current, candidates[i])
                              || !policy::SameSceneCamera(previous, prior))) return false;
        current = candidates[i];
        previous = prior;
      }
      return true;
    };
    if (!inspect(0, route_.globals.floats) || !inspect(GLOBALS, route_.view.floats) || !current.found) return;
    float turn[3];
    if (!policy::CameraTurn(previous, current, turn)) return;
    result->phase_known = true;
    result->jitter_x = current.jitterX;
    result->jitter_y = current.jitterY;
    result->previous_jitter_x = previous.jitterX;
    result->previous_jitter_y = previous.jitterY;
    double inverse[16];
    if (!route_.reversed.has_value()
        || !policy::CameraClipToPrevClip(previous, current, result->clip_to_previous.data())
        || !policy::Invert4(current.viewProjection, inverse)) return;
    auto& full = result->clip_to_previous_full;
    policy::Multiply4(previous.viewProjection, inverse, full.data());
    result->camera_pair = full[15] > 1.e-9 && std::ranges::all_of(full, [](double v) { return std::isfinite(v); });
  }

 public:
  void Reset() noexcept { *this = {}; }

  SceneCameraEvidence Observe(const Pass& pass, const Resources& resources) noexcept {
    const auto& frame = pass.frame;
    const auto& graph = pass.graph;
    const auto& shader = pass.shader;
    const auto invalid = [&] {
      Reset();
      return SceneCameraEvidence{};
    };
    if (!frame.sequence || !frame.epoch || !frame.width || !frame.height || !pass.qpc
        || !graph.temporal || !graph.accepted || !graph.layout || !shader.reflected || !shader.generation
        || !graph.width || !graph.height || pass.other_views || pass.compute != resources.constants_compute
        || pass.input_count > pass.inputs.size() || pass.output_count > pass.outputs.size()
        || graph.history >= pass.input_count || graph.output >= pass.output_count || graph.color >= pass.input_count
        || graph.depth >= pass.input_count || graph.motion >= pass.input_count) return invalid();
    const auto& history = pass.inputs[graph.history];
    const auto& output = pass.outputs[graph.output];
    const auto& depth = pass.inputs[graph.depth];
    const auto& motion = pass.inputs[graph.motion];
    if (!history.id || !output.id || history.id == output.id || !depth.id || !motion.id || depth.id == motion.id
        || history.width != frame.width || history.height != frame.height
        || output.width != frame.width || output.height != frame.height
        || depth.width != graph.width || depth.height != graph.height
        || motion.width != graph.width || motion.height != graph.height) return invalid();

    Route route{frame.epoch, shader.generation, graph.layout, depth.id, internal::MotionIdentity(pass),
                graph.width, graph.height, frame.width, frame.height, pass.compute, graph.reversed,
                ReadRange(shader.buffers[0], shader.globals_registers, resources.globals_bytes,
                          resources.globals_offset, resources.globals_size, resources.globals_valid_bytes, sizeof(resources.globals)),
                ReadRange(shader.buffers[1], shader.view_registers, resources.view_bytes,
                          resources.view_offset, resources.view_size, resources.view_valid_bytes, sizeof(resources.view)), frame.family};
    const bool readable = route.globals.floats || route.view.floats;
    // Two registers can bind overlapping ranges of the same buffer. One
    // projection seen at both registers cannot verify its own jitter.
    if (route.globals.floats && route.view.floats && resources.globals_buffer
        && resources.globals_buffer.Get() == resources.view_buffer.Get()
        && route.globals.offset < route.view.offset + route.view.floats * sizeof(float)
        && route.view.offset < route.globals.offset + route.globals.floats * sizeof(float)) return invalid();
    SceneCameraEvidence result;
    auto images = route;
    images.globals = route_.globals;
    images.view = route_.view;
    result.image_history = images == route_ && sequence_ + 1 == frame.sequence && qpc_ < pass.qpc && output_ == history.id;
    result.continuous = result.image_history && readable && route == route_;
    if (!result.continuous) {
      route_ = route;
      unreal_ = {};
      respawn_ = {};
      jitter_ = remembered_ = {};
      count_ = next_ = 0;
    }
    sequence_ = frame.sequence;
    output_ = output.id;
    qpc_ = pass.qpc;
    if (!readable) return result;
    if (frame.family == MotionFamily::eRespawn) {
      const auto offset = internal::RespawnPass(pass, resources);
      if (!offset.found || motion.format != DXGI_FORMAT_R16G16_FLOAT) return invalid();
      result.history_frames = count_ = std::min(FRAMES, count_ + 1);
      if (result.continuous && respawn_.found) {
        // The pass samples at location minus offset. Nexus reports raster
        // displacement, not the positive offset passed to the decoder.
        result.phase_known = true;
        result.jitter_x = -offset.offsetX * graph.width;
        result.jitter_y = -offset.offsetY * graph.height;
        result.previous_jitter_x = -respawn_.offsetX * graph.width;
        result.previous_jitter_y = -respawn_.offsetY * graph.height;
      }
      respawn_ = offset;
      return result;
    }
    if (!rows_) rows_.reset(new (std::nothrow) float[FRAMES * STRIDE]);
    if (!rows_) return invalid();
    auto* row = rows_.get() + next_ * STRIDE;
    std::fill_n(row, STRIDE, std::numeric_limits<float>::quiet_NaN());
    std::memcpy(row, resources.globals.data(), route.globals.floats * sizeof(float));
    std::memcpy(row + GLOBALS, resources.view.data(), route.view.floats * sizeof(float));
    next_ = (next_ + 1) % FRAMES;
    count_ = std::min(FRAMES, count_ + 1);
    result.history_frames = count_;
    const bool typed_view = unreal_.found;
    if (ReadUnreal(row + GLOBALS, &result)) {
      jitter_ = remembered_ = {};
      return result;
    }
    // A changed typed layout cannot seed the generic periodicity check.
    if (typed_view) {
      next_ = count_ = 0;
      return {};
    }
    Learn(row);
    result.jitter = jitter_;
    if (jitter_.found) {
      Resolve(&result);
      // A contradictory projection cannot corroborate the image pair.
      if (!result.phase_known && route.globals.floats && route.view.floats) result.image_history = false;
    }
    return result;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11
