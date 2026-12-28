// SPDX-License-Identifier: MIT
// CameraCost from MFG Unlocker compose.hlsl, Copyright (c) 2026 Michael Robles.
// The application depth and camera coefficients both use near-one Z.
RWTexture2D<uint> coverageOut : register(u2);

// GameCameraCS and Predict with the game's 11 coefficients passed
// directly through b0. Both callers use previous UV minus current UV.
bool SceneCameraMotion(uint2 at, float depth, out float2 delta) {
  const float2 ndc = Ndc(at);
  const float4 here = float4(ndc, depth, 1.0);
  const float w = dot(gameCamera[2].xyz, here.xyz) + 1.0;
  const float2 previous = float2(dot(gameCamera[0], here), dot(gameCamera[1], here)) / max(w, 1e-4);
  // The observed transforms have already removed the raster offsets.
  delta = (previous - ndc) * float2(0.5, -0.5);
  return w > 1e-4 && all(abs(delta) <= 65504);
}

float NormalizedDepth(float raw) {
  return flips.w != 0u ? raw : 1.0 - raw;
}

void StoreSceneDepth(uint2 at, float raw) {
  bool valid = raw >= 0 && raw <= 1;
  float depth = valid ? NormalizedDepth(raw) : 0;
  depthOut[at] = depth;
  if (modes.x != 2u) return;
  float2 delta;
  valid = SceneCameraMotion(at, depth, delta) && valid;
  motionOut[at] = valid ? delta : 0;
  coverageOut[at] = valid ? 1u : 0u;
}
