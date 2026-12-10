/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "temporal_analysis_color.hlsli"

cbuffer Settings : register(b0) {
  uint2 guide_size, analysis_size;
  uint mode, grid, transfer_function, warmed;
  float4 source_visible;
}

Texture2D<float4> Source : register(t0);
Texture2D<int2> FlowToPrevious : register(t1);
Texture2D<int2> FlowToCurrent : register(t2);
Texture2D<uint> CostToPrevious : register(t3);
Texture2D<float> PreviousLuma : register(t4);
Texture2D<float> CurrentLuma : register(t5);
RWTexture2D<float> LumaOutput : register(u0);
RWTexture2D<float2> Motion : register(u1);
RWTexture2D<float> Confidence : register(u2);
SamplerState LinearClamp : register(s0);

float2 MotionAt(Texture2D<int2> flow, float2 position) {
  uint vector_width, vector_height;
  flow.GetDimensions(vector_width, vector_height);
  const int2 last = int2(vector_width, vector_height) - 1;
  const float2 location = position / float(grid) - 0.5;
  const int2 cell_origin = int2(floor(location));
  const float2 blend = frac(location);
  const float2 a = flow[clamp(cell_origin, 0, last)];
  const float2 b = flow[clamp(cell_origin + int2(1, 0), 0, last)];
  const float2 c = flow[clamp(cell_origin + int2(0, 1), 0, last)];
  const float2 d = flow[clamp(cell_origin + 1, 0, last)];
  // NVOF S10.5 stores a signed shift in analysis-pixel units.
  return lerp(lerp(a, b, blend.x), lerp(c, d, blend.x), blend.y) / 32.0;
}

float StationaryError(float2 uv) {
  return abs(CurrentLuma.SampleLevel(LinearClamp, uv, 0) - PreviousLuma.SampleLevel(LinearClamp, uv, 0));
}


[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  const uint2 pixel = dispatch_id.xy;
  if (mode == 0) {
    if (any(pixel >= analysis_size)) return;
    const float2 uv = (pixel + 0.5) / float2(analysis_size) * source_visible.xy + source_visible.zw;
    LumaOutput[pixel] = Luminance(PhotoColor(Source.SampleLevel(LinearClamp, uv, 0).rgb, transfer_function));
    return;
  }

  if (any(pixel >= guide_size)) return;
  const float2 uv = (pixel + 0.5) / float2(guide_size);
  const float2 visible_uv = (uv - source_visible.zw) / source_visible.xy;
  if (warmed == 0 || any(visible_uv < 0.0) || any(visible_uv >= 1.0)) {
    Motion[pixel] = 0.0;
    Confidence[pixel] = 0.0;
    return;
  }

  const float2 position = visible_uv * float2(analysis_size);
  const float2 shift = MotionAt(FlowToPrevious, position);
  const float2 prior_position = position + shift;
  // Coverage uses the visible image extent. The flow and luma samplers already
  // clamp their taps at the texture edge.
  const bool covered = all(prior_position >= 0.0) && all(prior_position < float2(analysis_size));
  if (!covered) {
    Motion[pixel] = 0.0;
    Confidence[pixel] = 0.0;
    return;
  }

  const float round_trip = length(shift + MotionAt(FlowToCurrent, prior_position));
  const float closure = saturate(1.0 - round_trip / 2.0);
  if (closure == 0.0) {
    // NGX and FFX cannot use our per-pixel confidence to reject this guide.
    Motion[pixel] = 0.0;
    Confidence[pixel] = 0.0;
    return;
  }

  if (max(abs(shift.x), abs(shift.y)) > float(grid)) {
    // If a stationary patch already matches at R8 precision, a long
    // displacement cannot demonstrate a better match in this luma signal.
    const float2 tap = 2.0 / float2(analysis_size);
    const float budget = 5.0 / 255.0;
    float stationary = StationaryError(visible_uv);
    if (stationary <= budget) {
      stationary += StationaryError(visible_uv + float2(tap.x, 0.0));
      stationary += StationaryError(visible_uv - float2(tap.x, 0.0));
      stationary += StationaryError(visible_uv + float2(0.0, tap.y));
      stationary += StationaryError(visible_uv - float2(0.0, tap.y));
      if (stationary <= budget) {
        Motion[pixel] = 0.0;
        Confidence[pixel] = 0.0;
        return;
      }
    }
  }

  const float difference = abs(CurrentLuma.SampleLevel(LinearClamp, visible_uv, 0)
      - PreviousLuma.SampleLevel(LinearClamp, prior_position / float2(analysis_size), 0));
  uint cost_width, cost_height;
  CostToPrevious.GetDimensions(cost_width, cost_height);
  const uint2 cell = min(uint2(position) / grid, uint2(cost_width - 1, cost_height - 1));
  const float confidence = saturate(1.0 - float(CostToPrevious[cell]) / 255.0)
      * closure * saturate(1.0 - difference / 0.25);
  const bool edge_taps = any(prior_position < 0.5) || any(prior_position > float2(analysis_size) - 0.5);
  // Consumers that only read motion must still get a neutral vector when a
  // correspondence at the clamped edge has no support.
  Motion[pixel] = (edge_taps && confidence == 0.0) ? 0.0 : shift * source_visible.xy / float2(analysis_size);
  Confidence[pixel] = confidence;
}
