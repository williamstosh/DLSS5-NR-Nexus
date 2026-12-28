// SPDX-License-Identifier: MIT
// AuditCS is called as a helper. FXC ignores its entry-only numthreads
// attribute here. Our own entry below declares the same group size.
// One grid point per thread keeps the GPU busy even on a small audit grid.
// The sample coordinates, hypotheses and integer cost sums stay unchanged.
#define AUDIT_BLOCK 1u
#pragma warning(push)
#pragma warning(disable: 3554)
#include "../third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl"
#pragma warning(pop)
#include "scene_audit_phase.hlsli"
#include "scene_depth_camera.hlsli"

// The asynchronous compositor reports an aggregate across completed fits,
// not a particular audit pair. Measure the same frame's game camera here.
// Like live_compose.cpp, use pixels of the active depth plane. A missing
// camera or invalid projection contributes no sample, a still one adds zero.
void MeasureCamera(uint2 cell) {
  const uint2 texel = cell * grid.z + (grid.z >> 1u);
  const uint2 at = Matching(texel, sources.zw, sizes.xy);
  const float depth = SceneDepthAt(at);
  float2 delta;
  if (depth >= 0 && depth <= 1 && SceneCameraMotion(at, Column(depth), delta) && all(abs(delta) < 1.0)) {
    // Reuse the spare second-half mover words. Q16.16 keeps the mean
    // independent of dispatch order without shader-model 6 atomics.
    const uint offset = (SUM_WORDS / 2u + MOVER_WORD) * 4u;
    const uint value = uint(round(length(delta * float2(sizes.zw)) * 65536.0));
    uint was;
    sums.InterlockedAdd(offset, 1u, was);
    sums.InterlockedAdd(offset + 4u, value, was);
    if (was > 0xffffffffu - value) sums.InterlockedAdd(offset + 8u, 1u, was);
  }
}

// All readings have been compared by AuditCS before testing jitter on
// the locked reading. Use identical, textured, in-bounds points for all
// four costs. The two single-axis controls can veto either interpretation.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
  if (modes.w != 0u || flips.z != 0u) {
    AuditCS(id, index);
  }
  if (truth.y != 0u && all(id.xy < grid.xy)) MeasureCamera(id.xy);
  if (!AUDIT_COMPARE_PHASE) return;
  uint2 first = id.xy * AUDIT_BLOCK;
  uint2 last = min(first + AUDIT_BLOCK, grid.xy);
  float2 halfTexel = 0.5 / float2(sources.zw);
  uint samples = 0;
  uint4 costs = 0;
  [loop] for (uint y = first.y; y < last.y; ++y) {
    [loop] for (uint x = first.x; x < last.x; ++x) {
      uint2 at = uint2(x, y) * grid.z + (grid.z >> 1u);
      float2 stored = StoredAt(Matching(at, sources.zw, sizes.xy));
      if (StoredEmpty(stored) || !HasDetail(int2(at))) continue;
      float2 raw = (float2(at) + 0.5) / float2(sources.zw) + Moved(stored, decode.xy, decode.zw, modes.z >> 1u);
      float2 shifted = raw + AUDIT_JITTER_UV;
      if (!(all(raw >= halfTexel) && all(raw <= 1 - halfTexel)
            && all(shifted >= halfTexel) && all(shifted <= 1 - halfTexel))) continue;
      float4 values = float4(lumaBefore.SampleLevel(linearClamp, raw, 0),
                             lumaBefore.SampleLevel(linearClamp, shifted, 0),
                             lumaBefore.SampleLevel(linearClamp, float2(shifted.x, raw.y), 0),
                             lumaBefore.SampleLevel(linearClamp, float2(raw.x, shifted.y), 0));
      costs += uint4(abs(values - lumaNow.Load(int3(at, 0))) * (255 * 16) + 0.5);
      ++samples;
    }
  }
  if (samples != 0u) {
    // LumaCS already clears the unused second half of the sums buffer.
    const uint offset = (SUM_WORDS / 2u) * 4u;
    uint was;
    sums.InterlockedAdd(offset, samples, was);
    [unroll] for (uint i = 0; i < 4; ++i) {
      sums.InterlockedAdd(offset + 4u * (i + 1u), costs[i], was);
    }
  }
}
