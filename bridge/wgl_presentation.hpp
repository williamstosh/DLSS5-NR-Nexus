/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>

#include "protocol.hpp"
#include "wgl_host/client.hpp"

namespace renodx::addons::dlss5::bridge {

// Some fullscreen WGL drivers scan out the source even though a visible
// DXGI carrier covers it. Only delegate swaps while that carrier progresses.
class WglPresentation : public wgl_host::Client {
 public:
  using Delegate = BOOL(WINAPI*)(const void*, HDC);

  struct Delay {
    std::shared_ptr<void> timer;
    DWORD timeout = 0;

    void Wait() const noexcept {
      if (timer) WaitForSingleObject(timer.get(), timeout);
    }
  };

  static bool BackBuffer(DWORD flags) noexcept {
    // An exchange format promises that the old front becomes the next back.
    // A single-buffered application can also write straight to the front.
    return (flags & (PFD_DOUBLEBUFFER | PFD_SWAP_EXCHANGE | PFD_STEREO)) == PFD_DOUBLEBUFFER;
  }

  bool Progress(const Session* session, bool accepted, LONG previous_busy, ULONGLONG now) noexcept {
    if (!session || session->status != static_cast<LONG>(Status::RUNNING) || !session->visible ||
        !session->processor_pid || !session->route.generation) {
      generation_ = 0;
      return false;
    }
    const LONG presented = session->presented;
    if (session->route.generation != generation_) {
      generation_ = session->route.generation;
      presented_ = presented;
      seen_ = false;
      return false;
    }
    if (presented != presented_) {
      presented_ = presented;
      progress_ = now;
      seen_ = true;
    }
    // Busy means the GPU still owns every slot. A failed submission or a
    // lost context must instead let the game continue presenting natively.
    return seen_ && now - progress_ < 200 && (accepted || (delegated_ && session->busy != previous_busy));
  }

  bool Delegated() const noexcept { return delegated_; }
  DWORD Refresh() const noexcept { return hz_; }

  Delay Handoff(Delegate dispatch, const void* chain, HDC dc, HWND window, const RECT& client,
                const Session* session, bool accepted, LONG previous_busy, DWORD flags, int interval) {
    const auto now = GetTickCount64();
    if (!dispatch || !BackBuffer(flags) || !Progress(session, accepted, previous_busy, now)
        || (!accepted && Independent(dispatch))
        || !Covers(window, client, *session, now) || interval < 0 ||
        (interval && (!hz_ || static_cast<DWORD>(interval) > hz_)) || !dispatch(chain, dc)) {
      delegated_ = false;
      deadline_ = 0;
      return {};
    }
    delegated_ = true;
    return Pace(interval);
  }

 private:
  bool Covers(HWND window, const RECT& client, const Session& session, ULONGLONG now) noexcept {
    if (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)) != session.route.source_window ||
        client.right != static_cast<LONG>(session.route.width) || client.bottom != static_cast<LONG>(session.route.height))
      return false;
    const HWND foreground = GetForegroundWindow();
    if (GetAncestor(window, GA_ROOT) != foreground) {
      DWORD owner = 0;
      if (!session.editing || !GetWindowThreadProcessId(foreground, &owner) ||
          owner != static_cast<DWORD>(session.processor_pid)) return false;
    }
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    POINT origin{};
    if (!monitor || !GetMonitorInfoW(monitor, &info) || !ClientToScreen(window, &origin) ||
        origin.x != info.rcMonitor.left || origin.y != info.rcMonitor.top ||
        origin.x + client.right != info.rcMonitor.right || origin.y + client.bottom != info.rcMonitor.bottom) return false;
    if (monitor_ != monitor || now >= refresh_at_) {
      DEVMODEW mode{};
      mode.dmSize = sizeof(mode);
      hz_ = EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1
          ? mode.dmDisplayFrequency : 0;
      monitor_ = monitor;
      refresh_at_ = now + 2000;
    }
    return true;
  }

  // Replace only the source swap interval. Never wait for a carrier event,
  // a generated frame or a GPU fence. The caller releases its locks first.
  Delay Pace(int interval) {
    if (interval == 0) {
      deadline_ = 0;
      return {};
    }
    LARGE_INTEGER now{}, frequency{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    const auto period = frequency.QuadPart * interval / hz_;
    if (!deadline_ || deadline_ < now.QuadPart - period || deadline_ > now.QuadPart + period)
      deadline_ = now.QuadPart;
    const auto remaining = deadline_ - now.QuadPart;
    deadline_ += period;
    if (remaining <= 0) return {};
    if (!timer_) {
      auto handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_MODIFY_STATE | SYNCHRONIZE);
      if (!handle) handle = CreateWaitableTimerW(nullptr, FALSE, nullptr);
      if (!handle) return {};
      timer_ = std::shared_ptr<void>(handle, CloseHandleDeleter{});
    }
    LARGE_INTEGER due{};
    due.QuadPart = -(remaining * 10000000 / frequency.QuadPart);
    if (!SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) return {};
    return {timer_, static_cast<DWORD>(remaining * 1000 / frequency.QuadPart + 2)};
  }

  uint64_t generation_ = 0;
  LONG presented_ = 0;
  ULONGLONG progress_ = 0;
  bool seen_ = false;
  bool delegated_ = false;
  HMONITOR monitor_ = nullptr;
  DWORD hz_ = 0;
  ULONGLONG refresh_at_ = 0;
  std::shared_ptr<void> timer_;
  int64_t deadline_ = 0;
};
}  // namespace renodx::addons::dlss5::bridge
