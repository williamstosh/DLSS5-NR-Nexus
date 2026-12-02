/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#ifndef NR_NEXUS_AMD_FLOW_CONTOUR_SOLVE_HLSLI
#define NR_NEXUS_AMD_FLOW_CONTOUR_SOLVE_HLSLI

#include "amd_flow_closed_surface.hlsli"

bool FindHqClosedPreviousCrossing(float2 outside, float2 outward, int limit,
                                 float4 centers, float3 reference, out int offset) {
  offset = 0;
  const float2 first = outside - (limit + 1) * outward;
  const float2 last = outside + limit * outward;
  if (!HqClosedInBounds(first, centers) || !HqClosedInBounds(last, centers)) return false;
  bool inside = HqClosedPreviousInside(first, reference);
  bool found = false;
  [loop] for (int step = -limit; step <= limit; ++step) {
    const bool next = HqClosedPreviousInside(outside + step * outward, reference);
    if (inside && !next) {
      if (found) return false;
      found = true;
      offset = step;
    }
    inside = next;
  }
  return found;
}

uint3 SolveHqContour(HqContourGate gate, float2 uv, float2 texel) {
  if (gate.mask == 0u) return 0u;
  const int2 limit = int2(min(16.0, ceil(gate.cell_pixels)));

  int4 distances = 0;
  float2 outside_uv[4];
  [unroll] for (uint side = 0; side < 4; ++side) {
    outside_uv[side] = uv;
    if ((gate.mask & (1u << side)) == 0) continue;
    const float2 outward = HqClosedDirection(side, texel);
    int inside = 0;
    int outside = (side < 2 ? gate.reach.x : gate.reach.y);
    [loop] while (outside - inside > 1) {
      const int middle = (inside + outside) / 2;
      if (HqClosedCurrentInside(uv + middle * outward, gate.color, gate.depth)) {
        inside = middle;
      } else {
        outside = middle;
      }
    }
    const float2 confirm_outside = uv + (outside + 1) * outward;
    if (!HqClosedInBounds(confirm_outside, gate.centers) || HqClosedCurrentInside(confirm_outside, gate.color, gate.depth)
        || !HqClosedCurrentInside(uv + (inside / 2) * outward, gate.color, gate.depth)) return 0u;
    distances[side] = outside;
    outside_uv[side] = uv + outside * outward;
  }
  const bool wide_x = (gate.mask & 3u) == 3u && distances.x + distances.y - 1 >= gate.cell_pixels.x;
  const bool wide_y = (gate.mask & 12u) == 12u && distances.z + distances.w - 1 >= gate.cell_pixels.y;
  if (!wide_x && !wide_y) return 0u;

  const uint x_side = ((gate.mask & 1u) != 0 ? 0u : 1u);
  const uint y_side = ((gate.mask & 4u) != 0 ? 2u : 3u);
  int dx, dy;
  if (!FindHqClosedPreviousCrossing(outside_uv[x_side], HqClosedDirection(x_side, texel), limit.x, gate.centers, gate.color, dx)
      || !FindHqClosedPreviousCrossing(outside_uv[y_side], HqClosedDirection(y_side, texel), limit.y, gate.centers, gate.color, dy)) return 0u;
  const float2 signed_pixels = float2((x_side == 0u ? -dx : dx), (y_side == 2u ? -dy : dy));
  const uint2 half_motion = f32tof16(signed_pixels * texel);
  const float2 stored = f16tof32(half_motion);
  if (!HqClosedInBounds(uv + stored, gate.centers)) return 0u;
  const float3 old = PreviousSource.SampleLevel(LinearClamp, uv + stored, 0).rgb;
  if (HqClosedPhotoResidual(gate.color, old) > 0.035) return 0u;
  [unroll] for (uint side = 0; side < 4; ++side) {
    if ((gate.mask & (1u << side)) == 0) continue;
    if (!HqClosedPreviousEdge(outside_uv[side] + stored, HqClosedDirection(side, texel), gate.centers, gate.color)) return 0u;
  }

  // X is the low half. Edge bytes are -X, +X, -Y, +Y and are zero for absent sides.
  const uint packed_motion = (half_motion.x & 0xffffu) | (half_motion.y << 16u);
  const uint4 edges = uint4(distances);
  const uint packed_edges = edges.x | (edges.y << 8u) | (edges.z << 16u) | (edges.w << 24u);
  return uint3(gate.mask, packed_motion, packed_edges);
}

#endif
