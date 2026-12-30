// SPDX-License-Identifier: MIT AND LicenseRef-Luma-NonCommercial
// Adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
#include "scene_audit_phase.hlsli"
#include "../third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl"
#include "scene_depth_camera.hlsli"

groupshared uint nativeCount, cameraCount;

// ComposeCS writes pixel displacements and optionally fills holes with a
// camera estimate. The Nexus consumer needs UVs and a separate validity map.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
  const bool inside = all(id.xy < sizes.xy);
  float z = 0;
  if (modes.x != 0u && inside) {
    [branch] if (modes.y == 0u && truth.x != 0u) {
      // Packed W conversion adapted from Luma Framework BL2TPS_MotionVectorFill,
      // Copyright (c) 2024+ Filippo Tarpini. This portion is non-commercial.
      // See ../database/sources/luma-license.md. Only the signed-square encoding
      // switches scale at the segment boundary. Positive values include far geometry.
      const uint2 pixel = Matching(id.xy, sizes.xy, sizes.zw) + origins.xy;
      const float4 plane = sceneVelocity.Load(int3(pixel, 0));
      const float value = truth.x == 3u ? plane.x : plane.w;
      const float w = truth.x == 2u ? sqrt(abs(value)) * (value > 0 ? 8192.0 : 32.0) : value;
      const bool valid = isfinite(value) && (truth.x == 2u || w > 0);
      z = valid ? saturate(decode.x + decode.y / max(w, 1e-4)) : -1;
    } else {
      z = SceneDepthAt(id.xy);
    }
  }
  if (modes.y != 0u) {
    uint source = 0u;
    if (inside) {
      float2 stored = StoredAt(id.xy);
      float2 raw = Moved(stored, decode.xy, decode.zw, modes.z >> 1u);
      float2 delta = raw - (AUDIT_REMOVE_PHASE ? AUDIT_JITTER_UV : 0);
      const bool empty = !AUDIT_DENSE_VELOCITY && StoredEmpty(stored);
      if (!empty && all(abs(raw) < 1.0) && all(abs(delta) < 1.0)) {
        source = 2u;
      } else if (empty && modes.x >= 3u && z >= 0 && z <= 1) {
        // ComposeCS fills the game's unwritten locations with its
        // unjittered camera. Never remove its raster phase a second time.
        // The native TAA matrix (4) consumes the bound depth directly.
        if (SceneCameraMotion(id.xy, modes.x == 4u ? z : NormalizedDepth(z), delta) && all(abs(delta) < 1.0)) {
          source = 1u;
        }
      }
      motionOut[id.xy] = source != 0u ? delta : 0;
      coverageOut[id.xy] = source;
    }
    // Only a nonzero ticket requests CPU counts. The whole group takes
    // this branch together, including empty lanes on the boundary.
    [branch] if (AUDIT_RECEIPT_TAG != 0u) {
      if (index == 0u) nativeCount = cameraCount = 0;
      GroupMemoryBarrierWithGroupSync();
      if (source == 2u) InterlockedAdd(nativeCount, 1u);
      else if (source == 1u) InterlockedAdd(cameraCount, 1u);
      GroupMemoryBarrierWithGroupSync();
      if (index == 0u) {
        uint was;
        sums.InterlockedAdd(0u, nativeCount, was);
        if (cameraCount != 0u) sums.InterlockedAdd(8u, cameraCount, was);
        if (all(id.xy == 0u)) sums.Store(4, AUDIT_RECEIPT_TAG);
      }
    }
  }
  if (modes.x != 0u && modes.x != 4u && inside) StoreSceneDepth(id.xy, z);
}
