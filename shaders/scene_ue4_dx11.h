/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "scene_ue4_view_dx11.h"

namespace renodx::addons::dlss5::scene_feed::dx11::ue4::internal {

inline constexpr char PROGRAM[] = R"hlsl(
#if defined(COMPLETE_TAA)
Texture2D<float4> processed : register(t0);
RWTexture2D<float4> history : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  uint2 extent;
  processed.GetDimensions(extent.x, extent.y);
  if (any(tid.xy >= extent)) return;
  float3 value = processed.Load(int3(tid.xy, 0)).rgb;
#if defined(GPU_VIEW_ONLY)
  value = clamp(value * exposure.y, -65504, 65504);
#endif
  history[tid.xy] = float4(value, 0);
}
#else
#if defined(GPU_VIEW_ONLY)
groupshared uint cameraValid;
#endif
#if defined(MOTION_RECEIPT)
RWByteAddressBuffer previousPhase : register(u4);
#endif
Texture2D<float> sceneDepth : register(t2);
Texture2D<float2> velocity : register(t3);
RWTexture2D<float2> motion : register(u0);
RWTexture2D<float> depth : register(u1);
RWTexture2D<uint> coverage : register(u2);
#if defined(COPY_COLOR)
Texture2D<float4> scene : register(t1);
RWTexture2D<float4> color : register(u3);
#endif

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  uint2 extent;
  motion.GetDimensions(extent.x, extent.y);
#if defined(GPU_VIEW_ONLY)
  // Check the uniform data once per tile. Every lane must reach the barrier,
  // including the unused lanes of a partially covered edge tile.
  if (all((tid.xy & 7u) == 0)) {
    cameraValid = ValidCamera(extent) ? 1 : 0;
#if defined(MOTION_RECEIPT)
    // Compare the live b1 against the preceding output's actual b0 before
    // reconstructing any pixel. The CPU can read the measurement later.
#if defined(INFERRED_LAYOUT)
    if (!ValidEngineView()) cameraValid = 0;
#endif
    if (cameraValid != 0) {
      float2 measured = temporalJitter.zw * float2(0.5, -0.5) * extent;
      if (!all(abs(measured - asfloat(previousPhase.Load2(8))) < 1.e-5)) cameraValid = 0;
      if (all(tid.xy == 0)) {
        // An unmatched view leaves the first NaN for the game-pixel flag.
        if (cameraValid != 0) previousPhase.Store(0, asuint(measured.x));
        previousPhase.Store(4, asuint(measured.y));
      }
    }
#endif
  }
  GroupMemoryBarrierWithGroupSync();
  bool useCamera = cameraValid != 0;
#else
  bool useCamera = true;
#endif
  if (any(tid.xy >= extent)) return;

  int3 texel = int3(tid.xy, 0);
  float z = sceneDepth.Load(texel);
  float2 packed = velocity.Load(texel);
  bool validDepth = z >= 0 && z <= 1;
  float2 delta = 0;
  uint source = 0;
  if (packed.x > 0) {
    // The velocity is already in NDC. Only camera reprojection reads Z.
    // The cleared sentinel is distinct from encoded zero displacement.
    float2 ndcVelocity = (packed - 32767.0 / 65535.0) / 0.2495;
    delta = ndcVelocity * float2(-0.5, 0.5);
    source = 2;
  } else if (validDepth && useCamera) {
    // Reproject the actual pixel rather than a dilated TAA neighbour.
    float2 ndc = ((tid.xy + 0.5) / extent) * float2(2, -2) + float2(-1, 1);
    float4 previous = mul(float4(ndc, z, 1), clipToPrevious);
    if (previous.w > 0) {
      delta = (previous.xy / previous.w - ndc) * float2(0.5, -0.5);
      source = 1;
    }
  }
  if (!all(abs(delta) <= 65504)) {
    source = 0;
  }
#if defined(MOTION_RECEIPT)
  // Camera validity is uniform for the dispatch. On its failure no
  // group stores measured X, so the NaN payload can record game pixels.
  if (!useCamera && source == 2) previousPhase.InterlockedOr(0, 1u);
#endif
  motion[tid.xy] = source ? delta : 0;
  coverage[tid.xy] = source;
  depth[tid.xy] = validDepth ? z : 0;
#if defined(COPY_COLOR)
  float3 value = scene.Load(texel).rgb;
#if defined(GPU_VIEW_ONLY)
  // The SDK sees scene-linear values with pre-exposure 1. Invalid views
  // produce a finite private input and are routed to the original TAA.
  value = useCamera && all(isfinite(value)) ? clamp(value * exposure.z, -65504, 65504) : 0;
#endif
  color[tid.xy] = float4(value, 1);
#endif
}
#endif
)hlsl";

}  // namespace renodx::addons::dlss5::scene_feed::dx11::ue4::internal
