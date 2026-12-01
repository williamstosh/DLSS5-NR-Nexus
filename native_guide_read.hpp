/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <utility>

namespace renodx::addons::dlss5::native_guide_queue {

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
};

}  // namespace renodx::addons::dlss5::native_guide_queue
