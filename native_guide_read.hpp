/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

namespace renodx::addons::dlss5::native_guide_queue {

// Owned by one live frontend/buffer generation regardless of FG backend.
// An Execute must not consult the Intel-specific global frontend.
struct GuideFrontend {
  GuideFrontend(uintptr_t value, uint64_t buffer_generation) : frontend(value), generation(buffer_generation) {}
  const uintptr_t frontend;
  const uint64_t generation;
  std::atomic_bool current{true};
};

// The producer recording holds this packet until the post-forward tail proves
// that all its commands, including an already-forwarded reader, can retire.
struct GuideReadPacket {
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> present_queue;
  Microsoft::WRL::ComPtr<IUnknown> device;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> reader;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion_clone, depth_clone;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion, depth;
  ID3D12CommandList* producer = nullptr;
  std::pair<uint64_t, uint64_t> recording;
  uintptr_t frontend = 0;
  uintptr_t application_buffer = 0;
  uint64_t buffer_generation = 0;
  uint64_t capture_serial = 0;
  uint64_t configuration = 0;
  // Read the queue only after observing the receipt. Its batch completion
  // covers the reader as well as the producer.
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> producer_queue;
  std::atomic_bool forwarded_with_receipt{false};
  std::weak_ptr<GuideFrontend> frontend_owner;

  bool HasCurrentFrontend() const noexcept {
    const auto owner = frontend_owner.lock();
    return owner != nullptr && owner->current.load(std::memory_order_acquire)
        && frontend == owner->frontend && buffer_generation == owner->generation;
  }
};

}  // namespace renodx::addons::dlss5::native_guide_queue
