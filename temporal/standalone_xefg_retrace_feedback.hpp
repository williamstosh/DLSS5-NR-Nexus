/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct::retrace {

constexpr bool Eligible(bool strict_dx11_driver, UINT sync, UINT flags) noexcept {
  return strict_dx11_driver && sync == 0 && flags == DXGI_PRESENT_ALLOW_TEARING;
}

struct Source {
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  uint32_t present_id = 0;
  uint64_t binding = 0;
};

struct Base {
  Source source;
  uint32_t ordinal = 0;
  int64_t receipt_qpc = 0;
};

struct Statistics {
  uint64_t binding = 0;
  uint32_t ordinal = 0;
  int64_t sampling_qpc = 0;
  int64_t received_qpc = 0;
  int64_t sync_qpc = 0;
  uint32_t present_refresh = 0;
  uint32_t sync_refresh = 0;
};

struct Retrace {
  uint64_t binding = 0;
  uint64_t sequence = 0;
  int64_t entered_qpc = 0;
  int64_t returned_qpc = 0;
};

constexpr bool IsNext(const Source& base, const Source& current) noexcept {
  return base.epoch == current.epoch && current.epoch != 0 && base.binding == current.binding && current.binding != 0
      && current.sequence > base.sequence && current.sequence - base.sequence == 1
      && current.present_id > base.present_id && current.present_id - base.present_id == 1;
}

constexpr bool IsSubsequentRetrace(const Retrace& prior, const Retrace& next, uint64_t binding) noexcept {
  return prior.binding == binding && next.binding == binding
      && next.sequence > prior.sequence && next.sequence - prior.sequence == 1
      && prior.entered_qpc > 0 && prior.returned_qpc > prior.entered_qpc
      && next.entered_qpc >= prior.returned_qpc && next.returned_qpc > next.entered_qpc;
}

// This calculation does not own the gate, queue, or display worker. Its caller
// supplies a completed copy, the current writer's exact accepted B, a valid
// statistics receipt, and two successive verified waits on that physical output.
constexpr bool MayOpenBeforeSchedule(const Source& current, const Base& base,
                                     const Statistics& stats, const Retrace& prior, const Retrace& next,
                                     int64_t now_qpc, int64_t scheduled_qpc, bool copy_ready) noexcept {
  return copy_ready && now_qpc < scheduled_qpc && IsNext(base.source, current)
      && stats.binding == current.binding && base.ordinal != 0 && stats.ordinal == base.ordinal
      && base.receipt_qpc > 0 && stats.sampling_qpc >= base.receipt_qpc
      && stats.received_qpc >= stats.sampling_qpc && stats.received_qpc <= now_qpc
      && stats.present_refresh > 0 && stats.present_refresh == stats.sync_refresh
      && IsSubsequentRetrace(prior, next, current.binding)
      && stats.sync_qpc >= prior.entered_qpc && stats.sync_qpc <= prior.returned_qpc
      && next.entered_qpc > stats.sync_qpc && next.returned_qpc <= now_qpc;
}

struct BaseFrameProof {
  Base accepted;
  Statistics statistics;
};

class BaseFrameFeedback {
 public:
  void Reset(uint64_t binding) noexcept {
    const std::lock_guard lock(mutex_);
    binding_ = binding;
    accepted_ = {};
    statistics_ = {};
  }

  void Accept(const Base& base) noexcept {
    const std::lock_guard lock(mutex_);
    if (base.source.binding != binding_ || binding_ == 0 || base.ordinal == 0 || base.receipt_qpc <= 0
        || (accepted_.source.epoch == base.source.epoch && accepted_.source.sequence >= base.source.sequence)) return;
    accepted_ = base;
    statistics_ = {};
  }

  Base Pending() const noexcept {
    const std::lock_guard lock(mutex_);
    return accepted_;
  }

  void Sample(const Base& requested, const Statistics& stats) noexcept {
    const std::lock_guard lock(mutex_);
    if (requested.source.binding != binding_ || requested.source.epoch != accepted_.source.epoch
        || requested.source.sequence != accepted_.source.sequence || requested.source.present_id != accepted_.source.present_id
        || requested.receipt_qpc != accepted_.receipt_qpc || stats.binding != binding_ || stats.ordinal != accepted_.ordinal
        || stats.sampling_qpc < accepted_.receipt_qpc || stats.received_qpc < stats.sampling_qpc
        || stats.received_qpc < statistics_.received_qpc) return;
    // The first exact observation is the useful availability time. Further
    // polling that same displayed base should not make it look newly ready.
    if (statistics_.received_qpc == 0) statistics_ = stats;
  }

  std::optional<BaseFrameProof> Proof() const noexcept {
    const std::lock_guard lock(mutex_);
    if (statistics_.received_qpc == 0) return {};
    return BaseFrameProof{accepted_, statistics_};
  }

 private:
  mutable std::mutex mutex_;
  uint64_t binding_ = 0;
  Base accepted_{};
  Statistics statistics_{};
};

// The worker owns its display-output reference through Wait. Detaching a
// writer ends publication immediately and does not join a driver call.
class OutputRetraceObserver {
 public:
  struct Pair {
    Retrace previous;
    Retrace latest;
  };

  OutputRetraceObserver() = default;
  OutputRetraceObserver(const OutputRetraceObserver&) = delete;
  OutputRetraceObserver& operator=(const OutputRetraceObserver&) = delete;

  ~OutputRetraceObserver() { Stop(); }

  bool Start(uint64_t binding, std::function<HRESULT()> wait_for_blank, std::function<void()> observe = {}) {
    if (binding == 0 || !wait_for_blank || !CanStart()) return false;
    auto task = std::make_shared<Task>(binding, std::move(wait_for_blank), std::move(observe));
    auto parameter = std::make_unique<std::shared_ptr<Task>>(task);
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&Entry), &module)) return false;
    task->module = module;
    const HANDLE thread = CreateThread(nullptr, 0, Entry, parameter.get(), 0, nullptr);
    if (thread == nullptr) {
      FreeLibrary(module);
      return false;
    }
    parameter.release();
    CloseHandle(thread);
    task_ = std::move(task);
    return true;
  }

  bool CanStart() const noexcept {
    return task_ == nullptr || task_->finished.load(std::memory_order_acquire);
  }

  bool Running() const noexcept {
    return task_ != nullptr && !task_->stopped.load(std::memory_order_acquire);
  }

  void Stop() noexcept {
    if (task_ != nullptr) {
      task_->stopped.store(true, std::memory_order_release);
    }
  }

  std::optional<Pair> Read() const noexcept {
    if (task_ == nullptr) return {};
    std::lock_guard lock(task_->mutex);
    if (task_->stopped.load(std::memory_order_acquire) || task_->pair.previous.sequence == 0) return {};
    return task_->pair;
  }

 private:
  struct Task {
    Task(uint64_t active_binding, std::function<HRESULT()> wait, std::function<void()> observer)
        : binding(active_binding), wait_for_blank(std::move(wait)), observe(std::move(observer)) {}

    const uint64_t binding;
    std::function<HRESULT()> wait_for_blank;
    std::function<void()> observe;
    HMODULE module = nullptr;
    std::atomic<bool> stopped{false};
    std::atomic<bool> finished{false};
    mutable std::mutex mutex;
    Pair pair{};
  };

  static int64_t Clock() noexcept {
    LARGE_INTEGER now{};
    return QueryPerformanceCounter(&now) ? now.QuadPart : 0;
  }

  static DWORD WINAPI Entry(void* raw) noexcept {
    HMODULE module = nullptr;
    {
      std::unique_ptr<std::shared_ptr<Task>> parameter(static_cast<std::shared_ptr<Task>*>(raw));
      const auto task = std::move(*parameter);
      parameter.reset();
      module = task->module;
      uint64_t sequence = 0;
      while (!task->stopped.load(std::memory_order_acquire)) {
        const auto entered = Clock();
        if (task->wait_for_blank() != S_OK) break;
        const auto returned = Clock();
        if (entered <= 0 || returned <= entered || task->stopped.load(std::memory_order_acquire)) break;
        {
          std::lock_guard lock(task->mutex);
          task->pair = {task->pair.latest, {task->binding, ++sequence, entered, returned}};
        }
        if (task->observe && !task->stopped.load(std::memory_order_acquire)) task->observe();
      }
      task->stopped.store(true, std::memory_order_release);
      task->wait_for_blank = {};
      task->observe = {};
      task->finished.store(true, std::memory_order_release);
    }
    FreeLibraryAndExitThread(module, 0);
  }

  // Reader operations run under the controller's existing ownership lock.
  std::shared_ptr<Task> task_;
};

class GateFrameWitness {
 public:
  ~GateFrameWitness() { Stop(); }

  void Start(uint64_t binding, IDXGISwapChain4* chain, HWND window, HANDLE signal) {
    if (GetForegroundWindow() != window || !observer_.CanStart()) return;
    // A failed or interrupted wait can finish without a writer transition.
    // Rebind with fresh display and frame evidence after that worker exits.
    state_.reset();
    HANDLE duplicate = nullptr;
    if (signal == nullptr || !DuplicateHandle(GetCurrentProcess(), signal, GetCurrentProcess(),
          &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) return;
    std::unique_ptr<void, decltype(&CloseHandle)> wake(duplicate, &CloseHandle);
    auto state = std::make_shared<State>(binding, chain, window);
    state->wake = duplicate;
    wake.release();
    if (!observer_.Start(binding, [state] { return state->Wait(); }, [state] { state->Observe(); })) return;
    state_ = std::move(state);
  }

  void Stop() noexcept {
    observer_.Stop();
    if (state_ != nullptr) state_->DetachChain();
    state_.reset();
  }

  bool Active() const noexcept { return state_ != nullptr && observer_.Running(); }

  void Accept(const Base& base) noexcept {
    if (Active()) state_->feedback.Accept(base);
  }

  bool MayOpen(const Source& source, int64_t now, int64_t scheduled, bool copy_ready) const noexcept {
    if (!copy_ready || state_ == nullptr || !state_->OnOriginalDisplay()) return false;
    const auto bound = state_->feedback.Proof();
    if (!bound) return false;
    const auto waits = observer_.Read();
    return waits && MayOpenBeforeSchedule(source, bound->accepted, bound->statistics,
                                          waits->previous, waits->latest, now, scheduled, copy_ready);
  }

 private:
  struct State {
    State(uint64_t generation, IDXGISwapChain4* physical, HWND target)
        : binding(generation), chain(physical), window(target) {
      feedback.Reset(binding);
    }

    ~State() {
      if (wake != nullptr) CloseHandle(wake);
    }

    Microsoft::WRL::ComPtr<IDXGISwapChain4> Chain() noexcept {
      std::lock_guard lock(chain_mutex);
      return chain;
    }

    void DetachChain() noexcept {
      std::lock_guard lock(chain_mutex);
      chain.Reset();
    }

    bool OnOriginalDisplay() const noexcept {
      const auto bound = monitor.load(std::memory_order_acquire);
      return bound != nullptr && GetForegroundWindow() == window
          && MonitorFromWindow(window, MONITOR_DEFAULTTONULL) == bound;
    }

    HRESULT Wait() noexcept {
      if (GetForegroundWindow() != window) return DXGI_STATUS_OCCLUDED;
      const auto current = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
      if (current == nullptr) return DXGI_STATUS_OCCLUDED;
      if (output == nullptr) {
        DXGI_OUTPUT_DESC description{};
        const auto physical = Chain();
        if (physical == nullptr || physical->GetContainingOutput(&output) != S_OK || output == nullptr
            || output->GetDesc(&description) != S_OK
            || current != description.Monitor) return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
        monitor = current;
      }
      return current == monitor.load(std::memory_order_acquire) ? output->WaitForVBlank() : DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    }

    void Observe() noexcept {
      SetEvent(wake);
      if (!OnOriginalDisplay()) return;
      const auto physical = Chain();
      if (physical == nullptr) return;
      const auto base = feedback.Pending();
      if (base.ordinal == 0 || feedback.Proof()) return;
      LARGE_INTEGER start{}, end{};
      DXGI_FRAME_STATISTICS stats{};
      if (QueryPerformanceCounter(&start) && physical->GetFrameStatistics(&stats) == S_OK
          && QueryPerformanceCounter(&end) && stats.SyncQPCTime.QuadPart > 0
          && stats.PresentRefreshCount == stats.SyncRefreshCount) {
        feedback.Sample(base, {binding, stats.PresentCount, start.QuadPart, end.QuadPart,
                               stats.SyncQPCTime.QuadPart, stats.PresentRefreshCount, stats.SyncRefreshCount});
        SetEvent(wake);
      }
    }

    const uint64_t binding;
    std::mutex chain_mutex;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> chain;
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    const HWND window;
    std::atomic<HMONITOR> monitor{nullptr};
    HANDLE wake = nullptr;
    BaseFrameFeedback feedback;
  };

  OutputRetraceObserver observer_;
  std::shared_ptr<State> state_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct::retrace
