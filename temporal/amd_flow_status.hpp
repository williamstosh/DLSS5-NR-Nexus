/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <unordered_map>

#include "../temporal_backend_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

namespace internal {

struct AmdFlowStatusReadback {
  ID3D12Resource* buffer = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t submitted = 0;
};

struct AmdFlowStatusRegistry {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, AmdFlowStatusReadback> slots;
};

inline AmdFlowStatusRegistry& FlowStatusRegistry() {
  static AmdFlowStatusRegistry registry;
  return registry;
}

}  // namespace internal

struct AmdFlowStatusSlot {
  Microsoft::WRL::ComPtr<ID3D12Resource> readback;
  uint64_t product_id = 0;

  ~AmdFlowStatusSlot() { Invalidate(); }

  void Invalidate() {
    if (product_id == 0) return;
    auto& registry = internal::FlowStatusRegistry();
    const std::unique_lock lock(registry.mutex);
    registry.slots.erase(product_id);
    product_id = 0;
  }

  // The producer already owns the slot through its existing completion fence.
  // Invalidation precedes any new write, so UI reads see either this product or no evidence.
  uint64_t Begin(ID3D12Device* device) {
    if (readback == nullptr) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                       .Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, .Height = 1,
                                       .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0},
                                       .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return 0;
    }
    static std::atomic_uint64_t next_id{0};
    try {
      auto& registry = internal::FlowStatusRegistry();
      const std::unique_lock lock(registry.mutex);
      const uint64_t id = next_id.fetch_add(1, std::memory_order_relaxed) + 1;
      registry.slots.emplace(id, internal::AmdFlowStatusReadback{.buffer = readback.Get()});
      product_id = id;
    } catch (const std::bad_alloc&) {
      return 0;
    }
    return product_id;
  }

  void Commit(const SubmittedDx12& submission) {
    if (product_id == 0) return;
    auto& registry = internal::FlowStatusRegistry();
    const std::unique_lock lock(registry.mutex);
    auto& slot = registry.slots.at(product_id);
    if (slot.fence != nullptr) return;
    slot.fence = submission.fence;
    slot.submitted = submission.value;
  }
};

inline AmdFlowWriteStatus ReadAmdFlowWriteStatus(uint64_t product_id) {
  if (product_id == 0) return AmdFlowWriteStatus::UNKNOWN;
  auto& registry = internal::FlowStatusRegistry();
  const std::shared_lock lock(registry.mutex, std::try_to_lock);
  if (!lock.owns_lock()) return AmdFlowWriteStatus::UNKNOWN;
  const auto found = registry.slots.find(product_id);
  if (found == registry.slots.end() || found->second.fence == nullptr) return AmdFlowWriteStatus::UNKNOWN;
  const auto& slot = found->second;
  const auto completed = slot.fence->GetCompletedValue();
  if (completed == UINT64_MAX || completed < slot.submitted) return AmdFlowWriteStatus::UNKNOWN;
  void* mapped = nullptr;
  const D3D12_RANGE read{0, sizeof(uint32_t)};
  if (FAILED(slot.buffer->Map(0, &read, &mapped))) return AmdFlowWriteStatus::UNKNOWN;
  const uint32_t cut = *static_cast<const uint32_t*>(mapped);
  const D3D12_RANGE written{0, 0};
  slot.buffer->Unmap(0, &written);
  return ((cut & 0x0fu) == 0 ? AmdFlowWriteStatus::WRITTEN : AmdFlowWriteStatus::SCENE_CHANGE);
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
