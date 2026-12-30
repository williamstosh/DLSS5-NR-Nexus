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
  static Microsoft::WRL::ComPtr<ID3DBlob> CompileColor(Signal signal, bool fields = false) {
    static constexpr char FIELDS[] =
#include "scene_fields_hlsl.inc"
        ;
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
    const D3D_SHADER_MACRO mrt[] = {{"SOURCE_DX12", "1"}, {nullptr, nullptr}};
    const auto hr = D3DCompile(fields ? FIELDS : SHADER, (fields ? sizeof(FIELDS) : sizeof(SHADER)) - 1,
                               "depth_color", fields ? mrt : format, nullptr, "main", "ps_5_0",
                               D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
    if (FAILED(hr) && errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
    CheckHr(hr, "Compile DX12 depth color");
    return code;
  }

  void Resize(ID3D12Device* device, Size size, Signal signal, const DepthSchedule& schedule, bool fields) {
    if (!signature_) Initialize(device, signal, schedule, fields);
    depth_.Reset();
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = size.width, .Height = size.height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = DXGI_FORMAT_R24G8_TYPELESS, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
    if (fields) {
      auto vectors = desc;
      vectors.Format = schedule.MotionFormat();
      vectors.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      motion_.Reset();
      CheckHr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &vectors,
                                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                               IID_PPV_ARGS(&motion_)), "CreateCommittedResource(DX12 motion)");
      motion_format = motion_->GetDesc().Format;
      Check(motion_format == vectors.Format, "unexpected DX12 motion target format");
      motion_rtv_ = rtv_->GetCPUDescriptorHandleForHeapStart();
      motion_rtv_.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
      device->CreateRenderTargetView(motion_.Get(), nullptr, motion_rtv_);
    }
    if (!schedule.enabled) return;
    CheckHr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                             IID_PPV_ARGS(&depth_)), "CreateCommittedResource(DX12 depth)");
    const D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = DXGI_FORMAT_D24_UNORM_S8_UINT,
                                              .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device->CreateDepthStencilView(depth_.Get(), &view, dsv_->GetCPUDescriptorHandleForHeapStart());
    ++generation;
  }

  void Draw(ID3D12Device* device, ID3D12GraphicsCommandList* commands, ID3D12Resource* target,
            ID3D12Resource* upload, UINT pitch, Size size, Pattern::Box box, const DepthSchedule& schedule,
            bool draw_depth, uint32_t pan, bool consecutive) {
    const bool reversed = schedule.reversed;
    const D3D12_CPU_DESCRIPTOR_HANDLE views[]{rtv_->GetCPUDescriptorHandleForHeapStart(), motion_rtv_};
    const auto dsv = draw_depth ? dsv_->GetCPUDescriptorHandleForHeapStart() : D3D12_CPU_DESCRIPTOR_HANDLE{};
    device->CreateRenderTargetView(target, nullptr, views[0]);
    const D3D12_VIEWPORT viewport{0.f, 0.f, static_cast<float>(size.width), static_cast<float>(size.height), 0.f, 1.f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(size.width), static_cast<LONG>(size.height)};
    const auto bounds = Bounds(size, box, schedule.camera);
    commands->SetPipelineState(draw_depth ? pipeline_.Get() : color_motion_.Get());
    commands->SetGraphicsRootSignature(signature_.Get());
    commands->SetGraphicsRoot32BitConstants(0, 4, bounds.data(), 0);
    if (motion_) {
      const auto previous = Pattern::Foreground(size, pan ? pan - 1 : 0);
      const uint32_t args[]{size.width, size.height, pan, box.left, previous.left, (pan && consecutive) ? 1u : 0u,
                            pitch, reversed ? 1u : 0u};
      commands->SetGraphicsRoot32BitConstants(1, 8, args, 0);
    } else {
      commands->SetGraphicsRoot32BitConstant(1, pitch, 0);
    }
    commands->SetGraphicsRootShaderResourceView(2, upload->GetGPUVirtualAddress());
    if (schedule.camera) {
      const auto camera = Matrices(size, box, reversed);
      commands->SetGraphicsRoot32BitConstants(3, 16, camera.view.data(), 0);
      commands->SetGraphicsRoot32BitConstants(3, 16, camera.projection.data(), 16);
      ++camera_frames;
    }
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    D3D12_RESOURCE_BARRIER barriers[2]{};
    UINT count = 0;
    const auto write = [&](ID3D12Resource* image, D3D12_RESOURCE_STATES state) {
      auto& barrier = barriers[count++];
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Transition = {image, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, state};
    };
    if (draw_depth) write(depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    if (motion_) write(motion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    commands->ResourceBarrier(count, barriers);
    commands->OMSetRenderTargets(motion_ ? 2u : 1u, views, FALSE, draw_depth ? &dsv : nullptr);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    if (draw_depth) {
      commands->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
                                      reversed ? 0.f : 1.f, 0, 0, nullptr);
    }
    commands->DrawInstanced(4, 2, 0, 0);
    // The post-process consumer reads the completed scene on this DIRECT queue.
    commands->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    for (UINT i = 0; i < count; ++i) {
      std::swap(barriers[i].Transition.StateBefore, barriers[i].Transition.StateAfter);
    }
    commands->ResourceBarrier(count, barriers);
  }

 private:
  void Initialize(ID3D12Device* device, Signal signal, const DepthSchedule& schedule, bool fields) {
    const bool reversed = schedule.reversed;
    const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = fields ? 2u : 1u};
    const D3D12_DESCRIPTOR_HEAP_DESC dsv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
    CheckHr(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&rtv_)), "CreateDescriptorHeap(DX12 color)");
    if (schedule.enabled) {
      CheckHr(device->CreateDescriptorHeap(&dsv, IID_PPV_ARGS(&dsv_)), "CreateDescriptorHeap(DX12 depth)");
    }
    const D3D12_ROOT_PARAMETER parameters[] = {
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {0, 0, 4},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {1, 0, fields ? 8u : 1u},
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
    const auto vs = Compile(false, reversed, schedule.camera, "vs_5_0", false, fields);
    const auto ps = CompileColor(signal, fields);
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
    pso.NumRenderTargets = fields ? 2u : 1u;
    pso.RTVFormats[0] = BufferFormat(signal);
    if (fields) pso.RTVFormats[1] = schedule.MotionFormat();
    pso.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
    pso.SampleDesc.Count = 1;
    if (schedule.enabled) {
      CheckHr(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline_)), "CreateGraphicsPipelineState(DX12 depth)");
    }
    if (fields && (!schedule.enabled || schedule.gap_frames)) {
      pso.DepthStencilState.DepthEnable = FALSE;
      pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
      pso.DSVFormat = DXGI_FORMAT_UNKNOWN;
      CheckHr(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&color_motion_)), "DX12 motion without DSV");
    }
  }

  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_, dsv_;
  D3D12_CPU_DESCRIPTOR_HANDLE motion_rtv_{};
  Microsoft::WRL::ComPtr<ID3D12Resource> depth_, motion_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> signature_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_, color_motion_;
};

}  // namespace nr::test::source
