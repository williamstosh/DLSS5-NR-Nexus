/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::vfg {

// Offline image evidence for a captured phase and its two source frames.
class EndpointComparison {
  // DEV traces fingerprint the same RGB sample positions across displayed phases.
#if defined(NR_NEXUS_DEV_CONTROL)
  static constexpr uint32_t WITNESS_WORDS = 128;
#else
  static constexpr uint32_t WITNESS_WORDS = 0;
#endif
  static constexpr size_t RESULT_BYTES = (1 + WITNESS_WORDS) * sizeof(uint32_t);

 public:
  EndpointComparison() = default;
  EndpointComparison(const EndpointComparison&) = delete;
  EndpointComparison& operator=(const EndpointComparison&) = delete;

  [[nodiscard]] HRESULT Initialize(ID3D12Device* device, uint32_t width, uint32_t height,
                                   uint32_t row_pitch, DXGI_FORMAT format) noexcept {
    if (state_.device != nullptr) return E_UNEXPECTED;
    if (device == nullptr || width == 0 || height == 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || row_pitch < width * 4 || row_pitch % 4 != 0) {
      return E_INVALIDARG;
    }
    const uint64_t visible_bytes = uint64_t{row_pitch} * (height - 1) + uint64_t{width} * 4;
    if (visible_bytes > UINT32_MAX) return E_INVALIDARG;
    uint32_t rgb_mask = 0;
    switch (format) {
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
        rgb_mask = 0x00ffffffu;
        break;
      case DXGI_FORMAT_R10G10B10A2_UNORM:
        rgb_mask = 0x3fffffffu;
        break;
      default: return DXGI_ERROR_UNSUPPORTED;
    }

    // The sample pass can only prove differences. The full pass tests every
    // visible pixel for each endpoint that a sample could not rule out.
    constexpr char shader[] = R"(
cbuffer Geometry : register(b0) {
  uint Width;
  uint Height;
  uint RowPitch;
  uint RgbMask;
};
ByteAddressBuffer Previous : register(t0);
ByteAddressBuffer Current : register(t1);
ByteAddressBuffer Generated : register(t2);
RWByteAddressBuffer Flags : register(u0);
#if SAMPLE_ONLY
RWByteAddressBuffer FullDispatch : register(u1);
#else
groupshared uint KnownDifferences;
#endif

groupshared uint LaneDifferences[128];

uint ComparePixel(uint address, uint known) {
  const uint pixel = Generated.Load(address) & RgbMask;
  uint differences = 0;
  [branch] if ((known & 1u) == 0) {
    differences |= ((Previous.Load(address) & RgbMask) != pixel) ? 1u : 0u;
  }
  [branch] if ((known & 2u) == 0) {
    differences |= ((Current.Load(address) & RgbMask) != pixel) ? 2u : 0u;
  }
  return differences;
}

[numthreads(16, 8, 1)]
void CompareEndpoints(uint3 local : SV_GroupThreadID, uint3 pixel_thread : SV_DispatchThreadID,
                      uint lane : SV_GroupIndex) {
  uint differences = 0;
#if SAMPLE_ONLY
    const uint x = (2 * local.x + 1) * Width / 32;
    const uint y = (2 * local.y + 1) * Height / 16;
    differences = ComparePixel(y * RowPitch + x * 4, 0);
#if CAPTURE_WITNESS
    Flags.Store(8 + 4 * lane, Generated.Load(y * RowPitch + x * 4) & RgbMask);
#endif
#else
    if (lane == 0) {
      KnownDifferences = Flags.Load(0);
    }
    GroupMemoryBarrierWithGroupSync();
    const uint known = KnownDifferences;
    const uint x = pixel_thread.x * 4;
    const uint y = pixel_thread.y;
    if (y < Height && x < Width) {
      const uint address = y * RowPitch + x * 4;
      if (Width - x >= 4) {
        const uint4 packed = Generated.Load4(address) & RgbMask;
        [branch] if ((known & 1u) == 0) {
          differences |= any((Previous.Load4(address) & RgbMask) != packed) ? 1u : 0u;
        }
        [branch] if ((known & 2u) == 0) {
          differences |= any((Current.Load4(address) & RgbMask) != packed) ? 2u : 0u;
        }
      } else {
        for (uint offset = 0; offset < Width - x; ++offset) {
          differences |= ComparePixel(address + offset * 4, known);
        }
      }
    }
#endif

  LaneDifferences[lane] = differences;
  [unroll] for (uint stride = 32; stride >= 2; stride /= 4) {
    GroupMemoryBarrierWithGroupSync();
    if (lane < stride) {
      LaneDifferences[lane] |= LaneDifferences[lane + stride]
                             | LaneDifferences[lane + stride * 2]
                             | LaneDifferences[lane + stride * 3];
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (lane == 0) {
    const uint mask = LaneDifferences[0] | LaneDifferences[1];
#if SAMPLE_ONLY
      // Keep the sample decision immutable while full groups update the result.
      Flags.Store2(0, uint2(mask, mask));
      FullDispatch.Store3(0, uint3(mask == 3 ? 0 : (Width + 63) / 64, (Height + 7) / 8, 1));
#else
    if (mask != 0) {
      uint ignored;
      Flags.InterlockedOr(4, mask, ignored);
    }
#endif
  }
}
)";
    const D3D12_ROOT_PARAMETER parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {.Num32BitValues = 4}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV, .Descriptor = {.ShaderRegister = 0}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV, .Descriptor = {.ShaderRegister = 1}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV, .Descriptor = {.ShaderRegister = 2}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV, .Descriptor = {.ShaderRegister = 0}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV, .Descriptor = {.ShaderRegister = 1}},
    };
    const D3D12_ROOT_SIGNATURE_DESC signature_desc{.NumParameters = 6, .pParameters = parameters};
    Microsoft::WRL::ComPtr<ID3DBlob> signature;
    auto hr = D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr);
    if (FAILED(hr)) return hr;

    State next;
    hr = device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&next.root));
    if (FAILED(hr)) return hr;
    const auto create_pipeline = [&](const char* sample_only, ID3D12PipelineState** pipeline) {
      const D3D_SHADER_MACRO definitions[]{{"SAMPLE_ONLY", sample_only},
          {"CAPTURE_WITNESS", WITNESS_WORDS ? "1" : "0"}, {nullptr, nullptr}};
      Microsoft::WRL::ComPtr<ID3DBlob> compute;
      const auto compiled = D3DCompile(shader, sizeof(shader) - 1, "vfg_endpoint", definitions, nullptr,
                                       "CompareEndpoints", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &compute, nullptr);
      if (FAILED(compiled)) return compiled;
      const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{.pRootSignature = next.root.Get(),
                                                           .CS = {compute->GetBufferPointer(), compute->GetBufferSize()}};
      return device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(pipeline));
    };
    hr = create_pipeline("1", next.sample_pipeline.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = create_pipeline("0", next.full_pipeline.GetAddressOf());
    if (FAILED(hr)) return hr;
    const D3D12_INDIRECT_ARGUMENT_DESC dispatch_argument{.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH};
    const D3D12_COMMAND_SIGNATURE_DESC dispatch_signature{
        .ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS), .NumArgumentDescs = 1, .pArgumentDescs = &dispatch_argument};
    hr = device->CreateCommandSignature(&dispatch_signature, nullptr, IID_PPV_ARGS(&next.full_dispatch_signature));
    if (FAILED(hr)) return hr;
    constexpr auto queue_type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = queue_type};
    hr = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&next.queue));
    if (FAILED(hr)) return hr;
    next.queue->SetName(L"VFG endpoint comparison");
    hr = device->CreateCommandAllocator(queue_type, IID_PPV_ARGS(&next.allocator));
    if (FAILED(hr)) return hr;
    hr = device->CreateCommandList(0, queue_type, next.allocator.Get(), next.sample_pipeline.Get(), IID_PPV_ARGS(&next.commands));
    if (FAILED(hr)) return hr;
    hr = next.commands->Close();
    if (FAILED(hr)) return hr;
    hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&next.fence));
    if (FAILED(hr)) return hr;

    const auto create_buffer = [&](D3D12_HEAP_TYPE type, uint64_t bytes, D3D12_RESOURCE_FLAGS flags,
                                   D3D12_RESOURCE_STATES initial, ID3D12Resource** resource) {
      const D3D12_HEAP_PROPERTIES heap{.Type = type, .CreationNodeMask = 1, .VisibleNodeMask = 1};
      const D3D12_RESOURCE_DESC buffer_desc{
          .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1, .DepthOrArraySize = 1,
          .MipLevels = 1, .SampleDesc = {.Count = 1}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = flags,
      };
      return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc, initial, nullptr,
                                             IID_PPV_ARGS(resource));
    };
    hr = create_buffer(D3D12_HEAP_TYPE_DEFAULT, sizeof(uint32_t) + RESULT_BYTES, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_COMMON, next.flags.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = create_buffer(D3D12_HEAP_TYPE_DEFAULT, sizeof(D3D12_DISPATCH_ARGUMENTS), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_COMMON, next.full_dispatch.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = create_buffer(D3D12_HEAP_TYPE_READBACK, RESULT_BYTES, D3D12_RESOURCE_FLAG_NONE,
                       D3D12_RESOURCE_STATE_COPY_DEST, next.readback.GetAddressOf());
    if (FAILED(hr)) return hr;

    next.device = device;
    next.width = width;
    next.height = height;
    next.row_pitch = row_pitch;
    next.rgb_mask = rgb_mask;
    next.visible_bytes = visible_bytes;
    state_ = std::move(next);
    return S_OK;
  }

  // Call serially on the generation worker. All three producers must have
  // completed, with the buffers in COMMON. If the completed producer's signal
  // is still propagating, keep its fence and the read-only buffers alive until retirement.
  [[nodiscard]] HRESULT Begin(ID3D12Resource* previous, ID3D12Resource* current, ID3D12Resource* generated,
                              ID3D12Fence* producer_fence = nullptr, uint64_t producer_value = 0) noexcept {
    auto& state = state_;
    if (state.device == nullptr || state.pending || state.fence_value == UINT64_MAX - 1) return E_UNEXPECTED;
    if (producer_fence != nullptr && (producer_value == 0 || producer_value == UINT64_MAX)) return E_INVALIDARG;
    for (auto* source : {previous, current, generated}) {
      if (source == nullptr) return E_INVALIDARG;
      const auto desc = source->GetDesc();
      if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || desc.Width < state.visible_bytes
          || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0 || source->GetGPUVirtualAddress() == 0) {
        return E_INVALIDARG;
      }
    }
    auto hr = state.allocator->Reset();
    if (FAILED(hr)) return hr;
    auto* commands = state.commands.Get();
    hr = commands->Reset(state.allocator.Get(), state.sample_pipeline.Get());
    if (FAILED(hr)) return hr;

    const auto transition_buffer = [&](ID3D12Resource* buffer, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after}};
      commands->ResourceBarrier(1, &barrier);
    };
    transition_buffer(state.flags.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition_buffer(state.full_dispatch.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // Buffer SRVs promote from COMMON and decay at batch completion. These
    // reads can overlap the CUDA stream reading the same immutable endpoints.
    commands->SetComputeRootSignature(state.root.Get());
    commands->SetComputeRootShaderResourceView(1, previous->GetGPUVirtualAddress());
    commands->SetComputeRootShaderResourceView(2, current->GetGPUVirtualAddress());
    commands->SetComputeRootShaderResourceView(3, generated->GetGPUVirtualAddress());
    commands->SetComputeRootUnorderedAccessView(4, state.flags->GetGPUVirtualAddress());
    commands->SetComputeRootUnorderedAccessView(5, state.full_dispatch->GetGPUVirtualAddress());
    const uint32_t constants[]{state.width, state.height, state.row_pitch, state.rgb_mask};
    commands->SetComputeRoot32BitConstants(0, 4, constants, 0);
    commands->Dispatch(1, 1, 1);
    const D3D12_RESOURCE_BARRIER sample_ready{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {state.flags.Get()}};
    commands->ResourceBarrier(1, &sample_ready);
    // Comparing both unequal endpoints needs no full-grid dispatch. In the
    // other cases, the GPU still checks every unresolved pixel.
    transition_buffer(state.full_dispatch.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    commands->SetPipelineState(state.full_pipeline.Get());
    commands->ExecuteIndirect(state.full_dispatch_signature.Get(), 1, state.full_dispatch.Get(), 0, nullptr, 0);
    transition_buffer(state.full_dispatch.Get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COMMON);
    transition_buffer(state.flags.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->CopyBufferRegion(state.readback.Get(), 0, state.flags.Get(), sizeof(uint32_t), RESULT_BYTES);
    hr = commands->Close();
    if (FAILED(hr)) return hr;

    if (producer_fence != nullptr) {
      hr = state.queue->Wait(producer_fence, producer_value);
      if (FAILED(hr)) return hr;
    }
    ID3D12CommandList* lists[]{commands};
    state.queue->ExecuteCommandLists(1, lists);
    const auto value = ++state.fence_value;
    // A failed signal does not retire the submitted reads. Keep the caller's
    // lease until the queue accepts a fence signal or the device is removed.
    while (FAILED(state.queue->Signal(state.fence.Get(), value))) {
      if (const auto removed = state.device->GetDeviceRemovedReason(); FAILED(removed)) return removed;
      Sleep(1);
    }
    state.pending = true;
    return S_OK;
  }

  // Wait for the reads to retire, even if their result will be discarded.
  [[nodiscard]] HRESULT Retire() noexcept {
    auto& state = state_;
    if (!state.pending) return S_OK;
    const auto value = state.fence_value;
    if (state.fence->GetCompletedValue() < value) {
      // A null event waits on this worker. If registration fails, keep polling
      // the real fence instead of returning while the inputs are in use.
      (void)state.fence->SetEventOnCompletion(value, nullptr);
    }
    uint64_t completed = 0;
    while ((completed = state.fence->GetCompletedValue()) < value) {
      if (const auto removed = state.device->GetDeviceRemovedReason(); FAILED(removed)) {
        state.pending = false;
        return removed;
      }
      Sleep(1);
    }
    state.pending = false;
    if (completed == UINT64_MAX) {
      const auto removed = state.device->GetDeviceRemovedReason();
      return (FAILED(removed) ? removed : DXGI_ERROR_DEVICE_REMOVED);
    }
    return S_OK;
  }

  [[nodiscard]] HRESULT Finish(bool* duplicate_endpoint, uint32_t* observed_differences = nullptr,
                               uint64_t* witness = nullptr, bool* readback_failed = nullptr) noexcept {
    if (readback_failed != nullptr) *readback_failed = false;
    if (duplicate_endpoint == nullptr) return E_POINTER;
    *duplicate_endpoint = false;
    auto& state = state_;
    if (!state.pending) return E_UNEXPECTED;
    if (const auto hr = Retire(); FAILED(hr)) return hr;
    void* mapped = nullptr;
    const D3D12_RANGE reads{0, RESULT_BYTES};
    const auto hr = state.readback->Map(0, &reads, &mapped);
    if (FAILED(hr)) {
      if (readback_failed != nullptr) *readback_failed = true;
      return hr;
    }
    uint32_t differences = 0;
    std::memcpy(&differences, mapped, sizeof(differences));
    if (witness != nullptr && WITNESS_WORDS != 0) {
      const auto* words = static_cast<const uint32_t*>(mapped) + 1;
      uint64_t value = 14695981039346656037ull;
      for (uint32_t i = 0; i < WITNESS_WORDS; ++i) value = (value ^ words[i]) * 1099511628211ull;
      *witness = value;
    }
    const D3D12_RANGE no_writes{0, 0};
    state.readback->Unmap(0, &no_writes);
    // Zero means both endpoints equal I. Three means neither does.
    *duplicate_endpoint = differences == 1 || differences == 2;
    if (observed_differences != nullptr) *observed_differences = differences;
    return S_OK;
  }

  [[nodiscard]] HRESULT Compare(ID3D12Resource* previous, ID3D12Resource* current, ID3D12Resource* generated,
                                bool* duplicate_endpoint) noexcept {
    if (duplicate_endpoint == nullptr) return E_POINTER;
    *duplicate_endpoint = false;
    if (const auto hr = Begin(previous, current, generated); FAILED(hr)) return hr;
    return Finish(duplicate_endpoint);
  }

 private:
  struct State {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> sample_pipeline;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> full_pipeline;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> full_dispatch_signature;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    Microsoft::WRL::ComPtr<ID3D12Resource> flags;
    Microsoft::WRL::ComPtr<ID3D12Resource> full_dispatch;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t row_pitch = 0;
    uint32_t rgb_mask = 0;
    uint64_t visible_bytes = 0;
    uint64_t fence_value = 0;
    bool pending = false;
  };

  State state_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vfg
