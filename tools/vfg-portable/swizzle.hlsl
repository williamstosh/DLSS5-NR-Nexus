// SPDX-License-Identifier: GPL-3.0-only
Texture2D<float4> source_texture : register(t0);
RWTexture2D<float4> destination_texture : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  destination_texture.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  destination_texture[id.xy] = source_texture[id.xy].bgra;
}
