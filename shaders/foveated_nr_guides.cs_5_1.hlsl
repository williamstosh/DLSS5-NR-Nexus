/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include "foveated_nr_math.hlsli"

cbuffer Layout : register(b0) {
  uint2 WorkSize;
  float2 MotionToSourceUv;
  uint4 DepthView;
  uint4 MotionView;
  float2 DepthSampleBiasUv;
  float2 MotionSampleBiasUv;
  float2 HistoryDisplacementBiasUv;
  float2 Reserved;
  FoveatedAxis X;
  FoveatedAxis Y;
};

Texture2D<float> Depth : register(t0);
Texture2D<float2> Motion : register(t1);
RWTexture2D<float> PackedDepth : register(u0);
RWTexture2D<float2> PackedMotion : register(u1);

uint2 GuidePoint(float2 uv, uint4 view) {
  return view.xy + min(uint2(saturate(uv) * float2(view.zw)), view.zw - 1);
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= WorkSize)) return;
  const float2 work_uv = (float2(id.xy) + 0.5) / float2(WorkSize);
  const float2 source_uv = float2(MapToSource(work_uv.x, X), MapToSource(work_uv.y, Y));
  const float2 depth_uv = source_uv + DepthSampleBiasUv;
  PackedDepth[id.xy] = Depth.Load(int3(GuidePoint(depth_uv, DepthView), 0));

  // Keep a missing source-guide sample outside history, rather than pinning
  // its motion to some unrelated texel at the edge of the guide window.
  const float2 sample_uv = source_uv + MotionSampleBiasUv;
  float2 prior_work = -2.0;
  if (all(sample_uv >= 0.0) && all(sample_uv < 1.0)) {
    const float2 motion = Motion.Load(int3(GuidePoint(sample_uv, MotionView), 0));
    const float2 prior = source_uv + motion * MotionToSourceUv + HistoryDisplacementBiasUv;
    if (all(isfinite(prior))) {
      // Static full-coverage layout: same axes apply to current and previous.
      // Extrapolate the endpoint; clamping launders disocclusion into history.
      prior_work = float2(MapToWork(prior.x, X), MapToWork(prior.y, Y));
    }
  }
  PackedMotion[id.xy] = (prior_work - work_uv) * float2(WorkSize);
}
