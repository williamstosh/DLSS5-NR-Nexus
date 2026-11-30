/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "temporal_native_dlaa_transfer.hlsli"

#if defined(__spirv__)
#define VK_DLAA_STORAGE [[vk::image_format("unknown")]]
#else
#define VK_DLAA_STORAGE
#endif

Texture2D<float4> Original : register(t0);
Texture2D<float2> Motion : register(t1);
Texture2D<float> Depth : register(t2);
VK_DLAA_STORAGE RWTexture2D<float4> PreparedColor : register(u0);
VK_DLAA_STORAGE RWTexture2D<float4> PreparedMotion : register(u1);
VK_DLAA_STORAGE RWTexture2D<float4> PreparedDepth : register(u2);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint2 pixel = id.xy;
  if (any(pixel >= active_size)) return;
  const uint2 source_pixel = pixel + active_origin;
  if ((flags & PREPARE_COLOR) != 0) {
    float4 color = Original.Load(int3(source_pixel, 0));
    if ((flags & SRGB_INPUT) != 0) color.rgb = EncodeSrgb(color.rgb);
    color.rgb = (color.rgb - code_black) / code_range;
    if ((flags & PQ) != 0) color.rgb = DecodePq(color.rgb);
    if ((flags & LDR) != 0) color.rgb = saturate(color.rgb);
    PreparedColor[pixel] = color;
  }
  if ((flags & EXPAND_GUIDES) != 0) {
    const uint2 guide_pixel = GuidePixel(source_pixel);
    PreparedMotion[pixel] = float4(Motion.Load(int3(guide_pixel, 0)), 0.0, 0.0);
    PreparedDepth[pixel] = Depth.Load(int3(guide_pixel, 0)).xxxx;
  }
}
