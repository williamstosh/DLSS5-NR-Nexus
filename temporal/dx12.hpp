/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <FidelityFX/host/backends/dx12/ffx_dx12.h>
#include <FidelityFX/host/ffx_opticalflow.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <bit>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include "../temporal_backend_api.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "amd_flow_guides.h"
#include "amd_flow_guides_plan.h"
#include "amd_flow_guides_retry.h"
#include "amd_flow_guides_seam.h"
#include "amd_flow_plan.hpp"
#include "amd_flow_search.h"
#include "amd_flow_status.hpp"
#include "../brand.h"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif
#include "nvof_stage.hpp"
#include "standalone_xefg_camera.hpp"
#include "scene_composer_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

using Microsoft::WRL::ComPtr;
inline constexpr uint32_t DESCRIPTORS_PER_PASS = 32;
inline constexpr uint32_t PASSES_PER_SOURCE = 9;
namespace camera = standalone_xefg_camera;

struct Buffer {
  Microsoft::WRL::ComPtr<ID3D12Resource> resource;

  bool Create(ID3D12Device* device, uint64_t bytes) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                          .Width = bytes,
                                          .Height = 1,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .SampleDesc = {1, 0},
                                          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                          .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&resource)));
  }
};

struct GuideConstants {
  uint32_t width, height, analysis_width, analysis_height;
  uint32_t mode, warmed, transfer_function, history_ready;
  uint32_t anchor_width, anchor_height, chain_count, anchor_ready;
  float scale_x, scale_y, offset_x, offset_y;
  float motion_view[4];
  float motion_to_uv[2];
  uint32_t has_native_motion, has_native_depth;
  float depth_view[4];
  uint32_t padding[4];
  float source_visible[4];
};
static_assert(sizeof(GuideConstants) == 144);

inline uint32_t GuideTransfer(DXGI_COLOR_SPACE_TYPE space) {
  return (space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 1u
          : space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? 2u
                                                            : 0u);
}

struct Surface {
  ComPtr<ID3D12Resource> texture;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

  bool Create(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, bool writable) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Width = width,
                                          .Height = height,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .Format = format,
                                          .SampleDesc = {1, 0},
                                          .Flags = (writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE)};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                     state, nullptr, IID_PPV_ARGS(&texture)));
  }

  void Transition(ID3D12GraphicsCommandList* commands, D3D12_RESOURCE_STATES next) {
    if (state == next) return;
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                         .Transition = {.pResource = texture.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = state, .StateAfter = next}};
    commands->ResourceBarrier(1, &barrier);
    state = next;
  }
};

struct AmdFlowWorkspace {
  static constexpr uint32_t SEARCH_SRV_COUNT = 9;
  static constexpr uint32_t SEARCH_UAV_COUNT = 3;
  // Clear, four reductions, coarse search, four child levels and contour.
  static constexpr uint32_t MAX_SEARCH_PASSES = 1 + 4 + 1 + 4 * 3 + 3;
  static constexpr uint64_t BUDGET_BYTES = 40;
  static constexpr uint64_t CONTOUR_RECORD_BYTES = 3 * sizeof(uint32_t);

  struct SearchConstants {
    AnalysisExtent analysis_extent, output_extent;
    uint32_t mode = 0, level = 0, parent_step = 0, window_stride = 0;
    AnalysisExtent parent_extent, source_extent;
    uint32_t restart_limit = 0;
    uint32_t contour_pixel_limit = 0;
    uint32_t has_native_depth = 0, contour_enabled = 0;
    std::array<float, 4> source_visible{}, depth_view{};
    uint32_t search_scratch_offset = 0;
  };
  static_assert(sizeof(SearchConstants) == 25 * sizeof(uint32_t));

  enum class GuidePass : uint32_t {
    CLEAR = 1, PLAN, RESOLVE, FINISH, TALLY, THIN_PLAN, THIN_TALLY, THIN_RESOLVE, THIN_FINISH, PHASE_PLAN, PHASE_VERIFY,
  };
  // Matches the guide shader's scratch header and the y/z/w members of padding.
  static constexpr uint64_t GUIDE_WORK_HEADER_BYTES = AmdFlowStatusSlot::GUIDE_WORK_BYTES + sizeof(uint32_t);
  static constexpr uint64_t GUIDE_WORK_TILE_BYTES = 4 * sizeof(uint32_t);
  static constexpr uint64_t GUIDE_WORK_BATCH_BYTES = 2 * sizeof(uint32_t);
  static constexpr uint64_t GUIDE_PHASE_CELL_BYTES = 5 * sizeof(uint32_t);
  static constexpr uint32_t GUIDE_WORK_BATCH_TILES = 256;
  static constexpr uint32_t GUIDE_REVISIT_LIMIT_CONSTANT = 29;
  static constexpr uint32_t GUIDE_PASS_CONSTANT = 31;

  AmdFlowPlan plan;
  ComPtr<ID3D12RootSignature> search_root, guides_root;
  ComPtr<ID3D12PipelineState> search_pipeline, guides_pipeline;
  ComPtr<ID3D12PipelineState> guide_plan_pipeline, guide_retry_pipeline;
  ComPtr<ID3D12DescriptorHeap> descriptors;
  Buffer budget;
  Buffer guide_work;
  bool can_revisit_thin = false;
  D3D12_RESOURCE_STATES budget_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  std::array<Surface, 4> pyramid;
  std::array<std::array<Surface, 2>, 5> seeds;
  camera::FrameId recording;
  ComPtr<ID3D12Fence> last_use_fence;
  uint64_t last_use_value = 0;

  AmdFlowFallback Initialize(ID3D12Device* device) {
    const auto create_pipeline = [&](uint32_t srv_count, uint32_t uav_count, uint32_t constants, uint32_t budget_register,
                                     Shader shader, ID3D12RootSignature** root, ID3D12PipelineState** pipeline) {
      if (*root == nullptr) {
        const D3D12_DESCRIPTOR_RANGE ranges[]{
            {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = srv_count},
            {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = uav_count}};
        D3D12_ROOT_PARAMETER parameters[4]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants = {.ShaderRegister = 0, .Num32BitValues = constants};
        parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[3].Descriptor = {.ShaderRegister = budget_register};
        for (uint32_t index = 0; index < 2; ++index) {
          parameters[index + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
          parameters[index + 1].DescriptorTable = {.NumDescriptorRanges = 1, .pDescriptorRanges = &ranges[index]};
        }
        const D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
            .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .MaxLOD = D3D12_FLOAT32_MAX};
        const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 4, .pParameters = parameters,
                                                  .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
        ComPtr<ID3DBlob> blob;
        auto status = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr);
        if (FAILED(status)) return status;
        status = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(root));
        if (FAILED(status)) return status;
      }
      const D3D12_COMPUTE_PIPELINE_STATE_DESC description{.pRootSignature = *root,
          .CS = {.pShaderBytecode = shader.data, .BytecodeLength = shader.size}};
      return device->CreateComputePipelineState(&description, IID_PPV_ARGS(pipeline));
    };
    auto status = create_pipeline(SEARCH_SRV_COUNT, SEARCH_UAV_COUNT, sizeof(SearchConstants) / 4, 3,
        {.data = __amd_flow_search.data(), .size = __amd_flow_search.size()},
        search_root.GetAddressOf(), search_pipeline.GetAddressOf());
    if (FAILED(status)) {
      return (status == E_OUTOFMEMORY ? AmdFlowFallback::RESOURCES_UNAVAILABLE : AmdFlowFallback::SHADER_UNAVAILABLE);
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    D3D12_FEATURE_DATA_FORMAT_SUPPORT motion_format{.Format = DXGI_FORMAT_R16G16_FLOAT};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))
        && options.TypedUAVLoadAdditionalFormats
        && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &motion_format, sizeof(motion_format)))
        && (motion_format.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0) {
      status = create_pipeline(22, 6, 36, 6, {.data = __amd_flow_guides_plan.data(), .size = __amd_flow_guides_plan.size()},
                               guides_root.GetAddressOf(), guide_plan_pipeline.GetAddressOf());
      if (SUCCEEDED(status)) {
        status = create_pipeline(22, 6, 36, 6, {.data = __amd_flow_guides_seam.data(), .size = __amd_flow_guides_seam.size()},
                                 guides_root.GetAddressOf(), guides_pipeline.GetAddressOf());
      }
      if (FAILED(status)) {
        guide_plan_pipeline.Reset();
        guides_pipeline.Reset();
      }
      D3D12_FEATURE_DATA_FORMAT_SUPPORT confidence_format{.Format = DXGI_FORMAT_R16_FLOAT};
      if (SUCCEEDED(status)
          && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &confidence_format, sizeof(confidence_format)))
          && (confidence_format.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0) {
        can_revisit_thin = SUCCEEDED(create_pipeline(22, 6, 36, 6,
            {.data = __amd_flow_guides_retry.data(), .size = __amd_flow_guides_retry.size()},
            guides_root.GetAddressOf(), guide_retry_pipeline.GetAddressOf()));
      }
    }
    if (guides_pipeline == nullptr) {
      status = create_pipeline(22, 6, 36, 6, {.data = __amd_flow_guides.data(), .size = __amd_flow_guides.size()},
                               guides_root.GetAddressOf(), guides_pipeline.GetAddressOf());
    }
    if (FAILED(status)) {
      return (status == E_OUTOFMEMORY ? AmdFlowFallback::RESOURCES_UNAVAILABLE : AmdFlowFallback::SHADER_UNAVAILABLE);
    }
    const auto guide_batches = (plan.guide_tiles + GUIDE_WORK_BATCH_TILES - 1) / GUIDE_WORK_BATCH_TILES;
    const auto coarse_cells = plan.flow_cells;
    const uint64_t phase_bytes = can_revisit_thin ? GUIDE_PHASE_CELL_BYTES * coarse_cells.width * coarse_cells.height : 0u;
    const uint64_t guide_bytes = GUIDE_WORK_HEADER_BYTES + plan.guide_tiles * GUIDE_WORK_TILE_BYTES
                                 + guide_batches * GUIDE_WORK_BATCH_BYTES;
    if (!budget.Create(device, BUDGET_BYTES + plan.guide_tiles * CONTOUR_RECORD_BYTES + plan.search_scratch_bytes)) {
      return AmdFlowFallback::RESOURCES_UNAVAILABLE;
    }
    if (!guide_work.Create(device, guide_bytes + phase_bytes)) {
      if (!can_revisit_thin || !guide_work.Create(device, guide_bytes)) return AmdFlowFallback::RESOURCES_UNAVAILABLE;
      can_revisit_thin = false;
    }
    const D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = RING_SIZE * MAX_SEARCH_PASSES * (SEARCH_SRV_COUNT + SEARCH_UAV_COUNT),
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&descriptors)))) return AmdFlowFallback::RESOURCES_UNAVAILABLE;
    for (uint32_t index = 0; index <= plan.coarsest; ++index) {
      const auto& level = plan.levels[index];
      if (index != 0 && !pyramid[index - 1].Create(device, level.extent.width, level.extent.height, DXGI_FORMAT_R16G16_FLOAT, true)) {
        return AmdFlowFallback::RESOURCES_UNAVAILABLE;
      }
      for (auto& seed : seeds[index]) {
        if (!seed.Create(device, level.windows.width, level.windows.height, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) {
          return AmdFlowFallback::RESOURCES_UNAVAILABLE;
        }
      }
    }
    return AmdFlowFallback::NONE;
  }

  void DispatchPlannedGuides(ID3D12GraphicsCommandList* commands, AnalysisExtent guide,
                            ID3D12Resource* motion, ID3D12Resource* confidence, bool has_native_depth) const {
    const auto select = [&](GuidePass pass) {
      commands->SetComputeRoot32BitConstant(0, static_cast<uint32_t>(pass), GUIDE_PASS_CONSTANT);
    };
    const D3D12_RESOURCE_BARRIER work_order{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = guide_work.resource.Get()}};
    if (guide_plan_pipeline != nullptr) {
      commands->SetPipelineState(guide_plan_pipeline.Get());
    }
    const uint32_t limits[]{plan.guide_revisit_limit, AMD_FLOW_GUIDE_TAP_LIMIT};
    commands->SetComputeRoot32BitConstants(0, 2, limits, GUIDE_REVISIT_LIMIT_CONSTANT);
    select(GuidePass::CLEAR);
    commands->Dispatch(1, 1, 1);
    commands->ResourceBarrier(1, &work_order);
    const uint32_t groups_x = (guide.width + 7) / 8;
    const uint32_t groups_y = (guide.height + 7) / 8;
    const uint32_t tiles = groups_x * groups_y;
    const uint32_t batches = (tiles + GUIDE_WORK_BATCH_TILES - 1) / GUIDE_WORK_BATCH_TILES;
    select(GuidePass::PLAN);
    commands->Dispatch(groups_x, groups_y, 1);
    commands->ResourceBarrier(1, &work_order);
    select(GuidePass::TALLY);
    commands->Dispatch(batches, 1, 1);
    commands->ResourceBarrier(1, &work_order);
    select(GuidePass::RESOLVE);
    commands->Dispatch(1, 1, 1);
    const D3D12_RESOURCE_BARRIER finish_order[]{
        work_order,
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = motion}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = confidence}}};
    commands->ResourceBarrier(3, finish_order);
    if (guide_plan_pipeline != nullptr) {
      commands->SetPipelineState(guides_pipeline.Get());
    }
    select(GuidePass::FINISH);
    commands->Dispatch(groups_x, groups_y, 1);
    if (can_revisit_thin && has_native_depth) {
      // The same tile storage is free after the primary pass and seam writes.
      const uint32_t tile_groups = (tiles + 63u) / 64u;
      const auto coarse = plan.flow_cells;
      const uint32_t phase_groups = (coarse.width * coarse.height + 63u) / 64u;
      commands->ResourceBarrier(3, finish_order);
      commands->SetPipelineState(guide_retry_pipeline.Get());
      select(GuidePass::THIN_PLAN);
      commands->Dispatch(tile_groups, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::PHASE_PLAN);
      commands->Dispatch(phase_groups, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::THIN_TALLY);
      commands->Dispatch(batches, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::THIN_RESOLVE);
      commands->Dispatch(1, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::PHASE_VERIFY);
      commands->Dispatch(phase_groups, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::THIN_FINISH);
      commands->Dispatch(tile_groups, 1, 1);
    }
  }

  void CopyGuideWork(ID3D12GraphicsCommandList* commands, ID3D12Resource* destination) const {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = guide_work.resource.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    commands->ResourceBarrier(1, &barrier);
    commands->CopyBufferRegion(destination, AmdFlowStatusSlot::GUIDE_WORK_OFFSET,
                                guide_work.resource.Get(), 0, AmdFlowStatusSlot::GUIDE_WORK_BYTES);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
  }

  void Record(ID3D12Device* device, const FrameDx12& frame, uint32_t descriptor_size, AnalysisExtent guide,
              ID3D12Resource* current, ID3D12Resource* previous, ID3D12Resource* scene,
              ID3D12Resource* current_source, ID3D12Resource* previous_source,
              const std::array<float, 4>& visible, DXGI_FORMAT depth_format, bool dynamic_budget) {
    auto* commands = frame.commands;
    const auto transition_budget = [&](D3D12_RESOURCE_STATES next) {
      if (budget_state == next) return;
      const D3D12_RESOURCE_BARRIER barrier{
          .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = budget.resource.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore = budget_state, .StateAfter = next}};
      commands->ResourceBarrier(1, &barrier);
      budget_state = next;
    };
    transition_budget(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(search_root.Get());
    commands->SetPipelineState(search_pipeline.Get());
    commands->SetComputeRootUnorderedAccessView(3, budget.resource->GetGPUVirtualAddress());
    auto cpu = descriptors->GetCPUDescriptorHandleForHeapStart();
    auto gpu = descriptors->GetGPUDescriptorHandleForHeapStart();
    const auto stride = descriptor_size * (SEARCH_SRV_COUNT + SEARCH_UAV_COUNT);
    const auto start = frame.slot * MAX_SEARCH_PASSES * stride;
    cpu.ptr += start;
    gpu.ptr += start;
    const auto dispatch = [&](SearchConstants settings, ID3D12Resource* luma, std::array<Surface, 2>* parent,
                                const std::array<Surface*, SEARCH_UAV_COUNT>& destinations) {
      const bool contour_pass = settings.mode == 5 || settings.mode == 9;
      const std::array sources{current, previous, luma, (parent != nullptr ? (*parent)[0].texture.Get() : nullptr),
          (parent != nullptr ? (*parent)[1].texture.Get() : nullptr), scene,
          (contour_pass ? current_source : nullptr), (contour_pass ? previous_source : nullptr),
          (contour_pass ? frame.native_depth : nullptr)};
      const auto source_format = (contour_pass ? current_source->GetDesc().Format : DXGI_FORMAT_R16G16B16A16_FLOAT);
      const std::array source_formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
          DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_UINT,
          source_format, source_format, depth_format};
      for (uint32_t index = 0; index < sources.size(); ++index) {
        const D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = source_formats[index],
            .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Texture2D = {.MipLevels = 1}};
        device->CreateShaderResourceView(sources[index], &view, {cpu.ptr + index * descriptor_size});
      }
      for (uint32_t index = 0; index < destinations.size(); ++index) {
        auto* surface = destinations[index];
        if (surface != nullptr) {
          surface->Transition(commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        const D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = (index == 0 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT),
                                                    .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
        device->CreateUnorderedAccessView((surface != nullptr ? surface->texture.Get() : nullptr), nullptr, &view,
                                          {cpu.ptr + (SEARCH_SRV_COUNT + index) * descriptor_size});
      }
      settings.search_scratch_offset = static_cast<uint32_t>(BUDGET_BYTES + plan.guide_tiles * CONTOUR_RECORD_BYTES);
      commands->SetComputeRoot32BitConstants(0, sizeof(settings) / 4, &settings, 0);
      commands->SetComputeRootDescriptorTable(1, gpu);
      commands->SetComputeRootDescriptorTable(2, {gpu.ptr + SEARCH_SRV_COUNT * descriptor_size});
      if (settings.mode == 3 || settings.mode == 7) {
        commands->Dispatch(1, 1, 1);
      } else {
        const uint32_t windows_per_group = (settings.mode == 1 ? 1u : contour_pass ? 64u : 8u);
        commands->Dispatch((settings.output_extent.width + windows_per_group - 1) / windows_per_group,
                           (settings.output_extent.height + windows_per_group - 1) / windows_per_group, 1);
      }
      if (settings.mode >= 2) {
        const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV,
                                             .UAV = {.pResource = budget.resource.Get()}};
        commands->ResourceBarrier(1, &barrier);
      }
      for (auto* surface : destinations) {
        if (surface != nullptr) {
          surface->Transition(commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
      }
      cpu.ptr += stride;
      gpu.ptr += stride;
    };
    dispatch({.mode = 3}, nullptr, nullptr, {});
    const auto analysis = plan.levels[0].extent;
    for (uint32_t index = 1; index <= plan.coarsest; ++index) {
      dispatch({.analysis_extent = analysis, .output_extent = plan.levels[index].extent, .level = 1u << index,
                .source_extent = plan.levels[index - 1].extent},
               (index > 1 ? pyramid[index - 2].texture.Get() : nullptr), nullptr, {&pyramid[index - 1], nullptr, nullptr});
    }
    const bool local_restarts = !FitsFixedAmdFlowBudget(plan);
    for (uint32_t remaining = plan.coarsest + 1; remaining != 0; --remaining) {
      const auto index = remaining - 1;
      const bool coarse = index == plan.coarsest;
      const auto& child = plan.levels[index];
      const auto& parent = plan.levels[coarse ? index : index + 1];
      SearchConstants settings{.analysis_extent = analysis, .output_extent = child.windows, .mode = (coarse ? 1u : 2u),
                .level = 1u << index, .parent_step = parent.step, .window_stride = child.step,
                .parent_extent = parent.windows, .source_extent = child.extent, .restart_limit = plan.restart_limit};
      auto* luma = (index != 0 ? pyramid[index - 1].texture.Get() : nullptr);
      auto* parent_seeds = (coarse ? nullptr : &seeds[index + 1]);
      if (!coarse && local_restarts) {
        settings.mode = 6;
        dispatch(settings, luma, parent_seeds, {});
        settings.mode = 7;
        dispatch(settings, nullptr, nullptr, {});
        settings.mode = 8;
      }
      dispatch(settings, luma, parent_seeds, {nullptr, &seeds[index][0], &seeds[index][1]});
    }
    const auto source_desc = current_source->GetDesc();
    SearchConstants contour{.analysis_extent = analysis, .output_extent = guide, .mode = 5,
              .source_extent = {static_cast<uint32_t>(source_desc.Width), source_desc.Height}, .restart_limit = plan.restart_limit,
              .contour_pixel_limit = plan.contour_pixel_limit, .has_native_depth = (frame.native_depth != nullptr ? 1u : 0u),
              .contour_enabled = (dynamic_budget ? 1u : 0u), .source_visible = visible,
              .depth_view = {frame.depth_view_scale_x, frame.depth_view_scale_y, frame.depth_view_offset_x, frame.depth_view_offset_y}};
    dispatch(contour, nullptr, nullptr, {});
    if (dynamic_budget) {
      contour.mode = 7;
      dispatch(contour, nullptr, nullptr, {});
      contour.mode = 9;
      dispatch(contour, nullptr, nullptr, {});
      transition_budget(D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else {
      transition_budget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    recording = {frame.source_generation, frame.source_sequence};
  }
};

struct AmdFlowPreparation {
  std::unique_ptr<AmdFlowWorkspace> workspace;
  AmdFlowFallback fallback = AmdFlowFallback::RESOURCES_UNAVAILABLE;
  std::atomic<bool> complete = false;

  struct Job {
    std::shared_ptr<AmdFlowPreparation> preparation;
    ComPtr<ID3D12Device> device;
    HMODULE module = nullptr;
  };

  static DWORD WINAPI Prepare(void* argument) noexcept {
    HMODULE module;
    {
      const std::unique_ptr<Job> job(static_cast<Job*>(argument));
      module = job->module;
      auto& preparation = *job->preparation;
      preparation.fallback = preparation.workspace->Initialize(job->device.Get());
      preparation.complete.store(true, std::memory_order_release);
    }
    FreeLibraryAndExitThread(module, 0);
  }

  static std::shared_ptr<AmdFlowPreparation> Start(ID3D12Device* device, const AmdFlowPlan& plan) noexcept {
    try {
      auto preparation = std::make_shared<AmdFlowPreparation>();
      preparation->workspace = std::make_unique<AmdFlowWorkspace>();
      preparation->workspace->plan = plan;
      auto job = std::make_unique<Job>(Job{.preparation = preparation, .device = ComPtr<ID3D12Device>(device)});
      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Prepare), &job->module)) {
        return {};
      }
      // The worker owns its device and workspace. It never refers to the recording context.
      auto* argument = job.release();
      const auto thread = CreateThread(nullptr, 0, Prepare, argument, 0, nullptr);
      if (thread == nullptr) {
        job.reset(argument);
        FreeLibrary(job->module);
        return {};
      }
      CloseHandle(thread);
      return preparation;
    } catch (const std::bad_alloc&) {
      return {};
    }
  }
};

struct Output {
  Surface motion;
  Surface depth;
  Surface confidence;
  Surface vectors;
  Buffer alignment;
  ComPtr<ID3D12Resource> body_readback;
  AmdFlowStatusSlot amd_status;
  AmdFlowReceiptDx12 amd_flow;
  MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
};


struct Context {
  using Constants = GuideConstants;
  ComPtr<ID3D12Device> device;
  SceneComposer picture;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12DescriptorHeap> descriptors;
  std::array<Surface, 2> source_color;
  std::array<Surface, 2> analysis_color;
  Surface scene_change;
  std::array<Output, RING_SIZE> outputs;
  std::unique_ptr<AmdFlowWorkspace> amd_workspace;
  std::shared_ptr<AmdFlowPreparation> amd_preparation;
  AmdFlowFallback amd_setup_failure = AmdFlowFallback::NONE;
  camera::FrameId amd_retry_frame;
  ComPtr<ID3D12Fence> amd_retry_fence;
  uint64_t amd_retry_value = 0;
  struct AmdMotion {
    std::vector<uint8_t> scratch;
    FfxInterface backend{};
    FfxOpticalflowContext optical_flow{};
    bool created = false;

    ~AmdMotion() {
      if (created) ffxOpticalflowContextDestroy(&optical_flow);
    }
  };
  std::unique_ptr<AmdMotion> amd_motion;
  bool native_guides_only = false;
  bool standard_analysis_fallback = false;
  bool estimate_depth = true;
  bool normalize_native_depth = false;
  bool body_only = false;
  bool previous_native_only = false;
  uint32_t descriptor_size = 0;
  uint32_t width = 0, height = 0, analysis_width = 0, analysis_height = 0, depth_width = 0, depth_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint64_t generation = 0, sequence = 0, dispatched_sources = 0;
  uint64_t flow_sequence = 0, flow_sources = 0;
  uint32_t previous_source = 0, previous_slot = 0;
  struct CameraSample {
    camera::FrameId frame;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    bool missed_cutoff = false;
    bool contains_estimated_depth = false;
  };
  std::unique_ptr<camera::D3D12Gather> camera_gather;
  std::array<CameraSample, camera::D3D12Gather::SLOT_COUNT> camera_samples;
  std::unique_ptr<camera::Tracker> camera_tracker;
  CameraEstimateDx12 confirmed_camera;
  CameraSampleFrameDx12 previous_camera_input;
  uint32_t previous_camera_transfer = 0;
  camera::FrameId camera_resource_mismatch;
  std::optional<std::array<float, 2>> previous_jitter;
  // A late field uses the original S-1 phase, not S's own raster phase.
  std::optional<std::array<float, 2>> prior_jitter;
  bool previous_source_reset = false, previous_native_depth = false;
  bool previous_picture_motion = false;
  MotionSourceDx12 previous_motion_source = MotionSourceDx12::UNAVAILABLE;
  NvofMotionStage::Reference native_reference;
  struct Supplement {
    uint32_t slot = RING_SIZE;
    OutputDx12 guides;
    std::optional<std::array<float, 2>> jitter;
    bool depth = false;
  } supplement;
  std::array<float, 4> previous_visible{};
  DXGI_COLOR_SPACE_TYPE previous_color_space = DXGI_COLOR_SPACE_CUSTOM;
  std::array<OutputDx12, RING_SIZE> receipts{};
  std::unique_ptr<NvofMotionStage> nvof_motion;
  struct NvofWorkset {
    NvofQuality quality = NvofQuality::BALANCED;
    AnalysisExtent extent;
    uint32_t grid = 4;
    bool temporal_hints = true;
    bool fit_device_extent = false;
    bool operator==(const NvofWorkset&) const = default;
  };
  std::optional<NvofWorkset> nvof_configuration, nvof_unavailable;
  NvofSettingsReceiptDx12 nvof_failed_settings;
  const char* nvof_unavailable_reason = nullptr;
  bool nvof_was_used = false;

  bool CreateAmdMotion(AnalysisExtent grid) try {
    if (grid.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || grid.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) return false;
    std::array<Surface, 2> colors;
    for (auto& color : colors) {
      if (!color.Create(device.Get(), grid.width, grid.height, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) return false;
    }
    auto candidate = std::make_unique<AmdMotion>();
    candidate->scratch.resize(ffxGetScratchMemorySizeDX12(1));
    if (ffxGetInterfaceDX12(&candidate->backend, device.Get(), candidate->scratch.data(), candidate->scratch.size(), 1) != FFX_OK) return false;
    FfxOpticalflowContextDescription description{.backendInterface = candidate->backend, .flags = 0, .resolution = {grid.width, grid.height}};
    if (ffxOpticalflowContextCreate(&candidate->optical_flow, &description) != FFX_OK) return false;
    candidate->created = true;
    FfxOpticalflowSharedResourceDescriptions shared{};
    if (ffxOpticalflowGetSharedResourceDescriptions(&candidate->optical_flow, &shared) != FFX_OK) return false;
    // FidelityFX updates the scene-cut bit history in place on the ordered estimator queue.
    Surface cut;
    const auto& scd = shared.opticalFlowSCD.resourceDescription;
    if (!cut.Create(device.Get(), scd.width, scd.height, ffxGetDX12FormatFromSurfaceFormat(scd.format), true)) return false;
    const auto& vector = shared.opticalFlowVector.resourceDescription;
    std::array<Surface, RING_SIZE> vectors;
    for (auto& field : vectors) {
      if (!field.Create(device.Get(), vector.width, vector.height, ffxGetDX12FormatFromSurfaceFormat(vector.format), true)) return false;
    }

    // A failed custom grid must release all its resources before trying the standard grid.
    analysis_color = std::move(colors);
    scene_change = std::move(cut);
    for (size_t i = 0; i < outputs.size(); ++i) outputs[i].vectors = std::move(vectors[i]);
    analysis_width = grid.width;
    analysis_height = grid.height;
    amd_motion = std::move(candidate);
    return true;
  } catch (const std::bad_alloc&) {
    return false;
  }

  bool EnsureAmdMotion() {
    if (amd_motion) return true;
    const AnalysisExtent requested{analysis_width, analysis_height};
    if (CreateAmdMotion(requested)) return true;
    const auto standard = AmdAnalysisExtent(width, height);
    if (requested == standard || !CreateAmdMotion(standard)) return false;
    standard_analysis_fallback = true;
    return true;
  }

  bool Initialize(const CreateDx12& info, bool native_only = false) {
    device = info.device;
    width = info.width;
    height = info.height;
    analysis_width = info.analysis_width;
    analysis_height = info.analysis_height;
    format = info.format;
    native_guides_only = native_only;
    estimate_depth = info.estimate_depth && !native_only;
    body_only = info.body_only;
    normalize_native_depth = info.normalize_native_depth;
    depth_width = (info.depth_width != 0 ? info.depth_width : width);
    depth_height = (info.depth_height != 0 ? info.depth_height : height);
    D3D12_DESCRIPTOR_RANGE ranges[2]{
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 20, .BaseShaderRegister = 0},
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 6, .BaseShaderRegister = 0}};
    D3D12_ROOT_PARAMETER parameters[3]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {.ShaderRegister = 0, .Num32BitValues = 36};
    for (uint32_t index = 0; index < 2; ++index) {
      parameters[index + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      parameters[index + 1].DescriptorTable = {.NumDescriptorRanges = 1, .pDescriptorRanges = &ranges[index]};
    }
    const D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                            .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .MaxLOD = D3D12_FLOAT32_MAX};
    const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 3, .pParameters = parameters, .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
    ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
        || FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_description{.pRootSignature = root.Get(),
                                                                 .CS = {.pShaderBytecode = info.guides_shader.data, .BytecodeLength = info.guides_shader.size}};
    if (FAILED(device->CreateComputePipelineState(&pipeline_description, IID_PPV_ARGS(&pipeline)))) return false;
    const D3D12_DESCRIPTOR_HEAP_DESC heap_description{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                      .NumDescriptors = RING_SIZE * (body_only ? 1u : PASSES_PER_SOURCE) * DESCRIPTORS_PER_PASS,
                                                      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device->CreateDescriptorHeap(&heap_description, IID_PPV_ARGS(&descriptors)))) return false;
    descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (body_only) return true;
    for (auto& source : source_color) {
      if (!source.Create(device.Get(), width, height, format, false)) return false;
    }
    for (auto& output : outputs) {
      if (!output.motion.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16G16_FLOAT, true)
          || ((estimate_depth || normalize_native_depth) && !output.depth.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16_FLOAT, true))
          || !output.confidence.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16_FLOAT, true)) return false;
    }
    return true;
  }

  std::array<float, 4> SourceVisible(const FrameDx12& input) const {
    const bool cropped = input.visible_width != 0 && input.visible_height != 0
                         && input.visible_x < width && input.visible_y < height
                         && input.visible_width <= width - input.visible_x && input.visible_height <= height - input.visible_y;
    return {static_cast<float>(cropped ? input.visible_width : width) / width,
            static_cast<float>(cropped ? input.visible_height : height) / height,
            (cropped ? static_cast<float>(input.visible_x) / width : 0.f),
            (cropped ? static_cast<float>(input.visible_y) / height : 0.f)};
  }

  NvofMotionStage::Constants NvofConstants(const FrameDx12& input, const std::array<float, 4>& visible) const {
    const auto& shape = nvof_motion->optical_flow.configuration;
    return {.guide_width = depth_width, .guide_height = depth_height,
            .analysis_width = shape.width, .analysis_height = shape.height,
            .transfer_function = GuideTransfer(input.color_space),
            .visible_x = visible[0], .visible_y = visible[1], .offset_x = visible[2], .offset_y = visible[3]};
  }

  Result StageNvof(const StageNvofDx12& request, NvofOutcomeDx12* outcome,
                   const NvofTuningDx12& tuning = {}, NvofSettingsReceiptDx12* settings = nullptr,
                   const AnalysisExtent* explicit_extent = nullptr, DeviceIdentityDx12 identify_device = nullptr,
                   bool defer_wait = false) {
    const auto& input = *request.source;
    const auto finish = [&](Result result, const char* reason = nullptr) {
      *outcome = {.result = result, .reason = reason};
      return result;
    };
    if (input.color == nullptr || input.source_generation == 0 || input.source_sequence == 0 || input.slot >= RING_SIZE
        || request.queue == nullptr || request.queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || ((request.source_fence != nullptr) != (request.source_value != 0)) || request.source_value == UINT64_MAX
        || request.shader.data == nullptr || request.shader.size == 0 || body_only) {
      return finish(Result::INVALID_INPUT, "nvof_invalid_source");
    }
    if (input.native_motion != nullptr
        && (!input.motion_includes_jitter || (input.native_jitter_known && std::isfinite(input.native_jitter_u)
                                               && std::isfinite(input.native_jitter_v)))) {
      return finish(Result::UNSUPPORTED, "native_motion_preferred");
    }
    const auto desc = input.color->GetDesc();
    ComPtr<ID3D12Device> queue_device;
    ComPtr<ID3D12Device> color_device;
    // ReShade can return its device face for a resource owned by our native device.
    const auto same_device = [&](IUnknown* candidate) {
      if (candidate == device.Get()) return candidate != nullptr;
      if (candidate == nullptr || identify_device == nullptr) return false;
      const auto* expected = identify_device(device.Get());
      return expected != nullptr && identify_device(candidate) == expected;
    };
    if (desc.Width != width || desc.Height != height || desc.Format != format || desc.SampleDesc.Count != 1
        || FAILED(request.queue->GetDevice(IID_PPV_ARGS(&queue_device)))
        || FAILED(input.color->GetDevice(IID_PPV_ARGS(&color_device)))
        || !same_device(queue_device.Get()) || !same_device(color_device.Get())) {
      return finish(Result::INVALID_INPUT, "nvof_source_device_or_shape");
    }
    nvof::Preset preset;
    switch (request.quality) {
      case NvofQuality::QUALITY: preset = nvof::Preset::SLOW; break;
      case NvofQuality::BALANCED: preset = nvof::Preset::MEDIUM; break;
      case NvofQuality::SPEED: preset = nvof::Preset::FAST; break;
      default: return finish(Result::INVALID_INPUT, "nvof_invalid_preset");
    }
    const NvofWorkset selection{
        .quality = request.quality,
        .extent = (explicit_extent != nullptr ? *explicit_extent : settings != nullptr
            ? MotionAnalysisExtent(width, height, tuning.analysis_width_limit)
            : AnalysisExtent{.width = analysis_width, .height = analysis_height}),
        .grid = tuning.output_grid, .temporal_hints = tuning.temporal_hints,
        .fit_device_extent = explicit_extent != nullptr};
    if (selection.extent.width == 0 || selection.extent.height == 0
        || selection.extent.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || selection.extent.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || (selection.grid != 1 && selection.grid != 2 && selection.grid != 4)) {
      return finish(Result::INVALID_INPUT, "nvof_invalid_tuning");
    }
    const auto read_settings = [](const NvofMotionStage& owner) {
      const auto& caps = owner.optical_flow.capabilities;
      const auto& config = owner.optical_flow.configuration;
      const auto applied = owner.ActiveGrid();
      return NvofSettingsReceiptDx12{
          .supported_grids = owner.SupportedGridMask(), .initialized_grid = applied,
          .input = (applied != 0 ? AnalysisExtent{.width = config.width, .height = config.height} : AnalysisExtent{}),
          .minimum = {.width = caps.minimum_width, .height = caps.minimum_height},
          .maximum = {.width = caps.maximum_width, .height = caps.maximum_height}, .temporal_hints = config.temporal_hints};
    };
    if (nvof_motion != nullptr && nvof_configuration != selection) {
      if (!nvof_motion->Idle()) {
        if (settings != nullptr) *settings = read_settings(*nvof_motion);
        return finish(Result::UNSUPPORTED, "nvof_previous_settings_retiring");
      }
      nvof_motion.reset();
      nvof_configuration.reset();
    }
    if (nvof_unavailable == selection) {
      if (settings != nullptr) *settings = nvof_failed_settings;
      return finish(Result::UNSUPPORTED, nvof_unavailable_reason);
    }
    if (nvof_motion == nullptr) {
      auto candidate = std::make_unique<NvofMotionStage>();
      if (!candidate->Initialize(device.Get(), selection.extent.width, selection.extent.height,
                                 request.shader, preset, selection.grid, selection.temporal_hints, selection.fit_device_extent)) {
        nvof_unavailable = selection;
        nvof_failed_settings = read_settings(*candidate);
        if (settings != nullptr) *settings = nvof_failed_settings;
        nvof_unavailable_reason = candidate->optical_flow.failure_reason;
        if (nvof_unavailable_reason == nullptr) nvof_unavailable_reason = "nvof_conversion_unavailable";
        return finish(Result::UNSUPPORTED, nvof_unavailable_reason);
      }
      nvof_unavailable.reset();
      nvof_configuration = selection;
      nvof_motion = std::move(candidate);
    }
    if (settings != nullptr) *settings = read_settings(*nvof_motion);
    auto& captured = source_color[1u - previous_source];
    const auto visible = SourceVisible(input);
    // Use the exact previous application color, never the frame skipped by
    // the Carrier. A cut or an uncommitted recording still needs warmup.
    const bool adjacent = native_reference.color && !input.reset && generation == input.source_generation
        && input.source_sequence == sequence + 1 && previous_visible == visible && previous_color_space == input.color_space;
    const auto result = nvof_motion->Stage(request, NvofConstants(input, visible), format,
                                           captured.texture.Get(), &captured.state, defer_wait, adjacent ? &native_reference : nullptr);
    return finish(result, result == Result::FAILED ? "nvof_submission_unavailable" : nullptr);
  }

  bool EnableCamera(const Shader& shader, CameraDeviceIdentityDx12 identity = nullptr) {
    if (camera_gather != nullptr) return true;
    if (shader.data == nullptr || shader.size == 0) return false;
    auto gather = std::make_unique<camera::D3D12Gather>();
    if (!gather->Initialize(device.Get(), {static_cast<const std::byte*>(shader.data), shader.size}, identity)) return false;
    camera_tracker = std::make_unique<camera::Tracker>();
    camera_gather = std::move(gather);
    return true;
  }

  void RecoverCameraPredecessor(camera::FrameId previous, const CameraSample& current, bool missed_only) {
    if (previous.sequence == 0 || camera_tracker->HasAnchor(previous, current.width, current.height)) return;
    for (uint32_t i = 0; i < camera_samples.size(); ++i) {
      auto& sample = camera_samples[i];
      if (sample.frame != previous || sample.contains_estimated_depth || (missed_only && !sample.missed_cutoff)
          || sample.x != current.x || sample.y != current.y
          || sample.width != current.width || sample.height != current.height) continue;
      camera::SampleBatch completed;
      const auto outcome = camera_gather->Read(i, previous, &completed);
      if (outcome != camera::Readback::PENDING) sample = {};
      if (outcome == camera::Readback::READY && completed.current_depth == CameraSampleDepthDx12::NATIVE_DEVICE
          && completed.previous_depth == CameraSampleDepthDx12::NATIVE_DEVICE) {
        camera_tracker->RecoverCompletedPredecessor(previous, {.previous = completed.previous,
            .current = completed.current, .width = current.width, .height = current.height,
            .samples = completed.tracks}, {});
      }
      return;
    }
  }

  bool ReadCameraSamples(uint64_t epoch, uint64_t before_sequence, CameraSamplesDx12* output) const {
    return camera_gather != nullptr && camera_gather->Peek(epoch, before_sequence, output);
  }

  bool ReadCamera(uint64_t epoch, uint64_t source_sequence, CameraEstimateDx12* output,
                  CameraReadStatusDx12* status = nullptr, CameraDepthMapDx12* depth_map = nullptr) {
    using Stage = CameraReadStageDx12;
    if (status != nullptr) *status = {};
    if (depth_map != nullptr) *depth_map = {};
    const auto finish = [&](Stage stage) {
      if (status != nullptr) status->stage = stage;
      return stage == Stage::READY;
    };
    if (output == nullptr || epoch == 0 || source_sequence == 0) return finish(Stage::INVALID_INPUT);
    if (camera_gather == nullptr || camera_tracker == nullptr) return finish(Stage::DISABLED);
    if (confirmed_camera.epoch == epoch && confirmed_camera.sequence == source_sequence) {
      *output = confirmed_camera;
      return finish(Stage::READY);
    }
    const camera::FrameId expected{.epoch = epoch, .sequence = source_sequence};
    for (uint32_t i = 0; i < camera_samples.size(); ++i) {
      auto& sample = camera_samples[i];
      if (sample.frame != expected) continue;
      camera::SampleBatch batch;
#if defined(NR_NEXUS_DEV_CONTROL)
      camera::D3D12Gather::ReadPoint point;
      const bool trace_camera = xefg_stage_timing::Enabled();
      const auto state = camera_gather->Read(i, expected, &batch, trace_camera ? &point : nullptr);
      if (trace_camera) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGCameraReadPoint", TraceLoggingLevel(5),
            TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(source_sequence, "Sequence"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Producer"), TraceLoggingUInt32(i, "Slot"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(point.fence), "Fence"),
            TraceLoggingUInt64(point.value, "ExpectedValue"), TraceLoggingUInt64(point.completed, "CompletedValue"),
            TraceLoggingUInt32(static_cast<uint32_t>(state), "Readback"));
      }
#else
      const auto state = camera_gather->Read(i, expected, &batch);
#endif
      if (state == camera::Readback::PENDING) {
        if (sample.contains_estimated_depth) return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
        sample.missed_cutoff = true;
        return finish(Stage::PENDING);
      }
      const auto actual = sample;
      sample = {};
      switch (state) {
        case camera::Readback::NOT_RECORDED: return finish(Stage::NO_MATCHING_SAMPLE);
        case camera::Readback::WRONG_FRAME: return finish(Stage::WRONG_FRAME);
        case camera::Readback::FAILED: return finish(Stage::READBACK_FAILED);
        case camera::Readback::READY: break;
        case camera::Readback::PENDING: return finish(Stage::PENDING);
      }
      if (batch.current != expected) return finish(Stage::WRONG_FRAME);
      if (batch.current_depth != batch.previous_depth) return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
      const bool estimated = (batch.current_depth == CameraSampleDepthDx12::ESTIMATED_RELATIVE_INVERSE);
      if (!estimated) {
        RecoverCameraPredecessor(batch.previous, actual, false);
      }
      const auto solved = camera_tracker->Solve({.previous = batch.previous, .current = batch.current,
          .width = actual.width, .height = actual.height, .samples = batch.tracks, .relative_inverse_depth = estimated});
      if (status != nullptr) {
        using Fit = CameraFitCodeDx12;
        using Code = camera::ResultCode;
        switch (solved.code) {
          case Code::READY: status->fit_code = Fit::READY; break;
          case Code::NO_PAIR: status->fit_code = Fit::NO_PAIR; break;
          case Code::TOO_FEW_MATCHES: status->fit_code = Fit::TOO_FEW_MATCHES; break;
          case Code::DEGENERATE_GEOMETRY: status->fit_code = Fit::DEGENERATE_GEOMETRY; break;
          case Code::UNOBSERVABLE_CALIBRATION: status->fit_code = Fit::UNOBSERVABLE_CALIBRATION; break;
          case Code::NON_RIGID_GEOMETRY: status->fit_code = Fit::NON_RIGID_GEOMETRY; break;
          case Code::INCONSISTENT_PROJECTION:
            switch (solved.projection_failure) {
              case camera::ProjectionFailure::MEASURED_PARAMETERS: status->fit_code = Fit::INVALID_MEASURED_PROJECTION; break;
              case camera::ProjectionFailure::ESTIMATED_INVERSE_GAUGE: status->fit_code = Fit::ESTIMATED_DEPTH_GAUGE; break;
              case camera::ProjectionFailure::CLIP_PARAMETERS: status->fit_code = Fit::INVALID_CLIP_PROJECTION; break;
              case camera::ProjectionFailure::RELATIVE_DEPTH_NOT_CURRENT_VIEW:
                status->fit_code = Fit::RELATIVE_DEPTH_NOT_CURRENT_VIEW;
                break;
              default: status->fit_code = Fit::INCONSISTENT_PROJECTION; break;
            }
            break;
          case Code::HELD_OUT_MISMATCH: status->fit_code = Fit::HELD_OUT_MISMATCH; break;
        }
        status->fit_matches = solved.fit_matches;
        status->fit_inliers = solved.fit_inliers;
        status->held_out_matches = solved.held_out_matches;
        status->held_out_inliers = solved.held_out_inliers;
        status->held_out_p80_px = solved.held_out_p80_px;
        status->held_out_p80_depth = solved.held_out_p80_depth;
      }
      if (estimated) return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
      if (!solved) return finish(Stage::FIT_REJECTED);
      if (solved.frame != expected) return finish(Stage::WRONG_FRAME);
      // A fitted projection for native depth must agree with the existing
      // device-depth domain in both frames. There is no calibrated substitute.
      if (solved.device_depth.Needed() || solved.previous_device_depth.Needed()) {
        camera_tracker->Reset();
        return finish(Stage::DEPTH_DOMAIN_REJECTED);
      }
      std::copy(solved.view.begin(), solved.view.end(), confirmed_camera.view);
      std::copy(solved.projection.begin(), solved.projection.end(), confirmed_camera.projection);
      confirmed_camera.epoch = epoch;
      confirmed_camera.sequence = source_sequence;
      confirmed_camera.visible_x = actual.x;
      confirmed_camera.visible_y = actual.y;
      confirmed_camera.visible_width = actual.width;
      confirmed_camera.visible_height = actual.height;
      confirmed_camera.reset_history = solved.reset_history;
      *output = confirmed_camera;
      return finish(Stage::READY);
    }
    if (camera::SampleFrameId(previous_camera_input) == expected
        && previous_camera_input.depth == CameraSampleDepthDx12::ESTIMATED_RELATIVE_INVERSE) {
      return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
    }
    return finish(camera_resource_mismatch == expected ? Stage::GATHER_RESOURCE_MISMATCH : Stage::NO_MATCHING_SAMPLE);
  }

  void DiscardCamera(const FrameDx12& frame) {
    if (camera_gather == nullptr) return;
    const auto i = frame.slot % camera::D3D12Gather::SLOT_COUNT;
    const camera::FrameId exact{frame.source_generation, frame.source_sequence};
    if (camera_samples[i].frame == exact) {
      camera_gather->Discard(i, exact);
      camera_samples[i] = {};
    }
  }
  void CommitCamera(const SubmittedDx12& submitted, bool early = false) {
    if (camera_gather == nullptr) return;
    const auto i = submitted.slot % camera::D3D12Gather::SLOT_COUNT;
    const camera::FrameId actual{submitted.source_generation, submitted.source_sequence};
    if (camera_samples[i].frame != actual) return;
    const bool bound = camera_gather->Submitted(i, actual, submitted.fence, submitted.value);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (bound && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGCameraSubmitted", TraceLoggingLevel(5),
          TraceLoggingUInt64(actual.epoch, "Epoch"), TraceLoggingUInt64(actual.sequence, "Sequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Producer"), TraceLoggingUInt32(i, "Slot"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(submitted.fence), "Fence"),
          TraceLoggingUInt64(submitted.value, "ExpectedValue"), TraceLoggingBool(early, "Early"));
    }
#endif
    if (!early && (bound || camera_gather->HasSubmission(i, actual)) && actual.sequence > 1
        && !camera_samples[i].contains_estimated_depth) {
      // A completed predecessor may contribute calibration, never its pose.
      RecoverCameraPredecessor({actual.epoch, actual.sequence - 1}, camera_samples[i], true);
    }
  }

  void Commit(const SubmittedDx12& submitted) {
    if (supplement.slot == submitted.slot && submitted.source_generation == generation && submitted.source_sequence == sequence) {
      // A rejected recording cannot replace the last submitted product.
      auto& receipt = receipts[previous_slot];
      const bool new_motion = supplement.guides.motion != receipt.motion;
      if (new_motion) {
        previous_motion_source = MotionSourceDx12::NATIVE;
        previous_picture_motion = false;
      }
      // D may be the sole carrier of S's raster phase. Keep the motion
      // phase when known, and never advance the S-1 reference on a supplement.
      if (supplement.jitter && (new_motion || !previous_jitter)) previous_jitter = supplement.jitter;
      previous_native_depth |= supplement.depth;
      receipt = supplement.guides;
      supplement = {};
      return;
    }
    // Scene reconstruction records the current color without running an
    // estimator. nvof_was_used still describes the last estimation turn.
    if (submitted.slot == previous_slot && submitted.source_generation == generation && submitted.source_sequence == sequence
        && !native_guides_only && previous_motion_source == MotionSourceDx12::NATIVE
        && (previous_native_only || !nvof_was_used)
        && submitted.fence && submitted.value && submitted.value != UINT64_MAX) {
      native_reference = {source_color[previous_source].texture, {submitted.fence, submitted.value}};
    }
    const camera::FrameId frame_id{submitted.source_generation, submitted.source_sequence};
    if (amd_workspace != nullptr && amd_workspace->recording == frame_id) {
      amd_workspace->last_use_fence = submitted.fence;
      amd_workspace->last_use_value = submitted.value;
      amd_workspace->recording = {};
    }
    if (amd_retry_frame == frame_id) {
      amd_retry_fence = submitted.fence;
      amd_retry_value = submitted.value;
    }
    CommitCamera(submitted);
    if (nvof_motion != nullptr) {
      nvof_motion->Commit(submitted);
    }
    auto& output = outputs[submitted.slot];
    if (output.amd_flow.product_id != 0 && output.amd_flow.source_generation == submitted.source_generation
        && output.amd_flow.source_sequence == submitted.source_sequence) {
      output.amd_status.Commit(submitted);
    }
  }


  bool AmdFlowResourcesReady(const FrameDx12& input) {
    if (amd_retry_frame == camera::FrameId{}) return true;
    const bool aged = amd_retry_frame.epoch != input.source_generation
        || (input.source_sequence > amd_retry_frame.sequence && input.source_sequence - amd_retry_frame.sequence >= RING_SIZE);
    const auto retired = (amd_retry_fence != nullptr ? amd_retry_fence->GetCompletedValue() : 0);
    if (!aged || retired == UINT64_MAX || retired < amd_retry_value) return false;
    if (amd_setup_failure == AmdFlowFallback::RESOURCES_UNAVAILABLE) amd_setup_failure = AmdFlowFallback::NONE;
    amd_retry_fence.Reset();
    amd_retry_frame = {};
    amd_retry_value = 0;
    return true;
  }

  enum class GuideWork { ESTIMATION_ALLOWED, NATIVE_ONLY };

  Result Record(const FrameDx12& input, OutputDx12* result, const MediaTicketDx12* = nullptr,
                MotionSourceDx12* motion_source = nullptr, AmdFlowRefinement refinement = AmdFlowRefinement::STANDARD,
                AmdFlowReceiptDx12* flow_receipt = nullptr, bool asynchronous_receipt = false,
                StandaloneDepthPrefixDx12* = nullptr,
                std::optional<DepthPolicy> depth_policy = std::nullopt, bool = false,
                GuideWork guide_work = GuideWork::ESTIMATION_ALLOWED,
                const SceneMotionDx12* scene = nullptr, bool known_current_motion = false) {
    const auto masked = picture.TakeVelocity(input);
    const bool allow_estimation = guide_work == GuideWork::ESTIMATION_ALLOWED;
    if (motion_source != nullptr) *motion_source = MotionSourceDx12::UNAVAILABLE;
    if (input.commands == nullptr || input.color == nullptr || input.slot >= RING_SIZE) return Result::INVALID_INPUT;
    if (scene && (allow_estimation || body_only || !scene->Matches(input))) return Result::INVALID_INPUT;
    if (allow_estimation && native_guides_only && !body_only) return Result::UNSUPPORTED;
    const auto color_description = input.color->GetDesc();
    if (color_description.Width != width || color_description.Height != height || color_description.Format != format) return Result::INVALID_INPUT;
    const auto visible = SourceVisible(input);
    const bool cropped = input.visible_width != 0 && input.visible_height != 0
                         && input.visible_x < width && input.visible_y < height
                         && input.visible_width <= width - input.visible_x && input.visible_height <= height - input.visible_y;
    const auto transfer_function = GuideTransfer(input.color_space);
    if (body_only) {
      if (input.media_body.sample == 0 || input.media_body.resource == 0
          || (color_description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) return Result::INVALID_INPUT;
      auto& output = outputs[input.slot];
      constexpr size_t bytes = 64 * sizeof(float);
      if (output.body_readback == nullptr) {
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
        const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                              .Width = bytes,
                                              .Height = 1,
                                              .DepthOrArraySize = 1,
                                              .MipLevels = 1,
                                              .SampleDesc = {1, 0},
                                              .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        if (!output.alignment.Create(device.Get(), bytes)
            || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&output.body_readback)))) return Result::FAILED;
      }
      const auto base = input.slot * DESCRIPTORS_PER_PASS;
      const auto cpu_start = descriptors->GetCPUDescriptorHandleForHeapStart();
      const auto gpu_start = descriptors->GetGPUDescriptorHandleForHeapStart();
      const auto cpu = [&](uint32_t index) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_start.ptr + (base + index) * descriptor_size}; };
      const auto gpu = [&](uint32_t index) { return D3D12_GPU_DESCRIPTOR_HANDLE{gpu_start.ptr + (base + index) * descriptor_size}; };
      const D3D12_SHADER_RESOURCE_VIEW_DESC source_view{.Format = format,
                                                        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                                        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                        .Texture2D = {.MipLevels = 1}};
      const D3D12_UNORDERED_ACCESS_VIEW_DESC body_view{.Format = DXGI_FORMAT_R32_TYPELESS,
                                                       .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
                                                       .Buffer = {.NumElements = 64, .Flags = D3D12_BUFFER_UAV_FLAG_RAW}};
      device->CreateShaderResourceView(input.color, &source_view, cpu(0));
      device->CreateUnorderedAccessView(output.alignment.resource.Get(), nullptr, &body_view, cpu(29));
      Constants constants{.mode = 10, .transfer_function = transfer_function, .source_visible = {visible[0], visible[1], visible[2], visible[3]}};
      D3D12_RESOURCE_BARRIER source{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Transition = {.pResource = input.color, .Subresource = 0, .StateBefore = input.color_state, .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
      if (source.Transition.StateBefore != source.Transition.StateAfter) input.commands->ResourceBarrier(1, &source);
      ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
      input.commands->SetDescriptorHeaps(1, heaps);
      input.commands->SetComputeRootSignature(root.Get());
      input.commands->SetPipelineState(pipeline.Get());
      input.commands->SetComputeRoot32BitConstants(0, 36, &constants, 0);
      input.commands->SetComputeRootDescriptorTable(1, gpu(0));
      input.commands->SetComputeRootDescriptorTable(2, gpu(24));
      input.commands->Dispatch(1, 1, 1);
      D3D12_RESOURCE_BARRIER readback{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                      .Transition = {.pResource = output.alignment.resource.Get(), .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      input.commands->ResourceBarrier(1, &readback);
      input.commands->CopyBufferRegion(output.body_readback.Get(), 0, output.alignment.resource.Get(), 0, bytes);
      if (source.Transition.StateBefore != source.Transition.StateAfter) {
        std::swap(source.Transition.StateBefore, source.Transition.StateAfter);
        input.commands->ResourceBarrier(1, &source);
      }
      std::swap(readback.Transition.StateBefore, readback.Transition.StateAfter);
      input.commands->ResourceBarrier(1, &readback);
      *result = {.result = Result::READY, .body_readback = output.body_readback.Get(), .media_body = input.media_body};
      return Result::READY;
    }
    const bool same_source = input.source_generation == generation && input.source_sequence == sequence;
    const bool retained_depth = scene && !input.native_depth;
    if (retained_depth && (!same_source || !previous_native_depth || !receipts[previous_slot].depth_ready
        || !receipts[previous_slot].depth)) return Result::INVALID_INPUT;
    auto* const sampled_depth = retained_depth ? receipts[previous_slot].depth : input.native_depth;
    const auto native_depth_view = sampled_depth == nullptr
        ? DXGI_FORMAT_R32_FLOAT : NativeDepthSrvFormat(sampled_depth->GetDesc());
    if (native_depth_view == DXGI_FORMAT_UNKNOWN) return Result::INVALID_INPUT;
    if (input.source_generation == 0 || input.source_sequence == 0) return Result::INVALID_INPUT;
    const bool jitter_known = input.native_jitter_known && std::isfinite(input.native_jitter_u)
                              && std::isfinite(input.native_jitter_v);
    auto* native_motion = (!input.motion_includes_jitter || jitter_known ? input.native_motion : nullptr);
    auto* native_depth = input.native_depth;
    if (same_source) {
      if (!allow_estimation && !previous_native_only && !scene) return Result::UNSUPPORTED;
      const auto& receipt = receipts[previous_slot];
      if (receipt.source_generation != generation || receipt.source_sequence != sequence) return Result::INVALID_INPUT;
      const bool current_motion = native_motion && (masked.coverage || known_current_motion) && !input.motion_includes_jitter;
      if (((previous_source_reset || input.reset) && !current_motion) || (input.motion_includes_jitter && !prior_jitter)
          || (receipt.motion_ready && previous_motion_source == MotionSourceDx12::NATIVE && !previous_picture_motion)) {
        native_motion = nullptr;
        scene = nullptr;
      }
      if (previous_native_depth || !normalize_native_depth) native_depth = nullptr;
      if (!native_motion && !native_depth && !scene) {
        *result = receipt;
        const auto& cached = outputs[previous_slot];
        if (motion_source != nullptr && (receipt.motion_ready || (flow_receipt != nullptr
            && cached.amd_flow.write_status == AmdFlowWriteStatus::WARMING))) {
          *motion_source = previous_motion_source;
        }
        if (flow_receipt != nullptr && previous_motion_source == MotionSourceDx12::AMD_ESTIMATED) {
          *flow_receipt = cached.amd_flow;
          AmdFlowCompletionDx12 completion;
          const auto state = QueryAmdFlowCompletion(flow_receipt->product_id, &completion);
          ApplyAmdFlowObservation(flow_receipt, state, completion);
        }
        return receipt.result;
      }
      // Descriptors and targets already promised to an earlier reader
      // remain immutable, including an estimated motion or fixed plane.
      if (input.slot == previous_slot || visible != previous_visible || input.color_space != previous_color_space
          || (receipt.motion && receipt.motion == outputs[input.slot].motion.texture.Get())
          || (receipt.depth && receipt.depth == outputs[input.slot].depth.texture.Get())) return Result::INVALID_INPUT;
    }
    supplement = {};
    const bool supplied_motion = native_motion != nullptr || scene != nullptr;
    const bool picture_input = native_motion && picture.IsPictureInput(input);
    const bool compose_depth = scene && native_depth && normalize_native_depth;
    if (!allow_estimation && !supplied_motion && input.native_depth == nullptr) return Result::UNSUPPORTED;
    const bool plane_ready = !same_source && allow_estimation && estimate_depth && input.want_estimated_depth && input.native_depth == nullptr;
    auto& output = outputs[input.slot];
    const auto* staged_nvof = (!same_source && allow_estimation && nvof_motion != nullptr && nvof_motion->products[input.slot].Matches(input)
        ? &nvof_motion->products[input.slot] : nullptr);
    const bool use_nvof = (native_motion == nullptr && staged_nvof != nullptr
        && (staged_nvof->result == Result::READY || staged_nvof->result == Result::WARMING));
    const bool use_amd_motion = !same_source && allow_estimation && native_motion == nullptr && !use_nvof;
    const bool amd_requested = use_amd_motion && refinement == AmdFlowRefinement::HIGH;
    AmdFlowReceiptDx12 amd_flow;
    if (use_amd_motion) {
      // Native motion, plane depth and camera sampling do not require an optical flow engine.
      if (!EnsureAmdMotion()) return Result::FAILED;
      amd_flow = {.requested = refinement, .source_generation = input.source_generation,
                  .source_sequence = input.source_sequence, .grid = {.width = analysis_width, .height = analysis_height}};
    }
    auto& flow_status = outputs[input.slot].amd_status;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto& prior_flow = outputs[input.slot].amd_flow;
    if (flow_status.product_id != 0 && prior_flow.product_id == flow_status.product_id
        && xefg_stage_timing::Enabled()) {
      AmdFlowCompletionDx12 completion;
      AmdFlowLocalWorkDx12 work;
      // The old ID is still registered. Query checks its own fence before mapping.
      const auto state = QueryAmdFlowCompletion(prior_flow.product_id, &completion, &work);
      TraceLoggingWrite(xefg_stage_timing::Provider(), "AmdFlowProducerWrite", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Producer"),
          TraceLoggingUInt64(prior_flow.product_id, "Product"),
          TraceLoggingUInt64(prior_flow.source_generation, "SourceEpoch"),
          TraceLoggingUInt64(prior_flow.source_sequence, "SourceSequence"),
          TraceLoggingUInt32(static_cast<uint32_t>(state), "Completion"),
          TraceLoggingUInt32(static_cast<uint32_t>(completion.actual), "Actual"),
          TraceLoggingUInt32(static_cast<uint32_t>(completion.write_status), "WriteStatus"),
          TraceLoggingUInt32(static_cast<uint32_t>(prior_flow.requested), "Requested"),
          TraceLoggingUInt32(static_cast<uint32_t>(completion.fallback == AmdFlowFallback::NONE
                                                   ? prior_flow.fallback : completion.fallback), "Fallback"),
          TraceLoggingBool(work.available, "WorkAvailable"),
          TraceLoggingBool(work.restart_requests > work.restart_admitted
                           || work.contour_requested_pixels > work.contour_admitted_pixels, "SearchBudgetExhausted"),
          TraceLoggingBool(work.local_flags != 0, "GuideBudgetExhausted"),
          TraceLoggingUInt32(work.requested_taps, "GuideTapsCharged"),
          TraceLoggingUInt32(work.admitted_revisits, "GuideRevisitsPlanned"),
          TraceLoggingUInt32(work.applied_revisit_limit, "GuideRevisitLimit"),
          TraceLoggingUInt32(prior_flow.grid.width, "GridWidth"),
          TraceLoggingUInt32(prior_flow.grid.height, "GridHeight"));
      if (work.available) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "AmdFlowLocalWrites", TraceLoggingLevel(5),
            TraceLoggingUInt64(prior_flow.product_id, "Product"),
            TraceLoggingUInt64(prior_flow.source_generation, "SourceEpoch"),
            TraceLoggingUInt64(prior_flow.source_sequence, "SourceSequence"),
            TraceLoggingUInt32(work.restart_requests, "RestartRequests"),
            TraceLoggingUInt32(work.restart_admitted, "RestartAdmitted"),
            TraceLoggingUInt32(work.contour_requested_pixels, "ContourRequestedPixels"),
            TraceLoggingUInt32(work.contour_admitted_pixels, "ContourAdmittedPixels"),
            TraceLoggingUInt32(work.requested_taps, "GuideTapsRequested"),
            TraceLoggingUInt32(work.admitted_taps, "GuideTapsAdmitted"),
            TraceLoggingUInt32(work.requested_revisits, "GuideRevisitsRequested"),
            TraceLoggingUInt32(work.admitted_revisits, "GuideRevisitsAdmitted"),
            TraceLoggingUInt32(work.executed_revisits, "GuideRevisitsExecuted"),
            TraceLoggingUInt32(work.local_flags, "GuideLimitFlags"),
            TraceLoggingUInt32(work.motion_writes, "MotionWrites"),
            TraceLoggingUInt32(work.confidence_only_writes, "ConfidenceOnlyWrites"),
            TraceLoggingUInt32(work.verified_unchanged, "VerifiedUnchanged"));
      }
    }
#endif
    flow_status.Invalidate();
    if (!amd_requested && flow_status.readback != nullptr) {
      // Record can only reuse a slot after the caller's last reader retires.
      flow_status.readback.Reset();
    }
    if (!amd_requested && amd_workspace != nullptr && amd_workspace->recording == camera::FrameId{}
        && amd_workspace->last_use_fence != nullptr) {
      const auto complete = amd_workspace->last_use_fence->GetCompletedValue();
      if (complete != UINT64_MAX && complete >= amd_workspace->last_use_value) {
        amd_workspace.reset();
      }
    }
    if (!amd_requested && amd_preparation != nullptr && amd_preparation->complete.load(std::memory_order_acquire)) {
      amd_preparation.reset();
    }
    // Starting or stopping optical flow resets the estimator and camera,
    // but does not break a game's continuous S-1 -> S sampling history.
    const bool source_reset = same_source ? previous_source_reset
        : input.reset || generation != input.source_generation || sequence == 0 || input.source_sequence != sequence + 1
          || ((plane_ready || depth_policy.has_value() || scene) && (visible != previous_visible || input.color_space != previous_color_space));
    const bool reset = source_reset || (!same_source && allow_estimation && nvof_was_used != use_nvof);
    const auto& phase = same_source ? prior_jitter : previous_jitter;
    // A decoded source contract or coverage plane is current-frame evidence, including valid
    // stationary pixels. A cold history only invalidates its hole fill.
    const bool current_motion = native_motion && (masked.coverage || known_current_motion) && !input.motion_includes_jitter;
    const bool native_ready = (!source_reset || current_motion) && (!input.motion_includes_jitter || phase.has_value());
    const std::array<float, 2> jitter_delta{
        (native_ready && input.motion_includes_jitter ? input.native_jitter_u - (*phase)[0] : 0.f),
        (native_ready && input.motion_includes_jitter ? input.native_jitter_v - (*phase)[1] : 0.f)};
    if (!same_source && reset) {
      dispatched_sources = flow_sequence = flow_sources = 0;
    }
    const auto current_source = same_source ? previous_source : 1u - previous_source;
    auto& current = source_color[current_source];
    auto& previous = source_color[1u - current_source];
    auto& analyzed = analysis_color[current_source];
    auto& analyzed_previous = analysis_color[previous_source];
    auto* const source_copy = input.commands;
    if (!same_source && (staged_nvof == nullptr || !staged_nvof->copied)) {
      current.Transition(source_copy, D3D12_RESOURCE_STATE_COPY_DEST);
      const auto transition_input = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                             .Transition = {.pResource = input.color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after}};
        source_copy->ResourceBarrier(1, &barrier);
      };
      transition_input(input.color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      source_copy->CopyResource(current.texture.Get(), input.color);
      transition_input(D3D12_RESOURCE_STATE_COPY_SOURCE, input.color_state);
    }
    current.Transition(source_copy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    previous.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Constants constants{depth_width, depth_height, analysis_width, analysis_height, 0, 0, transfer_function, 0,
                        0, 0, 0, 0, 1.f, 1.f, 0.f, 0.f,
                        {input.motion_view_scale_x, input.motion_view_scale_y, input.motion_view_offset_x, input.motion_view_offset_y},
                        {input.motion_to_uv_x, input.motion_to_uv_y},
                        supplied_motion ? 1u : 0u, native_depth != nullptr ? 1u : 0u,
                        {input.depth_view_scale_x, input.depth_view_scale_y, input.depth_view_offset_x, input.depth_view_offset_y},
                        {input.native_depth_inverted ? 1u : 0u, std::bit_cast<uint32_t>(jitter_delta[0]), std::bit_cast<uint32_t>(jitter_delta[1]), 0u},
                        {visible[0], visible[1], visible[2], visible[3]}};
    AmdFlowWorkspace* active_amd_workspace = nullptr;
    const auto bind = [&](uint32_t mode, uint32_t page, ID3D12GraphicsCommandList* commands = nullptr) {
      if (commands == nullptr) {
        commands = input.commands;
      }
      auto pass = constants;
      pass.mode = mode;
      pass.warmed = constants.warmed;
      pass.width = depth_width;
      pass.height = depth_height;
      if (scene && mode == 6) {
        // The motion pass has no color analysis. Reuse its unused constants
        // for the source's camera and a single simultaneous depth write.
        pass.has_native_depth = compose_depth ? 1u : 0u;
        pass.transfer_function = input.native_depth_inverted ? 1u : 0u;
        if (retained_depth) {
          pass.depth_view[0] = pass.depth_view[1] = 1.f;
          pass.depth_view[2] = pass.depth_view[3] = 0.f;
        }
        if (native_motion) {
          namespace policy = ::scene_feed::live_policy;
          const auto decode = policy::DecodeOf({policy::Bias::eUnreal, policy::Units::eNdc, -1, 1}, 1, 1);
          pass.motion_to_uv[0] = decode.scaleX;
          pass.motion_to_uv[1] = decode.scaleY;
          pass.history_ready = std::bit_cast<uint32_t>(decode.biasX);
        }
        const auto* c = scene->camera;
        pass.anchor_width = std::bit_cast<uint32_t>(c[0]);
        pass.anchor_height = std::bit_cast<uint32_t>(c[1]);
        pass.chain_count = std::bit_cast<uint32_t>(c[2]);
        pass.anchor_ready = std::bit_cast<uint32_t>(c[3]);
        pass.scale_x = c[4];
        pass.scale_y = c[5];
        pass.offset_x = c[6];
        pass.offset_y = c[7];
        for (unsigned i = 0; i < 3; ++i) pass.padding[i] = std::bit_cast<uint32_t>(c[i + 8]);
        pass.padding[3] = native_motion ? 2u : 1u;
      } else if (mode == 6 && native_motion && masked.coverage) {
        pass.padding[3] = native_motion == masked.original ? 4u : 5u;
        pass.anchor_width = masked.width;
        pass.anchor_height = masked.height;
      } else if (mode == 6 && picture_input && (visible[0] < 1.f || visible[1] < 1.f)) {
        // The fit covers the active picture, not the allocation around it.
        pass.padding[3] = 3u;
      }
      const bool high_quality = (mode == 1 && active_amd_workspace != nullptr);
      if (high_quality) {
        pass.padding[0] = active_amd_workspace->plan.levels[0].step;
      }
      const auto cpu_start = descriptors->GetCPUDescriptorHandleForHeapStart();
      const auto gpu_start = descriptors->GetGPUDescriptorHandleForHeapStart();
      const auto base = (input.slot * PASSES_PER_SOURCE + page) * DESCRIPTORS_PER_PASS;
      const auto cpu = [&](uint32_t index) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_start.ptr + (base + index) * descriptor_size}; };
      const auto gpu = [&](uint32_t index) { return D3D12_GPU_DESCRIPTOR_HANDLE{gpu_start.ptr + (base + index) * descriptor_size}; };
      const auto bind_pipeline = [&](const AmdFlowWorkspace* workspace) {
        ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        commands->SetComputeRootSignature(workspace != nullptr ? workspace->guides_root.Get() : root.Get());
        commands->SetPipelineState(workspace != nullptr ? workspace->guides_pipeline.Get() : pipeline.Get());
        commands->SetComputeRoot32BitConstants(0, 36, &pass, 0);
        commands->SetComputeRootDescriptorTable(1, gpu(0));
        commands->SetComputeRootDescriptorTable(2, gpu(24));
        if (workspace != nullptr) {
          commands->SetComputeRootUnorderedAccessView(3, workspace->guide_work.resource->GetGPUVirtualAddress());
        }
      };
      const bool use_coverage = mode == 6 && native_motion && masked.coverage;
      std::array<ID3D12Resource*, 20> sources{};
      sources[0] = current.texture.Get();
      if (mode == 1 || mode == 6 || mode == 9) {
        sources[1] = previous.texture.Get();
        if (mode == 1) {
          sources[0] = analyzed.texture.Get();
          sources[1] = analyzed_previous.texture.Get();
          sources[18] = current.texture.Get();
          sources[19] = previous.texture.Get();
        }
        sources[2] = (use_amd_motion ? output.vectors.texture.Get() : nullptr);
        sources[3] = (use_amd_motion ? scene_change.texture.Get() : nullptr);
        if (use_coverage) {
          sources[3] = masked.coverage;
          sources[18] = masked.original;
        }
        sources[16] = native_motion;
        // The owner can supply a new raw t2 alongside an earlier D, or
        // project directly from that same frame's submitted near-one copy.
        sources[17] = scene && mode == 6 ? sampled_depth : native_depth;
      }
      for (uint32_t index = 0; index < sources.size(); ++index) {
        DXGI_FORMAT source_format = DXGI_FORMAT_R16_FLOAT;
        if (index < 2) {
          source_format = (mode == 1 ? DXGI_FORMAT_R16G16B16A16_FLOAT : format);
        }
        if (index == 2) source_format = DXGI_FORMAT_R16G16_SINT;
        if (index == 3) source_format = use_coverage ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R32_UINT;
        if (index == 16) {
          source_format = !sources[index] ? DXGI_FORMAT_R16G16_FLOAT
              : scene ? scene->velocity_format : sources[index]->GetDesc().Format;
          if (source_format == DXGI_FORMAT_R16G16_TYPELESS) source_format = DXGI_FORMAT_R16G16_FLOAT;
          if (source_format == DXGI_FORMAT_R32G32_TYPELESS) source_format = DXGI_FORMAT_R32G32_FLOAT;
        }
        if (index == 17) source_format = (sources[index] != nullptr ? native_depth_view : DXGI_FORMAT_R32_FLOAT);
        if (index >= 18) source_format = use_coverage && index == 18 ? DXGI_FORMAT_R16G16_FLOAT : format;
        if ((index >= 6 && index < 14) || index == 15) source_format = DXGI_FORMAT_R16G16_FLOAT;
        D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = source_format,
                                             .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                             .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                             .Texture2D = {.MipLevels = 1}};
        if (index == 4) {
          view.Format = DXGI_FORMAT_UNKNOWN;
          view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = 1u,
                         .StructureByteStride = sizeof(float)};
        }
        device->CreateShaderResourceView(sources[index], &view, cpu(index));
      }
      if (high_quality) {
        const D3D12_SHADER_RESOURCE_VIEW_DESC seed_view{.Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Texture2D = {.MipLevels = 1}};
        device->CreateShaderResourceView(active_amd_workspace->seeds[0][0].texture.Get(), &seed_view, cpu(20));
        auto* contours = active_amd_workspace->budget.resource.Get();
        const D3D12_SHADER_RESOURCE_VIEW_DESC contour_view{.Format = DXGI_FORMAT_R32_TYPELESS,
            .ViewDimension = D3D12_SRV_DIMENSION_BUFFER, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Buffer = {.NumElements = static_cast<uint32_t>(contours->GetDesc().Width / sizeof(uint32_t)),
                       .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
        device->CreateShaderResourceView(contours, &contour_view, cpu(21));
      }
      std::array<ID3D12Resource*, 6> destinations{};
      if (mode == 0) destinations[0] = analyzed.texture.Get();
      if (mode == 1 || mode == 6) {
        destinations[1] = output.motion.texture.Get();
        destinations[2] = output.confidence.texture.Get();
      }
      if (mode == 9 || mode == 13 || (mode == 6 && compose_depth)) destinations[4] = output.depth.texture.Get();
      const std::array<DXGI_FORMAT, 6> formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                               DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_UNKNOWN};
      for (uint32_t index = 0; index < destinations.size(); ++index) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = formats[index], .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
        if (index == 3) {
          view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = 64u,
                         .StructureByteStride = sizeof(float)};
        }
        if (index == 5) {
          view.Format = DXGI_FORMAT_R32_TYPELESS;
          view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = 64, .Flags = D3D12_BUFFER_UAV_FLAG_RAW};
        }
        device->CreateUnorderedAccessView(destinations[index], nullptr, &view, cpu(24 + index));
      }
      bind_pipeline(high_quality ? active_amd_workspace : nullptr);
    };
    if (use_amd_motion) {
      analyzed.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(0, 0);
      input.commands->Dispatch((analysis_width + 7) / 8, (analysis_height + 7) / 8, 1);
      analyzed.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      analyzed_previous.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      output.vectors.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const FfxOpticalflowDispatchDescription dispatch{.commandList = ffxGetCommandListDX12(input.commands),
                                                       .color = ffxGetResourceDX12(analyzed.texture.Get(), ffxGetResourceDescriptionDX12(analyzed.texture.Get()), L"Nexus source analysis", FFX_RESOURCE_STATE_COMPUTE_READ),
                                                       .opticalFlowVector = ffxGetResourceDX12(output.vectors.texture.Get(), ffxGetResourceDescriptionDX12(output.vectors.texture.Get()), L"Nexus AMD flow", FFX_RESOURCE_STATE_UNORDERED_ACCESS),
                                                       .opticalFlowSCD = ffxGetResourceDX12(scene_change.texture.Get(), ffxGetResourceDescriptionDX12(scene_change.texture.Get()), L"Nexus AMD cut", FFX_RESOURCE_STATE_UNORDERED_ACCESS),
                                                       .reset = reset || flow_sequence + 1 != input.source_sequence,
                                                       .backbufferTransferFunction = static_cast<int>(transfer_function),
                                                       .minMaxLuminance = {input.minimum_luminance, input.maximum_luminance}};
      if (ffxOpticalflowContextDispatch(&amd_motion->optical_flow, &dispatch) != FFX_OK) return Result::FAILED;
      if (flow_sequence + 1 != input.source_sequence) flow_sources = 0;
      ++flow_sources;
      flow_sequence = input.source_sequence;
      output.vectors.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    if (allow_estimation && !same_source) {
      ++dispatched_sources;
    }
    if (!same_source || supplied_motion) {
      output.motion.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      output.confidence.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    bool ready = false;
    if (use_nvof) {
      if (!nvof_motion->Record(input, NvofConstants(input, visible), format,
                               output.motion.texture.Get(), output.confidence.texture.Get(), &ready)) return Result::FAILED;
    } else if (supplied_motion || use_amd_motion) {
      ready = (supplied_motion ? native_ready : flow_sources > 6);
      constants.warmed = ready ? 1u : 0u;
      if (amd_requested && ready) {
        const bool resources_ready = AmdFlowResourcesReady(input);
        if (visible != previous_visible || input.color_space != previous_color_space) {
          amd_flow.fallback = AmdFlowFallback::SOURCE_CHANGED;
        } else if (cropped && !SupportsAmdFlowCrop(amd_flow.grid, {width, height}, {input.visible_width, input.visible_height})) {
          amd_flow.fallback = AmdFlowFallback::UNSUPPORTED_GEOMETRY;
        } else {
          const auto plan = (amd_workspace != nullptr ? amd_workspace->plan
                                                     : PlanAmdFlow(amd_flow.grid, {depth_width, depth_height}));
          amd_flow.fallback = plan.fallback;
          if (amd_flow.fallback == AmdFlowFallback::NONE && !asynchronous_receipt && !FitsFixedAmdFlowBudget(plan)) {
            amd_flow.fallback = AmdFlowFallback::WORK_BUDGET;
          }
          if (amd_flow.fallback == AmdFlowFallback::NONE && amd_setup_failure != AmdFlowFallback::NONE) {
            amd_flow.fallback = amd_setup_failure;
          }
          if (amd_flow.fallback == AmdFlowFallback::NONE && !resources_ready) {
            amd_flow.fallback = AmdFlowFallback::RESOURCES_UNAVAILABLE;
          }
          if (amd_flow.fallback == AmdFlowFallback::NONE && amd_workspace == nullptr) {
            if (asynchronous_receipt || amd_preparation != nullptr) {
              if (amd_preparation == nullptr) {
                amd_preparation = AmdFlowPreparation::Start(device.Get(), plan);
              }
              if (amd_preparation == nullptr) {
                amd_setup_failure = AmdFlowFallback::RESOURCES_UNAVAILABLE;
              } else if (amd_preparation->complete.load(std::memory_order_acquire)) {
                amd_setup_failure = amd_preparation->fallback;
                if (amd_setup_failure == AmdFlowFallback::NONE) {
                  amd_workspace = std::move(amd_preparation->workspace);
                }
                amd_preparation.reset();
              } else {
                amd_flow.fallback = AmdFlowFallback::SHADERS_PREPARING;
              }
            } else {
              auto workspace = std::unique_ptr<AmdFlowWorkspace>(new (std::nothrow) AmdFlowWorkspace{});
              amd_setup_failure = AmdFlowFallback::RESOURCES_UNAVAILABLE;
              if (workspace != nullptr) {
                workspace->plan = plan;
                amd_setup_failure = workspace->Initialize(device.Get());
                if (amd_setup_failure == AmdFlowFallback::NONE) amd_workspace = std::move(workspace);
              }
            }
            if (amd_setup_failure == AmdFlowFallback::RESOURCES_UNAVAILABLE) {
              amd_retry_frame = {input.source_generation, input.source_sequence};
            }
            if (amd_setup_failure != AmdFlowFallback::NONE) {
              amd_flow.fallback = amd_setup_failure;
            }
          }
        }
        const bool record_high = amd_flow.fallback == AmdFlowFallback::NONE;
        if (record_high) amd_flow.actual = (asynchronous_receipt ? AmdFlowRefinement::PENDING : AmdFlowRefinement::HIGH);
        if (resources_ready) {
          const auto restart_limit = (record_high && asynchronous_receipt ? amd_workspace->plan.restart_limit : 0u);
          amd_flow.product_id = flow_status.Begin(device.Get(), amd_flow, restart_limit);
          if (amd_flow.product_id == 0) amd_retry_frame = {input.source_generation, input.source_sequence};
        }
        if (record_high && amd_flow.product_id != 0) {
          active_amd_workspace = amd_workspace.get();
          active_amd_workspace->Record(device.Get(), input, descriptor_size, {depth_width, depth_height},
                                       analyzed.texture.Get(), analyzed_previous.texture.Get(), scene_change.texture.Get(),
                                       current.texture.Get(), previous.texture.Get(), visible, native_depth_view, asynchronous_receipt);
        } else if (record_high) {
          // Reserve the completion before recording HQ so the fallback tier
          // remains knowable even if the status allocation fails.
          amd_flow.actual = AmdFlowRefinement::STANDARD;
          amd_flow.fallback = AmdFlowFallback::RESOURCES_UNAVAILABLE;
        }
      }
      if (compose_depth) output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(supplied_motion ? 6u : 1u, 1);
      if (active_amd_workspace != nullptr && asynchronous_receipt) {
        active_amd_workspace->DispatchPlannedGuides(input.commands, {depth_width, depth_height},
                                                    output.motion.texture.Get(), output.confidence.texture.Get(),
                                                    input.native_depth != nullptr);
      } else {
        input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      }
      if (amd_requested) {
        if (amd_flow.product_id != 0) {
          scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_COPY_SOURCE);
          const D3D12_TEXTURE_COPY_LOCATION source{.pResource = scene_change.texture.Get(),
              .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
          const D3D12_TEXTURE_COPY_LOCATION target{.pResource = flow_status.readback.Get(),
              .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
              .PlacedFootprint = {.Footprint = {.Format = DXGI_FORMAT_R32_UINT, .Width = 1, .Height = 1,
                  .Depth = 1, .RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
          const D3D12_BOX history_bits{1, 0, 0, 2, 1, 1};
          input.commands->CopyTextureRegion(&target, 0, 0, 0, &source, &history_bits);
          scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          if (active_amd_workspace != nullptr && asynchronous_receipt) {
            input.commands->CopyBufferRegion(flow_status.readback.Get(), AmdFlowStatusSlot::SEARCH_WORK_OFFSET,
                                             active_amd_workspace->budget.resource.Get(), 0,
                                             AmdFlowStatusSlot::SEARCH_WORK_BYTES);
            active_amd_workspace->CopyGuideWork(input.commands, flow_status.readback.Get());
          }
        } else if (!ready) {
          amd_flow.write_status = AmdFlowWriteStatus::WARMING;
        }
      }
    }
    constants.warmed = ready ? 1u : 0u;
    if (!same_source || supplied_motion) {
      output.motion.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      output.confidence.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    const bool native_depth_ready = normalize_native_depth && native_depth != nullptr;
    if (compose_depth) {
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else if (plane_ready || native_depth_ready) {
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(plane_ready ? 13u : 9u, 5);
      input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    const bool depth_ready = native_depth_ready || plane_ready;
    if (same_source) {
      // Merge the two submitted views without copying the retained field
      // or advancing the color, flow and camera histories a second time.
      *result = receipts[previous_slot];
      if (ready) {
        result->result = Result::READY;
        result->motion_ready = true;
        result->motion = output.motion.texture.Get();
        result->confidence = output.confidence.texture.Get();
      }
      if (depth_ready) {
        result->depth_ready = true;
        result->depth = output.depth.texture.Get();
      }
      if (motion_source && result->motion_ready) *motion_source = ready ? MotionSourceDx12::NATIVE : previous_motion_source;
      if (flow_receipt && !ready) *flow_receipt = outputs[previous_slot].amd_flow;
      supplement = {.slot = input.slot, .guides = *result,
          .jitter = jitter_known ? std::optional(std::array{input.native_jitter_u, input.native_jitter_v}) : std::nullopt,
          .depth = depth_ready};
      return result->result;
    }
    if (allow_estimation && camera_gather != nullptr) {
      const auto index = input.slot % camera::D3D12Gather::SLOT_COUNT;
      auto& sample = camera_samples[index];
      if (sample.frame.sequence != 0 && camera_gather->Read(index, sample.frame, nullptr) != camera::Readback::PENDING) {
        sample = {};
      }
      using Depth = CameraSampleDepthDx12;
      const CameraSampleFrameDx12 current_camera_input{
          .epoch = input.source_generation, .sequence = input.source_sequence,
          .visible_x = (cropped ? input.visible_x : 0u), .visible_y = (cropped ? input.visible_y : 0u),
          .visible_width = (cropped ? input.visible_width : width), .visible_height = (cropped ? input.visible_height : height),
          .depth = (native_depth_ready ? Depth::NATIVE_DEVICE : Depth::UNAVAILABLE),
          .native_depth_inverted = native_depth_ready && input.native_depth_inverted,
          .jitter_known = jitter_known, .motion_is_unjittered = native_motion != nullptr,
          .raster_jitter_u = (jitter_known ? input.native_jitter_u : 0.f),
          .raster_jitter_v = (jitter_known ? input.native_jitter_v : 0.f)};
      const bool same_visible = current_camera_input.visible_x == previous_camera_input.visible_x
          && current_camera_input.visible_y == previous_camera_input.visible_y
          && current_camera_input.visible_width == previous_camera_input.visible_width
          && current_camera_input.visible_height == previous_camera_input.visible_height;
      const bool compatible_jitter = current_camera_input.jitter_known == previous_camera_input.jitter_known;
      if (reset || !same_visible || !compatible_jitter) {
        camera_tracker->Reset();
      }
      if (!reset && same_visible && compatible_jitter && ready && current_camera_input.depth != Depth::UNAVAILABLE
          && previous_slot != input.slot
          && previous_camera_input.depth != Depth::UNAVAILABLE && sample.frame.sequence == 0) {
        const std::array current_jitter{current_camera_input.raster_jitter_u, current_camera_input.raster_jitter_v};
        const std::array previous_jitter_uv{previous_camera_input.raster_jitter_u, previous_camera_input.raster_jitter_v};
        const camera::GatherConstants gather_constants{
            .current_visible = visible, .previous_visible = visible,
            .transfer_function = transfer_function, .previous_transfer_function = previous_camera_transfer,
            .current_depth_is_estimated = current_camera_input.depth == Depth::ESTIMATED_RELATIVE_INVERSE,
            .previous_depth_is_estimated = previous_camera_input.depth == Depth::ESTIMATED_RELATIVE_INVERSE,
            .current_raster_jitter_uv = current_jitter, .previous_raster_jitter_uv = previous_jitter_uv,
            .motion_to_raster_uv = (current_camera_input.motion_is_unjittered
                ? std::array{previous_jitter_uv[0] - current_jitter[0], previous_jitter_uv[1] - current_jitter[1]}
                : std::array{0.f, 0.f})};
        const auto current_frame = camera::SampleFrameId(current_camera_input);
        bool resource_mismatch = false;
        if (camera_gather->Record(index, input.commands,
                {.previous = previous_camera_input, .current = current_camera_input, .constants = gather_constants,
                 .motion = {output.motion.texture.Get()}, .current_depth = {output.depth.texture.Get()},
                 .previous_depth = {outputs[previous_slot].depth.texture.Get()}, .confidence = {output.confidence.texture.Get()},
                 .current_color = {current.texture.Get()}, .previous_color = {source_color[previous_source].texture.Get()}},
                &resource_mismatch)) {
          sample = {.frame = current_frame, .x = current_camera_input.visible_x, .y = current_camera_input.visible_y,
                    .width = current_camera_input.visible_width, .height = current_camera_input.visible_height,
                    .contains_estimated_depth = gather_constants.current_depth_is_estimated != 0
                        || gather_constants.previous_depth_is_estimated != 0};
        } else if (resource_mismatch) {
          camera_resource_mismatch = current_frame;
        }
      }
      previous_camera_input = current_camera_input;
      previous_camera_transfer = transfer_function;
    }
    prior_jitter = previous_jitter;
    previous_source_reset = source_reset;
    previous_native_depth = native_depth_ready;
    previous_jitter = (jitter_known ? std::optional(std::array{input.native_jitter_u, input.native_jitter_v}) : std::nullopt);
    generation = input.source_generation;
    sequence = input.source_sequence;
    if (allow_estimation) {
      nvof_was_used = use_nvof;
    }
    previous_native_only = !allow_estimation;
    native_reference = {};
    previous_source = current_source;
    previous_slot = input.slot;
    previous_visible = visible;
    previous_color_space = input.color_space;
    output.motion_source = (supplied_motion ? MotionSourceDx12::NATIVE
        : use_nvof ? MotionSourceDx12::NV_ESTIMATED
        : use_amd_motion ? MotionSourceDx12::AMD_ESTIMATED : MotionSourceDx12::UNAVAILABLE);
    if (use_amd_motion && standard_analysis_fallback && amd_flow.fallback == AmdFlowFallback::NONE) {
      amd_flow.fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
    }
    previous_motion_source = output.motion_source;
    previous_picture_motion = picture_input || (scene && !native_motion);
    output.amd_flow = amd_flow;
    if (motion_source != nullptr && (ready || (amd_requested && flow_receipt != nullptr))) {
      *motion_source = output.motion_source;
    }
    if (flow_receipt != nullptr) {
      *flow_receipt = output.amd_flow;
    }
    auto* consumer_depth = output.depth.texture.Get();
    *result = {.result = (ready ? Result::READY : Result::WARMING),
        .motion = (allow_estimation || ready ? output.motion.texture.Get() : nullptr),
        .depth = (allow_estimation || depth_ready ? consumer_depth : nullptr),
        .confidence = (allow_estimation || ready ? output.confidence.texture.Get() : nullptr),
        .source_color = current.texture.Get(), .source_generation = generation, .source_sequence = sequence,
        .dispatched_sources = dispatched_sources, .width = depth_width, .height = depth_height,
        .motion_ready = ready, .depth_ready = depth_ready};
    receipts[input.slot] = *result;
    return result->result;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
