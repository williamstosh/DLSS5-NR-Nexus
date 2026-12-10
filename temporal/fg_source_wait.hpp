/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <ratio>

#include "fg_source_limit.hpp"

namespace renodx::addons::dlss5::temporal_backend::fg_limit {

// The caller owns the clock and its state lock. Waking only asks it to
// re-evaluate the deadline, allowing settings or teardown to cancel a wait.
class OutputLimitWake {
 public:
  template <typename Mutex>
  void Until(std::unique_lock<Mutex>& lock, Clock::time_point deadline) noexcept {
    const auto now = Clock::now();
    if (deadline <= now) return;
    if (!initialized_) {
      initialized_ = true;
      timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_MODIFY_STATE | SYNCHRONIZE));
      if (timer_ != nullptr) {
        event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      }
    }
    using TimerTicks = std::chrono::duration<int64_t, std::ratio<1, 10000000>>;
    LARGE_INTEGER interval{.QuadPart = -std::chrono::ceil<TimerTicks>(deadline - now).count()};
    if (event_ != nullptr && SetWaitableTimer(timer_.get(), &interval, 0, nullptr, nullptr, FALSE)) {
      const HANDLE events[]{event_.get(), timer_.get()};
      lock.unlock();
      const auto result = WaitForMultipleObjects(2, events, FALSE, INFINITE);
      lock.lock();
      if (result != WAIT_FAILED) return;
    }
    changed_.wait_until(lock, deadline);
  }

  void Notify() noexcept {
    if (event_ != nullptr) {
      SetEvent(event_.get());
    }
    changed_.notify_all();
  }

 private:
  std::condition_variable_any changed_;
  bool initialized_ = false;
  std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> event_{nullptr, &CloseHandle};
};

}  // namespace renodx::addons::dlss5::temporal_backend::fg_limit
