/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <ratio>

#include "fg_source_limit.hpp"

namespace renodx::addons::dlss5::temporal_backend::ffx_pacing {

class SourceGroupFeedback {
 public:
  uint32_t Expected(bool requests_interpolation) const noexcept {
    return requests_interpolation && (!last_requested_ || last_submitted_) && !base_only_ ? 2u : 1u;
  }

  uint32_t Observe(bool requests_interpolation, bool sdk_submitted_interpolation,
                   std::optional<uint32_t> native_count, uint64_t composed_interpolations) noexcept {
    last_requested_ = requests_interpolation;
    last_submitted_ = sdk_submitted_interpolation;
    if (!requests_interpolation || !native_count) {
      sample_ = native_count;
      sources_since_sample_ = 0;
      composed_at_sample_ = composed_interpolations;
      base_only_ = false;
    } else if (!sample_) {
      sample_ = native_count;
      composed_at_sample_ = composed_interpolations;
    } else {
      ++sources_since_sample_;
      const uint32_t presented = *native_count - *sample_;
      // The DXGI counter includes both pictures and may lag asynchronous
      // groups. Require a sustained comparison, with composition as positive
      // evidence on the paths that supply a Nexus compositor callback.
      constexpr uint32_t OBSERVATION_SOURCES = 8;
      const bool saw_interpolation = composed_interpolations > composed_at_sample_ || presented > sources_since_sample_;
      if (saw_interpolation || sources_since_sample_ >= OBSERVATION_SOURCES) {
        base_only_ = !saw_interpolation;
        sample_ = native_count;
        sources_since_sample_ = 0;
        composed_at_sample_ = composed_interpolations;
      }
    }
    return sdk_submitted_interpolation && !base_only_ ? 2u : 1u;
  }

 private:
  std::optional<uint32_t> sample_;
  uint32_t sources_since_sample_ = 0;
  uint64_t composed_at_sample_ = 0;
  bool last_requested_ = false, last_submitted_ = false, base_only_ = false;
};

// The caller owns the clock and its state lock. Waking only asks it to
// re-evaluate the deadline, allowing settings or teardown to cancel a wait.
class OutputLimitWake {
 public:
  template <typename Mutex>
  void Until(std::unique_lock<Mutex>& lock, fg_limit::Clock::time_point deadline) noexcept {
    const auto now = fg_limit::Clock::now();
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

class PhysicalOutputLimit {
 public:
  using Clock = std::chrono::steady_clock;

  struct Turn {
    std::unique_lock<std::mutex> writer;
    uint64_t revision = 0;
    bool waited = false;
  };

  struct Status {
    uint32_t target_fps;  // Bound request, including before the first physical acceptance.
    bool executing;      // The current request has accounted for an accepted physical Present.
    uint64_t software_waits;
  };

  void Configure(uint32_t fps) noexcept {
    std::scoped_lock lock(state_mutex_);
    if (target_fps_ == fps) return;
    target_fps_ = fps;
    executing_ = false;
    ++revision_;
    clock_.Reset();
    wake_.Notify();
  }

  [[nodiscard]] Status Read() noexcept {
    std::scoped_lock lock(state_mutex_);
    return {.target_fps = target_fps_, .executing = executing_, .software_waits = clock_.Waits()};
  }

  [[nodiscard]] Turn BeforePresent() noexcept {
    {
      std::scoped_lock lock(state_mutex_);
      if (target_fps_ == 0) return {};
    }
    Turn turn{.writer = std::unique_lock(writer_mutex_)};
    std::unique_lock lock(state_mutex_);
    turn.revision = revision_;
    for (;;) {
      if (turn.revision != revision_) {
        turn.revision = revision_;
        turn.waited = false;
      }
      const auto due = clock_.Deadline(target_fps_, 1);
      if (due <= Clock::now()) return turn;
      turn.waited = true;
      wake_.Until(lock, due);
    }
  }

  void Accepted(const Turn& turn, Clock::time_point called_at) noexcept {
    if (!turn.writer.owns_lock()) return;
    std::scoped_lock lock(state_mutex_);
    if (turn.revision == revision_ && target_fps_ != 0) {
      clock_.Accepted(target_fps_, 1, called_at, turn.waited);
      executing_ = true;
    }
  }

 private:
  std::mutex state_mutex_, writer_mutex_;
  OutputLimitWake wake_;
  fg_limit::SourceClock clock_;
  uint32_t target_fps_ = 0;
  uint64_t revision_ = 0;
  bool executing_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::ffx_pacing
