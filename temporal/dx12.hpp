/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <FidelityFX/host/backends/dx12/ffx_dx12.h>
#include <FidelityFX/host/ffx_opticalflow.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <memory>
#include <optional>
#include <ranges>
#include <vector>

#include "../temporal_backend_api.hpp"
#include "depth_worker.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

using Microsoft::WRL::ComPtr;
inline constexpr uint32_t DESCRIPTORS_PER_PASS = 32;
inline constexpr uint32_t PASSES_PER_SOURCE = 6;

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

struct Output {
  Surface motion;
  Surface depth;
  Surface confidence;
  Surface vectors;
  Buffer alignment;
  ComPtr<ID3D12Resource> feedback;
  ComPtr<ID3D12Resource> body_readback;
  ComPtr<ID3D12Fence> feedback_fence;
  uint64_t feedback_value = 0, feedback_generation = 0, feedback_sequence = 0;
  std::shared_ptr<Anchor> anchor;
};

struct Context {
  struct Constants {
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
  static_assert(sizeof(Constants) == 144);
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12DescriptorHeap> descriptors;
  std::array<Surface, 2> source_color;
  std::array<Surface, 2> analysis_color;
  Surface scene_change;
  std::array<Output, RING_SIZE> outputs;
  std::array<std::shared_ptr<Anchor>, RING_SIZE> pending_anchors;
  std::shared_ptr<AnchorWorker> anchor_worker;
  std::filesystem::path assets;
  std::vector<uint8_t> scratch;
  FfxInterface backend{};
  FfxOpticalflowContext optical_flow{};
  bool created = false;
  bool depth_history_valid = false;
  bool estimate_depth = true;
  bool normalize_native_depth = false;
  bool body_only = false;
  uint32_t descriptor_size = 0;
  uint32_t width = 0, height = 0, analysis_width = 0, analysis_height = 0, depth_width = 0, depth_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint64_t generation = 0, sequence = 0, dispatched_sources = 0, requested_anchor = 0;
  uint64_t flow_sequence = 0, flow_sources = 0;
  uint64_t feedback_sequence = 0, anchor_floor = 0;
  uint32_t previous_source = 0, previous_slot = 0;
  std::optional<std::array<float, 2>> previous_jitter;
  std::array<OutputDx12, RING_SIZE> receipts{};

  ~Context() {
    if (anchor_worker != nullptr) {
      {
        std::unique_lock lock(anchor_worker->mutex);
        anchor_worker->stopping = true;
      }
      anchor_worker->condition.notify_one();
    }
    if (created) ffxOpticalflowContextDestroy(&optical_flow);
  }

  bool Initialize(const CreateDx12& info) {
    device = info.device;
    width = info.width;
    height = info.height;
    analysis_width = info.analysis_width;
    analysis_height = info.analysis_height;
    format = info.format;
    estimate_depth = info.estimate_depth;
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
    for (auto& analysis : analysis_color) {
      if (!analysis.Create(device.Get(), analysis_width, analysis_height, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) return false;
    }
    scratch.resize(ffxGetScratchMemorySizeDX12(1));
    if (ffxGetInterfaceDX12(&backend, device.Get(), scratch.data(), scratch.size(), 1) != FFX_OK) return false;
    FfxOpticalflowContextDescription description{.backendInterface = backend, .flags = 0, .resolution = {analysis_width, analysis_height}};
    if (ffxOpticalflowContextCreate(&optical_flow, &description) != FFX_OK) return false;
    created = true;
    FfxOpticalflowSharedResourceDescriptions shared{};
    if (ffxOpticalflowGetSharedResourceDescriptions(&optical_flow, &shared) != FFX_OK) return false;
    // FidelityFX updates the scene-cut bit history in place on the ordered estimator queue.
    if (!scene_change.Create(device.Get(), shared.opticalFlowSCD.resourceDescription.width,
                             shared.opticalFlowSCD.resourceDescription.height,
                             ffxGetDX12FormatFromSurfaceFormat(shared.opticalFlowSCD.resourceDescription.format), true)) return false;
    const D3D12_HEAP_PROPERTIES feedback_heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC feedback_desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                            .Width = 32,
                                            .Height = 1,
                                            .DepthOrArraySize = 1,
                                            .MipLevels = 1,
                                            .SampleDesc = {1, 0},
                                            .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    for (auto& output : outputs) {
      if (!output.motion.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16G16_FLOAT, true)
          || ((estimate_depth || normalize_native_depth) && !output.depth.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16_FLOAT, true))
          || !output.confidence.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16_FLOAT, true)
          || !output.vectors.Create(device.Get(), shared.opticalFlowVector.resourceDescription.width,
                                    shared.opticalFlowVector.resourceDescription.height,
                                    ffxGetDX12FormatFromSurfaceFormat(shared.opticalFlowVector.resourceDescription.format), true)
          || !output.alignment.Create(device.Get(), 256)
          || (estimate_depth && FAILED(device->CreateCommittedResource(&feedback_heap, D3D12_HEAP_FLAG_NONE, &feedback_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&output.feedback))))) return false;
    }
    if (info.asset_directory != nullptr) assets = info.asset_directory;
    return true;
  }

  Result Record(const FrameDx12& input, OutputDx12* result) {
    if (input.commands == nullptr || input.color == nullptr || input.slot >= RING_SIZE) return Result::INVALID_INPUT;
    const auto color_description = input.color->GetDesc();
    if (color_description.Width != width || color_description.Height != height || color_description.Format != format) return Result::INVALID_INPUT;
    const bool cropped = input.visible_width != 0 && input.visible_height != 0
                         && input.visible_x < width && input.visible_y < height
                         && input.visible_width <= width - input.visible_x && input.visible_height <= height - input.visible_y;
    const float visible_width = static_cast<float>(cropped ? input.visible_width : width);
    const float visible_height = static_cast<float>(cropped ? input.visible_height : height);
    const std::array<float, 4> visible{visible_width / width, visible_height / height,
                                       (cropped ? static_cast<float>(input.visible_x) / width : 0.f),
                                       (cropped ? static_cast<float>(input.visible_y) / height : 0.f)};
    const uint32_t transfer_function = (input.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 1u
                                        : input.color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709  ? 2u
                                                                                                        : 0u);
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
      const D3D12_UNORDERED_ACCESS_VIEW_DESC body_view{.Format = DXGI_FORMAT_UNKNOWN,
                                                       .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
                                                       .Buffer = {.NumElements = 64, .StructureByteStride = sizeof(float)}};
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
    if (input.source_generation == 0 || input.source_sequence == 0) return Result::INVALID_INPUT;
    if (input.source_generation == generation && input.source_sequence == sequence) {
      for (const auto& receipt : receipts) {
        if (receipt.source_generation == generation && receipt.source_sequence == sequence) {
          *result = receipt;
          return receipt.result;
        }
      }
      return Result::INVALID_INPUT;
    }
    // A jittered motion field needs both offsets before it becomes an
    // unjittered source guide. When metadata is absent, use the visible
    // color pair for this consumer; NR retains its own raw native contract.
    const bool jitter_known = input.native_jitter_known && std::isfinite(input.native_jitter_u)
                              && std::isfinite(input.native_jitter_v);
    auto* native_motion = (!input.motion_includes_jitter || jitter_known ? input.native_motion : nullptr);
    const bool infer_depth = estimate_depth && input.want_estimated_depth && input.native_depth == nullptr;
    if (infer_depth && anchor_worker == nullptr && !assets.empty()) {
      anchor_worker = std::make_shared<AnchorWorker>();
      anchor_worker->device = device;
      anchor_worker->assets = assets;
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                             reinterpret_cast<LPCWSTR>(&AnchorWorkerEntry), &anchor_worker->worker_module)) {
        auto argument = std::make_unique<std::shared_ptr<AnchorWorker>>(anchor_worker);
        if (const auto thread = CreateThread(nullptr, 0, AnchorWorkerEntry, argument.get(), 0, nullptr); thread != nullptr) {
          argument.release();
          CloseHandle(thread);
        } else {
          FreeLibrary(anchor_worker->worker_module);
          anchor_worker->worker_module = nullptr;
          anchor_worker->error = "Depth worker creation failed";
        }
      }
    }
    if (!infer_depth) {
      // Native depth wins without entering the learned model. Keep the
      // motion sequence; its producer did not change here.
      depth_history_valid = false;
      requested_anchor = 0;
    }
    const bool reset = input.reset || generation != input.source_generation || sequence == 0
                       || input.source_sequence != sequence + 1;
    const bool native_ready = !reset && (!input.motion_includes_jitter || previous_jitter.has_value());
    const std::array<float, 2> jitter_delta{
        (native_ready && input.motion_includes_jitter ? input.native_jitter_u - (*previous_jitter)[0] : 0.f),
        (native_ready && input.motion_includes_jitter ? input.native_jitter_v - (*previous_jitter)[1] : 0.f)};
    if (reset) {
      dispatched_sources = flow_sequence = flow_sources = 0;
      depth_history_valid = false;
      requested_anchor = 0;
      feedback_sequence = anchor_floor = 0;
    }
    bool refresh_depth = false;
    for (const auto& prior : outputs) {
      if (!infer_depth || prior.feedback_fence == nullptr || prior.feedback_generation != input.source_generation
          || prior.feedback_sequence <= feedback_sequence) continue;
      const auto completed = prior.feedback_fence->GetCompletedValue();
      if (completed == UINT64_MAX || completed < prior.feedback_value) continue;
      const D3D12_RANGE read{0, 5 * sizeof(float)};
      const D3D12_RANGE unchanged{0, 0};
      float* samples = nullptr;
      if (FAILED(prior.feedback->Map(0, &read, reinterpret_cast<void**>(&samples)))) continue;
      feedback_sequence = prior.feedback_sequence;
      const auto cut_history = static_cast<uint32_t>(samples[4]);
      if (cut_history != 0) {
        // A later readback can still identify the cut on its original source frame.
        const auto distance = static_cast<uint64_t>(std::countr_zero(cut_history));
        if (distance < prior.feedback_sequence && prior.feedback_sequence - distance > anchor_floor) {
          anchor_floor = prior.feedback_sequence - distance;
          depth_history_valid = false;
          refresh_depth = true;
        }
      }
      if ((cut_history & 0x0fu) == 0 && samples[3] < 0.65f && requested_anchor != 0
          && input.source_sequence - requested_anchor >= 5) {
        refresh_depth = true;
      }
      prior.feedback->Unmap(0, &unchanged);
    }
    const auto current_source = 1u - previous_source;
    auto& current = source_color[current_source];
    auto& previous = source_color[previous_source];
    auto& analyzed = analysis_color[current_source];
    auto& analyzed_previous = analysis_color[previous_source];
    auto& output = outputs[input.slot];
    output.anchor.reset();
    output.feedback_fence.Reset();
    output.feedback_value = 0;
    output.feedback_generation = infer_depth ? input.source_generation : 0;
    output.feedback_sequence = input.source_sequence;
    pending_anchors[input.slot].reset();
    current.Transition(input.commands, D3D12_RESOURCE_STATE_COPY_DEST);
    const auto transition_input = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      if (before == after) return;
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                           .Transition = {.pResource = input.color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after}};
      input.commands->ResourceBarrier(1, &barrier);
    };
    transition_input(input.color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    input.commands->CopyResource(current.texture.Get(), input.color);
    transition_input(D3D12_RESOURCE_STATE_COPY_SOURCE, input.color_state);
    current.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    previous.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    std::shared_ptr<Anchor> anchor;
    uint32_t model_width = 0, model_height = 0;
    std::shared_ptr<Anchor> request_anchor;
    if (infer_depth && anchor_worker != nullptr) {
      std::shared_lock lock(anchor_worker->mutex);
      anchor = anchor_worker->completed;
      model_width = anchor_worker->width;
      model_height = anchor_worker->height;
      if (anchor_worker->initialized && !anchor_worker->busy
          && (refresh_depth || requested_anchor == 0 || input.source_sequence - requested_anchor >= 15)) {
        // Slots stay referenced through the producer fence, model inference
        // and the last graphics consumer. No committed resource allocation
        // can serialize a foreground Present while the worker is warming.
        const auto available = std::ranges::find_if(anchor_worker->pool,
                                                    [](const auto& slot) { return slot != nullptr && slot.use_count() == 1; });
        if (available != anchor_worker->pool.end()) {
          request_anchor = *available;
        }
      }
    }
    std::array<ID3D12Resource*, RING_SIZE> chain{};
    uint32_t chain_count = 0;
    if (anchor != nullptr && anchor->generation == input.source_generation && anchor->sequence >= anchor_floor
        && anchor->sequence <= input.source_sequence && input.source_sequence - anchor->sequence < RING_SIZE) {
      for (uint64_t source = input.source_sequence; source > anchor->sequence; --source) {
        if (source == input.source_sequence) {
          chain[chain_count++] = output.motion.texture.Get();
        } else {
          const auto found = std::find_if(receipts.begin(), receipts.end(), [&](const auto& receipt) {
            return receipt.source_generation == input.source_generation && receipt.source_sequence == source && receipt.motion_ready;
          });
          if (found == receipts.end()) {
            anchor.reset();
            break;
          }
          chain[chain_count++] = found->motion;
        }
      }
    } else {
      anchor.reset();
    }
    const bool use_anchor = anchor != nullptr && !reset;
    output.anchor = anchor;
    const float fit_scale = (model_width != 0 && model_height != 0
                                 ? std::min(static_cast<float>(model_width) / visible_width, static_cast<float>(model_height) / visible_height)
                                 : 1.f);
    const float scale_x = (model_width != 0 ? visible_width * fit_scale / model_width : 1.f);
    const float scale_y = (model_height != 0 ? visible_height * fit_scale / model_height : 1.f);
    Constants constants{depth_width, depth_height, analysis_width, analysis_height, 0, 0, transfer_function, depth_history_valid ? 1u : 0u, model_width, model_height, chain_count, use_anchor ? 1u : 0u, scale_x, scale_y, (1.f - scale_x) * 0.5f, (1.f - scale_y) * 0.5f, {input.motion_view_scale_x, input.motion_view_scale_y, input.motion_view_offset_x, input.motion_view_offset_y}, {input.motion_to_uv_x, input.motion_to_uv_y}, native_motion != nullptr ? 1u : 0u, input.native_depth != nullptr ? 1u : 0u, {input.depth_view_scale_x, input.depth_view_scale_y, input.depth_view_offset_x, input.depth_view_offset_y}, {input.native_depth_inverted ? 1u : 0u, std::bit_cast<uint32_t>(jitter_delta[0]), std::bit_cast<uint32_t>(jitter_delta[1]), 0u}, {visible[0], visible[1], visible[2], visible[3]}};
    const auto bind = [&](uint32_t mode, uint32_t page) {
      const auto cpu_start = descriptors->GetCPUDescriptorHandleForHeapStart();
      const auto gpu_start = descriptors->GetGPUDescriptorHandleForHeapStart();
      const auto base = (input.slot * PASSES_PER_SOURCE + page) * DESCRIPTORS_PER_PASS;
      const auto cpu = [&](uint32_t index) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_start.ptr + (base + index) * descriptor_size}; };
      const auto gpu = [&](uint32_t index) { return D3D12_GPU_DESCRIPTOR_HANDLE{gpu_start.ptr + (base + index) * descriptor_size}; };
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
        sources[2] = (native_motion == nullptr ? output.vectors.texture.Get() : nullptr);
        sources[3] = (native_motion == nullptr ? scene_change.texture.Get() : nullptr);
        sources[16] = native_motion;
        sources[17] = input.native_depth;
      }
      if (mode >= 3 && mode <= 5) {
        sources[3] = (native_motion == nullptr ? scene_change.texture.Get() : nullptr);
        sources[4] = (use_anchor ? anchor->output.resource.Get() : nullptr);
        sources[5] = (depth_history_valid ? outputs[previous_slot].depth.texture.Get() : nullptr);
        for (uint32_t index = 0; index < chain_count && use_anchor; ++index) sources[6 + index] = chain[index];
        sources[14] = output.confidence.texture.Get();
        sources[15] = output.motion.texture.Get();
      }
      for (uint32_t index = 0; index < sources.size(); ++index) {
        DXGI_FORMAT source_format = DXGI_FORMAT_R16_FLOAT;
        if (index < 2) {
          source_format = (mode == 1 ? DXGI_FORMAT_R16G16B16A16_FLOAT : format);
        }
        if (index == 2) source_format = DXGI_FORMAT_R16G16_SINT;
        if (index == 3) source_format = DXGI_FORMAT_R32_UINT;
        if (index == 16 || index == 17) source_format = (sources[index] != nullptr ? sources[index]->GetDesc().Format
                                                                    : (index == 16 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R32_FLOAT));
        if (index >= 18) source_format = format;
        if ((index >= 6 && index < 14) || index == 15) source_format = DXGI_FORMAT_R16G16_FLOAT;
        D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = source_format,
                                             .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                             .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                             .Texture2D = {.MipLevels = 1}};
        if (index == 4) {
          view.Format = DXGI_FORMAT_UNKNOWN;
          view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = (use_anchor ? model_width * model_height : 1u), .StructureByteStride = sizeof(float)};
        }
        device->CreateShaderResourceView(sources[index], &view, cpu(index));
      }
      std::array<ID3D12Resource*, 6> destinations{};
      if (mode == 0) destinations[0] = analyzed.texture.Get();
      if (mode == 1 || mode == 6) {
        destinations[1] = output.motion.texture.Get();
        destinations[2] = output.confidence.texture.Get();
      }
      if (mode == 2) destinations[3] = pending_anchors[input.slot]->input.resource.Get();
      if (mode == 3 || mode == 9) destinations[4] = output.depth.texture.Get();
      if (mode >= 3 && mode <= 5) destinations[5] = output.alignment.resource.Get();
      const std::array<DXGI_FORMAT, 6> formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                               DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_UNKNOWN};
      for (uint32_t index = 0; index < destinations.size(); ++index) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = formats[index], .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
        if (index == 3 || index == 5) {
          view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = (index == 3 && model_width != 0 ? model_width * model_height * 3 : 64u),
                         .StructureByteStride = sizeof(float)};
        }
        device->CreateUnorderedAccessView(destinations[index], nullptr, &view, cpu(24 + index));
      }
      ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
      input.commands->SetDescriptorHeaps(1, heaps);
      input.commands->SetComputeRootSignature(root.Get());
      input.commands->SetPipelineState(pipeline.Get());
      constants.mode = mode;
      constants.width = depth_width;
      constants.height = depth_height;
      input.commands->SetComputeRoot32BitConstants(0, 36, &constants, 0);
      input.commands->SetComputeRootDescriptorTable(1, gpu(0));
      input.commands->SetComputeRootDescriptorTable(2, gpu(24));
    };
    const auto uav_barrier = [&](ID3D12Resource* resource) {
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = resource}};
      input.commands->ResourceBarrier(1, &barrier);
    };
    if (native_motion == nullptr) {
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
      if (ffxOpticalflowContextDispatch(&optical_flow, &dispatch) != FFX_OK) return Result::FAILED;
      if (flow_sequence + 1 != input.source_sequence) flow_sources = 0;
      ++flow_sources;
      flow_sequence = input.source_sequence;
      output.vectors.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    ++dispatched_sources;
    output.motion.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    output.confidence.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const bool ready = (native_motion != nullptr ? native_ready : flow_sources > 6);
    constants.warmed = ready ? 1u : 0u;
    bind(native_motion != nullptr ? 6u : 1u, 1);
    input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
    output.motion.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    output.confidence.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (request_anchor != nullptr) {
      request_anchor->generation = input.source_generation;
      request_anchor->sequence = input.source_sequence;
      request_anchor->producer_fence.Reset();
      request_anchor->producer_value = 0;
      pending_anchors[input.slot] = std::move(request_anchor);
      bind(2, 2);
      input.commands->Dispatch((model_width + 7) / 8, (model_height + 7) / 8, 1);
      uav_barrier(pending_anchors[input.slot]->input.resource.Get());
      requested_anchor = input.source_sequence;
    }
    if (infer_depth) {
      // Alignment is fit on the GPU from overlapping, visible surfaces and then
      // robustly reweighted. No per-frame image or statistic is read by the CPU.
      // Use the same reduction kernel for the first anchor; with no valid old
      // history its defined result is identity, not an uninitialized UAV.
      bind(4, 3);
      input.commands->Dispatch(1, 1, 1);
      uav_barrier(output.alignment.resource.Get());
      if (use_anchor && depth_history_valid) {
        bind(5, 4);
        input.commands->Dispatch(1, 1, 1);
        uav_barrier(output.alignment.resource.Get());
      }
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(3, 5);
      input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      depth_history_valid = ready && (depth_history_valid || use_anchor);
      if (output.feedback != nullptr) {
        D3D12_RESOURCE_BARRIER copy_point{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                          .Transition = {.pResource = output.alignment.resource.Get(), .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
        input.commands->ResourceBarrier(1, &copy_point);
        input.commands->CopyBufferRegion(output.feedback.Get(), 0, output.alignment.resource.Get(), 0, 5 * sizeof(float));
        std::swap(copy_point.Transition.StateBefore, copy_point.Transition.StateAfter);
        input.commands->ResourceBarrier(1, &copy_point);
      }
    }
    if (normalize_native_depth && input.native_depth != nullptr) {
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(9, 5);
      input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    previous_jitter = (jitter_known ? std::optional(std::array{input.native_jitter_u, input.native_jitter_v}) : std::nullopt);
    generation = input.source_generation;
    sequence = input.source_sequence;
    previous_source = current_source;
    previous_slot = input.slot;
    *result = {.result = (ready ? Result::READY : Result::WARMING), .motion = output.motion.texture.Get(), .depth = output.depth.texture.Get(), .confidence = output.confidence.texture.Get(), .source_color = current.texture.Get(), .source_generation = generation, .source_sequence = sequence, .dispatched_sources = dispatched_sources, .width = depth_width, .height = depth_height, .motion_ready = ready, .depth_ready = depth_history_valid || (normalize_native_depth && input.native_depth != nullptr)};
    receipts[input.slot] = *result;
    return result->result;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
