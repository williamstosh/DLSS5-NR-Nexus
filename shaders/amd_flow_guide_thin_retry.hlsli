/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// A retry uses the stored base, one current patch and the existing thin-band
// matcher. Both axes may be tried. Include the confidence test in the bound.
static const uint GUIDE_THIN_RETRY_TAPS = 91u;

uint2 ThinRetryPixel(uint tile, uint lane) {
  const uint pitch = (width + 7u) / 8u;
  return 8u * uint2(tile % pitch, tile / pitch) + uint2(lane % 8u, lane / 8u);
}

void PlanThinRetries(uint tile, uint order) {
  const uint address = GuideTileOffset(tile);
  uint2 requests = 0u;
  if (order >= GuideWork.Load(GUIDE_WORK_TILE_CUTOFF)) {
    const uint2 base_requests = GuideWork.Load2(address);
    [unroll] for (uint word = 0; word < 2u; ++word) {
      uint remaining = base_requests[word];
      [loop] while (remaining != 0u) {
        const uint lane = uint(firstbitlow(remaining));
        remaining &= remaining - 1u;
        // PLAN already recognized a surface conflict. Only positions which
        // requested a revisit and missed admission need a second opportunity.
        if (Confidence[ThinRetryPixel(tile, 32u * word + lane)] < 0.0) requests[word] |= 1u << lane;
      }
    }
  }
  const uint revisits = countbits(requests.x) + countbits(requests.y);
  GuideWork.Store4(address, uint4(requests, GUIDE_THIN_RETRY_TAPS * revisits, revisits));
}

bool RecoverThinGuide(uint2 pixel, float2 source_texel, float4 centers) {
  const float2 uv = (float2(pixel) + 0.5) / float2(width, height);
  const float2 spacing = 4.0 * source_texel;
  float3 patch[4];
  const float3 center = ReadDetailPatch(CurrentSource, uv, spacing, centers, patch);
  const bool horizontal = max(dot(abs(patch[0]), 1.0), dot(abs(patch[1]), 1.0))
      >= max(dot(abs(patch[2]), 1.0), dot(abs(patch[3]), 1.0));
  const float2 axis = horizontal ? float2(spacing.x, 0.0) : float2(0.0, spacing.y);
  const float2 base = Motion[pixel];
  const float base_error = HqReprojectionError(uv + base, axis, centers, center,
                                             patch[horizontal ? 0 : 2], patch[horizontal ? 1 : 3]);
  const float depth = NativeDepth.SampleLevel(LinearClamp, uv * depth_view.xy + depth_view.zw, 0);
  const float2 block_pixels = 8.0 * source_visible.xy / (source_texel * float2(analysis_width, analysis_height));
  float2 motion;
  float error;
  if (!FindHqThinMotion(uv, source_texel, block_pixels, centers, center, depth, base_error, motion, error)
      || all(motion == base)) return false;
  Motion[pixel] = motion;
  Confidence[pixel] = saturate(1.0 - error * 3.0);
  return true;
}

void FinishGuideRetries(uint tile, uint order) {
  uint executed = 0u, written = 0u;
  if (tile < GuideTileCount()) {
    const bool admitted = order < GuideWork.Load(GUIDE_WORK_TILE_CUTOFF);
    const uint2 requests = admitted ? GuideWork.Load2(GuideTileOffset(tile)) : 0u;
    const int2 phase_extent = GuidePhaseExtent();
    const uint2 first = ThinRetryPixel(tile, 0u);
    const bool phase = (GuideWork.Load(GuideTileOffset(tile) + 12u) & GUIDE_PHASE_RECEIVER) != 0u;
    uint source_width, source_height;
    CurrentSource.GetDimensions(source_width, source_height);
    const float2 source_texel = 1.0 / float2(source_width, source_height);
    const float4 centers = float4(source_visible.zw + 0.5 * source_texel,
        source_visible.zw + source_visible.xy - 0.5 * source_texel);
    [unroll] for (uint word = 0; word < 2u; ++word) {
      uint remaining = requests[word];
      [loop] while (remaining != 0u) {
        const uint lane = uint(firstbitlow(remaining));
        remaining &= remaining - 1u;
        ++executed;
        written += uint(RecoverThinGuide(ThinRetryPixel(tile, 32u * word + lane), source_texel, centers));
      }
    }
    if (phase) {
      [loop] for (uint lane = 0u; lane < 64u; ++lane) {
        const uint2 pixel = first + uint2(lane % 8u, lane / 8u);
        if (any(pixel >= uint2(width, height))) continue;
        const float2 uv = (float2(pixel) + 0.5) / float2(width, height);
        const uint owner = GuidePhaseOwner(uv, phase_extent);
        if (owner == 0u) continue;
        ++executed;
        written += uint(RecoverGuidePhase(pixel, uv, phase_extent, owner, source_texel, centers));
      }
    }
  }
  executed = WaveActiveSum(executed);
  written = WaveActiveSum(written);
  if (WaveIsFirstLane()) {
    if (executed != 0u) GuideWork.InterlockedAdd(GUIDE_WORK_EXECUTED, executed);
    if (written != 0u) GuideWork.InterlockedAdd(GUIDE_WORK_MOTION_WRITES, written);
  }
}
