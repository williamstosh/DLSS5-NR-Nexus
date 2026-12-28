// SPDX-License-Identifier: MIT
// Use the same nearest covered sample and viewport convention as the SM4 relay.
#define main ClosestDepth
#include "bridge_depth_sm4_ms.ps_4_1.hlsl"
#undef main

RWTexture2D<float> Twin : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  Twin[id.xy] = ClosestDepth(float4(id.xy, 0, 1));
}
