/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Reserve both rings of a straight run of up to three coarse cells, plus
// local verification for every pixel they can reach, before sampling colour.
static const uint GUIDE_PHASE_CELLS = 25u;
static const uint GUIDE_PHASE_WITNESS_TAPS = 256u;
static const uint GUIDE_PHASE_PIXEL_TAPS = 16u;
static const uint GUIDE_PHASE_RECEIVER = 0x80000000u;

struct GuidePhaseSet {
  int2 middle;
  int2 step;
};

int2 GuidePhaseExtent() {
  return int2((uint2(analysis_width, analysis_height) + 7u) / 8u);
}

uint GuidePhaseOffset(int2 cell, int2 extent) {
  return GuidePhaseHeader() + 20u * uint(cell.y * extent.x + cell.x);
}

uint GuidePackedPhase(int2 phase) {
  return (uint(phase.x) & 0xffffu) | (uint(phase.y) << 16u);
}

int2 GuideUnpackedPhase(uint phase) {
  return int2(int(phase << 16u) >> 16, int(phase) >> 16);
}

float2 GuidePhaseScale() {
  return source_visible.xy / float2(analysis_width, analysis_height);
}

float2 GuidePhaseCenter(int2 cell) {
  const float2 start = 8.0 * float2(cell);
  return (start + 0.5 * min(8.0, float2(analysis_width, analysis_height) - start)) * GuidePhaseScale() + source_visible.zw;
}

bool ReadGuidePhases(int2 cell, int2 extent, out GuidePhaseSet set) {
  set = (GuidePhaseSet)0;
  if (any(cell < 0) || any(cell >= extent)) return false;
  int2 distinct[3];
  uint count = 0u;
  [loop] for (uint i = 0u; i < 9u; ++i) {
    const int2 offset = int2(i % 3u, i / 3u) - 1;
    const int2 motion = Flow.Load(int3(clamp(cell + offset, 0, extent - 1), 0));
    bool known = false;
    [loop] for (uint j = 0u; j < count; ++j) known = known || all(motion == distinct[j]);
    if (known) continue;
    if (count == 3u) return false;
    distinct[count++] = motion;
  }
  if (count != 3u) return false;
  const int2 low = min(min(distinct[0], distinct[1]), distinct[2]);
  const int2 high = max(max(distinct[0], distinct[1]), distinct[2]);
  if ((low.x != high.x) == (low.y != high.y)) return false;
  set.step = (high - low) / 2;
  set.middle = low + set.step;
  return all(set.middle + set.step == high)
      && (all(distinct[0] == set.middle) || all(distinct[1] == set.middle) || all(distinct[2] == set.middle));
}

bool SameGuidePhases(int2 cell, int2 extent, GuidePhaseSet set) {
  GuidePhaseSet other;
  return ReadGuidePhases(cell, extent, other) && all(other.middle == set.middle) && all(other.step == set.step);
}

void PlanGuidePhase(uint linear_index) {
  const int2 extent = GuidePhaseExtent();
  if (linear_index >= uint(extent.x * extent.y)) return;
  const int2 root = int2(linear_index % extent.x, linear_index / extent.x);
  const uint address = GuidePhaseOffset(root, extent);
  GuideWork.Store4(address, 0u);
  GuideWork.Store(address + 16u, 0u);
  GuidePhaseSet set;
  if (!ReadGuidePhases(root, extent, set)) return;
  uint source_width, source_height;
  CurrentSource.GetDimensions(source_width, source_height);
  const float2 source_pixels = float2(source_width, source_height);
  const float2 spacing = 8.0 * GuidePhaseScale();
  const float2 coarse_source_pixels = spacing * source_pixels;
  const float2 coarse_guide_pixels = spacing * float2(width, height);
  if (any(coarse_source_pixels > 64.0) || any(coarse_guide_pixels < 8.0) || any(coarse_guide_pixels > 64.0)
      || !any(float2(set.step) * GuidePhaseScale() > min(2.0 * spacing, 64.0 / source_pixels))) return;

  const int2 x = int2(1, 0), y = int2(0, 1);
  if (SameGuidePhases(root - x, extent, set) || SameGuidePhases(root - y, extent, set)) return;
  const bool right = SameGuidePhases(root + x, extent, set);
  const bool below = SameGuidePhases(root + y, extent, set);
  if (right && below) return;
  const int2 along = below ? y : x;
  const int2 across = below ? x : y;
  uint length = 1u;
  [unroll] for (uint i = 1u; i < 3u; ++i) {
    if (!SameGuidePhases(root + int(i) * along, extent, set)) break;
    ++length;
  }
  if (SameGuidePhases(root + int(length) * along, extent, set)) return;
  [loop] for (uint n = 1u; n < length; ++n) {
    const int2 cell = root + int(n) * along;
    if (SameGuidePhases(cell - across, extent, set) || SameGuidePhases(cell + across, extent, set)) return;
  }
  const uint2 tile = uint2(GuidePhaseCenter(root) * float2(width, height)) / 8u;
  const uint receiver_tile = GuideTileIndex(tile);
  const uint pixels = GUIDE_PHASE_CELLS * uint(ceil(coarse_guide_pixels.x)) * uint(ceil(coarse_guide_pixels.y));
  const uint taps = GUIDE_PHASE_CELLS * GUIDE_PHASE_WITNESS_TAPS + pixels * GUIDE_PHASE_PIXEL_TAPS;
  GuideWork.Store2(address, uint2(length | (below ? 4u : 0u), receiver_tile));
  GuideWork.InterlockedAdd(GuideTileOffset(receiver_tile) + 8u, taps);
  GuideWork.InterlockedAdd(GuideTileOffset(receiver_tile) + 12u, pixels);
}

void MarkGuidePhaseReceiver(int2 cell) {
  const float2 start = 8.0 * float2(cell);
  const float2 limit = min(start + 8.0, float2(analysis_width, analysis_height));
  const float2 scale = GuidePhaseScale();
  const float2 extent = float2(width, height);
  const uint2 first = uint2((start * scale + source_visible.zw) * extent) / 8u;
  const uint2 last = uint2(min(ceil((limit * scale + source_visible.zw) * extent) - 1.0, extent - 1.0)) / 8u;
  // Resolve has consumed the per-batch prefixes. Their high bit is spare
  // and marks just the fine tiles that can consume a verified group.
  [loop] for (uint y = first.y; y <= last.y; ++y) {
    [loop] for (uint x = first.x; x <= last.x; ++x) {
      GuideWork.InterlockedOr(GuideTileOffset(GuideTileIndex(uint2(x, y))) + 12u, GUIDE_PHASE_RECEIVER);
    }
  }
}

bool GuidePhaseConnected(float2 from, float2 to, float depth, float2 source_texel) {
  const float2 delta = abs((to - from) / source_texel);
  const uint steps = max(1u, uint(ceil(max(delta.x, delta.y) / 8.0)));
  [loop] for (uint i = 1u; i <= steps; ++i) {
    if (!HqSameDepth(depth, lerp(from, to, float(i) / float(steps)))) return false;
  }
  return true;
}

uint GuidePhaseOffered(int2 cell, int2 extent, GuidePhaseSet set) {
  uint offered = 0u;
  [unroll] for (uint i = 0u; i < 9u; ++i) {
    const int2 offset = int2(i % 3u, i / 3u) - 1;
    const int2 motion = Flow.Load(int3(clamp(cell + offset, 0, extent - 1), 0));
    if (all(motion == set.middle - set.step)) offered |= 1u;
    if (all(motion == set.middle)) offered |= 2u;
    if (all(motion == set.middle + set.step)) offered |= 4u;
  }
  return offered;
}

void VerifyGuidePhase(uint linear_index) {
  const int2 extent = GuidePhaseExtent();
  if (linear_index >= uint(extent.x * extent.y)) return;
  const int2 root = int2(linear_index % extent.x, linear_index / extent.x);
  const uint address = GuidePhaseOffset(root, extent);
  const uint2 plan = GuideWork.Load2(address);
  if (plan.x == 0u) return;
  const uint stride = GuideRegionStride(GuideTileCount());
  const uint order = (plan.y % stride) * GUIDE_WORK_REGIONS + plan.y / stride;
  if (order >= GuideWork.Load(GUIDE_WORK_TILE_CUTOFF)) return;

  GuidePhaseSet set;
  if (!ReadGuidePhases(root, extent, set)) return;
  const int length = int(plan.x & 3u);
  const int2 along = (plan.x & 4u) != 0u ? int2(0, 1) : int2(1, 0);
  const int2 across = along.yx;
  uint sw, sh;
  CurrentSource.GetDimensions(sw, sh);
  const float2 texel = 1.0 / float2(sw, sh);
  const float4 centers = float4(source_visible.zw + 0.5 * texel, source_visible.zw + source_visible.xy - 0.5 * texel);
  const float2 root_uv = GuidePhaseCenter(root);
  const float depth = NativeDepth.SampleLevel(LinearClamp, root_uv * depth_view.xy + depth_view.zw, 0);
  if (length > 1 && !GuidePhaseConnected(root_uv, GuidePhaseCenter(root + (length - 1) * along), depth, texel)) return;
  const float3 reference = CurrentSource.SampleLevel(LinearClamp, root_uv, 0).rgb;
  const float2 scale = GuidePhaseScale();
  const float2 motion[3] = {float2(set.middle - set.step) * scale, float2(set.middle) * scale, float2(set.middle + set.step) * scale};
  int3 receivers[GUIDE_PHASE_CELLS];
  uint receiver_count = 0u, support = 0u;
  float3 costs = 0.0;
  [loop] for (int ix = -2; ix < length + 2; ++ix) {
    const int nearest = clamp(ix, 0, length - 1);
    const int2 along_cell = root + ix * along;
    const int2 near_cell = root + nearest * along;
    if (any(along_cell < 0) || any(along_cell >= extent)) continue;
    const float2 center = GuidePhaseCenter(along_cell);
    if (!GuidePhaseConnected(GuidePhaseCenter(near_cell), center, depth, texel)) continue;
    [loop] for (int iy = -2; iy <= 2; ++iy) {
      const int distance = abs(ix - nearest) + abs(iy);
      if (distance > 2) continue;
      const int2 cell = along_cell + iy * across;
      if (any(cell < 0) || any(cell >= extent)) continue;
      const float2 site = GuidePhaseCenter(cell);
      if (!GuidePhaseConnected(center, site, depth, texel)) continue;
      const uint visible_phases = GuidePhaseOffered(cell, extent, set);
      if (countbits(visible_phases) >= 2u) receivers[receiver_count++] = int3(cell, int(visible_phases));
      if (distance != 2) continue;
      [loop] for (uint i = 0u; i < 16u; ++i) {
        const float2 tap = site + (float2(i % 4u, i / 4u) * 2.0 - 3.0) * scale;
        if (!HqClosedInBounds(tap, centers) || !GuidePhaseConnected(site, tap, depth, texel)) continue;
        const float3 current = CurrentSource.SampleLevel(LinearClamp, tap, 0).rgb;
        if (SurfaceColorPenalty(reference, current) > 0.065) continue;
        float3 errors;
        bool common = true;
        [unroll] for (uint p = 0u; p < 3u; ++p) {
          if (!HqClosedInBounds(tap + motion[p], centers)) {
            common = false;
            break;
          }
          const float3 old = PreviousSource.SampleLevel(LinearClamp, tap + motion[p], 0).rgb;
          if (SurfaceColorPenalty(current, old) > 0.065) {
            common = false;
            break;
          }
          errors[p] = dot(abs(current - old), 1.0 / 3.0) / max(0.1, dot(abs(current), 1.0 / 3.0));
        }
        if (!common) continue;
        costs += errors;
        ++support;
      }
    }
  }
  if (support < 3u) return;
  uint best = costs.x < costs.y ? 0u : 1u;
  if (costs.z < costs[best]) best = 2u;
  const float rival = min(costs[(best + 1u) % 3u], costs[(best + 2u) % 3u]);
  if (!(costs[best] <= 0.035 * support && costs[best] + 0.012 * support < rival)) return;

  GuideWork.Store4(address, uint4(GuidePackedPhase(set.middle), GuidePackedPhase(set.step), best, asuint(depth)));
  [loop] for (uint n = 0u; n < receiver_count; ++n) {
    const int3 receiver = receivers[n];
    if ((uint(receiver.z) & (1u << best)) == 0u) continue;
    const uint receiver_owner = GuidePhaseOffset(receiver.xy, extent) + 16u;
    uint old;
    GuideWork.InterlockedCompareExchange(receiver_owner, 0u, linear_index + 1u, old);
    if (old == 0u) MarkGuidePhaseReceiver(receiver.xy);
    else GuideWork.InterlockedOr(receiver_owner, 0xffffffffu);
  }
}

uint GuidePhaseOwner(float2 uv, int2 extent) {
  const float2 position = (uv - source_visible.zw) / source_visible.xy;
  if (any(position < 0.0) || any(position > 1.0)) return 0u;
  const int2 cell = min(int2(position * float2(analysis_width, analysis_height) / 8.0), extent - 1);
  const uint owner = GuideWork.Load(GuidePhaseOffset(cell, extent) + 16u);
  return owner == 0xffffffffu ? 0u : owner;
}

bool RecoverGuidePhase(uint2 pixel, float2 uv, int2 extent, uint owner, float2 texel, float4 centers) {
  const int2 root = int2((owner - 1u) % extent.x, (owner - 1u) / extent.x);
  const uint4 group = GuideWork.Load4(GuidePhaseOffset(root, extent));
  const uint best = group.z;
  const int2 middle = GuideUnpackedPhase(group.x);
  const int2 step = GuideUnpackedPhase(group.y);
  const float2 scale = GuidePhaseScale();
  const float2 base = Motion[pixel];
  if (Confidence[pixel] < 0.0) return false;
  bool losing_phase = false;
  [unroll] for (uint p = 0u; p < 3u; ++p) {
    if (p == best) continue;
    const float2 alternative = float2(middle + (int(p) - 1) * step) * scale;
    const float2 delta = (base - alternative) / texel;
    losing_phase = losing_phase || dot(delta, delta) <= 1.0;
  }
  if (!losing_phase) return false;

  const float depth = asfloat(group.w);
  if (!HqSameDepth(depth, uv)) return false;
  const float2 spacing = 4.0 * texel;
  float3 patch[4];
  const float3 center = ReadDetailPatch(CurrentSource, uv, spacing, centers, patch);
  const bool horizontal = max(dot(abs(patch[0]), 1.0), dot(abs(patch[1]), 1.0))
      >= max(dot(abs(patch[2]), 1.0), dot(abs(patch[3]), 1.0));
  const float2 axis = horizontal ? float2(spacing.x, 0.0) : float2(0.0, spacing.y);
  if (!HqSameDepth(depth, uv - axis) || !HqSameDepth(depth, uv + axis)) return false;

  const float2 nominal = float2(middle + (int(best) - 1) * step) * scale;
  uint2 half_bits = uint2(GuideStoredHalf(nominal.x), GuideStoredHalf(nominal.y));
  const float2 first = f16tof32(half_bits);
  const uint2 increment = uint2(abs(first) < abs(nominal));
  [unroll] for (uint trial = 0u; trial < 2u; ++trial) {
    const float2 motion = f16tof32(half_bits + trial * increment);
    const float error = HqReprojectionError(uv + motion, axis, centers, center,
                                            patch[horizontal ? 0 : 2], patch[horizontal ? 1 : 3], true);
    if (error <= 0.10 && any(motion != base)) {
      Motion[pixel] = motion;
      Confidence[pixel] = saturate(1.0 - error * 3.0);
      return true;
    }
    if (all(increment == 0u)) break;
  }
  return false;
}
