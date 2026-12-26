/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgicommon.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <vector>

#include "source_frame.hpp"

namespace nr::test::source {

struct ModeSchedule {
  bool probe = false;
  bool startup = false;
  uint32_t enter = UINT32_MAX;
  uint32_t leave = UINT32_MAX;
  uint32_t reposition = UINT32_MAX;

  bool Exclusive() const { return startup || enter != UINT32_MAX; }
  bool Enabled() const { return probe || Exclusive() || leave != UINT32_MAX || reposition != UINT32_MAX; }

  bool Requested(uint32_t frame) const {
    if (startup) return frame < leave || frame >= enter;
    return frame >= enter && frame < leave;
  }

  void Validate(bool directx, bool hidden, uint32_t switch_at, uint32_t abrupt_at, uint32_t resize_at) const {
    if (!Enabled()) return;
    Check(directx && !hidden && !switch_at, "display probes require a single visible Direct3D window");
    Check(!Exclusive() || abrupt_at == UINT32_MAX, "an exclusive trial must release its display before exit");
    if (startup) {
      Check(enter == UINT32_MAX || leave < enter, "initial exclusive mode must leave before reentry");
    } else {
      Check(leave == UINT32_MAX || enter < leave, "windowed-at requires prior exclusive mode");
    }
    if (resize_at != UINT32_MAX) {
      Check(!Requested(resize_at) && resize_at != leave, "schedule the non-desktop buffer resize in windowed mode");
    }
  }
};

struct DesktopMode {
  HMONITOR monitor = nullptr;
  RECT bounds{};
  DXGI_RATIONAL refresh{};

  Size Dimensions() const {
    return {static_cast<UINT>(bounds.right - bounds.left), static_cast<UINT>(bounds.bottom - bounds.top)};
  }

  bool Same(const DesktopMode& other) const {
    return monitor == other.monitor && EqualRect(&bounds, &other.bounds)
        && uint64_t{refresh.Numerator} * other.refresh.Denominator == uint64_t{other.refresh.Numerator} * refresh.Denominator;
  }

  static DesktopMode Read(HWND window) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DesktopMode mode{.monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL)};
    Check(mode.monitor && GetMonitorInfoW(mode.monitor, &info), "window has no attached display");
    mode.bounds = info.rcMonitor;
    // EDID nominal rates and EnumDisplaySettings' integer rounding can pick
    // the wrong mode for 59.94/119.88 Hz. Use this active display path only.
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
      UINT32 paths = 0, modes = 0;
      Check(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) == ERROR_SUCCESS, "display path count");
      std::vector<DISPLAYCONFIG_PATH_INFO> active(paths);
      std::vector<DISPLAYCONFIG_MODE_INFO> available(modes);
      const auto query = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, active.data(), &modes, available.data(), nullptr);
      if (query == ERROR_INSUFFICIENT_BUFFER) continue;
      Check(query == ERROR_SUCCESS, "active display paths");
      for (UINT32 i = 0; i < paths; ++i) {
        const auto& path = active[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS
            || _wcsicmp(source.viewGdiDeviceName, info.szDevice)) continue;
        const auto rate = path.targetInfo.refreshRate;
        Check(rate.Numerator && rate.Denominator, "unknown display refresh");
        const DesktopMode candidate{mode.monitor, mode.bounds, {rate.Numerator, rate.Denominator}};
        Check(!mode.refresh.Numerator || mode.Same(candidate), "ambiguous cloned display refresh");
        mode = candidate;
      }
      break;
    }
    Check(mode.refresh.Numerator, "online display path not found");
    return mode;
  }
};

struct WindowView {
  RECT window{};
  RECT client{};
  DWORD style = 0;
  DWORD extended = 0;
  UINT dpi = 0;
  unsigned foreground = 0, focus = 0;
  unsigned client_mask = 0, window_mask = 0, round_trip = 0;

  static WindowView Read(HWND hwnd) {
    WindowView actual{};
    POINT origin{};
    Check(GetWindowRect(hwnd, &actual.window) && GetClientRect(hwnd, &actual.client) && ClientToScreen(hwnd, &origin)
              && OffsetRect(&actual.client, origin.x, origin.y) && !IsRectEmpty(&actual.client), "read window geometry");
    actual.style = static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE));
    actual.extended = static_cast<DWORD>(GetWindowLongW(hwnd, GWL_EXSTYLE));
    actual.dpi = GetDpiForWindow(hwnd);
    actual.foreground = (GetForegroundWindow() == hwnd);
    actual.focus = (GetFocus() == hwnd);
    actual.HitTest(hwnd);
    return actual;
  }

  bool Same(const WindowView& other) const {
    return EqualRect(&window, &other.window) && EqualRect(&client, &other.client)
        && style == other.style && extended == other.extended;
  }

  Size Dimensions() const {
    return {static_cast<UINT>(client.right - client.left), static_cast<UINT>(client.bottom - client.top)};
  }

  void HitTest(HWND hwnd) {
    const std::array<POINT, 5> points{
        POINT{client.left + 12, client.top + 12}, POINT{client.right - 13, client.top + 12},
        POINT{client.left + 12, client.bottom - 13}, POINT{client.right - 13, client.bottom - 13},
        POINT{client.left + (client.right - client.left) / 2, client.top + (client.bottom - client.top) / 2}};
    for (unsigned i = 0; i < points.size(); ++i) {
      const auto point = points[i];
      if (!PtInRect(&client, point)) continue;
      auto check = point;
      if (ScreenToClient(hwnd, &check) && ClientToScreen(hwnd, &check) && check.x == point.x && check.y == point.y) {
        round_trip |= 1U << i;
      }
      // No synthetic input or cursor movement. NCHITTEST only targets our
      // own HWND. Record a bit, never the identity of another window.
      if (point.x >= INT16_MIN && point.x <= INT16_MAX && point.y >= INT16_MIN && point.y <= INT16_MAX
          && SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y)) == HTCLIENT) {
        client_mask |= 1U << i;
      }
      if (WindowFromPoint(point) == hwnd) {
        window_mask |= 1U << i;
      }
    }
  }

  void Print(const DesktopMode& desktop, Size buffers) const {
    const auto bounds = desktop.bounds;
    const auto dims = Dimensions();
    std::printf(",\"window_rect\":[%ld,%ld,%ld,%ld],\"client_rect\":[%ld,%ld,%ld,%ld],"
                "\"monitor_rect\":[%ld,%ld,%ld,%ld],\"client_width\":%u,\"client_height\":%u,"
                "\"style\":%lu,\"ex_style\":%lu,\"dpi\":%u,\"foreground\":%u,\"focus\":%u,"
                "\"hit_client_mask\":%u,\"hit_window_mask\":%u,\"round_trip_mask\":%u,"
                "\"scale_x\":%.7f,\"scale_y\":%.7f,\"desktop_refresh\":[%u,%u],\"monitor_filled\":%u",
                window.left, window.top, window.right, window.bottom, client.left, client.top, client.right, client.bottom,
                bounds.left, bounds.top, bounds.right, bounds.bottom, dims.width, dims.height, style, extended,
                dpi, foreground, focus, client_mask, window_mask, round_trip, static_cast<double>(dims.width) / buffers.width,
                static_cast<double>(dims.height) / buffers.height, desktop.refresh.Numerator, desktop.refresh.Denominator,
                static_cast<unsigned>(EqualRect(&client, &bounds) != FALSE));
  }
};

}  // namespace nr::test::source
