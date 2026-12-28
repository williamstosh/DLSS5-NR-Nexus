// Copyright (C) 2026. SPDX-License-Identifier: MIT
Texture2DArray<float2> Motion : register(t0);

cbuffer Viewport : register(b0) {
  uint2 SourceOrigin;
};

// A one-slice SRV starts at the chosen mip and layer. Only the destination
// storage precision changes. Decoding sign and units belongs to Scene Feed.
float2 main(float4 position : SV_Position) : SV_Target {
  return Motion.Load(int4(uint2(position.xy) + SourceOrigin, 0, 0));
}
