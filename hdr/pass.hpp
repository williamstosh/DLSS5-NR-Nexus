/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <utility>

#include <embed/hdr_convert.h>
#include <embed/hdr_hans_max_x.h>
#include <embed/hdr_hans_max_y.h>
#include <embed/hdr_hans_mean_x.h>
#include <embed/hdr_hans_mean_y.h>
#include <embed/temporal_native_dlaa_vertex.h>

#include "../temporal_fg_api.hpp"
#include "host_gui_domain.hpp"

namespace renodx::addons::dlss5::hdr {

struct PassSettings {
  uint32_t mode = 0;
  uint32_t output = 1;
  uint32_t flags = 0;
  uint32_t reserved = 0;
  float peak_nits = 1000.f;
  float paper_white_nits = 203.f;
  float highlight_strength = 1.f;
  float saturation = 1.f;
  float contrast = 1.f;
  float hud_protection = 0.f;
  float hans_strength = 1.f;
  float reserved1 = 0.f;
};
static_assert(sizeof(PassSettings) == 12 * sizeof(uint32_t));

// One pass per frontend DIRECT queue. The frontend retires each descriptor
// slot before reuse and drains the queue before RetireBuffers. Only the two
// half-resolution images are shared between in-flight recordings, in order.
class PassDx12 {
  template <class T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  static constexpr UINT SLOT_COUNT = 2 * (DXGI_MAX_SWAP_CHAIN_BUFFERS + 1);
  static constexpr UINT SCRATCH_BASE = 2 * SLOT_COUNT;
  static constexpr UINT CONSTANTS = sizeof(PassSettings) / sizeof(uint32_t);

 public:
  HRESULT Prepare(ID3D12Device* device, DXGI_FORMAT output_format) noexcept {
    if (!device || (device_ && device_.Get() != device)) return E_INVALIDARG;
    UINT index = 0;
    switch (output_format) {
      case DXGI_FORMAT_R10G10B10A2_UNORM: index = 0; break;
      case DXGI_FORMAT_R16G16B16A16_FLOAT: index = 1; break;
      case DXGI_FORMAT_R8G8B8A8_UNORM: index = 2; break;
      default: return DXGI_ERROR_UNSUPPORTED;
    }
    if (!device_) device_ = device;
    if (!root_) {
      const D3D12_DESCRIPTOR_RANGE ranges[]{
          {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
          {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 0},
          {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0}};
      const D3D12_ROOT_PARAMETER parameters[]{
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {0, 0, CONSTANTS}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &ranges[0]}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &ranges[1]}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &ranges[2]}}};
      const D3D12_STATIC_SAMPLER_DESC sampler{
          .Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
          .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
          .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
          .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
          .MaxAnisotropy = 1, .ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS, .MaxLOD = D3D12_FLOAT32_MAX};
      const D3D12_ROOT_SIGNATURE_DESC signature{
          .NumParameters = static_cast<UINT>(std::size(parameters)), .pParameters = parameters,
          .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
      ComPtr<ID3DBlob> serialized;
      auto hr = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr);
      if (FAILED(hr)) return hr;
      hr = device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_));
      if (FAILED(hr)) return hr;
    }
    if (!views_) {
      const D3D12_DESCRIPTOR_HEAP_DESC views{
          .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = SCRATCH_BASE + 4,
          .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      view_stride_ = device->GetDescriptorHandleIncrementSize(views.Type);
      if (const auto hr = device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&views_)); FAILED(hr)) return hr;
    }
    if (!targets_) {
      const D3D12_DESCRIPTOR_HEAP_DESC targets{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = SLOT_COUNT};
      target_stride_ = device->GetDescriptorHandleIncrementSize(targets.Type);
      if (const auto hr = device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&targets_)); FAILED(hr)) return hr;
    }
    if (!graphics_[index]) {
      D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics{
          .pRootSignature = root_.Get(),
          .VS = {__temporal_native_dlaa_vertex.data(), __temporal_native_dlaa_vertex.size()},
          .PS = {__hdr_convert.data(), __hdr_convert.size()},
          .SampleMask = UINT_MAX,
          .RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE, .DepthClipEnable = TRUE},
          .DepthStencilState = {.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO, .DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS},
          .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
          .NumRenderTargets = 1, .RTVFormats = {output_format}, .SampleDesc = {1, 0}};
      graphics.BlendState.RenderTarget[0] = {
          .SrcBlend = D3D12_BLEND_ONE, .DestBlend = D3D12_BLEND_ZERO, .BlendOp = D3D12_BLEND_OP_ADD,
          .SrcBlendAlpha = D3D12_BLEND_ONE, .DestBlendAlpha = D3D12_BLEND_ZERO, .BlendOpAlpha = D3D12_BLEND_OP_ADD,
          .LogicOp = D3D12_LOGIC_OP_NOOP, .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL};
      const auto hr = device->CreateGraphicsPipelineState(&graphics, IID_PPV_ARGS(&graphics_[index]));
      if (FAILED(hr)) return hr;
    }
    output_index_ = index;
    output_format_ = output_format;
    return S_OK;
  }

  void RetireBuffers() noexcept {
    scratch_ = {};
    extent_ = {};
    scratch_bytes_ = 0;
    queue_ = nullptr;
  }

  uint64_t ScratchBytes() const noexcept { return scratch_bytes_; }

  HRESULT Record(const temporal_backend::VideoFrameDx12& frame, const PassSettings& settings,
                 ID3D12Resource* auxiliary = nullptr) noexcept {
    if (!frame.queue || !frame.commands || !frame.input || !frame.output || frame.input == frame.output
        || frame.slot >= SLOT_COUNT || settings.mode > 8 || (queue_ && queue_ != frame.queue)) return E_INVALIDARG;
    const bool hans = settings.mode == 2 && settings.hans_strength > 0.f;
    const bool external = settings.mode == 3 || settings.mode == 4;
    if (external && (!auxiliary || auxiliary == frame.input || auxiliary == frame.output)) return E_INVALIDARG;
    const auto source = frame.input->GetDesc();
    const auto target = frame.output->GetDesc();
    const auto matches = [&](const D3D12_RESOURCE_DESC& desc) {
      return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
          && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && desc.Width == source.Width && desc.Height == source.Height;
    };
    if (!matches(source) || !matches(target)) return DXGI_ERROR_UNSUPPORTED;
    switch (source.Format) {
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      case DXGI_FORMAT_R16G16B16A16_FLOAT: break;
      default: return DXGI_ERROR_UNSUPPORTED;
    }
    if (settings.mode == 7 && source.Format == target.Format) {
      // Native HDR passthrough preserves every component, including signed
      // scRGB and alpha, without binding the inverse tone mapper.
      temporal_backend::CopyVideoColor(frame.commands, frame.input, frame.output);
      return S_OK;
    }
    if ((source.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
        || !(target.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return DXGI_ERROR_UNSUPPORTED;
    if (settings.mode == 8 && target.Format != DXGI_FORMAT_R10G10B10A2_UNORM) return E_INVALIDARG;
    if (settings.mode != 7
        && !((settings.output == 1 && target.Format == DXGI_FORMAT_R10G10B10A2_UNORM)
             || (settings.output == 2 && target.Format == DXGI_FORMAT_R16G16B16A16_FLOAT))) return E_INVALIDARG;
    if (external) {
      const auto desc = auxiliary->GetDesc();
      const auto format = (settings.mode == 3 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R10G10B10A2_UNORM);
      if (!matches(desc) || desc.Format != format || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
        return DXGI_ERROR_UNSUPPORTED;
      }
    }
    if (!queue_) {
      ComPtr<ID3D12Device> device;
      if (const auto hr = frame.queue->GetDevice(IID_PPV_ARGS(&device)); FAILED(hr)) return hr;
      if (const auto hr = Prepare(device.Get(), target.Format); FAILED(hr)) return hr;
      queue_ = frame.queue;
    } else if (output_format_ != target.Format) {
      if (const auto hr = Prepare(device_.Get(), target.Format); FAILED(hr)) return hr;
    }
    const auto cpu = [&](UINT index) {
      auto handle = views_->GetCPUDescriptorHandleForHeapStart();
      handle.ptr += index * view_stride_;
      return handle;
    };
    const auto gpu = [&](UINT index) {
      auto handle = views_->GetGPUDescriptorHandleForHeapStart();
      handle.ptr += index * view_stride_;
      return handle;
    };
    if (hans) {
      const temporal_backend::VideoExtent half{(static_cast<UINT>(source.Width) + 1) / 2, (source.Height + 1) / 2};
      if (scratch_[0] && extent_ != half) return DXGI_ERROR_INVALID_CALL;
      if (!scratch_[0]) {
        const D3D12_SHADER_BYTECODE shaders[]{
            {__hdr_hans_mean_x.data(), __hdr_hans_mean_x.size()}, {__hdr_hans_mean_y.data(), __hdr_hans_mean_y.size()},
            {__hdr_hans_max_x.data(), __hdr_hans_max_x.size()}, {__hdr_hans_max_y.data(), __hdr_hans_max_y.size()}};
        for (size_t i = 0; i < compute_.size(); ++i) {
          if (compute_[i]) continue;
          const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{.pRootSignature = root_.Get(), .CS = shaders[i]};
          const auto hr = device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&compute_[i]));
          if (FAILED(hr)) return hr;
        }
        decltype(scratch_) images;
        for (UINT i = 0; i < images.size(); ++i) {
          const auto hr = temporal_backend::AllocateVideoColor(
              device_.Get(), half, DXGI_FORMAT_R16G16B16A16_FLOAT, &images[i], D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
          if (FAILED(hr)) return hr;
          device_->CreateShaderResourceView(images[i].Get(), nullptr, cpu(SCRATCH_BASE + 2 * i));
          device_->CreateUnorderedAccessView(images[i].Get(), nullptr, nullptr, cpu(SCRATCH_BASE + 2 * i + 1));
        }
        const auto desc = images[0]->GetDesc();
        scratch_bytes_ = images.size() * device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
        scratch_ = std::move(images);
        extent_ = half;
      }
    }

    const UINT input = frame.slot * 2;
    UINT extra = input;
    device_->CreateShaderResourceView(frame.input, nullptr, cpu(input));
    if (external) {
      extra = input + 1;
      device_->CreateShaderResourceView(auxiliary, nullptr, cpu(extra));
    }
    auto rtv = targets_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += frame.slot * target_stride_;
    device_->CreateRenderTargetView(frame.output, nullptr, rtv);

    // All fallible work precedes recording. A failed HAnS allocation can
    // retry the ordinary transform without unwinding a partially bound pass.
    const auto transition = [](ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      return D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                   .Transition = {image, 0, before, after}};
    };
    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    constexpr auto pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    const auto input_state = (hans ? pixel | read : pixel);
    auto* commands = frame.commands;
    ID3D12DescriptorHeap* heaps[]{views_.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    if (hans) {
      const D3D12_RESOURCE_BARRIER begin[]{
          transition(frame.input, common, input_state), transition(scratch_[0].Get(), common, write),
          transition(scratch_[1].Get(), common, write)};
      commands->ResourceBarrier(3, begin);
      commands->SetComputeRootSignature(root_.Get());
      commands->SetComputeRoot32BitConstants(0, CONSTANTS, &settings, 0);
      commands->SetComputeRootDescriptorTable(1, gpu(input));
      for (UINT stage = 0; stage < compute_.size(); ++stage) {
        const UINT dst = stage % 2;
        const UINT src = 1 - dst;
        if (stage != 0) {
          const D3D12_RESOURCE_BARRIER barriers[]{
              transition(scratch_[src].Get(), write, read), transition(scratch_[dst].Get(), read, write)};
          commands->ResourceBarrier(stage == 1 ? 1 : 2, barriers);
        }
        commands->SetPipelineState(compute_[stage].Get());
        commands->SetComputeRootDescriptorTable(2, gpu(stage == 0 ? input : SCRATCH_BASE + 2 * src));
        commands->SetComputeRootDescriptorTable(3, gpu(SCRATCH_BASE + 2 * dst + 1));
        commands->Dispatch((extent_.width + 7) / 8, (extent_.height + 7) / 8, 1);
      }
      const D3D12_RESOURCE_BARRIER resolve[]{
          transition(scratch_[0].Get(), read, common), transition(scratch_[1].Get(), write, pixel),
          transition(frame.output, common, D3D12_RESOURCE_STATE_RENDER_TARGET)};
      commands->ResourceBarrier(3, resolve);
      extra = SCRATCH_BASE + 2;
      auxiliary = scratch_[1].Get();
    } else {
      const D3D12_RESOURCE_BARRIER begin[]{
          transition(frame.input, common, input_state), transition(frame.output, common, D3D12_RESOURCE_STATE_RENDER_TARGET),
          transition(auxiliary, common, pixel)};
      commands->ResourceBarrier(external ? 3 : 2, begin);
    }
    commands->SetGraphicsRootSignature(root_.Get());
    commands->SetGraphicsRoot32BitConstants(0, CONSTANTS, &settings, 0);
    commands->SetGraphicsRootDescriptorTable(1, gpu(input));
    commands->SetGraphicsRootDescriptorTable(2, gpu(extra));
    commands->SetPipelineState(graphics_[output_index_].Get());
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(source.Width), static_cast<float>(source.Height), 0, 1};
    const D3D12_RECT rect{0, 0, static_cast<LONG>(source.Width), static_cast<LONG>(source.Height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &rect);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    commands->DrawInstanced(3, 1, 0, 0);
    const D3D12_RESOURCE_BARRIER end[]{
        transition(frame.input, input_state, common), transition(frame.output, D3D12_RESOURCE_STATE_RENDER_TARGET, common),
        transition(auxiliary, pixel, common)};
    commands->ResourceBarrier(external || hans ? 3 : 2, end);
    return S_OK;
  }

 private:
  ComPtr<ID3D12Device> device_;
  ID3D12CommandQueue* queue_ = nullptr;
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12DescriptorHeap> views_, targets_;
  std::array<ComPtr<ID3D12PipelineState>, 3> graphics_;
  std::array<ComPtr<ID3D12PipelineState>, 4> compute_;
  std::array<ComPtr<ID3D12Resource>, 2> scratch_;
  temporal_backend::VideoExtent extent_;
  DXGI_FORMAT output_format_ = DXGI_FORMAT_UNKNOWN;
  UINT output_index_ = 0;
  UINT view_stride_ = 0;
  UINT target_stride_ = 0;
  uint64_t scratch_bytes_ = 0;
};

}  // namespace renodx::addons::dlss5::hdr
