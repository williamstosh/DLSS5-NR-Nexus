// Present SR expects near = 1. Subtract in float before the typed UAV
// converts the result to R16_FLOAT, preserving small far-plane differences.
// Reversed depth uses the unmodified bridge_depth shader.
Texture2D<float> Depth : register(t0);
RWTexture2D<float> Twin : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  Twin[id.xy] = 1.0f - Depth.Load(int3(id.xy, 0));
}
