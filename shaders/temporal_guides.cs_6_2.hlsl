/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
cbuffer Settings : register(b0) {
  uint width, height, analysis_width, analysis_height;
  uint mode, warmed, transfer_function, history_ready;
  uint anchor_width, anchor_height, anchor_chain_count, anchor_ready;
  float viewport_scale_x, viewport_scale_y, viewport_offset_x, viewport_offset_y;
  float4 motion_view;
  float2 motion_to_uv; uint has_native_motion, has_native_depth;
  float4 depth_view;
  uint4 padding;  // Model sample bounds, or HQ search step and guide scheduling constants.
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
#if defined(NR_NEXUS_AMD_FLOW_HQ)
// Independently verified current-grid seeds. xy is current-to-previous
// displacement in analysis pixels, z is match confidence and w is peak separation.
Texture2D<float4> HqFlow : register(t20);
ByteAddressBuffer ContourCandidates : register(t21);
#endif
RWTexture2D<float4> Analysis : register(u0);
RWTexture2D<float2> Motion : register(u1);
RWTexture2D<float> Confidence : register(u2);
RWStructuredBuffer<float> ModelInput : register(u3);
RWTexture2D<float> Depth : register(u4);
RWByteAddressBuffer Alignment : register(u5);
SamplerState LinearClamp : register(s0);

#include "temporal_analysis_color.hlsli"

float3 ReadDetailPatch(Texture2D<float4> source, float2 uv, float2 spacing, float4 centers, out float3 patch[4]) {
  const float2 x = float2(spacing.x, 0.0);
  const float2 y = float2(0.0, spacing.y);
  const float3 center = source.SampleLevel(LinearClamp, clamp(uv, centers.xy, centers.zw), 0).rgb;
  patch[0] = source.SampleLevel(LinearClamp, clamp(uv - x, centers.xy, centers.zw), 0).rgb - center;
  patch[1] = source.SampleLevel(LinearClamp, clamp(uv + x, centers.xy, centers.zw), 0).rgb - center;
  patch[2] = source.SampleLevel(LinearClamp, clamp(uv - y, centers.xy, centers.zw), 0).rgb - center;
  patch[3] = source.SampleLevel(LinearClamp, clamp(uv + y, centers.xy, centers.zw), 0).rgb - center;
  return center;
}

float DetailContrast(float3 patch[4]) {
  return dot(abs(patch[0]) + abs(patch[1]) + abs(patch[2]) + abs(patch[3]), 1.0 / 12.0);
}

float DetailMatch(float2 uv, float2 spacing, float4 centers, float3 current_center, float3 current_patch[4],
                  float current_contrast, out float3 previous_center) {
  float3 previous_patch[4];
  previous_center = ReadDetailPatch(PreviousSource, uv, spacing, centers, previous_patch);
  // Center-relative taps remove an exposure offset. A single bounded contrast
  // scale covers local gain changes without treating different RGB edges alike.
  const float gain = clamp(current_contrast / max(DetailContrast(previous_patch), 1e-4), 0.5, 2.0);
  const float3 error = abs(current_patch[0] - previous_patch[0] * gain)
      + abs(current_patch[1] - previous_patch[1] * gain)
      + abs(current_patch[2] - previous_patch[2] * gain)
      + abs(current_patch[3] - previous_patch[3] * gain);
  return dot(error, 1.0 / 12.0) + SurfaceColorPenalty(current_center, previous_center);
}

float SurfaceDetailMatch(float2 uv, float2 spacing, float4 centers, float3 current_center,
                         float3 current_patch[4], bool4 supported_taps, uint support_count) {
  float3 previous_patch[4];
  const float3 previous_center = ReadDetailPatch(PreviousSource, uv, spacing, centers, previous_patch);
  const float gain = clamp(dot(current_center, 1.0) / max(dot(previous_center, 1.0), 0.001), 0.5, 2.0);
  const float3 center_difference = current_center - previous_center * gain;
  float3 residual = abs(center_difference);
  [unroll] for (uint tap = 0; tap < 4; ++tap) {
    if (supported_taps[tap]) {
      residual += abs(center_difference + current_patch[tap] - previous_patch[tap] * gain);
    }
  }
  const float brightness = max(0.05, dot(current_center, 1.0 / 3.0));
  return SurfaceColorPenalty(current_center, previous_center)
      + 0.25 * dot(residual, 1.0 / 3.0) / (brightness * support_count);
}

#if defined(NR_NEXUS_AMD_FLOW_HQ)
#include "amd_flow_contour_gate.hlsli"
#include "amd_flow_guide_work.hlsli"

#if defined(NR_NEXUS_AMD_FLOW_GUIDE_PLAN)
void PlanNeighborTaps(float2 before_uv, float2 after_uv, float2 center_uv, float3 old_center,
                      uint lane_offset, out float3 before, out float3 after) {
  const uint4 active = WaveActiveBallot(true);
  const uint lane = WaveGetLaneIndex();
  const uint neighbor = lane ^ lane_offset;
  const uint word = (neighbor / 32u) & 3u;
  const bool available = neighbor < WaveGetLaneCount() && (active[word] & (1u << (neighbor % 32u))) != 0u;
  const uint candidate = available ? neighbor : lane;
  // Both reads precede the divergent sample branches so the supplying lane is still active.
  const float2 existing_uv = WaveReadLaneAt(center_uv, candidate);
  const float3 existing_rgb = WaveReadLaneAt(old_center, candidate);
  [branch] if (all(existing_uv == before_uv)) before = existing_rgb - old_center;
  else before = PreviousSource.SampleLevel(LinearClamp, before_uv, 0).rgb - old_center;
  [branch] if (all(existing_uv == after_uv)) after = existing_rgb - old_center;
  else after = PreviousSource.SampleLevel(LinearClamp, after_uv, 0).rgb - old_center;
}
#endif

float HqReprojectionError(float2 uv, float2 axis, float4 centers, float3 current_center,
                          float3 current_before, float3 current_after, bool require_same_color = false
#if defined(NR_NEXUS_AMD_FLOW_GUIDE_PLAN)
                          , int lane_stride = 0
#endif
) {
  if (!all(uv >= source_visible.zw) || !all(uv <= source_visible.zw + source_visible.xy)) return 1e10;
#if defined(NR_NEXUS_AMD_FLOW_GUIDE_PLAN)
  const float2 center_uv = clamp(uv, centers.xy, centers.zw);
  const float3 old_center = PreviousSource.SampleLevel(LinearClamp, center_uv, 0).rgb;
  const float2 before_uv = clamp(uv - axis, centers.xy, centers.zw);
  const float2 after_uv = clamp(uv + axis, centers.xy, centers.zw);
  float3 old_before;
  float3 old_after;
  [branch] if (lane_stride != 0) {
    PlanNeighborTaps(before_uv, after_uv, center_uv, old_center, uint(lane_stride), old_before, old_after);
  } else {
    old_before = PreviousSource.SampleLevel(LinearClamp, before_uv, 0).rgb - old_center;
    old_after = PreviousSource.SampleLevel(LinearClamp, after_uv, 0).rgb - old_center;
  }
#else
  const float3 old_center = PreviousSource.SampleLevel(LinearClamp, clamp(uv, centers.xy, centers.zw), 0).rgb;
  const float3 old_before = PreviousSource.SampleLevel(LinearClamp,
      clamp(uv - axis, centers.xy, centers.zw), 0).rgb - old_center;
  const float3 old_after = PreviousSource.SampleLevel(LinearClamp,
      clamp(uv + axis, centers.xy, centers.zw), 0).rgb - old_center;
#endif
  if (require_same_color && (any(uv - axis < centers.xy) || any(uv + axis > centers.zw)
      || SurfaceColorPenalty(current_center, old_center) > 0.065
      || SurfaceColorPenalty(current_center + current_before, old_center + old_before) > 0.065
      || SurfaceColorPenalty(current_center + current_after, old_center + old_after) > 0.065)) return 1e10;
  const float current_signal = dot(abs(current_center), 1.0 / 3.0);
  const float old_signal = dot(abs(old_center), 1.0 / 3.0);
  const float brightness = max(0.1, current_signal + old_signal);
  const float gain = clamp(current_signal / max(old_signal, 0.01), 0.5, 2.0);
  const float center_error = dot(abs(current_center - old_center), 1.0 / 3.0);
  const float gradient_error = max(dot(abs(current_before - old_before * gain), 1.0 / 3.0),
      dot(abs(current_after - old_after * gain), 1.0 / 3.0));
  return SurfaceColorPenalty(current_center, old_center) + (0.45 * center_error + 0.7 * gradient_error) / brightness;
}

bool HqContextSupports(float2 uv, float2 spacing, float4 centers, float3 reference_color,
                       float native_depth, float2 regular_motion, float2 candidate_motion) {
  float regular_cost = 0.0;
  float candidate_cost = 0.0;
  uint support = 0;
  [unroll] for (uint tap = 0; tap < 4; ++tap) {
    const float2 axis = (tap < 2 ? float2(spacing.x, 0.0) : float2(0.0, spacing.y));
    const float2 current_uv = uv + ((tap & 1u) != 0 ? axis : -axis);
    const float2 regular_uv = current_uv + regular_motion;
    const float2 candidate_uv = current_uv + candidate_motion;
    if (any(min(current_uv, min(regular_uv, candidate_uv)) < centers.xy)
        || any(max(current_uv, max(regular_uv, candidate_uv)) > centers.zw)) continue;
    const float3 current = CurrentSource.SampleLevel(LinearClamp, current_uv, 0).rgb;
    if (SurfaceColorPenalty(reference_color, current) > 0.065) continue;
    if (has_native_depth != 0) {
      if (!HqSameDepth(native_depth, current_uv)) continue;
    }
    const float3 regular = PreviousSource.SampleLevel(LinearClamp, regular_uv, 0).rgb;
    const float3 candidate = PreviousSource.SampleLevel(LinearClamp, candidate_uv, 0).rgb;
    const float scale = max(0.1, dot(abs(current), 1.0 / 3.0));
    const float regular_error = dot(abs(current - regular), 1.0 / 3.0) / scale;
    const float candidate_error = dot(abs(current - candidate), 1.0 / 3.0) / scale;
    if (candidate_error > regular_error + 0.03) return false;
    regular_cost += regular_error;
    candidate_cost += candidate_error;
    ++support;
  }
  return support >= 3 && candidate_cost <= 0.035 * support
      && candidate_cost + 0.012 * support < regular_cost;
}

static const int kHqBandProbeStep = 4;
static const int kHqBandRadius = 12;

float HqBandColorError(float3 reference, float3 sample) {
  const float signal = max(0.1, dot(abs(reference) + abs(sample), 1.0 / 3.0));
  return SurfaceColorPenalty(reference, sample) + dot(abs(reference - sample), 1.0 / 3.0) / signal;
}

bool HqBandHasEndpoints(Texture2D<float4> source, float2 center, float2 texel, float4 centers, float3 color) {
  if (any(center - kHqBandRadius * texel < centers.xy) || any(center + kHqBandRadius * texel > centers.zw)) return false;
  // Both endpoints must pass before either side needs to be bisected.
  [unroll] for (uint side = 0; side < 2; ++side) {
    const int sign = (side == 0 ? -1 : 1);
    const float2 direction = sign * texel;
    const float3 outside = source.SampleLevel(LinearClamp, center + kHqBandRadius * direction, 0).rgb;
    if (HqBandColorError(color, outside) < 0.15) return false;
  }
  return true;
}

int2 HqBandEdges(Texture2D<float4> source, float2 center, float2 texel, float4 centers, float3 color) {
  if (!HqBandHasEndpoints(source, center, texel, centers, color)) return 0;

  int2 edges;
  [unroll] for (uint side = 0; side < 2; ++side) {
    const int sign = (side == 0 ? -1 : 1);
    const float2 direction = sign * texel;
    int inner = 0;
    int outer = kHqBandRadius;
    [loop] while (outer - inner > 1) {
      const int middle = (inner + outer) / 2;
      const float3 tap = source.SampleLevel(LinearClamp, center + middle * direction, 0).rgb;
      if (HqBandColorError(color, tap) < 0.15) {
        inner = middle;
      } else {
        outer = middle;
      }
    }
    edges[side] = sign * outer;
  }
  return edges;
}

bool MatchHqBand(float2 uv, float2 normal, float2 tangent, float4 centers, float3 color,
                 int2 current_edges, float native_depth, float regular_error,
                 out float2 motion, out float error) {
  motion = 0.0;
  error = regular_error;
  [unroll] for (uint side = 0; side < 2; ++side) {
    const float2 outside_uv = uv + normal * current_edges[side];
    const float3 outside = CurrentSource.SampleLevel(LinearClamp, outside_uv, 0).rgb;
    if (SurfaceColorPenalty(color, outside) > 0.065) continue;
    if (has_native_depth == 0) return false;
    if (HqSameDepth(native_depth, outside_uv)) return false;
  }

  // A whole analysis block can belong to the background. Find an interior
  // point on the same narrow band independently, then align both boundaries.
  float best_score = 0.15;
  int best_step = 0;
  float3 previous_color = 0.0;
  bool saw_interior = false;
  bool left_interior = false;
  [loop] for (int step = -16; step <= 16; step += kHqBandProbeStep) {
    const float2 trial = uv + normal * step;
    if (any(trial < centers.xy) || any(trial > centers.zw)) continue;
    const float3 tap = PreviousSource.SampleLevel(LinearClamp, trial, 0).rgb;
    const float distance = HqBandColorError(color, tap);
    if (distance >= 0.15) {
      left_interior = saw_interior;
      continue;
    }
    if (left_interior) return false;
    saw_interior = true;
    const float score = distance + 0.0004 * abs(step);
    if (score < best_score) {
      best_score = score;
      best_step = step;
      previous_color = tap;
    }
  }
  if (best_score >= 0.15) return false;
  const int2 previous_edges = HqBandEdges(PreviousSource, uv + normal * best_step, normal, centers, previous_color);
  if (previous_edges.y - previous_edges.x - 1 < kHqBandProbeStep) return false;
  const int2 shift = best_step + previous_edges - current_edges;
  if (abs(shift.x - shift.y) > 1 || any(abs(shift) > 16)) return false;

  const float2 stored = GuideStoredMotion(0.5 * (shift.x + shift.y) * normal);
  const float2 old_uv = uv + stored;
  if (any(old_uv < centers.xy) || any(old_uv > centers.zw)) return false;
  float residual = HqBandColorError(color, PreviousSource.SampleLevel(LinearClamp, old_uv, 0).rgb);
  uint tangent_support = 0;
  [unroll] for (int side = -1; side <= 1; side += 2) {
    const float2 offset = side * 3.0 * tangent;
    if (any(min(uv, old_uv) + offset < centers.xy) || any(max(uv, old_uv) + offset > centers.zw)) continue;
    const float3 current = CurrentSource.SampleLevel(LinearClamp, uv + offset, 0).rgb;
    if (HqBandColorError(color, current) >= 0.15) continue;
    if (has_native_depth != 0) {
      if (!HqSameDepth(native_depth, uv + offset)) continue;
    }
    const float3 previous = PreviousSource.SampleLevel(LinearClamp, old_uv + offset, 0).rgb;
    residual = max(residual, HqBandColorError(current, previous));
    ++tangent_support;
  }
  if (tangent_support == 0 || residual >= min(0.075, 0.65 * regular_error)) return false;
  motion = stored;
  error = max(residual, 0.035);
  return true;
}

bool FindHqThinMotion(float2 uv, float2 source_texel, float2 block_pixels, float4 centers, float3 color,
                      float native_depth, float regular_error, out float2 motion, out float error) {
  motion = 0.0;
  error = regular_error;
  const float2 x = float2(source_texel.x, 0.0);
  const float2 y = float2(0.0, source_texel.y);
  const int2 horizontal = HqBandEdges(CurrentSource, uv, x, centers, color);
  const int2 vertical = HqBandEdges(CurrentSource, uv, y, centers, color);
  const int width = horizontal.y - horizontal.x - 1;
  const int height = vertical.y - vertical.x - 1;
  // The sparse previous-frame probes must have a site inside the band.
  const bool thin_x = width >= kHqBandProbeStep && width < block_pixels.x;
  const bool thin_y = height >= kHqBandProbeStep && height < block_pixels.y;
  const bool prefer_x = (thin_x && (!thin_y || width <= height));
  // At the end of a thin object its texture can make the tangent look
  // narrower than the silhouette. Try the other supported axis if that
  // first cross-section cannot find the same band in the previous image.
  [loop] for (uint attempt = 0; attempt < 2; ++attempt) {
    const bool sideways = (attempt == 0 ? prefer_x : !prefer_x);
    if (sideways ? !thin_x : !thin_y) continue;
    if (MatchHqBand(uv, (sideways ? x : y), (sideways ? y : x), centers, color,
                    (sideways ? horizontal : vertical), native_depth, regular_error, motion, error)) return true;
  }
  return false;
}

#include "amd_flow_closed_surface.hlsli"

static const float kHqAmbiguousError = 0.20;

float2 DensifyHqMotion(uint2 pixel, float2 uv, float2 local_uv, float2 regular_vector, float2 coarse_alternative,
                       float native_depth, float2 source_texel, bool planning, inout GuideWorkRequest work,
                       inout float best_error) {
  const float2 analysis_size = float2(analysis_width, analysis_height);
  const float2 analysis_to_source_uv = source_visible.xy / analysis_size;
  const float4 centers = float4(source_visible.zw + 0.5 * source_texel,
      source_visible.zw + source_visible.xy - 0.5 * source_texel);
  const float2 spacing = 4.0 * source_texel;
  // FINISH reruns this prefix for admitted pixels. Reserve the current patch
  // and the base reprojection along with the branches entered during replay.
  if (planning) work.taps += 8u;
  float3 current_patch[4];
  const float3 current_center = ReadDetailPatch(CurrentSource, uv, spacing, centers, current_patch);
  // Check both sides of the strongest axis. Averaging the sides would let a
  // good tap hide the contour error on the opposite side.
  const bool horizontal = max(dot(abs(current_patch[0]), 1.0), dot(abs(current_patch[1]), 1.0))
      >= max(dot(abs(current_patch[2]), 1.0), dot(abs(current_patch[3]), 1.0));
  const float2 axis = horizontal ? float2(spacing.x, 0.0) : float2(0.0, spacing.y);
#if defined(NR_NEXUS_AMD_FLOW_GUIDE_PLAN)
  // The lane offset is a hint. Sharing requires the same clamped source UV.
  const int lane_stride = all(source_texel == 1.0 / float2(width, height)) ? (horizontal ? 4 : 32) : 0;
#endif
  const float3 current_before = horizontal ? current_patch[0] : current_patch[2];
  const float3 current_after = horizontal ? current_patch[1] : current_patch[3];
  const float current_signal = dot(abs(current_center), 1.0 / 3.0);
  const float current_range = 4.0 * DetailContrast(current_patch);
  const float2 regular_motion = GuideStoredMotion(regular_vector * source_visible.xy);
  const float2 alternative_motion = GuideStoredMotion(coarse_alternative * source_visible.xy);
  const float2 context_spacing = min(16.0 * analysis_to_source_uv, 64.0 * source_texel);
  const float2 alternative_gap = abs(alternative_motion - regular_motion);
  // The regular runner-up is useful only within the area checked below.
  const bool distinct_alternative = any(alternative_gap > 4.0 * analysis_to_source_uv)
      && all(alternative_gap <= context_spacing);
  const float regular_error = HqReprojectionError(
      uv + regular_motion, axis, centers, current_center, current_before, current_after);
  // A short regular vector can hit the right band at the wrong point. A
  // residual on that match can justify checking the full silhouette.
  const bool short_match = any(regular_motion != 0.0) && all(abs(regular_motion) <= 8.01 * source_texel);
  [branch] if (regular_error > 0.07 || (short_match && regular_error > 0.003)) {
    if (planning) {
      const bool horizontal_band = HqBandHasEndpoints(CurrentSource, uv, float2(source_texel.x, 0.0), centers, current_center);
      const bool vertical_band = HqBandHasEndpoints(CurrentSource, uv, float2(0.0, source_texel.y), centers, current_center);
      const uint axes = uint(horizontal_band) + uint(vertical_band);
      // Reserve both endpoint pairs and the remaining bound for each viable axis.
      work.taps += 4u + (has_native_depth != 0 ? 38u : 34u) * axes;
      work.revisit = axes != 0u;
    } else {
      float2 thin_motion;
      float thin_error;
      if (FindHqThinMotion(uv, source_texel, 8.0 * analysis_to_source_uv / source_texel,
                           centers, current_center, native_depth, regular_error, thin_motion, thin_error)) {
        best_error = thin_error;
        work.verified = true;
        return thin_motion;
      }
    }
  }
  const uint2 guide_extent = uint2(width, height);
  const uint2 tile = pixel / 8u;
  const uint contour_offset = HqContourOffset(tile, guide_extent);
  const uint contour_mask = ContourCandidates.Load(contour_offset);
  [branch] if (contour_mask != 0u) {
    if (planning) {
      // Solving the tile and verifying it at the consuming pixel are separate work.
      work.taps += (has_native_depth != 0 ? 19u : 14u);
      work.revisit = true;
    } else {
      const uint3 contour = uint3(contour_mask, ContourCandidates.Load2(contour_offset + 4u));
      const float2 anchor_uv = (tile * 8u + 3.5) / float2(guide_extent);
      float2 closed_motion;
      float closed_error;
      if (TryHqClosedSurface(contour, anchor_uv, uv, source_texel, centers, native_depth, current_center, current_patch,
                             regular_motion, closed_motion, closed_error)) {
        best_error = max(0.035, closed_error);
        work.verified = true;
        return closed_motion;
      }
    }
  }
  const float noise_floor = 0.002;
  const float improvement_limit = min(regular_error - noise_floor, 0.8 * regular_error);

  // A partial final cell is centered in its actual coverage. Beyond the
  // first and last centers, only the in-bounds neighbors contribute.
  const uint seed_step = max(8u, padding.x);
  const float half_seed_step = 0.5 * seed_step;
  const int2 grid = int2((uint2(analysis_width, analysis_height) + seed_step - 1u) / seed_step);
  const float2 analysis_position = local_uv * analysis_size;
  const float2 last_start = float2(grid - 1) * seed_step;
  const float2 penultimate_center = last_start - half_seed_step;
  const float2 seed_position = min(analysis_position, penultimate_center) / seed_step - 0.5
      + max(analysis_position - penultimate_center, 0.0) / (half_seed_step + 0.5 * (analysis_size - last_start));
  const int2 first = int2(floor(seed_position));
  const float2 fraction = frac(seed_position);

  float4 accepted[4];
  float2 best_seed = 0.0;
  float2 best_motion = regular_motion;
  float hq_error = regular_error;
  float best_context = 0.0;
  float best_rank = 1e10;
  float2 context_motion = regular_motion;
  float context_quality = 0.0;
  float context_error = 0.0;
  bool ambiguous = false;
  [loop] for (uint i = 0; i < 4; ++i) {
    accepted[i] = 0.0;
    const int2 offset = int2(i & 1u, i >> 1u);
    const int2 cell = first + offset;
    const float2 spatial = 1.0 - abs(fraction - float2(offset));
    const float spatial_weight = spatial.x * spatial.y;
    if (any(cell < 0) || any(cell >= grid) || spatial_weight <= 0.0) continue;
    const float4 seed = HqFlow.Load(int3(cell, 0));
    if (seed.z < 0.35) continue;
    const float2 motion = GuideStoredMotion(seed.xy * analysis_to_source_uv);
    if (all(motion == regular_motion)) continue;
    const float2 seed_start = float2(cell) * seed_step;
    const float2 seed_uv = source_visible.zw
        + (seed_start + 0.5 * min(float(seed_step), analysis_size - seed_start)) * analysis_to_source_uv;
    if (has_native_depth != 0) {
      if (planning) ++work.taps;
      if (!HqSameDepth(native_depth, seed_uv)) continue;
    }
    if (planning) ++work.taps;
    const float3 seed_color = CurrentSource.SampleLevel(LinearClamp, clamp(seed_uv, centers.xy, centers.zw), 0).rgb;
    if (SurfaceColorPenalty(current_center, seed_color) > 0.065) continue;
    // A seed on another light or dark tile can still belong to the same surface.
    // Prefer similar brightness when the source patch is locally uniform.
    const float seed_signal = dot(abs(seed_color), 1.0 / 3.0);
    const float appearance = 1.0 - 0.5 * saturate((abs(current_signal - seed_signal) - current_range)
        / max(0.1, max(current_signal, seed_signal)));

    const bool reuse_error = all(motion == best_motion);
    if (planning && !reuse_error) work.taps += 3u;
    const float error = reuse_error ? hq_error
#if defined(NR_NEXUS_AMD_FLOW_GUIDE_PLAN)
        : HqReprojectionError(uv + motion, axis, centers, current_center, current_before, current_after, false, lane_stride);
#else
        : HqReprojectionError(uv + motion, axis, centers, current_center, current_before, current_after);
#endif
    // Search reliability qualifies the seed, but only a better local
    // reprojection justifies changing the regular vector.
    if (error > 0.10) continue;
    if (seed.w < 0.12 || error >= improvement_limit) {
      const bool distinct = any(abs(motion - regular_motion) > 4.0 * analysis_to_source_uv);
      if (distinct && max(error, regular_error) <= 0.012 && abs(error - regular_error) <= noise_floor) {
        if (seed.w < 0.12) {
          ambiguous = true;
        } else if (seed.z >= 0.60 && seed.w >= 0.50 && seed.z * seed.w > context_quality) {
          context_motion = motion;
          context_error = error;
          context_quality = seed.z * seed.w;
        }
      }
      continue;
    }
    const float context = seed.z * seed.w;
    const float support_weight = spatial_weight * appearance;
    const float rank = error + 0.014 * (1.0 - context) + 0.006 * (1.0 - support_weight);
    accepted[i] = float4(seed.xy, support_weight * context * (1.0 - 8.0 * error), context);
    if (rank < best_rank) {
      best_rank = rank;
      best_seed = seed.xy;
      best_motion = motion;
      hq_error = error;
      best_context = context;
    }
  }
  if (best_rank == 1e10 && !ambiguous && context_quality == 0.0 && !distinct_alternative) return regular_motion;

  // A matching seed center can sit across a thin surface. Check out to half
  // a seed cell in both directions, as well as the near taps, before using it.
  const float2 footprint = clamp(half_seed_step * analysis_to_source_uv, spacing, 16.0 * source_texel);
  [unroll] for (uint tap = 0; tap < 4; ++tap) {
    if (SurfaceColorPenalty(current_center, current_center + current_patch[tap]) > 0.065) return regular_motion;
    const float2 offset = (tap < 2 ? float2(footprint.x, 0.0) : float2(0.0, footprint.y))
        * ((tap & 1u) != 0 ? 1.0 : -1.0);
    if (any(abs(offset) > spacing)) {
      if (planning) ++work.taps;
      const float3 outer = CurrentSource.SampleLevel(LinearClamp, clamp(uv + offset, centers.xy, centers.zw), 0).rgb;
      if (SurfaceColorPenalty(current_center, outer) > 0.065) return regular_motion;
    }
  }
  if (planning) {
    const bool wide_context = best_rank == 1e10 || any(abs(best_motion - regular_motion) > 4.0 * analysis_to_source_uv);
    const uint wide_checks = (wide_context && (best_rank != 1e10 || context_quality > 0.0) ? 1u : 0u)
        + (wide_context && distinct_alternative ? 1u : 0u);
    const uint reprojections = uint(wide_context && distinct_alternative) + uint(best_rank != 1e10);
    work.taps += (has_native_depth != 0 ? 16u : 12u) * wide_checks + 3u * reprojections;
    work.revisit = work.revisit || wide_checks != 0u || best_rank != 1e10;
    // Ambiguity alone keeps the motion and clamps confidence to 0.4.
    work.confidence_only = !work.revisit && ambiguous && best_error < kHqAmbiguousError;
    return regular_motion;
  }
  // Near taps alone can mistake a different period for a better match.
  if (best_rank == 1e10) {
    if (context_quality > 0.0
        && HqContextSupports(uv, context_spacing, centers, current_center, native_depth, regular_motion, context_motion)) {
      best_error = context_error + 0.03 * (1.0 - context_quality);
      work.verified = true;
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
      work.surface_witness = true;
#endif
      return context_motion;
    }
  } else if (any(abs(best_motion - regular_motion) > 4.0 * analysis_to_source_uv)
             && !HqContextSupports(uv, context_spacing, centers, current_center, native_depth, regular_motion, best_motion)) {
    best_rank = 1e10;
  }
  if (best_rank == 1e10) {
    if (distinct_alternative
        && HqContextSupports(uv, context_spacing, centers, current_center, native_depth, regular_motion, alternative_motion)) {
      const float error = HqReprojectionError(
          uv + alternative_motion, axis, centers, current_center, current_before, current_after);
      if (error <= 0.10) {
        best_error = error;
        work.verified = true;
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
        work.surface_witness = true;
#endif
        return alternative_motion;
      }
    }
    if (ambiguous) {
      best_error = max(best_error, kHqAmbiguousError);
      work.confidence_only = true;
    }
    return regular_motion;
  }

  const float2 blend_radius = clamp(3.0 * source_texel / analysis_to_source_uv, 0.5, 1.5);
  float2 weighted_motion = 0.0;
  float total_weight = 0.0, weighted_context = 0.0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const float4 seed = accepted[i];
    if (seed.z > 0.0 && all(abs(seed.xy - best_seed) <= blend_radius)) {
      weighted_motion += seed.xy * seed.z;
      weighted_context += seed.w * seed.z;
      total_weight += seed.z;
    }
  }
  const float2 blended = GuideStoredMotion(weighted_motion / total_weight * analysis_to_source_uv);
  if (any(blended != best_motion) && any(blended != regular_motion)) {
    const float blend_error = HqReprojectionError(uv + blended, axis, centers, current_center, current_before, current_after);
    if (blend_error < improvement_limit && blend_error <= hq_error + 0.0015) {
      best_motion = blended;
      hq_error = blend_error;
      best_context = weighted_context / total_weight;
    }
  }
  best_error = max(hq_error, 0.15 * (1.0 - best_context));
  work.verified = true;
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
  work.surface_witness = true;
#endif
  return best_motion;
}
#endif

// A negative encoded confidence means a previous-colour mismatch without a
// compatible local source. The sentinel retains numeric zero after decoding.
static const float kZeroConfidenceConflict = -1.0;
float DecodeConfidence(float encoded) {
  return encoded == kZeroConfidenceConflict ? 0.0 : abs(encoded);
}

float SampleConfidence(float2 uv) {
  const float2 pos = clamp(uv * float2(width, height) - 0.5, 0.0, float2(width - 1, height - 1));
  const int2 a = int2(floor(pos));
  const int2 b = min(a + 1, int2(width, height) - 1);
  const float4 encoded = float4(CurrentConfidence.Load(int3(a, 0)),
      CurrentConfidence.Load(int3(b.x, a.y, 0)), CurrentConfidence.Load(int3(a.x, b.y, 0)),
      CurrentConfidence.Load(int3(b, 0)));
  if (all(encoded >= 0.0)) return CurrentConfidence.SampleLevel(LinearClamp, uv, 0);
  const float2 f = frac(pos);
  return lerp(lerp(DecodeConfidence(encoded.x), DecodeConfidence(encoded.y), f.x),
      lerp(DecodeConfidence(encoded.z), DecodeConfidence(encoded.w), f.x), f.y);
}

float SampleModelDepth(float2 uv) {
  uv = uv * float2(viewport_scale_x, viewport_scale_y) + float2(viewport_offset_x, viewport_offset_y);
  const float2 position = clamp(uv * float2(anchor_width, anchor_height) - 0.5, float2(padding.xy), float2(padding.zw));
  const int2 first = int2(floor(position));
  const int2 second = min(first + 1, int2(padding.zw));
  const float2 blend = frac(position);
  return lerp(lerp(AnchorDepth[first.y * anchor_width + first.x], AnchorDepth[first.y * anchor_width + second.x], blend.x),
      lerp(AnchorDepth[second.y * anchor_width + first.x], AnchorDepth[second.y * anchor_width + second.x], blend.x), blend.y);
}

float RelativeInverseDepth(float value) {
  const float inverse_depth = max(value, 0.0);
  return inverse_depth / (inverse_depth + 4.0);
}

void RecordUnknownDepth(float value) {
  const float stored = f16tof32(f32tof16(value));
  if (WaveActiveAnyTrue(!(stored > 0.0 && stored < 1.0)) && WaveIsFirstLane()) {
    Alignment.InterlockedOr(20u, 1u);
  }
}

bool InSourceView(float2 uv) {
  return all(uv >= source_visible.zw) && all(uv <= source_visible.zw + source_visible.xy);
}

float SampleAnchor(float2 uv) {
  if (!InSourceView(uv)) return 0.0;
  if (anchor_chain_count != 0 && SampleConfidence(uv) < 0.5) return 0.0;
  [loop] for (uint index = 0; index < anchor_chain_count; ++index) {
    uv += MotionChain[index].SampleLevel(LinearClamp, uv, 0);
    if (!InSourceView(uv)) return 0.0;
  }
  uv = (uv - source_visible.zw) / source_visible.xy;
  if (any(uv < 0.0) || any(uv > 1.0)) return 0.0;
  float value;
  if (padding.w != 0u) {
    value = SampleModelDepth(uv);
  } else {
    // Decoder-supplied anchors still carry their original model mapping.
    uv = uv * float2(viewport_scale_x, viewport_scale_y) + float2(viewport_offset_x, viewport_offset_y);
    const float2 position = uv * float2(anchor_width, anchor_height) - 0.5;
    const int2 first = clamp(int2(floor(position)), int2(0, 0), int2(anchor_width, anchor_height) - 1);
    const int2 second = min(first + 1, int2(anchor_width, anchor_height) - 1);
    const float2 blend = frac(position);
    value = lerp(lerp(AnchorDepth[first.y * anchor_width + first.x], AnchorDepth[first.y * anchor_width + second.x], blend.x),
        lerp(AnchorDepth[second.y * anchor_width + first.x], AnchorDepth[second.y * anchor_width + second.x], blend.x), blend.y);
  }
  // One fixed monotone mapping anchors the relative inverse-depth domain.
  // Later anchors are aligned to the propagated domain, not normalized per frame.
  return RelativeInverseDepth(value);
}

void WriteXeFGDeviceDepth(uint2 pixel, float2 uv) {
  const float2 local_uv = (uv - source_visible.zw) / source_visible.xy;
  const bool covered = all(local_uv >= 0.0) && all(local_uv <= 1.0);
  // Raw current inverse depth is in model units. Its zero denotes the
  // virtual far plane, independently of NR's uncovered q=0 history.
  const float model_inverse_z = (covered ? SampleModelDepth(local_uv) : 0.0);
  const float inverse_z = depth_view.z + depth_view.w * max(model_inverse_z, 0.0);
  Depth[pixel] = saturate(depth_view.x + depth_view.y * inverse_z);
}

groupshared float sums[6][64];

#if defined(NR_NEXUS_AMD_FLOW_HQ)
void WriteGuide(uint3 dispatch_id, bool planning, bool finishing, inout GuideWorkRequest work) {
#else
[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID, uint group_index : SV_GroupIndex) {
#endif
  const uint2 pixel = dispatch_id.xy;
#if !defined(NR_NEXUS_AMD_FLOW_HQ)
  if (mode == 0) {
    if (any(pixel >= uint2(analysis_width, analysis_height))) return;
    const float2 uv = (pixel + 0.5) / float2(analysis_width, analysis_height) * source_visible.xy + source_visible.zw;
    const float3 color = Current.SampleLevel(LinearClamp, uv, 0).rgb;
    // RGB is left in the transfer domain required by the AMD estimator.
    // Alpha is unused by optical flow; it stores the cheap matching proxy.
    Analysis[pixel] = float4(color, Luminance(PhotoColor(color, transfer_function)));
    return;
  }
  if (mode == 2 || mode == 12) {
    if (any(pixel >= uint2(anchor_width, anchor_height))) return;
    const float2 uv = ((pixel + 0.5) / float2(anchor_width, anchor_height) - float2(viewport_offset_x, viewport_offset_y))
        / float2(viewport_scale_x, viewport_scale_y);
    float3 color = float3(0.485, 0.456, 0.406);
    const bool image_texel = (mode == 12 ? all(pixel >= padding.xy) && all(pixel <= padding.zw)
                                        : all(uv >= 0.0) && all(uv <= 1.0));
    if (image_texel) {
      float2 source_uv = uv * source_visible.xy + source_visible.zw;
      if (mode == 12) {
        const float2 half_texel = 0.5 / float2(width, height);
        source_uv = clamp(source_uv, source_visible.zw + half_texel, source_visible.zw + source_visible.xy - half_texel);
      }
      color = PhotoColor(Current.SampleLevel(LinearClamp, source_uv, 0).rgb, transfer_function);
    }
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
        total += Luminance(PhotoColor(Current.SampleLevel(LinearClamp, uv, 0).rgb, transfer_function));
      }
    }
    Alignment.Store(group_index * 4u, asuint(total * 0.25));
    return;
  }
  if (mode == 11) {
    if (any(pixel >= uint2(width, height))) return;
    WriteXeFGDeviceDepth(pixel, (pixel + 0.5) / float2(width, height));
    return;
  }
  if (mode == 13 || mode == 14 || mode == 18) {
    if (any(pixel >= uint2(width, height))) return;
    const float2 uv = (pixel + 0.5) / float2(width, height);
    const float2 local_uv = (uv - source_visible.zw) / source_visible.xy;
    const bool covered = all(local_uv >= 0.0) && all(local_uv <= 1.0);
    const float value = (covered ? (mode == 14 ? RelativeInverseDepth(SampleModelDepth(local_uv)) : 0.5) : 0.0);
    Depth[pixel] = value;
    if (mode == 14 && covered) RecordUnknownDepth(value);
    return;
  }
  if (mode == 15) {
    if (group_index == 0) Alignment.Store(20u, 0u);
    return;
  }
  if (mode == 16 || mode == 17) {
    if (any(pixel >= uint2(width, height))) return;
    const bool plane = Alignment.Load(20u) != 0u;
    if (mode == 16 && !plane) return;
    const float2 uv = (pixel + 0.5) / float2(width, height);
    // The same domain-wide decision applies to every consumer texel.
    Depth[pixel] = (plane ? (InSourceView(uv) ? 0.5 : 0.0) : PreviousDepth.Load(int3(pixel, 0)));
    return;
  }
  // The eight history bits cover the complete motion chain back to a retained anchor.
  const uint cut_history = (has_native_motion == 0 ? SceneChange.Load(int3(1, 0, 0)) & 0xffu : 0u);
  const bool anchor_in_current_shot = anchor_ready != 0
      && (cut_history == 0 || anchor_chain_count <= uint(firstbitlow(cut_history)));
  if (mode == 4 || mode == 5) {
    float total_weight = 0.0, x_sum = 0.0, y_sum = 0.0, xx_sum = 0.0, xy_sum = 0.0;
    float visible_history = 0.0;
    for (uint sample_index = group_index; sample_index < 2304; sample_index += 64) {
      const float2 uv = (float2(sample_index % 64, sample_index / 64) + 0.5) / float2(64, 36);
      const float2 old_uv = uv + CurrentMotion.SampleLevel(LinearClamp, uv, 0);
      const float x = (anchor_in_current_shot ? SampleAnchor(uv) : 0.0);
      const float y = PreviousDepth.SampleLevel(LinearClamp, old_uv, 0);
      float weight = SampleConfidence(uv);
      const bool covered = y > 0.0 && weight >= 0.5 && all(old_uv >= 0.0) && all(old_uv <= 1.0);
      visible_history += covered ? 1.0 : 0.0;
      if (!covered || x <= 0.0) weight = 0.0;
      const float2 texel = 1.0 / float2(width, height);
      const float edge = abs(y - PreviousDepth.SampleLevel(LinearClamp, old_uv + texel, 0));
      weight *= saturate(1.0 - edge * 20.0);
      if (mode == 5) {
        const float2 fit = asfloat(Alignment.Load2(0));
        weight *= min(1.0, 0.025 / max(abs(fit.x * x + fit.y - y), 1e-5));
      }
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
      Alignment.Store4(0, asuint(float4(aligned ? scale : 1.0,
          aligned ? (sums[2][0] - scale * sums[1][0]) / sums[0][0] : 0.0,
          aligned ? 1.0 : 0.0, sums[5][0] / 2304.0)));
      Alignment.Store2(16, uint2(asuint(float(cut_history)), 0u));
    }
    return;
  }
  if (any(pixel >= uint2(width, height))) return;
  const float2 uv = (pixel + 0.5) / float2(width, height);
  const bool flow_ready = warmed != 0 && (cut_history & 0x0fu) == 0;
  if (mode == 9) {
    const float value = NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0);
    Depth[pixel] = saturate(padding.x != 0 ? value : 1.0 - value);
    return;
  }
  if (mode == 3) {
    if (!InSourceView(uv)) {
      Depth[pixel] = 0.0;
      return;
    }
    const float2 motion = CurrentMotion.Load(int3(pixel, 0));
    const float2 previous_uv = uv + motion;
    const float encoded_confidence = CurrentConfidence.Load(int3(pixel, 0));
    const float confidence = DecodeConfidence(encoded_confidence);
    float old_depth = history_ready != 0 && flow_ready && encoded_confidence >= 0.15 && InSourceView(previous_uv)
        ? PreviousDepth.SampleLevel(LinearClamp, previous_uv, 0) : 0.0;
    const float anchor = (anchor_in_current_shot ? SampleAnchor(uv) : 0.0);
    float value = old_depth;
    if (anchor > 0.0) {
      const float2 fit = asfloat(Alignment.Load2(0));
      const float aligned = saturate(fit.x * anchor + fit.y);
      const float difference = abs(aligned - old_depth);
      const float weight = old_depth <= 0.0 ? 1.0 : max(1.0 - confidence, difference > 0.12 ? 0.8 : 0.15);
      value = lerp(old_depth, aligned, weight);
    }
    if (confidence < 0.15 && anchor <= 0.0) value = 0.0;
    if (value <= 0.0 && history_ready != 0 && flow_ready) {
      // An uncovered pixel can borrow only from a nearby matched surface
      // of similar current color, never from the occluding old pixel.
      const float luma = Luminance(PhotoColor(Current.SampleLevel(LinearClamp, uv, 0).rgb, transfer_function));
      const float2 texel = 2.0 / float2(width, height);
      float best = 0.055;
      [unroll] for (uint side = 0; side < 4; ++side) {
        const float2 offset = side == 0 ? float2(texel.x, 0.0) : side == 1 ? float2(-texel.x, 0.0)
            : side == 2 ? float2(0.0, texel.y) : float2(0.0, -texel.y);
        const float2 sample_uv = uv + offset;
        const int2 sample_pixel = clamp(int2(pixel) + int2(round(offset * float2(width, height))),
            0, int2(width, height) - 1);
        const float neighbor_confidence = CurrentConfidence.Load(int3(sample_pixel, 0));
        const float difference = abs(luma - Luminance(PhotoColor(Current.SampleLevel(LinearClamp, sample_uv, 0).rgb, transfer_function)));
        const float2 neighbor_motion = CurrentMotion.Load(int3(sample_pixel, 0));
        if (encoded_confidence < 0.0 || neighbor_confidence < 0.6 || difference >= best || !InSourceView(sample_uv)
            || any(abs(neighbor_motion - motion) > texel)) continue;
        const float2 old_sample = sample_uv + neighbor_motion;
        if (!InSourceView(old_sample)) continue;
        const float neighbor_depth = PreviousDepth.SampleLevel(LinearClamp, old_sample, 0);
        if (neighbor_depth > 0.0) {
          value = neighbor_depth;
          best = difference;
        }
      }
    }
    const float stored = saturate(value);
    Depth[pixel] = stored;
    RecordUnknownDepth(stored);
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
#else
  // Only the AMD motion-estimation dispatch binds this pipeline.
  if (any(pixel >= uint2(width, height))) return;
  const float2 uv = (pixel + 0.5) / float2(width, height);
  const bool flow_ready = warmed != 0 && (SceneChange.Load(int3(1, 0, 0)) & 0x0fu) == 0u;
#endif
  const float2 local_uv = (uv - source_visible.zw) / source_visible.xy;
  // An invalid flow still writes deterministic neutral guides, without the dense search.
  if (!flow_ready || any(local_uv < 0.0) || any(local_uv > 1.0)) {
    Motion[pixel] = 0.0;
    Confidence[pixel] = 0.0;
    return;
  }
#if defined(NR_NEXUS_AMD_FLOW_HQ)
  // Count the base selection reads that would be repeated for a revisit.
  // The first pass itself is also used for an ordinary guide and is timed separately.
  if (planning) work.taps += 3u + uint(has_native_depth != 0);
#endif
  const float native_depth = has_native_depth != 0
      ? NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0) : 0.0;
  uint flow_width, flow_height;
  Flow.GetDimensions(flow_width, flow_height);
  const int2 cell = min(int2(local_uv * float2(analysis_width, analysis_height) / 8.0), int2(flow_width, flow_height) - 1);
  const float4 current_sample = Current.SampleLevel(LinearClamp, local_uv, 0);
  const float current_luma = current_sample.a;
  const float2 texel = 1.0 / float2(analysis_width, analysis_height);
  const float2 current_gradient = float2(Current.SampleLevel(LinearClamp, local_uv + float2(texel.x, 0), 0).a,
      Current.SampleLevel(LinearClamp, local_uv + float2(0, texel.y), 0).a) - current_luma;
  const float relative_contrast = max(abs(current_gradient.x) + abs(current_gradient.y), 0.02);
  float best_error = 1e10;
  float2 vector = 0.0;
#if defined(NR_NEXUS_AMD_FLOW_HQ)
  // Retain the best distinct coarse candidate for the wider source check.
  float alternative_error = 1e10;
  float2 coarse_alternative = 0.0;
#endif
  const int2 cell_flow = Flow.Load(int3(cell, 0));
#if defined(NR_NEXUS_AMD_FLOW_HQ)
  // Repeated block motion has the same previous color and gradients. The
  // source cells still supply independent depth and distance penalties.
  const float2 cell_old_uv = local_uv + float2(cell_flow) * texel;
  float4 cell_old_sample = 0.0;
  float2 cell_old_gradient = 0.0;
  if (all(cell_old_uv >= 0.0) && all(cell_old_uv <= 1.0)) {
    if (planning) work.taps += 3u;
    cell_old_sample = Previous.SampleLevel(LinearClamp, cell_old_uv, 0);
    cell_old_gradient = float2(Previous.SampleLevel(LinearClamp, cell_old_uv + float2(texel.x, 0), 0).a,
        Previous.SampleLevel(LinearClamp, cell_old_uv + float2(0, texel.y), 0).a) - cell_old_sample.a;
  }
#endif
  int lowest_cell_offset = 3;
#if defined(NR_NEXUS_AMD_FLOW_HQ)
  int exact_depth_offset = 3;
#endif
  bool competing_flow = false;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      const int2 displacement = Flow.Load(int3(clamp(cell + int2(x, y), int2(0, 0), int2(flow_width, flow_height) - 1), 0));
      const float2 candidate = float2(displacement) * texel;
      const float2 old_uv = local_uv + candidate;
      if (any(old_uv < 0.0) || any(old_uv > 1.0)) continue;
      const bool matches_cell = all(displacement == cell_flow);
      competing_flow = competing_flow || !matches_cell;
      const int offset = abs(x) + abs(y);
      // With no native depth, equal displacements have identical sample costs.
      // A later equal-or-higher offset cannot win the original strict comparison.
      if (has_native_depth == 0 && matches_cell) {
        if (offset >= lowest_cell_offset) continue;
        lowest_cell_offset = offset;
      }
#if defined(NR_NEXUS_AMD_FLOW_HQ)
      // The same displacement already scored at least as well at a closer zero-penalty match.
      if (matches_cell && offset >= exact_depth_offset) continue;
      if (planning) work.taps += 3u * uint(!matches_cell) + uint(has_native_depth != 0);
      float4 old_sample = cell_old_sample;
      float2 old_gradient = cell_old_gradient;
      [branch] if (!matches_cell) {
        old_sample = Previous.SampleLevel(LinearClamp, old_uv, 0);
        old_gradient = float2(Previous.SampleLevel(LinearClamp, old_uv + float2(texel.x, 0), 0).a,
            Previous.SampleLevel(LinearClamp, old_uv + float2(0, texel.y), 0).a) - old_sample.a;
      }
      const float old_luma = old_sample.a;
#else
      const float4 old_sample = Previous.SampleLevel(LinearClamp, old_uv, 0);
      const float old_luma = old_sample.a;
      const float2 old_gradient = float2(Previous.SampleLevel(LinearClamp, old_uv + float2(texel.x, 0), 0).a,
          Previous.SampleLevel(LinearClamp, old_uv + float2(0, texel.y), 0).a) - old_luma;
#endif
      // Local normalized residual and gradients are less sensitive to a global
      // exposure change than absolute RGB distance. The neighborhood chooses
      // motion within the matching surface rather than blending across edges.
      const float2 candidate_uv = (((float2(cell + int2(x, y)) + 0.5) * 8.0) / float2(analysis_width, analysis_height))
          * source_visible.xy + source_visible.zw;
      const float candidate_depth = has_native_depth != 0
          ? NativeDepth.SampleLevel(LinearClamp, candidate_uv * depth_view.xy + depth_view.zw, 0) : native_depth;
      const float depth_difference = abs(native_depth - candidate_depth) / max(max(abs(native_depth), abs(candidate_depth)), 0.01);
#if defined(NR_NEXUS_AMD_FLOW_HQ)
      if ((planning || finishing) && has_native_depth != 0 && matches_cell && depth_difference == 0.0) {
        exact_depth_offset = offset;
      }
#endif
      const float exposure_match = clamp(current_luma / max(old_luma, 0.02), 0.5, 2.0);
      const float2 difference = abs(current_gradient - old_gradient * exposure_match);
      const float structure_error = (difference.x + difference.y) / relative_contrast;
      const float luminance_error = abs(current_luma - old_luma) / max(current_luma + old_luma, 0.1);
      const float error = 0.65 * luminance_error + 0.25 * structure_error
          + depth_difference * 0.2 + 0.004 * offset
          + SurfaceColorPenalty(current_sample.rgb, old_sample.rgb);
#if defined(NR_NEXUS_AMD_FLOW_HQ)
      if (any(candidate != vector)) {
        if (error < best_error) {
          alternative_error = best_error;
          coarse_alternative = vector;
        } else if (error < alternative_error) {
          alternative_error = error;
          coarse_alternative = candidate;
        }
      }
#endif
      if (error < best_error) { best_error = error; vector = candidate; }
    }
  }
  // Integer OF tiles can miss thin or slow motion or report the apparent
  // displacement of a ramp after exposure changes. Examine small candidates
  // at source resolution without overriding larger coarse motion.
  uint source_width, source_height;
  CurrentSource.GetDimensions(source_width, source_height);
  const float2 source_texel = 1.0 / float2(source_width, source_height);
  const int2 radius = int2(clamp(ceil(2.0 * texel * source_visible.xy / source_texel), 1.0, 8.0));
  const float2 coarse_offset = vector * source_visible.xy;
  const bool small_motion = all(abs(coarse_offset) <= radius * source_texel);
  const bool check_competitors = competing_flow && any(vector != 0.0)
      && (best_error > 0.008 || dot(abs(current_gradient), 1.0) > 0.04);
  if (small_motion || check_competitors) {
    const float2 spacing = max(1.0, 0.75 * radius) * source_texel;
    // Linear taps must stay between the first and last valid texel centers,
    // not at the viewport edges where filtering would mix cropped-out pixels.
    const float4 centers = float4(source_visible.zw + 0.5 * source_texel,
        source_visible.zw + source_visible.xy - 0.5 * source_texel);
#if defined(NR_NEXUS_AMD_FLOW_HQ)
    if (planning) work.taps += 5u + 5u * uint(small_motion);
#endif
    float3 current_patch[4], previous_center;
    const float3 current_center = ReadDetailPatch(CurrentSource, uv, spacing, centers, current_patch);
    const float current_contrast = DetailContrast(current_patch);
    const float original_error = (small_motion
        ? DetailMatch(uv, spacing, centers, current_center, current_patch, current_contrast, previous_center) : 1e10);
    if (all(vector == 0.0)) {
      if (original_error > 0.0015) {
        float refined_error = original_error;
        float2 delta = 0.0;
        [unroll] for (uint axis = 0; axis < 2; ++axis) {
          const float2 direction = (axis == 0 ? float2(source_texel.x, 0) : float2(0, source_texel.y));
          const float2 center = delta;
          [loop] for (int step = -radius[axis]; step <= radius[axis]; ++step) {
            if (step == 0) continue;
            const float2 candidate = center + direction * step;
            const float2 match_uv = uv + candidate;
            if (any(match_uv < centers.xy) || any(match_uv > centers.zw)) continue;
#if defined(NR_NEXUS_AMD_FLOW_HQ)
            if (planning) work.taps += 5u;
#endif
            float3 match_center;
            const float error = DetailMatch(match_uv, spacing, centers, current_center, current_patch, current_contrast, match_center)
                + 0.0006 * length(candidate / source_texel);
            if (error < refined_error) {
              refined_error = error;
              delta = candidate;
            }
          }
        }
        if (refined_error < original_error * 0.77 && original_error - refined_error > 0.001) {
          vector = delta / source_visible.xy;
          // Confidence describes the chosen correspondence, not the replaced tile.
          best_error = refined_error;
        }
      }
    } else {
      const float3 brightness_change = (small_motion ? current_center - previous_center : 0.0);
      const bool consistent_brightness = all(brightness_change >= 0.0) || all(brightness_change <= 0.0);
      const bool check_exposure = small_motion && original_error <= 0.0015 && current_contrast > 0.0015
          && consistent_brightness && dot(abs(brightness_change), 1.0 / 3.0) > 0.0015;
      if (check_exposure || check_competitors) {
#if defined(NR_NEXUS_AMD_FLOW_HQ)
        if (planning) work.taps += 5u;
#endif
        const float2 coarse_uv = uv + coarse_offset;
        float3 match_center;
        const float coarse_error = DetailMatch(coarse_uv, spacing, centers, current_center, current_patch, current_contrast, match_center);
        if (check_exposure && original_error <= coarse_error + 0.0005) {
          // Retain motion if displacement aligns structure beyond source quantization.
          vector = 0.0;
          best_error = original_error;
        } else if (check_competitors && coarse_error > max(0.0015, 0.08 * current_contrast)) {
          // At a motion edge, only taps on the current center's surface
          // should be reprojected by the same vector.
          bool4 supported_taps;
          uint support_count = 1;
          [unroll] for (uint tap = 0; tap < 4; ++tap) {
            supported_taps[tap] = SurfaceColorPenalty(current_center, current_center + current_patch[tap]) < 0.044;
            support_count += (supported_taps[tap] ? 1u : 0u);
          }
#if defined(NR_NEXUS_AMD_FLOW_HQ)
          if (planning) work.taps += 5u;
#endif
          const float coarse_surface_error = SurfaceDetailMatch(
              coarse_uv, spacing, centers, current_center, current_patch, supported_taps, support_count);
          float refined_error = coarse_surface_error;
          float2 refined_vector = vector;
          // Re-rank nearby flow cells at source resolution. The cell neighborhood
          // bounds work, so the strongest displacement need not be small.
          [loop] for (int index = 0; index < 9 && support_count > 1
               && coarse_surface_error > max(0.0015, 0.08 * current_contrast); ++index) {
            const int2 neighbor = clamp(cell + int2(index % 3 - 1, index / 3 - 1), 0, int2(flow_width, flow_height) - 1);
            const float2 candidate = float2(Flow.Load(int3(neighbor, 0))) * texel;
            if (all(candidate == vector) || all(candidate == refined_vector)) continue;
            const float2 old_uv = uv + candidate * source_visible.xy;
            if (any(old_uv < centers.xy) || any(old_uv > centers.zw)) continue;
#if defined(NR_NEXUS_AMD_FLOW_HQ)
            if (planning) work.taps += 5u + uint(has_native_depth != 0);
#endif
            float distance_penalty = 0.0005 * min(4.0, length((candidate - vector) / texel));
            if (has_native_depth != 0) {
              const float2 center_uv = (float2(neighbor) + 0.5) * 8.0 * texel * source_visible.xy + source_visible.zw;
              const float neighbor_depth = NativeDepth.SampleLevel(LinearClamp, center_uv * depth_view.xy + depth_view.zw, 0);
              distance_penalty += 0.2 * abs(native_depth - neighbor_depth)
                  / max(max(abs(native_depth), abs(neighbor_depth)), 0.01);
            }
            const float error = SurfaceDetailMatch(
                old_uv, spacing, centers, current_center, current_patch, supported_taps, support_count) + distance_penalty;
            if (error < refined_error) {
              refined_vector = candidate;
              refined_error = error;
            }
          }
          if (refined_error < coarse_surface_error * 0.75 && coarse_surface_error - refined_error > 0.0015
              && refined_error <= max(0.012, 0.55 * current_contrast)) {
            vector = refined_vector;
            best_error = refined_error;
          } else if (support_count > 1 && coarse_surface_error > max(0.04, 0.75 * current_contrast)) {
            // No supported correspondence: preserve the vector but distrust its history.
            best_error = max(best_error, max(1.0 / 6.0, coarse_surface_error));
          }
        }
      }
    }
  }
  float2 stored_motion = vector * source_visible.xy;
#if defined(NR_NEXUS_AMD_FLOW_HQ)
  const float base_confidence = saturate(1.0 - best_error * 3.0);
  const float2 refined = DensifyHqMotion(pixel, uv, local_uv, vector,
      (alternative_error < 1e10 ? coarse_alternative : vector), native_depth, source_texel, planning, work, best_error);
  if (finishing) {
    const float refined_confidence = saturate(1.0 - best_error * 3.0);
    work.verified = work.verified && refined_confidence >= 0.15;
    work.motion_written = work.verified && any(GuideStoredMotion(stored_motion) != refined);
    if (work.motion_written) {
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
      work.witness_base = GuideStoredMotion(stored_motion);
      work.witness_motion = refined;
      work.witness_confidence = refined_confidence;
#endif
      Motion[pixel] = refined;
      Confidence[pixel] = refined_confidence;
    } else if ((work.verified || work.confidence_only) && base_confidence >= 0.15
               && GuideStoredHalf(refined_confidence) != GuideStoredHalf(base_confidence)) {
      // PLAN already encoded any low-confidence current-surface conflict.
      // Keep that encoding when the stored vector stays the same.
      Confidence[pixel] = refined_confidence;
      work.confidence_written = true;
    }
    return;
  }
  if (!planning) stored_motion = refined;
#endif
  Motion[pixel] = stored_motion;
  const float confidence = saturate(1.0 - best_error * 3.0);
  bool current_only = false;
  // Preserve the ordinary guide's half-float conflict check for the base value.
  const float2 old_uv = uv + f16tof32(f32tof16(stored_motion));
  const float4 centers = float4(source_visible.zw + 0.5 * source_texel,
      source_visible.zw + source_visible.xy - 0.5 * source_texel);
  [branch] if (confidence < 0.15 && all(old_uv >= centers.xy) && all(old_uv <= centers.zw)) {
    const float3 current_color = CurrentSource.SampleLevel(LinearClamp, uv, 0).rgb;
    const float3 old_color = PreviousSource.SampleLevel(LinearClamp, old_uv, 0).rgb;
    [branch] if (SurfaceColorPenalty(current_color, old_color) > 0.15) {
      const float2 spacing = 3.0 * source_texel;
      float3 patch[4];
      const float3 center = ReadDetailPatch(CurrentSource, uv, spacing, centers, patch);
      bool4 same_surface;
      uint support = 1;
      [unroll] for (uint tap = 0; tap < 4; ++tap) {
        same_surface[tap] = SurfaceColorPenalty(center, center + patch[tap]) < 0.044;
        support += (same_surface[tap] ? 1u : 0u);
      }
      if (support > 1u) {
        bool matched = false;
        // Estimated tile candidates may still have a clean match on this surface.
        [loop] for (uint i = 0; i != 9 && !matched; ++i) {
          const int2 cell_offset = int2(i % 3, i / 3) - 1;
          const int2 neighbor = clamp(cell + cell_offset, 0, int2(flow_width, flow_height) - 1);
          const float2 trial = uv + float2(Flow.Load(int3(neighbor, 0))) * texel * source_visible.xy;
          if (any(trial < centers.xy) || any(trial > centers.zw)) continue;
          const float3 candidate = PreviousSource.SampleLevel(LinearClamp, trial, 0).rgb;
          if (SurfaceColorPenalty(center, candidate) >= 0.044) continue;
          matched = SurfaceDetailMatch(trial, spacing, centers, center, patch, same_surface, support) < 0.002;
        }
        // The native field may miss thin displacement. Check the same
        // bounded-resolution neighborhoods as the estimator before keeping
        // this frame's chroma, without changing any vector sent to NGX/FG.
        [loop] for (int i = -8; i <= 8 && !matched; ++i) {
          [unroll] for (uint axis = 0; axis != 2; ++axis) {
            const float2 delta = (axis == 0 ? float2(i, 0) : float2(0, i));
            const float2 trial = uv + delta * source_texel;
            if (any(trial < centers.xy) || any(trial > centers.zw)) continue;
            const float3 candidate = PreviousSource.SampleLevel(LinearClamp, trial, 0).rgb;
            if (SurfaceColorPenalty(center, candidate) >= 0.044) continue;
            matched = matched || SurfaceDetailMatch(
                trial, spacing, centers, center, patch, same_surface, support) < 0.002;
          }
        }
        current_only = !matched;
      }
    }
  }
#if defined(NR_NEXUS_AMD_FLOW_HQ)
  if (planning && work.confidence_only) {
    const float lowered = min(confidence, saturate(1.0 - kHqAmbiguousError * 3.0));
    work.confidence_written = GuideStoredHalf(lowered) != GuideStoredHalf(confidence);
    Confidence[pixel] = (current_only ? (f32tof16(lowered) == 0u ? kZeroConfidenceConflict : -lowered) : lowered);
    return;
  }
#endif
  Confidence[pixel] = current_only
      ? (f32tof16(confidence) == 0 ? kZeroConfidenceConflict : -confidence) : confidence;
}

#if defined(NR_NEXUS_AMD_FLOW_HQ)
#if defined(NR_NEXUS_AMD_FLOW_GUIDE_RETRY)
#include "amd_flow_guide_phase.hlsli"
#include "amd_flow_guide_thin_retry.hlsli"
#endif
[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex) {
#if !defined(NR_NEXUS_AMD_FLOW_GUIDE_FINISH) && !defined(NR_NEXUS_AMD_FLOW_GUIDE_RETRY)
  if (padding.w == GUIDE_WORK_CLEAR) {
    if (group_index == 0u) GuideWork.Store4(GUIDE_WORK_EXECUTED, 0u);
    return;
  }
  if (padding.w == GUIDE_WORK_TALLY) {
    TallyGuideTiles(group_id.x, group_index);
    return;
  }
  if (padding.w == GUIDE_WORK_RESOLVE) {
    if (group_index == 0u) ResolveGuideBudget();
    return;
  }
#endif
#if defined(NR_NEXUS_AMD_FLOW_GUIDE_RETRY)
  if (padding.w >= GUIDE_WORK_THIN_PLAN && padding.w <= GUIDE_WORK_PHASE_VERIFY) {
    if (GuideWork.Load(GUIDE_WORK_FLAGS) == 0u) return;
    const uint order = group_id.x * 64u + group_index;
    const uint stride = GuideRegionStride(GuideTileCount());
    const uint tile = (order < stride * GUIDE_WORK_REGIONS ? GuideOrderedTile(order, stride) : GuideTileCount());
    if (padding.w == GUIDE_WORK_THIN_PLAN) {
      if (tile < GuideTileCount()) PlanThinRetries(tile, order);
    } else if (padding.w == GUIDE_WORK_THIN_TALLY) {
      TallyGuideTiles(group_id.x, group_index);
    } else if (padding.w == GUIDE_WORK_THIN_RESOLVE) {
      if (group_index == 0u) ResolveGuideBudget(true);
    } else if (padding.w == GUIDE_WORK_THIN_FINISH) {
      FinishGuideRetries(tile, order);
    } else if (padding.w == GUIDE_WORK_PHASE_PLAN) {
      PlanGuidePhase(order);
    } else {
      VerifyGuidePhase(order);
    }
    return;
  }
#else
  GuideWorkRequest work = (GuideWorkRequest)0;
  const uint word = group_index / 32u;
  const uint bit = 1u << (group_index % 32u);
  const uint tile = GuideTileIndex(group_id.xy);
  const uint mask_offset = GuideTileOffset(tile);
#if !defined(NR_NEXUS_AMD_FLOW_GUIDE_FINISH)
  if (padding.w == GUIDE_WORK_PLAN) {
    if (group_index < 2u) guide_revisit_mask[group_index] = 0u;
    if (group_index == 0u) guide_tile_taps = 0u;
    GroupMemoryBarrierWithGroupSync();
    WriteGuide(dispatch_id, true, false, work);
    if (work.revisit) InterlockedOr(guide_revisit_mask[word], bit);
    const uint taps = WaveActiveSum(work.revisit ? work.taps : 0u);
    const uint confidence_writes = WaveActiveCountBits(work.confidence_written);
    if (WaveIsFirstLane()) {
      if (taps != 0u) InterlockedAdd(guide_tile_taps, taps);
      if (confidence_writes != 0u) GuideWork.InterlockedAdd(GUIDE_WORK_CONFIDENCE_WRITES, confidence_writes);
    }
    GroupMemoryBarrierWithGroupSync();
    if (group_index == 0u) {
      const uint revisits = countbits(guide_revisit_mask[0]) + countbits(guide_revisit_mask[1]);
      GuideWork.Store4(mask_offset, uint4(guide_revisit_mask[0], guide_revisit_mask[1], guide_tile_taps, revisits));
    }
    return;
  }
#endif
#if !defined(NR_NEXUS_AMD_FLOW_GUIDE_PLAN)
  if (padding.w == GUIDE_WORK_FINISH) {
    const uint stride = GuideRegionStride(GuideTileCount());
    const uint order = (tile % stride) * GUIDE_WORK_REGIONS + tile / stride;
    const uint cutoff = GuideWork.Load(GUIDE_WORK_TILE_CUTOFF);
    if (order >= cutoff || (GuideWork.Load(mask_offset + 4u * word) & bit) == 0u) return;
    WriteGuide(dispatch_id, false, true, work);
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
    uint2 seam = 0u;
    if (cutoff < stride * GUIDE_WORK_REGIONS && all(GuideSeamReserve() < uint2(padding.z, padding.y))) {
      seam = RefineGuideSeam(dispatch_id.xy, cutoff, work);
    }
    const uint seam_count = WaveActiveSum(seam.x);
    const uint executed = WaveActiveCountBits(true) + seam_count;
    const uint motion_writes = WaveActiveCountBits(work.motion_written) + WaveActiveSum(seam.y);
#else
    const uint executed = WaveActiveCountBits(true);
    const uint motion_writes = WaveActiveCountBits(work.motion_written);
#endif
    const uint confidence_writes = WaveActiveCountBits(work.confidence_written);
    const uint verified_unchanged = WaveActiveCountBits(work.verified && !work.motion_written && !work.confidence_written);
    if (WaveIsFirstLane()) {
      GuideWork.InterlockedAdd(GUIDE_WORK_EXECUTED, executed);
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
      if (seam_count != 0u) {
        GuideWork.InterlockedAdd(GUIDE_WORK_ADMITTED, seam_count * GUIDE_SEAM_TAPS);
        GuideWork.InterlockedAdd(GUIDE_WORK_ADMITTED + 4u, seam_count);
      }
#endif
      if (motion_writes != 0u) GuideWork.InterlockedAdd(GUIDE_WORK_MOTION_WRITES, motion_writes);
      if (confidence_writes != 0u) GuideWork.InterlockedAdd(GUIDE_WORK_CONFIDENCE_WRITES, confidence_writes);
      if (verified_unchanged != 0u) GuideWork.InterlockedAdd(GUIDE_WORK_VERIFIED_UNCHANGED, verified_unchanged);
    }
    return;
  }
  WriteGuide(dispatch_id, false, false, work);
#endif
#endif
}
#endif
