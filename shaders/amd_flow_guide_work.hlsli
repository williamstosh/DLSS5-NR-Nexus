// Copyright (C) 2026. SPDX-License-Identifier: MIT
// The HQ variant uses a shared frame budget and two pixel masks per 8x8 group.
globallycoherent RWByteAddressBuffer GuideWork : register(u6);

static const uint GUIDE_WORK_CLEAR = 1u;
static const uint GUIDE_WORK_PLAN = 2u;
static const uint GUIDE_WORK_RESOLVE = 3u;
static const uint GUIDE_WORK_FINISH = 4u;

static const uint GUIDE_WORK_TAPS = 0u;
static const uint GUIDE_WORK_REVISITS = 4u;
static const uint GUIDE_WORK_FALLBACK = 8u;
static const uint GUIDE_WORK_MASKS = 12u;
// Cap repeated guide evaluation independently from the cost of source reprojection taps.
static const uint GUIDE_WORK_REVISIT_LIMIT = 2u << 20;

struct GuideWorkRequest {
  uint taps;
  bool revisit;
  bool confidence_only;
};

groupshared uint guide_work_masks[4];

uint GuideMaskOffset(uint2 group) {
  return GUIDE_WORK_MASKS + 16u * (group.y * ((width + 7u) / 8u) + group.x);
}

bool ReserveGuideTaps(uint taps) {
  const uint charge = WaveActiveSum(taps);
  if (charge == 0u) return true;
  uint spent = 0u;
  if (WaveIsFirstLane()) GuideWork.InterlockedAdd(GUIDE_WORK_TAPS, charge, spent);
  return WaveReadLaneFirst(spent) + charge <= padding.z;
}
