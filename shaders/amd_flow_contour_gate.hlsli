/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

static const uint CONTOUR_RECORDS_OFFSET = 40;

uint HqContourOffset(uint2 tile, uint2 guide_extent) {
  const uint pitch = (guide_extent.x + 7u) / 8u;
  return CONTOUR_RECORDS_OFFSET + 12u * (tile.y * pitch + tile.x);
}

bool HqSameDepth(float reference, float2 uv) {
  const float sample = NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0);
  return abs(reference - sample) <= 0.08 * max(0.01, max(abs(reference), abs(sample)));
}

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

struct HqContourGate {
  float4 centers;
  float3 color;
  float depth;
  float2 cell_pixels;
  int2 reach;
  uint mask;
};

HqContourGate SampleHqContourAnchor(float2 uv, float2 texel, float2 analysis_size) {
  HqContourGate gate = (HqContourGate)0;
  gate.centers = float4(source_visible.zw + 0.5 * texel, source_visible.zw + source_visible.xy - 0.5 * texel);
  if (!HqClosedInBounds(uv, gate.centers)) return gate;

  gate.cell_pixels = 8.0 * source_visible.xy / (analysis_size * texel);
  gate.reach = int2(min(64.0, ceil(5.0 * gate.cell_pixels)));
  gate.color = CurrentSource.SampleLevel(LinearClamp, uv, 0).rgb;
  gate.depth = (has_native_depth != 0 ? NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0) : 0.0);
  return gate;
}

HqContourGate CheckHqContour(float2 uv, float2 texel, float2 analysis_size) {
  HqContourGate gate = SampleHqContourAnchor(uv, texel, analysis_size);
  if (!HqClosedInBounds(uv, gate.centers)) return gate;
  [unroll] for (uint side = 0; side < 4; ++side) {
    const float2 far_uv = uv + HqClosedDirection(side, texel) * (side < 2 ? gate.reach.x : gate.reach.y);
    if (HqClosedInBounds(far_uv, gate.centers) && !HqClosedCurrentInside(far_uv, gate.color, gate.depth)) {
      gate.mask |= 1u << side;
    }
  }
  // Opposite sides constrain one axis, and a third edge constrains the other.
  if (countbits(gate.mask) < 3u) gate.mask = 0;
  return gate;
}
