/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

cbuffer Settings : register(b0) {
  uint4 active_rect;
  uint2 texture_size;
  uint mode;
  float depth_bias;
}

Texture2D<float> SourceDepth : register(t0);

struct DepthTile {
  uint minimum;
  uint maximum;
  uint known;
  uint unknown;
  uint invalid;
};
RWStructuredBuffer<DepthTile> TileBounds : register(u0);
RWTexture2D<float> DeviceDepth : register(u1);
groupshared DepthTile tiles[64];

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID, uint index : SV_GroupIndex) {
  if (mode == 1) {
    const uint2 pixel = group.xy * 8 + lane.xy;
    if (any(pixel >= texture_size)) return;
    float q = 0.0;
    if (all(pixel >= active_rect.xy) && all(pixel - active_rect.xy < active_rect.zw)) {
      q = SourceDepth.Load(int3(pixel, 0));
      if (q > 0.0) {
        // Keep q = 1 exact. Physical validity is established for the entire
        // active range before dispatch; zero is the existing missing-depth code.
        precise float correction = (q - 1.0) * -depth_bias;
        precise float rebased = q + correction;
        q = rebased;
      }
    }
    DeviceDepth[pixel] = q;
    return;
  }

  DepthTile local = (DepthTile)0;
  local.minimum = 0x7f800000u;
  const uint2 position = group.xy * 32 + lane.xy;
  [unroll]
  for (uint y = 0; y < 32; y += 8) {
    [unroll]
    for (uint x = 0; x < 32; x += 8) {
      const uint2 pixel = position + uint2(x, y);
      if (all(pixel < active_rect.zw)) {
        const uint bits = asuint(SourceDepth.Load(int3(active_rect.xy + pixel, 0)));
        if ((bits & 0x7fffffffu) == 0) {
          local.unknown++;
        } else if (bits <= asuint(1.0)) {
          local.minimum = min(local.minimum, bits);
          local.maximum = max(local.maximum, bits);
          local.known++;
        } else {
          local.invalid++;
        }
      }
    }
  }
  tiles[index] = local;
  GroupMemoryBarrierWithGroupSync();
  [unroll]
  for (uint stride = 32; stride > 0; stride /= 2) {
    if (index < stride) {
      const DepthTile other = tiles[index + stride];
      tiles[index].minimum = min(tiles[index].minimum, other.minimum);
      tiles[index].maximum = max(tiles[index].maximum, other.maximum);
      tiles[index].known += other.known;
      tiles[index].unknown += other.unknown;
      tiles[index].invalid += other.invalid;
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (index == 0) {
    TileBounds[group.y * ((active_rect.z + 31) / 32) + group.x] = tiles[0];
  }
}
