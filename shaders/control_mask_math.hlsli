// Colour protection is identical for adapters with valid, same-domain samples.
// Resource binding, coordinate mapping and late depth proof stay with the caller.
float ControlMaskDepthKeep(float depth_value, bool inverted, float fade_start, float fade_end) {
  if (inverted) {
    depth_value = 1.0 - depth_value;
  }
  float keep = 1.0;
  if (depth_value >= 0.0 && depth_value <= 1.0) {
    keep = 1.0 - smoothstep(fade_start, fade_end, depth_value);
  }
  return keep;
}

// Estimated inverse depth is relative, with larger values closer and zero
// reserved for unknown. Native device-depth endpoints cannot be applied to it.
static const uint kControlMaskEstimatedDepth = 2u;
static const uint kControlMaskDepthSampleSide = 4u;
static const uint kControlMaskDepthSamples = kControlMaskDepthSampleSide * kControlMaskDepthSampleSide;

uint2 ControlMaskDepthPoint(uint packed) {
  return uint2(packed & 0xffffu, packed >> 16);
}

bool ControlMaskValidEstimate(float inverse_depth) {
  return inverse_depth > 0.0 && inverse_depth <= 1.0;
}

bool ControlMaskValidDepthRange(float2 range) {
  // Do not amplify quantization in a nearly flat R16F estimate.
  return range.x > 0.0 && range.y <= 1.0
      && range.y - range.x > max(range.y / 256.0, 2.38418579e-7);
}

float2 ControlMaskUpdateEstimatedDepthRange(Texture2D<float> depth, uint2 first, uint2 last, float2 previous) {
  float2 low = 2.0;
  float2 high = 0.0;
  uint valid = 0u;
  // Sample the current view for validity, not to rescale a continuous scene.
  // Ignore one extreme on either side when we establish a range.
  [unroll] for (uint i = 0u; i < kControlMaskDepthSamples; ++i) {
    const uint2 sample = uint2(i % kControlMaskDepthSampleSide, i / kControlMaskDepthSampleSide);
    const uint2 texel = first + (2u * sample + 1u) * (last - first) / (2u * kControlMaskDepthSampleSide);
    const float inverse_depth = depth.Load(int3(texel, 0));
    if (ControlMaskValidEstimate(inverse_depth)) {
      low.y = min(low.y, max(low.x, inverse_depth));
      low.x = min(low.x, inverse_depth);
      high.y = max(high.y, min(high.x, inverse_depth));
      high.x = max(high.x, inverse_depth);
      ++valid;
    }
  }
  float2 limits = 0.0;
  if (valid >= 4u) {
    const float2 current = float2(low.y, high.y);
    const bool has_span = ControlMaskValidDepthRange(current);
    const float2 anchored = float2(previous.x, abs(previous.y));
    if (ControlMaskValidDepthRange(anchored)) {
      // A GPU-resolved plane is flat over the bound view. Disable its fade
      // and retain the scale for when varied scene depth returns.
      limits = float2(anchored.x, has_span ? anchored.y : -anchored.y);
    } else if (has_span) {
      limits = current;
    }
  }
  // An unavailable view (including an all-unknown cut) cannot carry a range.
  return limits;
}

float ControlMaskEstimatedDepthKeep(float inverse_depth, float2 range, float fade_start, float fade_end) {
  float keep = 1.0;
  if (ControlMaskValidEstimate(inverse_depth) && ControlMaskValidDepthRange(range)) {
    const float2 inverse_fade = lerp(range.y, range.x, float2(fade_end, fade_start));
    if (inverse_fade.x < inverse_fade.y) {
      keep = smoothstep(inverse_fade.x, inverse_fade.y, inverse_depth);
    }
  }
  return keep;
}

float ControlMaskMotionKeep(float2 motion_vector, float2 pixel_scale, float fade_start, float fade_end) {
  const float speed = length(motion_vector * pixel_scale);
  float keep = 1.0;
  if (all(isfinite(motion_vector)) && isfinite(speed)) {
    keep = 1.0 - smoothstep(fade_start, fade_end, speed);
  }
  return keep;
}

float ControlMaskRed(float red, float depth_keep, float motion_keep) {
  return red * min(depth_keep, motion_keep);
}
