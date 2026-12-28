/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_camera.hpp"

namespace renodx::addons::dlss5::bridge {

// One history per application output. The caller supplies the actual pair
// observed by Temporal Guides, not the preceding mailbox or generated Present.
struct CameraHistory {
  SceneProjection previous;
  uint64_t sequence = 0;
  bool previous_turn_only = false, turn_known = false;

  // SceneMotionDx12 samples the original Z. The composer and AuditCS
  // convert forward Z and the matching transform together in their own path.
  bool AdvanceRaw(const SceneProjection& camera, uint64_t current, uint64_t reference,
                  float (&coefficients)[11], bool turn_only = false, float* turn = nullptr) noexcept {
    const bool placed = !std::exchange(previous_turn_only, turn_only) && !turn_only;
    turn_known = false;
    const auto last = std::exchange(previous, camera);
    const auto prior = std::exchange(sequence, current);
    if (!reference || reference != prior || !camera || !last) return false;

    namespace policy = ::scene_feed::live_policy;
    policy::SceneCamera before{.found = true}, now{.found = true};
    std::ranges::copy(last.world_to_clip, before.viewProjection);
    std::ranges::copy(camera.world_to_clip, now.viewProjection);
    if (turn) turn_known = policy::CameraTurn(before, now, turn);
    // A view centred on the origin provides a rotation for SolveCS, not
    // a camera displacement. Keep the full clip transform independent.
    if (!placed) return false;
    return policy::CameraClipToPrevClip(before, now, coefficients);
  }

  // Carrier and resolved depth planes already contain near-one Z. Mirror
  // the transform only when sampling a different Z domain from the source.
  bool Advance(const SceneProjection& camera, bool same_z, uint64_t current, uint64_t reference,
               float (&coefficients)[11], bool turn_only = false, float* turn = nullptr) noexcept {
    return AdvanceRaw(camera, current, reference, coefficients, turn_only, turn)
        && (same_z || ::scene_feed::live_policy::MirrorCameraDepth(coefficients, coefficients));
  }
};

}  // namespace renodx::addons::dlss5::bridge
