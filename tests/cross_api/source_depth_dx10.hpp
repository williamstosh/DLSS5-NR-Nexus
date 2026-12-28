/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d10_1.h>
#include <wrl/client.h>

#include "source_depth.hpp"

namespace nr::test::source {

class Dx10DepthScene : public DepthScene {
 public:
  void ReleaseView(ID3D10Device* device) {
    device->OMSetRenderTargets(0, nullptr, nullptr);
    view_.Reset();
  }

  static constexpr UINT BindFlags(D3D10_FEATURE_LEVEL1 level, UINT count) {
    // FL10_0 can rasterize into a multisampled depth target but cannot
    // sample its depth. Keep this case independent of shader input support.
    if (level == D3D10_FEATURE_LEVEL_10_0 && count > 1) return D3D10_BIND_DEPTH_STENCIL;
    return D3D10_BIND_DEPTH_STENCIL | D3D10_BIND_SHADER_RESOURCE;
  }

  void Resize(ID3D10Device* device, Size size, const DepthSchedule& schedule, D3D10_FEATURE_LEVEL1 level) {
    if (!shader_) {
      const auto code = Compile(false, schedule.reversed, schedule.camera);
      CheckHr(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), &shader_),
              "CreateVertexShader(DX10 depth)");
      const D3D10_BUFFER_DESC buffer{.ByteWidth = 16, .Usage = D3D10_USAGE_DEFAULT,
                                     .BindFlags = D3D10_BIND_CONSTANT_BUFFER};
      CheckHr(device->CreateBuffer(&buffer, nullptr, &bounds_), "CreateBuffer(DX10 depth)");
      if (schedule.camera) {
        auto camera_desc = buffer;
        camera_desc.ByteWidth = static_cast<UINT>(sizeof(Camera));
        CheckHr(device->CreateBuffer(&camera_desc, nullptr, &camera_), "CreateBuffer(depth camera)");
      }
      constexpr D3D10_DEPTH_STENCILOP_DESC keep{D3D10_STENCIL_OP_KEEP, D3D10_STENCIL_OP_KEEP,
                                                D3D10_STENCIL_OP_KEEP, D3D10_COMPARISON_ALWAYS};
      const D3D10_DEPTH_STENCIL_DESC state{
          .DepthEnable = TRUE, .DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL,
          .DepthFunc = schedule.reversed ? D3D10_COMPARISON_GREATER : D3D10_COMPARISON_LESS,
          .StencilReadMask = D3D10_DEFAULT_STENCIL_READ_MASK, .StencilWriteMask = D3D10_DEFAULT_STENCIL_WRITE_MASK,
          .FrontFace = keep, .BackFace = keep};
      CheckHr(device->CreateDepthStencilState(&state, &state_), "CreateDepthStencilState(DX10 depth)");
      const D3D10_RASTERIZER_DESC raster{.FillMode = D3D10_FILL_SOLID, .CullMode = D3D10_CULL_NONE,
          .DepthClipEnable = TRUE, .MultisampleEnable = schedule.SampleCount() > 1};
      CheckHr(device->CreateRasterizerState(&raster, &raster_), "CreateRasterizerState(DX10 depth)");
    }
    const auto count = schedule.SampleCount();
    if (count > 1) {
      UINT levels = 0;
      CheckHr(device->CheckMultisampleQualityLevels(DXGI_FORMAT_D24_UNORM_S8_UINT, count, &levels),
              "CheckMultisampleQualityLevels(DX10 D24)");
      Check(levels != 0, "unsupported DX10 D24 sample count");
    }
    // The swap chain stays single-sample. No RTV participates in this pass.
    const D3D10_TEXTURE2D_DESC desc{
        .Width = size.width, .Height = size.height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R24G8_TYPELESS,
        .SampleDesc = {.Count = count}, .Usage = D3D10_USAGE_DEFAULT,
        .BindFlags = BindFlags(level, count)};
    Microsoft::WRL::ComPtr<ID3D10Texture2D> texture;
    CheckHr(device->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D(DX10 depth)");
    const D3D10_DEPTH_STENCIL_VIEW_DESC dsv{.Format = DXGI_FORMAT_D24_UNORM_S8_UINT,
        .ViewDimension = count == 1 ? D3D10_DSV_DIMENSION_TEXTURE2D : D3D10_DSV_DIMENSION_TEXTURE2DMS};
    CheckHr(device->CreateDepthStencilView(texture.Get(), &dsv, &view_), "CreateDepthStencilView(DX10 depth)");
    D3D10_TEXTURE2D_DESC actual{};
    D3D10_DEPTH_STENCIL_VIEW_DESC slice{};
    texture->GetDesc(&actual);
    view_->GetDesc(&slice);
    Check(actual.Width == size.width && actual.Height == size.height && actual.Format == desc.Format
              && actual.SampleDesc.Count == count && !actual.SampleDesc.Quality && actual.MipLevels == 1
              && actual.ArraySize == 1 && slice.Format == dsv.Format && slice.ViewDimension == dsv.ViewDimension
              && (count != 1 || !slice.Texture2D.MipSlice), "unexpected DX10 depth surface");
    samples = actual.SampleDesc.Count;
    bind_flags = actual.BindFlags;
    ++generation;
  }

  void Draw(ID3D10Device* device, Size size, Pattern::Box box, const DepthSchedule& schedule, uint32_t frame) {
    auto* expected = schedule.DrawAt(frame) ? view_.Get() : nullptr;
    device->OMSetRenderTargets(0, nullptr, expected);
    if (expected) {
      const D3D10_VIEWPORT viewport{0, 0, size.width, size.height, 0.f, 1.f};
      const auto bounds = Bounds(size, box, schedule.camera);
      device->UpdateSubresource(bounds_.Get(), 0, nullptr, bounds.data(), 0, 0);
      device->IASetInputLayout(nullptr);
      device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      device->VSSetShader(shader_.Get());
      device->VSSetConstantBuffers(0, 1, bounds_.GetAddressOf());
      if (camera_) BindCamera(device, camera_.Get(), size, box, schedule.reversed);
      device->PSSetShader(nullptr);
      device->RSSetState(raster_.Get());
      device->RSSetViewports(1, &viewport);
      device->OMSetDepthStencilState(state_.Get(), 0);
      device->ClearDepthStencilView(expected, D3D10_CLEAR_DEPTH | D3D10_CLEAR_STENCIL, schedule.reversed ? 0.f : 1.f, 0);
      device->DrawInstanced(4, 2, 0, 0);
    }
    Microsoft::WRL::ComPtr<ID3D10DepthStencilView> actual;
    device->OMGetRenderTargets(0, nullptr, &actual);
    Check(actual.Get() == expected, "unexpected DX10 DSV before Present");
    bound = actual != nullptr;
  }

  UINT bind_flags = 0;

 private:
  Microsoft::WRL::ComPtr<ID3D10DepthStencilView> view_;
  Microsoft::WRL::ComPtr<ID3D10DepthStencilState> state_;
  Microsoft::WRL::ComPtr<ID3D10RasterizerState> raster_;
  Microsoft::WRL::ComPtr<ID3D10VertexShader> shader_;
  Microsoft::WRL::ComPtr<ID3D10Buffer> bounds_;
  Microsoft::WRL::ComPtr<ID3D10Buffer> camera_;
};

}  // namespace nr::test::source
