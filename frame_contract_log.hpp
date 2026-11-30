/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>

#include "runtime_lock.hpp"

namespace renodx::addons::dlss5::frame_contract_log {

// The ReShade host starts and stops the lane outside a rendering callback.
// At most one diagnostic may be queued or inside ReShadeLogMessage.
class DeferredWrite {
 public:
  ~DeferredWrite() {
    if (const auto wake = wake_.load(std::memory_order_relaxed)) CloseHandle(wake);
  }

  bool Start(HMODULE host) {
    if (host == nullptr || HoldingRuntimeLock() || InsideDllMain()) return false;

    const auto epoch = stop_epoch_.load(std::memory_order_acquire);
    // On startup failure, release acquired DLL refs after leaving the queue lock.
    std::unique_ptr<Work> work;
    std::unique_lock lock(mutex_);
    if (epoch != stop_epoch_.load(std::memory_order_acquire)) return false;
    if (work_ != nullptr) {
      if (work_->host != host) return false;
      // The same host may re-register while an accepted write drains.
      work_->epoch = epoch;
      return true;
    }

    work.reset(new (std::nothrow) Work);
    if (work == nullptr) return false;
    work->owner = this;
    work->epoch = epoch;
    auto wake = wake_.load(std::memory_order_relaxed);
    if (wake == nullptr) {
      wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (wake == nullptr) return false;
      wake_.store(wake, std::memory_order_release);
    }
    work->wake = wake;

    NoteLoaderCall("frame_contract:retain_self");
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&Write), &work->self)) return false;
    NoteLoaderCall("frame_contract:retain_host");
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(host), &work->host)) return false;
    NoteLoaderCall("frame_contract:resolve_host_log");
    work->write = reinterpret_cast<LogMessage>(GetProcAddress(work->host, "ReShadeLogMessage"));
    if (work->write == nullptr) return false;

    if (epoch != stop_epoch_.load(std::memory_order_acquire)) return false;
    HANDLE thread = CreateThread(nullptr, 0, Write, work.get(), 0, nullptr);
    if (thread == nullptr) return false;
    // The new thread does not access the owner before a Post or Stop wake.
    work_ = work.release();
    CloseHandle(thread);
    return true;
  }

  bool Post(std::string message) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || work_ == nullptr || work_->busy
        || work_->epoch != stop_epoch_.load(std::memory_order_acquire)) return false;
    work_->message = std::move(message);
    work_->busy = true;
    if (SetEvent(work_->wake)) return true;
    work_->message.clear();
    work_->busy = false;
    return false;
  }

  void Stop() noexcept {
    // The manager may notify only once. Publish even under a caller's lock
    // and never wait on Start, the queue, or a host log write.
    stop_epoch_.fetch_add(1, std::memory_order_acq_rel);
    if (const auto wake = wake_.load(std::memory_order_acquire)) SetEvent(wake);
  }

 private:
  using LogMessage = void (*)(void*, int, const char*);
  struct Work {
    DeferredWrite* owner = nullptr;
    HMODULE self = nullptr;
    HMODULE host = nullptr;
    HANDLE wake = nullptr;
    LogMessage write = nullptr;
    std::string message;
    std::uint64_t epoch = 0;
    bool busy = false;

    ~Work() {
      if (host != nullptr) {
        NoteLoaderCall("frame_contract:release_host", LoaderCallSafety::kUnsafeUnderLoaderLock);
        FreeLibrary(host);
      }
      if (self != nullptr) {
        NoteLoaderCall("frame_contract:release_self", LoaderCallSafety::kUnsafeUnderLoaderLock);
        FreeLibrary(self);
      }
    }
  };

  static DWORD WINAPI Write(void* data) {
    std::unique_ptr<Work> work(static_cast<Work*>(data));
    auto* const owner = work->owner;
    for (;;) {
      const bool woke = WaitForSingleObject(work->wake, INFINITE) == WAIT_OBJECT_0;
      std::string message;
      {
        std::unique_lock lock(owner->mutex_);
        if (!woke || (!work->busy && work->epoch != owner->stop_epoch_.load(std::memory_order_acquire))) {
          owner->work_ = nullptr;
          break;
        }
        if (!work->busy) continue;
        message.swap(work->message);
      }
      try {
        // Null module: use the public log without the add-on registration entry.
        work->write(nullptr, 3, message.c_str());
      } catch (...) {
        // A diagnostic failure never transfers reporting back to rendering.
      }
      {
        std::unique_lock lock(owner->mutex_);
        work->busy = false;
        if (work->epoch != owner->stop_epoch_.load(std::memory_order_acquire)) {
          owner->work_ = nullptr;
          break;
        }
      }
    }
    const auto self = std::exchange(work->self, nullptr);
    work.reset();
    FreeLibraryAndExitThread(self, 0);
  }

  // The module-owned event outlives every generation of Work. A worker
  // retains this DLL until after its last use, so Stop never races a close
  // or signals a recycled HANDLE when the host starts another generation.
  std::atomic<HANDLE> wake_ = nullptr;
  std::atomic_uint64_t stop_epoch_ = 0;
  std::mutex mutex_;
  Work* work_ = nullptr;
};

}  // namespace renodx::addons::dlss5::frame_contract_log
