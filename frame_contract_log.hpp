/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "runtime_lock.hpp"

namespace renodx::addons::dlss5::frame_contract_log {

// The ReShade host starts and stops the lane outside a rendering callback.
// Frame contracts keep their single slot, including time inside the host.
// Lifecycle diagnostics share the worker but reserve a separate FIFO slot
// per tick. A terminal snapshot follows earlier ticks in that same FIFO.
class DeferredWrite {
  struct Line {
    int level;
    std::string message;
  };

  struct Pending {
    // Up to two lines per health row (64 rows), plus timers, telemetry and cards.
    static constexpr std::size_t kMaxLines = 160;
    static constexpr std::size_t kMaxBytes = 128 * 1024;
    std::size_t bytes = 0;
    std::vector<Line> lines;
    std::atomic_bool ready = false;
  };

 public:
  class Batch {
   public:
    explicit Batch(DeferredWrite& owner, bool terminal = false) noexcept
        : owner_(owner), epoch_(owner.stop_epoch_.load(std::memory_order_acquire)), terminal_(terminal) {}
    Batch(const Batch&) = delete;
    Batch& operator=(const Batch&) = delete;

    ~Batch() {
      if (!pending_) return;
      pending_->ready.store(true, std::memory_order_release);
      if (!SetEvent(owner_.wake_.load(std::memory_order_acquire))) {
        owner_.failures_.fetch_add(1, std::memory_order_relaxed);
      }
    }

    // DllMain-only hosts never announce a writer lifecycle. Once a host
    // does so, no rejection (including after Stop) may switch back to it.
    bool LegacyHost() const noexcept {
      return !owner_.managed_.load(std::memory_order_acquire);
    }

    // Only the first line of a tick touches the queue. Reserve before
    // recording deduplication state, never while calling the host.
    bool Post(int level, std::string message) noexcept {
      try {
        if (!std::exchange(attempted_, true)) pending_ = owner_.Reserve(epoch_, terminal_);
        if (pending_ && pending_->lines.size() < Pending::kMaxLines
            && message.size() <= Pending::kMaxBytes - pending_->bytes) {
          pending_->lines.push_back({level, std::move(message)});
          pending_->bytes += pending_->lines.back().message.size();
          return true;
        }
      } catch (...) {
        // Allocation failure has the same reporting contract as a full queue.
      }
      owner_.rejected_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }

   private:
    DeferredWrite& owner_;
    std::shared_ptr<Pending> pending_;
    std::uint64_t epoch_;
    bool terminal_;
    bool attempted_ = false;
  };

  std::uint64_t Rejected() const noexcept { return rejected_.load(std::memory_order_relaxed); }
  std::uint64_t Failures() const noexcept { return failures_.load(std::memory_order_relaxed); }

  ~DeferredWrite() {
    if (const auto wake = wake_.load(std::memory_order_relaxed)) CloseHandle(wake);
  }

  bool Start(HMODULE host) {
    managed_.store(true, std::memory_order_release);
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
    managed_.store(true, std::memory_order_release);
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
    std::array<std::shared_ptr<Pending>, 10> batches{};
    std::size_t first = 0;
    std::size_t count = 0;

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

  std::shared_ptr<Pending> Reserve(std::uint64_t epoch, bool terminal) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !work_ || work_->epoch != epoch
        || stop_epoch_.load(std::memory_order_acquire) != epoch) return {};
    // Reserve space for both device teardown and a final shutdown snapshot.
    if (work_->count >= work_->batches.size() - (terminal ? 0u : 2u)) return {};
    auto pending = std::make_shared<Pending>();
    work_->batches[(work_->first + work_->count) % work_->batches.size()] = pending;
    ++work_->count;
    return pending;
  }

  static DWORD WINAPI Write(void* data) {
    std::unique_ptr<Work> work(static_cast<Work*>(data));
    auto* const owner = work->owner;
    const auto write = [&](int level, const std::string& message) {
      try {
        // Null module: use the public log without the add-on registration entry.
        work->write(nullptr, level, message.c_str());
      } catch (...) {
        owner->failures_.fetch_add(1, std::memory_order_relaxed);
      }
    };
    bool wait = true;
    bool last_contract = false;
    for (;;) {
      const bool woke = !wait || WaitForSingleObject(work->wake, INFINITE) == WAIT_OBJECT_0;
      std::shared_ptr<Pending> batch;
      std::string message;
      {
        std::unique_lock lock(owner->mutex_);
        auto& front = work->batches[work->first];
        const bool ready = front && front->ready.load(std::memory_order_acquire);
        if (!woke || (!work->busy && !work->count && work->epoch != owner->stop_epoch_.load(std::memory_order_acquire))) {
          if (!woke) owner->failures_.fetch_add(1, std::memory_order_relaxed);
          owner->work_ = nullptr;
          break;
        }
        if (ready && (!work->busy || last_contract)) {
          batch = std::move(front);
          work->first = (work->first + 1) % work->batches.size();
          --work->count;
        } else if (work->busy) {
          message.swap(work->message);
        } else {
          // An open batch publishes its own wake, including after Stop.
          wait = true;
          continue;
        }
      }
      // Auto-reset events coalesce. Drain all ready work before waiting again.
      wait = false;
      last_contract = !batch;
      if (batch) {
        for (const auto& line : batch->lines) write(line.level, line.message);
      } else {
        write(3, message);
        std::unique_lock lock(owner->mutex_);
        work->busy = false;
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
  std::atomic_bool managed_ = false;
  std::atomic_uint64_t rejected_ = 0;
  std::atomic_uint64_t failures_ = 0;
  std::mutex mutex_;
  Work* work_ = nullptr;
};

}  // namespace renodx::addons::dlss5::frame_contract_log
