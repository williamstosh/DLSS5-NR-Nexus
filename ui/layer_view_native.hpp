/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "layer_view.hpp"

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <unordered_map>
#include <type_traits>

namespace renodx::addons::dlss5::ui::layer_view {

template <typename T> using ComPtr = Microsoft::WRL::ComPtr<T>;

struct NativePlaneDx12 {
  ID3D12Resource* resource = nullptr;
  // Use the view the actual consumer sampled, not a typeless allocation format.
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t mip = 0;
};

struct NativeBindingsDx12 {
  NativePlaneDx12 depth, motion, current, previous;
  ID3D12Resource* target = nullptr;
  DXGI_FORMAT target_format = DXGI_FORMAT_UNKNOWN;
};

struct NativeBindingsDx11 {
  ID3D11ShaderResourceView* depth = nullptr;
  ID3D11ShaderResourceView* motion = nullptr;
  ID3D11ShaderResourceView* current = nullptr;
  ID3D11ShaderResourceView* previous = nullptr;
  ID3D11UnorderedAccessView* target = nullptr;
};

// Native variants feed the shared constants from actual native view presence.
// No native pointer is turned into an Api handle or handed to ReShade.
template <typename Bindings>
Constants NativeConstants(const Inputs& metadata, const Bindings& bindings) noexcept {
  auto in = metadata;
  if constexpr (std::is_same_v<Bindings, NativeBindingsDx12>) {
    in.depth.view.handle = bindings.depth.resource ? 1u : 0u;
    in.motion.view.handle = bindings.motion.resource ? 1u : 0u;
    in.current.view.handle = bindings.current.resource ? 1u : 0u;
    in.previous.view.handle = bindings.previous.resource ? 1u : 0u;
  } else {
    in.depth.view.handle = bindings.depth ? 1u : 0u;
    in.motion.view.handle = bindings.motion ? 1u : 0u;
    in.current.view.handle = bindings.current ? 1u : 0u;
    in.previous.view.handle = bindings.previous ? 1u : 0u;
  }
  return MakeConstants(in);
}

// D3D12 private command-list path. The owner supplies its actual completed
// recording slot, read-ready source state/retention, and private UAV state.
// As in the upstream D3D12 renderer, the slot's descriptors are not reused
// ahead of its fence. The owner restores bindings if recording continues.
class RendererDx12 {
 public:
  RendererDx12() = default;
  RendererDx12(const RendererDx12&) = delete;
  RendererDx12& operator=(const RendererDx12&) = delete;

  bool Record(ID3D12GraphicsCommandList* commands, const Inputs& in,
              const NativeBindingsDx12& bindings, uint32_t completed_slot) {
    if (in.mode == Mode::OFF || !commands || !bindings.target || !in.width || !in.height) return false;
    if (commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT && commands->GetType() != D3D12_COMMAND_LIST_TYPE_COMPUTE) return false;
    const auto constants = NativeConstants(in, bindings);
    const auto target_desc = bindings.target->GetDesc();
    if (target_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || target_desc.SampleDesc.Count != 1
        || target_desc.DepthOrArraySize != 1 || target_desc.Width < in.width || target_desc.Height < in.height
        || (target_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) return false;

    const std::array sources{
        (constants.flags & HAS_DEPTH) ? bindings.depth : NativePlaneDx12{},
        (constants.flags & HAS_MOTION) ? bindings.motion : NativePlaneDx12{},
        (constants.flags & HAS_PICTURE) ? bindings.current : NativePlaneDx12{},
        (constants.flags & HISTORY) ? bindings.previous : NativePlaneDx12{}};
    for (const auto& source : sources) {
      if (!source.resource) continue;
      const auto desc = source.resource->GetDesc();
      if (source.resource == bindings.target || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
          || desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1 || source.mip >= desc.MipLevels
          || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return false;
    }
    ComPtr<ID3D12Device> device;
    if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device))) || (device_ && device_.Get() != device.Get())) return false;
    if (!Prepare(device.Get())) return false;

    auto& slot = slots_[completed_slot];
    if (!slot) {
      const D3D12_DESCRIPTOR_HEAP_DESC desc{
          .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 5,
          .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      if (FAILED(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&slot)))) return false;
    }
    const auto first = slot->GetCPUDescriptorHandleForHeapStart();
    const auto increment = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (size_t i = 0; i < sources.size(); ++i) {
      const auto& source = sources[i];
      const auto format = (source.resource
          ? (source.format != DXGI_FORMAT_UNKNOWN ? source.format : source.resource->GetDesc().Format)
          : DXGI_FORMAT_R16G16B16A16_FLOAT);
      const D3D12_SHADER_RESOURCE_VIEW_DESC srv{
          .Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MostDetailedMip = source.mip, .MipLevels = 1}};
      device_->CreateShaderResourceView(source.resource, &srv, {first.ptr + i * increment});
    }
    const D3D12_UNORDERED_ACCESS_VIEW_DESC uav{
        .Format = bindings.target_format != DXGI_FORMAT_UNKNOWN ? bindings.target_format : target_desc.Format,
        .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D, .Texture2D = {.MipSlice = 0}};
    device_->CreateUnorderedAccessView(bindings.target, nullptr, &uav, {first.ptr + 4u * increment});

    ID3D12DescriptorHeap* heaps[]{slot.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(signature_.Get());
    commands->SetPipelineState(pipeline_.Get());
    commands->SetComputeRoot32BitConstants(0, sizeof(Constants) / sizeof(uint32_t), &constants, 0);
    commands->SetComputeRootDescriptorTable(1, slot->GetGPUDescriptorHandleForHeapStart());
    commands->Dispatch((in.width + 7u) / 8u, (in.height + 7u) / 8u, 1);
    return true;
  }

  // Owner drains its existing slots before destruction or Release.
  void Release() noexcept {
    slots_.clear();
    pipeline_.Reset();
    signature_.Reset();
    device_.Reset();
  }

 private:
  bool Prepare(ID3D12Device* device) {
    if (pipeline_) return true;
    device_ = device;
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 4}};
    const D3D12_ROOT_PARAMETER parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
         .Constants = {0, 0, sizeof(Constants) / sizeof(uint32_t)}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {2, ranges}}};
    const D3D12_STATIC_SAMPLER_DESC sampler{
        .Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .MaxAnisotropy = 1, .ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS, .MaxLOD = D3D12_FLOAT32_MAX};
    const D3D12_ROOT_SIGNATURE_DESC signature{
        .NumParameters = 2, .pParameters = parameters, .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
    ComPtr<ID3DBlob> serialized;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr))
        || FAILED(device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&signature_)))) {
      Release();
      return false;
    }
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{
        .pRootSignature = signature_.Get(), .CS = {__layer_view.data(), __layer_view.size()}};
    if (FAILED(device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)))) {
      Release();
      return false;
    }
    return true;
  }

  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12RootSignature> signature_;
  ComPtr<ID3D12PipelineState> pipeline_;
  std::unordered_map<uint32_t, ComPtr<ID3D12DescriptorHeap>> slots_;
};

// Direct D3D11 capture/consumer context path: same shader, caller's actual
// typed SRVs/UAV and direct immediate or deferred context. Restore precisely
// the CS binding range modified here. The private result remains read-only to
// the production model; COM references and the actual command stream own use.
class RendererDx11 {
 public:
  RendererDx11() = default;
  RendererDx11(const RendererDx11&) = delete;
  RendererDx11& operator=(const RendererDx11&) = delete;

  bool Record(ID3D11DeviceContext* context, const Inputs& in, const NativeBindingsDx11& bindings) {
    if (in.mode == Mode::OFF || !context || !bindings.target || !in.width || !in.height) return false;
    const auto constants = NativeConstants(in, bindings);
    ID3D11ShaderResourceView* const sources[]{
        (constants.flags & HAS_DEPTH) ? bindings.depth : nullptr,
        (constants.flags & HAS_MOTION) ? bindings.motion : nullptr,
        (constants.flags & HAS_PICTURE) ? bindings.current : nullptr,
        (constants.flags & HISTORY) ? bindings.previous : nullptr};
    ComPtr<ID3D11Resource> target;
    bindings.target->GetResource(&target);
    for (auto* source : sources) {
      if (!source) continue;
      ComPtr<ID3D11Resource> resource;
      source->GetResource(&resource);
      if (resource.Get() == target.Get()) return false;
    }
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device || (device_ && device.Get() != device_.Get()) || !Prepare(device.Get())) return false;

    ID3D11ComputeShader* old_shader = nullptr;
    std::array<ID3D11ClassInstance*, 256> class_instances{};
    UINT class_count = static_cast<UINT>(class_instances.size());
    ID3D11ShaderResourceView* old_sources[4]{};
    ID3D11UnorderedAccessView* old_target = nullptr;
    ID3D11SamplerState* old_sampler = nullptr;
    ID3D11Buffer* old_constants = nullptr;
    // D3D11 Get state is defined on the immediate context. A private
    // deferred recording's caller owns its state, as on D3D12.
    const bool restore = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    if (restore) {
      context->CSGetShader(&old_shader, class_instances.data(), &class_count);
      context->CSGetShaderResources(0, 4, old_sources);
      context->CSGetUnorderedAccessViews(0, 1, &old_target);
      context->CSGetSamplers(0, 1, &old_sampler);
      context->CSGetConstantBuffers(0, 1, &old_constants);
    } else {
      class_count = 0;
    }

    context->UpdateSubresource(constants_.Get(), 0, nullptr, &constants, 0, 0);
    context->CSSetShader(shader_.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 4, sources);
    context->CSSetUnorderedAccessViews(0, 1, &bindings.target, nullptr);
    context->CSSetSamplers(0, 1, sampler_.GetAddressOf());
    context->CSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    context->Dispatch((in.width + 7u) / 8u, (in.height + 7u) / 8u, 1);

    // Unbind the private UAV before rebinding the previous SRVs.
    ID3D11UnorderedAccessView* none = nullptr;
    context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    ID3D11ShaderResourceView* no_srvs[4]{};
    context->CSSetShaderResources(0, 4, no_srvs);
    if (restore) {
      context->CSSetShaderResources(0, 4, old_sources);
      context->CSSetUnorderedAccessViews(0, 1, &old_target, nullptr);
      context->CSSetSamplers(0, 1, &old_sampler);
      context->CSSetConstantBuffers(0, 1, &old_constants);
      context->CSSetShader(old_shader, class_instances.data(), class_count);
    }
    for (auto* resource : old_sources) if (resource) resource->Release();
    for (UINT i = 0; i < class_count; ++i) if (class_instances[i]) class_instances[i]->Release();
    if (old_shader) old_shader->Release();
    if (old_target) old_target->Release();
    if (old_sampler) old_sampler->Release();
    if (old_constants) old_constants->Release();
    return true;
  }

  void Release() noexcept {
    constants_.Reset();
    sampler_.Reset();
    shader_.Reset();
    device_.Reset();
  }

 private:
  bool Prepare(ID3D11Device* device) {
    if (shader_) return true;
    device_ = device;
    const D3D11_BUFFER_DESC constants{
        .ByteWidth = sizeof(Constants), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    const D3D11_SAMPLER_DESC sampler{
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_ALWAYS, .MaxLOD = D3D11_FLOAT32_MAX};
    if (FAILED(device_->CreateBuffer(&constants, nullptr, &constants_))
        || FAILED(device_->CreateSamplerState(&sampler, &sampler_))
        || FAILED(device_->CreateComputeShader(__layer_view.data(), __layer_view.size(), nullptr, &shader_))) {
      Release();
      return false;
    }
    return true;
  }

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11ComputeShader> shader_;
  ComPtr<ID3D11SamplerState> sampler_;
  ComPtr<ID3D11Buffer> constants_;
};

} // namespace renodx::addons::dlss5::ui::layer_view
