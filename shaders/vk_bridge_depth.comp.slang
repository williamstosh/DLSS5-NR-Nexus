/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RENODX_VULKAN 1
#include "vk_binding.hlsli"

VK_BINDING(0) StructuredBuffer<uint> Captured : register(t0);
VK_BINDING(1) RWStructuredBuffer<uint> Converted : register(u0);
PUSH_CONSTANTS(BridgeDepth) {
  uint2 SourceSize;
  uint2 OutputSize;
  uint RowWords;
  uint DepthBits;
  uint Reversed;
  uint HalfOutput;
};

float ReadDepth(uint2 dst) {
  // The input is the active view. Map output pixel centers without filtering
  // across depth discontinuities or flipping Vulkan's upper-left rows.
  uint2 src = ((2u * dst + 1u) * SourceSize) / (2u * OutputSize);
  uint word = Captured[src.y * RowWords + (DepthBits == 16u ? (src.x >> 1) : src.x)];
  float z;
  if (DepthBits == 16u) {
    z = float((word >> ((src.x & 1u) * 16u)) & 0xffffu) / 65535.0;
  } else if (DepthBits == 24u) {
    // A depth-aspect-only D24S8 transfer uses X8_D24_UNORM_PACK32.
    z = float(word & 0xffffffu) / 16777215.0;
  } else {
    z = asfloat(word);
  }
  return saturate(Reversed != 0u ? z : 1.0 - z);
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint words = HalfOutput != 0u ? ((OutputSize.x + 1u) >> 1) : OutputSize.x;
  if (id.x >= words || id.y >= OutputSize.y) return;
  uint index = id.y * words + id.x;
  if (HalfOutput != 0u) {
    uint2 first = uint2(id.x * 2u, id.y);
    float2 pair = float2(ReadDepth(first), 0.0);
    if (first.x + 1u < OutputSize.x) pair.y = ReadDepth(first + uint2(1u, 0u));
    Converted[index] = spirv_asm { result:$$uint = OpExtInst glsl450 PackHalf2x16 $pair };
  } else {
    Converted[index] = asuint(ReadDepth(id.xy));
  }
}
