/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#ifndef NR_NEXUS_HDR_BRIGHTNESS_HLSLI
#define NR_NEXUS_HDR_BRIGHTNESS_HLSLI

// Work in signed linear RGB, in source units. Both the highlight mask and
// the shadow floor come from the untouched image, never a previous edit.
struct HdrEditRange {
  float weight;
  float lower;
  float upper;
  float black_anchor;
  float shadow_knee;
};

HdrEditRange HdrRange(float3 source, float white, float divisor, float strength, bool darkening) {
  const float reference = white > 0.0 ? white : divisor;
  const float peak = max(source.r, max(source.g, source.b));
  const float y = max(Luminance(source), 0.0);
  // Start returning the source sooner if the proxy shoulder compressed it.
  const float shoulder = smoothstep(0.75, 1.5, peak / divisor);
  const float highlights = smoothstep(0.5 - 0.25 * shoulder, 1.0, peak / reference);
  const float shadows = darkening ? 1.0 : smoothstep(1.0 / 2048.0, 1.0 / 128.0, y / reference);
  const float editable = shadows * (1.0 - highlights);

  // Spend a shared budget only in the shadow/highlight transition. An
  // ordinary midtone must carry the full model edit into the next pass.
  const float protection = strength * (1.0 - editable);
  const float slack = max(y, reference / 128.0) * ((1.0 - protection) / max(protection, 1e-8));
  HdrEditRange limits;
  limits.shadow_knee = reference / 2048.0;
  // Fade out over one stop of original shadow light. A midtone pushed into near-black
  // by the model is still a midtone edit and keeps its full strength.
  const float shadow_anchor_weight = 1.0 - smoothstep(20.0 * limits.shadow_knee, 40.0 * limits.shadow_knee, y);
  limits.black_anchor = min(y, limits.shadow_knee) * strength * shadow_anchor_weight;
  limits.weight = 1.0 - protection;
  limits.lower = y * (1.0 - 0.25 * editable) - slack;
  limits.upper = y * (1.0 + editable / 3.0) + slack;
  return limits;
}

bool FiniteHdr(float3 rgb) {
  return all((asuint(rgb) & 0x7f800000u) != 0x7f800000u);
}

// Only the new edit spends the remaining range. A neutral pass keeps the
// earlier result, and edits in the opposite direction regain room.
float3 ProtectHdrBrightness(float3 source, float3 current, float3 edited,
                            float white, float divisor, float strength) {
  float3 result = edited;
  if (strength > 0.0 && FiniteHdr(source) && FiniteHdr(current)) {
    const float current_y = Luminance(current);
    const float edited_y = Luminance(edited);
    const float dy = edited_y - current_y;
    const HdrEditRange limits = HdrRange(source, white, divisor, strength, dy < 0.0);
    if (!FiniteHdr(edited) || limits.weight <= 0.0) {
      result = source;
    } else {
      float gain = 1.0;
      if (limits.weight < 1.0) {
        const float room = max(0.0, dy >= 0.0 ? limits.upper - current_y : current_y - limits.lower);
        gain = limits.weight * (room / max(room + limits.weight * abs(dy), 1e-20));
      }
      if (dy < 0.0 && edited_y < 4.0 * limits.shadow_knee) {
        // Darken only the part above the original black anchor. Fade the anchor
        // over two stops of the *edited* light: a brighter source cannot abruptly
        // release a stronger edit halfway up a smooth shadow ramp.
        const float editable = saturate((current_y - limits.black_anchor)
            / max(current_y - min(edited_y, 0.0), 1e-20));
        const float release = smoothstep(limits.shadow_knee, 4.0 * limits.shadow_knee, edited_y);
        gain *= lerp(editable, 1.0, release);
      }
      if (gain < 1.0) {
        result = lerp(current, edited, gain);
      }
    }
  }
  return result;
}

// History already carries a protected edit. Only shorten it if the new
// reference requires it, so a static scene does not lose contrast on reuse.
float3 LimitTransportedHdrEdit(float3 source, float3 edited, float white, float divisor, float strength) {
  float3 result = edited;
  if (strength > 0.0 && FiniteHdr(source)) {
    const float y = Luminance(source);
    const float applied = Luminance(edited);
    const HdrEditRange limits = HdrRange(source, white, divisor, strength, applied < y);
    if (!FiniteHdr(edited) || limits.weight <= 0.0) {
      result = source;
    } else if (limits.weight < 1.0 || (applied < y && applied < limits.black_anchor)) {
      const float lower = (applied < y ? max(limits.lower, limits.black_anchor) : limits.lower);
      const float bounded = clamp(applied, lower, limits.upper);
      if (bounded != applied) {
        result = lerp(source, edited, saturate((bounded - y) / (applied - y)));
      }
    }
  }
  return result;
}

#endif
