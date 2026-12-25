/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#ifndef NR_NEXUS_HOST_GUI_HDR_DOMAIN
#define NR_NEXUS_HOST_GUI_HDR_DOMAIN
#include "../codec_math.hlsli"
#include "../v6_color.hlsli"

// hdr::Encoding values: 1 PQ, 2 scRGB, 3 SDR. The independent layer
// wire is absolute BT.709 linear scRGB, premultiplied, 1.0 = 80 nits.
// Inputs from the host UI capture are instead premultiplied in the
// actual stored-value source blend domain; decode after unpremultiplying.
float4 DecodeHostGuiHdr(float4 host, uint encoding, uint sdr_flags, float paper_white_nits) {
  const float alpha = saturate(host.a);
  if (alpha <= 0.0) return 0.0;
  const float3 straight = host.rgb / alpha;
  float3 linear_rgb = straight;
  if (encoding == 1u) {
    linear_rgb = Bt2020ToBt709(PQToLinear(straight)) * 125.0;
  } else if (encoding == 3u) {
    if ((sdr_flags & 1u) != 0u) linear_rgb = saturate(straight);
    else if ((sdr_flags & 2u) != 0u) linear_rgb = pow(saturate(straight), 2.2);
    else if ((sdr_flags & 4u) != 0u) linear_rgb = pow(saturate(straight), 2.4);
    else linear_rgb = SrgbDecode(straight);
    linear_rgb *= paper_white_nits / 80.0;
  }
  return f16tof32(f32tof16(float4(linear_rgb * alpha, alpha)));
}

float4 ComposeHostGuiHdr(float4 scene, float4 linear_premultiplied_gui, uint target_encoding) {
  const float4 layer = f16tof32(f32tof16(linear_premultiplied_gui));
  const float alpha = saturate(layer.a);
  // Match physical source storage exactly at uncovered pixels; in
  // particular avoid another PQ encode/quantize or affecting black.
  if (alpha <= 0.0) return scene;
  // The layer is stored to FP16 before the I compositor consumes it.
  // Round here too so B and I consume the same exact payload.
  if (target_encoding == 1u) {
    const float3 linear_scene = PQToLinear(scene.rgb);
    const float3 linear_gui = Bt709ToBt2020(layer.rgb) / 125.0;
    const float3 composed = linear_scene * (1.0 - layer.a) + linear_gui;
    return float4(round(saturate(LinearToPQ(composed)) * 1023.0) / 1023.0, scene.a);
  }
  return float4(scene.rgb * (1.0 - layer.a) + layer.rgb, scene.a);
}
#endif
