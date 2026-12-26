/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <dxgi1_6.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

#include "../bridge/identity.hpp"
#include "../output_framerate.hpp"

namespace renodx::addons::dlss5::temporal_backend {

class VisibleDisplayCadence {
  using Clock = std::chrono::steady_clock;

 public:
  ~VisibleDisplayCadence() { Stop(); }

  double Renew(IDXGISwapChain* chain, HWND window, uint64_t generation, int64_t* sample_age_ns = nullptr) {
    if (sample_age_ns != nullptr) *sample_age_ns = -1;
    if (chain == nullptr || window == nullptr || generation == 0) return 0.;
    const auto now = Clock::now();
    std::unique_lock lock(mutex_);
    if (accepted_mode_ || chain_ != chain || window_ != window || generation_ != generation || now >= deadline_) {
      cadence_ = {};
      ++binding_;
    }
    chain_ = chain;
    window_ = window;
    generation_ = generation;
    accepted_mode_ = false;
    deadline_ = now + std::chrono::milliseconds(350);
    if (!thread_.joinable()) {
      thread_ = std::jthread([this](std::stop_token stop) { Observe(stop); });
    }
    wake_.notify_one();
    LARGE_INTEGER now_qpc{};
    if (!QueryPerformanceCounter(&now_qpc)) return 0.;
    const auto now_ns = output_framerate::NativeDisplayCadence::ClockNs(now_qpc.QuadPart, frequency_);
    const auto fps = cadence_.samples.Read(now_ns);
    if (fps > 0. && sample_age_ns != nullptr) *sample_age_ns = now_ns - cadence_.samples.measured_ns;
    return fps;
  }

  void BindAccepted(IDXGISwapChain* chain, HWND window, uint64_t generation, bool attached,
                    uint64_t presenter_generation = 0) {
    std::unique_lock lock(mutex_);
    if (!accepted_mode_ || chain_ != chain || window_ != window || generation_ != generation
        || presenter_generation_ != presenter_generation || !attached) {
      accepted_ = {};
      interval_deadline_ = {};
      interval_snapshot_.reset();
      ++binding_;
    }
    accepted_mode_ = true;
    chain_ = attached ? chain : nullptr;
    window_ = window;
    generation_ = generation;
    presenter_generation_ = presenter_generation;
    if (chain_ != nullptr && !thread_.joinable()) {
      thread_ = std::jthread([this](std::stop_token stop) { Observe(stop); });
    }
    wake_.notify_one();
  }

  std::optional<double> ReadAccepted(HWND window, uint64_t generation) {
    std::unique_lock lock(mutex_);
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    if (!accepted_mode_ || chain_ == nullptr || (window != nullptr && window_ != window) || generation_ != generation) return {};
    return accepted_.Read(now);
  }

  std::optional<output_framerate::DisplayIntervals> RenewIntervals(HWND window, uint64_t generation) {
    std::unique_lock lock(mutex_);
    if (!accepted_mode_ || chain_ == nullptr || window == nullptr || window_ != window || generation_ != generation) return {};
    const auto now = Clock::now();
    if (now >= interval_deadline_) {
      interval_snapshot_.reset();
      ++interval_lease_;
      wake_.notify_one();
    }
    interval_deadline_ = now + std::chrono::milliseconds(350);
    if (!interval_snapshot_) return {};
    LARGE_INTEGER qpc{};
    if (!QueryPerformanceCounter(&qpc)) return {};
    const auto now_ns = output_framerate::NativeDisplayCadence::ClockNs(qpc.QuadPart, frequency_);
    if (now_ns < interval_end_ns_ || now_ns - interval_end_ns_ > output_framerate::PresenterCadence::STALE_NS) return {};
    return interval_snapshot_;
  }

  void ClearAccepted() {
    std::unique_lock lock(mutex_);
    if (!accepted_mode_) return;
    accepted_ = {};
    chain_ = nullptr;
    interval_deadline_ = {};
    interval_snapshot_.reset();
    ++binding_;
  }

  // The frontend owns the borrowed chain; it stops observation before
  // releasing that chain or its vendor window context.
  void Stop() {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    {
      std::unique_lock lock(mutex_);
      wake_.notify_one();
    }
    thread_.join();
  }

 private:
  void Observe(std::stop_token stop) {
    SetThreadDescription(GetCurrentThread(), L"Nexus display feedback");
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return;
    auto timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_MODIFY_STATE | SYNCHRONIZE);
    output_framerate::NativeDisplayCadence intervals;
    uint64_t sampled_accepted_binding = 0;
    uint64_t sampled_interval_binding = 0, sampled_interval_lease = 0;
    Clock::time_point next_accepted{}, next_summary{};
    std::unique_lock lock(mutex_);
    frequency_ = frequency.QuadPart;
    while (!stop.stop_requested()) {
      wake_.wait(lock, [&] { return stop.stop_requested() || (chain_ != nullptr && (accepted_mode_ || Clock::now() < deadline_)); });
      if (stop.stop_requested()) break;
      const auto started = Clock::now();
      const bool accepted = accepted_mode_;
      const bool sample_intervals = accepted && started < interval_deadline_;
      const bool sample_accepted = accepted && (sampled_accepted_binding != binding_ || started >= next_accepted);
      if (accepted && !sample_intervals && !sample_accepted) {
        // Keep the accepted-only observer asleep between its existing polls.
        lock.unlock();
        std::this_thread::sleep_until(next_accepted);
        lock.lock();
        continue;
      }
      auto* const chain = chain_;
      const auto window = window_;
      const auto generation = generation_;
      const auto binding = binding_;
      const auto interval_lease = interval_lease_;
      lock.unlock();

      UINT ordinal = 0;
      HRESULT accepted_result = E_FAIL;
      int64_t accepted_ns = 0;
      if (sample_accepted) {
        accepted_result = chain->GetLastPresentCount(&ordinal);
        const auto returned = Clock::now();
        accepted_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(returned.time_since_epoch()).count();
        sampled_accepted_binding = binding;
        next_accepted = returned + std::chrono::milliseconds(40);
      }
      DXGI_FRAME_STATISTICS stats{};
      HRESULT observed = E_FAIL;
      LARGE_INTEGER qpc{};
      bool have_clock = false;
      if (!accepted || sample_intervals) {
        observed = (bridge::OutputInForeground(window) ? chain->GetFrameStatistics(&stats) : DXGI_STATUS_OCCLUDED);
        have_clock = QueryPerformanceCounter(&qpc) != FALSE;
      }
      const output_framerate::NativeDisplayStamp stamp{
          .present = stats.PresentCount, .display_refresh = stats.PresentRefreshCount,
          .clock_refresh = stats.SyncRefreshCount, .clock_qpc = stats.SyncQPCTime.QuadPart};
      std::optional<output_framerate::DisplayIntervals> snapshot;
      bool publish = false;
      if (sample_intervals) {
        if (sampled_interval_binding != binding || sampled_interval_lease != interval_lease) {
          intervals = {};
          next_summary = {};
          sampled_interval_binding = binding;
          sampled_interval_lease = interval_lease;
        }
        if (observed == S_OK && have_clock) {
          intervals.Observe(stamp, qpc.QuadPart, frequency.QuadPart);
        } else {
          intervals = {};
        }
        if (intervals.LatestIntervalNs() == 0) {
          // Disjoint, occlusion and counter resets withdraw any cached summary now.
          publish = true;
          next_summary = {};
        } else if (started >= next_summary) {
          snapshot = intervals.ReadIntervals(qpc.QuadPart, frequency.QuadPart);
          publish = true;
          next_summary = started + std::chrono::milliseconds(100);
        }
      }
      lock.lock();
      if (chain == chain_ && generation == generation_ && window == window_ && binding == binding_
          && accepted == accepted_mode_) {
        if (accepted) {
          if (sample_accepted && accepted_result == S_OK) accepted_.Observe(ordinal, accepted_ns);
          if (publish && interval_lease == interval_lease_ && Clock::now() < interval_deadline_) {
            interval_snapshot_ = snapshot;
            interval_end_ns_ = intervals.LatestIntervalNs();
          }
        } else if (observed == S_OK && have_clock) {
          cadence_.Observe(stamp, qpc.QuadPart, frequency_);
        } else if (observed == DXGI_STATUS_OCCLUDED || observed == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
          cadence_ = {};
        } else {
          cadence_.Observe({}, 0, frequency_);
        }
      }
      if (accepted && !sample_intervals) continue;
      lock.unlock();
      LARGE_INTEGER interval{};
      interval.QuadPart = -20'000;  // This timer changes no system or presenter timing.
      if (timer == nullptr || !SetWaitableTimer(timer, &interval, 0, nullptr, nullptr, FALSE)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      } else {
        WaitForSingleObject(timer, 8);
      }
      lock.lock();
    }
    if (timer != nullptr) CloseHandle(timer);
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  output_framerate::NativeDisplayCadence cadence_;
  output_framerate::AcceptedOutputRate accepted_;
  bool accepted_mode_ = false;
  uint64_t binding_ = 0;
  IDXGISwapChain* chain_ = nullptr;
  HWND window_ = nullptr;
  uint64_t generation_ = 0, presenter_generation_ = 0;
  int64_t frequency_ = 0;
  Clock::time_point deadline_{};
  Clock::time_point interval_deadline_{};
  uint64_t interval_lease_ = 0;
  int64_t interval_end_ns_ = 0;
  std::optional<output_framerate::DisplayIntervals> interval_snapshot_;
  std::jthread thread_;
};

}  // namespace renodx::addons::dlss5::temporal_backend
