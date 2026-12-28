// SPDX-License-Identifier: MIT
// CameraCost from MFG Unlocker compose.hlsl, Copyright (c) 2026 Michael Robles.
// The application depth and camera coefficients both use near-one Z.
RWTexture2D<uint> coverageOut : register(u2);

void StoreSceneDepth(uint2 at, float raw) {
  bool valid = raw >= 0 && raw <= 1;
  float depth = valid ? (flips.w != 0u ? raw : 1.0 - raw) : 0;
  depthOut[at] = depth;
  if (modes.x != 2u) return;

  const float2 ndc = ((float2(at) + 0.5) / float2(sizes.xy)) * float2(2, -2) + float2(-1, 1);
  const float4 here = float4(ndc, depth, 1.0);
  const float w = dot(gameCamera[2].xyz, here.xyz) + 1.0;
  const float2 previous = float2(dot(gameCamera[0], here), dot(gameCamera[1], here)) / max(w, 1e-4);
  // The observed transforms have already removed the raster offsets.
  const float2 delta = (previous - ndc) * float2(0.5, -0.5);
  valid = valid && w > 1e-4 && all(abs(delta) <= 65504);
  motionOut[at] = valid ? delta : 0;
  coverageOut[at] = valid ? 1u : 0u;
}
