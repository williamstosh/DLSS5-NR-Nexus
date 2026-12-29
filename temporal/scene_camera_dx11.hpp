/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Temporal-pass observations adapted from MFG Unlocker's live_d3d11.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <DirectXMath.h>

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
#include "scene_rule_position.hpp"
#include "scene_dunia_dx11.hpp"
#include "scene_engine_runtime.hpp"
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
  // Keep the native row-vector pair for a downstream projection consumer.
  // A fitted world-to-clip transform by itself is not a projection.
  struct UnrealMatrices {
    std::array<float, 16> projection, clip_to_previous;
  };
  std::optional<UnrealMatrices> unreal;
};

class SceneCameraHistory {
  using Camera = ::scene_feed::live_policy::SceneCamera;
  using Jitter = ::scene_feed::live_policy::GameJitterFind;
  static constexpr uint32_t FRAMES = 160;
  static constexpr float TOLERANCE = 0.01f;  // float32 projection precision in render pixels
  static constexpr uint32_t GLOBALS = sizeof(Resources::globals) / sizeof(float);
  static constexpr uint32_t STRIDE = GLOBALS + sizeof(Resources::view) / sizeof(float);
  static_assert(GLOBALS % 4 == 0 && STRIDE % 4 == 0);

  struct Range {
    uint32_t bytes = 0, offset = 0, size = 0, floats = 0;
    bool operator==(const Range&) const = default;
  };
  struct Route {
    uint64_t epoch, shader, layout, depth;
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
  database::Position<6> phase_position_;
  database::Position<4> projection_position_;
  database::Position<1> unreal_phase_;
  database::Position<2> unreal_camera_;
  bool direct_phase_ = false;
  std::array<bool, 2> negative_{};
  ::scene_feed::live_policy::UnrealView unreal_;
  ::scene_feed::respawn_policy::Pass respawn_;
  internal::DuniaPhase dunia_;
  std::optional<std::array<float, 2>> creation_;

  // Engine offsets are independent of the generic matrix mirror. Preserve
  // a learned camera alongside them and use the active scene's pixel grid.
  void EnginePhase(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources,
                   SceneCameraEvidence& result) noexcept {
    const auto family = pass.frame.family;
    if (!result.image_history) {
      creation_.reset();
      dunia_ = {};
    }
    if (family == MotionFamily::eCreation) {
      float x = 0.f, y = 0.f;
      const auto previous = std::exchange(creation_, std::nullopt);
      const auto read = engine::driver.offset;
      if (!read || !read(pass.frame.width, pass.frame.height, x, y)) return;
      // Upstream's sample location is opposite to raster displacement.
      creation_ = std::array{x * route_.width * .5f, -y * route_.height * .5f};
      if (!previous) return;
      result.jitter_x = (*creation_)[0];
      result.jitter_y = (*creation_)[1];
      result.previous_jitter_x = (*previous)[0];
      result.previous_jitter_y = (*previous)[1];
    } else if (family == MotionFamily::eDunia && internal::ReadMotionProfile(pass, resources).valid) {
      float x = 0.f, y = 0.f, before_x = 0.f, before_y = 0.f;
      if (!dunia_.Observe(context, pass, resources, route_.globals.floats, x, y, before_x, before_y)) return;
      result.jitter_x = x;
      result.jitter_y = y;
      result.previous_jitter_x = before_x;
      result.previous_jitter_y = before_y;
    } else {
      return;
    }
    result.continuous = result.phase_known = result.image_history;
  }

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
    if (direct_phase_) {
      const auto* pair = row + remembered_.index;
      // A confirmed reader has both current CPU values. It never predicts
      // a missing phase from the sequence observed in an earlier session.
      if (std::abs(pair[0] * remembered_.scaleX) <= .6f && std::abs(pair[1] * remembered_.scaleY) <= .6f) {
        if (count_ >= 2) {
          jitter_ = remembered_;
        }
        return;
      }
      direct_phase_ = false;
      jitter_ = {};
    }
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
    if (remembered_.found) {
      // MFG Unlocker live_d3d11: retry the remembered pair over the latest
      // complete periods. Learning starts at row zero and ends before wrap.
      const auto frames = std::clamp(3 * remembered_.period, 16u, FRAMES);
      if (count_ >= frames) {
        jitter_ = policy::RefindGameJitter(Before(frames - 1), frames, STRIDE, remembered_, route_.width, route_.height);
        if (jitter_.found) return;
      }
    }
    if (count_ < FRAMES) return;
    // The b0/b1 boundary is register aligned. The upstream finder excludes
    // pairs spanning registers and compares delayed copies across both slots.
    jitter_ = policy::FindGameJitter(rows_.get(), count_, STRIDE, STRIDE, route_.width, route_.height);
    const bool unreal = route_.family == MotionFamily::eUnreal || route_.family == MotionFamily::eUnreal4
                        || route_.family == MotionFamily::eUnreal5;
    negative_ = {!unreal, !unreal};
    if (!jitter_.found) next_ = count_ = 0;
  }

  bool MatchPeriod(uint32_t base, uint32_t floats, const Camera& current, Camera* previous) noexcept {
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
      x &= std::abs(dx - camera.jitterX) <= TOLERANCE;
      minus_x &= std::abs(dx + camera.jitterX) <= TOLERANCE;
      y &= std::abs(dy - camera.jitterY) <= TOLERANCE;
      minus_y &= std::abs(dy + camera.jitterY) <= TOLERANCE;
      if ((!x && !minus_x) || (!y && !minus_y)) return false;
    }
    if (x == minus_x || y == minus_y) return false;
    negative_ = {minus_x, minus_y};
    return true;
  }

  // MFG Unlocker ReadView: ViewToClip minus ViewToClipNoAA supplies the
  // phase even when ClipToPrevClip is absent. Check TemporalAAJitter's
  // previous offset where the view exposes it.
  bool ReadUnreal(const float* values, SceneCameraEvidence* result, std::optional<bool> reversed) noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (route_.family != MotionFamily::eUnreal4
        || route_.view.floats < policy::kUnrealViewBytes / sizeof(float)) return false;
    const auto prior = std::exchange(unreal_, policy::UnrealView{});
    policy::SceneRegion region;
    if (!policy::UnrealViewRegion(values, route_.view.floats, route_.width, route_.height, region)
        || region.part || region.x || region.y) return false;
    auto location = prior;
    const auto rows = route_.view.floats / 4;
    if (!location.found && (unreal_phase_.Known() || unreal_camera_.Known())) {
      const auto projection = (unreal_phase_.Known() ? unreal_phase_.words[0] : unreal_camera_.words[0]);
      if (rows >= 8 && projection <= rows - 8) {
        location.found = location.withoutOffset = true;
        location.projection = static_cast<int>(projection);
        const auto& [origin, jitter] = unreal_camera_.words;
        if (unreal_camera_.Known() && origin == projection && jitter >= projection + 12 && jitter < rows) {
          location.jitterRow = static_cast<int>(jitter);
        }
      }
    }
    auto view = policy::ReadUnrealView(values, route_.view.floats, route_.width, route_.height, location);
    if (location.found && (!view.found || (location.jitterRow >= 0 && view.jitterRow < 0))) {
      view = policy::ReadUnrealView(values, route_.view.floats, route_.width, route_.height);
    }
    if (!view.found || !view.withoutOffset) return false;
    unreal_ = view;
    if (!prior.found) {
      unreal_phase_.Observe({static_cast<uint32_t>(view.projection)}, false);
      if (view.cameraKnown) {
        unreal_camera_.Observe({static_cast<uint32_t>(view.projection), static_cast<uint32_t>(view.jitterRow)}, false);
      }
    }
    if (!result->continuous || !prior.found) return true;
    if (view.projection != prior.projection || (prior.jitterRow >= 0 && view.jitterRow != prior.jitterRow)
        || (view.jitterRow >= 0 && (!policy::SameBits(values[4 * view.jitterRow + 2], prior.clipX)
                                 || !policy::SameBits(values[4 * view.jitterRow + 3], prior.clipY)))) {
      result->image_history = false;
      return true;
    }
    result->phase_known = true;
    unreal_phase_.Observe({static_cast<uint32_t>(view.projection)}, true);
    result->jitter_x = view.pixelsX;
    result->jitter_y = view.pixelsY;
    result->previous_jitter_x = prior.pixelsX;
    result->previous_jitter_y = prior.pixelsY;
    if (!reversed.has_value() || !view.cameraKnown || view.cameraRow < 0) return true;
    const auto* matrix = values + 4 * view.cameraRow;
    if (matrix[15] <= 1.e-6f) return true;
    std::copy_n(view.camera, result->clip_to_previous.size(), result->clip_to_previous.begin());
    for (unsigned i = 0; i < 16; ++i) {
      result->clip_to_previous_full[4 * (i % 4) + i / 4] = double(matrix[i]) / matrix[15];
    }
    result->camera_pair = true;
    unreal_camera_.Observe({static_cast<uint32_t>(view.projection), static_cast<uint32_t>(view.jitterRow)}, true);
    // ReadUnrealView matched both projections. The normalized depth
    // consumer uses near-one D and the camera without raster displacement.
    const auto* projection = policy::UnrealMatrix(values, route_.view.floats, view.projection + 4);
    if (*reversed && projection && projection[11] == 1.f && projection[10] <= 0.f && projection[14] > 0.f) {
      DirectX::XMFLOAT4X4 transform;
      std::memcpy(&transform, matrix, sizeof(transform));
      const auto determinant = DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(DirectX::XMLoadFloat4x4(&transform)));
      if (std::isfinite(determinant) && determinant > 0.f) {
        auto& pair = result->unreal.emplace();
        std::copy_n(projection, pair.projection.size(), pair.projection.begin());
        std::copy_n(matrix, pair.clip_to_previous.size(), pair.clip_to_previous.begin());
      }
    }
    return true;
  }

  // MFG Unlocker PredictGameJitter and FrameJitterLocked. Learn has
  // already checked the repeating sequence on the actual adjacent rows.
  // Generic engines sample at location minus offset. Unreal stores the
  // raster displacement. The producer applies the row-orientation flip.
  void ReadPhase(SceneCameraEvidence* result) noexcept {
    const auto read = [&](uint32_t back, float& x, float& y) {
      const auto* pair = Before(back) + jitter_.index;
      x = (negative_[0] ? -1.f : 1.f) * pair[0] * jitter_.scaleX;
      y = (negative_[1] ? -1.f : 1.f) * pair[1] * jitter_.scaleY;
      return std::abs(x) < 1.f && std::abs(y) < 1.f;
    };
    result->phase_known = read(0, result->jitter_x, result->jitter_y)
                          && read(1, result->previous_jitter_x, result->previous_jitter_y);
  }

  void Resolve(SceneCameraEvidence* result, bool direction_known) noexcept {
    namespace policy = ::scene_feed::live_policy;
    Camera current, previous;
    uint32_t slot = 0;
    bool phase = jitter_.found;
    if (projection_position_.Known() && count_ >= 2) {
      const auto& [binding, offset, form, columns] = projection_position_.words;
      const auto floats = (binding == 0 ? route_.globals.floats : route_.view.floats);
      const auto base = (binding == 0 ? 0u : GLOBALS);
      if (binding < 2 && form <= static_cast<uint32_t>(policy::CameraForm::eProjectionView)
          && columns <= 1 && offset < floats && !(offset % 4)) {
        const auto kind = static_cast<policy::CameraForm>(form);
        const auto at = [&](uint32_t back) {
          return policy::SceneCameraAt(Before(back) + base, floats, offset, columns != 0,
                                       route_.width, route_.height, kind);
        };
        const auto candidate = at(0);
        if (candidate.found && !candidate.turnOnly && policy::SquarePixels(candidate)) {
          if (projection_position_.Direct()) {
            previous = at(1);
            if (previous.found && !previous.turnOnly && policy::SquarePixels(previous)) {
              current = candidate;
              if (jitter_.found && !direct_phase_) {
                Camera adjacent;
                phase = count_ >= jitter_.period && MatchPeriod(base, floats, candidate, &adjacent);
              }
            }
          } else if (jitter_.found && count_ >= jitter_.period && MatchPeriod(base, floats, candidate, &previous)) {
            current = candidate;
          }
        }
        slot = binding;
      }
    }
    if (!current.found && (!jitter_.found || count_ < jitter_.period)) {
      if (jitter_.found) {
        ReadPhase(result);
      }
      return;
    }
    bool saw_projection = current.found;
    const auto inspect = [&](uint32_t base, uint32_t floats) {
      Camera candidates[4];
      const auto count = policy::FindSceneCameras(Before(0) + base, floats, route_.width, route_.height,
                                                 candidates, static_cast<uint32_t>(std::size(candidates)));
      saw_projection |= count != 0;
      // At the pass there are no per-camera draw counts to break a tie.
      if (count == std::size(candidates)) return false;
      for (uint32_t i = 0; i < count; ++i) {
        Camera prior;
        if (!MatchPeriod(base, floats, candidates[i], &prior)) continue;
        if (current.found && (!policy::SameSceneCamera(current, candidates[i])
                              || !policy::SameSceneCamera(previous, prior))) return false;
        current = candidates[i];
        previous = prior;
        slot = (base == 0 ? 0u : 1u);
      }
      return true;
    };
    const bool unambiguous = current.found || (inspect(0, route_.globals.floats) && inspect(GLOBALS, route_.view.floats));
    if (!saw_projection) {
      ReadPhase(result);
      return;
    }
    float turn[3];
    if (!unambiguous || !current.found || !policy::CameraTurn(previous, current, turn)) {
      if (route_.globals.floats && route_.view.floats) result->image_history = false;
      return;
    }
    if (phase && direct_phase_) {
      // The two live readers can disagree even when an old offset still
      // contains plausible numbers. Keep the camera and reopen only phase.
      ReadPhase(result);
      if (!result->phase_known || std::abs(result->jitter_x - current.jitterX) > TOLERANCE
          || std::abs(result->jitter_y - current.jitterY) > TOLERANCE
          || std::abs(result->previous_jitter_x - previous.jitterX) > TOLERANCE
          || std::abs(result->previous_jitter_y - previous.jitterY) > TOLERANCE) {
        direct_phase_ = phase = result->phase_known = false;
        result->jitter = jitter_ = {};
      }
    }
    if (phase) {
      result->phase_known = true;
      result->jitter_x = current.jitterX;
      result->jitter_y = current.jitterY;
      result->previous_jitter_x = previous.jitterX;
      result->previous_jitter_y = previous.jitterY;
    }
    double inverse[16];
    if (!direction_known || !policy::CameraClipToPrevClip(previous, current, result->clip_to_previous.data())
        || !policy::Invert4(current.viewProjection, inverse)) return;
    auto& full = result->clip_to_previous_full;
    policy::Multiply4(previous.viewProjection, inverse, full.data());
    result->camera_pair = full[15] > 1.e-9 && std::ranges::all_of(full, [](double v) { return std::isfinite(v); });
    if (result->camera_pair) {
      projection_position_.Observe({slot, current.offset, static_cast<uint32_t>(current.form), current.columns}, true);
    }
  }

 public:
  void Reset() noexcept { *this = {}; }

  SceneCameraEvidence Observe(const Pass& pass, const Resources& resources,
                              ID3D11DeviceContext* context = nullptr,
                              std::optional<bool> attachment_reversed = {}) noexcept {
    const auto& frame = pass.frame;
    const auto& graph = pass.graph;
    const auto& shader = pass.shader;
    const auto invalid = [&] {
      Reset();
      return SceneCameraEvidence{};
    };
    if (!frame.sequence || !frame.epoch || !frame.width || !frame.height || !pass.qpc
        || !graph.temporal || !graph.accepted || !graph.layout || !shader.reflected || !shader.generation
        || !graph.width || !graph.height || pass.compute != resources.constants_compute
        || pass.input_count > pass.inputs.size() || pass.output_count > pass.outputs.size()
        || graph.history >= pass.input_count || graph.output >= pass.output_count || graph.color >= pass.input_count
        || (graph.depth != UINT32_MAX && graph.depth >= pass.input_count) || graph.motion >= pass.input_count) return invalid();
    const auto& history = pass.inputs[graph.history];
    const auto& output = pass.outputs[graph.output];
    const auto* depth = graph.depth < pass.input_count ? &pass.inputs[graph.depth] : nullptr;
    const auto& motion = pass.inputs[graph.motion];
    const auto& picture = pass.inputs[graph.color];
    const auto offset = internal::RespawnPass(pass, resources);
    if (!history.id || !output.id || history.id == output.id || !motion.id
        || history.width != output.width || history.height != output.height
        || (graph.stretch != Stretch::RESAMPLE && (output.width != frame.width || output.height != frame.height))
        || (depth && (!depth->id || depth->id == motion.id || depth->width != picture.width || depth->height != picture.height))
        || (!graph.part && (picture.width != graph.width || picture.height != graph.height))) return invalid();

    Route route{frame.epoch, shader.generation, graph.layout, depth ? depth->id : 0,
                offset.found ? offset.partWidth : graph.width, offset.found ? offset.partHeight : graph.height,
                frame.width, frame.height, pass.compute, graph.reversed,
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
    // Motion targets can alternate independently of the linked color
    // history. Their encodings are tracked by the image audit.
    // Losing the depth binding does not break the color history.
    // Keep actual conflicts between two observed bindings distinct.
    auto previous = route_;
    if (!route.depth || !previous.depth) previous.depth = route.depth;
    if (!route.reversed || !previous.reversed) previous.reversed = route.reversed;
    auto images = route;
    images.globals = previous.globals;
    images.view = previous.view;
    // The displayed output and its history can be separate MRTs, or the
    // engine can copy the history before the next call.
    result.image_history = images == previous && sequence_ + 1 == frame.sequence && qpc_ < pass.qpc
                           && (output_ == history.id || graph.traced_history);
    result.continuous = result.image_history && readable && route == previous;
    route_ = route;
    if (!result.continuous) {
      unreal_ = {};
      respawn_ = {};
      jitter_ = remembered_ = {};
      direct_phase_ = false;
      count_ = next_ = 0;
    }
    sequence_ = frame.sequence;
    output_ = output.id;
    qpc_ = pass.qpc;
    if (!readable) {
      EnginePhase(context, pass, resources, result);
      return result;
    }
    if (frame.family == MotionFamily::eRespawn) {
      if (!offset.found || motion.format != DXGI_FORMAT_R16G16_FLOAT) return invalid();
      result.history_frames = count_ = std::min(FRAMES, count_ + 1);
      if (result.continuous && respawn_.found) {
        // The pass samples at location minus offset. Nexus reports raster
        // displacement, not the positive offset passed to the decoder.
        result.phase_known = true;
        result.jitter_x = -offset.offsetX * offset.partWidth;
        result.jitter_y = -offset.offsetY * offset.partHeight;
        result.previous_jitter_x = -respawn_.offsetX * respawn_.partWidth;
        result.previous_jitter_y = -respawn_.offsetY * respawn_.partHeight;
      }
      respawn_ = offset;
      return result;
    }
    if (database::Ready() && (!result.continuous || !phase_position_.key.method)) {
      // Describe.shape contains the binding/format relationships only.
      // Shader generation, frame sequence and resource identities are local.
      const auto layout = database::Layout({graph.layout, shader.crc32, shader.size, pass.compute,
          shader.globals_registers, shader.view_registers, static_cast<uint32_t>(frame.family)});
      phase_position_.Select({.api = database::Api::DX11, .field = database::Field::JITTER,
                              .layout = layout, .method = "jitter.pass"});
      projection_position_.Select({.api = database::Api::DX11, .field = database::Field::CAMERA,
                                   .layout = layout, .method = "camera.pass"});
      if (frame.family == MotionFamily::eUnreal4) {
        unreal_phase_.Select({.api = database::Api::DX11, .field = database::Field::JITTER,
                              .layout = layout, .method = "jitter.unreal"});
        unreal_camera_.Select({.api = database::Api::DX11, .field = database::Field::CAMERA,
                               .layout = layout, .method = "camera.unreal"});
      }
      if (phase_position_.Known()) {
        const auto& [slot, index, period, unit, invert_x, invert_y] = phase_position_.words;
        const auto floats = (slot == 0 ? route.globals.floats : route.view.floats);
        if (slot < 2 && index < floats && index + 1 < floats && index % 4 != 3 && invert_x <= 1 && invert_y <= 1
            && period >= ::scene_feed::live_policy::kMinGameJitterPeriod && period <= FRAMES / 2 && unit <= 2) {
          const float scale = (unit == 2 ? .5f : 1.f);
          remembered_ = {.found = true, .index = (slot ? GLOBALS + index : index), .period = period,
                         .scaleX = (unit ? route.width * scale : 1.f), .scaleY = (unit ? route.height * scale : 1.f),
                         .unit = (unit == 0 ? "pixels" : (unit == 1 ? "uv" : "clip"))};
          direct_phase_ = phase_position_.Direct();
          negative_ = {invert_x != 0, invert_y != 0};
        }
      }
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
    // The depth picker can supply the current raw Z convention when
    // this temporal shader does not sample depth. It does not own the
    // shader's motion or color history and may come and go independently.
    const auto reversed = graph.reversed ? graph.reversed : attachment_reversed;
    if (ReadUnreal(row + GLOBALS, &result, reversed)) {
      jitter_ = remembered_ = {};
      direct_phase_ = false;
      return result;
    }
    // A changed typed layout cannot seed the generic periodicity check.
    if (typed_view) {
      next_ = count_ = 0;
      return {};
    }
    Learn(row);
    result.jitter = jitter_;
    if (jitter_.found || projection_position_.Direct()) {
      Resolve(&result, reversed.has_value());
    }
    if (jitter_.found && phase_position_.key.method) {
      const auto index = jitter_.index;
      const auto unit = (std::strcmp(jitter_.unit, "pixels") == 0 ? 0u : (std::strcmp(jitter_.unit, "uv") == 0 ? 1u : 2u));
      phase_position_.Observe({index >= GLOBALS, (index >= GLOBALS ? index - GLOBALS : index), jitter_.period,
                               unit, negative_[0], negative_[1]}, result.phase_known);
      if (!direct_phase_ && result.phase_known && phase_position_.Direct()) {
        remembered_ = jitter_;
        direct_phase_ = true;
      }
    }
    EnginePhase(context, pass, resources, result);
    return result;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11
