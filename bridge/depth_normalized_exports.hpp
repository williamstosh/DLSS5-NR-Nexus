/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

#include "launcher.hpp"
#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge {

// A plane set carries normalized depth (near=1), raw motion or the
// pre-UI picture in the source color's storage format. All fields share the color slot and its ready signal.
// Neither engine resources nor process addresses enter the mailbox.
class ScenePlaneExports {
  struct Plane {
    OwnedHandle texture_handle;
    uint64_t recipient = 0;
    uint64_t generation = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool writable_motion = false;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture11;
    Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
  };

  std::array<Plane, SLOT_COUNT> planes_;
  uint64_t generation_ = 0;
  ULONGLONG retry_at_ = 0;
  bool full_ = false;
  bool compact_motion_ = false;

  Plane* Prepare(const Channel& channel, uint32_t slot, DXGI_FORMAT format,
                 ID3D11Device* device11, ID3D12Device* device12, bool writable_motion = false) noexcept {
    const bool color = format != DXGI_FORMAT_UNKNOWN && format == channel.session->route.format;
    if (slot >= SLOT_COUNT || (!color && format != DXGI_FORMAT_R16_FLOAT && format != DXGI_FORMAT_R32_FLOAT
                               && !MotionFormat(format)) || (full_ && format != DXGI_FORMAT_R32_FLOAT)) return nullptr;
    if (format == DXGI_FORMAT_R32_FLOAT) full_ = true;
    auto& plane = planes_[slot];
    if (plane.format == format && plane.recipient && (!writable_motion || plane.writable_motion)) return &plane;
    if (GetTickCount64() < retry_at_) return nullptr;
    const auto& route = channel.session->route;
    Plane next{};
    HANDLE handle = nullptr;
    HRESULT hr = E_POINTER;
    if (device12) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = route.width,
          .Height = route.height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0},
          .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
          .Flags = writable_motion || ((route.api == Api::D3D12 || route.api == Api::D3D9) && !color && !MotionFormat(format)) ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
              : route.api == Api::OPENGL ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE};
      hr = device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON,
                                             nullptr, IID_PPV_ARGS(&next.texture12));
      if (SUCCEEDED(hr)) hr = device12->CreateSharedHandle(next.texture12.Get(), nullptr, GENERIC_ALL, nullptr, &handle);
    } else if (device11) {
      const D3D11_TEXTURE2D_DESC desc{.Width = route.width, .Height = route.height, .MipLevels = 1, .ArraySize = 1,
          .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE | (format == DXGI_FORMAT_R16G16_FLOAT ? D3D11_BIND_RENDER_TARGET : 0u),
          .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
      hr = device11->CreateTexture2D(&desc, nullptr, &next.texture11);
      // Some devices support R32G32_FLOAT on the source relay but not
      // with SHARED_NTHANDLE. Keep using the same RG16 slot as direct
      // half-float input so a format change never rebinds a live handle.
      if (format == DXGI_FORMAT_R32G32_FLOAT && (hr == E_INVALIDARG || hr == DXGI_ERROR_UNSUPPORTED)) {
        compact_motion_ = true;
        return nullptr;
      }
      Microsoft::WRL::ComPtr<IDXGIResource1> resource;
      if (SUCCEEDED(hr)) hr = next.texture11.As(&resource);
      if (SUCCEEDED(hr)) hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                           nullptr, &handle);
    }
    next.texture_handle.reset(handle);
    if (SUCCEEDED(hr)) hr = channel.ShareDepth(handle, &next.recipient);
    if (FAILED(hr)) {
      if (format == DXGI_FORMAT_R16_FLOAT && (hr == E_INVALIDARG || hr == DXGI_ERROR_UNSUPPORTED)) {
        full_ = true;
      } else {
        retry_at_ = GetTickCount64() + 1000;
      }
      return nullptr;
    }
    next.format = format;
    next.writable_motion = writable_motion;
    next.generation = ++generation_;
    // Only the slot just acquired can be replaced. Imports still in flight
    // for other slots retain their own allocation and handle.
    plane = std::move(next);
    return &plane;
  }

 public:
  struct External {
    HANDLE texture_handle = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t generation = 0;
    ID3D12Resource* image = nullptr;
  };

  bool FullPrecision() const noexcept { return full_; }

  External Get12(const Channel& channel, ID3D12Device* device, uint32_t slot, bool full_precision) noexcept {
    return Get12(channel, device, slot, full_precision || full_ ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16_FLOAT);
  }

  External Get12(const Channel& channel, ID3D12Device* device, uint32_t slot, DXGI_FORMAT format,
                 bool writable_motion = false) noexcept {
    if (auto* plane = Prepare(channel, slot, format, nullptr, device, writable_motion)) {
      return {.texture_handle = plane->texture_handle.get(), .format = format, .generation = plane->generation, .image = plane->texture12.Get()};
    }
    return {};
  }

  MotionCandidate Candidate12(uint32_t slot, uint64_t key, uint64_t reference, uint32_t width, uint32_t height) const noexcept {
    if (slot >= SLOT_COUNT) return {};
    const auto& plane = planes_[slot];
    if (!plane.recipient || !MotionFormat(plane.format)) return {};
    return {plane.recipient, key, reference, width, height, plane.format};
  }

  uint64_t Hudless12(uint32_t slot) const noexcept {
    return slot < SLOT_COUNT && planes_[slot].texture12 ? planes_[slot].recipient : 0;
  }

  // The D3D9Ex and GL relays expose a typed plane. A D3D10 device can
  // expose the original typeless allocation and a typed shader view.
  MotionCandidate CopyMotion11(const Channel& channel, uint32_t slot, ID3D11Device* device,
                               ID3D11DeviceContext* immediate, ID3D11Texture2D* texture,
                               const legacy::Image& image, uint64_t reference,
                               ScenePlaneExports& half, const auto& convert) noexcept {
    if (!texture || !MotionFormat(image.format)) return {};
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    const auto& route = channel.session->route;
    if (desc.SampleDesc.Count != 1 || image.subresource >= desc.MipLevels * desc.ArraySize
        || !image.width || !image.height || image.width > route.width || image.height > route.height) return {};
    const UINT mip = image.subresource % desc.MipLevels;
    const UINT width = (std::max)(1u, desc.Width >> mip), height = (std::max)(1u, desc.Height >> mip);
    if (image.x >= width || image.y >= height || image.width > width - image.x || image.height > height - image.y) return {};
    if (desc.Format != image.format) {
      const auto storage = image.format == DXGI_FORMAT_R32G32_FLOAT ? DXGI_FORMAT_R32G32_TYPELESS
          : (image.format == DXGI_FORMAT_R16G16B16A16_SNORM || image.format == DXGI_FORMAT_R16G16B16A16_UNORM)
          ? DXGI_FORMAT_R16G16B16A16_TYPELESS : DXGI_FORMAT_R16G16_TYPELESS;
      if (desc.Format != storage) return {};
    }
    auto* plane = compact_motion_ ? nullptr : Prepare(channel, slot, image.format, device, nullptr);
    if (compact_motion_) {
      plane = half.Prepare(channel, slot, DXGI_FORMAT_R16G16_FLOAT, device, nullptr);
      if (!plane || !convert(plane->texture11.Get())) return {};
    } else {
      if (!plane) return {};
      const D3D11_BOX region{image.x, image.y, 0, image.x + image.width, image.y + image.height, 1};
      immediate->CopySubresourceRegion(plane->texture11.Get(), 0, 0, 0, 0, texture, image.subresource, &region);
    }
    return {plane->recipient, image.key, reference, image.width, image.height, plane->format};
  }

  DepthFrame Frame12(uint32_t slot, uint64_t source_generation, bool reversed,
                     const SceneProjection& camera = {}) const noexcept {
    DepthFrame result{.reversed = static_cast<uint8_t>(reversed), .camera = camera};
    if (slot < SLOT_COUNT && source_generation) {
      const auto& plane = planes_[slot];
      if (plane.texture12 && plane.recipient) {
        result.texture = plane.recipient;
        result.resource_generation = source_generation;
        result.format = plane.format;
      }
    }
    return result;
  }

  DepthFrame Copy11(const Channel& channel, uint32_t slot, ID3D11Device* device, ID3D11DeviceContext* immediate,
                    ID3D11Texture2D* texture, DXGI_FORMAT format, uint64_t source_generation, bool reversed) noexcept {
    if (!source_generation) return {};
    const auto recipient = CopyPlane11(channel, slot, device, immediate, texture, format, false);
    if (!recipient) return {};
    return {.texture = recipient, .resource_generation = source_generation, .format = format,
            .reversed = static_cast<uint8_t>(reversed)};
  }

  uint64_t CopyHudless11(const Channel& channel, uint32_t slot, ID3D11Device* device,
                         ID3D11DeviceContext* immediate, ID3D11Texture2D* texture, ID3D11Texture2D* srgb = nullptr) noexcept {
    if (!channel.session->RequestedHudless()) return 0;
    return CopyPlane11(channel, slot, device, immediate, texture, channel.session->route.format, true, srgb);
  }

 private:
  uint64_t CopyPlane11(const Channel& channel, uint32_t slot, ID3D11Device* device, ID3D11DeviceContext* immediate,
                       ID3D11Texture2D* texture, DXGI_FORMAT format, bool color, ID3D11Texture2D* srgb = nullptr) noexcept {
    if (!texture) return 0;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    Microsoft::WRL::ComPtr<ID3D11Device> parent;
    texture->GetDevice(&parent);
    const auto& route = channel.session->route;
    if (parent.Get() != device || desc.Width != route.width || desc.Height != route.height
        || (color ? ShareFormat(desc.Format) : desc.Format) != format || desc.ArraySize != 1
        || desc.MipLevels != 1 || (!color && (desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality))) return 0;
    auto* plane = Prepare(channel, slot, format, device, nullptr);
    if (!plane) return 0;
    if (desc.SampleDesc.Count == 1) {
      immediate->CopyResource(plane->texture11.Get(), texture);
    } else if (srgb) {
      // Reuse the main picture's typed sRGB intermediate after its copy.
      immediate->ResolveSubresource(srgb, 0, texture, 0, desc.Format);
      immediate->CopyResource(plane->texture11.Get(), srgb);
    } else {
      immediate->ResolveSubresource(plane->texture11.Get(), 0, texture, 0, format);
    }
    return plane->recipient;
  }
};

}  // namespace renodx::addons::dlss5::bridge
