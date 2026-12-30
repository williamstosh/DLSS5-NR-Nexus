/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// The fixed world geometry and two depths from DepthScene::Compile. Vulkan
// draws into a positive-height viewport, so +Y in this world points down.
[[vk::binding(0, 0)]]
cbuffer SceneCamera {
  row_major float4x4 view;
  row_major float4x4 projection;
  float4 foreground;
};

float4 main(uint vertex : SV_VertexID, uint instance : SV_InstanceID) : SV_Position {
  float4 box = instance == 0 ? foreground : float4(-2, 1, 2, -1);
  float z = instance == 0 ? 1.0 : 3.0;
  float x = (vertex & 1) != 0 ? box.z : box.x;
  float y = (vertex & 2) != 0 ? box.w : box.y;
  float4 world = float4(x * z / projection[0][0], -y * z, z, 1);
  return mul(projection, mul(view, world));
}
