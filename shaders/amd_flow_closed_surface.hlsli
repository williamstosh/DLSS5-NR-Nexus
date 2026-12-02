/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#ifndef NR_NEXUS_AMD_CONTOUR_VALIDATION_HLSLI
#define NR_NEXUS_AMD_CONTOUR_VALIDATION_HLSLI

// Include amd_flow_contour_gate.hlsli first for the shared coordinates and depth test.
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

#if defined(NR_NEXUS_AMD_FLOW_HQ)
bool TryHqClosedSurface(uint3 packed, float2 anchor_uv, float2 uv, float2 texel, float4 centers,
                        float native_depth, float3 center, float3 current_patch[4], float2 regular,
                        out float2 motion, out float error) {
  motion = regular;
  error = 0.0;
  if (mode != 1 || has_native_motion != 0 || packed.x == 0u) return false;
  const float2 candidate = f16tof32(uint2(packed.y & 0xffffu, packed.y >> 16u));
  if (length((candidate - regular) / texel) <= 1.0) return false;
  const float3 reference = CurrentSource.SampleLevel(LinearClamp, anchor_uv, 0).rgb;
  if (SurfaceColorPenalty(center, reference) > 0.065) return false;
  if (has_native_depth != 0) {
    const float depth = NativeDepth.SampleLevel(LinearClamp, anchor_uv * depth_view.xy + depth_view.zw, 0);
    const float depth_limit = 0.08 * max(0.01, max(abs(depth), abs(native_depth)));
    if (abs(depth - native_depth) > depth_limit) return false;
  }

  // Each consuming pixel must still support both axes on the anchor's surface.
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

  // The incumbent must fail at least one of the measured silhouette edges.
  [unroll] for (uint side = 0; side < 4; ++side) {
    if ((packed.x & (1u << side)) == 0) continue;
    const uint distance = (packed.z >> (8u * side)) & 0xffu;
    const float2 outward = HqClosedDirection(side, texel);
    const float2 outside = anchor_uv + distance * outward;
    if (!HqClosedPreviousEdge(outside + regular, outward, centers, reference)) {
      motion = candidate;
      return true;
    }
  }
  return false;
}
#endif

#endif
