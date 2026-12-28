/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>

#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

// Lives with the corresponding color slot. Only the direct callback borrows
// game textures. A delayed slot owns every image and the original CPU sample.
class SceneSlot10 {
  template <class T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  struct Plane {
    ComPtr<ID3D10Texture2D> copy;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> writer, reader;
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

    bool Allocate(ID3D10Device* device, ID3D11Device* relay, bool keyed, UINT w, UINT h, DXGI_FORMAT storage) noexcept {
      if (texture && w == width && h == height && storage == format) return true;
      *this = {};
      width = w;
      height = h;
      format = storage;
      // FL 10.0 cannot copy into a depth-stencil target. Preserve the
      // depth bits in the same typeless family, with an SRV-only binding.
      D3D10_TEXTURE2D_DESC desc{
          .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = storage,
          .SampleDesc = {1, 0}, .Usage = D3D10_USAGE_DEFAULT, .BindFlags = D3D10_BIND_SHADER_RESOURCE};
      if (relay) desc.MiscFlags = keyed ? D3D10_RESOURCE_MISC_SHARED_KEYEDMUTEX : D3D10_RESOURCE_MISC_SHARED;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &copy))) return false;
      if (!relay) return SUCCEEDED(copy.As(&texture));

      ComPtr<IDXGIResource> resource;
      HANDLE shared = nullptr;
      if (FAILED(copy.As(&resource)) || FAILED(resource->GetSharedHandle(&shared))
          || FAILED(relay->OpenSharedResource(shared, IID_PPV_ARGS(&texture)))
          || (keyed && (FAILED(copy.As(&writer)) || FAILED(texture.As(&reader))))) {
        texture.Reset();
        copy.Reset();
        writer.Reset();
        return false;
      }
      return true;
    }

    bool Store(ID3D10Device* device, ID3D11Device* relay, bool keyed, const Image& image, bool borrow_slice) noexcept {
      if (!image || image.handle > UINTPTR_MAX) return false;
      auto* resource = reinterpret_cast<ID3D10Resource*>(static_cast<uintptr_t>(image.handle));
      ComPtr<ID3D10Texture2D> source;
      if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&source)))) return false;
      ComPtr<ID3D10Device> owner;
      source->GetDevice(&owner);
      if (owner.Get() != device) return false;

      D3D10_TEXTURE2D_DESC desc{};
      source->GetDesc(&desc);
      if (!desc.MipLevels || image.subresource >= desc.MipLevels * desc.ArraySize
          || desc.SampleDesc.Count != image.samples) return false;
      const auto level = image.subresource % desc.MipLevels;
      const auto w = (std::max)(1u, desc.Width >> level), h = (std::max)(1u, desc.Height >> level);
      if (image.x >= w || image.y >= h || image.width > w - image.x || image.height > h - image.y) return false;

      if (!relay && (borrow_slice || (desc.MipLevels == 1 && desc.ArraySize == 1))) {
        *this = {};
        return SUCCEEDED(source.As(&texture));
      }
      // No color-style resolve for depth or raw vector encodings.
      if (desc.SampleDesc.Count != 1) return false;
      auto storage = desc.Format;
      switch (storage) {
        case DXGI_FORMAT_D16_UNORM: storage = DXGI_FORMAT_R16_TYPELESS; break;
        case DXGI_FORMAT_D24_UNORM_S8_UINT: storage = DXGI_FORMAT_R24G8_TYPELESS; break;
        case DXGI_FORMAT_D32_FLOAT: storage = DXGI_FORMAT_R32_TYPELESS; break;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: storage = DXGI_FORMAT_R32G8X24_TYPELESS; break;
        default: break;
      }
      if (!Allocate(device, relay, keyed, w, h, storage)) return false;
      if (writer) {
        const auto result = writer->AcquireSync(0, 0);
        if (result == WAIT_TIMEOUT) return false;
        if (result != S_OK) {
          *this = {};
          return false;
        }
      }

      // Relay copies already run inside the color's unpredicated interval.
      ComPtr<ID3D10Predicate> predicate;
      BOOL expected = FALSE;
      if (!relay) {
        device->GetPredication(&predicate, &expected);
        if (predicate) device->SetPredication(nullptr, FALSE);
      }
      device->CopySubresourceRegion(copy.Get(), 0, 0, 0, 0, source.Get(), image.subresource, nullptr);
      if (predicate) device->SetPredication(predicate.Get(), expected);
      if (writer && writer->ReleaseSync(1) != S_OK) {
        *this = {};
        return false;
      }
      return true;
    }

    void Write(ID3D10Device* device, ID3D11Device* relay, bool keyed, Image& image,
               bool borrow_slice = false) noexcept {
      if (!Store(device, relay, keyed, image, borrow_slice)) {
        image = {};
        return;
      }
      image.handle = reinterpret_cast<uintptr_t>(texture.Get());
      image.view = 0;
      if (copy) image.subresource = 0;
    }

    ID3D11Texture2D* Read(Image& image) noexcept {
      if (!image) return nullptr;
      if (reader && reader->AcquireSync(1, 0) != S_OK) {
        // Do not lend a busy plane or use its previous contents.
        image = {};
        *this = {};
        return nullptr;
      }
      return texture.Get();
    }

    void Release(ID3D11Texture2D* acquired) noexcept {
      if (acquired && reader && reader->ReleaseSync(0) != S_OK) *this = {};
      if (!copy) texture.Reset();  // Direct borrow ends with the callback.
    }
  };

  Plane motion_, depth_, layer_, alternate_motion_, alternate_depth_;
  Relay11 pending_;

 public:
  void Write(ID3D10Device* device, ID3D11Device* relay, bool keyed, const Relay11& sample) noexcept {
    if (!sample.sequence && !pending_.sequence) return;
    pending_ = sample;
    if (!sample.sequence) return;
    auto& fields = pending_.fields;
    // Compare the original game handles before replacing them with relay textures.
    if (SameRegion(fields.motion, fields.alternate_motion)) fields.alternate_motion = {};
    if (SameRegion(fields.depth, fields.alternate_depth)) fields.alternate_depth = {};
    // CopyMotion11 already reads a selected mip/slice and active rect.
    motion_.Write(device, relay, keyed, fields.motion, true);
    alternate_motion_.Write(device, relay, keyed, fields.alternate_motion, true);
    depth_.Write(device, relay, keyed, fields.depth);
    alternate_depth_.Write(device, relay, keyed, fields.alternate_depth);
    layer_.Write(device, relay, keyed, fields.before_ui);
  }

  class Access {
    SceneSlot10& slot_;

   public:
    const Relay11& planes;

    explicit Access(SceneSlot10& slot) noexcept : slot_(slot), planes(slot.pending_) {
      if (!planes.sequence) return;
      auto& active = slot.pending_;
      active.motion = slot.motion_.Read(active.fields.motion);
      active.depth = slot.depth_.Read(active.fields.depth);
      active.alternate_motion = slot.alternate_motion_.Read(active.fields.alternate_motion);
      active.alternate_depth = slot.alternate_depth_.Read(active.fields.alternate_depth);
      active.before_ui = slot.layer_.Read(active.fields.before_ui);
    }
    Access(const Access&) = delete;
    Access& operator=(const Access&) = delete;
    ~Access() {
      if (!planes.sequence) return;
      slot_.motion_.Release(planes.motion);
      slot_.depth_.Release(planes.depth);
      slot_.alternate_motion_.Release(planes.alternate_motion);
      slot_.alternate_depth_.Release(planes.alternate_depth);
      slot_.layer_.Release(planes.before_ui);
      slot_.pending_ = {};
    }
  };
};

}  // namespace renodx::addons::dlss5::bridge::legacy
