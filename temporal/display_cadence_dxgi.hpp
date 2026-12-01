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

  void BindAccepted(IDXGISwapChain* chain, HWND window, uint64_t generation, bool attached) {
    std::unique_lock lock(mutex_);
    if (!accepted_mode_ || chain_ != chain || window_ != window || generation_ != generation || !attached) {
      accepted_ = {};
      ++binding_;
    }
    accepted_mode_ = true;
    chain_ = attached ? chain : nullptr;
    window_ = window;
    generation_ = generation;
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

  void ClearAccepted() {
    std::unique_lock lock(mutex_);
    if (!accepted_mode_) return;
    accepted_ = {};
    chain_ = nullptr;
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
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return;
    auto timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_MODIFY_STATE | SYNCHRONIZE);
    std::unique_lock lock(mutex_);
    frequency_ = frequency.QuadPart;
    while (!stop.stop_requested()) {
      wake_.wait(lock, [&] { return stop.stop_requested() || (chain_ != nullptr && (accepted_mode_ || Clock::now() < deadline_)); });
      if (stop.stop_requested()) break;
      auto* const chain = chain_;
      const auto window = window_;
      const auto generation = generation_;
      const auto binding = binding_;
      const bool accepted = accepted_mode_;
      lock.unlock();
      DXGI_FRAME_STATISTICS stats{};
      UINT ordinal = 0;
      const auto observed = (accepted ? chain->GetLastPresentCount(&ordinal)
          : GetForegroundWindow() == window ? chain->GetFrameStatistics(&stats) : DXGI_STATUS_OCCLUDED);
      const auto observed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
      LARGE_INTEGER now{};
      const bool have_clock = QueryPerformanceCounter(&now);
      lock.lock();
      if (chain == chain_ && generation == generation_ && window == window_ && binding == binding_
          && accepted == accepted_mode_) {
        if (accepted) {
          if (observed == S_OK) accepted_.Observe(ordinal, observed_ns);
        } else if (observed == S_OK && have_clock) {
          cadence_.Observe({.present = stats.PresentCount, .display_refresh = stats.PresentRefreshCount,
                            .clock_refresh = stats.SyncRefreshCount, .clock_qpc = stats.SyncQPCTime.QuadPart},
                           now.QuadPart, frequency_);
        } else if (observed == DXGI_STATUS_OCCLUDED || observed == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
          cadence_ = {};
        } else {
          cadence_.Observe({}, 0, frequency_);
        }
      }
      lock.unlock();
      LARGE_INTEGER interval{};
      interval.QuadPart = -20'000;  // This timer changes no system or presenter timing.
      if (accepted) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
      } else if (timer == nullptr || !SetWaitableTimer(timer, &interval, 0, nullptr, nullptr, FALSE)) {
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
  uint64_t generation_ = 0;
  int64_t frequency_ = 0;
  Clock::time_point deadline_{};
  std::jthread thread_;
};

}  // namespace renodx::addons::dlss5::temporal_backend
