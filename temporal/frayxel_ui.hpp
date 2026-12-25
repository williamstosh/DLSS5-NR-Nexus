/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <embed/frayxel_gui_compose.h>
#include <wrl/client.h>

#include <cstdint>

#include "frayxel_bgra.hpp"

namespace renodx::addons::dlss5::temporal_backend::frayxel {

// The original layer keeps its stored-value blend contract. A transformed
// layer uses the same absolute-light compositor as the visible base frame.
// The SL evaluation list covers both reads with its own completion fence.
class UiComposer {
 public:
  void Detach() noexcept { pipeline_.Detach(); root_.Detach(); }

  bool Compose(ID3D12Device* device, ID3D12GraphicsCommandList* list,
               ComPtr<ID3D12DescriptorHeap>& heap, uint32_t index,
               ID3D12Resource* image, ID3D12Resource* layer, DXGI_FORMAT layer_format,
               D3D12_RESOURCE_STATES layer_state, bool premultiplied, uint32_t target_encoding,
               ID3D12Resource* output, DXGI_FORMAT output_format) noexcept {
    if (!image || !layer || !output || image == output || index >= FX_MAX_OUTPUTS) return false;
    const auto desc = image->GetDesc();
    const auto target = output->GetDesc();
    const auto gui = layer->GetDesc();
    if (desc.Width != target.Width || desc.Height != target.Height || gui.Width != desc.Width || gui.Height != desc.Height
        || !(target.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) return false;
    if ((target_encoding == 1 && output_format != DXGI_FORMAT_R10G10B10A2_UNORM)
        || (target_encoding == 2 && output_format != DXGI_FORMAT_R16G16B16A16_FLOAT)) return false;
    if (!pipeline_ && !Initialize(device)) return false;
    if (!heap) {
      const D3D12_DESCRIPTOR_HEAP_DESC info{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3 * FX_MAX_OUTPUTS,
                                            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      if (FAILED(device->CreateDescriptorHeap(&info, IID_PPV_ARGS(&heap)))) return false;
    }
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += 3 * index * stride;
    gpu.ptr += 3 * index * stride;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{.Format = desc.Format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
    device->CreateShaderResourceView(image, &srv, cpu);
    srv.Format = layer_format;
    cpu.ptr += stride;
    device->CreateShaderResourceView(layer, &srv, cpu);
    cpu.ptr += stride;
    const D3D12_UNORDERED_ACCESS_VIEW_DESC uav{.Format = output_format, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    device->CreateUnorderedAccessView(output, nullptr, &uav, cpu);
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Barrier(list, image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, read);
    Barrier(list, layer, layer_state, read);
    ID3D12DescriptorHeap* heaps[]{heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetPipelineState(pipeline_.Get());
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(0, gpu);
    const uint32_t parameters[]{static_cast<uint32_t>(desc.Width), desc.Height, premultiplied ? 1u : 0u, target_encoding};
    list->SetComputeRoot32BitConstants(1, 4, parameters, 0);
    list->Dispatch((parameters[0] + 15) / 16, (parameters[1] + 15) / 16, 1);
    // A direct phase returns the very SL output UAV; unlike the copy path,
    // there is no later COPY_DEST transition to order its writes.
    D3D12_RESOURCE_BARRIER written{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
    written.UAV.pResource = output;
    list->ResourceBarrier(1, &written);
    Barrier(list, layer, read, layer_state);
    Barrier(list, image, read, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return true;
  }

 private:
  bool Initialize(ID3D12Device* device) noexcept {
    D3D12_DESCRIPTOR_RANGE ranges[]{{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0},
                                   {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2}};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {2, ranges};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 4};
    const D3D12_ROOT_SIGNATURE_DESC desc{2, params};
    ComPtr<ID3DBlob> signature;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr))
        || FAILED(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&root_)))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pso{.pRootSignature = root_.Get(), .CS = {__frayxel_gui_compose.data(), __frayxel_gui_compose.size()}};
    return SUCCEEDED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline_)));
  }
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12PipelineState> pipeline_;
};
}  // namespace renodx::addons::dlss5::temporal_backend::frayxel
