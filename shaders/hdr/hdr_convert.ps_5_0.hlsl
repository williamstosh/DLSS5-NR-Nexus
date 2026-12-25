/*
 * HDR Boost and contrast adapted from RenoFX HDR Toolkit, Copyright (c) 2026 Carlos Lopez.
 * SPDX-License-Identifier: MIT. See third_party/renofx/LICENSE.
 */
#include "hdr_common.hlsli"
#include "../v6_color.hlsli"

static const uint REFERENCE_WHITE = 0;
static const uint BOOST = 1;
static const uint HANS = 2;
static const uint TRUEHDR_SCRGB = 3;
static const uint TRUEHDR_PQ = 4;
static const uint PQ_TO_SCRGB = 5;
static const uint SCRGB_TO_PQ = 6;
static const uint COPY_COLOR = 7;
static const uint SDR_TO_MODEL = 8;
static const uint OUTPUT_PQ = 1;

// RenoFX Yf expressed as a single, white-normalized BT.709 dot product.
static const float3 YF = 0.68990272 * float3(0.2896057766, 0.6972466442, 0.0763712786)
                       + 0.34832189 * float3(0.0901837576, 0.7073490257, 0.1122031464);
static const float3 YF_NORMALIZED = YF / (YF.r + YF.g + YF.b);

float3 QuantizeRgb10(float3 encoded) {
  // Render-target conversion differs by sub-code amounts across devices.
  // Choose the intended 10-bit code explicitly before writing the UNORM target.
  return round(saturate(encoded) * 1023.0) * (1.0 / 1023.0);
}

// Require a bright continuation at the same distance as the darker pair to
// keep small, isolated scene lights from being classified as subtitle strokes.
float StrokeAtRadius(int2 pixel, int2 limit, int radius, float center) {
  const float left = Luminance(Source.Load(int3(max(pixel - int2(radius, 0), 0), 0)).rgb);
  const float right = Luminance(Source.Load(int3(min(pixel + int2(radius, 0), limit), 0)).rgb);
  const float up = Luminance(Source.Load(int3(max(pixel - int2(0, radius), 0), 0)).rgb);
  const float down = Luminance(Source.Load(int3(min(pixel + int2(0, radius), limit), 0)).rgb);
  const float horizontal = max(left, right);
  const float vertical = max(up, down);
  return smoothstep(0.20, 0.55, center - min(horizontal, vertical))
         * smoothstep(0.18, 0.60, max(horizontal, vertical));
}

float4 main(float4 position : SV_Position) : SV_Target {
  const int2 pixel = int2(position.xy);
  const float4 source = Source.Load(int3(pixel, 0));
  if (Mode == COPY_COLOR) return source;
  if (Mode == PQ_TO_SCRGB) return float4(Bt2020ToBt709(PQToLinear(source.rgb)) * 125.0, source.a);
  if (Mode == SCRGB_TO_PQ) return float4(QuantizeRgb10(LinearToPQ(Bt709ToBt2020(source.rgb) / 125.0)), source.a);

  const float3 sdr = LinearSdr(source.rgb);
  // NGX TrueHDR expects encoded SDR in a normalized 8/10-bit surface.
  // The fresh 10-bit resource retains reference-relative SDR, not HDR PQ.
  if (Mode == SDR_TO_MODEL) return float4(QuantizeRgb10(SrgbEncode(sdr)), source.a);
  const float3 reference = sdr * PaperWhiteNits;
  float3 nits = reference;
  if (Mode != REFERENCE_WHITE) {
    uint2 size;
    Source.GetDimensions(size.x, size.y);
    float protection = 0.0;
    const float white = min(sdr.r, min(sdr.g, sdr.b));
    const float chroma = max(sdr.r, max(sdr.g, sdr.b)) - white;
    // A flat SDR frame has no UI plane. Only attenuate near-white strokes
    // continued on one axis and bracketed by darker pixels on the other.
    [branch]
    if (HudProtection > 0.0 && white > 0.40 && chroma < 0.18) {
      const int radius = max(2, int(round(float(size.y) / 432.0)));
      const int2 limit = int2(size) - 1;
      const float center = Luminance(source.rgb);
      float stroke = StrokeAtRadius(pixel, limit, radius, center);
      [branch]
      if (stroke < 1.0) {
        // Bold or enlarged glyphs can cover the entire inner footprint.
        stroke = max(stroke, StrokeAtRadius(pixel, limit, 2 * radius + 1, center));
      }
      protection = HudProtection * smoothstep(0.40, 0.75, white)
                   * (1.0 - smoothstep(0.05, 0.18, chroma)) * stroke;
    }

    if (Mode == TRUEHDR_SCRGB || Mode == TRUEHDR_PQ) {
      // The SDK already applied its own saturation and contrast. Keep the
      // original alpha and blend in absolute linear light, including for PQ.
      const float3 model = Auxiliary.Load(int3(pixel, 0)).rgb;
      if (all((asuint(model) & 0x7f800000u) != 0x7f800000u)) {
        float3 model_nits = model * 80.0;
        [branch]
        if (Mode == TRUEHDR_PQ) {
          model_nits = Bt2020ToBt709(PQToLinear(model)) * 10000.0;
        }
        // Align the near-black toe with the sRGB reference. Fade out the
        // correction as the SDK grade departs from neutral, reaching zero
        // at either control's endpoints (in particular, monochrome).
        const float neutral = saturate(1.0 - abs(Saturation - 1.0)) * saturate(1.0 - abs(Contrast - 1.0));
        // A dark source can contain a feature the model legitimately recovered.
        // Correct the toe only while both signals remain in the shadow range.
        const float shadow_level = max(Luminance(sdr), Luminance(model_nits) / PaperWhiteNits);
        const float toe = 1.0 - smoothstep(0.0025, 0.015, shadow_level);
        const float model_weight = HighlightStrength * (1.0 - neutral * toe);
        nits = lerp(reference, model_nits, model_weight);
      }
    } else if (Mode == BOOST || Mode == HANS) {
      float availability = HighlightStrength;
      if (Mode == HANS && HansStrength > 0.0) {
        const float map = Auxiliary.SampleLevel(LinearClamp, position.xy / float2(size), 0).r;
        const float selected = lerp(0.20, 1.0, saturate(map));
        availability *= HansStrength >= 1.0 ? selected : lerp(1.0, selected, HansStrength);
      }

      // RenoFX C-infinity inverse tone map in Yf mode, unit input peak
      // and ramp intensity. Compute the gain from the displacement so
      // values below the start (including black) are unchanged.
      const float yf = dot(sdr, YF_NORMALIZED);
      const float start = 0.15;
      const float u = saturate((yf - start) / (1.0 - start));
      const float x = min(u * 4.0, 1.0);
      const float onset = rcp(1.0 + exp2((1.0 - 2.0 * x) / max(x * (1.0 - x), 1e-6)));
      const float ratio = (1.0 - start) / (max(PeakNits / PaperWhiteNits, 1.0) - start);
      const float denominator = max(1.0 - (1.0 - ratio) * u * onset, ratio);
      float boosted = yf + availability * (1.0 - start) * u * (rcp(denominator) - 1.0);
      [branch]
      if (Contrast != 1.0 && boosted > 0.0) {
        // RenoFX's anchored contrast softens displacement above 18% gray.
        const float stops = log2(boosted / 0.18);
        const float delta = (Contrast - 1.0) * max(stops, 0.0);
        const float falloff = exp2(-rcp(max(abs(delta), 1e-20)));
        boosted = 0.18 * exp2(min(stops, 0.0) * Contrast + max(stops, 0.0)
                             + delta / (1.0 + abs(delta) * falloff));
      }
      const float3 graded = lerp(Luminance(sdr).xxx, sdr, Saturation);
      nits = graded * (PaperWhiteNits * boosted / max(yf, 1e-8));
    }
    nits = lerp(nits, reference, protection);
  }

  // Bound chroma along a constant-luminance ray in the delivery gamut.
  // Clipping channels in BT.709 would discard legal wide-gamut highlights.
  float3 wide = Bt709ToBt2020(nits);
  const float minimum = min(wide.r, min(wide.g, wide.b));
  if (minimum < 0.0) {
    const float y = max(0.0, Luminance(nits));
    wide = lerp(y.xxx, wide, y / max(y - minimum, 1e-8));
  }
  wide *= PeakNits / max(PeakNits, max(wide.r, max(wide.g, wide.b)));
  if (OutputEncoding == OUTPUT_PQ) {
    // Keep the sub-code dither fixed in screen space across frame repeats.
    const float dither = all(wide <= 0.0) ? 0.0
        : frac(dot(position.xy, float2(0.754877666, 0.569840296))) - 0.5;
    return float4(QuantizeRgb10(LinearToPQ(wide / 10000.0) + dither / 1023.0), source.a);
  }
  return float4(Bt2020ToBt709(wide) / 80.0, source.a);
}
