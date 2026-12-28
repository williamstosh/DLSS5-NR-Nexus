/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define NR_NEXUS_DX12_RASTER
#include "temporal_native_dlaa_transfer.hlsli"

static const uint VIEWPORT_SHIFTED = 128u;

Texture2D<float4> Original : register(t0);
Texture2D<float2> Motion : register(t1);
Texture2D<float> Depth : register(t2);
RWTexture2D<float4> PreparedColor : register(u0);
RWTexture2D<float2> PreparedMotion : register(u1);
RWTexture2D<float> PreparedDepth : register(u2);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint2 pixel = id.xy;
  if (any(pixel >= active_size)) return;
  // MFG Unlocker edge_lines.h: keep the last row and column stable when
  // a fractional viewport leaves a border undrawn. The existing conversion
  // can clamp all three samples without modifying the game's resources.
  const bool shifted = (flags & VIEWPORT_SHIFTED) != 0;
  const uint2 last = active_size - min(active_size, 2u);
  const uint2 source_pixel = (shifted ? min(pixel, last) : pixel) + active_origin;
  if ((flags & PREPARE_COLOR) != 0) {
    float4 color = Original.Load(int3(source_pixel, 0));
    if ((flags & SRGB_INPUT) != 0) color.rgb = EncodeSrgb(color.rgb);
    color.rgb = (color.rgb - code_black) / code_range;
    // HDR10 stays BT.2020; only replace PQ coding by linear 80-nit units.
    if ((flags & PQ) != 0) color.rgb = DecodePq(color.rgb);
    if ((flags & LDR) != 0) color.rgb = saturate(color.rgb);
    PreparedColor[pixel] = color;
  }
  if ((flags & EXPAND_GUIDES) != 0) {
    // Pick both guides from the same surface sample, never mix opposite sides
    // of a depth edge. The motion values stay in original-source UV units.
    const uint2 mapped = GuidePixel(source_pixel);
    const uint2 guide_pixel = shifted ? min(mapped, guide_size - min(guide_size, 2u)) : mapped;
    PreparedMotion[pixel] = Motion.Load(int3(guide_pixel, 0)) + raster_delta;
    PreparedDepth[pixel] = Depth.Load(int3(guide_pixel, 0));
  }
}
