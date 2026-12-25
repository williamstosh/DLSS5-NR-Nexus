/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../codec_math.hlsli"

Texture2D<float4> Source : register(t0);
Texture2D<float4> Auxiliary : register(t1);
SamplerState LinearClamp : register(s0);

cbuffer Hdr : register(b0) {
  uint Mode;
  uint OutputEncoding;
  uint Flags;
  uint Reserved;
  float PeakNits;
  float PaperWhiteNits;
  float HighlightStrength;
  float Saturation;
  float Contrast;
  float HudProtection;
  float HansStrength;
  float Padding;
};

float3 LinearSdr(float3 source) {
  // An sRGB SRV has already decoded the samples in the texture unit.
  if ((Flags & 1u) != 0) return saturate(source);
  if ((Flags & 2u) != 0) return pow(saturate(source), 2.2);
  if ((Flags & 4u) != 0) return pow(saturate(source), 2.4);
  return SrgbDecode(source);
}
