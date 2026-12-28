// Copyright (C) 2026. SPDX-License-Identifier: MIT
// Same UV scale + jitter correction as the FSR2 input contract and
// temporal_guides native mode. The output uses the existing Bridge
// normalized-motion mailbox format, without luma/hypothesis fitting.
Texture2D<float4> Motion : register(t0);
RWTexture2D<float2> Normalized : register(u0);

cbuffer Decode : register(b0) {
  uint2 Extent;
  uint2 Origin;
  float2 Scale;
  float2 Cancellation;
};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (all(id.xy < Extent)) {
    Normalized[id.xy] = Motion.Load(int3(id.xy + Origin, 0)).xy * Scale - Cancellation;
  }
}
