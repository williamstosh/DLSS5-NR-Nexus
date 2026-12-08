/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "shaders/foveated_nr_math.hlsli"
#include "submission_tracker.hpp"

namespace renodx::addons::dlss5::foveated_nr {

struct GuideConstants {
  std::array<uint32_t, 2> work_size;
  std::array<float, 2> motion_to_source_uv;
  std::array<uint32_t, 4> depth_view;
  std::array<uint32_t, 4> motion_view;
  std::array<float, 2> depth_sample_bias_uv;
  std::array<float, 2> motion_sample_bias_uv;
  std::array<float, 2> history_displacement_bias_uv;
  std::array<float, 2> reserved{};
  FoveatedAxis x;
  FoveatedAxis y;
};
static_assert(sizeof(GuideConstants) == 144 && offsetof(GuideConstants, x) == 80);

struct GuidePipeline {
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;

  bool Ensure(ID3D12Device* device, D3D12_SHADER_BYTECODE shader, PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize) {
    if (pipeline) return true;
    if (device == nullptr || serialize == nullptr || shader.pShaderBytecode == nullptr || shader.BytecodeLength == 0) return false;
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 2,
         .OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND},
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 2,
         .OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND}};
    const D3D12_ROOT_PARAMETER parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
         .Constants = {.Num32BitValues = sizeof(GuideConstants) / sizeof(uint32_t)}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
         .DescriptorTable = {.NumDescriptorRanges = 2, .pDescriptorRanges = ranges}}};
    const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 2, .pParameters = parameters};
    Microsoft::WRL::ComPtr<ID3DBlob> serialized;
    if (FAILED(serialize(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr))) return false;
    if (FAILED(device->CreateRootSignature(0, serialized->GetBufferPointer(),
        serialized->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc{.pRootSignature = root.Get(), .CS = shader};
    if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)))) {
      root.Reset();
      return false;
    }
    return true;
  }
};

// One instance belongs to one native, ordered workset, never to the current
// UI setting, source handle alone, or swapchain. It keeps descriptor heaps
// immutable while their command-list recording could still be replayed.
struct GuideWorkset {
  struct Binding {
    Microsoft::WRL::ComPtr<ID3D12Resource> depth_source;
    Microsoft::WRL::ComPtr<ID3D12Resource> motion_source;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    DXGI_FORMAT depth_view = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT motion_view = DXGI_FORMAT_UNKNOWN;
  };

  static constexpr uint32_t MAX_BINDINGS = 8;
  static constexpr DXGI_FORMAT DEPTH_FORMAT = DXGI_FORMAT_R32_FLOAT;
  static constexpr DXGI_FORMAT MOTION_FORMAT = DXGI_FORMAT_R16G16_FLOAT;
  static constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  static constexpr auto WRITE = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

  std::array<uint32_t, 2> extent{};
  Microsoft::WRL::ComPtr<ID3D12Resource> depth;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion;
  std::array<Binding, MAX_BINDINGS> bindings{};

  bool EnsureTextures(ID3D12Device* device, const std::array<uint32_t, 2>& dimensions) {
    if (depth && motion) return extent == dimensions;
    if (device == nullptr || dimensions[0] == 0 || dimensions[1] == 0) return false;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const auto create = [&](DXGI_FORMAT format, ID3D12Resource** result) {
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = dimensions[0], .Height = dimensions[1], .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = format, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          READ, nullptr, IID_PPV_ARGS(result)));
    };
    if (!create(DEPTH_FORMAT, &depth) || !create(MOTION_FORMAT, &motion)) {
      depth.Reset();
      motion.Reset();
      return false;
    }
    extent = dimensions;
    return true;
  }

  const Binding* Bind(ID3D12Device* device, ID3D12Resource* source_depth, DXGI_FORMAT depth_view,
                      ID3D12Resource* source_motion, DXGI_FORMAT motion_view) {
    if (device == nullptr || source_depth == nullptr || source_motion == nullptr || !depth || !motion
        || depth_view == DXGI_FORMAT_UNKNOWN || motion_view == DXGI_FORMAT_UNKNOWN) return nullptr;
    Binding* reusable = nullptr;
    for (auto& binding : bindings) {
      if (binding.heap && binding.depth_source.Get() == source_depth && binding.motion_source.Get() == source_motion
          && binding.depth_view == depth_view && binding.motion_view == motion_view) return &binding;
      if (!binding.heap) {
        if (reusable == nullptr || reusable->heap) { reusable = &binding; }
      } else if (reusable == nullptr && submission::ResourceReleasable(binding.heap.Get())) {
        reusable = &binding;
      }
    }
    if (reusable == nullptr) return nullptr;
    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = 4, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (!reusable->heap && FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&reusable->heap)))) return nullptr;
    reusable->depth_source = source_depth;
    reusable->motion_source = source_motion;
    reusable->depth_view = depth_view;
    reusable->motion_view = motion_view;
    auto dest = reusable->heap->GetCPUDescriptorHandleForHeapStart();
    const auto increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (const auto& [source, format] : {std::pair{source_depth, depth_view}, std::pair{source_motion, motion_view}}) {
      const D3D12_SHADER_RESOURCE_VIEW_DESC desc{.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
      device->CreateShaderResourceView(source, &desc, dest);
      dest.ptr += increment;
    }
    for (const auto& [target, format] : {std::pair{depth.Get(), DEPTH_FORMAT}, std::pair{motion.Get(), MOTION_FORMAT}}) {
      const D3D12_UNORDERED_ACCESS_VIEW_DESC desc{.Format = format, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
          .Texture2D = {}};
      device->CreateUnorderedAccessView(target, nullptr, &desc, dest);
      dest.ptr += increment;
    }
    return reusable;
  }

  void Record(ID3D12GraphicsCommandList* list, const GuidePipeline& pipeline,
              const Binding& views, const GuideConstants& args) const {
    submission::TrackUse(list, this, submission::UseKind::kProvider);
    submission::TrackUse(list, views.heap.Get(), submission::UseKind::kProvider);
    ID3D12DescriptorHeap* heaps[]{views.heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(pipeline.root.Get());
    list->SetPipelineState(pipeline.pipeline.Get());
    list->SetComputeRoot32BitConstants(0, sizeof(GuideConstants) / sizeof(uint32_t), &args, 0);
    list->SetComputeRootDescriptorTable(1, views.heap->GetGPUDescriptorHandleForHeapStart());
    std::array<D3D12_RESOURCE_BARRIER, 2> barriers{};
    size_t n = 0;
    for (auto* target : {depth.Get(), motion.Get()}) {
      auto& transition = barriers[n++];
      transition.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      transition.Transition = {.pResource = target, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
          .StateBefore = READ, .StateAfter = WRITE};
    }
    list->ResourceBarrier(2, barriers.data());
    list->Dispatch((args.work_size[0] + 15u) / 16u, (args.work_size[1] + 15u) / 16u, 1);
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    list->ResourceBarrier(2, barriers.data());
  }
};

}  // namespace renodx::addons::dlss5::foveated_nr
