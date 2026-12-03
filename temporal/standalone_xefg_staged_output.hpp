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
#include <utility>

#include "standalone_xefg_output_factory.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {
using Microsoft::WRL::ComPtr;

enum class BaseDelivery { PREPARING, SDK, HOST };

struct BaseFrame {
  ComPtr<ID3D12Resource> image;
  ComPtr<ID3D12Fence> ready_fence;
  uint64_t ready_value = 0;
  uint64_t source_sequence = 0;
  uint64_t output_sequence = 0;
  BaseDelivery delivery = BaseDelivery::PREPARING;
  UINT interval = 0;
  UINT flags = 0;
};

// The SDK writes the virtual ring on its producer queue. The output worker
// selects and fills the physical backbuffer on the display queue.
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
    bool admission_closed = false;
    if (capacity_wait_ != nullptr) {
      {
        std::unique_lock lock(mutex_);
        admission_closed = stopping_;
        stopping_ = true;
      }
      SetThreadpoolWait(capacity_wait_, nullptr, nullptr);
      WaitForThreadpoolWaitCallbacks(capacity_wait_, TRUE);
    }
    const auto drain = [this](ID3D12CommandQueue* queue, ID3D12Fence* fence, uint64_t value, HRESULT signal_error) {
      if (value == 0) return;
      while (fence->GetCompletedValue() < value && SUCCEEDED(device_->GetDeviceRemovedReason())) {
        if (FAILED(signal_error)) {
          signal_error = queue->Signal(fence, value);
        }
        if (SUCCEEDED(signal_error) && SUCCEEDED(fence->SetEventOnCompletion(value, nullptr))) break;
        // A failed signal or wait registration leaves GPU ownership unchanged.
        Sleep(1);
      }
    };
    // The proxy has joined the worker, but a failed output may still own GPU work.
    drain(display_.Get(), fence_.Get(), submitted_, signal_error_);
    if (producer_ != nullptr) {
      // An SDK callback can have written its slot before its Present gets
      // rejected by retirement. Seal the producer after the proxy is released.
      const auto last_writer = handoff_submitted_ + ((admission_closed || FAILED(handoff_signal_error_)) ? 1 : 0);
      const auto signal = (admission_closed ? producer_->Signal(handoff_fence_.Get(), last_writer) : handoff_signal_error_);
      drain(producer_.Get(), handoff_fence_.Get(), last_writer, signal);
    }
    fence_.Reset();
    if (capacity_wait_ != nullptr) {
      CloseThreadpoolWait(capacity_wait_);
    }
    if (notify_ != nullptr) {
      CloseHandle(notify_);
    }
    if (copy_ready_ != nullptr) {
      CloseHandle(copy_ready_);
    }
    if (failed_ != nullptr) {
      CloseHandle(failed_);
    }
    if (capacity_ != nullptr) {
      CloseHandle(capacity_);
    }
  }

  HRESULT Initialize(ID3D12CommandQueue* producer, ID3D12CommandQueue* display, IDXGISwapChain4* chain, UINT count) noexcept {
    if (producer == nullptr || display == nullptr) return E_INVALIDARG;
    if (count < 2 || count > buffers_.size()) return DXGI_ERROR_UNSUPPORTED;
    if (const auto hr = display->GetDevice(IID_PPV_ARGS(&device_)); FAILED(hr)) return hr;
    if (producer != display) {
      ComPtr<ID3D12Device> producer_device;
      if (const auto hr = producer->GetDevice(IID_PPV_ARGS(&producer_device)); FAILED(hr)) return hr;
      if (producer_device.Get() != device_.Get()) return DXGI_ERROR_UNSUPPORTED;
      if (const auto hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&handoff_fence_)); FAILED(hr)) return hr;
      producer_ = producer;
    }
    ComPtr<ID3D12Resource> physical;
    if (const auto hr = chain->GetBuffer(0, IID_PPV_ARGS(&physical)); FAILED(hr)) return hr;

    display_ = display;
    const auto description = physical->GetDesc();
    if (const auto hr = MakeTextures(description, count, &buffers_); FAILED(hr)) return hr;
    buffer_count_ = count;
    allocation_bytes_ = device_->GetResourceAllocationInfo(0, 1, &description).SizeInBytes * count;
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
    if (capacity_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    notify_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (notify_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    copy_ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (copy_ready_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    failed_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (failed_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    capacity_wait_ = CreateThreadpoolWait(
        +[](PTP_CALLBACK_INSTANCE, void* owner, PTP_WAIT, TP_WAIT_RESULT) {
          auto& output = *static_cast<StagedOutput*>(owner);
          std::unique_lock lock(output.mutex_);
          output.notification_pending_ = false;
          output.RefreshCapacity();
        }, this, nullptr);
    if (capacity_wait_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    // Device removal must also wake DXGI waiters when the ring is full of
    // admitted outputs and the worker has yet to submit a copy for this slot.
    return fence_->SetEventOnCompletion(UINT64_MAX, capacity_);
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
  ID3D12Fence* HandoffFence() const noexcept { return handoff_fence_.Get(); }
  uint64_t AllocationBytes() const noexcept { return allocation_bytes_.load(std::memory_order_relaxed); }

  // The output worker must be idle before testing its most recent display copy.
  bool DisplayIdle() const noexcept {
    const auto completed = fence_->GetCompletedValue();
    return completed != UINT64_MAX && completed >= submitted_;
  }

  HRESULT SetMaximumLatency(UINT value) noexcept {
    if (value == 0 || value > DXGI_MAX_SWAP_CHAIN_BUFFERS) return DXGI_ERROR_INVALID_CALL;
    std::unique_lock lock(mutex_);
    uint64_t completed = 0;
    if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    maximum_latency_ = value;
    RefreshCapacity();
    return failure_;
  }

  HRESULT GetMaximumLatency(UINT* value) const noexcept {
    if (value == nullptr) return E_INVALIDARG;
    std::shared_lock lock(mutex_);
    *value = (maximum_latency_ == 0 ? buffer_count_ : maximum_latency_);
    return failure_;
  }

  bool Writable() noexcept {
    std::unique_lock lock(mutex_);
    uint64_t completed = 0;
    return !stopping_ && SUCCEEDED(ReadCompleted(&completed)) && SlotWritable(current_, completed);
  }

  UINT BufferCount() const noexcept {
    std::shared_lock lock(mutex_);
    return buffer_count_;
  }

  void StopAdmission() noexcept {
    std::unique_lock lock(mutex_);
    stopping_ = true;
    SetEvent(capacity_);
  }

  HRESULT WaitWritable(bool for_admission = false) noexcept {
    for (;;) {
      {
        std::unique_lock lock(mutex_);
        if (stopping_) return DXGI_ERROR_INVALID_CALL;
        uint64_t completed = 0;
        if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
        if (SlotWritable(current_, completed) && (!for_admission || HasAdmissionRoom(completed))) return S_OK;
      }
      if (WaitForSingleObject(capacity_, INFINITE) == WAIT_FAILED) {
        Fail(HRESULT_FROM_WIN32(GetLastError()));
      }
    }
  }

  // The caller publishes the accepted slot to its FIFO before waiting again.
  HRESULT Admit(bool nonblocking, UINT* slot, uint64_t* handoff_value = nullptr) noexcept {
    if (slot == nullptr) return E_POINTER;
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      lock.lock();
    }
    if (stopping_) return DXGI_ERROR_INVALID_CALL;
    uint64_t completed = 0;
    if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    const auto successor = (current_ + 1) % buffer_count_;
    if (!SlotWritable(current_, completed) || !HasAdmissionRoom(completed)
        || (nonblocking && !SlotWritable(successor, completed))) {
      return DXGI_ERROR_WAS_STILL_DRAWING;
    }

    auto& buffer = buffers_[current_];
    if (handoff_fence_ != nullptr) {
      const auto value = handoff_submitted_ + 1;
      const auto hr = producer_->Signal(handoff_fence_.Get(), value);
      if (FAILED(hr)) {
        handoff_signal_error_ = hr;
        return LatchFailure(hr);
      }
      handoff_submitted_ = value;
      buffer.handoff = value;
    }
    *slot = current_;
    if (handoff_value != nullptr) {
      *handoff_value = buffer.handoff;
    }
    buffer.pending = true;
    current_ = successor;
    RefreshCapacity();
    return S_OK;
  }

  // The sole output worker takes the slot from the FIFO. The caller drains
  // that FIFO and excludes the worker and admission during physical resize.
  HRESULT Begin(IDXGISwapChain4* physical, UINT slot, Transfer* transfer,
                PhysicalOutput* output, const void* writer, const BaseFrame* base) noexcept {
    if (transfer == nullptr) return E_POINTER;
    if (output != nullptr && !output->CanPresent(writer)) return S_FALSE;
    const bool managed = output != nullptr && output->ManagedHandoff();
    const auto end = copies_.begin() + copy_count_;
    auto copy = end;
    for (;;) {
      uint64_t completed = 0;
      {
        std::unique_lock lock(mutex_);
        if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
        if (base == nullptr && (slot >= buffer_count_ || !buffers_[slot].pending)) return DXGI_ERROR_INVALID_CALL;
      }
      copy = std::find_if(copies_.begin(), end, [completed](const auto& item) { return item.retire <= completed; });
      if (copy != end) break;
      const auto oldest = std::min_element(copies_.begin(), end, [](const auto& a, const auto& b) {
        return a.retire < b.retire;
      });
      if (const auto hr = WaitForCopy(oldest->retire); FAILED(hr)) return hr;
    }

    const auto fail = [this](HRESULT error) {
      Fail(error);
      return error;
    };
    auto* source = (base != nullptr ? nullptr : &buffers_[slot]);
    auto* image = (base != nullptr ? base->image.Get() : source->image.Get());
    auto* ready_fence = (base != nullptr ? base->ready_fence.Get() : handoff_fence_.Get());
    const auto ready_value = (base != nullptr ? base->ready_value : source->handoff);
    if (managed && ready_value != 0) {
      // An admitted producer may still be running. Never put its wait on
      // the physical display queue, which has to survive FG retirement.
      auto completed = ready_fence->GetCompletedValue();
      if (completed < ready_value) {
        const auto result = ready_fence->SetEventOnCompletion(ready_value, copy_ready_);
        if (FAILED(result)) return fail(result);
        const HANDLE events[]{copy_ready_, failed_};
        const auto outcome = WaitForMultipleObjects(2, events, FALSE, INFINITE);
        if (outcome != WAIT_OBJECT_0) {
          return fail(outcome == WAIT_FAILED ? HRESULT_FROM_WIN32(GetLastError()) : E_FAIL);
        }
        completed = ready_fence->GetCompletedValue();
      }
      if (completed == UINT64_MAX || completed < ready_value) return fail(DXGI_ERROR_DEVICE_REMOVED);
    }
    // Check ownership while serialized with the other physical writers.
    // Producer waits stay outside this lock even when retirement is pending.
    auto submission = (output != nullptr ? output->LockSubmission() : std::unique_lock<std::shared_mutex>{});
    if (output != nullptr && !output->CanPresent(writer)) return S_FALSE;
    const UINT destination_index = physical->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> destination;
    if (const auto hr = physical->GetBuffer(destination_index, IID_PPV_ARGS(&destination)); FAILED(hr)) return fail(hr);
    if (const auto hr = copy->allocator->Reset(); FAILED(hr)) return fail(hr);
    if (const auto hr = commands_->Reset(copy->allocator.Get(), nullptr); FAILED(hr)) return fail(hr);

#if defined(NR_NEXUS_DEV_CONTROL)
    const auto copy_value = submitted_ + 1;
    copy->timing.Start(device_.Get(), display_.Get(),
                       {.group = xefg_stage_timing::OUTPUT_COPY_GROUP, .sequence = copy_value}, 4);
    copy->timing.Mark(commands_.Get(), 0);
#endif
    // The snapshot uses implicit read promotion so display and FG can read it concurrently.
    const UINT barrier_count = (base != nullptr ? 1u : 2u);
    std::array<D3D12_RESOURCE_BARRIER, 2> barriers{
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                              .Transition = {destination.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST}},
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                              .Transition = {image, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE}},
    };
    commands_->ResourceBarrier(barrier_count, barriers.data());
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Mark(commands_.Get(), 1);
#endif
    commands_->CopyResource(destination.Get(), image);
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Mark(commands_.Get(), 2);
#endif
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    commands_->ResourceBarrier(barrier_count, barriers.data());
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Mark(commands_.Get(), 3);
    copy->timing.Resolve(commands_.Get());
#endif
    if (const auto hr = commands_->Close(); FAILED(hr)) return fail(hr);

    if (ready_value != 0 && !managed) {
      if (const auto hr = display_->Wait(ready_fence, ready_value); FAILED(hr)) return fail(hr);
    }
    copy->snapshot = (base != nullptr ? base->image : nullptr);
    copy->destination = std::move(destination);
    ID3D12CommandList* work[]{commands_.Get()};
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto submit_before = (copy->timing.Active() ? xefg_stage_timing::Qpc() : 0);
#endif
    display_->ExecuteCommandLists(1, work);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (submit_before != 0) {
      copy->timing.RecordCpu(submit_before, xefg_stage_timing::Qpc());
    }
#endif
    copy->retire = ++submitted_;
    const auto hr = display_->Signal(fence_.Get(), submitted_);
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Submitted(fence_.Get(), submitted_, 0, copy_value);
#endif
    {
      std::unique_lock lock(mutex_);
      if (source != nullptr) {
        source->retire = copy->retire;
        source->pending = false;
      }
      if (FAILED(hr)) {
        signal_error_ = hr;
        return LatchFailure(hr);
      }
      RefreshCapacity();
      if (FAILED(failure_)) return failure_;
    }
    *transfer = {.fence_value = copy->retire, .slot = slot, .destination_index = destination_index,
                 .source = image, .destination = copy->destination.Get()};
    return S_OK;
  }

  // The worker owns the copy event. A terminal failure can cancel its wait,
  // while the staged resources still belong to this object until retirement.
  HRESULT WaitForCopy(uint64_t value) noexcept {
    if (value > submitted_) return DXGI_ERROR_INVALID_CALL;
    uint64_t completed = 0;
    {
      std::unique_lock lock(mutex_);
      if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
      if (completed >= value) return S_OK;
    }

    if (const auto hr = fence_->SetEventOnCompletion(value, copy_ready_); FAILED(hr)) {
      Fail(hr);
    } else {
      const HANDLE events[]{copy_ready_, failed_};
      if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_FAILED) {
        Fail(HRESULT_FROM_WIN32(GetLastError()));
      }
    }
    std::unique_lock lock(mutex_);
    if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    if (completed >= value) return S_OK;
    return LatchFailure(E_UNEXPECTED);
  }

  void Fail(HRESULT error) noexcept {
    std::unique_lock lock(mutex_);
    LatchFailure(error);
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
    D3D12_RESOURCE_DESC description{};
    uint64_t completed = 0;
    {
      std::unique_lock lock(mutex_);
      if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
      const auto end = buffers_.begin() + buffer_count_;
      if (std::any_of(buffers_.begin(), end, [](const auto& buffer) { return buffer.pending; })) {
        return DXGI_ERROR_INVALID_CALL;
      }
      description = buffers_[0].image->GetDesc();
    }
    description.Width = width;
    description.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) {
      description.Format = format;
    }
    std::array<Buffer, DXGI_MAX_SWAP_CHAIN_BUFFERS> next;
    if (const auto hr = MakeAllocators(next_count + 1); FAILED(hr)) return hr;
    if (const auto hr = MakeTextures(description, next_count, &next); FAILED(hr)) return hr;
    if (completed < submitted_) {
      if (const auto hr = fence_->SetEventOnCompletion(submitted_, nullptr); FAILED(hr)) {
        return hr;
      }
    }
    {
      std::unique_lock lock(mutex_);
      if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    }
    for (auto& copy : copies_) {
      copy.snapshot.Reset();
      copy.destination.Reset();
    }
    const auto result = resize();
    if (SUCCEEDED(result)) {
      const auto allocation = device_->GetResourceAllocationInfo(0, 1, &description).SizeInBytes * next_count;
      std::unique_lock lock(mutex_);
      buffers_ = std::move(next);
      buffer_count_ = next_count;
      copy_count_ = next_count + 1;
      current_ = 0;
      allocation_bytes_ = allocation;
      RefreshCapacity();
    }
    return result;
  }

 private:
  struct Buffer {
    ComPtr<ID3D12Resource> image;
    uint64_t retire = 0;
    uint64_t handoff = 0;
    bool pending = false;
  };
  struct Copy {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> snapshot;
    ComPtr<ID3D12Resource> destination;
    uint64_t retire = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    xefg_stage_timing::Sample timing;
#endif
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
    return S_OK;
  }

  // State lock held. UINT64_MAX signals device removal, not a usable slot.
  HRESULT ReadCompleted(uint64_t* completed) noexcept {
    if (FAILED(failure_)) return failure_;
    *completed = fence_->GetCompletedValue();
    if (*completed == UINT64_MAX) {
      const auto removed = device_->GetDeviceRemovedReason();
      return LatchFailure(FAILED(removed) ? removed : DXGI_ERROR_DEVICE_REMOVED);
    }
    return S_OK;
  }

  HRESULT LatchFailure(HRESULT error) noexcept {
    if (SUCCEEDED(failure_)) {
      failure_ = (FAILED(error) ? error : E_FAIL);
      SetEvent(failed_);
      SetEvent(capacity_);
    }
    return failure_;
  }

  bool SlotWritable(UINT slot, uint64_t completed) const noexcept {
    const auto& buffer = buffers_[slot];
    return !buffer.pending && buffer.retire <= completed;
  }

  bool HasAdmissionRoom(uint64_t completed) const noexcept {
    if (maximum_latency_ == 0 || maximum_latency_ >= buffer_count_) return true;
    UINT occupied = 0;
    for (UINT index = 0; index < buffer_count_; ++index) {
      if (!SlotWritable(index, completed)) ++occupied;
    }
    return occupied < maximum_latency_;
  }

  void RefreshCapacity() noexcept {
    if (stopping_) return;
    uint64_t completed = 0;
    if (FAILED(ReadCompleted(&completed))) return;
    if (SlotWritable(current_, completed) && HasAdmissionRoom(completed)) {
      SetEvent(capacity_);
      return;
    }

    ResetEvent(capacity_);
    // Recheck after resetting so removal cannot race with clearing the event.
    if (FAILED(ReadCompleted(&completed))) return;
    if (SlotWritable(current_, completed) && HasAdmissionRoom(completed)) {
      SetEvent(capacity_);
      return;
    }
    if (buffers_[current_].pending || notification_pending_) return;

    uint64_t next_retirement = buffers_[current_].retire;
    if (next_retirement <= completed) {
      next_retirement = UINT64_MAX;
      for (UINT index = 0; index < buffer_count_; ++index) {
        const auto& buffer = buffers_[index];
        if (!buffer.pending && buffer.retire > completed) {
          next_retirement = (std::min)(next_retirement, buffer.retire);
        }
      }
      if (next_retirement == UINT64_MAX) return;
    }

    SetThreadpoolWait(capacity_wait_, notify_, nullptr);
    const auto registered = fence_->SetEventOnCompletion(next_retirement, notify_);
    notification_pending_ = SUCCEEDED(registered);
    if (!notification_pending_) {
      LatchFailure(registered);
    }
    // The callback rechecks the current slot before restoring the signal.
  }

  mutable std::shared_mutex mutex_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> display_;
  ComPtr<ID3D12CommandQueue> producer_;
  ComPtr<ID3D12GraphicsCommandList> commands_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12Fence> handoff_fence_;
  std::array<Buffer, DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers_;
  std::array<Copy, DXGI_MAX_SWAP_CHAIN_BUFFERS + 1> copies_;
  HANDLE capacity_ = nullptr;
  HANDLE notify_ = nullptr;
  HANDLE copy_ready_ = nullptr;
  HANDLE failed_ = nullptr;
  PTP_WAIT capacity_wait_ = nullptr;
  UINT current_ = 0;
  UINT buffer_count_ = 0;
  UINT copy_count_ = 0;
  UINT maximum_latency_ = 0;
  uint64_t submitted_ = 0;
  uint64_t handoff_submitted_ = 0;
  std::atomic_uint64_t allocation_bytes_ = 0;
  bool notification_pending_ = false;
  bool stopping_ = false;
  HRESULT failure_ = S_OK;
  HRESULT signal_error_ = S_OK;
  HRESULT handoff_signal_error_ = S_OK;
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
