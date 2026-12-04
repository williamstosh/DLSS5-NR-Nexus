/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

// The Bridge owns the right to remove advisory display ordering before
// waiting for its own work. The output still owns both queues' retirement.
class BridgeCopyOrder {
 public:
  class Drain {
   public:
    explicit Drain(BridgeCopyOrder* order) noexcept : order_(order) {
      std::unique_lock lock(order_->mutex_);
      ++order_->drains_;
      order_->BypassLocked();
    }

    ~Drain() {
      std::unique_lock lock(order_->mutex_);
      --order_->drains_;
    }

    Drain(const Drain&) = delete;
    Drain& operator=(const Drain&) = delete;

   private:
    BridgeCopyOrder* const order_;
  };

  void SetQueue(ID3D12CommandQueue* queue) noexcept {
    std::unique_lock lock(mutex_);
    if (queue_ == queue) return;
    BypassLocked();
    fence_.Reset();
    queue_ = queue;
    value_ = bypassed_ = 0;
  }

  HRESULT QueueWait(ID3D12CommandQueue* queue, ID3D12Fence* fence, uint64_t value) noexcept {
    std::unique_lock lock(mutex_);
    if (queue_ == nullptr || queue != queue_ || drains_ != 0 || (fence_ != nullptr && fence != fence_.Get())) {
      return S_FALSE;
    }
    const auto result = queue->Wait(fence, value);
    if (FAILED(result)) return result;
    fence_ = fence;
    value_ = value;
    return S_OK;
  }

  HRESULT QueueDisplaySignal(ID3D12CommandQueue* display, ID3D12Fence* fence, uint64_t value) noexcept {
    std::unique_lock lock(mutex_);
    if (fence_.Get() != fence || value_ != value || bypassed_ == value) return S_FALSE;
    const auto result = display->Signal(fence, value);
    if (FAILED(result)) {
      BypassLocked();
      return result;
    }
    return S_OK;
  }

  bool WasBypassed(ID3D12Fence* fence, uint64_t value) const noexcept {
    std::shared_lock lock(mutex_);
    return value != 0 && fence_.Get() == fence && bypassed_ == value;
  }

  void Bypass(ID3D12Fence* fence) noexcept {
    std::unique_lock lock(mutex_);
    if (fence_.Get() == fence) {
      BypassLocked();
    }
  }

  void Detach(ID3D12Fence* fence) noexcept {
    std::unique_lock lock(mutex_);
    if (fence_.Get() != fence) return;
    BypassLocked();
    fence_.Reset();
    value_ = bypassed_ = 0;
  }

 private:
  void BypassLocked() noexcept {
    if (fence_ != nullptr && fence_->GetCompletedValue() < value_ && SUCCEEDED(fence_->Signal(value_))) {
      bypassed_ = value_;
    }
  }

  mutable std::shared_mutex mutex_;
  ID3D12CommandQueue* queue_ = nullptr;  // Identity of the Bridge's live queue.
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  uint64_t value_ = 0;
  uint64_t bypassed_ = 0;
  uint32_t drains_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
