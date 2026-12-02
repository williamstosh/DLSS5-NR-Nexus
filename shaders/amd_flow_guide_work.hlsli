// Copyright (C) 2026. SPDX-License-Identifier: MIT
// The HQ variant budgets whole 8x8 tiles in a stable order. The mask still
// identifies just the pixels that need a second pass within a granted tile.
globallycoherent RWByteAddressBuffer GuideWork : register(u6);

static const uint GUIDE_WORK_CLEAR = 1u;
static const uint GUIDE_WORK_PLAN = 2u;
static const uint GUIDE_WORK_RESOLVE = 3u;
static const uint GUIDE_WORK_FINISH = 4u;
static const uint GUIDE_WORK_TALLY = 5u;
static const uint GUIDE_WORK_THIN_PLAN = 6u;
static const uint GUIDE_WORK_THIN_TALLY = 7u;
static const uint GUIDE_WORK_THIN_RESOLVE = 8u;
static const uint GUIDE_WORK_THIN_FINISH = 9u;
static const uint GUIDE_WORK_PHASE_PLAN = 10u;
static const uint GUIDE_WORK_PHASE_VERIFY = 11u;

static const uint GUIDE_WORK_REQUESTED = 0u;
static const uint GUIDE_WORK_FLAGS = 8u;
static const uint GUIDE_WORK_ADMITTED = 16u;
static const uint GUIDE_WORK_EXECUTED = 24u;
static const uint GUIDE_WORK_MOTION_WRITES = 28u;
static const uint GUIDE_WORK_CONFIDENCE_WRITES = 32u;
static const uint GUIDE_WORK_VERIFIED_UNCHANGED = 36u;
static const uint GUIDE_WORK_TILE_CUTOFF = 40u;
static const uint GUIDE_WORK_TILES = 44u;
static const uint GUIDE_WORK_TILES_PER_THREAD = 4u;
static const uint GUIDE_WORK_BATCH_TILES = 64u * GUIDE_WORK_TILES_PER_THREAD;
static const uint GUIDE_WORK_REGIONS = 16u;

struct GuideWorkRequest {
  uint taps;
  bool revisit;
  bool confidence_only;
  bool verified;
  bool motion_written;
  bool confidence_written;
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
  bool surface_witness;
  float2 witness_base;
  float2 witness_motion;
  float witness_confidence;
#endif
};

groupshared uint guide_revisit_mask[2];
groupshared uint guide_tile_taps;
groupshared uint2 guide_tile_prefix[64];

uint GuideTileIndex(uint2 group) {
  return group.y * ((width + 7u) / 8u) + group.x;
}

uint GuideTileCount() {
  return ((width + 7u) / 8u) * ((height + 7u) / 8u);
}

uint GuideTileOffset(uint index) {
  return GUIDE_WORK_TILES + 16u * index;
}

uint GuidePhaseHeader() {
  const uint tiles = GuideTileCount();
  return GuideTileOffset(tiles) + 8u * ((tiles + GUIDE_WORK_BATCH_TILES - 1u) / GUIDE_WORK_BATCH_TILES);
}

uint GuideRegionStride(uint tiles) {
  return (tiles + GUIDE_WORK_REGIONS - 1u) / GUIDE_WORK_REGIONS;
}

uint GuideOrderedTile(uint order, uint stride) {
  return (order % GUIDE_WORK_REGIONS) * stride + order / GUIDE_WORK_REGIONS;
}

#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
#include "amd_flow_guide_seam.hlsli"
#endif

void ResolveGuideBudget(bool thin_retry = false) {
  const uint tiles = GuideTileCount();
  const uint stride = GuideRegionStride(tiles);
  const uint orders = stride * GUIDE_WORK_REGIONS;
  const uint batches = (orders + GUIDE_WORK_BATCH_TILES - 1u) / GUIDE_WORK_BATCH_TILES;
  const uint2 frame_limits = uint2(padding.z, padding.y);
  const uint2 prior_admission = thin_retry ? GuideWork.Load2(GUIDE_WORK_ADMITTED) : 0u;
  const uint2 limits = frame_limits - min(frame_limits, prior_admission);
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
  const uint2 seam_reserve = GuideSeamReserve();
  const uint2 primary_limits = (!thin_retry && all(seam_reserve < limits) ? limits - seam_reserve : limits);
#else
  const uint2 primary_limits = limits;
#endif
  uint2 requested = 0u, admitted = 0u;
  uint cutoff = orders;
  [loop] for (uint batch = 0; batch < batches; ++batch) {
    const uint2 batch_work = GuideWork.Load2(GuideTileOffset(tiles) + 8u * batch);
    const uint2 next = requested + min(batch_work, 0xffffffffu - requested);
    if (cutoff == orders && any(next > primary_limits)) {
      const uint first = batch * GUIDE_WORK_BATCH_TILES;
      uint low = 0u, high = min(GUIDE_WORK_BATCH_TILES, orders - first);
      [loop] while (low < high) {
        const uint middle = (low + high + 1u) / 2u;
        const uint order = first + middle - 1u;
        const uint row = order / GUIDE_WORK_REGIONS;
        // Padding at the end of an interleaved row carries the preceding prefix.
        const uint last_region = min(order % GUIDE_WORK_REGIONS, (tiles - 1u - row) / stride);
        const uint2 prefix = GuideWork.Load2(GuideTileOffset(last_region * stride + row) + 8u);
        if (all(requested + prefix <= primary_limits)) {
          low = middle;
          admitted = requested + prefix;
        } else {
          high = middle - 1u;
        }
      }
      cutoff = first + low;
    } else if (cutoff == orders) {
      admitted = next;
    }
    requested = next;
  }
#if defined(NR_NEXUS_AMD_FLOW_HQ_SEAMS)
  // A frame that fits has no admission boundary to extend across.
  if (all(requested <= limits)) {
    cutoff = orders;
    admitted = requested;
  }
#endif
  if (thin_retry) {
    // Secondary work may request an entire coarse support group. Admit the
    // whole reservation or leave it for the base guide, under the same limits.
    const uint2 prior_requests = GuideWork.Load2(GUIDE_WORK_REQUESTED);
    const uint2 total = prior_requests + min(requested, 0xffffffffu - prior_requests);
    const uint old_flags = GuideWork.Load(GUIDE_WORK_FLAGS);
    const uint flags = (requested.x > limits.x ? 1u : 0u) | (requested.y > limits.y ? 2u : 0u);
    GuideWork.Store3(GUIDE_WORK_REQUESTED, uint3(total, old_flags | flags));
    GuideWork.Store2(GUIDE_WORK_ADMITTED, prior_admission + admitted);
    GuideWork.Store(GUIDE_WORK_TILE_CUTOFF, cutoff);
    return;
  }
  const uint flags = (requested.x > limits.x ? 1u : 0u) | (requested.y > limits.y ? 2u : 0u);
  GuideWork.Store4(GUIDE_WORK_REQUESTED, uint4(requested, flags, limits.y));
  GuideWork.Store2(GUIDE_WORK_ADMITTED, admitted);
  GuideWork.Store(GUIDE_WORK_TILE_CUTOFF, cutoff);
}

void TallyGuideTiles(uint batch, uint lane) {
  const uint tiles = GuideTileCount();
  const uint stride = GuideRegionStride(tiles);
  uint2 running = 0u;
  uint2 prefixes[GUIDE_WORK_TILES_PER_THREAD];
  uint indices[GUIDE_WORK_TILES_PER_THREAD];
  const uint first = batch * GUIDE_WORK_BATCH_TILES + lane * GUIDE_WORK_TILES_PER_THREAD;
  [unroll] for (uint i = 0; i < GUIDE_WORK_TILES_PER_THREAD; ++i) {
    const uint order = first + i;
    const uint index = GuideOrderedTile(order, stride);
    indices[i] = (order < stride * GUIDE_WORK_REGIONS ? index : tiles);
    if (indices[i] < tiles) running += GuideWork.Load2(GuideTileOffset(indices[i]) + 8u);
    prefixes[i] = running;
  }
  guide_tile_prefix[lane] = running;
  GroupMemoryBarrierWithGroupSync();
  [unroll] for (uint step = 1u; step < 64u; step *= 2u) {
    const uint2 previous = (lane >= step ? guide_tile_prefix[lane - step] : 0u);
    GroupMemoryBarrierWithGroupSync();
    guide_tile_prefix[lane] += previous;
    GroupMemoryBarrierWithGroupSync();
  }
  const uint2 inclusive = guide_tile_prefix[lane];
  const uint2 before = inclusive - running;
  [unroll] for (uint i = 0; i < GUIDE_WORK_TILES_PER_THREAD; ++i) {
    if (indices[i] < tiles) GuideWork.Store2(GuideTileOffset(indices[i]) + 8u, before + prefixes[i]);
  }
  if (lane == 63u) GuideWork.Store2(GuideTileOffset(tiles) + 8u * batch, inclusive);
}

// R16_FLOAT typed stores round toward zero. Compare the bits readers will get
// even when the nearest half is farther from zero than the float input.
uint GuideStoredHalf(float value) {
  const uint half_bits = f32tof16(value);
  return half_bits - uint(abs(f16tof32(half_bits)) > abs(value));
}

float2 GuideStoredMotion(float2 motion) {
  return f16tof32(uint2(GuideStoredHalf(motion.x), GuideStoredHalf(motion.y)));
}
