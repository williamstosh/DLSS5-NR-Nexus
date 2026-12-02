/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// The budget guard supplies the geometry and selects a single writer before either guide is read.
static const uint GUIDE_SEAM_WIDTH = 2u;
static const uint GUIDE_SEAM_TAPS = 14u;

uint2 GuideSeamReserve() {
  // The tile order grants one row-major interval per region. Each of its
  // two ends can meet one edge in x and one full row of edges in y.
  const uint receivers = 2u * GUIDE_WORK_REGIONS * (((width + 7u) / 8u) + 1u) * 8u * GUIDE_SEAM_WIDTH;
  return uint2(receivers * GUIDE_SEAM_TAPS, receivers);
}

uint GuideTileOrder(uint2 tile) {
  const uint stride = GuideRegionStride(GuideTileCount());
  const uint index = GuideTileIndex(tile);
  return (index % stride) * GUIDE_WORK_REGIONS + index / stride;
}

bool GuideWanted(uint2 pixel) {
  const uint lane = 8u * (pixel.y % 8u) + pixel.x % 8u;
  const uint offset = GuideTileOffset(GuideTileIndex(pixel / 8u));
  return (GuideWork.Load(offset + 4u * (lane / 32u)) & (1u << (lane % 32u))) != 0u;
}

static const int2 GUIDE_SEAM_DIRECTIONS[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};

bool GuideSeamOwner(uint2 pixel, uint2 donor, uint cutoff) {
  const int2 position = int2(pixel);
  const int2 local = position % 8;
  [unroll] for (uint side = 0; side < 4u; ++side) {
    const int2 direction = GUIDE_SEAM_DIRECTIONS[side];
    const int distance = (side == 0u ? local.x + 1 : side == 1u ? 8 - local.x
        : side == 2u ? local.y + 1 : 8 - local.y);
    const int2 source = position + distance * direction;
    if (distance > int(GUIDE_SEAM_WIDTH) || any(source < 0) || any(source >= int2(width, height))) continue;
    if (GuideTileOrder(uint2(source) / 8u) < cutoff && GuideWanted(uint2(source))) return all(uint2(source) == donor);
  }
  return false;
}

float GuideSeamError(float3 current, float3 previous) {
  const float scale = max(0.1, dot(abs(current) + abs(previous), 1.0 / 3.0));
  return SurfaceColorPenalty(current, previous) + dot(abs(current - previous), 1.0 / 3.0) / scale;
}

bool TryGuideSeam(uint2 pixel, uint2 donor, int2 direction, GuideWorkRequest work) {
  const float2 base = Motion[pixel];
  const float confidence = Confidence[pixel];
  if (!(confidence >= 0.15) || !all(isfinite(base)) || all(base == work.witness_motion)) return false;
  uint source_width, source_height;
  CurrentSource.GetDimensions(source_width, source_height);
  const float2 source_texel = 1.0 / float2(source_width, source_height);
  if (any(abs(base - work.witness_base) > source_texel)) return false;
  const float2 grid = float2(width, height);
  const float2 uv = (pixel + 0.5) / grid;
  const float2 donor_uv = (donor + 0.5) / grid;
  const float2 candidate = uv + work.witness_motion;
  const float2 incumbent = uv + base;
  const float4 centers = float4(source_visible.zw + 0.5 * source_texel,
      source_visible.zw + source_visible.xy - 0.5 * source_texel);
  if (any(min(uv, min(candidate, incumbent)) < centers.xy)
      || any(max(uv, max(candidate, incumbent)) > centers.zw)) return false;
  const float3 current = CurrentSource.SampleLevel(LinearClamp, uv, 0).rgb;
  const float3 donor_color = CurrentSource.SampleLevel(LinearClamp, donor_uv, 0).rgb;
  // Chroma alone accepts two gray surfaces at very different luminance.
  if (!(GuideSeamError(current, donor_color) <= 0.044)) return false;
  const float depth = has_native_depth != 0 ? NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0) : 0.0;
  if (has_native_depth != 0 && !HqSameDepth(depth, donor_uv)) return false;
  const float new_center = GuideSeamError(current, PreviousSource.SampleLevel(LinearClamp, candidate, 0).rgb);
  const float old_center = GuideSeamError(current, PreviousSource.SampleLevel(LinearClamp, incumbent, 0).rgb);
  if (!(new_center <= min(0.035, old_center + 0.002))) return false;
  const float2 tangent = 3.0 * direction.yx * source_texel;
  float new_error = new_center, old_error = old_center;
  uint support = 1u;
  [unroll] for (int sign = -1; sign <= 1; sign += 2) {
    const float2 offset = sign * tangent;
    if (any(min(uv, min(candidate, incumbent)) + offset < centers.xy)
        || any(max(uv, max(candidate, incumbent)) + offset > centers.zw)) continue;
    const float3 side = CurrentSource.SampleLevel(LinearClamp, uv + offset, 0).rgb;
    if (!(GuideSeamError(current, side) <= 0.044) || (has_native_depth != 0 && !HqSameDepth(depth, uv + offset))) continue;
    const float next = GuideSeamError(side, PreviousSource.SampleLevel(LinearClamp, candidate + offset, 0).rgb);
    const float old = GuideSeamError(side, PreviousSource.SampleLevel(LinearClamp, incumbent + offset, 0).rgb);
    if (!(next <= min(0.055, old + 0.008))) return false;
    new_error += next;
    old_error += old;
    ++support;
  }
  if (support == 1u || new_error + 0.003 * support >= old_error) return false;
  Motion[pixel] = work.witness_motion;
  Confidence[pixel] = min(work.witness_confidence, saturate(1.0 - 3.0 * new_error / support));
  return true;
}

uint2 RefineGuideSeam(uint2 donor, uint cutoff, GuideWorkRequest work) {
  if (!work.surface_witness || !work.motion_written || work.witness_confidence < 0.5) return 0u;
  const uint2 tile_pixel = donor % 8u;
  if (all(tile_pixel > 0u) && all(tile_pixel < 7u)) return 0u;
  uint2 result = 0u;
  [unroll] for (uint side = 0; side < 4u; ++side) {
    const int2 direction = GUIDE_SEAM_DIRECTIONS[side];
    const int2 neighbor = int2(donor) + direction;
    if (any(neighbor < 0) || any(neighbor >= int2(width, height))
        || all(uint2(neighbor) / 8u == donor / 8u) || GuideTileOrder(uint2(neighbor) / 8u) < cutoff) continue;
    [unroll] for (uint distance = 1u; distance <= GUIDE_SEAM_WIDTH; ++distance) {
      const int2 target = int2(donor) + direction * int(distance);
      if (any(target < 0) || any(target >= int2(width, height))) continue;
      const uint2 pixel = uint2(target);
      if (!GuideWanted(pixel) || !GuideSeamOwner(pixel, donor, cutoff)) continue;
      ++result.x;
      result.y += uint(TryGuideSeam(pixel, donor, direction, work));
    }
  }
  return result;
}
