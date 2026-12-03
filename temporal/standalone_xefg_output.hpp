/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <thread>
#include <utility>
#include <vector>

#include "standalone_xefg_pacing_policy.hpp"
#include "standalone_xefg_output_factory.hpp"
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

class SwapChain;

// Source cadence belongs to the application queue. GPU-ready observations
// use a private fence on that queue, separate from the SDK's output queue.
class Timing : public std::enable_shared_from_this<Timing> {
 public:
  struct Arrival {
    PacingPolicy::Slot slot;
    uint64_t generation = 0;
    uint32_t source_id = 0;
    DWORD application_thread = 0;
    bool application_in_present = false;
    bool scoped_source = false;
  };

  struct ReleaseTime {
    int64_t target = 0;
    int64_t source_ready = 0;
    int64_t batch_base = 0;
    bool scheduled = false;
  };

  explicit Timing(ID3D12CommandQueue* source_queue, std::shared_ptr<PhysicalOutput> physical = {},
                  bool foreground_writer = true) noexcept
      : physical_(std::move(physical)), foreground_writer_(foreground_writer), source_queue_(source_queue) {
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    frequency_ = frequency.QuadPart;
    cancel_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                  TIMER_MODIFY_STATE | SYNCHRONIZE);
    ComPtr<ID3D12Device> device;
    if (source_queue_ == nullptr || FAILED(source_queue_->GetDevice(IID_PPV_ARGS(&device)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&source_fence_)))) return;
    source_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (source_event_ == nullptr) return;
    source_progress_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    source_wait_ = CreateThreadpoolWait(
        +[](PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
          auto& timing = *static_cast<Timing*>(context);
          std::unique_lock lock(timing.mutex_);
          timing.armed_source_ = false;
          timing.RefreshSources();
        }, this, nullptr);
  }
  Timing(const Timing&) = delete;
  Timing& operator=(const Timing&) = delete;
  ~Timing() {
    if (source_wait_ != nullptr) {
      {
        std::unique_lock lock(mutex_);
        stopping_ = true;
      }
      SetThreadpoolWait(source_wait_, nullptr, nullptr);
      WaitForThreadpoolWaitCallbacks(source_wait_, TRUE);
      CloseThreadpoolWait(source_wait_);
      if (next_source_signal_ > source_fence_->GetCompletedValue()) {
        source_fence_->SetEventOnCompletion(next_source_signal_, nullptr);
      }
    }
    if (source_progress_ != nullptr) CloseHandle(source_progress_);
    if (source_event_ != nullptr) CloseHandle(source_event_);
    if (timer_ != nullptr) CloseHandle(timer_);
    if (cancel_ != nullptr) CloseHandle(cancel_);
  }

  bool Available() const noexcept {
    return frequency_ > 0 && cancel_ != nullptr && timer_ != nullptr;
  }

  const std::shared_ptr<PhysicalOutput> physical_;
  const bool foreground_writer_;
  SwapChain* presenter = nullptr;  // Borrowed while the corresponding SDK proxy is live.

  void BeginApplication(bool eligible, uint32_t source_id) noexcept {
    std::unique_lock lock(mutex_);
    application_thread_ = GetCurrentThreadId();
    application_in_present_ = true;
    application_entry_ = 0;
    if (!eligible) {
      ResetSchedule();
      return;
    }
    eligible_ = true;
    application_entry_ = OutputQpc();
    policy_.ObserveSource(application_entry_, true);
    auto& stamp = sources_[source_index_++ % sources_.size()];
    stamp = {.entry = application_entry_, .source_id = source_id};
    if (source_wait_ != nullptr && SUCCEEDED(source_queue_->Signal(source_fence_.Get(), next_source_signal_ + 1))) {
      stamp.fence = ++next_source_signal_;
      RefreshSources();
    }
  }

  void EndApplicationCall() noexcept {
    std::unique_lock lock(mutex_);
    application_in_present_ = false;
    application_entry_ = 0;
  }

  void EndApplication(bool accepted_pair) noexcept {
    std::unique_lock lock(mutex_);
    if (!accepted_pair) {
      ResetSchedule();
    }
  }

  void Suspend() noexcept {
    std::unique_lock lock(mutex_);
    ResetSchedule();
  }

  void BeginOutputChange() noexcept {
    std::unique_lock lock(mutex_);
    ++output_changes_;
    ResetSchedule();
  }

  void EndOutputChange() noexcept {
    std::unique_lock lock(mutex_);
    --output_changes_;
  }

  Arrival Assign(int64_t now, DWORD caller, bool paced) noexcept {
    std::unique_lock lock(mutex_);
    // A callback on the thread inside the Intel proxy call can use that
    // source's stamp. Other callbacks keep the burst's existing clock.
    const auto scope = (application_in_present_ && caller == application_thread_ ? application_entry_ : 0);
    const auto slot = (paced && eligible_ && output_changes_ == 0 ? policy_.Assign(now, scope) : PacingPolicy::Slot{});
    const auto* stamp = FindSource(slot.source_entry);
    const auto source_id = (stamp != nullptr ? stamp->source_id : 0u);
    return {.slot = slot, .generation = generation_, .source_id = source_id,
            .application_thread = application_thread_, .application_in_present = application_in_present_,
            .scoped_source = scope != 0 && slot.source_entry == scope};
  }

  void Returned(const Arrival& arrival, int64_t now) noexcept {
    if (arrival.slot.batch == 0) return;
    std::unique_lock lock(mutex_);
    if (generation_ == arrival.generation) {
      policy_.Returned(arrival.slot.batch, now);
    }
  }

  bool BeginRelease(const Arrival& arrival) noexcept {
    std::unique_lock lock(mutex_);
    if (generation_ != arrival.generation || !eligible_ || output_changes_ != 0 || arrival.slot.step <= 0) return false;
    ResetEvent(cancel_);
    return true;
  }

  // Resolve the observed source clock once at the batch head. The worker
  // can already hold the output when the application's queued fence fires.
  void AwaitSource(const Arrival& arrival) noexcept {
    if (source_progress_ == nullptr || source_wait_ == nullptr || arrival.slot.source_entry <= 0) return;
    const auto max_wait = frequency_ / 20;
    const auto min_wait = frequency_ / 250;
    const auto source_wait = (arrival.slot.step < max_wait / 4 ? arrival.slot.step * 4 : max_wait);
    const auto deadline = OutputQpc() + (source_wait < min_wait ? min_wait : source_wait);
    const HANDLE events[]{cancel_, source_progress_};
    for (;;) {
      {
        std::unique_lock lock(mutex_);
        if (generation_ != arrival.generation || !eligible_ || output_changes_ != 0) return;
        RefreshSources();
        const auto* stamp = FindSource(arrival.slot.source_entry);
        if (stamp == nullptr || stamp->fence == 0 || stamp->ready != 0) return;
        ResetEvent(source_progress_);
      }
      const auto remaining = deadline - OutputQpc();
      if (remaining <= 0) return;
      const auto timeout_ms = static_cast<DWORD>((remaining * 1000 + frequency_ - 1) / frequency_);
      if (WaitForMultipleObjects(2, events, FALSE, timeout_ms) != WAIT_OBJECT_0 + 1) return;
    }
  }

  ReleaseTime Schedule(const Arrival& arrival, int64_t now, bool paced) noexcept {
    std::unique_lock lock(mutex_);
    if (generation_ != arrival.generation || !eligible_ || output_changes_ != 0 || !paced
        || WaitForSingleObject(cancel_, 0) != WAIT_TIMEOUT) {
      if (generation_ == arrival.generation) {
        static_cast<void>(policy_.Schedule(arrival.slot, 0, now, false));
      }
      return {.target = now};
    }
    if (source_wait_ != nullptr) {
      RefreshSources();
    }
    const auto* stamp = FindSource(arrival.slot.source_entry);
    const auto gpu_ready = (stamp != nullptr ? stamp->ready : 0);
    const auto target = policy_.Schedule(arrival.slot, gpu_ready, now, true);
    return {.target = target, .source_ready = gpu_ready, .batch_base = policy_.BatchBase(), .scheduled = true};
  }

  void Expedite() const noexcept { SetEvent(cancel_); }

  // Only the physical presenter waits for a release time.
  bool WaitUntil(int64_t target) const noexcept {
    const auto remaining = target - OutputQpc();
    if (remaining <= 0) return true;
    const auto ticks_100ns = static_cast<double>(remaining) * 10'000'000.0 / static_cast<double>(frequency_);
    LARGE_INTEGER due{.QuadPart = -static_cast<int64_t>(std::ceil(ticks_100ns))};
    if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) return false;
    const HANDLE events[] = {cancel_, timer_};
    return WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
  }

  void Sent(const Arrival& arrival, int64_t entry, bool accepted, bool backpressured) noexcept {
    std::unique_lock lock(mutex_);
    if (arrival.generation == generation_) {
      policy_.OnSent(entry, accepted, backpressured);
    }
  }

  HRESULT Failure() const noexcept { return failure_.load(std::memory_order_acquire); }

  void Fail(HRESULT error) noexcept {
    HRESULT previous = S_OK;
    failure_.compare_exchange_strong(previous, error, std::memory_order_acq_rel);
    Suspend();
  }

 private:
  struct Stamp {
    int64_t entry = 0;
    uint32_t source_id = 0;
    uint64_t fence = 0;
    int64_t ready = 0;
  };

  void ResetSchedule() noexcept {
    if (eligible_) ++generation_;
    eligible_ = false;
    policy_.Reset();
    Expedite();
  }

  const Stamp* FindSource(int64_t entry) const noexcept {
    if (entry <= 0) return nullptr;
    for (const auto& stamp : sources_) {
      if (stamp.entry == entry) return &stamp;
    }
    return nullptr;
  }

  void RefreshSources() noexcept {
    if (stopping_) return;
    const auto completed = source_fence_->GetCompletedValue();
    if (completed == UINT64_MAX) return;
    const auto observed = OutputQpc();
    bool advanced = false;
    for (auto& stamp : sources_) {
      if (stamp.fence != 0 && stamp.fence <= completed && stamp.ready == 0) {
        stamp.ready = observed;
        advanced = true;
      }
    }
    if (advanced && source_progress_ != nullptr) SetEvent(source_progress_);
    if (completed < next_source_signal_ && !armed_source_) {
      SetThreadpoolWait(source_wait_, source_event_, nullptr);
      armed_source_ = SUCCEEDED(source_fence_->SetEventOnCompletion(completed + 1, source_event_));
      if (!armed_source_) {
        SetThreadpoolWait(source_wait_, nullptr, nullptr);
      }
    }
  }

  std::shared_mutex mutex_;
  PacingPolicy policy_;
  const ComPtr<ID3D12CommandQueue> source_queue_;
  ComPtr<ID3D12Fence> source_fence_;
  std::array<Stamp, 16> sources_{};
  uint64_t source_index_ = 0;
  uint64_t next_source_signal_ = 0;
  uint64_t generation_ = 1;
  HANDLE source_event_ = nullptr;
  HANDLE source_progress_ = nullptr;
  PTP_WAIT source_wait_ = nullptr;
  HANDLE cancel_ = nullptr;
  HANDLE timer_ = nullptr;
  int64_t frequency_ = 0;
  int64_t application_entry_ = 0;
  DWORD application_thread_ = 0;
  unsigned output_changes_ = 0;
  std::atomic<HRESULT> failure_{S_OK};
  bool eligible_ = false;
  bool application_in_present_ = false;
  bool armed_source_ = false;
  bool stopping_ = false;
};

// SDK calls reserve staging slots. A single worker makes the real flip in
// FIFO order and releases the staging slot only after the GPU copy retires.
class SwapChain final : public IDXGISwapChain4 {
 public:
  static HRESULT Wrap(IDXGISwapChain4* physical, IDXGIFactory2* factory, ID3D12CommandQueue* producer,
                      ID3D12CommandQueue* display_queue, void* context, IDXGISwapChain1** output) noexcept {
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
    auto* wrapper = new (std::nothrow) SwapChain(physical, factory, producer, display_queue, timing, desc.Flags);
    if (wrapper == nullptr) return S_FALSE;
    if (FAILED(wrapper->staged_.Initialize(producer, display_queue, physical, desc.BufferCount))) {
      wrapper->Release();
      return S_FALSE;
    }
    try {
      wrapper->worker_ = std::thread([wrapper] { wrapper->Run(); });
    } catch (...) {
      wrapper->Release();
      return S_FALSE;
    }
    if (timing->physical_ != nullptr && timing->foreground_writer_) {
      timing->physical_->ChangeWriter(nullptr, wrapper);
    }
    timing->presenter = wrapper;
    *output = wrapper;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      ComPtr<ID3D12Resource> source;
      wrapper->staged_.GetBuffer(wrapper->staged_.Current(), IID_PPV_ARGS(&source));
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputAttach", TraceLoggingLevel(5),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(wrapper), "Output"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical), "SwapChain"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(display_queue), "Queue"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(producer), "ProducerQueue"),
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

  bool TryHandoffTo(SwapChain* next, uint64_t expected_outputs) noexcept {
    if (next == nullptr || timing_->physical_ == nullptr || next->timing_->physical_ != timing_->physical_) return false;
    std::unique_lock present(present_mutex_, std::try_to_lock);
    if (!present.owns_lock()) return false;
    std::unique_lock work(work_mutex_, std::try_to_lock);
    if (!work.owns_lock() || pending_ != 0 || !recovered_bases_.empty() || presenting_
        || sequence_ != expected_outputs || !staged_.DisplayIdle()) return false;
    return timing_->physical_->ChangeWriter(this, next);
  }

  uint64_t SubmittedSequence() const noexcept { return submitted_sequence_.load(std::memory_order_acquire); }

  uint64_t BeginConfirmingOutputs() noexcept {
    std::unique_lock lock(work_mutex_);
    confirmed_sequence_ = sequence_;
    return sequence_;
  }

  bool ConfirmOutputs(uint64_t sequence) noexcept {
    {
      std::unique_lock lock(work_mutex_);
      if (discard_unconfirmed_) return false;
      confirmed_sequence_ = sequence;
    }
    work_changed_.notify_all();
    return true;
  }

  bool HasUnconfirmedOutputs() noexcept {
    std::unique_lock lock(work_mutex_);
    return confirmed_sequence_.has_value() && sequence_ > *confirmed_sequence_;
  }

  void StopReceivingOutputs() noexcept {
    {
      std::unique_lock lock(work_mutex_);
      stopping_ = true;
      staged_.StopAdmission();
      timing_->Suspend();
    }
    work_changed_.notify_all();
  }

  bool RetireTo(SwapChain* next, std::deque<BaseFrame>* bases) noexcept {
    const auto& output = timing_->physical_;
    if (next == nullptr || output == nullptr || next->timing_->physical_ != output) return false;
    {
      std::unique_lock work(work_mutex_);
      // Only actual physical submissions are serialized across the boundary.
      // The old worker and its staged resources can retire on their own queues.
      auto submission = output->LockSubmission();
      if (!output->ChangeWriter(this, next)) return false;
      while (!bases->empty() && bases->front().delivery == BaseDelivery::SDK
             && bases->front().output_sequence <= SubmittedSequence()) {
        bases->pop_front();
      }
      {
        std::unique_lock next_work(next->work_mutex_);
        next->recovered_bases_.swap(*bases);
      }
      stopping_ = true;
      staged_.StopAdmission();
      timing_->Suspend();
    }
    work_changed_.notify_all();
    next->work_changed_.notify_all();
    return true;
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
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override {
    const auto result = physical_->GetDevice(iid, value);
    if (SUCCEEDED(result) && iid == __uuidof(ID3D12CommandQueue) && *value != nullptr && producer_ != display_queue_) {
      static_cast<ID3D12CommandQueue*>(*value)->Release();
      return producer_->QueryInterface(iid, value);
    }
    return result;
  }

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
    flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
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
    flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    return ChangeOutput([&] {
      DXGI_SWAP_CHAIN_DESC1 desc{};
      if (const auto hr = physical_->GetDesc1(&desc); FAILED(hr)) return hr;
      const auto buffers = (count != 0 ? count : desc.BufferCount);
      if (buffers < 2 || buffers > DXGI_MAX_SWAP_CHAIN_BUFFERS) return DXGI_ERROR_INVALID_CALL;
      ComPtr<IUnknown> expected;
      if (FAILED(producer_.As(&expected))) return DXGI_ERROR_INVALID_CALL;
      std::array<IUnknown*, DXGI_MAX_SWAP_CHAIN_BUFFERS> display_queues{};
      for (UINT index = 0; index < buffers; ++index) {
        if (nodes != nullptr && nodes[index] > 1) return DXGI_ERROR_UNSUPPORTED;
        if (queues != nullptr) {
          ComPtr<IUnknown> actual;
          if (queues[index] == nullptr || FAILED(queues[index]->QueryInterface(IID_PPV_ARGS(&actual)))
              || actual != expected) return DXGI_ERROR_UNSUPPORTED;
          display_queues[index] = display_queue_.Get();
        }
      }
      const auto result = staged_.ResizeBuffers(physical_.Get(), count, width, height, format, [&] {
        return physical_->ResizeBuffers1(count, width, height, format, flags, nodes,
                                         queues != nullptr ? display_queues.data() : nullptr);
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
    if (timing_->physical_ == nullptr || !timing_->physical_->ManagedHandoff()) return physical_->SetBackgroundColor(color);
    return ChangeOutput([&] { return physical_->SetBackgroundColor(color); });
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
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override { return staged_.SetMaximumLatency(value); }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override { return staged_.GetMaximumLatency(value); }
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
    const auto& output = timing_->physical_;
    if (output != nullptr && !output->CanPresent(this)) {
      return (output->color_space.load(std::memory_order_acquire) == space ? S_OK : DXGI_ERROR_INVALID_CALL);
    }
    return ChangeOutput([&] {
      const auto result = physical_->SetColorSpace1(space);
      if (SUCCEEDED(result) && output != nullptr) {
        output->color_space.store(space, std::memory_order_release);
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* data) override {
    return ChangeOutput([&] { return physical_->SetHDRMetaData(type, size, data); });
  }

 private:
  SwapChain(IDXGISwapChain4* physical, IDXGIFactory2* factory, ID3D12CommandQueue* producer, ID3D12CommandQueue* display_queue,
            const std::shared_ptr<Timing>& timing, UINT flags) noexcept
      : physical_(physical), factory_(factory), producer_(producer), display_queue_(display_queue), timing_(timing), chain_flags_(flags) {}

  ~SwapChain() {
    if (!worker_.joinable()) return;
    timing_->BeginOutputChange();
    {
      std::unique_lock lock(work_mutex_);
      stopping_ = true;
    }
    work_changed_.notify_all();
    worker_.join();
    if (timing_->physical_ != nullptr) {
      timing_->physical_->ChangeWriter(this, nullptr);
    }
    timing_->presenter = nullptr;
    timing_->EndOutputChange();
  }

  struct Output {
    Timing::Arrival arrival;
    std::vector<RECT> dirty_rects;
    RECT scroll_rect{};
    POINT scroll_offset{};
    int64_t handoff = 0;
    uint64_t sequence = 0;
    uint64_t epoch = 0;
    DWORD caller = 0;
    UINT slot = 0;
    UINT interval = 0;
    UINT flags = 0;
    bool present1 = false;
    bool parameters = false;
    bool scroll = false;
    bool display_paced = false;
  };

  template <class Change>
  HRESULT ChangeOutput(const Change& change) noexcept {
    timing_->BeginOutputChange();
    std::unique_lock lock(present_mutex_);
    const auto& output = timing_->physical_;
    if (output != nullptr && !output->CanPresent(this)) {
      timing_->EndOutputChange();
      return DXGI_ERROR_INVALID_CALL;
    }
    {
      std::unique_lock work(work_mutex_);
      work_changed_.wait(work, [this] { return stopping_ || (pending_ == 0 && recovered_bases_.empty() && !presenting_); });
    }
    auto submission = (output != nullptr ? output->LockSubmission() : std::unique_lock<std::shared_mutex>{});
    if (output != nullptr && !output->CanPresent(this)) {
      timing_->EndOutputChange();
      return DXGI_ERROR_INVALID_CALL;
    }
    const auto result = change();
    if (SUCCEEDED(result)) {
      epoch_.fetch_add(1, std::memory_order_relaxed);
    }
    timing_->EndOutputChange();
    return result;
  }

  HRESULT PresentOutput(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, bool is_present1) noexcept {
    if ((flags & DXGI_PRESENT_TEST) != 0) {
      return (is_present1 ? physical_->Present1(interval, flags, parameters) : physical_->Present(interval, flags));
    }
    const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    Output item{.handoff = OutputQpc(), .caller = GetCurrentThreadId(), .interval = interval,
                .flags = flags, .present1 = is_present1, .parameters = parameters != nullptr};
    if (parameters != nullptr) {
      if ((parameters->DirtyRectsCount != 0 && parameters->pDirtyRects == nullptr)
          || ((parameters->pScrollRect == nullptr) != (parameters->pScrollOffset == nullptr))) return E_INVALIDARG;
      if (parameters->DirtyRectsCount != 0) {
        try {
          item.dirty_rects.assign(parameters->pDirtyRects, parameters->pDirtyRects + parameters->DirtyRectsCount);
        } catch (...) {
          return E_OUTOFMEMORY;
        }
      }
      if (parameters->pScrollRect != nullptr) {
        item.scroll = true;
        item.scroll_rect = *parameters->pScrollRect;
        item.scroll_offset = *parameters->pScrollOffset;
      }
    }

    std::shared_lock lock(present_mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      lock.lock();
    }
    if (timing_->physical_ != nullptr && !timing_->physical_->CanPresent(this)) return DXGI_ERROR_INVALID_CALL;
    if (const auto error = timing_->Failure(); FAILED(error)) return error;
    item.display_paced = (interval != 0 || fullscreen_ || (chain_flags_ & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) == 0
                          || (flags & DXGI_PRESENT_ALLOW_TEARING) == 0);
    bool at_wrap = false;
    for (;;) {
      std::unique_lock work(work_mutex_, std::defer_lock);
      if (nonblocking) {
        if (!work.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
      } else {
        work.lock();
      }
      if (stopping_) return DXGI_ERROR_INVALID_CALL;
      uint64_t handoff_value = 0;
      const auto admit = staged_.Admit(nonblocking, &item.slot, &handoff_value);
      if (admit == S_OK) {
        item.sequence = ++sequence_;
        item.epoch = epoch_.load(std::memory_order_relaxed);
        item.arrival = timing_->Assign(item.handoff, item.caller, !item.display_paced);
        at_wrap = !nonblocking && !staged_.Writable();
        if (at_wrap) {
          capacity_pressure_ = true;
          timing_->Expedite();
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        if (xefg_stage_timing::Enabled()) {
          TraceLoggingWrite(
              xefg_stage_timing::Provider(), "StandaloneXeFGOutputAdmitted", TraceLoggingLevel(5),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
              TraceLoggingUInt64(item.epoch, "Epoch"), TraceLoggingUInt64(item.sequence, "Sequence"),
              TraceLoggingUInt64(item.handoff, "HandoffQpc"), TraceLoggingUInt64(OutputQpc(), "AdmitQpc"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(staged_.HandoffFence()), "HandoffFence"),
              TraceLoggingUInt64(handoff_value, "HandoffFenceValue"),
              TraceLoggingUInt32(item.caller, "ThreadId"), TraceLoggingUInt32(item.slot, "Slot"),
              TraceLoggingUInt32(static_cast<uint32_t>(pending_ + 1 + (presenting_ ? 1 : 0)), "QueueDepth"),
              TraceLoggingUInt32(item.arrival.source_id, "TimingSourceId"),
              TraceLoggingUInt64(item.arrival.slot.batch, "TimingBatch"),
              TraceLoggingUInt64(item.arrival.generation, "TimingGeneration"),
              TraceLoggingUInt32(item.arrival.slot.position, "BatchPosition"),
              TraceLoggingBool(item.arrival.scoped_source, "ScopedSource"),
              TraceLoggingBool(at_wrap, "CapacityWait"));
        }
#endif
        // A queued item still owns a staging slot, so the FIFO cannot be
        // larger than the virtual ring. The worker holds its head separately.
        jobs_[(head_ + pending_) % jobs_.size()] = std::move(item);
        ++pending_;
        if (confirmed_sequence_.has_value() && sequence_ > *confirmed_sequence_
            && sequence_ - *confirmed_sequence_ > staged_.BufferCount()) {
          // The SDK filled the ring before it could return the group count.
          // Let the worker release these slots and recover B from the host.
          discard_unconfirmed_ = true;
        }
        work.unlock();
        work_changed_.notify_all();
        break;
      }
      if (admit != DXGI_ERROR_WAS_STILL_DRAWING) return admit;
      if (nonblocking) {
        if (waiting_for_confirmation_ && sequence_ >= *confirmed_sequence_
            && sequence_ - *confirmed_sequence_ >= staged_.BufferCount()) {
          discard_unconfirmed_ = true;
          work_changed_.notify_all();
        }
        return admit;
      }
      capacity_pressure_ = true;
      timing_->Expedite();
      work.unlock();
      if (const auto available = staged_.WaitWritable(true); FAILED(available)) return available;
    }
    if (at_wrap) {
      // Acceptance has happened. Await only the next writable slot to keep
      // the SDK from writing a slot that the worker is still reading.
      if (const auto failure = staged_.WaitWritable(); FAILED(failure)
          && (timing_->physical_ == nullptr || timing_->physical_->CanPresent(this))) {
        timing_->Fail(failure);
      }
    }
    const auto sdk_return = OutputQpc();
    timing_->Returned(item.arrival, sdk_return);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(
          xefg_stage_timing::Provider(), "StandaloneXeFGOutputReturned", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
          TraceLoggingUInt64(item.epoch, "Epoch"), TraceLoggingUInt64(item.sequence, "Sequence"),
          TraceLoggingUInt64(sdk_return, "ReturnQpc"), TraceLoggingUInt32(item.caller, "ThreadId"));
    }
#endif
    return S_OK;
  }

  void Run() noexcept {
    SetThreadDescription(GetCurrentThread(), L"Nexus XeFG output");
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto display_priority = display_queue_->GetDesc().Priority;
#endif
    uint64_t last_batch = 0;
    uint64_t last_generation = 0;
    auto* output = timing_->physical_.get();
    const bool managed = output != nullptr && output->ManagedHandoff();
    for (;;) {
      Output item;
      BaseFrame recovered;
      {
        std::unique_lock lock(work_mutex_);
        work_changed_.wait(lock, [this] { return pending_ != 0 || !recovered_bases_.empty() || stopping_; });
        if (!recovered_bases_.empty()) {
          recovered = std::move(recovered_bases_.front());
          recovered_bases_.pop_front();
          item.handoff = OutputQpc();
          item.interval = recovered.interval;
          item.flags = recovered.flags;
          item.display_paced = true;
        } else {
          if (pending_ == 0) return;
          item = std::move(jobs_[head_]);
          head_ = (head_ + 1) % jobs_.size();
          --pending_;
        }
        presenting_ = true;
      }
      auto result = timing_->Failure();
      StagedOutput::Transfer transfer;
      [[maybe_unused]] const auto copy_begin = OutputQpc();
      if (SUCCEEDED(result)) {
        // Use the current physical buffer while this worker owns it. The
        // copy can run during the cadence wait, and the physical Present is
        // ordered after the copy on the same DIRECT queue.
        result = staged_.Begin(physical_.Get(), item.slot, &transfer, output, this,
                               recovered.image != nullptr ? &recovered : nullptr);
      }
      [[maybe_unused]] const auto copy_end = OutputQpc();
      bool can_pace = false;
      if (result == S_OK) {
        std::unique_lock lock(work_mutex_);
        // The copy can free a virtual slot before the SDK returns its count.
        // The worker must not hand an unconfirmed B to DXGI at that point.
        const auto confirmed = [&] { return !confirmed_sequence_.has_value() || item.sequence <= *confirmed_sequence_; };
        waiting_for_confirmation_ = !confirmed();
        work_changed_.wait(lock, [&] { return stopping_ || confirmed() || discard_unconfirmed_; });
        waiting_for_confirmation_ = false;
        if (confirmed()) {
          can_pace = !stopping_ && !capacity_pressure_ && !item.display_paced && timing_->BeginRelease(item.arrival);
        } else {
          result = S_FALSE;
        }
      }
      if (can_pace && (last_batch != item.arrival.slot.batch || last_generation != item.arrival.generation)) {
        timing_->AwaitSource(item.arrival);
        last_batch = item.arrival.slot.batch;
        last_generation = item.arrival.generation;
      }
      const auto head = OutputQpc();
      const auto plan = timing_->Schedule(item.arrival, head, can_pace);
      const bool waiting_for_target = plan.target > OutputQpc();
      [[maybe_unused]] const bool waited = waiting_for_target && timing_->WaitUntil(plan.target);
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto completed = (transfer.fence_value != 0 ? staged_.Fence()->GetCompletedValue() : 0);
      const auto ready = (completed != 0 && completed != UINT64_MAX && transfer.fence_value <= completed ? OutputQpc() : 0);
#endif
      auto entry = OutputQpc();
      bool issued = false;
      bool backpressured = false;
      if (result == S_OK) {
        const DXGI_PRESENT_PARAMETERS damage{
            .DirtyRectsCount = static_cast<UINT>(item.dirty_rects.size()),
            .pDirtyRects = item.dirty_rects.empty() ? nullptr : item.dirty_rects.data(),
            .pScrollRect = item.scroll ? &item.scroll_rect : nullptr,
            .pScrollOffset = item.scroll ? &item.scroll_offset : nullptr};
        const UINT physical_flags = item.flags & ~DXGI_PRESENT_DO_NOT_WAIT;
        // Retry actual DXGI backpressure here, outside the ownership lock.
        // Closing an old lane must be able to cancel its unaccepted Present.
        const UINT flags = physical_flags | (managed ? DXGI_PRESENT_DO_NOT_WAIT : 0u);
        for (;;) {
          {
            auto submission = (output != nullptr ? output->LockSubmission() : std::unique_lock<std::shared_mutex>{});
            if (output != nullptr && !output->CanPresent(this)) {
              result = S_FALSE;
              break;
            }
            entry = OutputQpc();
            issued = true;
            result = (item.present1 ? physical_->Present1(item.interval, flags, item.parameters ? &damage : nullptr)
                                    : physical_->Present(item.interval, flags));
            if (result == S_OK && item.sequence != 0) {
              submitted_sequence_.store(item.sequence, std::memory_order_release);
            }
          }
          if (result != DXGI_ERROR_WAS_STILL_DRAWING) break;
          backpressured = true;
          if (!managed) break;
          Sleep(1);
        }
      }
      [[maybe_unused]] const auto returned = OutputQpc();
      if (FAILED(result)) {
        staged_.Fail(result);
        timing_->Fail(result);
      }
      timing_->Sent(item.arrival, entry, result == S_OK, backpressured);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        TraceLoggingWrite(
            xefg_stage_timing::Provider(), "StandaloneXeFGOutputPresent", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(display_queue_.Get()), "Queue"),
            TraceLoggingUInt64(item.epoch, "Epoch"), TraceLoggingUInt64(item.sequence, "Attempt"),
            TraceLoggingUInt64(item.sequence, "Sequence"), TraceLoggingUInt64(item.handoff, "HandoffQpc"),
            TraceLoggingUInt64(recovered.source_sequence, "RecoveredSourceSequence"),
            TraceLoggingUInt64(head, "HeadQpc"), TraceLoggingInt64(plan.target, "PlannedQpc"),
            TraceLoggingUInt64(item.arrival.slot.batch, "TimingBatch"),
            TraceLoggingUInt64(item.arrival.generation, "TimingGeneration"),
            TraceLoggingUInt32(item.arrival.slot.position, "BatchPosition"),
            TraceLoggingUInt64(plan.batch_base, "BatchBaseQpc"),
            TraceLoggingUInt64(issued ? entry : 0, "PresentEnterQpc"), TraceLoggingUInt64(returned, "PresentReturnQpc"),
            TraceLoggingUInt32(GetCurrentThreadId(), "ThreadId"),
            TraceLoggingUInt32(item.caller, "ProducerThreadId"),
            TraceLoggingInt32(display_priority, "QueuePriority"),
            TraceLoggingUInt32(item.arrival.application_thread, "ApplicationThreadId"),
            TraceLoggingBool(item.arrival.application_in_present, "ApplicationInPresent"),
            TraceLoggingBool(item.display_paced, "DisplayPaced"), TraceLoggingBool(waited, "Waited"),
            TraceLoggingString(!issued && result == S_FALSE ? "retired" : item.display_paced ? "display-paced" : waited ? "timer"
                               : waiting_for_target ? "cancelled" : plan.scheduled ? "deadline-due" : "immediate", "Reason"),
            TraceLoggingBool(issued, "Issued"), TraceLoggingBool(result == S_OK, "Accepted"),
            TraceLoggingHResult(result, "Result"), TraceLoggingUInt64(plan.source_ready, "SourceReadyObservedQpc"),
            TraceLoggingUInt64(ready, "CopyReadyObservedQpc"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(staged_.Fence()), "CopyFence"),
            TraceLoggingUInt64(transfer.fence_value, "CopyFenceValue"),
            TraceLoggingUInt64(copy_begin, "CopySubmitBeginQpc"), TraceLoggingUInt64(copy_end, "CopySubmitEndQpc"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(transfer.source), "StageBuffer"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(transfer.destination), "DestinationBuffer"),
            TraceLoggingUInt32(transfer.destination_index, "DestinationSlot"),
            TraceLoggingUInt32(item.slot, "Slot"), TraceLoggingUInt32(item.interval, "Interval"),
            TraceLoggingUInt32(item.flags, "Flags"), TraceLoggingBool(item.present1, "Present1"));
      }
#endif
      {
        std::unique_lock lock(work_mutex_);
        presenting_ = false;
        if (staged_.Writable()) {
          capacity_pressure_ = false;
        }
      }
      work_changed_.notify_all();
    }
  }

  const ComPtr<IDXGISwapChain4> physical_;
  const ComPtr<IDXGIFactory2> factory_;
  const ComPtr<ID3D12CommandQueue> producer_;
  const ComPtr<ID3D12CommandQueue> display_queue_;
  const std::shared_ptr<Timing> timing_;
  StagedOutput staged_;
  std::shared_mutex present_mutex_;
  std::mutex work_mutex_;
  std::condition_variable work_changed_;
  std::array<Output, DXGI_MAX_SWAP_CHAIN_BUFFERS> jobs_;
  std::deque<BaseFrame> recovered_bases_;
  std::thread worker_;
  size_t head_ = 0;
  size_t pending_ = 0;
  uint64_t sequence_ = 0;
  std::optional<uint64_t> confirmed_sequence_;
  std::atomic_uint64_t submitted_sequence_ = 0;
  std::atomic<ULONG> references_{1};
  std::atomic_uint64_t epoch_{1};
  UINT chain_flags_ = 0;
  bool fullscreen_ = false;
  bool presenting_ = false;
  bool capacity_pressure_ = false;
  bool waiting_for_confirmation_ = false;
  bool discard_unconfirmed_ = false;
  bool stopping_ = false;
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
