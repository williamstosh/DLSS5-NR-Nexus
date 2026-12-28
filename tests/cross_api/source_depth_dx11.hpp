/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>

#include "source_depth.hpp"

namespace nr::test::source {

class Dx11DepthScene : public DepthScene {
 public:
  void ReleaseView(ID3D11DeviceContext* context) {
    context->OMSetRenderTargets(0, nullptr, nullptr);
    view_.Reset();
  }

  void PrepareAction(ID3D11Device* device, ID3D11DeviceContext* context, DepthAction action) {
    if (action == DepthAction::REWRITE) return;
    CheckHr(context->QueryInterface(IID_PPV_ARGS(&immediate_)), "depth action requires D3D11.1");
    Check(immediate_->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE, "depth action requires immediate context");
    if (action != DepthAction::SWAP_STATE) return;
    Microsoft::WRL::ComPtr<ID3D11Device1> owner;
    CheckHr(device->QueryInterface(IID_PPV_ARGS(&owner)), "context state requires D3D11.1");
    const auto level = device->GetFeatureLevel();
    const auto flags = device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED
                           ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0;
    CheckHr(owner->CreateDeviceContextState(flags, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
                                            nullptr, &clean_), "CreateDeviceContextState(depth)");
  }

  void Resize(ID3D11Device* device, Size size, const DepthSchedule& schedule) {
    if (!shader_) {
      const auto code = Compile(schedule.complementary, false, schedule.camera);
      CheckHr(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader_),
              "CreateVertexShader(depth)");
      const D3D11_BUFFER_DESC desc{.ByteWidth = 16, .Usage = D3D11_USAGE_DEFAULT,
                                   .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      CheckHr(device->CreateBuffer(&desc, nullptr, &bounds_), "CreateBuffer(depth)");
      if (schedule.camera) {
        auto camera_desc = desc;
        camera_desc.ByteWidth = static_cast<UINT>(sizeof(Camera));
        if (schedule.mapped_camera) {
          camera_desc.Usage = D3D11_USAGE_DYNAMIC;
          camera_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        }
        CheckHr(device->CreateBuffer(&camera_desc, nullptr, &camera_), "CreateBuffer(depth camera)");
      }
      CD3D11_DEPTH_STENCIL_DESC state(D3D11_DEFAULT);
      state.DepthEnable = TRUE;
      state.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
      state.DepthFunc = D3D11_COMPARISON_LESS;
      CheckHr(device->CreateDepthStencilState(&state, &state_), "CreateDepthStencilState(depth)");
    }
    const D3D11_TEXTURE2D_DESC desc{
        .Width = size.width, .Height = size.height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R24G8_TYPELESS,
        .SampleDesc = {.Count = 1}, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    CheckHr(device->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D(depth)");
    const D3D11_DEPTH_STENCIL_VIEW_DESC dsv{
        .Format = DXGI_FORMAT_D24_UNORM_S8_UINT, .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
    CheckHr(device->CreateDepthStencilView(texture.Get(), &dsv, &view_), "CreateDepthStencilView(depth)");
    D3D11_TEXTURE2D_DESC actual{};
    D3D11_DEPTH_STENCIL_VIEW_DESC bound{};
    texture->GetDesc(&actual);
    view_->GetDesc(&bound);
    Check(actual.Width == size.width && actual.Height == size.height && actual.Format == desc.Format
              && actual.SampleDesc.Count == 1 && actual.MipLevels == 1 && actual.ArraySize == 1
              && bound.Format == dsv.Format && bound.ViewDimension == dsv.ViewDimension && !bound.Flags,
          "unexpected DX11 depth surface");
    ++generation;
  }

  void Draw(ID3D11DeviceContext* context, Size size, Pattern::Box box, const DepthSchedule& schedule, uint32_t frame) {
    const auto expected = schedule.DrawAt(frame) ? view_.Get() : nullptr;
    const auto action = schedule.ActionAt(frame);
    clear_qpc = clear_return_qpc = 0;
    complement_min = complement_max = 0;
    context->OMSetRenderTargets(0, nullptr, expected);
    if (expected) {
      const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(size.width), static_cast<float>(size.height),
                                    0, schedule.viewport_max};
      // Both draws use the entire XY viewport. Split the geometry on a pixel
      // boundary so each half contributes depth even with the same LESS test.
      const float split = 2.f * (size.width / 2) / size.width - 1;
      const std::array<float, 4> bounds = schedule.complementary
          ? std::array<float, 4>{-1.f, split, 0.2f, 0.f}
          : Bounds(size, box, schedule.camera);
      context->UpdateSubresource(bounds_.Get(), 0, nullptr, bounds.data(), 0, 0);
      context->IASetInputLayout(nullptr);
      context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      context->VSSetShader(shader_.Get(), nullptr, 0);
      context->VSSetConstantBuffers(0, 1, bounds_.GetAddressOf());
      if (schedule.mapped_camera) {
        const auto camera = Matrices(size, box, schedule.reversed);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        CheckHr(context->Map(camera_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped), "Map(depth camera)");
        std::memcpy(mapped.pData, &camera, sizeof(camera));
        context->Unmap(camera_.Get(), 0);
        BindCamera(context, camera_.Get());
      } else if (camera_) {
        BindCamera(context, camera_.Get(), size, box, schedule.reversed);
      }
      context->PSSetShader(nullptr, nullptr, 0);
      context->RSSetState(nullptr);
      context->RSSetViewports(1, &viewport);
      if (schedule.ObserveViewport()) viewport_max = ReadViewport(context, viewport).MaxDepth;
      context->OMSetDepthStencilState(state_.Get(), 0);
      context->ClearDepthStencilView(expected, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.f, 0);
      if (schedule.complementary) {
        context->Draw(4, 0);
        auto complement = viewport;
        complement.MinDepth = viewport.MaxDepth;
        complement.MaxDepth = 1.f;
        context->RSSetViewports(1, &complement);
        const auto current = ReadViewport(context, complement);
        const std::array<float, 4> right{split, 1.f, 0.8f, 0.f};
        context->UpdateSubresource(bounds_.Get(), 0, nullptr, right.data(), 0, 0);
        context->Draw(4, 0);
        complement_min = current.MinDepth;
        complement_max = current.MaxDepth;
      } else {
        context->DrawInstanced(4, 2, 0, 0);
      }
      if (schedule.clear_before_present) {
        clear_qpc = Qpc();
        context->ClearDepthStencilView(expected, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.f, 0);
        clear_return_qpc = Qpc();
      }
    }
    performed = DepthAction::NONE;
    action_qpc = action_return_qpc = 0;
    if (action != DepthAction::NONE) {
      Check(expected && (action == DepthAction::REWRITE || immediate_), "missing drawn depth for action");
      action_qpc = Qpc();
      if (action == DepthAction::REWRITE) {
        // A second full-screen near plane is distinguishable from the
        // original two depths and from the cleared image. No color writes.
        Check(clear_return_qpc != 0, "depth rewrite requires a closing clear");
        const std::array<float, 4> full_screen{schedule.camera ? -3.f : -1.f, 1, schedule.complementary ? 0.2f : 1.f, -1};
        if (schedule.complementary) {
          const D3D11_VIEWPORT original{0, 0, static_cast<float>(size.width), static_cast<float>(size.height),
                                        0, schedule.viewport_max};
          context->RSSetViewports(1, &original);
        }
        context->UpdateSubresource(bounds_.Get(), 0, nullptr, full_screen.data(), 0, 0);
        context->DrawInstanced(4, 1, 0, 0);
      } else if (action == DepthAction::DISCARD_VIEW) {
        immediate_->DiscardView(expected);
      } else if (action == DepthAction::DISCARD_RESOURCE) {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        expected->GetResource(&resource);
        Check(resource != nullptr, "missing DSV resource");
        immediate_->DiscardResource(resource.Get());
      } else {
        // Round-trip the state without drawing into it. Observing the same
        // DSV after the swap does not prove continuous raster state.
        Microsoft::WRL::ComPtr<ID3DDeviceContextState> previous;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> temporary;
        immediate_->SwapDeviceContextState(clean_.Get(), &previous);
        Check(previous != nullptr, "no previous context state");
        immediate_->OMGetRenderTargets(0, nullptr, &temporary);
        immediate_->SwapDeviceContextState(previous.Get(), nullptr);
        Check(!temporary, "temporary context unexpectedly retained DSV");
      }
      action_return_qpc = Qpc();
    }
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> actual;
    context->OMGetRenderTargets(0, nullptr, &actual);
    Check(actual.Get() == expected, "unexpected DSV before Present");
    bound = actual != nullptr;
    performed = action;
  }

 private:
  static D3D11_VIEWPORT ReadViewport(ID3D11DeviceContext* context, const D3D11_VIEWPORT& viewport) {
    UINT count = 1;
    D3D11_VIEWPORT current{};
    context->RSGetViewports(&count, &current);
    Check(count == 1 && current.TopLeftX == 0 && current.TopLeftY == 0 && current.Width == viewport.Width
              && current.Height == viewport.Height && current.MinDepth == viewport.MinDepth
              && current.MaxDepth == viewport.MaxDepth, "DX11 depth viewport readback");
    return current;
  }

  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> immediate_;
  Microsoft::WRL::ComPtr<ID3DDeviceContextState> clean_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> view_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> state_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> shader_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> bounds_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> camera_;
};

}  // namespace nr::test::source
