/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Level is the base-analysis texel span. Coarse search uses one group per
// window, child search one lane per window, and contours one lane per 8x8
// guide tile. Mode 7 allocates requests for one child level or all contours.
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
  uint search_scratch_offset;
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
#include "temporal_depth_view.hlsli"
#include "amd_flow_contour_gate.hlsli"
#include "amd_flow_contour_solve.hlsli"
#include "amd_flow_search_budget.hlsli"

static const uint TAP_COUNT = 9;
static const int COARSE_RADIUS = 8;
static const uint COARSE_DIAMETER = 2 * COARSE_RADIUS + 1;
static const uint COARSE_COUNT = COARSE_DIAMETER * COARSE_DIAMETER;
static const uint GROUP_SIZE = 64;
static const uint INVALID_KEY = 0xffffffffu;
static const float INVALID_COST = 2.0;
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

Patch LoadPatch(uint2 cell) {
  Patch patch;
  patch.base_center = WindowCenter(cell);
  patch.center = int2(patch.base_center / level);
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
  return patch;
}

void ScoreParentSeeds(Patch patch, uint cache, out Match seeds[17], out Match best) {
  // The four bracketing parent windows contribute both hypotheses. Past
  // the penultimate center, the final pair brackets full and partial cells.
  const float2 parent_position = patch.base_center / parent_step - 0.5;
  const int2 parent_first = clamp(int2(floor(parent_position)), 0, max(int2(parent_extent) - 2, 0));
  best = NO_MATCH;
  [loop] for (uint index = 0; index <= 8; ++index) {
    Match seed = NO_MATCH;
    const uint cost_offset = cache + 4u + 4u * index;
    if (index == 0) {
      seed.cost = (mode == 8 ? asfloat(RestartBudget.Load(cost_offset)) : MatchCost(patch, seed.delta));
    } else {
      const uint parent_index = (index - 1) / 2;
      const int2 parent = parent_first + int2(parent_index % 2, parent_index / 2);
      if (all(parent < int2(parent_extent))) {
        float4 packed;
        if ((index & 1u) != 0) {
          packed = ParentPrimary.Load(int3(parent, 0));
        } else {
          packed = ParentSecondary.Load(int3(parent, 0));
        }
        if (packed.z > 0.0) {
          // Parent deltas are already in base pixels, including shortened
          // center intervals. Cache only the scores and reuse these deltas.
          seed.delta = packed.xy;
          if (mode == 8) {
            seed.cost = asfloat(RestartBudget.Load(cost_offset));
          } else {
            seed.cost = (all(seed.delta == best.delta) ? best.cost : MatchCost(patch, seed.delta));
          }
        }
      }
    }
    if (mode == 6) RestartBudget.Store(cost_offset, asuint(seed.cost));
    seeds[index] = seed;
    if (Rank(seed) < Rank(best)) best = seed;
  }
  [unroll] for (uint index = 9; index < 17; ++index) seeds[index] = NO_MATCH;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex) {
  if (mode == 3) {
    if (group_index == 0) RestartBudget.Store4(RESTART_REQUESTS_OFFSET, uint4(0, 0, 0, 0));
    return;
  }
  if (mode == 7) {
    AllocateSearchRequests(group_index);
    return;
  }
  if (mode == 5 || mode == 9) {
    const uint2 tile = dispatch_id.xy;
    const uint2 origin = tile * 8u;
    const bool valid = all(origin < output_extent);
    const uint2 tiles = SearchGroupExtent(output_extent);
    const uint2 anchor = origin + 3u;
    const float2 uv = (anchor + 0.5) / float2(output_extent);
    const float2 texel = 1.0 / float2(source_extent);
    if (mode == 5) {
      uint mask = 0;
      if (contour_enabled != 0u && all(anchor < output_extent) && (SceneChange.Load(int3(1, 0, 0)) & 0x0fu) == 0) {
        mask = CheckHqContour(uv, texel, float2(analysis_extent)).mask;
      }
      // Use the first record word for the gate mask until solve replaces it
      // with a proposal or clears it. The fixed path always publishes zero.
      if (valid) RestartBudget.Store3(HqContourOffset(tile, output_extent), uint3(mask, 0u, 0u));
      if (contour_enabled != 0u) {
        PublishSearchRequests(group_id.xy, group_index, tiles, ContourRequestClass(tile, mask));
      }
    } else {
      uint mask = 0;
      if (valid) mask = RestartBudget.Load(HqContourOffset(tile, output_extent));
      const bool granted = AdmitSearchRequest(group_id.xy, group_index, tiles, ContourRequestClass(tile, mask));
      if (valid) {
        uint3 proposal = 0u;
        if (granted) {
          HqContourGate gate = SampleHqContourAnchor(uv, texel, float2(analysis_extent));
          gate.mask = mask;
          proposal = SolveHqContour(gate, uv, texel);
        }
        RestartBudget.Store3(HqContourOffset(tile, output_extent), proposal);
      }
    }
    return;
  }

  const uint2 cell = (mode == 1 ? group_id.xy : dispatch_id.xy);
  const bool valid = all(cell < output_extent);
  const uint cache = ((mode == 6 || mode == 8) && valid ? SearchWindowOffset(cell) : 0u);
  bool granted_restart = false;
  if (mode == 6) {
    // Zero skips an invalid window, one keeps only parent seeds, and higher
    // values identify the request class for an optional local restart.
    uint window_state = 0;
    uint request_class = NO_SEARCH_REQUEST;
    if (valid) {
      if ((SceneChange.Load(int3(1, 0, 0)) & 0x0fu) == 0) {
        const Patch patch = LoadPatch(cell);
        if (patch.covered != 0 && patch.contrast > 0.004) {
          Match seeds[17];
          Match best;
          ScoreParentSeeds(patch, cache, seeds, best);
          window_state = 1u;
          if (best.cost > 0.020) {
            request_class = (patch.contrast >= 0.035 && best.cost >= 0.035 ? 0u : 4u);
            window_state = 2u + request_class;
          }
        }
      }
      RestartBudget.Store(cache, window_state);
    }
    PublishSearchRequests(group_id.xy, group_index, output_extent, request_class);
    return;
  }
  if (mode == 8) {
    uint window_state = 0;
    if (valid) window_state = RestartBudget.Load(cache);
    const uint request_class = (window_state >= 2u ? window_state - 2u : NO_SEARCH_REQUEST);
    granted_restart = AdmitSearchRequest(group_id.xy, group_index, output_extent, request_class);
    if (window_state == 0u) {
      if (valid) {
        Primary[cell] = 0.0;
        Secondary[cell] = 0.0;
      }
      return;
    }
  }
  if (!valid) return;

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
  } else if (mode != 8 && (SceneChange.Load(int3(1, 0, 0)) & 0x0fu) != 0) {
    Primary[cell] = 0.0;
    Secondary[cell] = 0.0;
    return;
  }

  if (mode == 1) {
    if (group_index < TAP_COUNT) {
      const int2 center = int2(WindowCenter(cell) / level);
      CoarseLuma[group_index] = LoadCurrent(center + PatchOffset(group_index)).a;
    }
    GroupMemoryBarrierWithGroupSync();
  }

  const Patch patch = LoadPatch(cell);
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
    Match seeds[17];
    ScoreParentSeeds(patch, cache, seeds, best);
    const float separation = max(4.0, 2.0 * level);
    if (mode == 2 && best.cost > 0.020) {
      // Host proof bounds every possible request on the single-pass path.
      granted_restart = true;
      if (search_scratch_offset != 0u) {
        const uint wave_requests = WaveActiveCountBits(true);
        if (WaveIsFirstLane()) {
          uint ignored;
          RestartBudget.InterlockedAdd(RESTART_REQUESTS_OFFSET, wave_requests, ignored);
          RestartBudget.InterlockedAdd(RESTART_GRANTED_OFFSET, wave_requests, ignored);
        }
      }
    }
    if (granted_restart) {
      [loop] for (uint index = 9; index < 17; ++index) {
        const float2 delta = LevelOffsetDelta(patch.center, 4 * PYRAMID_OFFSETS[index - 8]);
        const Match seed = {delta, MatchCost(patch, delta)};
        seeds[index] = seed;
        if (Rank(seed) < Rank(best)) best = seed;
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
