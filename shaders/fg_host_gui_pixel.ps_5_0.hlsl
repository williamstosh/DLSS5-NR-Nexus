/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
Texture2D<float4> host_gui : register(t0);

float4 main(float4 pixel : SV_Position) : SV_Target {
  return host_gui.Load(int3(uint2(pixel.xy), 0));
}
