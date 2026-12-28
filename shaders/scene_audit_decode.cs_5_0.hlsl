// SPDX-License-Identifier: MIT
// Adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
#include "../third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl"
#include "scene_audit_phase.hlsli"
#include "scene_depth_camera.hlsli"

groupshared uint nativeCount, cameraCount;

// ComposeCS writes pixel displacements and optionally fills holes with a
// camera estimate. The Nexus consumer needs UVs and a separate validity map.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
  const bool inside = all(id.xy < sizes.xy);
  const float z = modes.x != 0u && inside ? SceneDepthAt(id.xy) : 0;
  if (modes.y != 0u) {
    if (index == 0u) nativeCount = cameraCount = 0;
    GroupMemoryBarrierWithGroupSync();
    if (inside) {
      float2 stored = StoredAt(id.xy);
      float2 raw = Moved(stored, decode.xy, decode.zw, modes.z >> 1u);
      float2 delta = raw - (AUDIT_REMOVE_PHASE ? AUDIT_JITTER_UV : 0);
      const bool empty = StoredEmpty(stored);
      const bool valid = !empty && all(abs(raw) < 1.0) && all(abs(delta) < 1.0);
      uint source = valid ? 2u : 0u;
      if (valid) {
        InterlockedAdd(nativeCount, 1u);
      } else if (empty && modes.x == 3u && z >= 0 && z <= 1) {
        // ComposeCS fills the game's unwritten locations with its
        // unjittered camera. Never remove its raster phase a second time.
        if (SceneCameraMotion(id.xy, NormalizedDepth(z), delta) && all(abs(delta) < 1.0)) {
          source = 1u;
          InterlockedAdd(cameraCount, 1u);
        }
      }
      motionOut[id.xy] = source != 0u ? delta : 0;
      coverageOut[id.xy] = source;
    }
    // Even the unused lanes of a boundary tile must reach both barriers.
    GroupMemoryBarrierWithGroupSync();
    if (index == 0u) {
      uint was;
      sums.InterlockedAdd(0u, nativeCount, was);
      if (cameraCount != 0u) sums.InterlockedAdd(8u, cameraCount, was);
      if (all(id.xy == 0u)) sums.Store(4, AUDIT_RECEIPT_TAG);
    }
  }
  if (modes.x != 0u && inside) StoreSceneDepth(id.xy, z);
}
