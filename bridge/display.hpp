/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <utility>

#include "../brand.h"
#include "output_control.hpp"
#include "protocol.hpp"

namespace renodx::addons::dlss5::bridge {

// Apply the application's signal to the outer swapchain. The Nexus frontend,
// when present, retains ownership of its physical format and Auto HDR output.
inline HRESULT SetCarrierColor(IDXGISwapChain3* swapchain, DXGI_COLOR_SPACE_TYPE source,
                               const DXGI_HDR_METADATA_HDR10* metadata = nullptr) noexcept {
  if (swapchain == nullptr || (metadata && source != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)) return E_INVALIDARG;
  DXGI_SWAP_CHAIN_DESC1 desc{};
  if (const auto hr = swapchain->GetDesc1(&desc); FAILED(hr)) return hr;
  if (!ValidColor(desc.Format, source)) return DXGI_ERROR_UNSUPPORTED;

  UINT support = 0;
  if (const auto hr = swapchain->CheckColorSpaceSupport(source, &support); FAILED(hr)) return hr;
  if (!(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) return DXGI_ERROR_UNSUPPORTED;
  OutputControl control;
  if (const auto hr = control.Resolve(swapchain); FAILED(hr) && (metadata || hr != E_NOINTERFACE)) {
    return hr;
  }
  if (const auto hr = swapchain->SetColorSpace1(source); FAILED(hr)) return hr;
  if (!control.chain) return S_OK;
  if (!metadata) return control.chain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr);
  auto payload = *metadata;
  return control.chain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(payload), &payload);
}

// One output per carrier process. Open, pump messages, update and close on the
// owning thread. No cross-process owner/parent relationship or input attachment.
class CarrierDisplay {
 public:
  CarrierDisplay() = default;
  CarrierDisplay(const CarrierDisplay&) = delete;
  CarrierDisplay& operator=(const CarrierDisplay&) = delete;
  ~CarrierDisplay() { Close(); }

  HWND Window() const noexcept { return window_; }
  bool Visible() const noexcept { return window_ && IsWindowVisible(window_); }
  bool Editing() const noexcept { return editing_; }
  bool TakeLegacyToggle() noexcept { return std::exchange(legacy_toggle_, false); }

  // The add-on's own menu request reaches the same window/focus owner as
  // the compatibility shortcut. A closed or unrelated foreground restores
  // click-through; an explicit open is only relevant to this visible session.
  bool RequestEditing(bool editing) noexcept {
    if (!window_) return false;
    if (editing_ == editing) return true;
    if (editing) {
      const auto foreground = GetForegroundWindow();
      if (!Visible() || !SourceCurrent() || (foreground != root_ && foreground != window_)) return false;
    }
    return SetEditing(editing);
  }

  struct Target {
    LONG width = 0, height = 0;
    HMONITOR monitor = nullptr;
    bool operator==(const Target&) const = default;
  };
  Target CurrentTarget() const noexcept { return target_; }

  bool Open(HWND source, DWORD source_pid) noexcept {
    if (window_ || !source || !source_pid) return false;
    source_ = source;
    source_pid_ = source_pid;
    source_thread_ = GetWindowThreadProcessId(source_, nullptr);
    root_ = GetAncestor(source_, GA_ROOT);
    if (!SourceCurrent()) return false;

    previous_dpi_ = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!previous_dpi_) return false;
    closing_ = false;
    const auto instance = GetModuleHandleW(nullptr);
    const WNDCLASSW description{
        .lpfnWndProc = WindowProc,
        .hInstance = instance,
        .hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)),
        .lpszClassName = CLASS_NAME};
    window_class_ = RegisterClassW(&description);
    RECT bounds{};
    if (!window_class_ || !ClientBounds(&bounds)) {
      Close();
      return false;
    }

    // HTTRANSPARENT alone only continues hit testing within the same thread.
    // Layered + transparent lets the game receive clicks across processes.
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | PASSIVE_STYLE, CLASS_NAME,
                              L"" NR_NEXUS_ADDON_NAME L" Output", WS_POPUP, bounds.left, bounds.top,
                              bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr, nullptr, instance, this);
    if (!window_ || !SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA)) {
      Close();
      return false;
    }
    target_ = {bounds.right - bounds.left, bounds.bottom - bounds.top, MonitorFromRect(&bounds, MONITOR_DEFAULTTONULL)};
    return true;
  }

  // Call even during idle periods. Fresh means the carrier has a recently
  // submitted image for this generation, not merely a live producer.
  bool Update(bool has_fresh_frame, bool hold_last = false) noexcept {
    if (!window_) return false;
    if (closing_ || !SourceCurrent()) {
      Hide();
      return false;
    }
    const auto foreground = GetForegroundWindow();
    const bool editor_owns_focus = editing_ && foreground && GetAncestor(foreground, GA_ROOTOWNER) == window_;
    if ((foreground != root_ && !editor_owns_focus) || !IsWindowVisible(source_) || IsIconic(root_)) return Hide();

    RECT bounds{}, previous{};
    if (!ClientBounds(&bounds)) return Hide();
    const auto monitor = MonitorFromRect(&bounds, MONITOR_DEFAULTTONULL);
    if (!monitor) return Hide();
    const auto old_monitor = target_.monitor;
    target_ = {bounds.right - bounds.left, bounds.bottom - bounds.top, monitor};
    if (!GetWindowRect(window_, &previous)) return false;
    // A hold may preserve visibility but never restore it or move a stale
    // image to another client rectangle, display or editing session.
    const bool can_hold = hold_last && Visible() && !editing_ && old_monitor == monitor && EqualRect(&bounds, &previous);
    if (!has_fresh_frame && !can_hold) {
      // The first frame after a move can query the output before it is shown.
      if (!Hide()) return false;
      return EqualRect(&bounds, &previous)
          || SetWindowPos(window_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                          SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
    }
    const bool game_topmost = (GetWindowLongPtrW(root_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    const bool output_topmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    const auto above_game = GetWindow(root_, GW_HWNDPREV);
    const bool reorder = !editor_owns_focus && (above_game != window_ || game_topmost != output_topmost);
    if (!Visible() || reorder || !EqualRect(&bounds, &previous)) {
      UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW;
      HWND position = above_game;
      if (!reorder) {
        flags |= SWP_NOZORDER;
      } else if (game_topmost != output_topmost) {
        position = (game_topmost ? HWND_TOPMOST : HWND_NOTOPMOST);
      } else if (!above_game || (!game_topmost && (GetWindowLongPtrW(above_game, GWL_EXSTYLE) & WS_EX_TOPMOST))) {
        position = HWND_TOP;
      }
      if (!SetWindowPos(window_, position, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                        flags)) return false;
    }

    if (editor_owns_focus) {
      click_deadline_ = 0;
    } else if (editing_) {
      const auto now = GetTickCount64();
      if (now >= click_deadline_) {
        if (!SetEditing(false)) return false;
      } else if (foreground == root_ && now >= next_activation_) {
        // The source may grant foreground permission after our first
        // explicit request. Retry inside the existing short edit window.
        next_activation_ = now + 200;
        SetForegroundWindow(window_);
      }
    }
    if (foreground == root_ || foreground == window_) {
      // ReShade can block GetAsyncKeyState while its own overlay is open.
      // Register only for a visible, foreground session. Never take over an
      // existing registration or poll when another app owns the foreground.
      if (shortcut_ == Shortcut::IDLE) {
        shortcut_ = (RegisterHotKey(window_, EDIT_ID, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_HOME)
                     ? Shortcut::BOUND : Shortcut::POLL);
      }
      if (shortcut_ == Shortcut::POLL) {
        const bool home = (GetAsyncKeyState(VK_HOME) & 0x8000) != 0;
        toggle_ = home && !home_down_ && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000);
        home_down_ = home;
      }
      if (toggle_) {
        toggle_ = false;
        if (!SetEditing(!editing_)) return false;
        legacy_toggle_ = true;
      }
    } else {
      ReleaseShortcut();
    }
    return true;
  }

  void Close() noexcept {
    if (window_) {
      Hide();
      DestroyWindow(window_);
      window_ = nullptr;
    }
    if (window_class_) {
      UnregisterClassW(CLASS_NAME, GetModuleHandleW(nullptr));
      window_class_ = 0;
    }
    if (previous_dpi_) {
      SetThreadDpiAwarenessContext(previous_dpi_);
      previous_dpi_ = nullptr;
    }
  }

 private:
  static constexpr wchar_t CLASS_NAME[] = L"NRNexusCarrierOutput";
  static constexpr LONG_PTR PASSIVE_STYLE = WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
  static constexpr int EDIT_ID = 1;
  enum class Shortcut { IDLE, BOUND, POLL };
  Target target_;
  HWND source_ = nullptr, root_ = nullptr, window_ = nullptr;
  DWORD source_pid_ = 0, source_thread_ = 0;
  DPI_AWARENESS_CONTEXT previous_dpi_ = nullptr;
  ATOM window_class_ = 0;
  ULONGLONG click_deadline_ = 0, next_activation_ = 0;
  Shortcut shortcut_ = Shortcut::IDLE;
  bool closing_ = false, editing_ = false, home_down_ = true, toggle_ = false, legacy_toggle_ = false;

  bool SourceCurrent() const noexcept {
    DWORD pid = 0, root_pid = 0;
    return source_thread_ && root_ && GetWindowThreadProcessId(source_, &pid) == source_thread_
        && pid == source_pid_ && GetAncestor(source_, GA_ROOT) == root_
        && GetWindowThreadProcessId(root_, &root_pid) && root_pid == source_pid_;
  }

  bool ClientBounds(RECT* bounds) const noexcept {
    if (!GetClientRect(source_, bounds) || bounds->right <= 0 || bounds->bottom <= 0) return false;
    SetLastError(ERROR_SUCCESS);
    return MapWindowPoints(source_, nullptr, reinterpret_cast<POINT*>(bounds), 2) || GetLastError() == ERROR_SUCCESS;
  }

  bool SetEditing(bool editing) noexcept {
    const auto style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
    const auto desired = (editing ? style & ~PASSIVE_STYLE : style | PASSIVE_STYLE);
    SetLastError(ERROR_SUCCESS);
    if (!SetWindowLongPtrW(window_, GWL_EXSTYLE, desired) && GetLastError() != ERROR_SUCCESS) return false;
    if (!SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE
                      | SWP_FRAMECHANGED)) return false;
    editing_ = editing;
    if (editing_) {
      // Windows can deny foreground activation until the source permits
      // the transfer. A click remains an alternative; return to passive
      // output after the existing short deadline.
      const auto now = GetTickCount64();
      click_deadline_ = now + 2000;
      next_activation_ = now + 200;
      if (GetForegroundWindow() == root_ && SourceCurrent()) {
        SetForegroundWindow(window_);
      }
    } else if (GetForegroundWindow() == window_ && SourceCurrent() && IsWindowVisible(root_) && !IsIconic(root_)) {
      SetForegroundWindow(root_);
    }
    return true;
  }

  void ReleaseShortcut() noexcept {
    if (shortcut_ == Shortcut::BOUND) {
      UnregisterHotKey(window_, EDIT_ID);
    }
    shortcut_ = Shortcut::IDLE;
    home_down_ = true;
    toggle_ = false;
  }

  bool Hide() noexcept {
    ReleaseShortcut();
    legacy_toggle_ = false;
    if (editing_ && !SetEditing(false)) return false;
    if (!Visible()) return true;
    return SetWindowPos(window_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE
                        | SWP_NOOWNERZORDER | SWP_HIDEWINDOW) != FALSE;
  }

  static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
      const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* display = reinterpret_cast<CarrierDisplay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (display) {
      switch (message) {
        case WM_NCHITTEST: return (display->editing_ ? HTCLIENT : HTTRANSPARENT);
        case WM_MOUSEACTIVATE: return (display->editing_ ? MA_ACTIVATE : MA_NOACTIVATE);
        case WM_ERASEBKGND: return 1;
        case WM_HOTKEY:
          if (display->shortcut_ == Shortcut::BOUND && wparam == EDIT_ID && HIWORD(lparam) == VK_HOME
              && (LOWORD(lparam) & ~MOD_NOREPEAT) == (MOD_CONTROL | MOD_SHIFT)) {
            const auto active = GetForegroundWindow();
            display->toggle_ = active == window || active == display->root_;
          }
          return 0;
        case WM_ACTIVATE:
          if (LOWORD(wparam) == WA_INACTIVE) {
            display->ReleaseShortcut();
          }
          break;
        case WM_CLOSE:
          display->closing_ = true;
          return 0;
        case WM_NCDESTROY:
          display->ReleaseShortcut();
          SetWindowLongPtrW(window, GWLP_USERDATA, 0);
          display->window_ = nullptr;
          break;
      }
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }
};

}  // namespace renodx::addons::dlss5::bridge
