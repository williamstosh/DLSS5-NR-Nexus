/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdio>

#include "source_frame.hpp"

namespace nr::test::source {

// Ordinary game-side postprocess target and a single alpha-blended status bar.
// No add-on headers or callbacks. The final copy still feeds the real swap chain.
class Dx12SceneHud {
  Microsoft::WRL::ComPtr<ID3D12Resource> scene_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_;

 public:
  Dx12SceneHud(ID3D12Device* device, ID3D12RootSignature* root, D3D12_RESOURCE_DESC shape) {
    shape.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    CheckHr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&scene_)), "HUD scene");
    const D3D12_DESCRIPTOR_HEAP_DESC views{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    CheckHr(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&rtv_)), "HUD RTV");
    device->CreateRenderTargetView(scene_.Get(), nullptr, rtv_->GetCPUDescriptorHandleForHeapStart());
    static constexpr char CODE[] = R"(
      struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };
      V VS(uint vertex : SV_VertexID) {
        const float2 corners[6] = {
          float2(0,0),float2(1,0),float2(0,1),float2(0,1),float2(1,0),float2(1,1)
        };
        V o;
        o.uv = corners[vertex];
        o.p = float4(float2(0.375, 0.875) + o.uv * float2(0.50, -0.1875), 0.5, 1);
        return o;
      }
      float4 PS(V i) : SV_Target {
        if (any(abs(i.uv - 0.5) > float2(0.49, 0.46))) return float4(1,1,1,0.9);
        if (i.uv.x > 0.05 && i.uv.x < 0.75 && abs(i.uv.y - 0.5) < 0.28) return float4(1,0.75,0,1);
        return float4(0.025,0.05,0.10,0.8);
      }
    )";
    const auto compile = [&](const char* entry, const char* target) {
      Microsoft::WRL::ComPtr<ID3DBlob> shader, errors;
      const auto hr = D3DCompile(CODE, sizeof(CODE) - 1, "status_bar", nullptr, nullptr, entry, target,
                                 D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
      if (FAILED(hr) && errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
      CheckHr(hr, entry);
      return shader;
    };
    const auto vs = compile("VS", "vs_5_0");
    const auto ps = compile("PS", "ps_5_0");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root;
    pso.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pso.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    pso.SampleMask = UINT_MAX;
    pso.BlendState.RenderTarget[0] = {TRUE, FALSE, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA,
        D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD,
        D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = shape.Format;
    pso.SampleDesc.Count = 1;
    CheckHr(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline_)), "HUD PSO");
  }

  void Composite(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root, ID3D12Resource* source,
                 ID3D12Resource* back, Size size, const auto& move) {
    constexpr auto dest = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto rt = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto copy = D3D12_RESOURCE_STATE_COPY_SOURCE;
    auto* scene = scene_.Get();
    list->CopyResource(scene, source);
    move(scene, dest, rt);
    const auto view = rtv_->GetCPUDescriptorHandleForHeapStart();
    const D3D12_VIEWPORT viewport{0, 0, float(size.width), float(size.height), 0, 1};
    const D3D12_RECT rect{0, 0, LONG(size.width), LONG(size.height)};
    list->OMSetRenderTargets(1, &view, FALSE, nullptr);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &rect);
    list->SetGraphicsRootSignature(root);
    list->SetPipelineState(pipeline_.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(6, 1, 0, 0);
    list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    move(scene, rt, copy);
    list->CopyResource(back, scene);
    move(scene, copy, dest);
  }
};

}  // namespace nr::test::source
