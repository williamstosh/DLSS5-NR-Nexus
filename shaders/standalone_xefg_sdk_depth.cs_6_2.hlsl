/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

cbuffer Settings : register(b0) {
  uint4 active_rect;
  uint2 texture_size;
  uint mode;
  float depth_parameter;  // Rebase bias (1), near-one flag (2), or relative-to-device scale (3).
  float2 motion_correction;
  float2 reserved;
}

Texture2D<float> SourceDepth : register(t0);
Texture2D<float2> SourceMotion : register(t1);

struct DepthTile {
  uint minimum;
  uint maximum;
  uint known;
  uint unknown;
  uint invalid;
};
RWStructuredBuffer<DepthTile> TileBounds : register(u0);
RWTexture2D<float> DeviceDepth : register(u1);
RWTexture2D<float2> DilatedMotion : register(u2);
groupshared DepthTile tiles[64];

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID, uint index : SV_GroupIndex) {
  if (mode == 4) {
    const uint2 pixel = group.xy * 8 + lane.xy;
    if (any(pixel >= texture_size)) return;
    const float2 source = SourceMotion.Load(int3(pixel, 0));
    const bool active = all(pixel >= active_rect.xy) && all(pixel - active_rect.xy < active_rect.zw);
    DilatedMotion[pixel] = active ? source + motion_correction : source;
    return;
  }

  if (mode == 2) {
    const uint2 pixel = group.xy * 8 + lane.xy;
    if (any(pixel >= texture_size)) return;
    if (any(pixel < active_rect.xy) || any(pixel - active_rect.xy >= active_rect.zw)) {
      DilatedMotion[pixel] = 0.0;
      return;
    }
    const int2 center = int2(pixel);
    const int2 first = int2(active_rect.xy);
    const int2 last = first + int2(active_rect.zw) - 1;
    const float direction = (depth_parameter != 0.0 ? 1.0 : -1.0);
    int2 foreground = center;
    const float depth_center = SourceDepth.Load(int3(center, 0));
    float nearest = (depth_center >= 0.0 && depth_center <= 1.0 ? direction * depth_center : -2.0);
    // Signed comparison preserves the depth ordering in either Z direction.
    // The center wins ties. Clamping the neighborhood keeps letterbox out.
    [unroll]
    for (int y = -1; y <= 1; ++y) {
      [unroll]
      for (int x = -1; x <= 1; ++x) {
        if (x == 0 && y == 0) continue;
        const int2 neighbor = clamp(center + int2(x, y), first, last);
        const float depth = SourceDepth.Load(int3(neighbor, 0));
        const float rank = direction * depth;
        if (depth >= 0.0 && depth <= 1.0 && rank > nearest) {
          nearest = rank;
          foreground = neighbor;
        }
      }
    }
    DilatedMotion[pixel] = SourceMotion.Load(int3(foreground, 0));
    return;
  }

  if (mode == 1 || mode == 3) {
    const uint2 pixel = group.xy * 8 + lane.xy;
    if (any(pixel >= texture_size)) return;
    float depth = 0.0;
    if (all(pixel >= active_rect.xy) && all(pixel - active_rect.xy < active_rect.zw)) {
      const float source = SourceDepth.Load(int3(pixel, 0));
      if (mode == 3) {
        // Shared q=0 means unknown. A saturated q=1 has no recoverable r.
        if (source > 0.0 && source < 1.0) {
          depth = saturate(depth_parameter * (source / (1.0 - source)));
        }
      } else if (source > 0.0) {
        // The caller supplies a projection-compatible depth domain verified
        // over the active rect. Preserve the near endpoint and missing zero.
        // Relative model depth r / (r + 4) cannot enter this affine pass.
        precise float correction = (source - 1.0) * -depth_parameter;
        precise float rebased = source + correction;
        depth = rebased;
      } else {
        depth = source;
      }
    }
    DeviceDepth[pixel] = depth;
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
