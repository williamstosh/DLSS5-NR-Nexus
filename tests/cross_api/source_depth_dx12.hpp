/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <utility>

#include "source_depth.hpp"

namespace nr::test::source {

class Dx12DepthScene : public DepthScene {
 public:
  // The same fenced upload feeds both the copy-only control and this draw.
  // Read the exact encoded source pixels at their original row pitch.
  static Microsoft::WRL::ComPtr<ID3DBlob> CompileColor(Signal signal) {
    static constexpr char SHADER[] = R"(
      ByteAddressBuffer pixels : register(t0);
      cbuffer Layout : register(b1) { uint pitch; }
      float4 main(float4 position : SV_Position) : SV_Target {
        uint x = uint(position.x);
        uint row = uint(position.y) * pitch;
        #if HALF_FLOAT
        uint2 p = pixels.Load2(row + x * 8);
        return f16tof32(uint4(p.x, p.x >> 16, p.y, p.y >> 16) & 65535u);
        #elif BGRA8
        uint p = pixels.Load(row + x * 4);
        return float4(uint4(p >> 16, p >> 8, p, p >> 24) & 255u) / 255.0;
        #else
        uint p = pixels.Load(row + x * 4);
        return float4(uint3(p, p >> 10, p >> 20) & 1023u, p >> 30) / float4(1023, 1023, 1023, 3);
        #endif
      }
    )";
    const D3D_SHADER_MACRO format[] = {{"HALF_FLOAT", signal == Signal::SCRGB ? "1" : "0"},
                                       {"BGRA8", signal == Signal::SDR8 ? "1" : "0"}, {nullptr, nullptr}};
    Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
    const auto hr = D3DCompile(SHADER, sizeof(SHADER) - 1, "depth_color", format, nullptr, "main", "ps_5_0",
                               D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
    if (FAILED(hr) && errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
    CheckHr(hr, "Compile DX12 depth color");
    return code;
  }

  void Resize(ID3D12Device* device, Size size, Signal signal, const DepthSchedule& schedule) {
    if (!pipeline_) Initialize(device, signal, schedule);
    depth_.Reset();
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = size.width, .Height = size.height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = DXGI_FORMAT_R24G8_TYPELESS, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
    CheckHr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                             IID_PPV_ARGS(&depth_)), "CreateCommittedResource(DX12 depth)");
    const D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = DXGI_FORMAT_D24_UNORM_S8_UINT,
                                              .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device->CreateDepthStencilView(depth_.Get(), &view, dsv_->GetCPUDescriptorHandleForHeapStart());
    ++generation;
  }

  void Draw(ID3D12Device* device, ID3D12GraphicsCommandList* commands, ID3D12Resource* target,
            ID3D12Resource* upload, UINT pitch, Size size, Pattern::Box box, const DepthSchedule& schedule) {
    const bool reversed = schedule.reversed;
    const auto rtv = rtv_->GetCPUDescriptorHandleForHeapStart();
    const auto dsv = dsv_->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target, nullptr, rtv);
    const D3D12_VIEWPORT viewport{0.f, 0.f, static_cast<float>(size.width), static_cast<float>(size.height), 0.f, 1.f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(size.width), static_cast<LONG>(size.height)};
    const auto bounds = Bounds(size, box, schedule.camera);
    commands->SetPipelineState(pipeline_.Get());
    commands->SetGraphicsRootSignature(signature_.Get());
    commands->SetGraphicsRoot32BitConstants(0, 4, bounds.data(), 0);
    commands->SetGraphicsRoot32BitConstant(1, pitch, 0);
    commands->SetGraphicsRootShaderResourceView(2, upload->GetGPUVirtualAddress());
    if (schedule.camera) {
      const auto camera = Matrices(size, box, reversed);
      commands->SetGraphicsRoot32BitConstants(3, 16, camera.view.data(), 0);
      commands->SetGraphicsRoot32BitConstants(3, 16, camera.projection.data(), 16);
      ++camera_frames;
    }
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    barrier.Transition = {depth_.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE};
    commands->ResourceBarrier(1, &barrier);
    commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    commands->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
                                    reversed ? 0.f : 1.f, 0, 0, nullptr);
    commands->DrawInstanced(4, 2, 0, 0);
    // The post-process consumer reads the completed scene on this DIRECT queue.
    commands->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
  }

 private:
  void Initialize(ID3D12Device* device, Signal signal, const DepthSchedule& schedule) {
    const bool reversed = schedule.reversed;
    const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    const D3D12_DESCRIPTOR_HEAP_DESC dsv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
    CheckHr(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&rtv_)), "CreateDescriptorHeap(DX12 color)");
    CheckHr(device->CreateDescriptorHeap(&dsv, IID_PPV_ARGS(&dsv_)), "CreateDescriptorHeap(DX12 depth)");
    const D3D12_ROOT_PARAMETER parameters[] = {
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {0, 0, 4},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {1, 0, 1},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV, .Descriptor = {0, 0},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {1, 0, 32},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX}};
    const D3D12_ROOT_SIGNATURE_DESC layout{.NumParameters = schedule.camera ? 4u : 3u, .pParameters = parameters};
    Microsoft::WRL::ComPtr<ID3DBlob> serialized;
    CheckHr(D3D12SerializeRootSignature(&layout, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr),
            "SerializeRootSignature(DX12 depth)");
    CheckHr(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                        IID_PPV_ARGS(&signature_)), "CreateRootSignature(DX12 depth)");
    const auto vs = Compile(false, reversed, schedule.camera, "vs_5_0");
    const auto ps = CompileColor(signal);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = signature_.Get();
    pso.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pso.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    pso.SampleMask = UINT_MAX;
    pso.BlendState.RenderTarget[0] = {FALSE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
        D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.DepthStencilState.DepthEnable = TRUE;
    pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    pso.DepthStencilState.DepthFunc = reversed ? D3D12_COMPARISON_FUNC_GREATER : D3D12_COMPARISON_FUNC_LESS;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = BufferFormat(signal);
    pso.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
    pso.SampleDesc.Count = 1;
    CheckHr(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline_)), "CreateGraphicsPipelineState(DX12 depth)");
  }

  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_, dsv_;
  Microsoft::WRL::ComPtr<ID3D12Resource> depth_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> signature_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_;
};

}  // namespace nr::test::source
