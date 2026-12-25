/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>

#include "../third_party/temporal/Frayxel/frayxel.h"
#include "xefg_streamline_provider.hpp"

namespace renodx::addons::dlss5::temporal_backend::frayxel {
using Microsoft::WRL::ComPtr;

inline void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
  if (before == after) return;
  D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  list->ResourceBarrier(1, &barrier);
}

struct BgraSlot {
  ComPtr<ID3D12DescriptorHeap> descriptors;
  std::array<ComPtr<ID3D12Resource>, FX_MAX_OUTPUTS> packed;
  void Detach() noexcept {
    descriptors.Detach();
    for (auto& item : packed) item.Detach();
  }
};

class BgraPacker {
 public:
  void Detach() noexcept {
    pipeline_.Detach();
    root_.Detach();
  }
  standalone_xefg::streamline::PhaseOutput Pack(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                                                BgraSlot& slot, uint32_t index, ID3D12Resource* image,
                                                ID3D12Resource* layer = nullptr, DXGI_FORMAT layer_format = DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                D3D12_RESOURCE_STATES layer_state = D3D12_RESOURCE_STATE_COMMON,
                                                bool premultiplied = true) noexcept {
    if (!image || index >= slot.packed.size() || (!pipeline_ && !Initialize(device))) return {};
    const auto desc = image->GetDesc();
    const UINT w = static_cast<UINT>(desc.Width), h = desc.Height;
    const UINT pitch = (w * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    auto& packed = slot.packed[index];
    if (!packed || packed->GetDesc().Width < uint64_t(pitch) * h) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
      const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = uint64_t(pitch) * h, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                 nullptr, IID_PPV_ARGS(&packed)))) return {};
    }
    if (!slot.descriptors) {
      const D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2 * FX_MAX_OUTPUTS, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&slot.descriptors)))) return {};
    }
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = slot.descriptors->GetCPUDescriptorHandleForHeapStart();
    auto gpu = slot.descriptors->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += 2 * index * stride;
    gpu.ptr += 2 * index * stride;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{.Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                              .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                              .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                              .Texture2D = {.MipLevels = 1}};
    device->CreateShaderResourceView(image, &srv, cpu);
    cpu.ptr += stride;
    srv.Format = layer_format;
    device->CreateShaderResourceView(layer, &srv, cpu);
    if (layer) {
      Barrier(list, layer, layer_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    Barrier(list, image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12DescriptorHeap* heaps[]{slot.descriptors.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetPipelineState(pipeline_.Get());
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(0, gpu);
    list->SetComputeRootUnorderedAccessView(1, packed->GetGPUVirtualAddress());
    const uint32_t parameters[]{w, h, pitch, layer ? 1u : 0u, premultiplied ? 1u : 0u};
    list->SetComputeRoot32BitConstants(2, 5, parameters, 0);
    list->Dispatch((w + 15) / 16, (h + 15) / 16, 1);
    if (layer) {
      Barrier(list, layer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, layer_state);
    }
    Barrier(list, image, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // The caller's UAV->COPY_SOURCE transition orders the buffer write.
    return {.image = packed.Get(), .state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .footprint = D3D12_PLACED_SUBRESOURCE_FOOTPRINT{0, {DXGI_FORMAT_B8G8R8A8_UNORM, w, h, 1, pitch}}};
  }

 private:
  bool Initialize(ID3D12Device* device) noexcept {
    static constexpr char shader[] = R"(
Texture2D<float4> src: register(t0);
Texture2D<float4> ui: register(t1);
RWByteAddressBuffer dst: register(u0);
cbuffer Params:register(b0){uint width; uint height; uint pitch; uint has_ui; uint premultiplied;}
[numthreads(16,16,1)] void main(uint3 id:SV_DispatchThreadID) {
  if (id.x>=width || id.y>=height) return;
  float4 base=src.Load(int3(id.xy,0));
  if(has_ui) {
    float4 layer=ui.Load(int3(id.xy,0));
    float alpha=saturate(layer.a);
    base.rgb=base.rgb*(1-alpha)+layer.rgb*(premultiplied?1:alpha);
  }
  uint4 c=(uint4)round(saturate(base)*255.0);
  dst.Store(id.y*pitch+id.x*4,c.b|(c.g<<8)|(c.r<<16)|(c.a<<24));
})";
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].Constants = {0, 0, 5};
    const D3D12_ROOT_SIGNATURE_DESC desc{3, params};
    ComPtr<ID3DBlob> signature, code;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr))
        || FAILED(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&root_)))
        || FAILED(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0",
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pso{.pRootSignature = root_.Get(), .CS = {code->GetBufferPointer(), code->GetBufferSize()}};
    return SUCCEEDED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline_)));
  }
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12PipelineState> pipeline_;
};
}  // namespace renodx::addons::dlss5::temporal_backend::frayxel
