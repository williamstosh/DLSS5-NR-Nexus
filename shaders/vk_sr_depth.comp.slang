/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RENODX_VULKAN 1
#include "vk_binding.hlsli"

// As in the Vulkan input ring, sample the SDK's view. Copy depth X or
// motion XY, retaining signed values and the cropped SDK origin.
VK_BINDING(0) Texture2D<float4> SourceGuide : register(t0);
VK_BINDING(1) RWStructuredBuffer<float> Snapshot : register(u0);
PUSH_CONSTANTS(DepthSnapshot) {
  uint2 Origin;
  uint2 Size;
  uint RowStride;
  uint Channels;
};

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= Size)) return;
  float2 value = SourceGuide.Load(int3(id.xy + Origin, 0)).xy;
  uint offset = id.y * RowStride + id.x * Channels;
  Snapshot[offset] = value.x;
  if (Channels == 2) Snapshot[offset + 1] = value.y;
}
