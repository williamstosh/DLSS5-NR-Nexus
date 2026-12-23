/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include "../shaders/codec_math.hlsli"
#include "../shaders/hdr_brightness.hlsli"
#include "../shaders/look_accumulation.hlsli"

RWByteAddressBuffer Result : register(u0);

[numthreads(16, 1, 1)]
void main(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x;
  const uint output_base = i * 64u;
  // Direct signed-linear inputs isolate the protection from codec clamps.
  if (i < 4u) {
    const bool shadow = i < 2u;
    const float dy = (i == 0u ? -0.0001 : 0.0001);
    const float3 source = (shadow ? 0.5 : 12.0);
    const float3 edited = shadow
        ? source + float3(0.5, (dy - 0.5 * 0.212639) / 0.715169, 0.0)
        : float3(-2.0, -0.5, 1.0);
    const float3 result = (i == 3u ? LimitTransportedHdrEdit(source, edited, 203.0, 200.0, 1.0)
                                    : ProtectHdrBrightness(source, source, edited, 203.0, 200.0, 1.0));
    Result.Store4(16u * 64u + i * 16u, asuint(float4(result, Luminance(edited) - Luminance(source))));
  }
  const float3 guide = float3(-2.0, 1.0, 8.0);
  float3 signed_sum = 0.0;
  float3 transport_sum = 0.0;
  AddTemporalFootprintTap(guide, 0.25, signed_sum, transport_sum);
  AddTemporalFootprintTap(float3(1.0, -1.0, 0.5), 0.75, signed_sum, transport_sum);
  const float3 hdr_guide = CompressTemporalGuide(signed_sum, 1.0);
  const uint packed_guide = PackTemporalGuide(hdr_guide, true, (i != 14u), (i != 15u));
  const float3 unpacked_guide = UnpackTemporalGuide(packed_guide, true);

  TemporalEdit prior;
  prior.amplitude = float3(0.012, -0.008, 0.004);
  prior.support = (i == 9u ? 0.0005 : 0.60);
  float3 delta = float3(0.006, -0.004, 0.002);
  if (i == 3u || i == 4u || i == 13u) delta = 0.0;
  if (i == 5u || i == 9u || i == 11u) delta = -delta;
  const bool hdr = (i == 4u || i == 13u);
  const bool plus = (i != 0u && i != 1u && i != 10u);
  float strength = 0.30;
  if (i == 3u || i == 4u || i == 13u) strength = 0.0;
  if (i == 2u || i == 8u) strength = 0.9;
  const float quality = (i == 6u ? TemporalGuideQuality(0.05, 0.08)
                                 : TemporalGuideQuality(0.0, 0.0));
  float3 clip_low = -0.008;
  float3 clip_high = 0.008;
  if (i == 10u || i == 11u) {
    clip_low = float3(-0.026, 0.022, -0.026);
    clip_high = float3(-0.022, 0.026, -0.022);
  }
  const float3 bounded_old = ClipTemporalEdit(prior.amplitude, clip_low, clip_high, quality);
  const bool clear = ClearTemporalEdit(i == 7u, hdr, delta);
  TemporalEdit observed = ObserveTemporalEdit(delta, strength, prior, bounded_old, 0.70, quality,
                                               (i != 1u && i != 2u && i != 13u), plus);
  if (clear) {
    observed.amplitude = 0.0;
    observed.support = 0.0;
  }
  const TemporalEdit unpacked = UnpackTemporalEdit(PackTemporalEdit(observed));
  Result.Store4(output_base, asuint(float4(observed.amplitude, observed.support)));
  Result.Store4(output_base + 16u, asuint(float4(unpacked.amplitude, unpacked.support)));
  Result.Store4(output_base + 32u, uint4(asuint(unpacked_guide), packed_guide));
  Result.Store4(output_base + 48u, uint4(asuint(transport_sum), PackTemporalMask(float4(0., .25, .5, 1.))));
}