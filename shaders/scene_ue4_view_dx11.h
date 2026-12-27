/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

namespace renodx::addons::dlss5::scene_feed::dx11::ue4::internal {

// Same binding check for motion reconstruction, the private linear color and
// the gate that selects exactly one writer for this TAA history target.
inline constexpr char GPU_VIEW[] = R"hlsl(
cbuffer Temporal : register(b0) {
  float historyScale : packoffset(c0.x);
  uint cameraCut : packoffset(c0.z);
  float4 filterWeights[5] : packoffset(c10);
  float4 phaseOrSize : packoffset(c28);
};
cbuffer View : register(b1) {
  float4 raster[4] : packoffset(c28);
  float4 projection[4] : packoffset(c32);
  row_major float4x4 clipToPrevious : packoffset(c122);
  float4 temporalJitter : packoffset(c126);
  uint2 origin : packoffset(c129);
  float4 viewSize : packoffset(c130);
  float4 bufferSize : packoffset(c132);
  float4 exposure : packoffset(c135);
};

// Additional checks for an inferred layout. Camera rotation and field of
// view can change the reprojection diagonal even with valid history.
bool ValidEngineView() {
  return all(viewSize.xy >= 16) && all(abs(temporalJitter * viewSize.xyxy * .5) <= .50001)
      && all(isfinite(clipToPrevious[0])) && all(isfinite(clipToPrevious[1]))
      && all(isfinite(clipToPrevious[2])) && all(isfinite(clipToPrevious[3]));
}

bool ValidPhase(uint2 extent, float2 pixels) {
  [branch] if (all(phaseOrSize.xy == extent)) {
    // Verify the five b0 samples against the actual b1 phase on this
    // dispatch. This runs once per tile or once for the submission gate.
    float4 offsets = float4(-pixels.y, -pixels.x, pixels.x, pixels.y);
    float4 ratios = exp(2.29 * (2 * offsets - 1));
    float centre = rcp(1 + dot(ratios, float4(1, 1, 1, 1)));
    float4 weights = float4(filterWeights[0].x, filterWeights[1].x, filterWeights[3].x, filterWeights[4].x);
    float4 expected = ratios * centre;
    return all(abs(pixels) <= .50001) && all(abs(phaseOrSize.zw * extent - 1) < 1e-5)
        && all(bufferSize.xy == extent) && all(abs(bufferSize.zw * extent - 1) < 1e-5)
        && historyScale == 1 && all(exposure.yz == 1)
        && abs(filterWeights[2].x - centre) <= 1e-5 * centre
        && all(abs(weights - expected) <= 1e-5 * expected);
  }
  return all(abs(pixels - phaseOrSize.xy) < 1e-5);
}

bool ValidCamera(uint2 extent) {
  float det = determinant(clipToPrevious);
  float2 toPixels = float2(0.5, -0.5) * extent;
  return cameraCut == 0 && historyScale > 0 && isfinite(historyScale)
      && all(origin == 0) && all(viewSize.xy == extent)
      && all(abs(viewSize.zw * extent - 1) < 1e-5)
      && all(abs(temporalJitter * toPixels.xyxy) <= 1)
      && ValidPhase(extent, temporalJitter.xy * toPixels)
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
