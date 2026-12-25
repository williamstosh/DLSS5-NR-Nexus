/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "host_gui_domain.hlsli"
Texture2D<float4> CleanHdr : register(t0);
Texture2D<float4> CapturedGui : register(t1);
cbuffer GuiDomain : register(b0) {
  uint SourceEncoding;
  uint SourceSdrFlags;
  float PaperWhiteNits;
  uint TargetEncoding;
};
struct Result {
  float4 complete_base : SV_Target0;
  float4 linear_gui : SV_Target1;
};
Result main(float4 position : SV_Position) {
  const int3 pixel = int3(int2(position.xy), 0);
  Result result;
  result.linear_gui = DecodeHostGuiHdr(CapturedGui.Load(pixel), SourceEncoding, SourceSdrFlags, PaperWhiteNits);
  result.complete_base = ComposeHostGuiHdr(CleanHdr.Load(pixel), result.linear_gui, TargetEncoding);
  return result;
}
