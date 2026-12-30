/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <utility>

#include <embed/bridge_depth_sm4_vs.h>
#include <embed/bridge_motion_sm4_ps.h>

#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

// The native copy is preferred. If the device cannot export the source
// format, draw into the existing slot's half-float plane, before its signal.
// Like DepthSm4 this borrows only the relay's isolated immediate context.
class MotionCopy11 {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11VertexShader> vertex_;
  ComPtr<ID3D11PixelShader> pixel_;
  ComPtr<ID3D11Buffer> constants_;
  std::array<UINT, 4> origin_{};
  ComPtr<ID3D11Texture2D> scratch_;

  bool Prepare(ID3D11DeviceContext* context, const std::array<UINT, 4>& origin) noexcept {
    if (!vertex_ && FAILED(device_->CreateVertexShader(__bridge_depth_sm4_vs.data(), __bridge_depth_sm4_vs.size(),
                                                       nullptr, &vertex_))) return false;
    if (!pixel_ && FAILED(device_->CreatePixelShader(__bridge_motion_sm4_ps.data(), __bridge_motion_sm4_ps.size(),
                                                     nullptr, &pixel_))) return false;
    if (!constants_) {
      const D3D11_BUFFER_DESC desc{.ByteWidth = sizeof(origin), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_SUBRESOURCE_DATA data{.pSysMem = origin.data()};
      if (FAILED(device_->CreateBuffer(&desc, &data, &constants_))) return false;
    } else if (origin != origin_) {
      context->UpdateSubresource(constants_.Get(), 0, nullptr, origin.data(), 0, 0);
    }
    origin_ = origin;
    return true;
  }

 public:
  void Reset() noexcept { *this = {}; }

  bool Record(ID3D11DeviceContext* isolated, ID3D11Texture2D* input, const Image& image,
              ID3D11Texture2D* target) noexcept {
    if (!isolated || !input || !target || input == target || !image.width || !image.height) return false;
    D3D11_TEXTURE2D_DESC source{}, output{};
    input->GetDesc(&source);
    target->GetDesc(&output);
    if (source.SampleDesc.Count != 1 || image.subresource >= source.MipLevels * source.ArraySize
        || image.width > output.Width || image.height > output.Height) return false;
    UINT mip = image.subresource % source.MipLevels, layer = image.subresource / source.MipLevels;
    const UINT width = (std::max)(1u, source.Width >> mip), height = (std::max)(1u, source.Height >> mip);
    if (image.x >= width || image.y >= height || image.width > width - image.x || image.height > height - image.y) return false;
    ComPtr<ID3D11Device> device;
    isolated->GetDevice(&device);
    if (device.Get() != device_.Get()) {
      Reset();
      device_ = std::move(device);
    }
    UINT x = image.x, y = image.y;
    if (!(source.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
      // Render-only game targets have no SRV. Stage exactly the active box
      // on the same queue. Never retain an application texture in this cache.
      D3D11_TEXTURE2D_DESC cached{};
      if (scratch_) scratch_->GetDesc(&cached);
      if (cached.Width != image.width || cached.Height != image.height || cached.Format != image.format) {
        const D3D11_TEXTURE2D_DESC desc{.Width = image.width, .Height = image.height, .MipLevels = 1, .ArraySize = 1,
            .Format = image.format, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, scratch_.ReleaseAndGetAddressOf()))) return false;
      }
      const D3D11_BOX area{x, y, 0, x + image.width, y + image.height, 1};
      isolated->CopySubresourceRegion(scratch_.Get(), 0, 0, 0, 0, input, image.subresource, &area);
      input = scratch_.Get();
      x = y = mip = layer = 0;
    }
    const D3D11_SHADER_RESOURCE_VIEW_DESC view{.Format = image.format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY,
                                              .Texture2DArray = {mip, 1, layer, 1}};
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(device_->CreateShaderResourceView(input, &view, &srv))
        || FAILED(device_->CreateRenderTargetView(target, nullptr, &rtv)) || !Prepare(isolated, {x, y})) return false;

    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(image.width), static_cast<float>(image.height), 0, 1};
    isolated->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    isolated->RSSetViewports(1, &viewport);
    isolated->VSSetShader(vertex_.Get(), nullptr, 0);
    isolated->PSSetShader(pixel_.Get(), nullptr, 0);
    isolated->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    isolated->PSSetShaderResources(0, 1, srv.GetAddressOf());
    isolated->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    isolated->Draw(3, 0);

    ID3D11ShaderResourceView* empty_srv = nullptr;
    ID3D11Buffer* empty_cb = nullptr;
    isolated->OMSetRenderTargets(0, nullptr, nullptr);
    isolated->PSSetShaderResources(0, 1, &empty_srv);
    isolated->PSSetConstantBuffers(0, 1, &empty_cb);
    isolated->PSSetShader(nullptr, nullptr, 0);
    isolated->VSSetShader(nullptr, nullptr, 0);
    return true;
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy
