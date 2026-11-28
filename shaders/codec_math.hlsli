// Pure colour math shared by the codec families (legacy_common, v6_common)
// and the NR look stage (look_common).  No resources and no constants here:
// each family declares its own bindings and cbuffer over the same registers,
// so only functions can be shared.

float Luminance(float3 color) {
  return dot(color, float3(0.212639, 0.715169, 0.072192));
}

float3 SrgbEncode(float3 color) {
  color = saturate(color);
  return color <= 0.0031308
      ? color * 12.92
      : 1.055 * pow(color, 1.0 / 2.4) - 0.055;
}

float3 SrgbDecode(float3 color) {
  color = saturate(color);
  return color <= 0.04045
      ? color / 12.92
      : pow((color + 0.055) / 1.055, 2.4);
}

// The estimate marks newly revealed pixels without changing NR's motion
// input. Read the flag at the nearest guide texel: filtering could spread a
// sign into an unrelated surface or erase a thin reveal.
bool EstimatedNewSurface(Texture2D<float> confidence, uint2 pixel, uint2 size) {
  uint2 guide_size;
  confidence.GetDimensions(guide_size.x, guide_size.y);
  const uint2 guide_pixel = min(
      uint2((float2(pixel) + 0.5) * float2(guide_size) / float2(size)), guide_size - 1u);
  return confidence.Load(int3(guide_pixel, 0)) < 0.0;
}

float3 KeepCurrentChroma(float3 edited, float3 source, float3 luma_weights, bool bounded) {
  const float source_luma = dot(source, luma_weights);
  const float edited_luma = dot(edited, luma_weights);
  // The half correction is on the existing linear-luminance plane. Both
  // output and source are in the same primaries here.
  float3 result = edited;
  const bool finite_luma = (asuint(source_luma) & 0x7F800000u) != 0x7F800000u
      && (asuint(edited_luma) & 0x7F800000u) != 0x7F800000u;
  if (finite_luma && source_luma > 1e-6 && edited_luma >= 0.0) {
    const float3 delta = source * (edited_luma / source_luma) - edited;
    float weight = 0.5;
    if (bounded) {
      // Keep the hue correction on the same luma plane rather than clipping
      // it independently per channel at the sRGB/PQ encoder.
      const float3 room = (delta >= 0.0 ? 1.0 - edited : edited);
      const float3 magnitude = abs(delta);
      const float3 limit = (magnitude > 1e-8 ? room / max(magnitude, 1e-8) : 0.5);
      weight = min(weight, max(0.0, min(limit.x, min(limit.y, limit.z))));
    }
    result += weight * delta;
  }
  return result;
}

// The restore's maximum gate is spatial data, so a hard comparison after
// interpolation still makes a full-pedestal step when it crosses the gate.
// Smooth mode tapers only inside the admitted dark range: full restoration
// below half the gate, none at or above it. The previous hard gate remains
// selectable for both codec families.
float BlackRestoreWeight(float block_maximum, float dark_gate, bool smooth_gate) {
  return smooth_gate && dark_gate > 0.0
      ? 1.0 - smoothstep(0.5 * dark_gate, dark_gate, block_maximum)
      : (block_maximum <= dark_gate ? 1.0 : 0.0);
}

// Per-pixel denominator-floor trust for the N/P ratio gain (luma and chroma):
// where the proxy sits at the floor the ratio is noise and cannot support any
// bounded correction. It is a mathematical bound, not a frame-health or
// engagement heuristic.  Users: v6_resolve (the Display transfer), the
// look stage (N' = n * 2^(t * (e' - e)), so floor pixels keep the network's
// value) and UpgradeToneMap's neural-floor chroma guard (v6_common, Curve 2).
float ProxyFloorTrust(float3 proxy_linear) {
  const float m = max(proxy_linear.x, max(proxy_linear.y, proxy_linear.z));
  return smoothstep(1.0 / 1024.0, 1.0 / 64.0, m);
}
