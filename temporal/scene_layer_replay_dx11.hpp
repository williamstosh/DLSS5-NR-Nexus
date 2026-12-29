/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <span>

#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h"

namespace renodx::addons::dlss5::internal::scene_layers::dx11 {

using Microsoft::WRL::ComPtr;

inline void CopyWhole(ID3D11DeviceContext* context, ID3D11Resource* destination, ID3D11Resource* source) {
  ComPtr<ID3D11Predicate> predicate;
  BOOL value = FALSE;
  context->GetPredication(&predicate, &value);
  if (predicate) {
    context->SetPredication(nullptr, FALSE);
  }
  context->CopyResource(destination, source);
  if (predicate) {
    context->SetPredication(predicate.Get(), value);
  }
}

// live_d3d11.cpp OffscreenDraw and ReplayBegin/End. Keep the picture in
// the producer's storage until its own display shader is available. An
// FP16 render target alone says nothing about the display transfer.
struct LayerReplay {
  ComPtr<ID3D11Texture2D> picture;
  ComPtr<ID3D11ShaderResourceView> read;
  ComPtr<ID3D11RenderTargetView> write;
  ComPtr<ID3D11Texture2D> srgb;
  D3D11_TEXTURE2D_DESC saved{};
  DXGI_FORMAT read_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT write_format = DXGI_FORMAT_UNKNOWN;

  bool Save(ID3D11DeviceContext* context, ID3D11Resource* target) {
    ComPtr<ID3D11Texture2D> texture;
    if (!target || FAILED(target->QueryInterface(IID_PPV_ARGS(&texture)))) return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.SampleDesc.Count != 1 || desc.MipLevels != 1 || desc.ArraySize != 1) return false;
    if (!picture || desc.Width != saved.Width || desc.Height != saved.Height || desc.Format != saved.Format) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.CPUAccessFlags = desc.MiscFlags = 0;
      read.Reset();
      picture.Reset();
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &picture))) return false;
      saved = desc;
    }
    CopyWhole(context, picture.Get(), target);
    return true;
  }

  bool Destination(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& output, DXGI_FORMAT format,
                   ComPtr<ID3D11Texture2D>& before) {
    using ::scene_feed::layers::Storage;
    if (write && write_format == format) return true;
    if (Storage(format) == DXGI_FORMAT_UNKNOWN || Storage(format) != Storage(output.Format)
        || output.SampleDesc.Count != 1 || output.MipLevels != 1 || output.ArraySize != 1) return false;
    auto desc = output;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    desc.CPUAccessFlags = desc.MiscFlags = 0;
    write.Reset();
    srgb.Reset();
    if (!before && FAILED(device->CreateTexture2D(&desc, nullptr, &before))) return false;
    if (format != output.Format) {
      // Only a swap buffer can have an sRGB RTV on typed UNORM storage.
      desc.Format = Storage(format) == DXGI_FORMAT_R8G8B8A8_UNORM
          ? DXGI_FORMAT_R8G8B8A8_TYPELESS : DXGI_FORMAT_B8G8R8A8_TYPELESS;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &srgb))) return false;
    }
    const D3D11_RENDER_TARGET_VIEW_DESC rtv{.Format = format, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
    write_format = format;
    return SUCCEEDED(device->CreateRenderTargetView(srgb ? srgb.Get() : before.Get(), &rtv, &write));
  }

  // As upstream, change only the picture read and the color destination.
  // ReShade's DX11 end_render_pass unbinds the RTV after the proxy draw
  // but leaves the display shader, sampler, constants and t0 in place.
  template <class Draw>
  bool Render(ID3D11DeviceContext* context, ID3D11Resource* source, uint64_t buffer, const D3D11_TEXTURE2D_DESC& output,
              ComPtr<ID3D11Texture2D>& before, std::span<const UINT> slots, const Draw& draw) {
    if (!picture || slots.empty() || slots.size() > 4) return false;
    ComPtr<ID3D11ShaderResourceView> original[4];
    ComPtr<ID3D11ShaderResourceView> replacement[4];
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    for (size_t i = 0; i < slots.size(); ++i) {
      context->PSGetShaderResources(slots[i], 1, &original[i]);
      if (!original[i]) return false;
      ComPtr<ID3D11Resource> sampled;
      original[i]->GetResource(&sampled);
      if (sampled.Get() != source) return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
      original[i]->GetDesc(&srv);
      if (srv.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || srv.Texture2D.MostDetailedMip) return false;
      if (!read || read_format != srv.Format) {
        read.Reset();
        if (FAILED(device->CreateShaderResourceView(picture.Get(), &srv, &read))) return false;
        read_format = srv.Format;
      }
      replacement[i] = read;
    }

    ID3D11RenderTargetView* targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(UINT(std::size(targets)), targets, &depth);
    ComPtr<ID3D11RenderTargetView> current;
    current.Attach(targets[0]);
    bool plain = true;
    for (size_t i = 1; i < std::size(targets); ++i) {
      if (targets[i]) {
        targets[i]->Release();
        plain = false;
      }
    }
    ID3D11UnorderedAccessView* writes[D3D11_1_UAV_SLOT_COUNT]{};
    const UINT count = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1
        ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
    context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, count, writes);
    for (auto* target : writes) {
      if (target) {
        target->Release();
        plain = false;
      }
    }
    ID3D11Buffer* streams[D3D11_SO_BUFFER_SLOT_COUNT]{};
    context->SOGetTargets(UINT(std::size(streams)), streams);
    for (auto* stream : streams) {
      if (stream) {
        stream->Release();
        plain = false;
      }
    }
    if (!plain) return false;
    auto format = output.Format;
    if (current) {
      ComPtr<ID3D11Resource> target;
      current->GetResource(&target);
      if (reinterpret_cast<uintptr_t>(target.Get()) != buffer) return false;
      D3D11_RENDER_TARGET_VIEW_DESC rtv{};
      current->GetDesc(&rtv);
      format = rtv.Format;
    }
    if (!Destination(device.Get(), output, format, before)) return false;
    context->OMSetRenderTargets(1, write.GetAddressOf(), nullptr);
    for (size_t i = 0; i < slots.size(); ++i) {
      context->PSSetShaderResources(slots[i], 1, replacement[i].GetAddressOf());
    }
    draw();
    for (size_t i = 0; i < slots.size(); ++i) {
      context->PSSetShaderResources(slots[i], 1, original[i].GetAddressOf());
    }
    context->OMSetRenderTargets(current ? 1 : 0, current.GetAddressOf(), depth.Get());
    if (srgb) {
      CopyWhole(context, before.Get(), srgb.Get());
    }
    return true;
  }
};
}  // namespace renodx::addons::dlss5::internal::scene_layers::dx11
