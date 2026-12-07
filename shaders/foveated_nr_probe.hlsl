// Offline geometry/model probe. Inputs are synthetic SDR linear RGB; the
// model proxy uses the same sRGB transfer as the current unit-SDR NR codec.
#include "foveated_nr_math.hlsli"

cbuffer Layout : register(b0) {
  uint4 color_view;
  uint4 depth_view;
  uint4 motion_view;
  uint2 work_size;
  float2 motion_to_uv;
  float2 temporal_jitter_delta;
  float2 feather_uv;
  FoveatedAxis now_x;
  FoveatedAxis now_y;
  FoveatedAxis prev_x;
  FoveatedAxis prev_y;
  uint4 resolve_box;
};

Texture2D<float4> source_color : register(t0);
Texture2D<float> source_depth : register(t1);
Texture2D<float2> source_motion : register(t2);
Texture2D<float4> proxy : register(t3);
Texture2D<float4> neural : register(t4);
Texture2D<float4> base_scene : register(t5);
RWTexture2D<float4> output_color : register(u0);
RWTexture2D<float> output_depth : register(u1);
RWTexture2D<float2> output_motion : register(u2);
SamplerState linear_clamp : register(s0);

float2 ToSource(float2 work_uv) {
  return float2(MapToSource(work_uv.x, now_x), MapToSource(work_uv.y, now_y));
}

float2 ToWork(float2 source_uv) {
  return float2(MapToWork(source_uv.x, now_x), MapToWork(source_uv.y, now_y));
}

float4 SampleSource(float2 uv, uint2 texture_size) {
  const float2 lo = float2(color_view.xy) + 0.5f;
  const float2 hi = float2(color_view.xy + color_view.zw) - 0.5f;
  const float2 center = clamp(float2(color_view.xy) + uv * float2(color_view.zw), lo, hi);
  return source_color.SampleLevel(linear_clamp, center / float2(texture_size), 0.0f);
}

uint2 GuidePoint(float2 uv, uint4 view) {
  return view.xy + min(uint2(saturate(uv) * float2(view.zw)), view.zw - 1);
}

float3 EncodeSdr(float3 linear_rgb) {
  const float3 color = max(linear_rgb, 0.0f);
  return lerp(12.92f * color, 1.055f * pow(color, 1.0f / 2.4f) - 0.055f, step(0.0031308f, color));
}

float3 DecodeSdr(float3 encoded) {
  const float3 color = max(encoded, 0.0f);
  return lerp(color / 12.92f, pow((color + 0.055f) / 1.055f, 2.4f), step(0.04045f, color));
}

[numthreads(8, 8, 1)]
void Pack(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= work_size)) return;
  const float2 inv_work = 1.0f / float2(work_size);
  const float2 work_uv = (float2(id.xy) + 0.5f) * inv_work;
  const float2 now = ToSource(work_uv);
  uint2 texture_size;
  source_color.GetDimensions(texture_size.x, texture_size.y);
  const float2 source_pixel = 1.0f / float2(color_view.zw);
  const float2 footprint = ToSource((float2(id.xy) + 1.0f) * inv_work) - ToSource(float2(id.xy) * inv_work);
  const float2 radius = max(footprint - source_pixel, 0.0f) * 0.25f;
  float4 color = SampleSource(now, texture_size);
  if (any(radius > 1e-6f)) {
    color = 0.25f * (SampleSource(now + radius, texture_size)
        + SampleSource(now - radius, texture_size)
        + SampleSource(now + float2(radius.x, -radius.y), texture_size)
        + SampleSource(now + float2(-radius.x, radius.y), texture_size));
  }
  output_color[id.xy] = float4(EncodeSdr(color.rgb), color.a);
  output_depth[id.xy] = source_depth.Load(int3(GuidePoint(now, depth_view), 0));

  // Move the previous endpoint, not the vector. Caller supplies only the
  // jitter difference missing from the source MV convention.
  const float2 motion = source_motion.Load(int3(GuidePoint(now, motion_view), 0));
  const float2 previous = now + motion * motion_to_uv + temporal_jitter_delta;
  const float2 previous_work = float2(MapToWork(previous.x, prev_x), MapToWork(previous.y, prev_y));
  // A previous endpoint beyond the support deliberately stays out of bounds;
  // clamping would misrepresent a newly visible pixel as valid history.
  output_motion[id.xy] = (previous_work - work_uv) * float2(work_size);
}

[numthreads(8, 8, 1)]
void Resolve(uint3 id : SV_DispatchThreadID) {
  const bool overlay = all(resolve_box.zw != 0);
  const uint2 write_size = (overlay ? resolve_box.zw : color_view.zw);
  if (any(id.xy >= write_size)) return;
  const uint2 dst = id.xy + (overlay ? resolve_box.xy : 0);
  const float4 original = source_color.Load(int3(dst + color_view.xy, 0));
  const float3 underlay = (overlay ? base_scene.Load(int3(dst, 0)).rgb : original.rgb);
  const float2 source_uv = (float2(dst) + 0.5f) / float2(color_view.zw);
  const float2 support_lo = float2(now_x.support_begin, now_y.support_begin);
  const float2 support_hi = float2(now_x.support_end, now_y.support_end);
  const float2 support_distance = min(source_uv - support_lo, support_hi - source_uv);
  if (any(support_distance < 0.0f)) {
    output_color[dst] = float4(underlay, original.a);
    return;
  }
  const float2 work_uv = ToWork(source_uv);
  const float3 p = DecodeSdr(proxy.SampleLevel(linear_clamp, work_uv, 0.0f).rgb);
  const float3 n = DecodeSdr(neural.SampleLevel(linear_clamp, work_uv, 0.0f).rgb);
  // Halo supplies model context; only the requested, separate core is written.
  const float2 margin = (overlay ? min(float2(id.xy) + 0.5f, float2(write_size - id.xy) - 0.5f)
      / float2(color_view.zw) : support_distance);
  const float2 ramp = saturate(margin / max(feather_uv, 0.000001f));
  const float2 feather = (feather_uv > 0.0f) ? ramp * ramp * (3.0f - 2.0f * ramp) : 1.0f;
  const float3 ratio = max(n, 0.0001f) / max(p, 0.0001f);
  output_color[dst] = float4(lerp(underlay, original.rgb * ratio, feather.x * feather.y), original.a);
}
