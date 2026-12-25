/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdint>

#include "frayxel_bgra.hpp"

namespace renodx::addons::dlss5::temporal_backend::frayxel {

// The true UI layer is premultiplied in the same stored-value blend domain
// as the actual base render target. Compose on the borrowed SL evaluation
// list, so its own completion fence covers both scene and layer reads.
class UiComposer {
 public:
  void Detach() noexcept { pipeline_.Detach(); root_.Detach(); }

  bool Compose(ID3D12Device* device, ID3D12GraphicsCommandList* list,
               ComPtr<ID3D12DescriptorHeap>& heap, uint32_t index,
               ID3D12Resource* image, ID3D12Resource* layer, DXGI_FORMAT layer_format,
               D3D12_RESOURCE_STATES layer_state, bool premultiplied,
               ID3D12Resource* output, DXGI_FORMAT output_format) noexcept {
    if (!image || !layer || !output || image == output || index >= FX_MAX_OUTPUTS) return false;
    const auto desc = image->GetDesc();
    const auto target = output->GetDesc();
    const auto gui = layer->GetDesc();
    if (desc.Width != target.Width || desc.Height != target.Height || gui.Width != desc.Width || gui.Height != desc.Height
        || !(target.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) return false;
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
    const uint32_t parameters[]{static_cast<uint32_t>(desc.Width), desc.Height, premultiplied ? 1u : 0u};
    list->SetComputeRoot32BitConstants(1, 3, parameters, 0);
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
    static constexpr char shader[] = R"(
Texture2D<float4> scene:register(t0);
Texture2D<float4> ui:register(t1);
RWTexture2D<float4> output:register(u0);
cbuffer Params:register(b0){uint width;uint height;uint premultiplied;}
[numthreads(16,16,1)] void main(uint3 id:SV_DispatchThreadID) {
  if(id.x>=width||id.y>=height)return;
  float4 base=scene.Load(int3(id.xy,0));
  float4 layer=ui.Load(int3(id.xy,0));
  float alpha=saturate(layer.a);
  output[id.xy]=float4(base.rgb*(1-alpha)+layer.rgb*(premultiplied?1:alpha),base.a);
})";
    D3D12_DESCRIPTOR_RANGE ranges[]{{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0},
                                   {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2}};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {2, ranges};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 3};
    const D3D12_ROOT_SIGNATURE_DESC desc{2, params};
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
