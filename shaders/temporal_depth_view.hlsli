/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// A temporal guide may occupy only a subrectangle of a reusable image.
// LinearClamp stops at allocation edges, not at the last active texel.
float2 GuideSampleUV(float2 uv, float4 view, uint2 extent) {
  const float2 half_texel = 0.5 / float2(extent);
  return clamp(uv * view.xy + view.zw, view.zw + half_texel, view.zw + view.xy - half_texel);
}

float2 DepthSampleUV(float2 uv) {
  // A negative height mirrors rows inside the active rectangle. The
  // origin is always its top-left texel. Z convention is independent.
  float4 view = depth_view;
  if (view.y < 0.0) {
    uv.y = 1.0 - uv.y;
    view.y = -view.y;
  }
  if (all(view.xy == 1.0)) return uv + view.zw;
  uint2 size;
  NativeDepth.GetDimensions(size.x, size.y);
  return GuideSampleUV(uv, view, size);
}
