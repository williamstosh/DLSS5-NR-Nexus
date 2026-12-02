/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Level is the base-analysis texel span. Coarse search uses one group per
// candidate cell; reduction and refinement use one thread per output texel.
cbuffer SearchConstants : register(b0) {
  uint2 analysis_extent;
  uint2 output_extent;
  uint mode;
  uint level;
  uint parent_step;
  uint window_stride;
  uint2 parent_extent;
  uint2 source_extent;
  uint restart_limit;
  uint contour_pixel_limit;
  uint has_native_depth;
  uint contour_enabled;
  float4 source_visible;
  float4 depth_view;
};

Texture2D<float4> CurrentAnalysis : register(t0);
Texture2D<float4> PreviousAnalysis : register(t1);
Texture2D<float2> Pyramid : register(t2);
Texture2D<float4> ParentPrimary : register(t3);
Texture2D<float4> ParentSecondary : register(t4);
Texture2D<uint> SceneChange : register(t5);
Texture2D<float4> CurrentSource : register(t6);
Texture2D<float4> PreviousSource : register(t7);
Texture2D<float> NativeDepth : register(t8);
RWTexture2D<float2> Lowpass : register(u0);
RWTexture2D<float4> Primary : register(u1);
RWTexture2D<float4> Secondary : register(u2);
RWByteAddressBuffer RestartBudget : register(u3);
SamplerState LinearClamp : register(s0);

#include "temporal_analysis_color.hlsli"
#include "amd_flow_contour_gate.hlsli"
#include "amd_flow_contour_solve.hlsli"

static const uint TAP_COUNT = 9;
static const int COARSE_RADIUS = 8;
static const uint COARSE_DIAMETER = 2 * COARSE_RADIUS + 1;
static const uint COARSE_COUNT = COARSE_DIAMETER * COARSE_DIAMETER;
static const uint GROUP_SIZE = 64;
static const uint INVALID_KEY = 0xffffffffu;
static const float INVALID_COST = 2.0;
static const uint RESTART_REQUESTS_OFFSET = 0;
static const uint RESTART_GATE_OFFSET = 4;
static const uint HIGH_DISPATCH_ARGUMENTS = 16;
static const uint STANDARD_DISPATCH_ARGUMENTS = 28;

static const int2 PYRAMID_OFFSETS[TAP_COUNT] = {
    int2(0, 0), int2(-1, -1), int2(0, -1), int2(1, -1), int2(-1, 0),
    int2(1, 0), int2(-1, 1), int2(0, 1), int2(1, 1),
};
static const int2 WIDE_PYRAMID_OFFSETS[TAP_COUNT] = {
    int2(0, 0), int2(-1, -2), int2(1, -2), int2(-2, -1), int2(2, -1),
    int2(-2, 1), int2(2, 1), int2(-1, 2), int2(1, 2),
};
static const int2 FINE_OFFSETS[TAP_COUNT] = {
    int2(0, 0), int2(-3, -3), int2(1, -7), int2(3, -3), int2(-7, -1),
    int2(7, 1), int2(-3, 3), int2(-1, 7), int2(3, 3),
};

struct Patch {
  float2 base_center;
  int2 center;
  float4 taps[TAP_COUNT];
  uint covered;
  float contrast;
};

struct Match {
  float2 delta;
  float cost;
};

static const Match NO_MATCH = {float2(0.0, 0.0), INVALID_COST};

groupshared uint CutHistory;
groupshared float CoarseLuma[TAP_COUNT];
groupshared float CoarseCosts[COARSE_COUNT];
groupshared uint CoarsePrimaryKey;
groupshared uint CoarseSecondaryKey;

float2 WindowCenter(uint2 cell) {
  const uint2 first = cell * window_stride;
  return 0.5 * (first + min(first + window_stride, analysis_extent));
}

float2 LevelToBaseCenter(float2 position) {
  const float2 last = float2(source_extent - 1);
  const float2 shift = 0.5 * float2(source_extent * level - analysis_extent);
  // Only the interval ending at a partial last texel is shorter. Beyond the
  // valid centers use the nominal spacing so outside samples stay outside.
  const float2 weight = max(saturate(position - (last - 1.0)), float2(last == 0.0));
  return (position + 0.5) * level - shift * weight;
}

float2 BaseToLevelCenter(float2 center) {
  const float2 last = float2(source_extent - 1);
  const float2 shift = 0.5 * float2(source_extent * level - analysis_extent) / level;
  const float2 nominal = center / level - 0.5;
  const float2 weight = max(saturate((nominal - (last - 1.0)) / (1.0 - shift)), float2(last == 0.0));
  return nominal + shift * weight;
}

float2 LevelOffsetDelta(float2 position, float2 offset) {
  if (all(source_extent * level == analysis_extent)) return offset * level;
  return LevelToBaseCenter(position + offset) - LevelToBaseCenter(position);
}

int2 PatchOffset(uint tap) {
  if (level == 1) return FINE_OFFSETS[tap];
  return (window_stride >= 4 * level ? WIDE_PYRAMID_OFFSETS[tap] : PYRAMID_OFFSETS[tap]);
}

float MotionDistance(float2 a, float2 b) {
  const float2 distance = abs(a - b);
  return max(distance.x, distance.y);
}

float Rank(Match match) {
  return match.cost + 0.000002 * (abs(match.delta.x) + abs(match.delta.y));
}

float4 LoadCurrent(int2 position) {
  if (any(position < 0) || any(position >= int2(source_extent))) return float4(0.0, 0.0, 0.0, -1.0);
  if (level == 1) return CurrentAnalysis.Load(int3(position, 0));
  return float4(0.0, 0.0, 0.0, Pyramid.Load(int3(position, 0)).x);
}

float MatchCost(Patch patch, float2 delta) {
  const float2 base_previous_center = patch.base_center + delta;
  if (any(base_previous_center < 0.5) || any(base_previous_center > float2(analysis_extent) - 0.5)) return INVALID_COST;

  const bool partial_level = any(source_extent * level != analysis_extent);
  const float2 level_delta = delta / level;
  const float2 previous_center = patch.center + level_delta;
  const bool integral_pyramid = !partial_level && all(frac(level_delta) == 0.0);
  const float2 previous_last = float2(source_extent - 1);
  const float2 inv_extent = rcp(float2(source_extent));
  uint covered = 0;
  float signed_luma = 0.0;
  float absolute_luma = 0.0;
  float color = 0.0;
  [unroll] for (uint tap = 0; tap < TAP_COUNT; ++tap) {
    const float4 current = patch.taps[tap];
    if (current.a < 0.0) continue;
    const int2 offset = PatchOffset(tap);
    float2 position = previous_center + offset;
    if (partial_level) {
      // Apply the same base displacement at each tap's own center. Shifting
      // the patch center alone would distort taps spanning the shortened gap.
      position = BaseToLevelCenter(LevelToBaseCenter(patch.center + offset) + delta);
    }
    if (any(position < 0.0) || any(position > previous_last)) continue;

    float previous_luma;
    if (level == 1) {
      const float4 previous = PreviousAnalysis.SampleLevel(LinearClamp, (position + 0.5) * inv_extent, 0.0);
      previous_luma = previous.a;
      // RGB uses the input transfer domain. Relative channel residuals bound
      // its contribution for both SDR and extended-range inputs.
      const float3 a = clamp(current.rgb, -64.0, 64.0);
      const float3 b = clamp(previous.rgb, -64.0, 64.0);
      color += dot(abs(a - b) / (0.35 + max(abs(a), abs(b))), 1.0 / 3.0);
    } else if (integral_pyramid) {
      previous_luma = Pyramid.Load(int3(int2(position), 0)).y;
    } else {
      previous_luma = Pyramid.SampleLevel(LinearClamp, (position + 0.5) * inv_extent, 0.0).y;
    }
    const float difference = current.a - previous_luma;
    signed_luma += difference;
    absolute_luma += abs(difference);
    ++covered;
  }
  if (covered == 0 || 3 * covered < 2 * patch.covered) return INVALID_COST;

  // Retain absolute luma evidence while allowing modest exposure differences.
  const float residual = (absolute_luma - 0.5 * abs(signed_luma) + 0.12 * color) / covered;
  const float missing = 1.0 - float(covered) / patch.covered;
  const float cost = residual + 0.018 * missing;
  return isfinite(cost) ? cost : INVALID_COST;
}

float4 EncodeMatch(Match match, Match alternative, float contrast) {
  const float texture = saturate((contrast - 0.004) / 0.060);
  const float confidence = texture * saturate((0.105 - match.cost) / 0.085);
  if (confidence <= 0.0) return 0.0;
  const float margin = (alternative.cost < INVALID_COST
      ? saturate((alternative.cost - match.cost - 0.002) / (0.017 + match.cost * 0.5)) : 0.0);
  return float4(match.delta, confidence, margin);
}

float2 CoarseDelta(uint index, float2 position) {
  const int2 offset = int2(index % COARSE_DIAMETER, index / COARSE_DIAMETER) - COARSE_RADIUS;
  return LevelOffsetDelta(position, offset);
}

uint CoarseKey(float cost, uint index, float2 delta) {
  if (cost >= INVALID_COST) return INVALID_KEY;
  const float2 distance = abs(delta);
  // At low resolution an unresolved periodic match can land several periods
  // away. A weak displacement prior keeps those ties near the observed patch.
  const float rank = cost + 0.00006 * (distance.x + distance.y);
  return (uint(rank * 1048576.0) << 9) | index;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex) {
  if (mode == 3 || mode == 4) {
    if (group_index != 0) return;
    if (mode == 3) {
      RestartBudget.Store(RESTART_REQUESTS_OFFSET, 0u);
      RestartBudget.Store(CONTOUR_REQUESTS_OFFSET, 0u);
    } else {
      const uint overflow = (RestartBudget.Load(RESTART_REQUESTS_OFFSET) > restart_limit
          || RestartBudget.Load(CONTOUR_REQUESTS_OFFSET) > contour_pixel_limit ? 1u : 0u);
      // The inactive pipeline receives no thread groups.
      RestartBudget.Store(RESTART_GATE_OFFSET, overflow);
      const uint3 groups = uint3(output_extent, 1u);
      RestartBudget.Store3(HIGH_DISPATCH_ARGUMENTS, overflow == 0u ? groups : 0u);
      RestartBudget.Store3(STANDARD_DISPATCH_ARGUMENTS, overflow != 0u ? groups : 0u);
    }
    return;
  }
  if (mode == 5) {
    // Each thread represents one final 8x8 guide tile. Charge the valid
    // pixels that could use its contour before running the edge search.
    if (contour_enabled != 0u && RestartBudget.Load(RESTART_REQUESTS_OFFSET) > restart_limit) return;
    const uint2 tile = dispatch_id.xy;
    const uint2 origin = tile * 8u;
    if (any(origin >= output_extent)) return;
    const uint2 anchor = origin + 3u;
    uint3 proposal = 0u;
    if (contour_enabled != 0u && all(anchor < output_extent) && (SceneChange.Load(int3(1, 0, 0)) & 0x0fu) == 0) {
      const float2 uv = (anchor + 0.5) / float2(output_extent);
      const float2 texel = 1.0 / float2(source_extent);
      const HqContourGate gate = CheckHqContour(uv, texel, float2(analysis_extent));
      if (gate.mask != 0u) {
        const uint2 tile_extent = min(8u, output_extent - origin);
        const uint guide_pixels = tile_extent.x * tile_extent.y;
        uint prior;
        RestartBudget.InterlockedAdd(CONTOUR_REQUESTS_OFFSET, guide_pixels, prior);
        if (prior + guide_pixels <= contour_pixel_limit) proposal = SolveHqContour(gate, uv, texel);
      }
    }
    RestartBudget.Store3(HqContourOffset(tile, output_extent), proposal);
    return;
  }

  const uint2 cell = (mode == 1 ? group_id.xy : dispatch_id.xy);
  if (any(cell >= output_extent)) return;

  if (mode == 0) {
    if ((SceneChange.Load(int3(1, 0, 0)) & 0x0fu) != 0) return;
    float2 sum = 0.0;
    uint weight_sum = 0;
    const uint child_step = level / 2;
    [unroll] for (uint y = 0; y < 2; ++y) {
      [unroll] for (uint x = 0; x < 2; ++x) {
        const uint2 child = 2 * cell + uint2(x, y);
        if (any(child >= source_extent)) continue;
        // A partial final child contributes only the base pixels it covers.
        const uint2 coverage = min(analysis_extent - child * child_step, child_step);
        const uint weight = coverage.x * coverage.y;
        const int3 position = int3(child, 0);
        if (level == 2) {
          sum += weight * float2(CurrentAnalysis.Load(position).a, PreviousAnalysis.Load(position).a);
        } else {
          sum += weight * Pyramid.Load(position);
        }
        weight_sum += weight;
      }
    }
    Lowpass[cell] = sum / weight_sum;
    return;
  }

  if (mode == 1) {
    if (group_index == 0) {
      CutHistory = SceneChange.Load(int3(1, 0, 0)) & 0x0fu;
      CoarsePrimaryKey = INVALID_KEY;
      CoarseSecondaryKey = INVALID_KEY;
    }
    GroupMemoryBarrierWithGroupSync();
    if (CutHistory != 0) {
      if (group_index == 0) {
        Primary[cell] = 0.0;
        Secondary[cell] = 0.0;
      }
      return;
    }
  } else if ((SceneChange.Load(int3(1, 0, 0)) & 0x0fu) != 0) {
    Primary[cell] = 0.0;
    Secondary[cell] = 0.0;
    return;
  }

  Patch patch;
  patch.base_center = WindowCenter(cell);
  patch.center = int2(patch.base_center / level);
  if (mode == 1) {
    if (group_index < TAP_COUNT) {
      CoarseLuma[group_index] = LoadCurrent(patch.center + PatchOffset(group_index)).a;
    }
    GroupMemoryBarrierWithGroupSync();
  }

  patch.covered = 0;
  float4 min_sample = 65504.0;
  float4 max_sample = -65504.0;
  [unroll] for (uint tap = 0; tap < TAP_COUNT; ++tap) {
    float4 sample;
    if (mode == 1) {
      sample = float4(0.0, 0.0, 0.0, CoarseLuma[tap]);
    } else {
      sample = LoadCurrent(patch.center + PatchOffset(tap));
    }
    if (isfinite(sample.a) && sample.a >= 0.0) {
      min_sample = min(min_sample, sample);
      max_sample = max(max_sample, sample);
      ++patch.covered;
    } else {
      sample.a = -1.0;
    }
    patch.taps[tap] = sample;
  }
  const float4 range = max_sample - min_sample;
  const float3 channel_range = range.rgb / (0.35 + max(abs(min_sample.rgb), abs(max_sample.rgb)));
  patch.contrast = max(range.a, 0.25 * max(channel_range.r, max(channel_range.g, channel_range.b)));
  if (patch.covered == 0 || patch.contrast <= 0.004) {
    if (mode != 1 || group_index == 0) {
      Primary[cell] = 0.0;
      Secondary[cell] = 0.0;
    }
    return;
  }

  Match best = NO_MATCH;
  Match runner = NO_MATCH;
  float spatial_reliability = 1.0;
  if (mode == 1) {
    uint lane_best = INVALID_KEY;
    [loop] for (uint index = group_index; index < COARSE_COUNT; index += GROUP_SIZE) {
      const float2 delta = CoarseDelta(index, patch.center);
      const float cost = MatchCost(patch, delta);
      CoarseCosts[index] = cost;
      lane_best = min(lane_best, CoarseKey(cost, index, delta));
    }
    const uint wave_best = WaveActiveMin(lane_best);
    if (WaveIsFirstLane()) InterlockedMin(CoarsePrimaryKey, wave_best);
    GroupMemoryBarrierWithGroupSync();

    const uint best_index = CoarsePrimaryKey & 0x1ffu;
    if (CoarsePrimaryKey != INVALID_KEY) {
      best.delta = CoarseDelta(best_index, patch.center);
      best.cost = CoarseCosts[best_index];
      uint lane_runner = INVALID_KEY;
      [loop] for (uint index = group_index; index < COARSE_COUNT; index += GROUP_SIZE) {
        const float2 delta = CoarseDelta(index, patch.center);
        if (MotionDistance(best.delta, delta) < 2 * level) continue;
        lane_runner = min(lane_runner, CoarseKey(CoarseCosts[index], index, delta));
      }
      const uint wave_runner = WaveActiveMin(lane_runner);
      if (WaveIsFirstLane()) InterlockedMin(CoarseSecondaryKey, wave_runner);
    }
    GroupMemoryBarrierWithGroupSync();
    if (group_index != 0) return;
    if (CoarseSecondaryKey != INVALID_KEY) {
      const uint runner_index = CoarseSecondaryKey & 0x1ffu;
      runner.delta = CoarseDelta(runner_index, patch.center);
      runner.cost = CoarseCosts[runner_index];
    }
  } else {
    // The four bracketing parent windows contribute both hypotheses. Each
    // displacement is re-scored on this child window before it can propagate.
    // Past the penultimate center, the final pair brackets the same point
    // for a full or partial last parent cell.
    const float2 parent_position = patch.base_center / parent_step - 0.5;
    const int2 parent_first = clamp(int2(floor(parent_position)), 0, max(int2(parent_extent) - 2, 0));
    Match seeds[17];
    const float separation = max(4.0, 2.0 * level);
    bool restart = false;
    [loop] for (uint index = 0; index < 17; ++index) {
      Match seed = NO_MATCH;
      if (index > 0 && index <= 8) {
        const uint parent_index = (index - 1) / 2;
        const int2 parent = parent_first + int2(parent_index % 2, parent_index / 2);
        if (all(parent >= 0) && all(parent < int2(parent_extent))) {
          float4 packed;
          if ((index & 1u) != 0) {
            packed = ParentPrimary.Load(int3(parent, 0));
          } else {
            packed = ParentSecondary.Load(int3(parent, 0));
          }
          if (packed.z > 0.0) {
            // Parent deltas are already in base pixels, including when the
            // parent's last center interval was shorter than a full step.
            seed.delta = packed.xy;
            seed.cost = (all(seed.delta == best.delta) ? best.cost : MatchCost(patch, seed.delta));
          }
        }
      } else if (index == 0 || restart) {
        seed.delta = (index == 0 ? 0.0 : LevelOffsetDelta(patch.center, 4 * PYRAMID_OFFSETS[index - 8]));
        seed.cost = MatchCost(patch, seed.delta);
      }
      seeds[index] = seed;
      if (Rank(seed) < Rank(best)) best = seed;
      if (index == 8 && best.cost > 0.020) {
        // Count denied requests too: any denial makes this frame use Standard.
        uint request_index;
        RestartBudget.InterlockedAdd(RESTART_REQUESTS_OFFSET, 1u, request_index);
        restart = request_index < restart_limit;
      }
    }
    [loop] for (uint index = 0; index < 17; ++index) {
      const Match seed = seeds[index];
      if (MotionDistance(seed.delta, best.delta) >= separation && Rank(seed) < Rank(runner)) runner = seed;
    }

    Match peaks[2] = {best, runner};
    [unroll] for (uint peak = 0; peak < 2; ++peak) {
      Match match = peaks[peak];
      if (match.cost >= INVALID_COST) continue;
      float step = 1.0;
      const uint steps = (level == 1 ? 3 : 1);
      [loop] for (uint iteration = 0; iteration < steps; ++iteration) {
        if (match.cost <= 0.000001) break;
        const float2 origin = match.delta;
        const float2 level_origin = BaseToLevelCenter(LevelToBaseCenter(patch.center) + origin);
        [loop] for (uint offset = 1; offset < TAP_COUNT; ++offset) {
          const float2 delta = origin + LevelOffsetDelta(level_origin, PYRAMID_OFFSETS[offset] * step);
          const Match candidate = {delta, MatchCost(patch, delta)};
          if (Rank(candidate) < Rank(match)) match = candidate;
        }
        step *= 0.5;
      }
      peaks[peak] = match;
    }
    best = peaks[0];
    runner = peaks[1];
    if (Rank(runner) < Rank(best)) {
      best = peaks[1];
      runner = peaks[0];
    }
    if (MotionDistance(best.delta, runner.delta) < separation) {
      runner = NO_MATCH;
      [loop] for (uint index = 0; index < 17; ++index) {
        const Match seed = seeds[index];
        if (MotionDistance(seed.delta, best.delta) >= separation && Rank(seed) < Rank(runner)) runner = seed;
      }
    }
    if (level == 1 && MotionDistance(best.delta, 0.0) >= 4.0) {
      uint parent_agreements = 0;
      [unroll] for (uint parent_index = 1; parent_index <= 7; parent_index += 2) {
        const Match a = seeds[parent_index];
        const Match b = seeds[parent_index + 1];
        const bool agrees = (a.cost < INVALID_COST && MotionDistance(best.delta, a.delta) <= 2.0)
            || (b.cost < INVALID_COST && MotionDistance(best.delta, b.delta) <= 2.0);
        parent_agreements += agrees ? 1 : 0;
      }
      // Large motion with a fine match in only one parent window is often a
      // periodic alias or an occlusion. Preserve the candidate with a low margin.
      spatial_reliability = saturate(0.04 + 0.32 * parent_agreements);
    }
  }
  float4 primary = EncodeMatch(best, runner, patch.contrast);
  primary.w *= spatial_reliability;
  Primary[cell] = primary;
  Secondary[cell] = EncodeMatch(runner, best, patch.contrast);
}
