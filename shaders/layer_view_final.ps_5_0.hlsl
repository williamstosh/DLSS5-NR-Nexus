/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "layer_view_color.hlsli"

#ifdef RENODX_VULKAN
[[vk::binding(0, 0)]] Texture2D<float4> preview;
struct Mapping {
  float2 outputSize;
  float opacity;
  uint encoding;
  float4 preserve;
};
[[vk::push_constant]] ConstantBuffer<Mapping> mapping;
#define outputSize mapping.outputSize
#define opacity mapping.opacity
#define encoding mapping.encoding
#define preserve mapping.preserve
#else
Texture2D<float4> preview : register(t0);
cbuffer Mapping : register(b0) {
  float2 outputSize;
  float opacity;
  uint encoding;
  float4 preserve; // actual GUI window (normalized); empty when hidden
};
#endif

float4 main(float4 pixel : SV_Position) : SV_Target {
  float2 uv = saturate(pixel.xy / outputSize);
  if (all(uv >= preserve.xy) && all(uv < preserve.zw)) return 0.0;
  uint width, height;
  preview.GetDimensions(width, height);
  // Existing private diagnostic image uses sRGB display values, not the
  // input model's color transfer. Sample only that image and premultiply.
  float2 coord = uv * float2(width, height) - 0.5;
  int2 lo = int2(floor(coord));
  int2 hi = lo + 1;
  int2 limit = int2(width, height) - 1;
  float2 t = frac(coord);
  float4 a = preview.Load(int3(clamp(lo,0,limit),0));
  float4 b = preview.Load(int3(clamp(int2(hi.x,lo.y),0,limit),0));
  float4 c = preview.Load(int3(clamp(int2(lo.x,hi.y),0,limit),0));
  float4 d = preview.Load(int3(clamp(hi,0,limit),0));
  float4 sampled = lerp(lerp(a,b,t.x),lerp(c,d,t.x),t.y);
  float alpha = saturate(sampled.a * opacity);
  float3 rgb = (encoding == 3u) ? SrgbToLinear(sampled.rgb) : EncodeViewColour(sampled.rgb, encoding);
  return float4(rgb * alpha, alpha);
}
