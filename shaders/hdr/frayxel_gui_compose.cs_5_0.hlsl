/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "host_gui_domain.hlsli"

Texture2D<float4> scene : register(t0);
Texture2D<float4> ui : register(t1);
RWTexture2D<float4> target : register(u0);
cbuffer Params : register(b0) {
  uint width, height, premultiplied, target_encoding;
};

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= width || id.y >= height) return;
  const float4 base = scene.Load(int3(id.xy, 0));
  const float4 layer = ui.Load(int3(id.xy, 0));
  if (target_encoding != 0) {
    target[id.xy] = ComposeHostGuiHdr(base, layer, target_encoding);
  } else {
    const float alpha = saturate(layer.a);
    target[id.xy] = float4(base.rgb * (1.f - alpha) + layer.rgb * (premultiplied ? 1.f : alpha), base.a);
  }
}
