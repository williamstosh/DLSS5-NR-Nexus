sampler2D Depth : register(s0);
float4 Viewport : register(c0);

// Normalize in the INTZ sampler's precision before quantizing the relay RT.
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
  float depth = tex2Dlod(Depth, float4(uv, 0, 0)).r;
  return float4(saturate((depth - Viewport.x) * Viewport.y), 0, 0, 1);
}
