/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::fsr_prepare {

inline bool MatchesRaster(ID3D12Resource* texture, uint32_t width, uint32_t height) {
  if (texture == nullptr || width == 0 || height == 0) return false;
  const auto desc = texture->GetDesc();
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == width && desc.Height == height
      && desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1 && (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;
}

inline std::array<float, 2> JitterPixels(const std::optional<std::array<float, 2>>& raster_jitter_uv,
                                         uint32_t width, uint32_t height) noexcept {
  if (!raster_jitter_uv) return {};
  const float x = (*raster_jitter_uv)[0] * static_cast<float>(width);
  const float y = (*raster_jitter_uv)[1] * static_cast<float>(height);
  if (!std::isfinite(x) || !std::isfinite(y)) return {};
  return {x, y};
}

struct Plane {
  // The FSR device-depth mapping sends the shared half-depth plane to 0.5 in either direction.
  static constexpr float DEVICE_DEPTH = 0.5f;
  Microsoft::WRL::ComPtr<ID3D12Resource> texture;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv;

  bool Ensure(ID3D12Device* device, const D3D12_RESOURCE_DESC& motion) {
    if (texture != nullptr) {
      const auto desc = texture->GetDesc();
      if (desc.Width == motion.Width && desc.Height == motion.Height) return true;
    }
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = motion.Width, .Height = motion.Height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = DXGI_FORMAT_R16_FLOAT, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    const D3D12_CLEAR_VALUE clear{.Format = desc.Format, .Color = {DEVICE_DEPTH}};
    Microsoft::WRL::ComPtr<ID3D12Resource> next;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, &clear, IID_PPV_ARGS(&next)))) return false;
    if (rtv == nullptr) {
      const D3D12_DESCRIPTOR_HEAP_DESC descriptors{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
      if (FAILED(device->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&rtv)))) return false;
    }
    device->CreateRenderTargetView(next.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
    texture = std::move(next);
    return true;
  }

  ID3D12Resource* Record(ID3D12GraphicsCommandList* commands) const {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = texture.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET}};
    commands->ResourceBarrier(1, &barrier);
    constexpr float depth[]{DEVICE_DEPTH, 0.f, 0.f, 0.f};
    commands->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(), depth, 0, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
    return texture.Get();
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::fsr_prepare
