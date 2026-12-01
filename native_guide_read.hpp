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

struct PreparedRead {
  ID3D12CommandList* producer = nullptr;
  ID3D12CommandList* reader = nullptr;
  ID3D12Fence* fence = nullptr;
  UINT64 value = 0;
  bool executed = false;
  HRESULT signal = E_PENDING;
};

// The producer recording holds this packet until the post-forward tail proves
// that all its commands, including an already-forwarded reader, can retire.
struct GuideReadPacket {
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> reader;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion_clone, depth_clone;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion, depth;
  std::pair<uint64_t, uint64_t> recording;
  uintptr_t frontend = 0;
  uintptr_t application_buffer = 0;
  uint64_t buffer_generation = 0;
  uint64_t capture_serial = 0;
  uint64_t configuration = 0;
  PreparedRead commands;
  // The seam publishes the actual reader Execute and Signal together.
  std::atomic_bool returned{false};
};

}  // namespace renodx::addons::dlss5::native_guide_queue
