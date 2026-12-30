#include "v6_color.hlsli"

// Preserve the final NR image. Distribute its edit into the auxiliary FG
// colors while keeping B = U + (1-a)H and valid premultiplied UI values.
// CodeMax is zero for floating-point scene colors and their premultiplied UI.
Texture2D<float4> EnhancedBack : register(t0);
Texture2D<float4> OriginalBack : register(t1);
Texture2D<float4> OriginalHudless : register(t2);
Texture2D<float4> OriginalUi : register(t3);
RWTexture2D<float4> HudlessOutput : register(u0);
RWTexture2D<float4> UiOutput : register(u1);

cbuffer ColorConstants : register(b0) {
  uint2 Size;
  uint Operation;
  uint CodeMax;
  uint2 SourceOrigin;
};

// Match fg_service::NativeLayerOperation. The original game still presents
// scRGB. Only the private XeFG scene and generated frame pass through PQ.
static const uint HUDLESS_ONLY = 1;
static const uint SCRGB_TO_PQ = 2;
static const uint PQ_TO_SCRGB = 3;
static const uint REPACK = 4;
static const uint SEPARATED_OVERLAY = 5;
static const float PQ_PEAK = 10000.0 / 80.0;

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= Size)) return;
  if (Operation >= SCRGB_TO_PQ && Operation <= REPACK) {
    float4 color = EnhancedBack.Load(int3(id.xy + SourceOrigin, 0));
    if (Operation == SCRGB_TO_PQ) {
      color.rgb = LinearToPQ(Bt709ToBt2020(color.rgb) / PQ_PEAK);
    } else if (Operation == PQ_TO_SCRGB) {
      color.rgb = Bt2020ToBt709(PQToLinear(color.rgb)) * PQ_PEAK;
    }
    HudlessOutput[id.xy] = color;
    return;
  }
  const float3 b = EnhancedBack.Load(int3(id.xy, 0)).rgb;
  const float3 original = OriginalBack.Load(int3(id.xy, 0)).rgb;
  const float4 h = OriginalHudless.Load(int3(id.xy, 0));
  if (Operation == SEPARATED_OVERLAY) {
    // MFG Unlocker layers.hlsl, Different (MIT, Copyright (c) 2026 Michael Robles).
    // NR edited the visible overlay, not the scene behind it. Applying that
    // delta to a dark background can burn a black copy of a bright glyph into H.
    const bool covered = any(abs(original - h.rgb) > 0.00024 * max(1.0, max(abs(original), abs(h.rgb))));
    HudlessOutput[id.xy] = float4(covered ? h.rgb : b, h.a);
    return;
  }
  if (Operation == HUDLESS_ONLY) {
    // Preserve the game's B-H HUD residual in the original color space.
    // The destination format handles UNORM bounds; scRGB stays unclipped.
    HudlessOutput[id.xy] = float4(h.rgb + (b - original), h.a);
    return;
  }
  const float a = saturate(OriginalUi.Load(int3(id.xy, 0)).a);
  float3 scene;
  float3 ui;
  if (a == 0.0) {
    scene = b;
    ui = 0.0;
  } else if (CodeMax == 0) {
    scene = h.rgb + (b - original);
    ui = b - (1.0 - a) * scene;
  } else {
    const float scale = float(CodeMax);
    float3 lower = 0.0;
    float3 upper = 1.0;
    if (a < 1.0) {
      lower = max(0.0, (b - a) / (1.0 - a));
      upper = min(1.0, b / (1.0 - a));
    }
    // Choose representable scene codes before deriving UI. Clipping a UI
    // residual instead would change the final NR color at translucent UI.
    scene = clamp(round((h.rgb + b - original) * scale),
                  ceil(lower * scale), floor(upper * scale)) / scale;
    ui = b - (1.0 - a) * scene;
  }
  HudlessOutput[id.xy] = float4(scene, h.a);
  UiOutput[id.xy] = float4(ui, a);
}
