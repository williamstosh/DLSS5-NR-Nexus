/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3dcompiler.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <iostream>

#include "d3d12_test_gpu.hpp"
#include "../shaders/foveated_nr_math.hlsli"

namespace foveated_nr_gpu {
using d3d12_test::Check;
using d3d12_test::ComPtr;
using d3d12_test::Gpu;
namespace layout = renodx::addons::dlss5::foveated_nr;

struct Constants {
  std::array<UINT, 4> color_view;
  std::array<UINT, 4> depth_view;
  std::array<UINT, 4> motion_view;
  std::array<UINT, 2> work_size;
  std::array<float, 2> motion_to_uv;
  std::array<float, 2> temporal_jitter_delta;
  std::array<float, 2> feather_uv;
  layout::FoveatedAxis now_x;
  layout::FoveatedAxis now_y;
  layout::FoveatedAxis prev_x;
  layout::FoveatedAxis prev_y;
  std::array<UINT, 4> resolve_box{};
};
static_assert(sizeof(Constants) == 224 && offsetof(Constants, now_x) == 80 && offsetof(Constants, resolve_box) == 208);

inline ComPtr<ID3D12Resource> MakeUav(Gpu& gpu, UINT width, UINT height, DXGI_FORMAT format) {
  const D3D12_RESOURCE_DESC dimensions{
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = width,
      .Height = height,
      .DepthOrArraySize = 1,
      .MipLevels = 1,
      .Format = format,
      .SampleDesc = {1, 0},
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  ComPtr<ID3D12Resource> result;
  Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &dimensions,
      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&result))), "foveated uav");
  return result;
}

struct Binding {
  static constexpr UINT SRV_COUNT = 6;
  static constexpr UINT UAV_COUNT = 3;
  static constexpr std::array<DXGI_FORMAT, SRV_COUNT> SRV_NULL_FORMATS{
      DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
      DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT};
  static constexpr std::array<DXGI_FORMAT, UAV_COUNT> UAV_NULL_FORMATS{
      DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT};

  std::array<ComPtr<ID3D12Resource>, SRV_COUNT> inputs;
  std::array<ComPtr<ID3D12Resource>, UAV_COUNT> outputs;
  ComPtr<ID3D12DescriptorHeap> table;

  void Create(Gpu& gpu) {
    const D3D12_DESCRIPTOR_HEAP_DESC desc{
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = SRV_COUNT + UAV_COUNT,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
    };
    Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&table))), "foveated descriptor table");
    const auto step = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto dst = table->GetCPUDescriptorHandleForHeapStart();
    for (size_t i = 0; i < inputs.size(); ++i) {
      const D3D12_SHADER_RESOURCE_VIEW_DESC srv{
          .Format = (inputs[i] ? inputs[i]->GetDesc().Format : SRV_NULL_FORMATS[i]),
          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MipLevels = 1},
      };
      gpu.device->CreateShaderResourceView(inputs[i].Get(), &srv, dst);
      dst.ptr += step;
    }
    for (size_t i = 0; i < outputs.size(); ++i) {
      const D3D12_UNORDERED_ACCESS_VIEW_DESC uav{
          .Format = (outputs[i] ? outputs[i]->GetDesc().Format : UAV_NULL_FORMATS[i]),
          .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
      };
      gpu.device->CreateUnorderedAccessView(outputs[i].Get(), nullptr, &uav, dst);
      dst.ptr += step;
    }
  }
};

struct Pipeline {
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pack;
  ComPtr<ID3D12PipelineState> resolve;

  explicit Pipeline(Gpu& gpu, const std::filesystem::path& shader) {
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = Binding::SRV_COUNT,
         .OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND},
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = Binding::UAV_COUNT,
         .OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND},
    };
    const D3D12_ROOT_PARAMETER parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
         .Constants = {.Num32BitValues = sizeof(Constants) / sizeof(uint32_t)}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
         .DescriptorTable = {.NumDescriptorRanges = std::size(ranges), .pDescriptorRanges = ranges}},
    };
    const D3D12_STATIC_SAMPLER_DESC sampler{
        .Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT,
        .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .MaxAnisotropy = 1,
        .ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS,
        .MaxLOD = D3D12_FLOAT32_MAX,
    };
    const D3D12_ROOT_SIGNATURE_DESC desc{
        .NumParameters = std::size(parameters),
        .pParameters = parameters,
        .NumStaticSamplers = 1,
        .pStaticSamplers = &sampler,
    };
    ComPtr<ID3DBlob> signature;
    Check(SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr)),
          "foveated root serialization");
    Check(SUCCEEDED(gpu.device->CreateRootSignature(0, signature->GetBufferPointer(),
        signature->GetBufferSize(), IID_PPV_ARGS(&root))), "foveated root signature");
    for (const auto entry : {"Pack", "Resolve"}) {
      ComPtr<ID3DBlob> code, errors;
      const auto compiled = D3DCompileFromFile(shader.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry,
          "cs_5_1", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
      if (errors) {
        std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << '\n';
      }
      Check(SUCCEEDED(compiled), "foveated shader compile");
      const D3D12_COMPUTE_PIPELINE_STATE_DESC desc{
          .pRootSignature = root.Get(),
          .CS = {code->GetBufferPointer(), code->GetBufferSize()},
      };
      auto& target = (entry[0] == 'P' ? pack : resolve);
      Check(SUCCEEDED(gpu.device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&target))),
            "foveated pipeline");
    }
  }

  void Dispatch(Gpu& gpu, const Binding& selection, const Constants& constants, bool unpack) {
    auto* pso = (unpack ? resolve.Get() : pack.Get());
    gpu.Retain(pso);
    gpu.Retain(root.Get());
    gpu.Retain(selection.table.Get());
    for (const auto& resource : selection.inputs) {
      if (resource) { gpu.Retain(resource.Get()); }
    }
    for (const auto& resource : selection.outputs) {
      if (resource) { gpu.Retain(resource.Get()); }
    }
    ID3D12DescriptorHeap* heaps[]{selection.table.Get()};
    gpu.list->SetDescriptorHeaps(1, heaps);
    gpu.list->SetComputeRootSignature(root.Get());
    gpu.list->SetPipelineState(pso);
    gpu.list->SetComputeRoot32BitConstants(0, sizeof(Constants) / sizeof(uint32_t), &constants, 0);
    gpu.list->SetComputeRootDescriptorTable(1, selection.table->GetGPUDescriptorHandleForHeapStart());
    const bool overlay = constants.resolve_box[2] != 0 && constants.resolve_box[3] != 0;
    const UINT width = (unpack ? (overlay ? constants.resolve_box[2] : constants.color_view[2]) : constants.work_size[0]);
    const UINT height = (unpack ? (overlay ? constants.resolve_box[3] : constants.color_view[3]) : constants.work_size[1]);
    gpu.list->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1);
  }
};

}  // namespace foveated_nr_gpu
