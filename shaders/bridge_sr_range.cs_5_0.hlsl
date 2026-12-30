// A game may reserve part of the Z viewport for a later pass. Normalize
// before storing the shared plane, with near = 1 in either direction.
Texture2D<float> Depth : register(t0);
RWTexture2D<float> Twin : register(u0);

cbuffer Viewport : register(b0) {
  float FarDepth;
  float SignedScale;
  float2 SourceOrigin;
};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  precise float relative = Depth.Load(int3(id.xy + SourceOrigin, 0)) - FarDepth;
  precise float normalized = relative * SignedScale;
  Twin[id.xy] = saturate(normalized);
}
