/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d9.h>
#include <wrl/client.h>
#include "source_depth.hpp"

namespace nr::test::source {

class Dx9DepthScene : public DepthScene {
 public:
  void ReleaseView(IDirect3DDevice9* device) {
    if (view_) CheckHr(device->SetDepthStencilSurface(nullptr), "unbind DX9 depth");
    view_.Reset();
  }

  void Resize(IDirect3DDevice9* device, Size size) {
    // Request the application's ordinary depth surface: the real, unmodified
    // ReShade Generic Depth add-on decides whether it can expose INTZ.
    CheckHr(device->CreateDepthStencilSurface(size.width, size.height, D3DFMT_D24S8,
                                               D3DMULTISAMPLE_NONE, 0, FALSE, &view_, nullptr),
            "CreateDepthStencilSurface(DX9 D24S8)");
    D3DSURFACE_DESC actual{};
    CheckHr(view_->GetDesc(&actual), "GetDesc(DX9 depth)");
    Check(actual.Width == size.width && actual.Height == size.height
              && actual.MultiSampleType == D3DMULTISAMPLE_NONE,
          "unexpected DX9 depth dimensions");
    ++generation;
  }

  void Draw(IDirect3DDevice9* device, IDirect3DSurface9* color, Size size, Pattern::Box box,
            const DepthSchedule& schedule, uint32_t frame) {
    auto* depth = schedule.DrawAt(frame) ? view_.Get() : nullptr;
    CheckHr(device->SetRenderTarget(0, color), "bind DX9 source color");
    CheckHr(device->SetDepthStencilSurface(depth), "bind DX9 depth");
    bound = depth != nullptr;
    if (!bound) return;
    const D3DVIEWPORT9 viewport{0, 0, size.width, size.height, 0, 1};
    CheckHr(device->SetViewport(&viewport), "DX9 depth viewport");
    CheckHr(device->SetVertexShader(nullptr), "DX9 depth fixed vertex pipeline");
    CheckHr(device->SetPixelShader(nullptr), "DX9 depth fixed pixel pipeline");
    CheckHr(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE), "DX9 depth input");
    CheckHr(device->SetRenderState(D3DRS_ZENABLE, TRUE), "DX9 depth test");
    CheckHr(device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE), "DX9 depth writes");
    CheckHr(device->SetRenderState(D3DRS_ZFUNC, schedule.reversed ? D3DCMP_GREATER : D3DCMP_LESS),
            "DX9 depth compare");
    CheckHr(device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE), "DX9 depth full viewport");
    CheckHr(device->SetRenderState(D3DRS_STENCILENABLE, FALSE), "DX9 depth stencil off");
    CheckHr(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE), "DX9 depth cull off");
    CheckHr(device->SetRenderState(D3DRS_COLORWRITEENABLE, 0), "DX9 depth only");
    CheckHr(device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, schedule.reversed ? 0.f : 1.f, 0),
            "DX9 full depth clear");
    struct Vertex { float x, y, z, rhw; DWORD color; };
    const auto draw = [&](Pattern::Box area, float z) {
      const auto left = static_cast<float>(area.left) - .5f;
      const auto top = static_cast<float>(area.top) - .5f;
      const auto right = static_cast<float>(area.right) - .5f;
      const auto bottom = static_cast<float>(area.bottom) - .5f;
      const Vertex quad[] = {
          {left, top, z, 1, 0xffffffffu}, {right, top, z, 1, 0xffffffffu},
          {left, bottom, z, 1, 0xffffffffu}, {right, bottom, z, 1, 0xffffffffu}};
      CheckHr(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex)), "DX9 depth quad");
    };
    CheckHr(device->BeginScene(), "begin DX9 depth scene");
    draw(box, static_cast<float>(schedule.NearDepth()));
    draw({0, 0, size.width, size.height}, static_cast<float>(schedule.FarDepth()));
    CheckHr(device->EndScene(), "end DX9 depth scene");
    CheckHr(device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf), "restore DX9 color writes");
    // Leave the actual depth resource bound through the official present
    // callback. The gap explicitly unbinds, so it cannot carry old guides.
  }

 private:
  Microsoft::WRL::ComPtr<IDirect3DSurface9> view_;
};

}  // namespace nr::test::source
