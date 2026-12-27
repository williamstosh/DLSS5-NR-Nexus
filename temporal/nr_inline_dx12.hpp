/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <utility>

#include "../scene_feed.hpp"

namespace renodx::addons::dlss5::scene_feed {

// Private to a single NR workset. Descriptors are written once. Even a
// borrowed compute list can initialise these fields without reading the
// game surfaces or changing the game's SR parameter block.
struct FixedNrGuidesDx12 {
  Microsoft::WRL::ComPtr<ID3D12Resource> motion, depth;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> cpu, gpu;
  uint32_t increment = 0;

  static bool Needed(const NrInputs& inputs) {
    return inputs.motion == Source::NEUTRAL || inputs.depth == Source::NEUTRAL || inputs.depth == Source::PLANE;
  }

  bool Ensure(ID3D12Device* device, uint32_t width, uint32_t height, const NrInputs& inputs) {
    D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 2};
    if (!cpu && FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&cpu)))) return false;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!gpu && FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&gpu)))) return false;
    increment = device->GetDescriptorHandleIncrementSize(heap.Type);
    const auto prepare = [&](auto& texture, DXGI_FORMAT format, uint32_t slot) {
      if (texture) return true;
      const D3D12_HEAP_PROPERTIES memory{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width,
          .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
          .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      if (FAILED(device->CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &desc,
              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&texture)))) return false;
      for (auto* descriptors : {cpu.Get(), gpu.Get()}) {
        auto handle = descriptors->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += slot * increment;
        device->CreateUnorderedAccessView(texture.Get(), nullptr, nullptr, handle);
      }
      return true;
    };
    return (inputs.motion != Source::NEUTRAL || prepare(motion, DXGI_FORMAT_R16G16_FLOAT, 0))
        && ((inputs.depth != Source::NEUTRAL && inputs.depth != Source::PLANE) || prepare(depth, DXGI_FORMAT_R32_FLOAT, 1));
  }

  // Record on the actual reader. A previous list may have been discarded
  // without execution, or submitted out of order on a different queue.
  void Record(ID3D12GraphicsCommandList* list, const NrInputs& inputs) const {
    ID3D12DescriptorHeap* heaps[] = {gpu.Get()};
    list->SetDescriptorHeaps(1, heaps);
    const auto clear = [&](ID3D12Resource* texture, uint32_t slot, float value) {
      auto src = cpu->GetCPUDescriptorHandleForHeapStart();
      auto dst = gpu->GetGPUDescriptorHandleForHeapStart();
      src.ptr += slot * increment;
      dst.ptr += slot * increment;
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = texture, .Subresource = 0,
              .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
              .StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS}};
      list->ResourceBarrier(1, &barrier);
      const float fill[] = {value, 0.f, 0.f, 0.f};
      list->ClearUnorderedAccessViewFloat(dst, src, texture, fill, 0, nullptr);
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
      list->ResourceBarrier(1, &barrier);
    };
    if (inputs.motion == Source::NEUTRAL) clear(motion.Get(), 0, 0.f);
    if (inputs.depth == Source::NEUTRAL || inputs.depth == Source::PLANE) {
      clear(depth.Get(), 1, inputs.depth == Source::PLANE ? .5f : 0.f);
    }
  }
};

}  // namespace renodx::addons::dlss5::scene_feed
