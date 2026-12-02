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
  AmdFlowCompletionDx12 provisional;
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
  // The cut texture starts at byte zero and occupies the first pitched row.
  static constexpr uint32_t RESTART_REQUESTS_OFFSET = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
  static constexpr uint32_t FALLBACK_FLAG_OFFSET = RESTART_REQUESTS_OFFSET + sizeof(uint32_t);
  static constexpr uint32_t GUIDE_TAPS_OFFSET = FALLBACK_FLAG_OFFSET + sizeof(uint32_t);
  static constexpr uint32_t GUIDE_REVISITS_OFFSET = GUIDE_TAPS_OFFSET + sizeof(uint32_t);
  static constexpr uint32_t GUIDE_FALLBACK_OFFSET = GUIDE_REVISITS_OFFSET + sizeof(uint32_t);
  static constexpr uint32_t GUIDE_REVISIT_LIMIT_OFFSET = GUIDE_FALLBACK_OFFSET + sizeof(uint32_t);
  static constexpr uint32_t READBACK_BYTES = GUIDE_REVISIT_LIMIT_OFFSET + sizeof(uint32_t);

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
  uint64_t Begin(ID3D12Device* device, AmdFlowReceiptDx12 provisional, uint32_t restart_limit = 0) {
    if (readback == nullptr) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                       .Width = READBACK_BYTES, .Height = 1,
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
      registry.slots.emplace(id, internal::AmdFlowStatusReadback{
          .buffer = readback.Get(),
          .provisional = {.actual = provisional.actual, .fallback = provisional.fallback,
              .restart_limit = (provisional.actual == AmdFlowRefinement::PENDING ? restart_limit : 0u)}});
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

namespace internal {

inline AmdFlowCompletionDx12 ResolveAmdFlowCompletion(
    AmdFlowCompletionDx12 provisional, AmdFlowWriteStatus write_status, const uint32_t* words) noexcept {
  provisional.write_status = write_status;
  if (provisional.actual == AmdFlowRefinement::PENDING) {
    provisional.restart_requests = words[AmdFlowStatusSlot::RESTART_REQUESTS_OFFSET / sizeof(uint32_t)];
    const bool fallback = words[AmdFlowStatusSlot::FALLBACK_FLAG_OFFSET / sizeof(uint32_t)] != 0
        || words[AmdFlowStatusSlot::GUIDE_FALLBACK_OFFSET / sizeof(uint32_t)] != 0;
    provisional.actual = (fallback ? AmdFlowRefinement::STANDARD : AmdFlowRefinement::HIGH);
    if (fallback) provisional.fallback = AmdFlowFallback::WORK_BUDGET;
  }
  return provisional;
}

}  // namespace internal

struct AmdFlowWorkStats {
  uint32_t guide_taps = 0;
  uint32_t guide_revisits = 0;
  uint32_t guide_revisit_limit = 0;
  bool search_exhausted = false;
  bool guides_exhausted = false;
  bool available = false;
};

inline AmdFlowCompletionState QueryAmdFlowCompletion(uint64_t product_id, AmdFlowCompletionDx12* completion,
                                                      AmdFlowWorkStats* work = nullptr) noexcept {
  if (product_id == 0 || completion == nullptr) return AmdFlowCompletionState::UNAVAILABLE;
  auto& registry = internal::FlowStatusRegistry();
  const std::shared_lock lock(registry.mutex, std::try_to_lock);
  if (!lock.owns_lock()) return AmdFlowCompletionState::PENDING;
  const auto found = registry.slots.find(product_id);
  if (found == registry.slots.end()) return AmdFlowCompletionState::UNAVAILABLE;
  const auto& slot = found->second;
  if (slot.fence == nullptr) return AmdFlowCompletionState::PENDING;
  const auto completed = slot.fence->GetCompletedValue();
  if (completed == UINT64_MAX) return AmdFlowCompletionState::UNAVAILABLE;
  if (completed < slot.submitted) return AmdFlowCompletionState::PENDING;
  void* mapped = nullptr;
  const bool dynamic = slot.provisional.actual == AmdFlowRefinement::PENDING;
  const D3D12_RANGE read{0, dynamic ? AmdFlowStatusSlot::READBACK_BYTES : sizeof(uint32_t)};
  if (FAILED(slot.buffer->Map(0, &read, &mapped))) return AmdFlowCompletionState::UNAVAILABLE;
  const auto* words = static_cast<const uint32_t*>(mapped);
  const auto write_status = ((words[0] & 0x0fu) == 0 ? AmdFlowWriteStatus::WRITTEN : AmdFlowWriteStatus::SCENE_CHANGE);
  *completion = internal::ResolveAmdFlowCompletion(slot.provisional, write_status, words);
  if (work != nullptr && dynamic) {
    *work = {.guide_taps = words[AmdFlowStatusSlot::GUIDE_TAPS_OFFSET / sizeof(uint32_t)],
        .guide_revisits = words[AmdFlowStatusSlot::GUIDE_REVISITS_OFFSET / sizeof(uint32_t)],
        .guide_revisit_limit = words[AmdFlowStatusSlot::GUIDE_REVISIT_LIMIT_OFFSET / sizeof(uint32_t)],
        .search_exhausted = words[AmdFlowStatusSlot::FALLBACK_FLAG_OFFSET / sizeof(uint32_t)] != 0,
        .guides_exhausted = words[AmdFlowStatusSlot::GUIDE_FALLBACK_OFFSET / sizeof(uint32_t)] != 0, .available = true};
  }
  const D3D12_RANGE written{0, 0};
  slot.buffer->Unmap(0, &written);
  return AmdFlowCompletionState::COMPLETE;
}

inline AmdFlowWriteStatus ReadAmdFlowWriteStatus(uint64_t product_id) noexcept {
  AmdFlowCompletionDx12 completion;
  return QueryAmdFlowCompletion(product_id, &completion) == AmdFlowCompletionState::COMPLETE
      ? completion.write_status : AmdFlowWriteStatus::UNKNOWN;
}

inline bool ReadAmdFlowCompletion(uint64_t product_id, AmdFlowCompletionDx12* completion) noexcept {
  return QueryAmdFlowCompletion(product_id, completion) == AmdFlowCompletionState::COMPLETE;
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
