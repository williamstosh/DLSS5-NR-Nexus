/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <utility>

#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::hdr {

// Independent of NR's pass timers. Each output has its own queue clock.
// Only consume a previous sample when both its submission and its Present
// succeeded. This never signals a separate fence or waits on the CPU.
class FrameTimer {
  struct Sample {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
    uint64_t generation = 0;
    bool accepted = false;
  };

  static constexpr UINT SLOT_COUNT = 2 * (DXGI_MAX_SWAP_CHAIN_BUFFERS + 1);
  std::array<Sample, SLOT_COUNT> samples_;
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> queries_;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
  uint64_t frequency_ = 0;
  UINT current_ = SLOT_COUNT;
  bool initialized_ = false;

 public:
  void Begin(ID3D12Device* device, const temporal_backend::VideoFrameDx12& frame) noexcept {
    current_ = SLOT_COUNT;
    if (frame.slot >= SLOT_COUNT) return;
    if (!initialized_) {
      initialized_ = true;
      constexpr D3D12_QUERY_HEAP_DESC desc{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = 2 * SLOT_COUNT};
      constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
      constexpr D3D12_RESOURCE_DESC buffer{
          .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 2 * SLOT_COUNT * sizeof(uint64_t), .Height = 1,
          .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      if (FAILED(frame.queue->GetTimestampFrequency(&frequency_)) || !frequency_
          || FAILED(device->CreateQueryHeap(&desc, IID_PPV_ARGS(&queries_)))
          || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                     nullptr, IID_PPV_ARGS(&readback_)))) return;
    }
    if (!readback_) return;
    auto& sample = samples_[frame.slot];
    if (sample.fence && sample.fence->GetCompletedValue() < sample.value) return;
    current_ = frame.slot;
    frame.commands->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * current_);
  }

  float End(ID3D12GraphicsCommandList* commands, uint64_t generation) noexcept {
    if (current_ == SLOT_COUNT) return -1.f;
    auto& sample = samples_[current_];
    const auto index = 2 * current_;
    const auto offset = sizeof(uint64_t) * index;
    float elapsed = -1.f;
    if (sample.accepted && sample.generation == generation && sample.fence
        && sample.fence->GetCompletedValue() != UINT64_MAX) {
      const D3D12_RANGE range{offset, offset + 2 * sizeof(uint64_t)};
      void* mapped = nullptr;
      if (SUCCEEDED(readback_->Map(0, &range, &mapped))) {
        const auto* values = static_cast<const uint64_t*>(mapped) + index;
        if (values[1] >= values[0]) {
          elapsed = static_cast<float>(1000.0 * double(values[1] - values[0]) / double(frequency_));
        }
        constexpr D3D12_RANGE written{0, 0};
        readback_->Unmap(0, &written);
      }
    }
    sample = {.generation = generation};
    commands->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index + 1);
    commands->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index, 2, readback_.Get(), offset);
    return elapsed;
  }

  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept {
    if (current_ == SLOT_COUNT) return;
    auto& sample = samples_[current_];
    sample.fence = fence;
    sample.value = value;
  }

  void Presented(bool accepted) noexcept {
    if (current_ == SLOT_COUNT) return;
    samples_[std::exchange(current_, SLOT_COUNT)].accepted = accepted;
  }
};

}  // namespace renodx::addons::dlss5::hdr
