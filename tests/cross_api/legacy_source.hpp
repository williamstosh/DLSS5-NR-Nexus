/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string_view>

#include "source_display.hpp"
#include "source_frame.hpp"

namespace nr::test::source {

struct LegacyOptions {
  const wchar_t* csv = nullptr;
  ModeSchedule modes;
  Size size{1280, 720};
  Size client{};
  Vsync sync = Vsync::DEFAULT;
  uint32_t seconds = 15;
  uint32_t frames = 0;
  uint32_t fps = 60;
  bool still = false;
  bool borderless = false;
  bool hidden = false;
};

// The API adapter owns display transitions and teardown. Keep its window
// alive through all releases, including when a driver call fails.
class LegacySource {
 public:
  HWND window = nullptr;
  WindowView initial_view{};
  DesktopMode desktop{};
  Size size;
  int64_t hz = 0;
  uint32_t frame = 0;
  bool quit = false;

  static bool LargeAddressAware() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
  }

  static int64_t Now() {
    LARGE_INTEGER tick{};
    Check(QueryPerformanceCounter(&tick), "QueryPerformanceCounter");
    return tick.QuadPart;
  }

  explicit LegacySource(const LegacyOptions& options)
      : size(options.size), options_(options), client_(options.client.width ? options.client : options.size) {
    if (options.csv) {
      FILE* file = nullptr;
      Check(_wfopen_s(&file, options.csv, L"wbx") == 0 && file, "cannot create a new CSV");
      csv_.reset(file);
      Check(std::fputs("frame,width,height,begin_qpc,present_qpc,return_qpc,status\n", file) >= 0, "write CSV header");
    }
    LARGE_INTEGER frequency{};
    Check(QueryPerformanceFrequency(&frequency), "QueryPerformanceFrequency");
    hz = frequency.QuadPart;
    if (options.fps) {
      timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
      Check(timer_ != nullptr, "CreateWaitableTimerExW");
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const WNDCLASSW registration{
        .style = CS_OWNDC,
        .lpfnWndProc = WindowProc,
        .hInstance = GetModuleHandleW(nullptr),
        .lpszClassName = L"NexusSourceFixture",
    };
    Check(RegisterClassW(&registration) != 0, "RegisterClassW");
    Check(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_, 0), "desktop work area");
    const auto dpi = GetDpiForSystem();
    const auto decorated = Outer(dpi);
    const LONG width = decorated.right - decorated.left;
    const LONG height = decorated.bottom - decorated.top;
    if (options.borderless || width < GetSystemMetricsForDpi(SM_CXMINTRACK, dpi)
        || height < GetSystemMetricsForDpi(SM_CYMINTRACK, dpi)
        || width > work_.right - work_.left || height > work_.bottom - work_.top) {
      style_ = WS_POPUP;
    }
    const bool popup = style_ == WS_POPUP;
    const LONG x = (popup ? 0L : work_.left + (work_.right - work_.left - width) / 2);
    const LONG y = (popup ? 0L : work_.top + (work_.bottom - work_.top - height) / 2);
    owner_.reset(CreateWindowExW(0, registration.lpszClassName, L"NR Nexus source fixture", style_, x, y,
                                 popup ? static_cast<int>(client_.width) : width,
                                 popup ? static_cast<int>(client_.height) : height,
                                 nullptr, nullptr, registration.hInstance, nullptr));
    window = owner_.get();
    Check(window != nullptr, "CreateWindowExW");
    if (!options.hidden) {
      ShowWindow(window, SW_SHOW);
      if (!IsWindowVisible(window)) {
        ShowWindow(window, SW_SHOW);
      }
    }
    RECT actual{};
    Check(GetClientRect(window, &actual) && static_cast<UINT>(actual.right) == client_.width
              && static_cast<UINT>(actual.bottom) == client_.height, "unexpected client size");
    if (options.modes.Enabled()) {
      initial_view = WindowView::Read(window);
      desktop = DesktopMode::Read(window);
      create_start_ = Now();
    }
  }

  template <typename Extra = void (*)()>
  void Started(std::wstring_view api, const char* runtime, Extra print = [] {}) {
    api_ = api;
    const auto& o = options_;
    const auto client = (o.modes.Enabled() ? WindowView::Read(window).Dimensions() : client_);
    std::printf("{\"event\":\"started\",\"api\":\"%ls\",\"runtime\":\"%s\",\"pid\":%lu,\"hwnd\":%llu,\"bits\":%zu,"
                "\"width\":%u,\"height\":%u,\"fps\":%u,\"seconds\":%u,\"frames\":%u,\"hidden\":%u,\"static\":%u,"
                "\"borderless\":%u,\"qpc_frequency\":%lld,\"client_width\":%u,\"client_height\":%u,\"vsync_requested\":\"%s\"",
                api.data(), runtime, GetCurrentProcessId(), static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)),
                sizeof(void*) * 8U, size.width, size.height, o.fps, o.frames ? 0U : o.seconds, o.frames,
                static_cast<unsigned>(o.hidden), static_cast<unsigned>(o.still), static_cast<unsigned>(style_ == WS_POPUP),
                hz, client.width, client.height, o.sync == Vsync::DEFAULT ? "default" : (o.sync == Vsync::ON ? "on" : "off"));
    if (o.modes.Enabled()) {
      std::printf(",\"mode_probe\":true,\"exclusive_startup\":%u,\"windowed_width\":%u,\"windowed_height\":%u",
                  static_cast<unsigned>(o.modes.startup), o.size.width, o.size.height);
    }
    print();
    std::puts("}");
    std::fflush(stdout);
    Mode("before_create", o.modes.startup, -1);
  }

  template <typename Extra = void (*)()>
  void Mode(std::string_view stage, bool requested, int actual, Extra print = [] {},
            int64_t before = 0, int64_t after = 0, HRESULT hr = E_PENDING, bool has_chain = true) {
    if (!options_.modes.Enabled()) return;
    const bool baseline = stage == "before_create";
    const bool released = stage == "released";
    if (released) {
      // Deferred window restoration is delivered on this thread after
      // the API has released its resources. Never force a specific mode.
      Pump(Now() + hz / 4);
    }
    const auto stamp = (baseline ? create_start_ : Now());
    const auto current = (baseline ? desktop : DesktopMode::Read(window));
    const auto view = (baseline ? initial_view : WindowView::Read(window));
    const auto buffers = (baseline ? options_.size : size);
    std::printf("{\"event\":\"display_mode\",\"stage\":\"%s\",\"frame\":%u,\"hwnd\":%llu,\"qpc\":%lld,"
                "\"requested_exclusive\":%u,\"width\":%u,\"height\":%u,\"desktop_matches_initial\":%u,"
                "\"window_matches_initial\":%u,\"has_chain\":%u",
                stage.data(), frame, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)), stamp,
                static_cast<unsigned>(requested), buffers.width, buffers.height,
                static_cast<unsigned>(current.Same(desktop)), static_cast<unsigned>(view.Same(initial_view)),
                static_cast<unsigned>(has_chain && !baseline && !released));
    if (before) {
      std::printf(",\"call_qpc\":%lld,\"return_qpc\":%lld", before, after);
      if (hr != E_PENDING) {
        std::printf(",\"hr\":%ld", hr);
      }
    }
    if (actual >= 0) {
      std::printf(",\"actual_exclusive\":%d", actual);
    }
    view.Print(current, buffers);
    print();
    std::puts("}");
    std::fflush(stdout);
    requested_ = requested;
    if (stage == "created" || stage == "enter" || stage == "leave" || stage == "reposition") {
      pending_ = true;
    }
  }

  void Reposition() {
    const auto rect = Outer(GetDpiForWindow(window));
    const auto width = rect.right - rect.left;
    const auto height = rect.bottom - rect.top;
    const auto x = work_.left + std::max(0L, work_.right - work_.left - width) / 4;
    const auto y = work_.top + std::max(0L, work_.bottom - work_.top - height) / 4;
    const auto before = Now();
    Check(SetWindowPos(window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE), "reposition");
    Mode("reposition", requested_, -1, [] {}, before, Now());
  }

  void Pump(int64_t until = 0) {
    MSG message{};
    while ((!until || Now() < until) && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message == WM_QUIT) {
        quit = true;
        break;
      }
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }

  bool Next() {
    if (!start_) {
      start_ = deadline_ = Now();
    }
    if (options_.frames && frame >= options_.frames) return false;
    Pump();
    if (quit) return false;
    if (options_.fps) {
      const int64_t remaining = deadline_ - Now();
      if (remaining > 0) {
        LARGE_INTEGER delay{.QuadPart = -std::max<int64_t>(1, remaining * 10000000 / hz)};
        Check(SetWaitableTimer(timer_.get(), &delay, 0, nullptr, nullptr, FALSE), "SetWaitableTimer");
        Check(WaitForSingleObject(timer_.get(), 2000) == WAIT_OBJECT_0, "frame pacing timeout");
      }
    }
    begin_ = Now();
    if (!options_.frames && begin_ - start_ >= options_.seconds * hz) return false;
    Check(!options_.modes.Exclusive() || begin_ - start_ < 120 * hz, "exclusive trial exceeded two minutes");
    return true;
  }

  void BeforePresent() { presenting_ = Now(); }

  // Glide's swap has no result value. Preserve an empty status for those
  // calls instead of attributing a successful HRESULT to the driver.
  void AfterPresent(std::optional<HRESULT> result = std::nullopt) {
    const int64_t done = Now();
    if (csv_) {
      Check(std::fprintf(csv_.get(), "%u,%u,%u,%lld,%lld,%lld,", frame, size.width, size.height,
                         begin_, presenting_, done) > 0, "write CSV");
      if (result) {
        Check(std::fprintf(csv_.get(), "%ld", *result) > 0, "write CSV status");
      }
      Check(std::fputc('\n', csv_.get()) != EOF, "write CSV line");
    }
    if (result) {
      CheckHr(*result, "Present");
    }
    if (pending_) {
      Mode("presented", requested_, -1, [] {}, presenting_, done, result.value_or(E_PENDING));
      pending_ = false;
      settle_at_ = done + hz;
    } else if (settle_at_ && done >= settle_at_) {
      Mode("settled", requested_, -1, [] {}, presenting_, done, result.value_or(E_PENDING));
      settle_at_ = 0;
    }
    if (!frame) {
      first_ = done;
    }
    last_ = done;
    present_sum_ += done - presenting_;
    ++frame;
    if (options_.fps) {
      deadline_ = std::max(deadline_ + hz / options_.fps, done);
    }
  }

  template <typename Extra = void (*)()>
  void Finished(Extra print = [] {}) {
    if (csv_) {
      Check(std::fflush(csv_.get()) == 0, "flush CSV");
    }
    Check(frame > 0, "no frames");
    const auto& modes = options_.modes;
    for (auto at : {modes.enter, modes.leave, modes.reposition}) {
      Check(quit || at == UINT32_MAX || frame > at, "scheduled event was not reached");
    }
    const auto client = (modes.Enabled() ? WindowView::Read(window).Dimensions() : client_);
    std::printf("{\"event\":\"finished\",\"api\":\"%ls\",\"frames\":%u,\"width\":%u,\"height\":%u,"
                "\"client_width\":%u,\"client_height\":%u,\"quit\":%u,\"elapsed_s\":%.6f,\"mean_present_call_ms\":%.5f",
                api_.data(), frame, size.width, size.height, client.width, client.height, static_cast<unsigned>(quit),
                static_cast<double>(last_ - start_) / hz, 1000.0 * present_sum_ / hz / frame);
    if (last_ > first_) {
      std::printf(",\"source_fps\":%.3f", static_cast<double>(hz) * (frame - 1U) / (last_ - first_));
    } else {
      std::printf(",\"source_fps\":null");
    }
    print();
    std::puts("}");
    std::fflush(stdout);
  }

 private:
  static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_CLOSE) {
      PostQuitMessage(0);
      return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }

  RECT Outer(UINT dpi) const {
    RECT rect{0, 0, static_cast<LONG>(client_.width), static_cast<LONG>(client_.height)};
    Check(AdjustWindowRectExForDpi(&rect, style_, FALSE, 0, dpi), "AdjustWindowRectExForDpi");
    return rect;
  }

  LegacyOptions options_;
  Size client_;
  std::wstring_view api_;
  DWORD style_ = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  RECT work_{};
  std::unique_ptr<FILE, decltype(&std::fclose)> csv_{nullptr, &std::fclose};
  std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, &CloseHandle};
  std::unique_ptr<HWND__, decltype(&DestroyWindow)> owner_{nullptr, &DestroyWindow};
  bool requested_ = false;
  bool pending_ = false;
  int64_t create_start_ = 0, settle_at_ = 0;
  int64_t start_ = 0, deadline_ = 0, begin_ = 0, presenting_ = 0;
  int64_t first_ = 0, last_ = 0, present_sum_ = 0;
};

}  // namespace nr::test::source
