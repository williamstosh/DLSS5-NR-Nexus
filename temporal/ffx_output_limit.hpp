/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <ratio>

#include "fg_source_limit.hpp"

namespace renodx::addons::dlss5::temporal_backend::ffx_pacing {

class SourceOutputBudget {
 public:
  bool HasBaseline() const noexcept { return last_physical_.has_value(); }

  void Observe(std::optional<uint32_t> count) noexcept {
    if (!count) return;
    if (last_physical_) physical_ += static_cast<uint32_t>(*count - *last_physical_);
    last_physical_ = count;
    if (physical_ > known_pictures_) {
      // A later B may still be queued. Keep the extra already proved by an
      // earlier sample even when that B temporarily reduces the difference.
      proved_extra_ = (std::max)(proved_extra_, physical_ - known_pictures_);
    }
  }

  uint32_t NextBaseFrames(bool allow_extra) const noexcept {
    return 1u + uint32_t(allow_extra && charged_extra_ < proved_extra_);
  }

  uint32_t AcceptBase(std::optional<uint32_t> count, bool allow_extra) noexcept {
    ++known_pictures_;
    Observe(count);
    const auto frames = NextBaseFrames(allow_extra);
    charged_extra_ += frames - 1;
    return frames;
  }

  void AcceptManualInterpolation(uint32_t before, uint32_t after) noexcept {
    Observe(before);
    ++known_pictures_;
    Observe(after);
  }

 private:
  std::optional<uint32_t> last_physical_;
  uint64_t physical_ = 0, known_pictures_ = 0, proved_extra_ = 0, charged_extra_ = 0;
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
