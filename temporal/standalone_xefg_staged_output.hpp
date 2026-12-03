/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {
using Microsoft::WRL::ComPtr;

// The SDK's index and readiness describe the virtual ring. The destination is
// selected separately at the actual flip. Both writes and reads use the DIRECT
// associated with the SDK's physical DXGI create call.
class StagedOutput {
 public:
  struct Transfer {
    uint64_t fence_value = 0;
    uint32_t slot = 0;
    uint32_t destination_index = 0;
    const void* source = nullptr;
    const void* destination = nullptr;
  };

  StagedOutput() = default;
  StagedOutput(const StagedOutput&) = delete;
  StagedOutput& operator=(const StagedOutput&) = delete;
  ~StagedOutput() {
    if (capacity_wait_ != nullptr) {
      {
        std::unique_lock lock(mutex_);
        stopping_ = true;
      }
      SetThreadpoolWait(capacity_wait_, nullptr, nullptr);
      WaitForThreadpoolWaitCallbacks(capacity_wait_, TRUE);
    }
    // The proxy destroys this object after the last SDK callback has returned.
    // Destination resources and command allocators remain alive through the
    // last queued copy even if the last physical Present failed.
    if (fence_ != nullptr && submitted_ != 0 && fence_->GetCompletedValue() < submitted_
        && (SUCCEEDED(signal_error_) || SUCCEEDED(queue_->Signal(fence_.Get(), submitted_)))) {
      // A null event waits for this one final retirement.
      fence_->SetEventOnCompletion(submitted_, nullptr);
    }
    if (capacity_wait_ != nullptr) CloseThreadpoolWait(capacity_wait_);
    if (notify_ != nullptr) CloseHandle(notify_);
    if (capacity_ != nullptr) CloseHandle(capacity_);
  }

  HRESULT Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, UINT count) noexcept {
    if (count < 2 || count > buffers_.size()) return DXGI_ERROR_UNSUPPORTED;
    if (const auto hr = queue->GetDevice(IID_PPV_ARGS(&device_)); FAILED(hr)) return hr;
    ComPtr<ID3D12Resource> physical;
    if (const auto hr = chain->GetBuffer(0, IID_PPV_ARGS(&physical)); FAILED(hr)) return hr;

    queue_ = queue;
    const auto description = physical->GetDesc();
    if (const auto hr = MakeTextures(description, count, &buffers_); FAILED(hr)) return hr;
    buffer_count_ = count;
    // In addition to the actual backbuffers, allow one recording in front of
    // the real Present that will apply DXGI's own submission backpressure.
    if (const auto hr = MakeAllocators(count + 1); FAILED(hr)) return hr;
    copy_count_ = count + 1;
    if (const auto hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  copies_[0].allocator.Get(), nullptr,
                                                  IID_PPV_ARGS(&commands_)); FAILED(hr)) return hr;
    if (const auto hr = commands_->Close(); FAILED(hr)) return hr;
    if (const auto hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)); FAILED(hr)) return hr;
    capacity_ = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    notify_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (capacity_ == nullptr || notify_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    capacity_wait_ = CreateThreadpoolWait(
        +[](PTP_CALLBACK_INSTANCE, void* owner, PTP_WAIT, TP_WAIT_RESULT) {
          auto& output = *static_cast<StagedOutput*>(owner);
          std::unique_lock lock(output.mutex_);
          output.notification_pending_ = false;
          output.RefreshCapacity();
        }, this, nullptr);
    if (capacity_wait_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
  }

  HRESULT GetBuffer(UINT index, REFIID iid, void** value) const noexcept {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    std::shared_lock lock(mutex_);
    if (index >= buffer_count_) return DXGI_ERROR_INVALID_CALL;
    return buffers_[index].image->QueryInterface(iid, value);
  }

  UINT Current() const noexcept {
    std::shared_lock lock(mutex_);
    return current_;
  }

  HANDLE DuplicateCapacity() const noexcept {
    HANDLE result = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), capacity_, GetCurrentProcess(), &result, SYNCHRONIZE, FALSE, 0)) return nullptr;
    return result;
  }

  ID3D12Fence* Fence() const noexcept { return fence_.Get(); }
  uint64_t AllocationBytes() const noexcept { return allocation_bytes_.load(std::memory_order_relaxed); }

  // The caller serializes this transaction with physical Present and resize.
  HRESULT Begin(IDXGISwapChain4* physical, bool nonblocking, Transfer* transfer) noexcept {
    std::unique_lock lock(mutex_);
    if (FAILED(failure_)) return failure_;
    const auto completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) {
      const auto removed = device_->GetDeviceRemovedReason();
      return FAILED(removed) ? removed : DXGI_ERROR_DEVICE_REMOVED;
    }
    const auto end = copies_.begin() + copy_count_;
    auto copy = std::find_if(copies_.begin(), end, [completed](const auto& item) { return item.retire <= completed; });
    auto& slot = buffers_[current_];
    if (nonblocking && (copy == end || slot.retire > completed)) return DXGI_ERROR_WAS_STILL_DRAWING;
    if (copy == end) {
      // This is command memory, bounded by the real flip allowance. No new
      // output has been admitted, and there is no safe GPU recording to reuse.
      return E_OUTOFMEMORY;
    }
    const UINT destination_index = physical->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> destination;
    if (const auto hr = physical->GetBuffer(destination_index, IID_PPV_ARGS(&destination)); FAILED(hr)) return hr;
    if (const auto hr = copy->allocator->Reset(); FAILED(hr)) return hr;
    if (const auto hr = commands_->Reset(copy->allocator.Get(), nullptr); FAILED(hr)) return hr;

    // Intel's handoff is ordered on this real presentation queue, including
    // any SDK waits ahead of the final write on another queue. The same queue
    // sequences a later write to this slot behind our previously queued read.
    std::array<D3D12_RESOURCE_BARRIER, 2> barriers{
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                              .Transition = {slot.image.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE}},
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                              .Transition = {destination.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST}},
    };
    commands_->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    commands_->CopyResource(destination.Get(), slot.image.Get());
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    commands_->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    if (const auto hr = commands_->Close(); FAILED(hr)) return hr;

    submitting_ = true;
    ResetEvent(capacity_);
    copy->destination = std::move(destination);
    ID3D12CommandList* work[]{commands_.Get()};
    queue_->ExecuteCommandLists(1, work);
    copy->retire = ++submitted_;
    slot.retire = submitted_;
    const auto hr = queue_->Signal(fence_.Get(), submitted_);
    *transfer = {.fence_value = submitted_, .slot = current_, .destination_index = destination_index,
                 .source = slot.image.Get(), .destination = copy->destination.Get()};
    if (FAILED(hr)) {
      failure_ = hr;
      signal_error_ = hr;
      submitting_ = false;
      SetEvent(capacity_);
    }
    return hr;
  }

  void Finish(HRESULT result, bool advanced) noexcept {
    std::unique_lock lock(mutex_);
    // WAS_STILL_DRAWING leaves the same index and no accepted output, even if
    // a copy already ran. A retry can contain new writes to that same slot.
    if (result == S_OK || (SUCCEEDED(result) && advanced)) current_ = (current_ + 1) % buffer_count_;
    submitting_ = false;
    RefreshCapacity();
  }

  template <class Resize>
  HRESULT ResizeBuffers(IDXGISwapChain4* physical, UINT count, UINT width, UINT height, DXGI_FORMAT format,
                        const Resize& resize) noexcept {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (const auto hr = physical->GetDesc1(&desc); FAILED(hr)) return hr;
    const auto next_count = (count != 0 ? count : desc.BufferCount);
    if (next_count < 2 || next_count > buffers_.size()) return DXGI_ERROR_INVALID_CALL;

    // The game frontends normally supply explicit raster sizes. For the
    // DXGI automatic-size form, allocate against the same client extent.
    if (width == 0 || height == 0) {
      HWND hwnd = nullptr;
      RECT client{};
      if (FAILED(physical->GetHwnd(&hwnd)) || !GetClientRect(hwnd, &client)) return DXGI_ERROR_INVALID_CALL;
      if (width == 0) width = static_cast<UINT>((std::max)(1L, client.right - client.left));
      if (height == 0) height = static_cast<UINT>((std::max)(1L, client.bottom - client.top));
    }
    std::unique_lock lock(mutex_);
    auto description = buffers_[0].image->GetDesc();
    description.Width = width;
    description.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) description.Format = format;
    std::array<Buffer, DXGI_MAX_SWAP_CHAIN_BUFFERS> next;
    const auto previous_size = allocation_bytes_.load(std::memory_order_relaxed);
    if (const auto hr = MakeAllocators(next_count + 1); FAILED(hr)) return hr;
    if (const auto hr = MakeTextures(description, next_count, &next); FAILED(hr)) return hr;
    if (fence_->GetCompletedValue() < submitted_) {
      if (const auto hr = fence_->SetEventOnCompletion(submitted_, nullptr); FAILED(hr)) {
        allocation_bytes_ = previous_size;
        return hr;
      }
    }
    for (auto& copy : copies_) {
      copy.destination.Reset();
    }
    const auto result = resize();
    if (SUCCEEDED(result)) {
      buffers_ = std::move(next);
      buffer_count_ = next_count;
      copy_count_ = next_count + 1;
      current_ = 0;
    } else {
      allocation_bytes_ = previous_size;
    }
    RefreshCapacity();
    return result;
  }

 private:
  struct Buffer {
    ComPtr<ID3D12Resource> image;
    uint64_t retire = 0;
  };
  struct Copy {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> destination;
    uint64_t retire = 0;
  };

  HRESULT MakeAllocators(UINT count) noexcept {
    for (UINT index = 0; index < count; ++index) {
      auto& allocator = copies_[index].allocator;
      if (allocator != nullptr) continue;
      const auto hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
      if (FAILED(hr)) return hr;
    }
    return S_OK;
  }

  HRESULT MakeTextures(const D3D12_RESOURCE_DESC& description, UINT count,
                       std::array<Buffer, DXGI_MAX_SWAP_CHAIN_BUFFERS>* buffers) noexcept {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    for (UINT index = 0; index < count; ++index) {
      const auto result = device_->CreateCommittedResource(
          &heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_PRESENT,
          nullptr, IID_PPV_ARGS(&(*buffers)[index].image));
      if (FAILED(result)) return result;
    }
    allocation_bytes_ = device_->GetResourceAllocationInfo(0, 1, &description).SizeInBytes * count;
    return S_OK;
  }

  void RefreshCapacity() noexcept {
    if (stopping_) return;
    if (FAILED(failure_)) {
      SetEvent(capacity_);
      return;
    }
    if (submitting_) {
      ResetEvent(capacity_);
      return;
    }
    const auto completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) {
      // Wake the SDK so its next real call can observe device removal.
      SetEvent(capacity_);
      return;
    }
    auto required = buffers_[current_].retire;
    uint64_t reusable_copy = copies_[0].retire;
    for (UINT index = 1; index < copy_count_; ++index) {
      reusable_copy = (std::min)(reusable_copy, copies_[index].retire);
    }
    required = (std::max)(required, reusable_copy);
    if (completed >= required) {
      SetEvent(capacity_);
      return;
    }

    ResetEvent(capacity_);
    if (!notification_pending_) {
      SetThreadpoolWait(capacity_wait_, notify_, nullptr);
      const auto registered = fence_->SetEventOnCompletion(required, notify_);
      notification_pending_ = SUCCEEDED(registered);
      if (!notification_pending_) {
        failure_ = registered;
        SetEvent(capacity_);
      }
      // Re-evaluate on CPU before exposing capacity again. In particular an
      // earlier fence notification must never open the gate for a newer slot.
    }
  }

  mutable std::shared_mutex mutex_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12GraphicsCommandList> commands_;
  ComPtr<ID3D12Fence> fence_;
  std::array<Buffer, DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers_;
  std::array<Copy, DXGI_MAX_SWAP_CHAIN_BUFFERS + 1> copies_;
  HANDLE capacity_ = nullptr;
  HANDLE notify_ = nullptr;
  PTP_WAIT capacity_wait_ = nullptr;
  UINT current_ = 0;
  UINT buffer_count_ = 0;
  UINT copy_count_ = 0;
  uint64_t submitted_ = 0;
  std::atomic_uint64_t allocation_bytes_ = 0;
  bool submitting_ = false;
  bool notification_pending_ = false;
  bool stopping_ = false;
  HRESULT failure_ = S_OK;
  HRESULT signal_error_ = S_OK;
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
