Texture2DMS<float> Depth : register(t0);

cbuffer Viewport : register(b0) {
  float FarDepth : packoffset(c0.x);
  float SignedScale : packoffset(c0.y);
  float SampleCount : packoffset(c0.z);
  float2 SourceOrigin : packoffset(c1);
};

// Cleared samples are at the far end. Keep the closest covered sample
// before viewport normalization so silhouettes do not blend with the sky.
float main(float4 position : SV_Position) : SV_Target {
  int2 pixel = int2(position.xy + SourceOrigin);
  float closest = Depth.Load(pixel, 0);
  [loop]
  for (int i = 1; i < (int)SampleCount; ++i) {
    float z = Depth.Load(pixel, i);
    closest = SignedScale > 0 ? max(closest, z) : min(closest, z);
  }
  precise float relative = closest - FarDepth;
  precise float normalized = relative * SignedScale;
  return saturate(normalized);
}
