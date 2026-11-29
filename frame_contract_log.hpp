/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <atomic>
#include <memory>
#include <new>
#include <string>
#include <utility>

namespace renodx::addons::dlss5::frame_contract_log {

// A best-effort informational snapshot. A blocked host log must not grow a
// queue or keep a subsequent frame waiting for an earlier diagnostics write.
class DeferredWrite {
 public:
  bool Post(HMODULE host, std::string message) {
    if (host == nullptr || busy_.exchange(true, std::memory_order_acq_rel)) return false;
    auto* const work = new (std::nothrow) Work{.owner = this, .message = std::move(message)};
    if (work != nullptr) {
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
              reinterpret_cast<LPCWSTR>(&Write), &work->self)
          && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
              reinterpret_cast<LPCWSTR>(host), &work->host)) {
        work->write = reinterpret_cast<LogMessage>(GetProcAddress(work->host, "ReShadeLogMessage"));
        if (work->write != nullptr) {
          if (HANDLE worker = CreateThread(nullptr, 0, Write, work, 0, nullptr)) {
            CloseHandle(worker);
            return true;
          }
        }
      }
      if (work->host != nullptr) {
        FreeLibrary(work->host);
      }
      if (work->self != nullptr) {
        FreeLibrary(work->self);
      }
      delete work;
    }
    busy_.store(false, std::memory_order_release);
    return false;
  }

 private:
  using LogMessage = void (*)(void*, int, const char*);
  struct Work {
    DeferredWrite* owner = nullptr;
    HMODULE self = nullptr;
    HMODULE host = nullptr;
    LogMessage write = nullptr;
    std::string message;
  };

  static DWORD WINAPI Write(void* data) {
    HMODULE self = nullptr;
    {
      const std::unique_ptr<Work> work(static_cast<Work*>(data));
      self = work->self;
      // The public null-module form does not access the add-on registry
      // while the host may be unregistering this module.
      try {
        work->write(nullptr, 3, work->message.c_str());
      } catch (...) {
        // A diagnostic failure never transfers reporting back to rendering.
      }
      FreeLibrary(work->host);
      work->owner->busy_.store(false, std::memory_order_release);
    }
    // No wait during add-on teardown. Finish the work before releasing the
    // last reference which owns both this code and its module-local state.
    FreeLibraryAndExitThread(self, 0);
  }

  std::atomic_bool busy_ = false;
};

}  // namespace renodx::addons::dlss5::frame_contract_log