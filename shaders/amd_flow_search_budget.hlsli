/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

static const uint RESTART_REQUESTS_OFFSET = 0;
static const uint RESTART_GRANTED_OFFSET = 4;
static const uint CONTOUR_REQUESTS_OFFSET = 8;
static const uint CONTOUR_GRANTED_OFFSET = 12;
static const uint SEARCH_SCRATCH_HEADER_BYTES = 64;
static const uint SEARCH_GROUP_BYTES = 32;
static const uint SEARCH_WINDOW_BYTES = 40;
static const uint NO_SEARCH_REQUEST = 8;

groupshared uint SearchRequestMasks[16];
groupshared uint4 SearchChunkCounts[2][64];
groupshared bool SearchNeedsPrefixes;

uint2 SearchGroupExtent(uint2 cells) {
  return (cells + 7u) / 8u;
}

uint SearchGroupOffset(uint group) {
  return search_scratch_offset + SEARCH_SCRATCH_HEADER_BYTES + SEARCH_GROUP_BYTES * group;
}

uint SearchWindowOffset(uint2 cell) {
  const uint2 groups = SearchGroupExtent(output_extent);
  return SearchGroupOffset(groups.x * groups.y) + SEARCH_WINDOW_BYTES * (cell.y * output_extent.x + cell.x);
}

uint ContourRequestClass(uint2 tile, uint mask) {
  if (mask == 0) return NO_SEARCH_REQUEST;
  const bool2 partial = (tile * 8u + 8u) > output_extent;
  // Four supported sides outrank three. Split partial tiles by their covered
  // area so all requests within a class carry the same weight.
  return (countbits(mask) == 4 ? 0u : 4u) + uint(partial.x) + 2u * uint(partial.y);
}

uint SearchRequestLane(uint2 group, uint lane) {
  // Visit interleaved x/y positions before nearby positions. Offset the
  // ordering per group so a regular quota cannot select a repeated sub-grid.
  const uint x = lane & 7u;
  const uint y = lane >> 3u;
  const uint interleaved = ((x & 1u) << 5u) | ((y & 1u) << 4u) | ((x & 2u) << 2u)
      | ((y & 2u) << 1u) | ((x & 4u) >> 1u) | ((y & 4u) >> 2u);
  return interleaved ^ ((29u * group.x + 13u * group.y) & 63u);
}

void MarkSearchRequest(uint group_index, uint lane, uint request_class) {
  if (group_index < 16u) SearchRequestMasks[group_index] = 0;
  GroupMemoryBarrierWithGroupSync();
  if (request_class < NO_SEARCH_REQUEST) {
    // OR forms a set. Execution order cannot affect which requests it contains.
    InterlockedOr(SearchRequestMasks[2u * request_class + lane / 32u], 1u << (lane & 31u));
  }
  GroupMemoryBarrierWithGroupSync();
}

void PublishSearchRequests(uint2 group, uint group_index, uint2 cells, uint request_class) {
  MarkSearchRequest(group_index, SearchRequestLane(group, group_index), request_class);
  if (group_index < NO_SEARCH_REQUEST) {
    const uint group_offset = SearchGroupOffset(group.y * SearchGroupExtent(cells).x + group.x);
    RestartBudget.Store(group_offset + 4u * group_index,
                        countbits(SearchRequestMasks[2u * group_index]) + countbits(SearchRequestMasks[2u * group_index + 1u]));
  }
}

void AllocateSearchRequests(uint group_index) {
  const bool contour = level == 0;
  const uint2 groups = SearchGroupExtent(contour ? SearchGroupExtent(output_extent) : output_extent);
  const uint group_count = groups.x * groups.y;
  const uint groups_per_lane = (group_count + 63u) / 64u;
  const uint first = group_index * groups_per_lane;
  const uint end = min(first + groups_per_lane, group_count);
  uint4 low = 0;
  uint4 high = 0;
  [loop] for (uint group = first; group < end; ++group) {
    const uint offset = SearchGroupOffset(group);
    low += RestartBudget.Load4(offset);
    high += RestartBudget.Load4(offset + 16u);
  }
  SearchChunkCounts[0][group_index] = low;
  SearchChunkCounts[1][group_index] = high;
  GroupMemoryBarrierWithGroupSync();

  if (group_index == 0) {
    low = 0;
    high = 0;
    [loop] for (uint lane = 0; lane < 64u; ++lane) {
      const uint4 low_count = SearchChunkCounts[0][lane];
      const uint4 high_count = SearchChunkCounts[1][lane];
      SearchChunkCounts[0][lane] = low;
      SearchChunkCounts[1][lane] = high;
      low += low_count;
      high += high_count;
    }
    RestartBudget.Store4(search_scratch_offset, low);
    RestartBudget.Store4(search_scratch_offset + 16u, high);
    const uint requests_offset = (contour ? CONTOUR_REQUESTS_OFFSET : RESTART_REQUESTS_OFFSET);
    const uint granted_offset = (contour ? CONTOUR_GRANTED_OFFSET : RESTART_GRANTED_OFFSET);
    const uint prior_granted = RestartBudget.Load(granted_offset);
    // Coarse-to-fine dependency orders the layers. Each allocation consumes
    // from the same frame limit, after the preceding layer's actual grants.
    uint remaining = (contour ? contour_pixel_limit : restart_limit) - prior_granted;
    uint requested = 0;
    uint granted = 0;
    bool needs_prefixes = false;
    [unroll] for (uint request_class = 0; request_class < NO_SEARCH_REQUEST; ++request_class) {
      const uint count = (request_class < 4u ? low[request_class & 3u] : high[request_class & 3u]);
      const uint2 tile_extent = {
        (request_class & 1u) != 0 ? (output_extent.x & 7u) : 8u,
        (request_class & 2u) != 0 ? (output_extent.y & 7u) : 8u,
      };
      const uint weight = (contour ? max(1u, tile_extent.x * tile_extent.y) : 1u);
      const uint admitted = min(count, remaining / weight);
      const uint used = admitted * weight;
      remaining -= used;
      requested += count * weight;
      granted += used;
      needs_prefixes = needs_prefixes || (admitted != 0 && admitted < count);
      RestartBudget.Store(search_scratch_offset + 32u + 4u * request_class, admitted);
    }
    RestartBudget.Store(requests_offset, RestartBudget.Load(requests_offset) + requested);
    RestartBudget.Store(granted_offset, prior_granted + granted);
    SearchNeedsPrefixes = needs_prefixes;
  }
  GroupMemoryBarrierWithGroupSync();
  if (!SearchNeedsPrefixes) return;

  low = SearchChunkCounts[0][group_index];
  high = SearchChunkCounts[1][group_index];
  [loop] for (uint group = first; group < end; ++group) {
    const uint offset = SearchGroupOffset(group);
    const uint4 low_count = RestartBudget.Load4(offset);
    const uint4 high_count = RestartBudget.Load4(offset + 16u);
    RestartBudget.Store4(offset, low);
    RestartBudget.Store4(offset + 16u, high);
    low += low_count;
    high += high_count;
  }
}

bool AdmitSearchRequest(uint2 group, uint group_index, uint2 cells, uint request_class) {
  uint count = 0;
  uint quota = 0;
  if (request_class < NO_SEARCH_REQUEST) {
    count = RestartBudget.Load(search_scratch_offset + 4u * request_class);
    quota = RestartBudget.Load(search_scratch_offset + 32u + 4u * request_class);
  }
  const bool limited = quota != 0 && quota < count;
  const uint lane = SearchRequestLane(group, group_index);
  MarkSearchRequest(group_index, lane, limited ? request_class : NO_SEARCH_REQUEST);
  if (!limited) return quota != 0;

  const uint group_offset = SearchGroupOffset(group.y * SearchGroupExtent(cells).x + group.x);
  const uint local_mask = SearchRequestMasks[2u * request_class + lane / 32u];
  const uint lower_mask = (1u << (lane & 31u)) - 1u;
  const uint first_half = (lane >= 32u ? countbits(SearchRequestMasks[2u * request_class]) : 0u);
  const uint rank = RestartBudget.Load(group_offset + 4u * request_class) + first_half + countbits(local_mask & lower_mask);

  // Place quota markers evenly over the occupied ranks. Use the smaller of
  // the selected and omitted sets. Chunk the product at large extents to
  // keep the exact integer remainder without requiring native 64-bit math.
  // The plan allows at most 8 Mi guide pixels (at most 1 Mi tiles).
  const bool select_minority = quota <= count - quota;
  const uint marks = (select_minority ? quota : count - quota);
  uint remainder;
  if (count <= 65535u) {
    remainder = (rank * marks) % count;
  } else {
    const uint low = ((rank & 4095u) * marks) % count;
    const uint high = ((((rank >> 12u) * marks) % count) << 12u) % count;
    remainder = (low + high) % count;
  }
  const bool marked = (remainder + count / 2u) % count >= count - marks;
  return marked == select_minority;
}
