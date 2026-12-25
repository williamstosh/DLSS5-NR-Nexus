/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <utility>

#include <embed/hdr_gui_domain.h>
#include <embed/temporal_native_dlaa_vertex.h>
#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::hdr {

// One full-screen draw records actual complete B and independent linear
// UI together, only after the owning HDR algorithm has processed actual C.
// Caller owns all four distinct per-slot resources and their lifetime.
class HostGuiDomainDx12 {
  template<class T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  static constexpr UINT SLOT_COUNT = 2 * (DXGI_MAX_SWAP_CHAIN_BUFFERS + 1);

 public:
  struct Parameters {
    uint32_t source_encoding;
    uint32_t source_sdr_flags;
    float paper_white_nits;
    uint32_t target_encoding;
  };
  static_assert(sizeof(Parameters) == 4 * sizeof(uint32_t));

  HRESULT Prepare(const temporal_backend::VideoFrameDx12& frame,
                  ID3D12Resource* clean_hdr, ID3D12Resource* source_gui,
                  ID3D12Resource* linear_gui, const Parameters& params) noexcept {
    if (!frame.queue || !frame.commands || !frame.output || !clean_hdr || !source_gui || !linear_gui
        || frame.slot >= SLOT_COUNT || params.source_encoding < 1 || params.source_encoding > 3
        || (params.source_sdr_flags != 0 && params.source_sdr_flags != 1
            && params.source_sdr_flags != 2 && params.source_sdr_flags != 4)
        || (params.source_encoding != 3 && params.source_sdr_flags != 0)
        || !(params.paper_white_nits > 0.f && params.paper_white_nits <= 10000.f)) return E_INVALIDARG;
    const auto format = params.target_encoding == 1 ? DXGI_FORMAT_R10G10B10A2_UNORM
        : params.target_encoding == 2 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_UNKNOWN;
    if (format == DXGI_FORMAT_UNKNOWN) return E_INVALIDARG;
    const std::array images{clean_hdr, source_gui, frame.output, linear_gui};
    const auto desc = clean_hdr->GetDesc();
    for (UINT i = 0; i < images.size(); ++i) {
      for (UINT j = 0; j < i; ++j) if (images[i] == images[j]) return E_INVALIDARG;
      const auto d = images[i]->GetDesc();
      if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.Width != desc.Width || d.Height != desc.Height
          || d.DepthOrArraySize != 1 || d.MipLevels != 1 || d.SampleDesc.Count != 1
          || d.Format != (i == 1 || i == 3 ? DXGI_FORMAT_R16G16B16A16_FLOAT : format)
          || (i < 2 && (d.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
          || (i != 1 && !(d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET))) return DXGI_ERROR_UNSUPPORTED;
    }
    if (!device_) {
      if (const auto hr = frame.queue->GetDevice(IID_PPV_ARGS(&device_)); FAILED(hr)) return hr;
      queue_ = frame.queue;
    } else if (queue_ != frame.queue) return E_INVALIDARG;

    if (!root_) {
      const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
      const D3D12_ROOT_PARAMETER root_parameters[]{
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {0, 0, 4}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &range}}};
      const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 2, .pParameters = root_parameters};
      ComPtr<ID3DBlob> code;
      if (const auto hr = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &code, nullptr); FAILED(hr)) return hr;
      if (const auto hr = device_->CreateRootSignature(0, code->GetBufferPointer(), code->GetBufferSize(),
                                                     IID_PPV_ARGS(&root_)); FAILED(hr)) return hr;
    }
    if (!views_) {
      const D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 2 * SLOT_COUNT,
                                          .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      if (const auto hr = device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views_)); FAILED(hr)) return hr;
      view_stride_ = device_->GetDescriptorHandleIncrementSize(heap.Type);
    }
    if (!targets_) {
      const D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 2 * SLOT_COUNT};
      if (const auto hr = device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets_)); FAILED(hr)) return hr;
      target_stride_ = device_->GetDescriptorHandleIncrementSize(heap.Type);
    }
    auto& pipeline = pipelines_[params.target_encoding - 1];
    if (!pipeline) {
      D3D12_GRAPHICS_PIPELINE_STATE_DESC info{
          .pRootSignature = root_.Get(),
          .VS = {__temporal_native_dlaa_vertex.data(), __temporal_native_dlaa_vertex.size()},
          .PS = {__hdr_gui_domain.data(), __hdr_gui_domain.size()},
          .SampleMask = UINT_MAX,
          .RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE, .DepthClipEnable = TRUE},
          .DepthStencilState = {.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO, .DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS},
          .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
          .NumRenderTargets = 2, .RTVFormats = {format, DXGI_FORMAT_R16G16B16A16_FLOAT}, .SampleDesc = {1, 0}};
      info.BlendState.IndependentBlendEnable = TRUE;
      for (UINT i = 0; i < 2; ++i) {
        info.BlendState.RenderTarget[i] = {.SrcBlend = D3D12_BLEND_ONE, .DestBlend = D3D12_BLEND_ZERO,
            .BlendOp = D3D12_BLEND_OP_ADD, .SrcBlendAlpha = D3D12_BLEND_ONE, .DestBlendAlpha = D3D12_BLEND_ZERO,
            .BlendOpAlpha = D3D12_BLEND_OP_ADD, .LogicOp = D3D12_LOGIC_OP_NOOP,
            .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL};
      }
      if (const auto hr = device_->CreateGraphicsPipelineState(&info, IID_PPV_ARGS(&pipeline)); FAILED(hr)) return hr;
    }
    auto cpu = views_->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += 2 * frame.slot * view_stride_;
    device_->CreateShaderResourceView(clean_hdr, nullptr, cpu);
    cpu.ptr += view_stride_;
    device_->CreateShaderResourceView(source_gui, nullptr, cpu);
    auto rtv = targets_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += 2 * frame.slot * target_stride_;
    device_->CreateRenderTargetView(frame.output, nullptr, rtv);
    rtv.ptr += target_stride_;
    device_->CreateRenderTargetView(linear_gui, nullptr, rtv);
    return S_OK;
  }

  // No fallible work is performed after the single HDR/NGX processing pass.
  // Prepare must have succeeded for these identical arguments and this exact
  // retired frontend slot. Its original graphics queue owns all four reads
  // and writes, and the frontend publishes their shared producer fence.
  void RecordPrepared(const temporal_backend::VideoFrameDx12& frame,
                      ID3D12Resource* clean_hdr, ID3D12Resource* source_gui,
                      ID3D12Resource* linear_gui, const Parameters& params) noexcept {
    const auto desc = clean_hdr->GetDesc();
    auto* commands = frame.commands;
    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    constexpr auto pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
    const auto transition = [](ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      return D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                  .Transition = {image, 0, before, after}};
    };
    D3D12_RESOURCE_BARRIER barriers[]{transition(clean_hdr, common, pixel), transition(source_gui, common, pixel),
                                     transition(frame.output, common, target), transition(linear_gui, common, target)};
    commands->ResourceBarrier(4, barriers);
    ID3D12DescriptorHeap* heaps[]{views_.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetGraphicsRootSignature(root_.Get());
    commands->SetGraphicsRoot32BitConstants(0, 4, &params, 0);
    auto gpu = views_->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += 2 * frame.slot * view_stride_;
    commands->SetGraphicsRootDescriptorTable(1, gpu);
    commands->SetPipelineState(pipelines_[params.target_encoding - 1].Get());
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0, 1};
    const D3D12_RECT rect{0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &rect);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    auto rtv = targets_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += 2 * frame.slot * target_stride_;
    commands->OMSetRenderTargets(2, &rtv, TRUE, nullptr);
    commands->DrawInstanced(3, 1, 0, 0);
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(4, barriers);
  }

 private:
  ComPtr<ID3D12Device> device_;
  ID3D12CommandQueue* queue_ = nullptr;
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12DescriptorHeap> views_, targets_;
  std::array<ComPtr<ID3D12PipelineState>, 2> pipelines_;
  UINT view_stride_ = 0, target_stride_ = 0;
};

}  // namespace renodx::addons::dlss5::hdr
