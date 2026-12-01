/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>

#include <algorithm>
#include <mutex>

#include "control_mask_execution.hpp"
#include "native_guide_read.hpp"

namespace renodx::addons::dlss5::native_guide_queue {

using QueueFenceCall = HRESULT(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, ID3D12Fence*, UINT64);

// Slot preparation and publication happen outside this mutex. It only covers
// actual queue calls, including the application's own Signal and Wait.
class Gate {
 public:
  void Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
               PreparedRead* read, control_mask_execution::Forward execute, QueueFenceCall signal) {
    const std::lock_guard lock(mutex_);
    execute(queue, count, lists);
    if (!accept_reads_ || read == nullptr || count == 0 || lists == nullptr || read->executed
        || read->producer == nullptr || std::count(lists, lists + count, read->producer) != 1
        || read->reader == nullptr || read->reader == read->producer || read->fence == nullptr
        || read->value == 0 || signal == nullptr) return;
    execute(queue, 1, &read->reader);
    read->executed = true;
    read->signal = signal(queue, read->fence, read->value);
  }

  // Both external Signal and Wait enter here with their respective native
  // trampoline. A's own Signal uses the trampoline directly inside Execute.
  HRESULT FenceCall(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value, QueueFenceCall call) {
    const std::lock_guard lock(mutex_);
    return call(queue, fence, value);
  }

  void StopReads() {
    const std::lock_guard lock(mutex_);
    accept_reads_ = false;
  }

 private:
  std::mutex mutex_;
  bool accept_reads_ = true;
};

}  // namespace renodx::addons::dlss5::native_guide_queue
