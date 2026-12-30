/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "temporal_native_dlaa_transfer.hlsli"

Texture2D<float4> Dlaa : register(t0);
Texture2D<float> Confidence : register(t1);
// Vulkan's own resolve has no clean auxiliary layer or sampler.
#if !defined(__spirv__)
Texture2D<float4> CurrentScene : register(t2);
SamplerState LinearClamp : register(s0);
static const uint LAYERED_COLOR = 256u;

float4 CurrentOrDiscard(float2 position) {
  if ((flags & LAYERED_COLOR) == 0) discard;
  // Same UV stretch as the Carrier fallback, without the interface. At
  // 1:1 this addresses the original texel center.
  float3 color = CurrentScene.SampleLevel(LinearClamp, position / float2(source_size), 0).rgb;
  if ((flags & SRGB_INPUT) != 0 && (flags & SRGB_OUTPUT) == 0) color = EncodeSrgb(color);
  if ((flags & SRGB_INPUT) == 0 && (flags & SRGB_OUTPUT) != 0) color = DecodeSrgb(color);
  return float4(color, 0.0);
}
#endif

float4 main(float4 position : SV_Position) : SV_Target {
  const uint2 source_pixel = uint2(position.xy);
  if ((flags & AMD_CURRENT_ONLY) != 0) {
    // Only signed current-only evidence preserves source here. Unknown or
    // merely low confidence is not an AMD current-only conflict.
    const float confidence = Confidence.Load(int3(GuidePixel(source_pixel), 0));
#if defined(__spirv__)
    if (confidence < 0.0) discard;
#else
    if (confidence < 0.0) return CurrentOrDiscard(position.xy);
#endif
  }
  float3 color = Dlaa.Load(int3(source_pixel - active_origin, 0)).rgb;
#if defined(__spirv__)
  if (!all(isfinite(color))) discard;
#else
  if (!all(isfinite(color))) return CurrentOrDiscard(position.xy);
#endif
  if ((flags & PQ) != 0) color = EncodePq(color);
  color = color * code_range + code_black;
  if ((flags & SRGB_OUTPUT) != 0) color = DecodeSrgb(color);
  // The PSO writes RGB only. The original target's alpha is untouched.
  return float4(color, 0.0);
}
