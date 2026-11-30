/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
float4 main(uint vertex : SV_VertexID) : SV_Position {
  const float2 corner = float2((vertex << 1u) & 2u, vertex & 2u);
  return float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
