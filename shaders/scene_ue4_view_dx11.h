/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

namespace renodx::addons::dlss5::scene_feed::dx11::ue4::internal {

// Same binding check for motion reconstruction, the private linear color and
// the gate that selects exactly one writer for this TAA history target.
inline constexpr char GPU_VIEW[] = R"hlsl(
cbuffer Temporal : register(b0) {
  float historyScale : packoffset(c0.x);
  uint cameraCut : packoffset(c0.z);
  float2 pixelJitter : packoffset(c28);
};
cbuffer View : register(b1) {
  float4 raster[4] : packoffset(c28);
  float4 projection[4] : packoffset(c32);
  row_major float4x4 clipToPrevious : packoffset(c122);
  float4 temporalJitter : packoffset(c126);
  uint2 origin : packoffset(c129);
  float4 viewSize : packoffset(c130);
  float4 exposure : packoffset(c135);
};

// Additional checks for an inferred layout. Camera rotation and field of
// view can change the reprojection diagonal even with valid history.
bool ValidEngineView() {
  return all(viewSize.xy >= 16) && all(abs(temporalJitter * viewSize.xyxy * .5) <= .50001)
      && all(isfinite(clipToPrevious[0])) && all(isfinite(clipToPrevious[1]))
      && all(isfinite(clipToPrevious[2])) && all(isfinite(clipToPrevious[3]));
}

bool ValidCamera(uint2 extent) {
  float det = determinant(clipToPrevious);
  float2 toPixels = float2(0.5, -0.5) * extent;
  return cameraCut == 0 && historyScale > 0 && isfinite(historyScale)
      && all(origin == 0) && all(viewSize.xy == extent)
      && all(abs(viewSize.zw * extent - 1) < 1e-5)
      && all(abs(temporalJitter * toPixels.xyxy) <= 1)
      && all(abs(temporalJitter.xy * toPixels - pixelJitter) < 1e-5)
      && all(raster[2] == float4(temporalJitter.xy, 0, 1))
      && all(raster[0] == projection[0]) && all(raster[1] == projection[1]) && all(raster[3] == projection[3])
      && all(projection[0] == float4(projection[0].x, 0, 0, 0))
      && all(projection[1] == float4(0, projection[1].y, 0, 0))
      && all(projection[2] == float4(0, 0, 0, 1))
      && all(projection[3] == float4(0, 0, projection[3].z, 0))
      && projection[0].x > 0 && projection[1].y > 0 && projection[3].z > 0
      && all(isfinite(float3(projection[0].x, projection[1].y, projection[3].z)))
      && exposure.y > 0 && exposure.z > 0 && abs(exposure.y * exposure.z - 1) < 1e-5
      && clipToPrevious[3].w > 0 && isfinite(det) && det > 0;
}
)hlsl";

}  // namespace renodx::addons::dlss5::scene_feed::dx11::ue4::internal
