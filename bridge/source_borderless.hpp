/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

#include "identity.hpp"

#pragma comment(lib, "comctl32.lib")

namespace renodx::addons::dlss5::bridge::borderless {

struct Bounds {
  DWORD style = 0;
  DWORD extended = 0;
  RECT frame{};
  RECT client{};
  RECT monitor{};
};

inline bool Same(const RECT& a, const RECT& b) noexcept {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

struct Desktop {
  // A thread ID alone cannot distinguish a destroyed HWND from a new one
  // created on the same game thread with a recycled handle.
  static constexpr wchar_t PROPERTY[] = L"NRNexus.SourceBorderless.78C358AF";

  struct PhysicalPixels {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    explicit operator bool() const noexcept { return previous != nullptr; }
    ~PhysicalPixels() {
      if (previous) SetThreadDpiAwarenessContext(previous);
    }
  };

  static DWORD Owner(HWND window) noexcept {
    DWORD pid = 0;
    const auto thread = GetWindowThreadProcessId(window, &pid);
    return pid == GetCurrentProcessId() ? thread : 0;
  }
  static DWORD Thread() noexcept { return GetCurrentThreadId(); }
  static uint64_t Clock() noexcept { return GetTickCount64(); }
  static bool Foreground(HWND window) noexcept { return GetForegroundWindow() == window; }
  static bool Busy() noexcept {
    GUITHREADINFO info{.cbSize = sizeof(info)};
    return GetGUIThreadInfo(Thread(), &info)
        && (info.flags & (GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE));
  }
  static bool Reachable(const RECT& frame) noexcept {
    return MonitorFromRect(&frame, MONITOR_DEFAULTTONULL) != nullptr;
  }
  static UINT Dpi(HWND window) noexcept { return GetDpiForWindow(window); }
  static bool Adjust(HWND window, DWORD style, DWORD extended, UINT dpi, RECT* frame, RECT* work) noexcept {
    MONITORINFO monitor{.cbSize = sizeof(monitor)};
    // AdjustWindowRectExForDpi cannot account for menu wrapping or scroll bars.
    if (GetMenu(window) || (style & (WS_VSCROLL | WS_HSCROLL | WS_MAXIMIZE | WS_MINIMIZE))
        || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), &monitor)
        || !AdjustWindowRectExForDpi(frame, style, FALSE, extended, dpi)) return false;
    *work = monitor.rcWork;
    return true;
  }
  static bool Clip(RECT* clip, RECT* desktop) noexcept {
    if (!GetClipCursor(clip)) return false;
    desktop->left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    desktop->top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    desktop->right = desktop->left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    desktop->bottom = desktop->top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return true;
  }
  static bool Eligible(HWND window) noexcept {
    return GetAncestor(window, GA_ROOTOWNER) == window
        && IsWindowVisible(window) && !IsIconic(window)
        && !(GetWindowLongW(window, GWL_STYLE) & WS_CHILD)
        && !(GetWindowLongW(window, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE));
  }

  static bool Read(HWND window, Bounds* result) noexcept {
    MONITORINFO monitor{.cbSize = sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)
        || !GetWindowRect(window, &result->frame) || !GetClientRect(window, &result->client)) return false;
    SetLastError(ERROR_SUCCESS);
    if (!MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&result->client), 2) && GetLastError()) return false;
    result->monitor = monitor.rcMonitor;
    SetLastError(ERROR_SUCCESS);
    result->style = GetWindowLongW(window, GWL_STYLE);
    if (!result->style && GetLastError()) return false;
    SetLastError(ERROR_SUCCESS);
    result->extended = GetWindowLongW(window, GWL_EXSTYLE);
    return result->extended || !GetLastError();
  }

  static bool Style(HWND window, int field, DWORD value) noexcept {
    SetLastError(ERROR_SUCCESS);
    return SetWindowLongW(window, field, static_cast<LONG>(value)) || !GetLastError();
  }
  static bool Position(HWND window, const RECT* frame, bool constrained = false) noexcept {
    const UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED
                     | (constrained ? SWP_NOSENDCHANGING : 0);
    if (!frame) return SetWindowPos(window, nullptr, 0, 0, 0, 0, flags | SWP_NOMOVE | SWP_NOSIZE);
    return SetWindowPos(window, nullptr, frame->left, frame->top, frame->right - frame->left, frame->bottom - frame->top, flags);
  }
  static bool Mark(HWND window, uintptr_t id) noexcept {
    return !GetPropW(window, PROPERTY) && SetPropW(window, PROPERTY, reinterpret_cast<HANDLE>(id));
  }
  static bool Owns(HWND window, uintptr_t id) noexcept {
    return GetPropW(window, PROPERTY) == reinterpret_cast<HANDLE>(id);
  }
  static void Forget(HWND window) noexcept { RemovePropW(window, PROPERTY); }

  static bool Guard(HWND window, SUBCLASSPROC callback, uintptr_t id, DWORD frame) noexcept {
    return SetWindowSubclass(window, callback, id, frame) != FALSE;
  }
  static void Unguard(HWND window, SUBCLASSPROC callback, uintptr_t id) noexcept {
    RemoveWindowSubclass(window, callback, id);
  }
  static LRESULT Forward(HWND window, UINT message, WPARAM param, LPARAM data) noexcept {
    return DefSubclassProc(window, message, param, data);
  }
  static bool SameScreen(HWND window, const WINDOWPOS& position) noexcept {
    // Use the window procedure's own coordinate space for both rectangles.
    // Never copy physical monitor pixels into a DPI-virtualized WINDOWPOS.
    RECT current;
    if (!GetWindowRect(window, &current)) return false;
    const LONG left = position.flags & SWP_NOMOVE ? current.left : position.x;
    const LONG top = position.flags & SWP_NOMOVE ? current.top : position.y;
    const LONG width = position.flags & SWP_NOSIZE ? current.right - current.left : position.cx;
    const LONG height = position.flags & SWP_NOSIZE ? current.bottom - current.top : position.cy;
    if (width <= 0 || height <= 0 || left > LONG_MAX - width || top > LONG_MAX - height) return false;
    const RECT proposed{left, top, left + width, top + height};
    const auto screen = MonitorFromRect(&current, MONITOR_DEFAULTTONULL);
    return screen && screen == MonitorFromRect(&proposed, MONITOR_DEFAULTTONULL);
  }

  static HHOOK Post(HWND window, DWORD thread, WPARAM tag, LPARAM serial, HOOKPROC callback) noexcept {
    // A late restore can outlive AddonUninit. Reuse the input observer's
    // per-owner module reference through thread exit, including during a hook.
    const auto hook = internal::ObserverThread::Install(callback, thread);
    if (!hook || PostMessageW(window, WM_NULL, tag, serial)) return hook;
    UnhookWindowsHookEx(hook);
    return nullptr;
  }
  static void Cancel(HHOOK hook) noexcept { UnhookWindowsHookEx(hook); }
  static LRESULT Next(int code, WPARAM flags, LPARAM data) noexcept {
    return CallNextHookEx(nullptr, code, flags, data);
  }
};

template <class System>
class Controller {
 public:
  struct Receipt {
    HWND window = nullptr;
    HRESULT result = E_FAIL;
    RECT original{};
    RECT target{};
    RECT client{};
    const char* reason = "apply";
    const char* clip = "unknown";
    UINT dpi = 0;
    RECT cursor_clip{};
    bool positioned = false;
    const char* step = "request";
    DWORD observed_style = 0;
    DWORD observed_extended = 0;
    RECT observed_client{};
    bool constrained = false;
    bool reframed = false;
    bool size_scoped = false;
    bool size_observed = false;
    bool size_filtered = false;
  };

 private:
  static constexpr WPARAM TAG = 0x4e524246u;
  static constexpr DWORD STYLE = WS_OVERLAPPEDWINDOW | WS_POPUP;
  static constexpr DWORD EXTENDED = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE;

  // Some old engines use WS_OVERLAPPED (zero) and no caption or sizing
  // styles. Converting that window to WS_POPUP can trigger a renderer reset.
  static DWORD BorderlessBits(DWORD style) noexcept { return (style & STYLE) ? WS_POPUP : 0; }

  struct Lease {
    HWND window = nullptr;
    DWORD thread = 0;
    uintptr_t id = 0;
    Bounds original;
    bool drifted = false;
    bool guarded = false;
    bool restore_frame = false;
    bool restore_position = false;
    bool rollback = false;
    UINT restore_dpi = 0;
  };
  struct Message {
    HWND window = nullptr;
    DWORD thread = 0;
    uintptr_t id = 0;
    HHOOK hook = nullptr;
    bool restore = false;
    bool reset = false;
    bool guard = false;
    SIZE back_buffer{};
    UINT previous_dpi = 0;
  };
  // No ReShade or graphics object crosses into the message pump. This
  // identity is compared only on the originating callback path.
  static inline std::mutex mutex_;
  static inline const void* selection_ = nullptr;
  static inline HWND desired_ = nullptr;
  static inline SIZE back_buffer_{};
  static inline uintptr_t size_id_ = 0;
  static inline bool attempted_ = false;
  static inline bool reset_ = false;
  static inline bool failed_ = false;
  static inline bool retried_frame_ = false;
  static inline unsigned restore_attempts_ = 0;
  static inline unsigned samples_ = 0;
  static inline uint64_t next_check_ = 0;
  static inline bool running_ = false;
  static inline uintptr_t serial_ = 0;
  static inline Message pending_;
  static inline Lease applied_;
  static inline std::optional<Receipt> report_;
  static inline std::optional<Receipt> previous_;

  static bool Selected(HWND window, uintptr_t size_id = 0) noexcept {
    std::lock_guard lock(mutex_);
    return desired_ == window && (!size_id || size_id == size_id_);
  }

  // DefWindowProc sends WM_SIZE inside WM_WINDOWPOSCHANGED. Only its direct
  // child can qualify. Nested moves, DPI, focus and system commands yield.
  struct SizeScope {
    Receipt* report;
    uintptr_t id;
    UINT dpi;
    bool forwarding = false;
    bool changed = false;
  };
  static inline thread_local SizeScope* sizing_ = nullptr;

  static LRESULT CALLBACK Preserve(HWND window, UINT message, WPARAM param, LPARAM data,
                                   UINT_PTR id, DWORD_PTR) noexcept {
    auto* scope = sizing_;
    if (!scope || scope->id != id || scope->report->window != window) {
      return System::Forward(window, message, param, data);
    }
    auto& report = *scope->report;
    const auto& target = report.target;
    const LONG width = target.right - target.left;
    const LONG height = target.bottom - target.top;
    const bool nested = std::exchange(scope->forwarding, true);
    const bool changed = std::exchange(scope->changed, false);
    if (message == WM_NCDESTROY) {
      sizing_ = nullptr;
      System::Unguard(window, Preserve, id);
      if (System::Owns(window, id)) System::Forget(window);
    } else if (!nested && message == WM_WINDOWPOSCHANGED && data) {
      const auto& pos = *reinterpret_cast<const WINDOWPOS*>(data);
      scope->changed = pos.hwnd == window && !(pos.flags & (SWP_NOSIZE | SWP_HIDEWINDOW | SWP_SHOWWINDOW))
                    && pos.cx == width && pos.cy == height
                    && ((pos.flags & SWP_NOMOVE) || (pos.x == target.left && pos.y == target.top));
    } else if (message == WM_SIZE) {
      report.size_observed = true;
      Bounds actual;
      if (changed && !report.size_filtered && param == SIZE_RESTORED && LOWORD(data) == width && HIWORD(data) == height
          && System::Owner(window) == System::Thread() && System::Owns(window, id) && System::Foreground(window)
          && !System::Busy() && System::Eligible(window) && System::Dpi(window) == scope->dpi && System::Read(window, &actual)
          && Same(actual.monitor, target) && Same(actual.client, target) && Selected(window, id)) {
        report.size_filtered = true;
        return 0;
      }
    }
    const auto result = System::Forward(window, message, param, data);
    scope->changed = changed;
    scope->forwarding = nested;
    return result;
  }

  static LRESULT CALLBACK Protect(HWND window, UINT message, WPARAM param, LPARAM data,
                                  UINT_PTR id, DWORD_PTR frame) noexcept {
    if (message == WM_NCDESTROY) {
      System::Unguard(window, Protect, id);
      if (System::Owns(window, id)) System::Forget(window);
    }
    // Let Windows handle activation, DPI changes and system commands, including
    // synchronous position/style changes made while dispatching them.
    static thread_local bool yielding = false;
    if (yielding) return System::Forward(window, message, param, data);
    if (message == WM_SYSCOMMAND || message == WM_DPICHANGED || message == WM_DISPLAYCHANGE
        || message == WM_ACTIVATE || message == WM_ACTIVATEAPP || message == WM_NCACTIVATE
        || message == WM_SETFOCUS || message == WM_KILLFOCUS) {
      yielding = true;
      const auto result = System::Forward(window, message, param, data);
      yielding = false;
      return result;
    }
    const auto result = System::Forward(window, message, param, data);
    if ((message != WM_WINDOWPOSCHANGING && message != WM_STYLECHANGING) || !data
        || System::Owner(window) != System::Thread() || !System::Owns(window, id)
        || !Selected(window) || !System::Foreground(window) || System::Busy() || !System::Eligible(window)) return result;

    // Leave Z-order, focus, visibility and every unrelated style bit intact.
    // Our own guarded placement skips the negotiation but still emits WM_SIZE.
    if (message == WM_WINDOWPOSCHANGING) {
      auto& position = *reinterpret_cast<WINDOWPOS*>(data);
      constexpr UINT geometry = SWP_NOSIZE | SWP_NOMOVE;
      if (position.hwnd == window && !(position.flags & (SWP_HIDEWINDOW | SWP_SHOWWINDOW))
          && (position.flags & geometry) != geometry && System::SameScreen(window, position)) {
        position.flags |= geometry;
      }
    } else {
      auto& style = *reinterpret_cast<STYLESTRUCT*>(data);
      if (param == static_cast<WPARAM>(GWL_STYLE) && !(style.styleNew & WS_CHILD)
          && !((style.styleNew ^ style.styleOld) & (WS_MINIMIZE | WS_MAXIMIZE | WS_VISIBLE))) {
        style.styleNew = (style.styleNew & ~STYLE) | static_cast<DWORD>(frame);
      } else if (param == static_cast<WPARAM>(GWL_EXSTYLE) && !(style.styleNew & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) {
        style.styleNew &= ~EXTENDED;
      }
    }
    return result;
  }

  static void Measure(Receipt& report) noexcept {
    // ClipCursor has no owner token. Observe the game's response to the real
    // WM_SIZE/WM_MOVE without changing its pointer, capture or raw input.
    report.dpi = System::Dpi(report.window);
    RECT desktop{};
    if (System::Clip(&report.cursor_clip, &desktop)) {
      report.clip = Same(report.cursor_clip, desktop) ? "virtual-screen"
                  : Same(report.cursor_clip, report.client) ? "client"
                  : Same(report.cursor_clip, report.original) ? "previous-client" : "custom";
    }
  }

  static Lease Restore(Lease lease, Receipt* report = nullptr) noexcept {
    const auto window = lease.window;
    if (!window || !System::Owns(window, lease.id)) return {};
    if (lease.guarded) {
      System::Unguard(window, Protect, lease.id);
      lease.guarded = false;
    }
    if (!report) lease.rollback = true;
    const auto current = [&] { return System::Owns(window, lease.id) && (lease.rollback || !Selected(window)); };
    Bounds now;
    if (!current() || System::Busy() || !System::Read(window, &now)) return lease;
    const auto& old = lease.original;
    if (report) {
      report->original = report->client = now.client;
      report->target = old.client;
    }
    // Retain unfinished work across a failed style write, frame refresh or
    // readback. An external move always supersedes a pending placement.
    if ((now.style & STYLE) == BorderlessBits(old.style) && !(now.extended & EXTENDED)) {
      lease.restore_position = Same(now.frame, old.monitor);
    }
    if ((now.style & STYLE) == WS_POPUP && (old.style & STYLE) != WS_POPUP) {
      if (!System::Style(window, GWL_STYLE, (now.style & ~STYLE) | (old.style & STYLE))) return lease;
      lease.restore_frame = true;
      if (!current() || !System::Read(window, &now) || (now.style & STYLE) == WS_POPUP) return lease;
    }
    if (!(now.extended & EXTENDED) && (old.extended & EXTENDED)) {
      if (!System::Style(window, GWL_EXSTYLE, now.extended | (old.extended & EXTENDED))) return lease;
      lease.restore_frame = true;
      if (!current() || !System::Read(window, &now) || !(now.extended & EXTENDED)) return lease;
    }
    if (!current()) return lease;
    auto destination = old.frame;
    if (lease.restore_dpi && !lease.rollback && lease.restore_position && Same(now.frame, old.monitor)
        && Same(now.monitor, old.monitor) && now.style == old.style && now.extended == old.extended
        && System::Dpi(window) == lease.restore_dpi) {
      // A game resize supplied a new client size while our popup had no
      // borders. Keep its placement, adding the restored non-client area.
      RECT frame{0, 0, old.client.right - old.client.left, old.client.bottom - old.client.top};
      RECT work{};
      if (System::Adjust(window, now.style, now.extended, lease.restore_dpi, &frame, &work)) {
        const LONG width = frame.right - frame.left;
        const LONG height = frame.bottom - frame.top;
        if (width > 0 && height > 0 && width <= work.right - work.left && height <= work.bottom - work.top) {
          const auto x = std::clamp(old.frame.left, work.left, work.right - width);
          const auto y = std::clamp(old.frame.top, work.top, work.bottom - height);
          destination = {x, y, x + width, y + height};
          if (report) report->target = {x - frame.left, y - frame.top, x - frame.left + old.client.right - old.client.left,
                                        y - frame.top + old.client.bottom - old.client.top};
        }
      }
    }
    const bool move = lease.restore_position && Same(now.frame, old.monitor) && !Same(now.frame, destination)
                   && System::Reachable(destination);
    if (move || lease.restore_frame) {
      const bool positioned = System::Position(window, move ? &destination : nullptr);
      if (report) report->positioned = positioned;
      if (!positioned || !current() || !System::Read(window, &now)) return lease;
      if (move && Same(now.frame, old.monitor)) return lease;
    }
    if (report) {
      report->client = now.client;
      report->result = Same(now.client, report->target) ? S_OK : S_FALSE;
      Measure(*report);
    }
    if (System::Owns(window, lease.id)) System::Forget(window);
    return {};
  }

  static Lease Apply(const Message& message, Lease lease, Receipt& report) noexcept {
    const auto window = message.window;
    if (lease.window && !System::Owns(window, lease.id)) return {};
    if (!System::Foreground(window) || System::Busy() || !System::Eligible(window)) {
      report.result = S_FALSE;
      return lease;
    }
    Bounds before;
    if (!System::Read(window, &before)) return lease;
    const bool initial = !lease.window && !message.guard;
    const auto& target = before.monitor;
    const auto width = static_cast<int64_t>(target.right) - target.left;
    const auto height = static_cast<int64_t>(target.bottom) - target.top;
    const auto source = message.back_buffer;
    const UINT dpi = source.cx > 0 ? System::Dpi(window) : 0;
    const bool rebuild = message.reset && lease.window && !lease.guarded && !lease.rollback && !message.guard
                      && Same(target, lease.original.monitor) && message.previous_dpi == dpi;
    const bool preserve = dpi && ((initial && !message.reset) || rebuild)
                       && width <= UINT16_MAX && height <= UINT16_MAX
                       && source.cx > 0 && source.cy > 0 && source.cx < width && source.cy < height
                       && static_cast<int64_t>(before.client.right) - before.client.left == source.cx
                       && static_cast<int64_t>(before.client.bottom) - before.client.top == source.cy
                       && source.cx * height == source.cy * width
                       && System::SameScreen(window, {window, nullptr, target.left, target.top,
                                                      static_cast<int>(width), static_cast<int>(height), 0});
    bool guard = message.guard;
    if (!lease.window) {
      if (!System::Mark(window, message.id)) return {};
      lease = {window, message.thread, message.id, before};
    } else {
      auto& saved = lease.original;
      if (preserve) lease.drifted = false;
      const bool drift = !preserve && Same(before.monitor, saved.monitor) && !Same(before.frame, saved.monitor);
      // A deferred size conflict is valid only for the marked, unchanged
      // placement. A monitor switch or a new game placement supersedes it.
      if (guard) {
        guard = drift && Same(before.frame, saved.frame) && Same(before.client, saved.client)
             && before.style == saved.style && before.extended == saved.extended;
      }
      guard |= drift && lease.drifted && Same(before.frame, saved.frame);
      if (drift || !Same(before.monitor, saved.monitor)) lease.drifted = drift;
      lease.restore_frame = lease.restore_position = false;
      if ((before.style & STYLE) != WS_POPUP) saved.style = before.style;
      if (before.extended & EXTENDED) saved.extended = before.extended;
      if (!Same(before.frame, saved.monitor)) {
        // A game resize or player move takes precedence over the original
        // window placement. Keep it as the return destination on mode exit.
        saved.frame = before.frame;
        saved.client = before.client;
        lease.restore_dpi = 0;
      }
      saved.monitor = before.monitor;
    }
    report.original = lease.original.client;
    report.client = before.client;
    report.target = before.monitor;
    const DWORD frame = BorderlessBits(before.style);
    const DWORD style = (before.style & ~STYLE) | frame;
    const DWORD extended = before.extended & ~EXTENDED;
    if (before.style == style && before.extended == extended && Same(before.client, before.monitor)) {
      report.result = S_OK;
      Measure(report);
      return lease;
    }
    // Attach only to a proven conflict on this owner thread. The observer
    // which delivered this message holds the module through thread exit.
    if (guard && !lease.guarded && Selected(window) && System::Owns(window, lease.id)
        && System::Foreground(window) && !System::Busy() && System::Eligible(window)) {
      lease.guarded = System::Guard(window, Protect, lease.id, frame);
    }
    report.constrained = lease.guarded;
    Bounds actual = before;
    const auto current = [&] {
      return Selected(window) && System::Owns(window, lease.id) && System::Foreground(window)
          && !System::Busy() && System::Eligible(window);
    };
    const auto unchanged = [&](const char* step) {
      report.step = step;
      return current() && System::Read(window, &actual) && Same(actual.frame, before.frame)
          && Same(actual.monitor, before.monitor) && (actual.style & STYLE) == frame;
    };
    const auto position = [&] {
      if (!preserve || !Selected(window, lease.id) || System::Dpi(window) != dpi
          || !System::Guard(window, Preserve, lease.id, 0)) {
        return System::Position(window, &target, lease.guarded);
      }
      // Never pass stack storage to the subclass. Clear the owner-thread
      // binding before detach, including when placement fails.
      report.size_scoped = true;
      SizeScope scope{&report, lease.id, dpi};
      sizing_ = &scope;
      const bool positioned = System::Position(window, &target);
      if (std::exchange(sizing_, nullptr)) System::Unguard(window, Preserve, lease.id);
      return positioned;
    };
    report.step = "style";
    if (current() && (style == before.style || System::Style(window, GWL_STYLE, style)) && unchanged("frame")
        && (!(actual.extended & EXTENDED) || System::Style(window, GWL_EXSTYLE, actual.extended & ~EXTENDED))
        && unchanged("edge") && !(actual.extended & EXTENDED)
        && (report.positioned = position())
        && System::Owns(window, lease.id) && System::Read(window, &actual)) {
      report.step = "client";
      if (!lease.guarded && !Same(actual.client, before.monitor) && Same(actual.frame, before.frame)
          && Same(actual.monitor, before.monitor) && (actual.style & STYLE) == frame
          && !(actual.extended & EXTENDED) && current()) {
        // The application kept the exact old frame in WM_WINDOWPOSCHANGING.
        // Retry once without that negotiation. WM_WINDOWPOSCHANGED and the
        // resulting WM_SIZE/WM_MOVE still go to the game. Never chase a move.
        const bool exact = initial && !Same(before.frame, before.monitor) && Same(actual.client, before.client);
        report.constrained = true;
        if (!System::Position(window, &before.monitor, true) || !System::Owns(window, lease.id)
            || !System::Read(window, &actual)) return Restore(lease);
        // A nested WM_SIZE handler can put the old frame back even after
        // SWP_NOSENDCHANGING. Keep its identity marker for one delayed check
        // only when both attempts left the original physical layout intact.
        if (exact && Same(actual.frame, before.frame) && Same(actual.client, before.client)
            && Same(actual.monitor, before.monitor) && actual.style == before.style
            && actual.extended == before.extended && current()) {
          report.step = "snapback";
          report.reframed = true;
        }
      }
      report.client = actual.client;
      Measure(report);
      if (Same(actual.client, before.monitor) && Same(actual.monitor, before.monitor)
          && (actual.style & STYLE) == frame && !(actual.extended & EXTENDED)) {
        report.observed_style = actual.style;
        report.observed_extended = actual.extended;
        report.observed_client = actual.client;
        report.result = S_OK;
        if (rebuild && report.size_filtered && report.dpi == dpi && (before.style & STYLE) == WS_POPUP
            && (lease.original.style & STYLE) != WS_POPUP) lease.restore_dpi = dpi;
        return lease;
      }
    }
    report.observed_style = actual.style;
    report.observed_extended = actual.extended;
    report.observed_client = actual.client;
    if (report.reframed) return lease;
    // Legacy renderers may replace the startup frame synchronously inside
    // WM_STYLECHANGED. Yield to that transition before taking a fresh lease.
    report.reframed = !report.positioned && !Same(before.frame, actual.frame)
                   && Same(before.monitor, actual.monitor) && current();
    if (!System::Owns(window, lease.id)) return {};
    lease = Restore(lease);
    if (System::Thread() == System::Owner(window) && System::Read(window, &actual)) {
      report.client = actual.client;
      Measure(report);
    }
    return lease;
  }

  static void Schedule() noexcept {
    if (running_) return;
    if (applied_.window && applied_.thread != System::Owner(applied_.window)) applied_ = {};
    const bool restore = applied_.window && (applied_.window != desired_ || applied_.rollback);
    // Follow has no Present callback to retry an interrupted restore. Post
    // one further owner dispatch, then retain the lease until rebind/shutdown.
    if (restore && restore_attempts_ >= 2) return;
    const auto window = restore ? applied_.window : attempted_ ? nullptr : desired_;
    if (pending_.window == window && pending_.restore == restore && (!window || pending_.thread == System::Owner(window))) return;
    if (pending_.hook) System::Cancel(pending_.hook);
    pending_ = {};
    if (!window) return;
    if (!restore) {
      attempted_ = true;
      samples_ = 0;
      next_check_ = System::Clock() + 350;
      if (!System::Foreground(window)) {
        reset_ = false;
        return;
      }
    }
    const bool reset = !restore && std::exchange(reset_, false);
    const auto thread = System::Owner(window);
    if (!thread) return;
    if (!++serial_) ++serial_;
    auto hook = System::Post(window, thread, TAG, static_cast<LPARAM>(serial_), Observe);
    if (!hook && restore && !restore_attempts_ && thread == System::Owner(window)) {
      ++restore_attempts_;
      hook = System::Post(window, thread, TAG, static_cast<LPARAM>(serial_), Observe);
    }
    if (hook) {
      pending_ = {window, thread, serial_, hook, restore, reset, !restore && retried_frame_};
    } else {
      report_ = Receipt{window, E_HANDLE, {}, {}, {}, restore ? "restore" : "apply"};
      failed_ = true;
    }
  }

  static void Dispatch(HWND window, uintptr_t serial, bool shutdown = false) noexcept {
    Message message;
    Lease old;
    {
      std::lock_guard lock(mutex_);
      if (shutdown) {
        restore_attempts_ = 0;
        selection_ = nullptr;
        desired_ = nullptr;
        report_.reset();
        // An unloading owner may never pump again. Do not require a new
        // message or a successful hook installation for this last restore.
        if (running_ || !applied_.window || applied_.thread != System::Thread()) {
          Schedule();
          return;
        }
        window = applied_.window;
      } else if (running_ || !pending_.hook || pending_.window != window || pending_.id != serial
                 || pending_.thread != System::Thread()) {
        return;
      }
      message = std::exchange(pending_, {});
      old = std::exchange(applied_, {});
      if (!shutdown && !message.restore && back_buffer_.cx && (message.reset || !old.window)) {
        message.back_buffer = back_buffer_;
        if (message.reset && previous_ && previous_->window == window && previous_->result == S_OK
            && Same(previous_->client, previous_->target)) message.previous_dpi = previous_->dpi;
        size_id_ = old.window ? old.id : message.id;
      }
      running_ = true;
    }
    // Window style and placement calls can synchronously re-enter Resize,
    // Present and Destroy. No mutex or swap-chain borrow survives this call.
    if (message.hook) System::Cancel(message.hook);
    const bool restore = shutdown || message.restore;
    Lease next = old;
    Receipt result{window};
    result.reason = restore ? "restore" : message.reset ? "reset" : old.window ? "recheck" : "apply";
    if (System::Thread() == System::Owner(window)) {
      typename System::PhysicalPixels pixels;
      if (pixels) {
        next = restore ? Restore(old, &result) : Apply(message, old, result);
      } else if (restore && old.guarded && System::Owns(window, old.id)) {
        System::Unguard(window, Protect, old.id);
        next.guarded = false;
      }
    } else {
      next = {};
    }
    {
      std::lock_guard lock(mutex_);
      running_ = false;
      size_id_ = 0;
      applied_ = next;
      if (restore && next.window) ++restore_attempts_;
      else restore_attempts_ = 0;
      if (restore && !desired_) {
        report_ = result;
      } else if (!restore && window == desired_ && result.result != S_FALSE) {
        failed_ = FAILED(result.result);
        if (failed_ && result.reframed && !retried_frame_) {
          retried_frame_ = true;
          failed_ = false;
          next_check_ = System::Clock() + 350;
        }
        if (SUCCEEDED(result.result)) retried_frame_ = false;
        if (result.positioned || !previous_ || previous_->result != result.result || previous_->dpi != result.dpi
            || previous_->clip != result.clip || !Same(previous_->target, result.target)
            || !Same(previous_->client, result.client)) {
          report_ = result;
        }
        previous_ = result;
      }
      Schedule();
    }
  }

  static LRESULT CALLBACK Observe(int code, WPARAM flags, LPARAM data) noexcept {
    if (code == HC_ACTION && flags == PM_REMOVE) {
      const auto& message = *reinterpret_cast<const MSG*>(data);
      if (message.message == WM_NULL && message.wParam == TAG) {
        Dispatch(message.hwnd, static_cast<uintptr_t>(message.lParam));
      }
    }
    return System::Next(code, flags, data);
  }

 public:
  static std::optional<Receipt> Select(const void* chain, HWND window, bool preserve_size = false,
                                       SIZE back_buffer = {}) noexcept {
    std::lock_guard lock(mutex_);
    if (!chain) window = nullptr;
    if (!window || !preserve_size) back_buffer = {};
    if (back_buffer.cx != back_buffer_.cx || back_buffer.cy != back_buffer_.cy
        || window != desired_ || chain != selection_) size_id_ = 0;
    back_buffer_ = back_buffer;
    if (window != desired_ || chain != selection_) {
      restore_attempts_ = 0;
      selection_ = chain;
      desired_ = window;
      attempted_ = false;
      retried_frame_ = failed_ = reset_ = false;
      report_.reset();
      previous_.reset();
      Schedule();
    } else if (window && !pending_.hook && !running_) {
      // Monitor changes and game-side window moves need no WndProc subclass.
      // Only sample the clock every eighth Present and inspect on the owner.
      if (reset_ || (!failed_ && !(++samples_ & 7u) && System::Clock() >= next_check_)) {
        attempted_ = false;
        Schedule();
      }
    }
    return std::exchange(report_, {});
  }

  static void Release(const void* chain, bool resize) noexcept {
    std::lock_guard lock(mutex_);
    if (!chain || selection_ != chain) return;
    if (resize) {
      // A synchronous WM_SIZE from our own apply or rollback is already
      // covered by the final physical read. Never feed it back as a retry.
      if (running_) {
        size_id_ = 0;
        return;
      }
      reset_ = true;
      if (pending_.hook && !pending_.restore) {
        System::Cancel(pending_.hook);
        pending_ = {};
      }
      return;
    }
    selection_ = nullptr;
    desired_ = nullptr;
    reset_ = false;
    report_.reset();
    Schedule();
  }

  static void Shutdown() noexcept { Dispatch(nullptr, 0, true); }
};

}  // namespace renodx::addons::dlss5::bridge::borderless

namespace renodx::addons::dlss5::bridge {
using SourceBorderless = borderless::Controller<borderless::Desktop>;
}
