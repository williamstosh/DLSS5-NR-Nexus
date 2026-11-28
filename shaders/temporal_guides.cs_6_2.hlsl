/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
cbuffer Settings : register(b0) {
  uint width, height, analysis_width, analysis_height;
  uint mode, warmed, transfer_function, history_ready;
  uint anchor_width, anchor_height, anchor_chain_count, anchor_ready;
  float viewport_scale_x, viewport_scale_y, viewport_offset_x, viewport_offset_y;
  float4 motion_view;
  float2 motion_to_uv; uint has_native_motion, has_native_depth;
  float4 depth_view;
  uint4 padding;
  float4 source_visible;
}
Texture2D<float4> Current : register(t0);
Texture2D<float4> Previous : register(t1);
Texture2D<int2> Flow : register(t2);
Texture2D<uint> SceneChange : register(t3);
StructuredBuffer<float> AnchorDepth : register(t4);
Texture2D<float> PreviousDepth : register(t5);
Texture2D<float2> MotionChain[8] : register(t6);
Texture2D<float> CurrentConfidence : register(t14);
Texture2D<float2> CurrentMotion : register(t15);
Texture2D<float2> NativeMotion : register(t16);
Texture2D<float> NativeDepth : register(t17);
Texture2D<float4> CurrentSource : register(t18);
Texture2D<float4> PreviousSource : register(t19);
RWTexture2D<float4> Analysis : register(u0);
RWTexture2D<float2> Motion : register(u1);
RWTexture2D<float> Confidence : register(u2);
RWStructuredBuffer<float> ModelInput : register(u3);
RWTexture2D<float> Depth : register(u4);
RWStructuredBuffer<float> Alignment : register(u5);
SamplerState LinearClamp : register(s0);

float Luminance(float3 value) {
  return dot(max(value, 0.0), float3(0.2126, 0.7152, 0.0722));
}

float3 PhotoColor(float3 value) {
  value = max(value, 0.0);
  if (transfer_function == 1) {
    const float3 power_value = pow(value, 1.0 / 78.84375);
    value = 10000.0 * pow(max(power_value - 0.8359375, 0.0) / max(18.8515625 - 18.6875 * power_value, 1e-6), 1.0 / 0.1593017578125);
    value = mul(float3x3(1.660491, -0.587641, -0.072850, -0.124550, 1.132900, -0.008349, -0.018151, -0.100579, 1.118730), value) / 80.0;
  }
  if (transfer_function != 0) {
    value = max(value, 0.0);
    value = value / (1.0 + value);
    value = pow(value, 1.0 / 2.2);
  }
  return saturate(value);
}

float DetailMatch(float2 uv, float2 spacing, float3 current_patch[5]) {
  const float2 x = float2(spacing.x, 0.0);
  const float2 y = float2(0.0, spacing.y);
  const float3 error = 2.0 * abs(current_patch[0] - PreviousSource.SampleLevel(LinearClamp, uv, 0).rgb)
      + abs(current_patch[1] - PreviousSource.SampleLevel(LinearClamp, uv - x, 0).rgb)
      + abs(current_patch[2] - PreviousSource.SampleLevel(LinearClamp, uv + x, 0).rgb)
      + abs(current_patch[3] - PreviousSource.SampleLevel(LinearClamp, uv - y, 0).rgb)
      + abs(current_patch[4] - PreviousSource.SampleLevel(LinearClamp, uv + y, 0).rgb);
  return dot(error, 1.0 / 18.0);
}

float SampleAnchor(float2 uv) {
  [loop] for (uint index = 0; index < anchor_chain_count; ++index) {
    uv += MotionChain[index].SampleLevel(LinearClamp, uv, 0);
    if (any(uv < 0.0) || any(uv > 1.0)) return 0.0;
  }
  uv = (uv - source_visible.zw) / source_visible.xy;
  if (any(uv < 0.0) || any(uv > 1.0)) return 0.0;
  uv = uv * float2(viewport_scale_x, viewport_scale_y) + float2(viewport_offset_x, viewport_offset_y);
  const float2 position = uv * float2(anchor_width, anchor_height) - 0.5;
  const int2 first = clamp(int2(floor(position)), int2(0, 0), int2(anchor_width, anchor_height) - 1);
  const int2 second = min(first + 1, int2(anchor_width, anchor_height) - 1);
  const float2 blend = frac(position);
  const float value = lerp(lerp(AnchorDepth[first.y * anchor_width + first.x], AnchorDepth[first.y * anchor_width + second.x], blend.x),
      lerp(AnchorDepth[second.y * anchor_width + first.x], AnchorDepth[second.y * anchor_width + second.x], blend.x), blend.y);
  // One fixed monotone mapping anchors the relative inverse-depth domain.
  // Later anchors are aligned to the propagated domain, not normalized per frame.
  return max(value, 0.0) / (max(value, 0.0) + 4.0);
}

groupshared float sums[6][64];

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID, uint group_index : SV_GroupIndex) {
  const uint2 pixel = dispatch_id.xy;
  if (mode == 0) {
    if (any(pixel >= uint2(analysis_width, analysis_height))) return;
    const float2 uv = (pixel + 0.5) / float2(analysis_width, analysis_height) * source_visible.xy + source_visible.zw;
    const float3 color = Current.SampleLevel(LinearClamp, uv, 0).rgb;
    // RGB is left in the transfer domain required by the AMD estimator.
    // Alpha is unused by optical flow; it stores the cheap matching proxy.
    Analysis[pixel] = float4(color, Luminance(PhotoColor(color)));
    return;
  }
  if (mode == 2) {
    if (any(pixel >= uint2(anchor_width, anchor_height))) return;
    const float2 uv = ((pixel + 0.5) / float2(anchor_width, anchor_height) - float2(viewport_offset_x, viewport_offset_y))
        / float2(viewport_scale_x, viewport_scale_y);
    float3 color = float3(0.485, 0.456, 0.406);
    if (all(uv >= 0.0) && all(uv <= 1.0)) color = PhotoColor(Current.SampleLevel(LinearClamp, uv * source_visible.xy + source_visible.zw, 0).rgb);
    color = (color - float3(0.485, 0.456, 0.406)) / float3(0.229, 0.224, 0.225);
    const uint offset = pixel.y * anchor_width + pixel.x;
    const uint plane = anchor_width * anchor_height;
    ModelInput[offset] = color.r;
    ModelInput[offset + plane] = color.g;
    ModelInput[offset + plane * 2] = color.b;
    return;
  }
  if (mode == 10) {
    const float2 center = (float2(pixel) + 0.5) / 8.0;
    float total = 0.0;
    [unroll] for (int y = -1; y <= 1; y += 2) {
      [unroll] for (int x = -1; x <= 1; x += 2) {
        const float2 uv = (center + float2(x, y) / 32.0) * source_visible.xy + source_visible.zw;
        total += Luminance(PhotoColor(Current.SampleLevel(LinearClamp, uv, 0).rgb));
      }
    }
    Alignment[group_index] = total * 0.25;
    return;
  }
  if (mode == 4 || mode == 5) {
    float total_weight = 0.0, x_sum = 0.0, y_sum = 0.0, xx_sum = 0.0, xy_sum = 0.0;
    float visible_history = 0.0;
    for (uint sample_index = group_index; sample_index < 2304; sample_index += 64) {
      const float2 uv = (float2(sample_index % 64, sample_index / 64) + 0.5) / float2(64, 36);
      const float2 old_uv = uv + CurrentMotion.SampleLevel(LinearClamp, uv, 0);
      const float x = (anchor_ready != 0 ? SampleAnchor(uv) : 0.0);
      const float y = PreviousDepth.SampleLevel(LinearClamp, old_uv, 0);
      float weight = CurrentConfidence.SampleLevel(LinearClamp, uv, 0);
      const bool covered = y > 0.0 && weight >= 0.5 && all(old_uv >= 0.0) && all(old_uv <= 1.0);
      visible_history += covered ? 1.0 : 0.0;
      if (!covered || x <= 0.0) weight = 0.0;
      const float2 texel = 1.0 / float2(width, height);
      const float edge = abs(y - PreviousDepth.SampleLevel(LinearClamp, old_uv + texel, 0));
      weight *= saturate(1.0 - edge * 20.0);
      if (mode == 5) weight *= min(1.0, 0.025 / max(abs(Alignment[0] * x + Alignment[1] - y), 1e-5));
      total_weight += weight;
      x_sum += weight * x; y_sum += weight * y;
      xx_sum += weight * x * x; xy_sum += weight * x * y;
    }
    sums[0][group_index] = total_weight;
    sums[1][group_index] = x_sum; sums[2][group_index] = y_sum;
    sums[3][group_index] = xx_sum; sums[4][group_index] = xy_sum;
    sums[5][group_index] = visible_history;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32; stride != 0; stride >>= 1) {
      if (group_index < stride) {
        [unroll] for (uint item = 0; item < 6; ++item) sums[item][group_index] += sums[item][group_index + stride];
      }
      GroupMemoryBarrierWithGroupSync();
    }
    if (group_index == 0) {
      const float denominator = sums[0][0] * sums[3][0] - sums[1][0] * sums[1][0];
      const float scale = (sums[0][0] * sums[4][0] - sums[1][0] * sums[2][0]) / max(denominator, 1e-5);
      const bool aligned = sums[0][0] >= 32.0 && denominator > 1e-5 && scale > 0.0 && scale < 8.0;
      Alignment[0] = aligned ? scale : 1.0;
      Alignment[1] = aligned ? (sums[2][0] - scale * sums[1][0]) / sums[0][0] : 0.0;
      Alignment[2] = aligned ? 1.0 : 0.0;
      Alignment[3] = sums[5][0] / 2304.0;
      Alignment[4] = has_native_motion == 0 && (SceneChange.Load(int3(1, 0, 0)) & 0xfu) != 0
          ? 1.0 : 0.0;
    }
    return;
  }
  if (any(pixel >= uint2(width, height))) return;
  const float2 uv = (pixel + 0.5) / float2(width, height);
  const bool flow_ready = warmed != 0 && (SceneChange.Load(int3(1, 0, 0)) & 0xfu) == 0;
  if (mode == 9) {
    const float value = NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0);
    Depth[pixel] = saturate(padding.x != 0 ? value : 1.0 - value);
    return;
  }
  if (mode == 3) {
    const float2 previous_uv = uv + CurrentMotion.SampleLevel(LinearClamp, uv, 0);
    const float confidence = CurrentConfidence.SampleLevel(LinearClamp, uv, 0);
    float old_depth = history_ready != 0 && flow_ready && all(previous_uv >= 0.0) && all(previous_uv <= 1.0)
        ? PreviousDepth.SampleLevel(LinearClamp, previous_uv, 0) : 0.0;
    const float anchor = anchor_ready != 0 ? SampleAnchor(uv) : 0.0;
    float value = old_depth;
    if (anchor > 0.0) {
      const float aligned = saturate(Alignment[0] * anchor + Alignment[1]);
      const float difference = abs(aligned - old_depth);
      const float weight = old_depth <= 0.0 ? 1.0 : max(1.0 - confidence, difference > 0.12 ? 0.8 : 0.15);
      value = lerp(old_depth, aligned, weight);
    }
    if (confidence < 0.15 && anchor <= 0.0) value = 0.0;
    if (value <= 0.0 && history_ready != 0 && flow_ready) {
      // An uncovered pixel can borrow only from a nearby matched surface
      // of similar current color, never from the occluding old pixel.
      const float luma = Luminance(PhotoColor(Current.SampleLevel(LinearClamp, uv, 0).rgb));
      const float2 texel = 2.0 / float2(width, height);
      float best = 0.055;
      [unroll] for (uint side = 0; side < 4; ++side) {
        const float2 offset = side == 0 ? float2(texel.x, 0.0) : side == 1 ? float2(-texel.x, 0.0)
            : side == 2 ? float2(0.0, texel.y) : float2(0.0, -texel.y);
        const float2 sample_uv = uv + offset;
        const float neighbor_confidence = CurrentConfidence.SampleLevel(LinearClamp, sample_uv, 0);
        const float difference = abs(luma - Luminance(PhotoColor(Current.SampleLevel(LinearClamp, sample_uv, 0).rgb)));
        if (neighbor_confidence < 0.6 || difference >= best) continue;
        const float2 old_sample = sample_uv + CurrentMotion.SampleLevel(LinearClamp, sample_uv, 0);
        if (any(old_sample < 0.0) || any(old_sample > 1.0)) continue;
        const float neighbor_depth = PreviousDepth.SampleLevel(LinearClamp, old_sample, 0);
        if (neighbor_depth > 0.0) {
          value = neighbor_depth;
          best = difference;
        }
      }
    }
    Depth[pixel] = saturate(value);
    return;
  }
  if (mode == 6) {
    const float2 vector = NativeMotion.SampleLevel(LinearClamp, uv * motion_view.xy + motion_view.zw, 0) * motion_to_uv
        + asfloat(padding.yz);
    const float2 old_uv = uv + vector;
    const bool covered = all(old_uv >= 0.0) && all(old_uv <= 1.0);
    Motion[pixel] = vector;
    Confidence[pixel] = warmed != 0 && covered ? 1.0 : 0.0;
    return;
  }
  const float native_depth = has_native_depth != 0
      ? NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0) : 0.0;
  uint flow_width, flow_height;
  Flow.GetDimensions(flow_width, flow_height);
  const float2 local_uv = (uv - source_visible.zw) / source_visible.xy;
  if (any(local_uv < 0.0) || any(local_uv > 1.0)) {
    Motion[pixel] = 0.0;
    Confidence[pixel] = 0.0;
    return;
  }
  const int2 cell = min(int2(local_uv * float2(analysis_width, analysis_height) / 8.0), int2(flow_width, flow_height) - 1);
  const float current_luma = Current.SampleLevel(LinearClamp, local_uv, 0).a;
  const float2 texel = 1.0 / float2(analysis_width, analysis_height);
  const float2 current_gradient = float2(Current.SampleLevel(LinearClamp, local_uv + float2(texel.x, 0), 0).a,
      Current.SampleLevel(LinearClamp, local_uv + float2(0, texel.y), 0).a) - current_luma;
  const float relative_contrast = max(abs(current_gradient.x) + abs(current_gradient.y), 0.02);
  float best_error = 1e10;
  float2 vector = 0.0;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      const float2 candidate = float2(Flow.Load(int3(clamp(cell + int2(x, y), int2(0, 0), int2(flow_width, flow_height) - 1), 0)))
          / float2(analysis_width, analysis_height);
      const float2 old_uv = local_uv + candidate;
      if (any(old_uv < 0.0) || any(old_uv > 1.0)) continue;
      const float old_luma = Previous.SampleLevel(LinearClamp, old_uv, 0).a;
      const float2 old_gradient = float2(Previous.SampleLevel(LinearClamp, old_uv + float2(texel.x, 0), 0).a,
          Previous.SampleLevel(LinearClamp, old_uv + float2(0, texel.y), 0).a) - old_luma;
      // Local normalized residual and gradients are less sensitive to a global
      // exposure change than absolute RGB distance. The neighborhood chooses
      // motion within the matching surface rather than blending across edges.
      const float2 candidate_uv = (((float2(cell + int2(x, y)) + 0.5) * 8.0) / float2(analysis_width, analysis_height))
          * source_visible.xy + source_visible.zw;
      const float candidate_depth = has_native_depth != 0
          ? NativeDepth.SampleLevel(LinearClamp, candidate_uv * depth_view.xy + depth_view.zw, 0) : native_depth;
      const float depth_difference = abs(native_depth - candidate_depth) / max(max(abs(native_depth), abs(candidate_depth)), 0.01);
      const float exposure_match = clamp(current_luma / max(old_luma, 0.02), 0.5, 2.0);
      const float2 difference = abs(current_gradient - old_gradient * exposure_match);
      const float structure_error = (difference.x + difference.y) / relative_contrast;
      const float luminance_error = abs(current_luma - old_luma) / max(current_luma + old_luma, 0.1);
      const float error = 0.65 * luminance_error + 0.25 * structure_error
          + depth_difference * 0.2 + 0.004 * (abs(x) + abs(y));
      if (error < best_error) { best_error = error; vector = candidate; }
    }
  }
  // Integer OF tiles can miss thin or slow motion. A wider source-pixel
  // patch follows the edge on both sides without moving an unobserved
  // region just because a neighboring coarse tile was nonzero.
  if (flow_ready && all(vector == 0.0)) {
    uint source_width, source_height;
    CurrentSource.GetDimensions(source_width, source_height);
    const float2 source_texel = 1.0 / float2(source_width, source_height);
    const int2 radius = int2(clamp(ceil(2.0 * texel * source_visible.xy / source_texel), 1.0, 8.0));
    const float2 spacing = max(1.0, 0.75 * radius) * source_texel;
    const float2 x = float2(spacing.x, 0.0);
    const float2 y = float2(0.0, spacing.y);
    const float3 current_patch[5] = {CurrentSource.SampleLevel(LinearClamp, uv, 0).rgb,
        CurrentSource.SampleLevel(LinearClamp, uv - x, 0).rgb,
        CurrentSource.SampleLevel(LinearClamp, uv + x, 0).rgb,
        CurrentSource.SampleLevel(LinearClamp, uv - y, 0).rgb,
        CurrentSource.SampleLevel(LinearClamp, uv + y, 0).rgb};
    const float original_error = DetailMatch(uv, spacing, current_patch);
    if (original_error > 0.0015) {
      float refined_error = original_error;
      float2 delta = 0.0;
      [unroll] for (uint axis = 0; axis < 2; ++axis) {
        const float2 direction = (axis == 0 ? float2(source_texel.x, 0) : float2(0, source_texel.y));
        const float2 center = delta;
        [loop] for (int step = -radius[axis]; step <= radius[axis]; ++step) {
          if (step == 0) continue;
          const float2 candidate = center + direction * step;
          const float2 local = local_uv + candidate / source_visible.xy;
          if (any(local < 0.0) || any(local > 1.0)) continue;
          const float error = DetailMatch(uv + candidate, spacing, current_patch)
              + 0.0006 * length(candidate / source_texel);
          if (error < refined_error) {
            refined_error = error;
            delta = candidate;
          }
        }
      }
      if (refined_error < original_error * 0.77 && original_error - refined_error > 0.001) {
        vector = delta / source_visible.xy;
        best_error = min(best_error, refined_error);
      }
    }
  }
  Motion[pixel] = flow_ready ? vector * source_visible.xy : float2(0.0, 0.0);
  Confidence[pixel] = flow_ready ? saturate(1.0 - best_error * 3.0) : 0.0;
}
