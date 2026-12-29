/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Temporal-pass observations adapted from MFG Unlocker's live_d3d11.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
// Projection and jitter conventions adapted from dlss-addons and styx2-upscaler.
// Copyright (c) 2026 Gabarsolon and MasterBerkay. See THIRD_PARTY_NOTICES.md.
// Column-vector reprojection adapted from grb-dlss (Copyright (c) 2026 Umair Bin Mohammad, MIT).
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
#include <string_view>
#include <utility>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_rule_position.hpp"
#include "scene_dunia_dx11.hpp"
#include "scene_engine_runtime.hpp"
#include "scene_inputs_dx11.hpp"
#include "scene_family_dx11.hpp"
#include "scene_motion_evidence_dx11.hpp"
#include "scene_program.hpp"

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
  // Row-major, column vectors and raw device depth. Empty for XYW-only inputs.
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
  // Some velocity encodings contain only the current raster displacement.
  bool current_phase_known = false;
};

namespace internal {

// Only live values from the immediately preceding image belong here.
// Program bindings retain byte positions, never phases or transforms.
struct ProgramCamera {
  using Phase = std::array<float, 2>;
  using Matrix = std::array<double, 16>;
  std::shared_ptr<const database::program::Bindings> source;
  std::optional<Phase> phase;
  std::optional<Matrix> projection;
  std::optional<uint32_t> counter;

  // Convert native row-vector transforms to the column-vector layout used
  // by the shared camera solver. Some inverse VPs already use columns.
  static bool MatrixAt(const PassConstants& data, const database::program::Binding& binding,
                       uint32_t word, bool transpose, Matrix* output) noexcept {
    std::array<float, 16> values;
    if (!data.Read(binding, word, &values)) return false;
    for (uint32_t i = 0; i < values.size(); ++i) {
      if (!std::isfinite(values[i])) return false;
      (*output)[transpose ? 4 * (i % 4) + i / 4 : i] = values[i];
    }
    return true;
  }

  // Watch Dogs recovers a view ray from UV and divides by d - A. Keep
  // that division homogeneous so the usual XYW solver can consume it.
  static bool ViewRay(const PassConstants& data, const database::program::Binding& binding,
                      Matrix* transform) noexcept {
    namespace policy = ::scene_feed::live_policy;
    std::array<float, 8> view_xy, previous_xy;
    std::array<float, 4> view_z, previous_w;
    std::array<float, 6> parameters;
    if (!data.Read(binding, 1, &view_xy) || !data.Read(binding, 2, &previous_xy)
        || !data.ReadAt(binding.slot, binding.words[1] + 32, &view_z)
        || !data.ReadAt(binding.slot, binding.words[2] + 48, &previous_w)
        || !data.ReadAt(binding.words[3], binding.words[4], &parameters)) return false;
    const auto [x, y, u, v, a, b] = parameters;
    if (!b || !std::isfinite(b)) return false;
    const Matrix ray{.5 * x, 0, 0, .5 * x + u, 0, -.5 * y, 0, .5 * y + v,
                     0, 0, 0, -1, 0, 0, 1. / b, -double(a) / b};
    Matrix world{}, previous{}, inverse;
    std::ranges::copy(view_xy, world.begin());
    std::ranges::copy(view_z, world.begin() + 8);
    world[15] = 1.;
    std::ranges::copy(previous_xy, previous.begin());
    std::ranges::copy(previous_w, previous.begin() + 12);
    policy::Multiply4(world.data(), ray.data(), inverse.data());
    policy::Multiply4(previous.data(), inverse.data(), transform->data());
    return true;
  }

  void ReadPhase(const PassConstants& data, const database::program::Binding& binding,
                 uint32_t width, uint32_t height, SceneCameraEvidence* evidence) noexcept {
    namespace policy = ::scene_feed::live_policy;
    auto previous = std::exchange(phase, std::nullopt);
    const std::string_view value = binding.value;
    if (!binding.Direct() || binding.method != "shader.cbv" || value.size() < 3) return;
    const auto units = value.substr(0, value.size() - 2);
    Phase scale{1.f, 1.f};
    if (units == "uv") {
      scale = {float(width), float(height)};
    } else if (units == "ndc" || units == "inverse-vp") {
      scale = {width * .5f, height * .5f};
    } else if (units == "half-pixels") {
      scale = {.5f, .5f};
    } else if (units != "pixels") {
      return;
    }
    for (size_t i = 0; i < 2; ++i) {
      const char sign = value[units.size() + i];
      if (sign == '-') {
        scale[i] = -scale[i];
      } else if (sign != '+') {
        return;
      }
    }
    const auto pixels = [&](Phase* sample) {
      (*sample)[0] *= scale[0];
      (*sample)[1] *= scale[1];
      return std::abs((*sample)[0]) <= 1.f && std::abs((*sample)[1]) <= 1.f;
    };
    Phase current;
    if (units == "inverse-vp") {
      // Gabarsolon's NFS layout: reproject the jittered centre ray through
      // the stable projection at device Z = 0.5.
      Matrix jittered, stable, vp, shift;
      if (binding.count != 3 || !MatrixAt(data, binding, 1, false, &jittered)
          || !MatrixAt(data, binding, 2, false, &stable) || !policy::Invert4(stable.data(), vp.data())) return;
      policy::Multiply4(vp.data(), jittered.data(), shift.data());
      const double w = .5 * shift[14] + shift[15];
      if (!std::isfinite(w) || !w) return;
      current = {float(-(.5 * shift[2] + shift[3]) / w), float(-(.5 * shift[6] + shift[7]) / w)};
    } else if (binding.count == 2) {
      if (!data.Read(binding, 1, &current)) return;
    } else if (binding.count == 3 || binding.count == 5) {
      if (!data.Read(binding, 1, &current[0]) || !data.Read(binding, 2, &current[1])) return;
      Phase prior;
      if (binding.count == 5 && data.Read(binding, 3, &prior[0]) && data.Read(binding, 4, &prior[1])
          && pixels(&prior)) {
        previous = prior;
      }
    } else {
      return;
    }
    if (!pixels(&current)) return;
    phase = current;
    evidence->current_phase_known = true;
    evidence->jitter_x = current[0];
    evidence->jitter_y = current[1];
    if (!previous || !evidence->image_history) return;
    evidence->phase_known = true;
    evidence->previous_jitter_x = (*previous)[0];
    evidence->previous_jitter_y = (*previous)[1];
  }

  bool ReadCamera(const PassConstants& data, const database::program::Bindings& program,
                  uint32_t width, uint32_t height, bool direction_known, SceneCameraEvidence* evidence) noexcept {
    namespace policy = ::scene_feed::live_policy;
    const auto prior = std::exchange(projection, std::nullopt);
    const auto& binding = program.Get(database::Field::CAMERA);
    if (!binding.Direct() || binding.method != "shader.cbv") return false;
    const auto& value = binding.value;
    Matrix current, previous, inverse, transform;
    if (value == "clip-to-prev" && binding.count == 2) {
      if (!MatrixAt(data, binding, 1, true, &transform)) return false;
    } else if (value == "view-ray-prev-xyw" && binding.count == 5) {
      if (!ViewRay(data, binding, &transform)) return false;
    } else if (value == "vp-prev-column-jittered" && binding.count == 5) {
      // Both GRB view-projections carry their own jitter. Rebase each
      // view onto the current stable projection, using adjacent frames.
      Matrix lens, inverse_lens;
      std::array<float, 3> eye;
      if (!data.Read(binding, 4, &eye) || eye == std::array<float, 3>{}
          || !std::ranges::all_of(eye, [](float x) { return std::isfinite(x); })
          || !MatrixAt(data, binding, 3, false, &lens) || !policy::Invert4(lens.data(), inverse_lens.data())
          || !MatrixAt(data, binding, 1, false, &current)) return false;
      lens[2] = lens[6] = 0.;
      const auto stable = [&](const Matrix& from, const Matrix& vp) {
        Matrix correction, result;
        policy::Multiply4(lens.data(), from.data(), correction.data());
        policy::Multiply4(correction.data(), vp.data(), result.data());
        return result;
      };
      if (!policy::Invert4(stable(inverse_lens, current).data(), inverse.data())) return false;
      projection = inverse_lens;
      if (!prior || !evidence->image_history) return true;
      if (!MatrixAt(data, binding, 2, false, &previous)) return false;
      policy::Multiply4(stable(*prior, previous).data(), inverse.data(), transform.data());
    } else if ((value == "inverse-vp" || value == "vp") && binding.count == 2) {
      if (!MatrixAt(data, binding, 1, value == "vp", &current)) return false;
      if (value == "inverse-vp") {
        if (!policy::Invert4(current.data(), previous.data())) return false;
        projection = previous;
        inverse = current;
      } else {
        if (!policy::Invert4(current.data(), inverse.data())) return false;
        projection = current;
      }
      if (!prior || !evidence->image_history) return true;
      policy::Multiply4(prior->data(), inverse.data(), transform.data());
    } else if (value == "vp-prev" && binding.count == 3) {
      // SceneInfo pairs a jittered row-vector VP and a stable previous VP.
      if (program.Get(database::Field::JITTER).Direct() && !evidence->current_phase_known) return false;
      if (!MatrixAt(data, binding, 1, true, &current) || !MatrixAt(data, binding, 2, true, &previous)) return false;
      if (evidence->current_phase_known) {
        for (uint32_t i = 0; i < 4; ++i) {
          current[i] -= 2. * evidence->jitter_x / width * current[12 + i];
          current[4 + i] += 2. * evidence->jitter_y / height * current[12 + i];
        }
      }
      if (!policy::Invert4(current.data(), inverse.data())) return false;
      policy::Multiply4(previous.data(), inverse.data(), transform.data());
    } else if (value == "clip-world-prev" && binding.count == 5) {
      // UE4 translated-world matrices include both jitter offsets. Apply
      // the origin change homogeneously so directions at infinity stay directions.
      std::array<float, 3> before, now;
      if (!MatrixAt(data, binding, 1, true, &inverse) || !MatrixAt(data, binding, 2, true, &previous)
          || !data.Read(binding, 3, &before) || !data.Read(binding, 4, &now)) return false;
      if (!evidence->phase_known) return !evidence->image_history;
      for (uint32_t i = 0; i < 4; ++i) {
        inverse[4 * i + 3] += 2. * evidence->jitter_x / width * inverse[4 * i]
                              - 2. * evidence->jitter_y / height * inverse[4 * i + 1];
        previous[i] -= 2. * evidence->previous_jitter_x / width * previous[12 + i];
        previous[4 + i] += 2. * evidence->previous_jitter_y / height * previous[12 + i];
      }
      for (uint32_t i = 0; i < 3; ++i) {
        const double delta = double(before[i]) - now[i];
        for (uint32_t j = 0; j < 4; ++j) {
          inverse[4 * i + j] += delta * inverse[12 + j];
        }
      }
      policy::Multiply4(previous.data(), inverse.data(), transform.data());
    } else {
      return false;
    }
    if (!evidence->image_history || !direction_known) return true;
    if (!(transform[15] > 1.e-9)) return false;
    std::array<float, 16> rows;
    for (uint32_t i = 0; i < rows.size(); ++i) {
      rows[4 * (i % 4) + i / 4] = static_cast<float>(transform[i] / transform[15]);
    }
    if (!policy::UnrealCamera(rows.data(), evidence->clip_to_previous.data())) return false;
    if (value != "view-ray-prev-xyw") {
      for (uint32_t i = 0; i < rows.size(); ++i) {
        evidence->clip_to_previous_full[i] = transform[i] / transform[15];
      }
    }
    evidence->camera_pair = true;
    return true;
  }
};

}  // namespace internal

class SceneCameraHistory {
  using Camera = ::scene_feed::live_policy::SceneCamera;
  using Jitter = ::scene_feed::live_policy::GameJitterFind;
  static constexpr uint32_t FRAMES = 160;
  static constexpr float TOLERANCE = 0.01f;  // float32 projection precision in render pixels
  static constexpr uint32_t GLOBALS = sizeof(Resources::globals) / sizeof(float);
  static constexpr uint32_t STRIDE = GLOBALS + sizeof(Resources::view) / sizeof(float);
  static_assert(GLOBALS % 4 == 0 && STRIDE % 4 == 0);

  struct Route {
    uint64_t epoch, shader, layout, depth;
    uint32_t width, height, output_width, output_height;
    bool compute;
    std::optional<bool> reversed;
    internal::PassConstants::Range globals, view;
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
  internal::ProgramCamera program_camera_;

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
      if (!result->current_phase_known) {
        unreal_phase_.Observe({static_cast<uint32_t>(view.projection)}, false);
      }
      if (view.cameraKnown && !result->camera_pair) {
        unreal_camera_.Observe({static_cast<uint32_t>(view.projection), static_cast<uint32_t>(view.jitterRow)}, false);
      }
    }
    if (!result->continuous || !prior.found) return true;
    if (view.projection != prior.projection || (prior.jitterRow >= 0 && view.jitterRow != prior.jitterRow)
        || (view.jitterRow >= 0 && (!policy::SameBits(values[4 * view.jitterRow + 2], prior.clipX)
                                 || !policy::SameBits(values[4 * view.jitterRow + 3], prior.clipY)))) {
      if (!result->camera_pair && !result->current_phase_known) result->image_history = false;
      return true;
    }
    if (!result->current_phase_known) {
      result->phase_known = true;
      unreal_phase_.Observe({static_cast<uint32_t>(view.projection)}, true);
      result->jitter_x = view.pixelsX;
      result->jitter_y = view.pixelsY;
      result->previous_jitter_x = prior.pixelsX;
      result->previous_jitter_y = prior.pixelsY;
    }
    if (result->camera_pair || !reversed.has_value() || !view.cameraKnown || view.cameraRow < 0) return true;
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
    const auto matches = [&](uint32_t base, uint32_t floats, const Camera& candidate, Camera* prior) {
      if (!result->current_phase_known) {
        return jitter_.found && count_ >= jitter_.period && MatchPeriod(base, floats, candidate, prior);
      }
      // A known pixel pair need not repeat. Compare the missing camera
      // against the two actual phases, without running a period finder.
      if (!result->phase_known || count_ < 2 || candidate.turnOnly || !policy::SquarePixels(candidate)) return false;
      *prior = policy::SceneCameraAt(Before(1) + base, floats, candidate.offset, candidate.columns,
                                     route_.width, route_.height, candidate.form);
      return prior->found && !prior->turnOnly && policy::SquarePixels(*prior)
             && std::abs(result->jitter_x - candidate.jitterX) <= TOLERANCE
             && std::abs(result->jitter_y - candidate.jitterY) <= TOLERANCE
             && std::abs(result->previous_jitter_x - prior->jitterX) <= TOLERANCE
             && std::abs(result->previous_jitter_y - prior->jitterY) <= TOLERANCE;
    };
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
          } else if (matches(base, floats, candidate, &previous)) {
            current = candidate;
          }
        }
        slot = binding;
      }
    }
    if (!current.found && (result->current_phase_known ? count_ < FRAMES : (!jitter_.found || count_ < jitter_.period))) {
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
        if (!matches(base, floats, candidates[i], &prior)) continue;
        if (current.found && (!policy::SameSceneCamera(current, candidates[i])
                              || !policy::SameSceneCamera(previous, prior))) return false;
        current = candidates[i];
        previous = prior;
        slot = (base == 0 ? 0u : 1u);
      }
      return true;
    };
    const bool unambiguous = current.found || (inspect(0, route_.globals.floats) && inspect(GLOBALS, route_.view.floats));
    if (result->current_phase_known && (!current.found || !unambiguous)) {
      next_ = count_ = 0;
      return;
    }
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

    const internal::PassConstants data(pass, resources);
    Route route{frame.epoch, shader.generation, graph.layout, depth ? depth->id : 0,
                offset.found ? offset.partWidth : graph.width, offset.found ? offset.partHeight : graph.height,
                frame.width, frame.height, pass.compute, graph.reversed, data.globals, data.view, frame.family};
    const auto program = (resources.constant_program ? resources.constant_program : database::program::Read(shader.program));
    // Two registers can bind overlapping ranges of the same buffer. One
    // projection seen at both registers cannot verify its own jitter.
    const bool overlap = route.globals.floats && route.view.floats && resources.globals_buffer
                         && resources.globals_buffer.Get() == resources.view_buffer.Get()
                         && route.globals.offset < route.view.offset + route.view.floats * sizeof(float)
                         && route.view.offset < route.globals.offset + route.globals.floats * sizeof(float);
    if (!program && overlap) return invalid();
    const bool readable = !overlap && (route.globals.floats || route.view.floats);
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
    // The depth picker can supply the current raw Z convention when
    // this temporal shader does not sample depth. It does not own the
    // shader's motion or color history and may come and go independently.
    const auto reversed = (graph.reversed ? graph.reversed : attachment_reversed);
    bool addressed_camera = false;
    if (program_camera_.source != program || !result.image_history) {
      // A catalog refresh may change units or matrix conventions while
      // the shader and color history remain exactly the same.
      program_camera_ = {.source = program};
    }
    if (program) {
      const auto& reset = program->Get(database::Field::RESET);
      const auto last = std::exchange(program_camera_.counter, std::nullopt);
      if (reset.value == "flag") {
        float value;
        if (data.Read(reset, 1, &value) && std::isfinite(value) && value != 0) {
          result.image_history = false;
        }
      } else if (reset.value == "counter" || reset.value == "zero-flag") {
        uint32_t value;
        if (data.Read(reset, 1, &value)) {
          if (!value || (reset.value == "counter" && last && value < *last)) {
            result.image_history = false;
          }
          if (reset.value == "counter") {
            program_camera_.counter = value;
          }
        }
      }
      program_camera_.ReadPhase(data, program->Get(database::Field::JITTER), route.width, route.height, &result);
      if (result.current_phase_known) creation_.reset();
      addressed_camera = program_camera_.ReadCamera(data, *program, route.width, route.height,
                                                    reversed.has_value(), &result);
    }
    result.continuous = result.image_history && readable && route == previous;
    route_ = route;
    if (!result.continuous) {
      unreal_ = {};
      respawn_ = {};
      jitter_ = remembered_ = {};
      direct_phase_ = false;
      count_ = next_ = 0;
      if (result.current_phase_known && phase_position_.key.method) {
        phase_position_ = {};
        unreal_phase_ = {};
      }
      if (addressed_camera && projection_position_.key.method) {
        projection_position_ = {};
        unreal_camera_ = {};
      }
    }
    sequence_ = frame.sequence;
    output_ = output.id;
    qpc_ = pass.qpc;
    if (result.phase_known || result.camera_pair) {
      result.continuous = true;
    }
    if (!readable || (addressed_camera && result.current_phase_known)) {
      if (!result.current_phase_known) {
        EnginePhase(context, pass, resources, result);
      }
      next_ = count_ = 0;
      unreal_ = {};
      jitter_ = remembered_ = {};
      direct_phase_ = false;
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
    if (database::Ready() && (!result.continuous || (!result.current_phase_known && !phase_position_.key.method)
                              || (!addressed_camera && !projection_position_.key.method))) {
      // Describe.shape contains the binding/format relationships only.
      // Shader generation, frame sequence and resource identities are local.
      const auto layout = database::Layout({graph.layout, shader.crc32, shader.size, pass.compute,
          shader.globals_registers, shader.view_registers, static_cast<uint32_t>(frame.family)});
      if (!result.current_phase_known) {
        phase_position_.Select({.api = database::Api::DX11, .field = database::Field::JITTER,
                                .layout = layout, .method = "jitter.pass"});
        if (frame.family == MotionFamily::eUnreal4) {
          unreal_phase_.Select({.api = database::Api::DX11, .field = database::Field::JITTER,
                                .layout = layout, .method = "jitter.unreal"});
        }
      }
      if (!addressed_camera) {
        projection_position_.Select({.api = database::Api::DX11, .field = database::Field::CAMERA,
                                     .layout = layout, .method = "camera.pass"});
        if (frame.family == MotionFamily::eUnreal4) {
          unreal_camera_.Select({.api = database::Api::DX11, .field = database::Field::CAMERA,
                                 .layout = layout, .method = "camera.unreal"});
        }
      }
      if (!result.current_phase_known && phase_position_.Known()) {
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
    if (!rows_) return result;
    auto* row = rows_.get() + next_ * STRIDE;
    std::fill_n(row, STRIDE, std::numeric_limits<float>::quiet_NaN());
    std::memcpy(row, resources.globals.data(), route.globals.floats * sizeof(float));
    std::memcpy(row + GLOBALS, resources.view.data(), route.view.floats * sizeof(float));
    next_ = (next_ + 1) % FRAMES;
    count_ = std::min(FRAMES, count_ + 1);
    result.history_frames = count_;
    const bool typed_view = unreal_.found;
    if (ReadUnreal(row + GLOBALS, &result, reversed)) {
      jitter_ = remembered_ = {};
      direct_phase_ = false;
      return result;
    }
    // A changed typed layout cannot seed the generic periodicity check.
    if (typed_view) {
      next_ = count_ = 0;
      if (result.current_phase_known || addressed_camera) return result;
      return {};
    }
    if (result.current_phase_known) {
      jitter_ = remembered_ = {};
      direct_phase_ = false;
      Resolve(&result, reversed.has_value());
      return result;
    }
    Learn(row);
    result.jitter = jitter_;
    if (addressed_camera && jitter_.found) {
      ReadPhase(&result);
    } else if (!addressed_camera && (jitter_.found || projection_position_.Direct())) {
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
