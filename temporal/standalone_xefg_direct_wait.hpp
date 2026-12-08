/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstdint>

#include "standalone_xefg_direct_clock.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct {

// A worker owns all waits. A controller can only interrupt them. Each wake is
// a hint: the worker rechecks the ticket, the fence value and the deadline.
class GateWait {
 public:
  GateWait() = default;
  GateWait(const GateWait&) = delete;
  GateWait& operator=(const GateWait&) = delete;

  ~GateWait() {
    if (ready_) CloseHandle(ready_);
    if (interrupt_) CloseHandle(interrupt_);
    if (timer_) CloseHandle(timer_);
  }

  void Initialize() noexcept {
    ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    interrupt_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                    TIMER_MODIFY_STATE | SYNCHRONIZE);
  }

  bool Available() const noexcept { return ready_ && interrupt_ && timer_; }
  HANDLE ReadyEvent() const noexcept { return ready_; }
  HANDLE WakeEvent() const noexcept { return interrupt_; }
  void Interrupt() noexcept {
    if (interrupt_ != nullptr) {
      SetEvent(interrupt_);
    }
  }

  template <typename Now>
  bool Until(int64_t deadline_ns, bool watch_ready, bool precise, Now now) noexcept {
    // The timer is last, so cancellation and a simultaneous GPU wake win.
    const HANDLE handles[]{interrupt_, watch_ready ? ready_ : timer_, timer_};
    const DWORD count = watch_ready ? 3 : 2;
    for (;;) {
      const auto start = now();
      if (start <= 0 || start >= deadline_ns) return true;
      const auto guard = precise ? margin_.Margin() : 0;
      const auto sleep_ns = deadline_ns - start - guard;
      if (sleep_ns > (precise ? 50'000 : 0)) {
        LARGE_INTEGER due{};
        due.QuadPart = -(std::max)(int64_t{1}, sleep_ns / 100);
        if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) return false;
        const auto result = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
        if (result < WAIT_OBJECT_0 + count - 1) return true;
        if (result != WAIT_OBJECT_0 + count - 1) return false;
        if (!precise) return true;
        margin_.Add(now() - (start + sleep_ns));
      } else {
        const auto result = WaitForMultipleObjects(count - 1, handles, FALSE, 0);
        if (result != WAIT_TIMEOUT) return result < WAIT_OBJECT_0 + count - 1;
        for (int i = 0; i != 8; ++i) {
          YieldProcessor();
        }
      }
    }
  }

 private:
  HANDLE ready_ = nullptr;
  HANDLE interrupt_ = nullptr;
  HANDLE timer_ = nullptr;
  WaitMargin margin_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct
