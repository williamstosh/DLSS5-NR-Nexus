/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#if defined(SOURCE_DX10)
#define PUSH_CONSTANTS(name) cbuffer name : register(b1)
Texture2D<float4> pixels : register(t0);
#elif defined(SOURCE_DX12)
#define PUSH_CONSTANTS(name) cbuffer name : register(b1)
ByteAddressBuffer pixels : register(t0);
#else
#define RENODX_VULKAN 1
#include "../../shaders/vk_binding.hlsli"
#endif

PUSH_CONSTANTS(Scene) {
  uint2 extent;
  uint pan;
  uint left;
  uint previousLeft;
  uint moving;
#if defined(SOURCE_DX10)
  uint camera;
  uint reversed;
#elif defined(SOURCE_DX12)
  uint pitch;
  uint reversed;
#endif
};

void main(float4 position : SV_Position, out float4 color : SV_Target0, out float2 velocity : SV_Target1) {
  uint2 p = uint2(position.xy);
  // Preserve the uploaded frame stamp and corner witnesses.
  if (((p.x < 32 || p.x >= extent.x - 32) && (p.y < 32 || p.y >= extent.y - 32))
      || (p.x >= 40 && p.x < 232 && p.y >= 8 && p.y < 24)) {
#if defined(SOURCE_DX10)
    color = pixels.Load(int3(p, 0));
    velocity = float2(0, 0);
    return;
#elif defined(SOURCE_DX12)
    uint code = pixels.Load(p.y * pitch + p.x * 4);
    color = float4(uint4(code >> 16, code >> 8, code, code >> 24) & 255u) / 255.0;
    velocity = float2(0, 0);
    return;
#else
    // Vulkan loads the back buffer and clears the second attachment.
    discard;
#endif
  }

  // Two independent, non-periodic translating textures and an occluding
  // foreground moving with the real scissor. Positive Y goes down the image.
  int2 delta = p.y < extent.y / 2 ? int2(4, 2) : int2(-6, 4);
  int2 pointOnLayer = int2(p) + int(pan) * delta;
  bool foreground = position.z < 0.5;
#if defined(SOURCE_DX10) || defined(SOURCE_DX12)
  if (reversed != 0) foreground = !foreground;
#endif
#if defined(SOURCE_DX10)
  if (camera != 0) {
    // Pattern::Draw projects the same translation at z=1 and z=3.
    color = pixels.Load(int3(p, 0));
    float dx = float(int(previousLeft) - int(left)) / (foreground ? 1.0 : 3.0);
    uint marker = (extent.x - 192) / 2;
    if (p.y >= extent.y - 20 && p.y < extent.y - 12 && p.x >= marker && p.x < marker + 192) dx = 1.0;
    velocity = float2(moving != 0 ? dx / float(extent.x) : 0.0, 0.0);
    return;
  }
#endif
  if (foreground) {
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
