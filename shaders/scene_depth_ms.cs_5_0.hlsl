// SPDX-License-Identifier: MIT
// Adapted from MFG Unlocker, depth.hlsl (READ_MS), Copyright (c) 2026 Michael Robles.
#include "../third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl"

#include "scene_depth_camera.hlsli"

Texture2DMS<float> multisampledDepth : register(t9);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= sizes.xy)) return;

  const int2 pixel = int2(Matching(id.xy, sizes.xy, sizes.zw) + origins.xy);
  uint width, height, samples;
  multisampledDepth.GetDimensions(width, height, samples);
  float depth = multisampledDepth.Load(pixel, 0);
  [loop] for (uint i = 1; i < samples; ++i) {
    float value = multisampledDepth.Load(pixel, i);
    depth = flips.w != 0u ? max(depth, value) : min(depth, value);
  }
  StoreSceneDepth(id.xy, depth);
}
