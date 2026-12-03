/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>

#include "standalone_xefg_pacing_policy.hpp"
#include "standalone_xefg_staged_output.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {
using Microsoft::WRL::ComPtr;

inline int64_t OutputQpc() noexcept {
  LARGE_INTEGER point{};
  QueryPerformanceCounter(&point);
  return point.QuadPart;
}

// Shared by the SDK output and its application-side owner. Neither access
// path needs the other's lock while Intel is dispatching a Present.
class Timing : public std::enable_shared_from_this<Timing> {
 public:
  struct Plan {
    int64_t target = 0;
    DWORD application_thread = 0;
    bool application_in_present = false;
  };

  Timing() noexcept {
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    frequency_ = frequency.QuadPart;
    cancel_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                  TIMER_MODIFY_STATE | SYNCHRONIZE);
  }
  Timing(const Timing&) = delete;
  Timing& operator=(const Timing&) = delete;
  ~Timing() {
    if (timer_ != nullptr) CloseHandle(timer_);
    if (cancel_ != nullptr) CloseHandle(cancel_);
  }

  bool Available() const noexcept {
    return frequency_ > 0 && cancel_ != nullptr && timer_ != nullptr;
  }

  void BeginApplication(bool eligible) noexcept {
    std::unique_lock lock(mutex_);
    application_thread_ = GetCurrentThreadId();
    application_in_present_ = true;
    if (eligible_ != eligible) {
      policy_.Reset();
      eligible_ = eligible;
    }
    SetEvent(cancel_);
  }

  void EndApplication(bool accepted) noexcept {
    std::unique_lock lock(mutex_);
    application_in_present_ = false;
    if (!accepted) {
      policy_.Reset();
      eligible_ = false;
    }
  }

  void ObserveSource(int64_t entry, bool interpolating) noexcept {
    std::unique_lock lock(mutex_);
    policy_.ObserveSource(entry, eligible_ && interpolating);
  }

  void Suspend() noexcept {
    std::unique_lock lock(mutex_);
    policy_.Reset();
    eligible_ = false;
    SetEvent(cancel_);
  }

  void BeginOutputChange() noexcept {
    std::unique_lock lock(mutex_);
    ++output_changes_;
    policy_.Reset();
    SetEvent(cancel_);
  }

  void EndOutputChange() noexcept {
    std::unique_lock lock(mutex_);
    --output_changes_;
  }

  Plan Select(int64_t now, DWORD caller, bool can_wait) noexcept {
    std::unique_lock lock(mutex_);
    const bool eligible = (eligible_ && can_wait && output_changes_ == 0
                           && !application_in_present_ && caller != application_thread_);
    const auto target = policy_.Schedule(now, eligible);
    if (target > now) {
      ResetEvent(cancel_);
    }
    return {.target = target, .application_thread = application_thread_, .application_in_present = application_in_present_};
  }

  // The output callback itself supplies the FIFO. At most the current call
  // can wait for a time slot, and it always returns its own DXGI result.
  bool WaitUntil(int64_t target) const noexcept {
    const auto remaining = target - OutputQpc();
    if (remaining <= 0) return true;
    const auto ticks_100ns = static_cast<double>(remaining) * 10'000'000.0 / static_cast<double>(frequency_);
    LARGE_INTEGER due{.QuadPart = -static_cast<int64_t>(std::ceil(ticks_100ns))};
    if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) return false;
    const HANDLE events[] = {cancel_, timer_};
    return WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
  }

  void Sent(int64_t entry, bool accepted, bool backpressured) noexcept {
    std::unique_lock lock(mutex_);
    policy_.OnSent(entry, accepted, backpressured);
  }

 private:
  std::shared_mutex mutex_;
  PacingPolicy policy_;
  HANDLE cancel_ = nullptr;
  HANDLE timer_ = nullptr;
  int64_t frequency_ = 0;
  DWORD application_thread_ = 0;
  unsigned output_changes_ = 0;
  bool eligible_ = false;
  bool application_in_present_ = false;
};

// Separate the SDK's output ring from the physical flip ring. The only
// physical Present is still the one issued synchronously by this object.
class SwapChain final : public IDXGISwapChain4 {
 public:
  static HRESULT Wrap(IDXGISwapChain4* physical, IDXGIFactory2* factory, ID3D12CommandQueue* queue,
                      void* context, IDXGISwapChain1** output) noexcept {
    if (context == nullptr) return S_FALSE;
    const auto timing = static_cast<Timing*>(context)->weak_from_this().lock();
    if (timing == nullptr || !timing->Available()) return S_FALSE;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    BOOL fullscreen = FALSE;
    if (FAILED(physical->GetDesc1(&desc)) || FAILED(physical->GetFullscreenState(&fullscreen, nullptr))
        || fullscreen || desc.Stereo || desc.SampleDesc.Count != 1 || desc.BufferCount < 2
        || (desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0
        || (desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD && desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL)
        || (desc.Flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT
                         | DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY | DXGI_SWAP_CHAIN_FLAG_FOREGROUND_LAYER)) != 0) return S_FALSE;
    const auto slot = physical->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> buffer;
    if (slot >= desc.BufferCount || FAILED(physical->GetBuffer(slot, IID_PPV_ARGS(&buffer)))) return S_FALSE;
    auto* wrapper = new (std::nothrow) SwapChain(physical, factory, queue, timing, desc.Flags);
    if (wrapper == nullptr) return S_FALSE;
    if (FAILED(wrapper->staged_.Initialize(queue, physical, desc.BufferCount))) {
      wrapper->Release();
      return S_FALSE;
    }
    *output = wrapper;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      ComPtr<ID3D12Resource> source;
      wrapper->staged_.GetBuffer(wrapper->staged_.Current(), IID_PPV_ARGS(&source));
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputAttach", TraceLoggingLevel(5),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(wrapper), "Output"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical), "SwapChain"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "Queue"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(buffer.Get()), "Buffer"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source.Get()), "SourceBuffer"),
                        TraceLoggingUInt64(wrapper->staged_.AllocationBytes(), "Bytes"),
                        TraceLoggingUInt32(slot, "Slot"), TraceLoggingUInt32(desc.BufferCount, "BufferCount"),
                        TraceLoggingUInt32(desc.Flags, "ChainFlags"), TraceLoggingUInt32(desc.Format, "Format"),
                        TraceLoggingUInt32(desc.Width, "Width"), TraceLoggingUInt32(desc.Height, "Height"),
                        TraceLoggingBool(false, "ZeroCopy"));
    }
#endif
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid != __uuidof(IUnknown) && iid != __uuidof(IDXGIObject)
        && iid != __uuidof(IDXGIDeviceSubObject) && iid != __uuidof(IDXGISwapChain)
        && iid != __uuidof(IDXGISwapChain1) && iid != __uuidof(IDXGISwapChain2)
        && iid != __uuidof(IDXGISwapChain3) && iid != __uuidof(IDXGISwapChain4)) return E_NOINTERFACE;
    *value = static_cast<IDXGISwapChain4*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (remaining == 0) delete this;
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
    return physical_->SetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* data) override {
    return physical_->SetPrivateDataInterface(name, data);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
    return physical_->GetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return factory_->QueryInterface(iid, value); }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return physical_->GetDevice(iid, value); }

  HRESULT STDMETHODCALLTYPE Present(UINT interval, UINT flags) override { return PresentOutput(interval, flags, nullptr, false); }
  HRESULT STDMETHODCALLTYPE Present1(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    return PresentOutput(interval, flags, parameters, true);
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    const auto result = staged_.GetBuffer(index, iid, value);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (SUCCEEDED(result) && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputBuffer", TraceLoggingLevel(5),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
                        TraceLoggingUInt64(epoch_.load(std::memory_order_relaxed), "Epoch"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(*value), "Buffer"),
                        TraceLoggingUInt32(index, "Slot"), TraceLoggingUInt64(OutputQpc(), "Qpc"));
    }
#endif
    return result;
  }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return staged_.Current(); }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* target) override {
    return ChangeOutput([&] {
      const auto result = physical_->SetFullscreenState(enabled, target);
      if (SUCCEEDED(result)) {
        fullscreen_ = enabled != FALSE;
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** target) override {
    return physical_->GetFullscreenState(enabled, target);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* desc) override { return physical_->GetDesc(desc); }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* desc) override { return physical_->GetDesc1(desc); }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* desc) override {
    return physical_->GetFullscreenDesc(desc);
  }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* window) override { return physical_->GetHwnd(window); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return physical_->GetCoreWindow(iid, value); }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    return ChangeOutput([&] {
      const auto result = staged_.ResizeBuffers(physical_.Get(), count, width, height, format, [&] {
        return physical_->ResizeBuffers(count, width, height, format, flags);
      });
      if (SUCCEEDED(result)) {
        chain_flags_ = flags;
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT* nodes, IUnknown* const* queues) override {
    return ChangeOutput([&] {
      DXGI_SWAP_CHAIN_DESC1 desc{};
      if (const auto hr = physical_->GetDesc1(&desc); FAILED(hr)) return hr;
      const auto buffers = (count != 0 ? count : desc.BufferCount);
      if (buffers < 2 || buffers > DXGI_MAX_SWAP_CHAIN_BUFFERS) return DXGI_ERROR_INVALID_CALL;
      ComPtr<IUnknown> expected;
      if (FAILED(queue_.As(&expected))) return DXGI_ERROR_INVALID_CALL;
      for (UINT index = 0; index < buffers; ++index) {
        if (nodes != nullptr && nodes[index] > 1) return DXGI_ERROR_UNSUPPORTED;
        if (queues != nullptr) {
          ComPtr<IUnknown> actual;
          if (queues[index] == nullptr || FAILED(queues[index]->QueryInterface(IID_PPV_ARGS(&actual)))
              || actual != expected) return DXGI_ERROR_UNSUPPORTED;
        }
      }
      const auto result = staged_.ResizeBuffers(physical_.Get(), count, width, height, format, [&] {
        return physical_->ResizeBuffers1(count, width, height, format, flags, nodes, queues);
      });
      if (SUCCEEDED(result)) {
        chain_flags_ = flags;
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* mode) override {
    return ChangeOutput([&] { return physical_->ResizeTarget(mode); });
  }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** output) override { return physical_->GetContainingOutput(output); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* stats) override {
    return physical_->GetFrameStatistics(stats);
  }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return physical_->GetLastPresentCount(value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return physical_->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** output) override {
    return physical_->GetRestrictToOutput(output);
  }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* color) override {
    return physical_->SetBackgroundColor(color);
  }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* color) override { return physical_->GetBackgroundColor(color); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION rotation) override {
    return ChangeOutput([&] { return physical_->SetRotation(rotation); });
  }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* rotation) override { return physical_->GetRotation(rotation); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override {
    return ChangeOutput([&] { return physical_->SetSourceSize(width, height); });
  }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return physical_->GetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override { return physical_->SetMaximumFrameLatency(value); }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override { return physical_->GetMaximumFrameLatency(value); }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    const auto handle = staged_.DuplicateCapacity();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputCapacity", TraceLoggingLevel(5),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(handle), "Handle"),
                        TraceLoggingUInt64(OutputQpc(), "Qpc"), TraceLoggingUInt32(GetCurrentThreadId(), "ThreadId"));
    }
#endif
    return handle;
  }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* transform) override {
    return ChangeOutput([&] { return physical_->SetMatrixTransform(transform); });
  }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* transform) override {
    return physical_->GetMatrixTransform(transform);
  }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override {
    return physical_->CheckColorSpaceSupport(space, flags);
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override {
    return ChangeOutput([&] { return physical_->SetColorSpace1(space); });
  }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* data) override {
    return ChangeOutput([&] { return physical_->SetHDRMetaData(type, size, data); });
  }

 private:
  SwapChain(IDXGISwapChain4* physical, IDXGIFactory2* factory, ID3D12CommandQueue* queue,
            const std::shared_ptr<Timing>& timing, UINT flags) noexcept
      : physical_(physical), factory_(factory), queue_(queue), timing_(timing), chain_flags_(flags) {}

  template <class Change>
  HRESULT ChangeOutput(const Change& change) noexcept {
    timing_->BeginOutputChange();
    std::unique_lock lock(present_mutex_);
    const auto result = change();
    if (SUCCEEDED(result)) {
      epoch_.fetch_add(1, std::memory_order_relaxed);
    }
    timing_->EndOutputChange();
    return result;
  }

  HRESULT PresentOutput(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, bool is_present1) noexcept {
    [[maybe_unused]] const auto handoff = OutputQpc();
    const auto thread = GetCurrentThreadId();
    const auto raw_present = [&] {
      return (is_present1 ? physical_->Present1(interval, flags, parameters) : physical_->Present(interval, flags));
    };
    if ((flags & DXGI_PRESENT_TEST) != 0) return raw_present();
    const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    std::unique_lock lock(present_mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) {
        timing_->Suspend();
#if defined(NR_NEXUS_DEV_CONTROL)
        if (xefg_stage_timing::Enabled()) {
          TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputBusy", TraceLoggingLevel(5),
                            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
                            TraceLoggingUInt64(handoff, "HandoffQpc"), TraceLoggingUInt32(thread, "ThreadId"),
                            TraceLoggingUInt32(flags, "Flags"));
        }
#endif
        return DXGI_ERROR_WAS_STILL_DRAWING;
      }
    } else {
      // SDK normally serializes this interface. A concurrent caller cancels
      // an optional hold before it has to wait for the prior real Present.
      if (!lock.try_lock()) {
        timing_->Suspend();
        lock.lock();
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool trace = xefg_stage_timing::Enabled();
    const auto attempt = ++attempt_;
    const auto sequence = sequence_ + 1;
#endif
    const bool display_paced = (interval != 0 || fullscreen_
                                || (chain_flags_ & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) == 0
                                || (flags & DXGI_PRESENT_ALLOW_TEARING) == 0);
    StagedOutput::Transfer transfer;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto copy_begin = (trace ? OutputQpc() : 0);
#endif
    const auto prepared = staged_.Begin(physical_.Get(), nonblocking, &transfer);
    if (FAILED(prepared)) {
      timing_->Suspend();
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputCopyRejected", TraceLoggingLevel(5),
                          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
                          TraceLoggingUInt64(epoch_.load(std::memory_order_relaxed), "Epoch"),
                          TraceLoggingUInt64(attempt, "Attempt"), TraceLoggingUInt64(handoff, "HandoffQpc"),
                          TraceLoggingUInt32(thread, "ThreadId"), TraceLoggingHResult(prepared, "Result"));
      }
#endif
      return prepared;
    }
    const auto now = OutputQpc();
    const auto plan = timing_->Select(now, thread, !display_paced && !nonblocking && queue_ != nullptr);
    [[maybe_unused]] const auto waited = (plan.target > now && timing_->WaitUntil(plan.target));
    const auto entry = OutputQpc();
    const auto result = raw_present();
    const bool accepted = result == S_OK;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto returned = (trace ? OutputQpc() : 0);
    if (accepted) ++sequence_;
#endif
    staged_.Finish(result, physical_->GetCurrentBackBufferIndex() != transfer.destination_index);
    timing_->Sent(entry, accepted, result == DXGI_ERROR_WAS_STILL_DRAWING);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) {
      TraceLoggingWrite(
          xefg_stage_timing::Provider(), "StandaloneXeFGOutputPresent", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue_.Get()), "Queue"),
          TraceLoggingUInt64(epoch_.load(std::memory_order_relaxed), "Epoch"),
          TraceLoggingUInt64(attempt, "Attempt"), TraceLoggingUInt64(sequence, "Sequence"),
          TraceLoggingUInt64(handoff, "HandoffQpc"), TraceLoggingUInt64(now, "HeadQpc"),
          TraceLoggingInt64(plan.target, "PlannedQpc"), TraceLoggingUInt64(entry, "PresentEnterQpc"),
          TraceLoggingUInt64(returned, "PresentReturnQpc"), TraceLoggingUInt32(thread, "ThreadId"),
          TraceLoggingUInt32(plan.application_thread, "ApplicationThreadId"),
          TraceLoggingBool(plan.application_in_present, "ApplicationInPresent"),
          TraceLoggingBool(display_paced, "DisplayPaced"), TraceLoggingBool(waited, "Waited"),
          TraceLoggingString(nonblocking ? "nonblocking" : display_paced ? "display-paced"
                             : plan.application_in_present || plan.application_thread == thread ? "application"
                             : plan.target <= now ? "immediate" : waited ? "timer" : "cancelled", "Reason"),
          TraceLoggingBool(accepted, "Accepted"), TraceLoggingHResult(result, "Result"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(staged_.Fence()), "CopyFence"),
          TraceLoggingUInt64(transfer.fence_value, "CopyFenceValue"),
          TraceLoggingUInt64(copy_begin, "CopySubmitBeginQpc"), TraceLoggingUInt64(now, "CopySubmitEndQpc"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(transfer.source), "StageBuffer"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(transfer.destination), "DestinationBuffer"),
          TraceLoggingUInt32(transfer.destination_index, "DestinationSlot"),
          TraceLoggingUInt32(transfer.slot, "Slot"), TraceLoggingUInt32(interval, "Interval"),
          TraceLoggingUInt32(flags, "Flags"), TraceLoggingBool(is_present1, "Present1"));
    }
#endif
    if (FAILED(result) && result != DXGI_ERROR_WAS_STILL_DRAWING) {
      timing_->Suspend();
    }
    return result;
  }

  const ComPtr<IDXGISwapChain4> physical_;
  const ComPtr<IDXGIFactory2> factory_;
  ComPtr<ID3D12CommandQueue> queue_;
  const std::shared_ptr<Timing> timing_;
  StagedOutput staged_;
  std::shared_mutex present_mutex_;
  std::atomic<ULONG> references_{1};
  std::atomic_uint64_t epoch_{1};
  UINT chain_flags_ = 0;
  bool fullscreen_ = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t attempt_ = 0;
  uint64_t sequence_ = 0;
#endif
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
