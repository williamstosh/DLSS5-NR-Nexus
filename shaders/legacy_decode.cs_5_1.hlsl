#include "legacy_common.hlsli"

[numthreads(16, 16, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  const uint2 pixel = dispatch_id.xy;
  if (any(pixel >= Size)) return;
  const float4 source = OutputOriginal.Load(int3(pixel, 0));
  float3 result = ResolvePixel(pixel, source.rgb);
  [branch]
  if (Padding.z != 0.0) {
    if (EstimatedNewSurface(EstimatedConfidence, pixel, Size)) {
      result = KeepCurrentSdrChroma(result, pixel);
    }
  }
  Output[VK_OUTPUT_PIXEL(pixel)] = float4(result, source.a);
}
