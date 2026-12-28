/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <memory>
#include <utility>

#include <embed/bridge_depth.h>
#include <embed/bridge_sr_depth.h>

#include "../temporal_backend_api.hpp"
#include "depth_normalized_exports.hpp"

namespace renodx::addons::dlss5::bridge {

// The capture borrows a readable DSV plane on the same Direct queue.
// Reuse the DX11 Z converters. Only the exported plane changes state.
class DepthSend12 {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  struct Slot {
    ComPtr<ID3D12DescriptorHeap> views;
    ComPtr<ID3D12Resource> source;
    ComPtr<ID3D12Resource> target;
  };
  std::array<Slot, SLOT_COUNT> slots_;
  ComPtr<ID3D12RootSignature> layout_;
  ComPtr<ID3D12PipelineState> reverse_, forward_;

  bool Prepare(ID3D12Device* device, Slot& slot, bool reversed) noexcept {
    if (!layout_) {
      const D3D12_DESCRIPTOR_RANGE ranges[]{
          {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1},
          {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1, .OffsetInDescriptorsFromTableStart = 1}};
      const D3D12_ROOT_PARAMETER table{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                       .DescriptorTable = {2, ranges}};
      const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 1, .pParameters = &table};
      ComPtr<ID3DBlob> blob;
      if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
          || FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                 IID_PPV_ARGS(&layout_)))) return false;
    }
    auto& pipeline = reversed ? reverse_ : forward_;
    if (!pipeline) {
      const auto bytes = reversed ? __bridge_depth : __bridge_sr_depth;
      const D3D12_COMPUTE_PIPELINE_STATE_DESC desc{.pRootSignature = layout_.Get(), .CS = {bytes.data(), bytes.size()}};
      if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)))) return false;
    }
    if (!slot.views) {
      const D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 2,
                                             .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&slot.views)))) return false;
    }
    return true;
  }

 public:
  DepthFrame Record(const Channel& channel, NormalizedDepthExports& planes, ID3D12Device* device,
                    ID3D12GraphicsCommandList* list, uint32_t index, DepthDemand demand,
                    ID3D12Resource* source, uint64_t generation, bool reversed) noexcept {
    auto& slot = slots_[index];
    const auto desc = source->GetDesc();
    const auto format = temporal_backend::dx12::NativeDepthSrvFormat(desc);
    if (format == DXGI_FORMAT_UNKNOWN || !Prepare(device, slot, reversed)) return {};
    const auto dst = planes.Get12(channel, device, index, demand == DepthDemand::FLOAT32);
    if (!dst.image) return {};

    // Acquire waited for this color slot, including its previous shared
    // reader. Retain both allocations through Channel::Drain on exit.
    slot.source = source;
    slot.target = dst.image;
    auto handle = slot.views->GetCPUDescriptorHandleForHeapStart();
    const D3D12_SHADER_RESOURCE_VIEW_DESC srv{.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                              .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                              .Texture2D = {.MipLevels = 1}};
    device->CreateShaderResourceView(source, &srv, handle);
    handle.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device->CreateUnorderedAccessView(dst.image, nullptr, nullptr, handle);
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {dst.image, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS}};
    list->ResourceBarrier(1, &barrier);
    ID3D12DescriptorHeap* heaps[]{slot.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(layout_.Get());
    list->SetPipelineState((reversed ? reverse_ : forward_).Get());
    list->SetComputeRootDescriptorTable(0, slot.views->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch((static_cast<uint32_t>(desc.Width) + 7) / 8, (desc.Height + 7) / 8, 1);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
    return planes.Frame12(index, generation, reversed);
  }

  void Release(uint32_t index) noexcept {
    slots_[index].source.Reset();
    slots_[index].target.Reset();
  }
};

}  // namespace renodx::addons::dlss5::bridge
