/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "../../presentmon_hardware.hpp"
#include "board_provider.hpp"
#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace renodx::addons::dlss5::presentmon::hardware {

// A private worker of the portable collector itself. The driver is never
// called by the ETW callback or the client. Only one overwriteable receipt
// is pending; slow/failed driver calls cannot delay the frame publication.
class BoardPowerWorker {
 public:
  explicit BoardPowerWorker(uint64_t frequency) : state_(std::make_shared<Shared>()), frequency_(frequency) {}
  BoardPowerWorker(const BoardPowerWorker&)=delete;
  BoardPowerWorker& operator=(const BoardPowerWorker&)=delete;

  ~BoardPowerWorker() {
    {
      std::scoped_lock lock(state_->mutex);
      state_->stop=true;
    }
    state_->changed.notify_all();
    // The worker owns its state/provider. A driver stalled at shutdown must
    // not keep the ETW logger alive; this private EXE's exit retires it.
  }

  void Retarget(Request request) noexcept {
    bool launch=false;
    {
      std::scoped_lock lock(state_->mutex);
      if (request==state_->request) return;
      state_->request=request;
      state_->latest.reset();
      if (request.enabled && !state_->running) {
        state_->running=true;
        launch=true;
      }
    }
    state_->changed.notify_all();
    if (launch) {
      try {
        std::thread(&BoardPowerWorker::Run,state_,frequency_).detach();
      } catch (...) {
        std::scoped_lock lock(state_->mutex);
        state_->running=false;
        if (request==state_->request) state_->latest=Error(request);
      }
    }
  }

  std::optional<Sample> Take() noexcept {
    std::unique_lock lock(state_->mutex,std::try_to_lock);
    if (!lock.owns_lock()) return {};
    auto latest=state_->latest;
    state_->latest.reset();
    return latest;
  }

 private:
  struct Shared {
    std::mutex mutex;
    std::condition_variable changed;
    bool stop=false,running=false;
    Request request;
    std::optional<Sample> latest;
  };

  static uint64_t Qpc() noexcept {
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    return static_cast<uint64_t>(qpc.QuadPart);
  }

  static Sample Error(Request request) noexcept {
    return {.revision=request.revision,.luid=request.luid,.qpc=Qpc(),.state=State::FAILED};
  }

  static void Run(std::shared_ptr<Shared> state,uint64_t frequency) noexcept {
    board::BoardProvider provider;
    Request previous;
    std::unique_lock lock(state->mutex);
    for (;;) {
      state->changed.wait(lock,[&]{return state->stop || state->request.enabled;});
      if (state->stop) break;
      const auto request=state->request;
      lock.unlock();
      Sample sample;
      try {
        if (request!=previous) provider.ResetSampling();
        const auto reading=provider.Read(request.luid,Qpc(),frequency);
        sample={.revision=request.revision,.luid=request.luid,.qpc=reading.qpc,
                .begin_qpc=reading.begin_qpc,.milliwatts=reading.milliwatts,
                .provider=static_cast<Provider>(reading.provider),
                .scope=static_cast<Scope>(reading.scope),.adapter_name=reading.adapter_name};
        switch (reading.state) {
          case board::State::CURRENT: sample.state=State::CURRENT; break;
          case board::State::UNSUPPORTED: sample.state=State::UNSUPPORTED; break;
          case board::State::FAILED: sample.state=State::FAILED; break;
          default: sample.state=State::WAITING; break;
        }
      } catch (...) {
        sample=Error(request);
      }
      previous=request;
      lock.lock();
      if (state->stop) break;
      if (request!=state->request) continue;
      state->latest=sample;
      const auto changed=[&]{return state->stop || state->request!=request;};
      if (sample.state==State::UNSUPPORTED || sample.state==State::ADAPTER_UNKNOWN) {
        // A genuine unsupported capability is not a transient error. Wait
        // until the actual subscription/adapter changes instead of polling.
        state->changed.wait(lock,changed);
      } else {
        const auto period=sample.state==State::FAILED?kSamplePeriodMs*2:kSamplePeriodMs;
        state->changed.wait_for(lock,std::chrono::milliseconds(period),changed);
      }
    }
    state->running=false;
  }

  std::shared_ptr<Shared> state_;
  uint64_t frequency_=0;
};

}  // namespace renodx::addons::dlss5::presentmon::hardware
