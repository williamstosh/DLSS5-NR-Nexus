/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// A current surface can share a contour candidate within one guide tile. Each pixel verifies the match.
groupshared uint hq_closed_mask;
groupshared float2 hq_closed_motion;
groupshared float4 hq_closed_surface;
groupshared float2 hq_closed_outside[4];

float2 HqClosedDirection(uint side, float2 texel) {
  const float2 axis = (side < 2 ? float2(texel.x, 0.0) : float2(0.0, texel.y));
  return ((side & 1u) != 0 ? axis : -axis);
}

bool HqClosedInBounds(float2 uv, float4 centers) {
  return all(uv >= centers.xy) && all(uv <= centers.zw);
}

bool HqClosedCurrentInside(float2 uv, float3 reference, float native_depth) {
  const float3 color = CurrentSource.SampleLevel(LinearClamp, uv, 0).rgb;
  if (SurfaceColorPenalty(reference, color) > 0.065) return false;
  return has_native_depth == 0 || HqSameDepth(native_depth, uv);
}

bool HqClosedPreviousInside(float2 uv, float3 reference) {
  return SurfaceColorPenalty(reference, PreviousSource.SampleLevel(LinearClamp, uv, 0).rgb) <= 0.065;
}

bool HqClosedPreviousEdge(float2 outside, float2 outward, float4 centers, float3 reference) {
  const float2 inside = outside - outward;
  return HqClosedInBounds(outside, centers) && HqClosedInBounds(inside, centers)
      && HqClosedPreviousInside(inside, reference) && !HqClosedPreviousInside(outside, reference);
}

float HqClosedPhotoResidual(float3 current, float3 previous) {
  const float scale = max(0.1, dot(abs(current), 1.0 / 3.0));
  return dot(abs(current - previous), 1.0 / 3.0) / scale;
}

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

void PrepareHqClosedSurface(float2 uv, float2 texel) {
  const float4 centers = float4(source_visible.zw + 0.5 * texel, source_visible.zw + source_visible.xy - 0.5 * texel);
  if (!HqClosedInBounds(uv, centers)) return;
  const float2 cell_pixels = 8.0 * source_visible.xy / (float2(analysis_width, analysis_height) * texel);
  // Reuse the existing wider source-context ceiling. The signed match window
  // is one finest cell, bounded by the short-silhouette search envelope.
  const int2 reach = int2(min(64.0, ceil(5.0 * cell_pixels)));
  const int2 limit = int2(min(16.0, ceil(cell_pixels)));
  const float3 reference = CurrentSource.SampleLevel(LinearClamp, uv, 0).rgb;
  const float depth = (has_native_depth != 0 ? NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0) : 0.0);
  uint mask = 0;
  [unroll] for (uint side = 0; side < 4; ++side) {
    const float2 far_uv = uv + HqClosedDirection(side, texel) * (side < 2 ? reach.x : reach.y);
    if (HqClosedInBounds(far_uv, centers) && !HqClosedCurrentInside(far_uv, reference, depth)) {
      mask |= 1u << side;
    }
  }
  // Opposite sides on one axis disallow one-sided edge matching. The other
  // axis supplies motion that a single edge cannot constrain.
  if (countbits(mask) < 3u) return;

  int4 distances = 0;
  float2 outside_uv[4];
  [unroll] for (uint side = 0; side < 4; ++side) {
    outside_uv[side] = uv;
    if ((mask & (1u << side)) == 0) continue;
    const float2 outward = HqClosedDirection(side, texel);
    int inside = 0;
    int outside = (side < 2 ? reach.x : reach.y);
    [loop] while (outside - inside > 1) {
      const int middle = (inside + outside) / 2;
      if (HqClosedCurrentInside(uv + middle * outward, reference, depth)) {
        inside = middle;
      } else {
        outside = middle;
      }
    }
    const float2 confirm_outside = uv + (outside + 1) * outward;
    if (!HqClosedInBounds(confirm_outside, centers) || HqClosedCurrentInside(confirm_outside, reference, depth)
        || !HqClosedCurrentInside(uv + (inside / 2) * outward, reference, depth)) return;
    distances[side] = outside;
    outside_uv[side] = uv + outside * outward;
  }
  const bool wide_x = (mask & 3u) == 3u && distances.x + distances.y - 1 >= cell_pixels.x;
  const bool wide_y = (mask & 12u) == 12u && distances.z + distances.w - 1 >= cell_pixels.y;
  if (!wide_x && !wide_y) return;

  const uint x_side = ((mask & 1u) != 0 ? 0u : 1u);
  const uint y_side = ((mask & 4u) != 0 ? 2u : 3u);
  int dx, dy;
  if (!FindHqClosedPreviousCrossing(outside_uv[x_side], HqClosedDirection(x_side, texel), limit.x, centers, reference, dx)
      || !FindHqClosedPreviousCrossing(outside_uv[y_side], HqClosedDirection(y_side, texel), limit.y, centers, reference, dy)) return;
  const float2 signed_pixels = float2((x_side == 0u ? -dx : dx), (y_side == 2u ? -dy : dy));
  const float2 stored = f16tof32(f32tof16(signed_pixels * texel));
  if (!HqClosedInBounds(uv + stored, centers)) return;
  const float3 old = PreviousSource.SampleLevel(LinearClamp, uv + stored, 0).rgb;
  if (HqClosedPhotoResidual(reference, old) > 0.035) return;
  [unroll] for (uint side = 0; side < 4; ++side) {
    if ((mask & (1u << side)) == 0) continue;
    if (!HqClosedPreviousEdge(outside_uv[side] + stored, HqClosedDirection(side, texel), centers, reference)) return;
    hq_closed_outside[side] = outside_uv[side];
  }
  hq_closed_motion = stored;
  hq_closed_surface = float4(reference, depth);
  hq_closed_mask = mask;
}

bool TryHqClosedSurface(float2 uv, float2 texel, float4 centers, float native_depth, float3 center,
                        float3 current_patch[4], float2 regular, out float2 motion, out float error) {
  motion = regular;
  error = 0.0;
  if (mode != 1 || has_native_motion != 0 || hq_closed_mask == 0) return false;
  const float2 candidate = hq_closed_motion;
  const float depth = hq_closed_surface.a;
  const float depth_limit = 0.08 * max(0.01, max(abs(depth), abs(native_depth)));
  if (length((candidate - regular) / texel) <= 1.0 || SurfaceColorPenalty(center, hq_closed_surface.rgb) > 0.065
      || (has_native_depth != 0 && abs(depth - native_depth) > depth_limit)) return false;

  // Validate at the consuming pixel, including both axes. A neighboring
  // pixel can share the group candidate only on the same current surface.
  const float2 old_uv = uv + candidate;
  if (!HqClosedInBounds(old_uv, centers)) return false;
  const float3 old_center = PreviousSource.SampleLevel(LinearClamp, old_uv, 0).rgb;
  error = HqClosedPhotoResidual(center, old_center);
  if (error > 0.035 || SurfaceColorPenalty(center, old_center) > 0.065) return false;
  [unroll] for (uint side = 0; side < 4; ++side) {
    const float2 local_offset = 4.0 * HqClosedDirection(side, texel);
    const float3 current = center + current_patch[side];
    if (!HqClosedInBounds(uv + local_offset, centers) || !HqClosedInBounds(old_uv + local_offset, centers)
        || SurfaceColorPenalty(center, current) > 0.065) return false;
    if (has_native_depth != 0 && !HqSameDepth(native_depth, uv + local_offset)) return false;
    const float3 old = PreviousSource.SampleLevel(LinearClamp, old_uv + local_offset, 0).rgb;
    const float residual = HqClosedPhotoResidual(current, old);
    if (residual > 0.035 || SurfaceColorPenalty(current, old) > 0.065) return false;
    error = max(error, residual);
  }

  // The source-color patch alone can tie on a repeating surface. Require a
  // measured silhouette that the incumbent cannot also explain.
  [unroll] for (uint side = 0; side < 4; ++side) {
    if ((hq_closed_mask & (1u << side)) == 0) continue;
    if (!HqClosedPreviousEdge(hq_closed_outside[side] + regular, HqClosedDirection(side, texel), centers, hq_closed_surface.rgb)) {
      motion = candidate;
      return true;
    }
  }
  return false;
}
