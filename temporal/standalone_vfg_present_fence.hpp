/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <system_error>
#include <thread>

#include "standalone_vfg_pacing.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

// Only already prepared images may use this CPU-signalled presentation fence.
// Its deadlines and shutdown are independent of the generation worker.
class PresentFence {
 public:
  struct Values {
    uint64_t generated;
    uint64_t base;
  };

  ~PresentFence() {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    ReleasePending(true);
  }

  void Initialize(ID3D12Device* device) noexcept {
    wake_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_MODIFY_STATE | SYNCHRONIZE));
    if (!wake_ || !timer_ || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return;
    available_ = true;
    try {
      thread_ = std::jthread([this](std::stop_token stop) { Service(stop); });
    } catch (const std::system_error&) {
      available_ = false;
    }
  }

  std::optional<Values> Reserve(const QueuedTailTiming& timing) noexcept {
    std::scoped_lock lock(mutex_);
    if (!available_ || pending_ != targets_.size() || Clock::now() >= timing.generated || timing.base <= timing.generated) return {};
    targets_ = {timing.generated, timing.base};
    pending_ = 0;
    if (!SetEvent(wake_.get())) {
      available_ = false;
      pending_ = targets_.size();
      return {};
    }
    last_ += targets_.size();
    return Values{.generated = last_ - 1, .base = last_};
  }

  HRESULT QueueWait(ID3D12CommandQueue* queue, uint64_t value) const noexcept {
    return queue->Wait(fence_.Get(), value);
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  uintptr_t Identity() const noexcept { return reinterpret_cast<uintptr_t>(fence_.Get()); }
#endif

  void ReleasePending(bool disable = false) noexcept {
    std::scoped_lock lock(mutex_);
    if (disable) {
      available_ = false;
    }
    if (pending_ != targets_.size()) {
      if (FAILED(Signal(last_, true))) {
        available_ = false;
      }
      pending_ = targets_.size();
    }
    if (wake_) {
      SetEvent(wake_.get());
    }
  }

 private:
  HRESULT Signal(uint64_t value, [[maybe_unused]] bool forced) noexcept {
    const auto result = fence_->Signal(value);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgPresentFenceSignal", TraceLoggingLevel(5),
                        TraceLoggingUInt64(Identity(), "Fence"), TraceLoggingUInt64(value, "Value"),
                        TraceLoggingUInt32(static_cast<uint32_t>(result), "HResult"), TraceLoggingBool(forced, "Forced"));
    }
#endif
    return result;
  }

  void Service(std::stop_token stop) noexcept {
    const HANDLE signals[]{wake_.get(), timer_.get()};
    while (!stop.stop_requested()) {
      Clock::time_point target;
      {
        std::scoped_lock lock(mutex_);
        const auto now = Clock::now();
        const auto first = pending_;
        while (pending_ < targets_.size() && targets_[pending_] <= now) {
          ++pending_;
        }
        if (pending_ != first && FAILED(Signal(last_ - (targets_.size() - pending_), false))) {
          available_ = false;
        }
        if (pending_ != targets_.size()) {
          target = targets_[pending_];
        }
      }
      if (target == Clock::time_point{}) {
        if (WaitForSingleObject(wake_.get(), INFINITE) == WAIT_OBJECT_0) continue;
      } else {
        const auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(target - Clock::now()).count();
        LARGE_INTEGER delay{.QuadPart = -std::max<int64_t>(1, duration / 100)};
        if (SetWaitableTimer(timer_.get(), &delay, 0, nullptr, nullptr, FALSE)) {
          const auto result = WaitForMultipleObjects(2, signals, FALSE, INFINITE);
          if (result == WAIT_OBJECT_0 || result == WAIT_OBJECT_0 + 1) continue;
        }
      }
      // If the timer fails, unblock queued work and use CPU pacing thereafter.
      ReleasePending(true);
      return;
    }
  }

  std::mutex mutex_;
  std::array<Clock::time_point, 2> targets_{};
  uint64_t last_ = 0;
  size_t pending_ = targets_.size();
  bool available_ = false;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  std::unique_ptr<void, decltype(&CloseHandle)> wake_{nullptr, CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, CloseHandle};
  std::jthread thread_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
