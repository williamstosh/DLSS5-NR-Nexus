/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "temporal_native_dlaa_transfer.hlsli"

Texture2D<float4> Dlaa : register(t0);
Texture2D<float> Confidence : register(t1);

float4 main(float4 position : SV_Position) : SV_Target {
  const uint2 source_pixel = uint2(position.xy);
  if ((flags & AMD_CURRENT_ONLY) != 0) {
    // Only signed current-only evidence preserves source here. Unknown or
    // merely low confidence is not an AMD current-only conflict.
    const float confidence = Confidence.Load(int3(GuidePixel(source_pixel), 0));
    if (confidence < 0.0) discard;
  }
  float3 color = Dlaa.Load(int3(source_pixel - active_origin, 0)).rgb;
  if (!all(isfinite(color))) discard;
  if ((flags & PQ) != 0) color = EncodePq(color);
  color = color * code_range + code_black;
  if ((flags & SRGB_OUTPUT) != 0) color = DecodeSrgb(color);
  // The PSO writes RGB only. The original target's alpha is untouched.
  return float4(color, 0.0);
}
