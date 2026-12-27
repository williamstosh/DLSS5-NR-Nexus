// SPDX-License-Identifier: MIT
// Adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
#include "../third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl"

RWTexture2D<uint> coverageOut : register(u2);

// ComposeCS writes pixel displacements and optionally fills holes with a
// camera estimate. The Nexus consumer needs UVs and a separate validity map.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= sizes.xy)) return;
  if (modes.y != 0u) {
    float2 stored = StoredAt(id.xy);
    float2 delta = Moved(stored, decode.xy, decode.zw, modes.z >> 1u);
    bool valid = !StoredEmpty(stored) && all(abs(delta) < 1.0);
    motionOut[id.xy] = valid ? delta : 0;
    coverageOut[id.xy] = valid ? 2u : 0u;
  }
  if (modes.x != 0u) {
    float depth = SceneDepthAt(id.xy);
    depthOut[id.xy] = (depth >= 0 && depth <= 1) ? (flips.w != 0u ? depth : 1.0 - depth) : 0;
  }
}
