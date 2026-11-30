/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "temporal_analysis_color.hlsli"

cbuffer Settings : register(b0) {
  // xy = scale, zw = origin in the respective full source texture.
  float4 current_visible, previous_visible;
  uint transfer_function;
  uint previous_transfer_function;
  float2 dejitter_motion_uv;
}

Texture2D<float2> Motion : register(t0);
Texture2D<float> CurrentDepth : register(t1);
Texture2D<float> PreviousDepth : register(t2);
Texture2D<float> Confidence : register(t3);
Texture2D<float4> CurrentColor : register(t4);
Texture2D<float4> PreviousColor : register(t5);
SamplerState LinearClamp : register(s0);

struct Sample {
  float2 current_uv;
  float2 previous_uv;
  float current_depth;
  float previous_depth;
  float confidence;
  float visible;
};
RWStructuredBuffer<Sample> Tracks : register(u0);

float SurfaceDepth(Texture2D<float> source, float2 uv, out bool stable) {
  const float4 footprint = source.Gather(LinearClamp, uv);
  const float lower = min(min(footprint.x, footprint.y), min(footprint.z, footprint.w));
  const float upper = max(max(footprint.x, footprint.y), max(footprint.z, footprint.w));
  stable = lower > 0.0 && upper < 1.0 && upper - lower <= max(2e-5, lower * 0.18);
  return source.SampleLevel(LinearClamp, uv, 0);
}

float2 Detail(Texture2D<float4> source, float2 uv, float2 texel, uint transfer) {
  const float3 center = PhotoColor(source.SampleLevel(LinearClamp, uv, 0).rgb, transfer);
  const float3 dx = PhotoColor(source.SampleLevel(LinearClamp, uv + float2(texel.x, 0.0), 0).rgb, transfer)
      - PhotoColor(source.SampleLevel(LinearClamp, uv - float2(texel.x, 0.0), 0).rgb, transfer);
  const float3 dy = PhotoColor(source.SampleLevel(LinearClamp, uv + float2(0.0, texel.y), 0).rgb, transfer)
      - PhotoColor(source.SampleLevel(LinearClamp, uv - float2(0.0, texel.y), 0).rgb, transfer);
  const float scale = max(0.04, Luminance(center));
  const float3 luma_weights = float3(0.2126, 0.7152, 0.0722);
  return float2(dot(dx, luma_weights), dot(dy, luma_weights)) / scale;
}

Sample ReadTrack(float2 position, float2 current_texel, float2 previous_texel) {
  Sample track = (Sample)0;
  track.current_uv = position;
  const float2 current_uv = track.current_uv * current_visible.xy + current_visible.zw;
  const float2 motion_uv = Motion.SampleLevel(LinearClamp, current_uv, 0) + dejitter_motion_uv;
  const float2 previous_uv = current_uv + motion_uv;
  track.previous_uv = (previous_uv - previous_visible.zw) / previous_visible.xy;
  track.confidence = Confidence.SampleLevel(LinearClamp, current_uv, 0);
  const float2 current_margin = 1.5 * current_texel / current_visible.xy;
  const float2 previous_margin = 1.5 * previous_texel / previous_visible.xy;
  if (track.confidence >= 0.35 && all(track.current_uv >= current_margin)
      && all(track.current_uv <= 1.0 - current_margin)
      && all(track.previous_uv >= previous_margin) && all(track.previous_uv <= 1.0 - previous_margin)) {
    bool current_stable, previous_stable;
    track.current_depth = SurfaceDepth(CurrentDepth, current_uv, current_stable);
    track.previous_depth = SurfaceDepth(PreviousDepth, previous_uv, previous_stable);
    if (current_stable && previous_stable) {
      const float2 a = Detail(CurrentColor, current_uv, current_texel, transfer_function);
      const float2 b = Detail(PreviousColor, previous_uv, previous_texel, previous_transfer_function);
      const float edge = max(length(a.xy), length(b.xy));
      const float disagreement = length(a.xy - b.xy);
      // Exposure changes preserve normalized gradients. Flat regions and
      // oppositely directed edge tracks do not calibrate a camera reliably.
      track.visible = (edge >= 0.006 && disagreement <= 0.35 + edge * 0.65) ? 1.0 : 0.0;
    }
  }
  return track;
}

[numthreads(8, 4, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  const uint2 grid = dispatch_id.xy;
  if (any(grid >= uint2(16, 12))) return;
  uint cw, ch, pw, ph;
  CurrentColor.GetDimensions(cw, ch);
  PreviousColor.GetDimensions(pw, ph);
  const float2 current_texel = 1.0 / float2(cw, ch);
  const float2 previous_texel = 1.0 / float2(pw, ph);
  const float2 cells = float2(16, 12);
  const float2 center = float2(grid) + 0.5;
  Sample track = ReadTrack(center / cells, current_texel, previous_texel);
  if (track.visible == 0.0) {
    // Preserve a valid centre. Otherwise look inside this same cell for
    // an actual textured correspondence with the same depth and MV tests.
    const float2 alternatives[] = {
      float2(-0.25, -0.25), float2(0.25, 0.25), float2(-0.25, 0.25), float2(0.25, -0.25)
    };
    [loop] for (uint i = 0; i < 4; ++i) {
      const Sample alternate = ReadTrack((center + alternatives[i]) / cells, current_texel, previous_texel);
      if (alternate.visible != 0.0) {
        track = alternate;
        break;
      }
    }
  }
  Tracks[grid.y * 16 + grid.x] = track;
}
