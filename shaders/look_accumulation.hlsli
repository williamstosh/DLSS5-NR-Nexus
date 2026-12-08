/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_NR_LOOK_ACCUMULATION_HLSLI
#define RENODX_NR_LOOK_ACCUMULATION_HLSLI

// The two quantities are deliberately separate: the edit's signed linear RGB
// amplitude and the support for applying it on the present observation.
struct TemporalEdit {
  float3 amplitude;
  float support;
};

static const uint kTemporalGuideValid = 1u << 30;
static const uint kTemporalEditValid = 1u << 31;

float3 CompressTemporalGuide(float3 source, float reference_white) {
  const float3 relative = source / reference_white;
  return relative / (1.0 + abs(relative));
}

uint AccumulationTileAddress(uint2 extent, uint2 tile, uint stride) {
  const uint columns = (extent.x + 15u) / 16u;
  return extent.x * extent.y * stride + 4u * (tile.y * columns + tile.x);
}

// Keep the signed matching guide and transport's nonnegative mean separate,
// even though both can consume the same texel load.
void AddTemporalFootprintTap(float3 texel, float tap_weight, inout float3 signed_sum,
                             inout float3 nonnegative_sum) {
  signed_sum += texel * tap_weight;
  nonnegative_sum += max(texel, 0.0) * tap_weight;
}

uint PackTemporalGuide(float3 guide, bool hdr, bool guide_valid, bool edit_valid) {
  const float3 unit_rgb = hdr ? guide * 0.5 + 0.5 : guide;
  const uint3 rgb = uint3(round(saturate(guide_valid ? unit_rgb : 0.0) * 1023.0));
  return rgb.x | (rgb.y << 10) | (rgb.z << 20)
      | (guide_valid ? kTemporalGuideValid : 0u)
      | (edit_valid && guide_valid ? kTemporalEditValid : 0u);
}

float3 UnpackTemporalGuide(uint bits, bool hdr) {
  const float3 unit_rgb = float3(bits & 1023u, (bits >> 10) & 1023u, (bits >> 20) & 1023u) / 1023.0;
  return hdr ? unit_rgb * 2.0 - 1.0 : unit_rgb;
}

uint2 PackTemporalEdit(TemporalEdit edit) {
  const uint3 amplitude = uint3(f32tof16(edit.amplitude.x), f32tof16(edit.amplitude.y),
                                f32tof16(edit.amplitude.z));
  return uint2(amplitude.x | (amplitude.y << 16),
               amplitude.z | (f32tof16(saturate(edit.support)) << 16));
}

TemporalEdit UnpackTemporalEdit(uint2 words) {
  TemporalEdit edit;
  edit.amplitude = float3(f16tof32(words.x & 0xffffu), f16tof32(words.x >> 16),
                          f16tof32(words.y & 0xffffu));
  edit.support = f16tof32(words.y >> 16);
  return edit;
}

uint PackTemporalMask(float4 rgba) {
  const uint4 bytes = uint4(round(saturate(rgba) * 255.0));
  return bytes.x | (bytes.y << 8) | (bytes.z << 16) | (bytes.w << 24);
}

float TemporalGuideQuality(float mean_error, float max_error) {
  const float block_match = 1.0 - smoothstep(0.008, 0.04, mean_error);
  const float worst_match = 1.0 - smoothstep(0.025, 0.10, max_error);
  return min(block_match, worst_match);
}

float3 ClipTemporalEdit(float3 prior, float3 lower, float3 upper, float quality) {
  // More confidently aligned source permits a little more history beyond the
  // current spatial extrema. This is in linear proxy units, not HDR nits.
  const float slack = lerp(0.001, 0.020, saturate(quality));
  return clamp(prior, lower - slack, upper + slack);
}

bool ClearTemporalEdit(bool explicitly_bypassed, bool hdr, float3 observed_delta) {
  return explicitly_bypassed || (!hdr && all(observed_delta == 0.0));
}

TemporalEdit ObserveTemporalEdit(float3 delta, float strength, TemporalEdit old,
                                float3 bounded_old, float weight, float quality,
                                bool history_readable, bool accumulation_plus) {
  TemporalEdit result = (TemporalEdit)0;
  result.amplitude = delta;
  result.support = accumulation_plus ? saturate(strength) : 1.0;
  if (history_readable && quality > 0.0) {
    const float influence = saturate(weight) * saturate(quality);
    if (accumulation_plus) {
      const float build = pow(saturate(weight), 4.0 / 3.0) * saturate(quality);
      const float release = pow(saturate(weight), 4.0 / 9.0) * saturate(quality);
      result.support = lerp(result.support, old.support, (strength > old.support ? build : release));
      if (old.support > 0.001) {
        if (strength > 0.0 && dot(delta, old.amplitude) < 0.0) {
          result.support = strength * (1.0 - build);
        } else {
          result.amplitude = lerp(bounded_old, delta, (1.0 - influence) * strength);
        }
      }
    } else {
      result.amplitude = lerp(delta, bounded_old, influence);
    }
  }
  return result;
}

#endif
