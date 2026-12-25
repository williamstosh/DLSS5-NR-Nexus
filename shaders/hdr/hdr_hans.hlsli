/*
 * Adapted from RenoFXHAnS.fxh, Copyright (c) 2026 Carlos Lopez.
 * SPDX-License-Identifier: MIT. See third_party/renofx/LICENSE.
 */
#include "hdr_common.hlsli"

#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Analysis : register(u0);

// Upstream uses a 24-pixel radius at source resolution. The four separable
// passes alternate between two half-size surfaces. Re-evaluating features in
// the last pass avoids keeping an additional image alive across the filters.
static const int RADIUS = 12;
static const uint TILE_EXTENT = 8 + 2 * RADIUS;
#if HANS_HORIZONTAL
// A 32-texel row puts the next eight lanes on the same shared-memory
// banks. Offset each row by one group width for the horizontal taps.
static const uint ROW_PADDING = 8;
static const uint ROW_STRIDE = TILE_EXTENT + ROW_PADDING;
groupshared float3 Tile[8 * ROW_STRIDE];
#else
groupshared float3 Tile[8 * TILE_EXTENT];
#endif

float3 Features(float2 uv) {
  const float3 scene = LinearSdr(Source.SampleLevel(LinearClamp, uv, 0).rgb);
  const float3 analysis = pow(scene, 1.0 / 2.2);
  return float3(min(analysis.r, min(analysis.g, analysis.b)),
                Luminance(analysis),
                max(analysis.r, max(analysis.g, analysis.b)));
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint3 pixel : SV_DispatchThreadID) {
  uint2 size;
  Analysis.GetDimensions(size.x, size.y);
  const uint lane = thread.y * 8 + thread.x;
  [unroll]
  for (uint i = 0; i < 4; ++i) {
    const uint index = lane + i * 64;
#if HANS_HORIZONTAL
    const uint cell = index + (index / TILE_EXTENT) * ROW_PADDING;
    const int2 offset = int2(index % TILE_EXTENT, index / TILE_EXTENT) - int2(RADIUS, 0);
#else
    const uint cell = index;
    const int2 offset = int2(index % 8, index / 8) - int2(0, RADIUS);
#endif
    const int2 sample_pixel = clamp(int2(group.xy * 8) + offset, 0, int2(size) - 1);
#if HANS_HORIZONTAL && !HANS_DILATE
    Tile[cell] = Features((float2(sample_pixel) + 0.5) / float2(size));
#else
    Tile[cell] = Auxiliary.Load(int3(sample_pixel, 0)).rgb;
#endif
  }
  GroupMemoryBarrierWithGroupSync();
  if (any(pixel.xy >= size)) return;

  float3 filtered = 0.0;
  [unroll]
  for (uint tap = 0; tap <= uint(2 * RADIUS); ++tap) {
#if HANS_HORIZONTAL
    const float3 value = Tile[thread.y * ROW_STRIDE + thread.x + tap];
#else
    const float3 value = Tile[lane + tap * 8];
#endif
#if HANS_DILATE
    filtered = max(filtered, value);
#else
    filtered += value;
#endif
  }
#if !HANS_DILATE
  filtered /= 2 * RADIUS + 1;
#endif
#if HANS_DILATE && !HANS_HORIZONTAL
  const float3 features = Features((float2(pixel.xy) + 0.5) / float2(size));
  const float3 local_contrast = max(features - filtered, 0.0);
  const float3 maps = features / (1.0 + exp(-20.0 * (local_contrast - 0.25)));
  Analysis[pixel.xy] = float4(max(maps.r, max(maps.g, maps.b)), maps);
#else
  Analysis[pixel.xy] = float4(filtered, 1.0);
#endif
}
