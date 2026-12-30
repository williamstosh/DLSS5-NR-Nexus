/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker, live_d3d11.cpp, RedirectBind, CameraView,
// RedirectDepthView, RedirectDepthCleared and ScaleRasterizer.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <array>
#include <cmath>

#include "../temporal/scene_inputs_dx11.hpp"
#include "scene_color_transfer_dx11.hpp"

namespace renodx::addons::dlss5::sr::scene_dx11 {

// The original low camera stays usable by every other game reader, even
// if Unity never submits the stretch. Mirror only its raster work. A UAV,
// stream-output buffer or a second color attachment belongs to the game
// alone and cannot safely receive the extra draw.
struct UnityOverlay {
  template <class T>
  using Ptr = Microsoft::WRL::ComPtr<T>;
  using Surface = scene_feed::dx11::Surface;

  static bool SingleTarget(ID3D11DeviceContext* context, Ptr<ID3D11RenderTargetView>& target,
                           Ptr<ID3D11DepthStencilView>& depth) noexcept {
    ID3D11RenderTargetView* views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    context->OMGetRenderTargets(UINT(std::size(views)), views, &depth);
    target.Attach(views[0]);
    bool single = target != nullptr;
    for (UINT i = 1; i < std::size(views); ++i) {
      if (!views[i]) continue;
      views[i]->Release();
      single = false;
    }
    if (!single) return false;
    ID3D11Buffer* streams[D3D11_SO_BUFFER_SLOT_COUNT]{};
    context->SOGetTargets(UINT(std::size(streams)), streams);
    for (auto* buffer : streams) {
      if (!buffer) continue;
      buffer->Release();
      single = false;
    }
    Ptr<ID3D11Device> device;
    context->GetDevice(&device);
    ID3D11UnorderedAccessView* uavs[D3D11_1_UAV_SLOT_COUNT]{};
    const UINT limit = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1
        ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
    context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, limit, uavs);
    for (UINT i = 0; i < limit; ++i) {
      if (!uavs[i]) continue;
      uavs[i]->Release();
      single = false;
    }
    return single;
  }

  struct Depth {
    Ptr<ID3D11Resource> game;
    Ptr<ID3D11DepthStencilView> view;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };
  std::array<Depth, 2> depths;
  Ptr<ID3D11Resource> cleared;
  UINT flags = 0;
  float z = 1.f, far_z = 1.f;
  UINT8 mark = 0;
  Ptr<ID3D11ShaderResourceView> clean, read;
  Ptr<ID3D11Texture2D> image;
  Ptr<ID3D11RenderTargetView> write;
  UINT width = 0, height = 0;
  DXGI_FORMAT storage = DXGI_FORMAT_UNKNOWN, written = DXGI_FORMAT_UNKNOWN, sampled = DXGI_FORMAT_UNKNOWN;
  bool touched = false;

  void Close() noexcept {
    for (auto& item : depths) item.game.Reset();
    cleared.Reset();
    clean.Reset();
    flags = 0;
    touched = false;
  }

  // Original game references end with this marker's frame. Keep only
  // reusable private attachments across frames at the same dimensions.
  void Open(ID3D11ShaderResourceView* result, const scene_feed::dx11::Frame& frame,
            const Surface& camera, bool reversed) noexcept {
    if (width != frame.width || height != frame.height || storage != camera.storage) {
      *this = {};
      width = frame.width;
      height = frame.height;
      storage = camera.storage;
    }
    far_z = reversed ? 0.f : 1.f;
    clean = result;
  }

  void ClearDepth(ID3D11DeviceContext* context, ID3D11DepthStencilView* game,
                  const float* depth, const UINT8* stencil) noexcept {
    if (!clean || !game || (!depth && !stencil)) return;
    Ptr<ID3D11Resource> resource;
    game->GetResource(&resource);
    for (auto& item : depths) {
      if (item.game != resource) continue;
      context->ClearDepthStencilView(item.view.Get(), (depth ? D3D11_CLEAR_DEPTH : 0) | (stencil ? D3D11_CLEAR_STENCIL : 0),
                                     depth ? *depth : far_z, stencil ? *stencil : 0);
      return;
    }
    if (cleared != resource) flags = 0;
    cleared = resource;
    if (depth) { z = *depth; flags |= D3D11_CLEAR_DEPTH; }
    if (stencil) { mark = *stencil; flags |= D3D11_CLEAR_STENCIL; }
  }

  ID3D11DepthStencilView* DepthView(ID3D11DeviceContext* context, ID3D11DepthStencilView* game) noexcept {
    Ptr<ID3D11Resource> resource;
    game->GetResource(&resource);
    Depth* item = nullptr;
    for (auto& slot : depths) {
      if (slot.game == resource) return slot.view.Get();
      if (!slot.game && !item) item = &slot;
    }
    D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
    game->GetDesc(&desc);
    if (!item || desc.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D || desc.Texture2D.MipSlice) return nullptr;
    if (!item->view || item->format != desc.Format) {
      Ptr<ID3D11Device> device;
      context->GetDevice(&device);
      const D3D11_TEXTURE2D_DESC shape{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
          .Format = desc.Format, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_DEPTH_STENCIL};
      Ptr<ID3D11Texture2D> texture;
      desc.Flags = 0;
      if (FAILED(device->CreateTexture2D(&shape, nullptr, &texture))
          || FAILED(device->CreateDepthStencilView(texture.Get(), &desc, item->view.ReleaseAndGetAddressOf()))) return nullptr;
      item->format = desc.Format;
    }
    const UINT last = cleared == resource ? flags : 0;
    const bool stencil = desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT || desc.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    context->ClearDepthStencilView(item->view.Get(), D3D11_CLEAR_DEPTH | (stencil ? D3D11_CLEAR_STENCIL : 0),
        last & D3D11_CLEAR_DEPTH ? z : far_z, last & D3D11_CLEAR_STENCIL ? mark : 0);
    item->game = resource;
    return item->view.Get();
  }

  ID3D11ShaderResourceView* Read(ID3D11DeviceContext* context, DXGI_FORMAT format) noexcept {
    if (!touched) return nullptr;
    if (!read || sampled != format) {
      Ptr<ID3D11Device> device;
      context->GetDevice(&device);
      D3D11_SHADER_RESOURCE_VIEW_DESC desc{.Format = format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
      desc.Texture2D.MipLevels = 1;
      if (FAILED(device->CreateShaderResourceView(image.Get(), &desc, read.ReleaseAndGetAddressOf()))) return nullptr;
      sampled = format;
    }
    return read.Get();
  }

  bool Mirror(ID3D11DeviceContext* context, const Surface& camera, const scene_feed::dx11::Draw& draw,
              UINT instances, ID3D11ShaderResourceView* camera_input = nullptr, UINT input_slot = 0,
              internal::SceneColorTransfer* copy = nullptr, ID3D11ShaderResourceView* original_contents = nullptr) noexcept {
    Ptr<ID3D11RenderTargetView> game;
    Ptr<ID3D11DepthStencilView> depth;
    if (!draw.count || !SingleTarget(context, game, depth)) return false;
    D3D11_RENDER_TARGET_VIEW_DESC view{};
    game->GetDesc(&view);
    if (view.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || view.Texture2D.MipSlice) return false;
    if (!write || written != view.Format) {
      Ptr<ID3D11Device> device;
      context->GetDevice(&device);
      const D3D11_TEXTURE2D_DESC shape{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
          .Format = storage, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET};
      if ((!image && FAILED(device->CreateTexture2D(&shape, nullptr, &image)))
          || FAILED(device->CreateRenderTargetView(image.Get(), &view, write.ReleaseAndGetAddressOf()))) return false;
      written = view.Format;
    }
    auto* stand_in = depth ? DepthView(context, depth.Get()) : nullptr;
    if (depth && !stand_in) return false;
    if (original_contents) {
      if (!copy->Convert(context, original_contents, write.Get(), width, height, internal::SceneColorTransfer::RESAMPLE))
        return false;
    } else if (!touched && !camera_input) {
      Ptr<ID3D11Resource> scene;
      clean->GetResource(&scene);
      context->CopyResource(image.Get(), scene.Get());
    }
    touched = true;
    constexpr UINT COUNT = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    std::array<D3D11_VIEWPORT, COUNT> ports{};
    std::array<D3D11_RECT, COUNT> rects{};
    UINT n = COUNT, m = COUNT;
    context->RSGetViewports(&n, ports.data());
    context->RSGetScissorRects(&m, rects.data());
    auto scaled = ports;
    auto clipped = rects;
    const float sx = float(width) / camera.width, sy = float(height) / camera.height;
    for (UINT i = 0; i < n; ++i) {
      scaled[i].TopLeftX *= sx;
      scaled[i].TopLeftY *= sy;
      scaled[i].Width *= sx;
      scaled[i].Height *= sy;
    }
    for (UINT i = 0; i < m; ++i) {
      clipped[i].left = std::lround(double(rects[i].left) * sx);
      clipped[i].top = std::lround(double(rects[i].top) * sy);
      clipped[i].right = std::lround(double(rects[i].right) * sx);
      clipped[i].bottom = std::lround(double(rects[i].bottom) * sy);
    }

    Ptr<ID3D11ShaderResourceView> game_input;
    context->OMSetRenderTargets(1, write.GetAddressOf(), stand_in);
    if (camera_input) {
      context->PSGetShaderResources(input_slot, 1, &game_input);
      context->PSSetShaderResources(input_slot, 1, &camera_input);
    }
    context->RSSetViewports(n, scaled.data());
    context->RSSetScissorRects(m, clipped.data());
    if (draw.indexed) context->DrawIndexedInstanced(draw.count, instances, draw.first, draw.base_vertex, draw.instance);
    else context->DrawInstanced(draw.count, instances, draw.first, draw.instance);
    context->RSSetScissorRects(m, rects.data());
    context->RSSetViewports(n, ports.data());
    if (camera_input) context->PSSetShaderResources(input_slot, 1, game_input.GetAddressOf());
    context->OMSetRenderTargets(1, game.GetAddressOf(), depth.Get());
    return true;
  }
};

}  // namespace renodx::addons::dlss5::sr::scene_dx11
