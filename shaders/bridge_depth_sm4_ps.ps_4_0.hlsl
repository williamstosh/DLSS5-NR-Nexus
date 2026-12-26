Texture2D<float> Depth : register(t0);

cbuffer Viewport : register(b0) {
  float FarDepth;
  float SignedScale;
};

// Match bridge_sr_range. Normalize before storing the possibly half-width RT.
float main(float4 position : SV_Position) : SV_Target {
  precise float relative = Depth.Load(int3(position.xy, 0)) - FarDepth;
  precise float normalized = relative * SignedScale;
  return saturate(normalized);
}
