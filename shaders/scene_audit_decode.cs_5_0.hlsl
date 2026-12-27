// SPDX-License-Identifier: MIT
// Adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
#include "../third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl"
#include "scene_audit_phase.hlsli"

RWTexture2D<uint> coverageOut : register(u2);
groupshared uint nativeCount;

// ComposeCS writes pixel displacements and optionally fills holes with a
// camera estimate. The Nexus consumer needs UVs and a separate validity map.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
  if (modes.y != 0u) {
    if (index == 0u) nativeCount = 0;
    GroupMemoryBarrierWithGroupSync();
    if (all(id.xy < sizes.xy)) {
      float2 stored = StoredAt(id.xy);
      float2 raw = Moved(stored, decode.xy, decode.zw, modes.z >> 1u);
      float2 delta = raw - (AUDIT_REMOVE_PHASE ? AUDIT_JITTER_UV : 0);
      bool valid = !StoredEmpty(stored) && all(abs(raw) < 1.0) && all(abs(delta) < 1.0);
      motionOut[id.xy] = valid ? delta : 0;
      coverageOut[id.xy] = valid ? 2u : 0u;
      if (valid) InterlockedAdd(nativeCount, 1u);
    }
    // Even the unused lanes of a boundary tile must reach both barriers.
    GroupMemoryBarrierWithGroupSync();
    if (index == 0u) {
      uint was;
      sums.InterlockedAdd(0u, nativeCount, was);
      if (all(id.xy == 0u)) sums.Store(4, AUDIT_RECEIPT_TAG);
    }
  }
  if (modes.x != 0u && all(id.xy < sizes.xy)) {
    float depth = SceneDepthAt(id.xy);
    depthOut[id.xy] = (depth >= 0 && depth <= 1) ? (flips.w != 0u ? depth : 1.0 - depth) : 0;
  }
}
