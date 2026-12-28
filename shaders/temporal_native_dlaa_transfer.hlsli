/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
cbuffer Settings : register(b0) {
  uint2 active_size, active_origin;
  uint2 source_size, guide_size;
  uint flags;
  float code_black, code_range;
  uint reserved;
#ifdef NR_NEXUS_DX12_RASTER
  float2 raster_delta;
#endif
}

static const uint PREPARE_COLOR = 1u;
static const uint EXPAND_GUIDES = 2u;
static const uint PQ = 4u;
static const uint SRGB_INPUT = 8u;
static const uint SRGB_OUTPUT = 16u;
static const uint AMD_CURRENT_ONLY = 32u;
static const uint LDR = 64u;

uint2 GuidePixel(uint2 source_pixel) {
  const float2 uv = (float2(source_pixel) + 0.5) / float2(source_size);
  return min(uint2(uv * float2(guide_size)), guide_size - 1u);
}

float3 DecodePq(float3 encoded) {
  const float3 signal = pow(saturate(encoded), 1.0 / 78.84375);
  return 125.0 * pow(max(signal - 0.8359375, 0.0) / (18.8515625 - 18.6875 * signal), 1.0 / 0.1593017578125);
}

float3 EncodePq(float3 linear_rgb) {
  const float3 signal = pow(saturate(linear_rgb / 125.0), 0.1593017578125);
  return pow((0.8359375 + 18.8515625 * signal) / (1.0 + 18.6875 * signal), 78.84375);
}

float3 DecodeSrgb(float3 encoded) {
  encoded = saturate(encoded);
  return lerp(encoded / 12.92, pow((encoded + 0.055) / 1.055, 2.4), step(0.04045, encoded));
}

float3 EncodeSrgb(float3 linear_rgb) {
  linear_rgb = saturate(linear_rgb);
  return lerp(12.92 * linear_rgb, 1.055 * pow(linear_rgb, 1.0 / 2.4) - 0.055, step(0.0031308, linear_rgb));
}
