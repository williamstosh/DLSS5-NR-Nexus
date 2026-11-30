#include "look_common.hlsli"

VK_BINDING(16) Texture2D<float> EstimatedConfidence : register(t6);

#if defined(NR_EDIT_REUSE_CAPTURE)
Texture2D<float> AnchorDepth : register(t5);
RWByteAddressBuffer EditAnchor : register(u11);

cbuffer EditAnchorConstants : register(b1) {
  uint2 AnchorGuideSize;
  float2 AnchorGuideOffset;
};
#endif

// The look compose pass, one thread per NR pixel: the network's edit, its
// bands (after look_band), its temporal filter (history per NR handle),
// then every gain, written as N' = n * 2^(t * (e' - e)) into LookOutput.
// With the transport flag the alpha channel carries G_low, the log2
// luminance of the reference over this pixel's footprint, for look_upsample.

// (a_B, a_D, c.r, c.b) of the current frame at `pixel`, plus the mid band
// `aM` (v8: the scales between the narrow and the wide transport) and both
// witnesses (`peak`, `trough`).  Without the bands (Detail stability's
// temporal filter, rc11) a_B is the whole edit and a_D and a_M are 0, so the
// filter and its 3x3 clip act on the edit NR made.
float4 BandValues(int2 pixel, out Edit x, out float peak, out float trough,
                  out float aM) {
  x = ReadEdit(pixel);
  peak = x.I;
  trough = x.I;
  float aB = x.a;
  float aD = 0.0;
  aM = 0.0;
  if ((Flags & kFlagBands) != 0u) {
    const BandSplit bands = BandCoefficients(pixel);
    aB = bands.narrow.x * x.I + bands.narrow.y;
    aD = x.a - aB;
    aM = aB - (bands.wide.x * x.I + bands.wide.y);
    peak = bands.peak;
    trough = bands.trough;
  }
  return float4(aB, aD, x.c.r, x.c.b);
}

float4 LoadHistory(uint2 pixel, out float history_i, out float history_m) {
#ifdef RENODX_VULKAN
  const uint3 words = HistoryIn[pixel].xyz;
#else
  const uint3 words = HistoryIn.Load3(HistoryAddress(pixel));
#endif
  history_i = f16tof32(words.z);
  history_m = f16tof32(words.z >> 16);
  return float4(f16tof32(words.x), f16tof32(words.x >> 16),
                f16tof32(words.y), f16tof32(words.y >> 16));
}

[numthreads(16, 16, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  const int2 pixel = int2(dispatch_id.xy);
  if (any(dispatch_id.xy >= NrSize)) return;
  Edit x;
  float peak;
  float trough;
  float aM;
  float4 current = BandValues(pixel, x, peak, trough, aM);
#if defined(NR_EDIT_REUSE_CAPTURE)
  // Match the standalone CAPTURE's guide lookup and linear reference layout.
  const float2 guide_position = (float2(dispatch_id.xy) + 0.5) * float2(AnchorGuideSize) / float2(NrSize) + AnchorGuideOffset;
  const bool guide_valid = all(guide_position >= 0.0) && all(guide_position < float2(AnchorGuideSize));
  const uint2 guide_texel = uint2(clamp(floor(guide_position), 0.0, float2(AnchorGuideSize - 1u)));
  const float depth = AnchorDepth.Load(int3(guide_texel, 0));
  // Test the unfloored proxy's exponent before publishing the anchor.
  const uint3 proxy_exponent = asuint(x.p) & 0x7f800000u;
  const bool anchor_valid = guide_valid && all(proxy_exponent != 0x7f800000u);
  const uint address = (dispatch_id.y * NrSize.x + dispatch_id.x) * 32u;
  EditAnchor.Store4(address, asuint(float4(x.e, anchor_valid ? 1.0 : 0.0)));
  EditAnchor.Store4(address + 16u, asuint(float4(x.p, depth)));
#endif
  float3 c = x.c;
  float guide_confidence = 1.0;
  if ((Flags & kFlagEstimatedConfidence) != 0u) {
    uint2 guide_size;
    EstimatedConfidence.GetDimensions(guide_size.x, guide_size.y);
    const uint2 guide_texel = min(uint2((float2(pixel) + 0.5) * float2(guide_size) / float2(NrSize)), guide_size - 1u);
    guide_confidence = smoothstep(0.20, 0.65, EstimatedConfidence.Load(int3(guide_texel, 0)));
  }

  const float current_trim = 0.30 * (1.0 - guide_confidence);
  float trim = current_trim;
  if ((Flags & kFlagTemporal) != 0u) {
    float4 filtered = current;
    float filtered_m = aM;
    const bool source_detail_history = (Flags & kFlagSourceDetailHistory) != 0u;
    float source_detail = 0.0;
    if ((Flags & kFlagHistoryValid) != 0u) {
      // DLSS motion vectors point to the PREVIOUS position: previous =
      // current + MV (DLSS Programming Guide, section 3.6).
      float2 previous = float2(pixel);
      if ((Flags & kFlagMotion) != 0u) {
        const uint2 texel = MotionBase
            + min(uint2((float2(pixel) + 0.5) * float2(MotionGrid) / float2(NrSize)),
                  MotionGrid - 1u);
        previous += Motion.Load(int3(texel, 0)).xy * MotionScale;
      }
      const float2 limit = float2(NrSize) - 0.5;
      const bool onscreen = all(previous >= -0.5) && all(previous <= limit);
      const float2 pos = clamp(previous, 0.0, float2(NrSize - 1u));
      const uint2 h0 = uint2(floor(pos));
      const uint2 h1 = min(h0 + 1u, NrSize - 1u);
      const float2 f = pos - float2(h0);
      float i00, i10, i01, i11;
      float m00, m10, m01, m11;
      const float4 q00 = LoadHistory(h0, i00, m00);
      const float4 q10 = LoadHistory(uint2(h1.x, h0.y), i10, m10);
      const float4 q01 = LoadHistory(uint2(h0.x, h1.y), i01, m01);
      const float4 q11 = LoadHistory(h1, i11, m11);
      const float4 history = q00 * (1.0 - f.x) * (1.0 - f.y) + q10 * f.x * (1.0 - f.y)
          + q01 * (1.0 - f.x) * f.y + q11 * f.x * f.y;
      const float history_i = i00 * (1.0 - f.x) * (1.0 - f.y) + i10 * f.x * (1.0 - f.y)
          + i01 * (1.0 - f.x) * f.y + i11 * f.x * f.y;
      const float history_m = m00 * (1.0 - f.x) * (1.0 - f.y) + m10 * f.x * (1.0 - f.y)
          + m01 * (1.0 - f.x) * f.y + m11 * f.x * f.y;
      // Neighbourhood clipping: history may not leave the 3x3 range of the
      // current frame's values.
      float4 lo = current;
      float4 hi = current;
      float lo_m = aM;
      float hi_m = aM;
      float i_lo = x.I;
      float i_hi = x.I;
      float sum_i = x.I;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          if (dx == 0 && dy == 0) continue;
          const int2 neighbour = clamp(pixel + int2(dx, dy), 0, int2(NrSize) - 1);
          Edit around;
          float unused_peak;
          float unused_trough;
          float around_m;
          const float4 value = BandValues(neighbour, around, unused_peak,
                                          unused_trough, around_m);
          lo = min(lo, value);
          hi = max(hi, value);
          lo_m = min(lo_m, around_m);
          hi_m = max(hi_m, around_m);
          i_lo = min(i_lo, around.I);
          i_hi = max(i_hi, around.I);
          if (source_detail_history) {
            sum_i += around.I;
          }
        }
      }
      // The history is rejected where the input changed under it.  The
      // player's Stabilize compares the pixel's own input; Detail stability
      // asks whether the reprojected input lies inside the 3x3 range of the
      // current one.  Under sub-pixel motion the bilinear history of a
      // high-contrast pixel (a grass blade's edge) always differs from the
      // pixel by more than 0.3 stop, so the point test rejected it on every
      // frame and the edit boiled on at half NR resolution; a disocclusion
      // still lands outside the range and is rejected.
      const float input_change = (Flags & kFlagRangeConfidence) != 0u
          ? max(max(i_lo - history_i, history_i - i_hi), 0.0)
          : abs(x.I - history_i);
      const float confidence = onscreen ? 1.0 - smoothstep(0.1, 0.3, input_change) : 0.0;
      const float beta = max(Alpha, 1.0 - confidence * guide_confidence);
      if (source_detail_history) {
        source_detail = x.I - sum_i * (1.0 / 9.0);
      }
      const float4 clipped = clamp(history, lo, hi);
      filtered = clipped + beta * (current - clipped);
      if (source_detail_history
          && (Flags & (kFlagEstimatedConfidence | kFlagMotion)) == (kFlagEstimatedConfidence | kFlagMotion)) {
        // Keep the current neural response to source detail when history would
        // undo it. Never move farther from the current edit than the original
        // filter, even at a source or illumination boundary.
        const float rebased_a = clamp(history.x + history_m - source_detail, lo.x, hi.x);
        const float repaired = rebased_a + beta * (current.x - rebased_a);
        filtered.x = clamp(repaired, min(filtered.x, current.x), max(filtered.x, current.x));
        // Uncertainty must still attenuate immediately. When the same source
        // is supported, release that attenuation at the existing history rate.
        const float hold = history.y * (1.0 - Alpha);
        trim += confidence * max(0.0, hold - current_trim);
      }
      if (!source_detail_history) {
        const float clipped_m = clamp(history_m, lo_m, hi_m);
        filtered_m = clipped_m + beta * (aM - clipped_m);
      }
      if ((Flags & kFlagTemporalDetail) == 0u) {
        filtered.y = current.y;
        filtered_m = aM;
      }
    } else if (source_detail_history) {
      // Seed source detail on reset without evaluating unused neural neighbours.
      float sum_i = x.I;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          if (dx == 0 && dy == 0) continue;
          const int2 neighbour = clamp(pixel + int2(dx, dy), 0, int2(NrSize) - 1);
          const float3 p = SrgbDecode(Proxy.Load(int3(neighbour, 0)).rgb);
          sum_i += log2(max(dot(kW, p), kRatioFloor));
        }
      }
      source_detail = x.I - sum_i * (1.0 / 9.0);
    }
    // Whole-edit history has no bands: its high halves hold attenuation
    // and source detail. The host restarts history when the layout changes.
    const uint3 words = uint3(
        f32tof16(filtered.x) | (f32tof16(source_detail_history ? trim : filtered.y) << 16),
        f32tof16(filtered.z) | (f32tof16(filtered.w) << 16),
        f32tof16(x.I) | (f32tof16(source_detail_history ? source_detail : filtered_m) << 16));
#ifdef RENODX_VULKAN
    HistoryOut[uint2(pixel)] = uint4(words, 0u);
#else
    HistoryOut.Store3(HistoryAddress(uint2(pixel)), words);
#endif
    current = filtered;
    aM = filtered_m;
    c = float3(current.z, -(kW.x * current.z + kW.z * current.w) / kW.y, current.w);
  }

  const float3 shaped = ShapeEdit(x, current.x, current.y, aM, c, peak, trough);
  float guide = 1.0;
  if ((Flags & kFlagTransport) != 0u) {
    // v6_encode's area footprint over the reference.
    const float2 scale = float2(FullSize) / float2(NrSize);
    const float2 footprint_min = float2(pixel) * scale;
    const float2 footprint_max = min(footprint_min + scale, float2(FullSize));
    const int2 first = int2(floor(footprint_min));
    const int2 last = int2(ceil(footprint_max));
    float3 sum = 0.0;
    float weight = 0.0;
    for (int y = first.y; y < last.y; ++y) {
      for (int xx = first.x; xx < last.x; ++xx) {
        const float2 overlap = min(float2(xx + 1, y + 1), footprint_max)
            - max(float2(xx, y), footprint_min);
        const float w = max(overlap.x, 0.0) * max(overlap.y, 0.0);
        const float3 texel = Reference.Load(int3(xx, y, 0)).rgb;
        sum += max((Flags & kFlagRefLinear) != 0u ? texel : SrgbDecode(texel), 0.0) * w;
        weight += w;
      }
    }
    guide = log2(max(Luminance(sum / max(weight, 1e-12)), kGuideFloor));
  }
  // An uncertain disocclusion still gets this frame's NR edit. Limit its
  // influence locally rather than replaying an unrelated old surface.
  LookOutput[pixel] = float4(SrgbEncode(x.n * exp2(x.t * (shaped * (1.0 - trim) - x.e))), guide);
}
