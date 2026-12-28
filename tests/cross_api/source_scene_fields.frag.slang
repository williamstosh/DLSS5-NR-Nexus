/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RENODX_VULKAN 1
#include "../../shaders/vk_binding.hlsli"

PUSH_CONSTANTS(Scene) {
  uint2 extent;
  uint pan;
  uint left;
  uint previousLeft;
  uint moving;
};

void main(float4 position : SV_Position, out float4 color : SV_Target0, out float2 velocity : SV_Target1) {
  uint2 p = uint2(position.xy);
  // Preserve the uploaded source frame stamp and corner witnesses. The
  // velocity attachment starts at zero, including these static overlays.
  if (((p.x < 32 || p.x >= extent.x - 32) && (p.y < 32 || p.y >= extent.y - 32))
      || (p.x >= 40 && p.x < 232 && p.y >= 8 && p.y < 24)) discard;

  // Two independent, non-periodic translating textures and an occluding
  // foreground moving with the real scissor. Positive Y goes down the image.
  int2 delta = p.y < extent.y / 2 ? int2(4, 2) : int2(-6, 4);
  int2 pointOnLayer = int2(p) + int(pan) * delta;
  if (position.z < 0.5) {
    pointOnLayer = int2(p.x - left, p.y);
    delta = int2(int(previousLeft) - int(left), 0);
  }
  uint2 cell = asuint(pointOnLayer) >> 1;
  uint noise = cell.x * 0x219C8975u ^ cell.y * 0xF32119DBu;
  noise ^= noise >> 13;
  noise *= 0x85EBCA6Bu;
  float value = (noise >> 31) != 0 ? 0.9 : 0.1;
  color = float4(value, value, value, 1);
  velocity = moving != 0 ? float2(delta) / float2(extent) : float2(0, 0);
}
