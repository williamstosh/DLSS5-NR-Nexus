/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <bit>
#include <cstdio>
#include <memory>
#include <string>
#include <type_traits>

#include "../../bridge/wgl_fullscreen.hpp"
#include "../../bridge/wgl_host/client.hpp"
#include "source_display.hpp"
#include "source_signal.hpp"

namespace nr::test::source {

class GlDisplayProbe {
  using Policy = renodx::addons::dlss5::bridge::WglFullscreen;

  struct Snapshot {
    DesktopMode desktop;
    DEVMODEW current{};
    unsigned display = 0;

    static Snapshot Read(HWND window) {
      Snapshot state{DesktopMode::Read(window)};
      MONITORINFOEXW info{};
      info.cbSize = sizeof(info);
      Check(GetMonitorInfoW(state.desktop.monitor, &info) && (info.dwFlags & MONITORINFOF_PRIMARY),
            "non-Ex WGL probe requires the primary display");
      Check(swscanf_s(info.szDevice, L"\\\\.\\DISPLAY%u", &state.display) == 1 && state.display, "WGL primary name");
      auto& mode = state.current;
      DEVMODEW normal{};
      mode.dmSize = normal.dmSize = sizeof(mode);
      Check(EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)
                && EnumDisplaySettingsW(info.szDevice, ENUM_REGISTRY_SETTINGS, &normal)
                && Policy::SameMode(mode, normal) && mode.dmPelsWidth == state.desktop.Dimensions().width
                && mode.dmPelsHeight == state.desktop.Dimensions().height && mode.dmBitsPerPel && mode.dmDisplayFrequency > 1,
            "WGL probe cannot verify a stable default desktop");
      return state;
    }

    bool Same(const Snapshot& after) const {
      return display == after.display && desktop.Same(after.desktop) && Policy::SameMode(current, after.current);
    }
  };

  static HMODULE Sibling(const wchar_t* name) {
    wchar_t path[MAX_PATH]{};
    const auto size = GetModuleFileNameW(nullptr, path, MAX_PATH);
    Check(size && size < MAX_PATH, "WGL fixture path");
    std::wstring directory(path, size);
    const auto tail = directory.find_last_of(L'\\');
    Check(tail != std::wstring::npos, "WGL fixture directory");
    directory.resize(tail + 1);
    return GetModuleHandleW((directory + name).c_str());
  }

  static bool Forced() {
    using Read = bool (*)(void*, void*, const char*, const char*, char*, size_t*);
    const auto host = Sibling(L"opengl32.dll");
    if (!host) return false;
    const auto read = std::bit_cast<Read>(GetProcAddress(host, "ReShadeGetConfigValue"));
    char value[8]{};
    size_t bytes = sizeof(value);
    return read && read(nullptr, nullptr, Policy::SECTION, Policy::KEY, value, &bytes)
        && bytes == 2 && value[0] == '1' && !value[1];
  }

  template <typename Mode>
  static Mode Request(const DEVMODEW& current) {
    Mode request{};
    request.dmSize = sizeof(request);
    request.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL | DM_DISPLAYFLAGS;
    request.dmPelsWidth = current.dmPelsWidth;
    request.dmPelsHeight = current.dmPelsHeight;
    request.dmBitsPerPel = current.dmBitsPerPel;
    request.dmDisplayFrequency = current.dmDisplayFrequency;
    request.dmDisplayFlags = current.dmDisplayFlags;
    return request;
  }

  void Record(const char* stage, const Snapshot& state, uint32_t changes, DWORD flags = 0,
              LONG result = 0, int64_t before = 0, int64_t after = 0) const {
    const auto& mode = state.current;
    const auto rate = state.desktop.refresh;
    const bool unchanged = baseline_.Same(state) && changes == changes_;
    std::printf("{\"event\":\"wgl_cds\",\"stage\":\"%s\",\"abi\":\"%c\",\"hwnd\":%llu,\"thread\":%lu,"
                "\"display\":%u,\"width\":%lu,\"height\":%lu,\"bpp\":%lu,\"hz\":%lu,\"refresh\":[%u,%u],"
                "\"display_changes\":%u,\"unchanged\":%u,\"qpc\":%lld",
                stage, abi_, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window_)), GetCurrentThreadId(),
                state.display, mode.dmPelsWidth, mode.dmPelsHeight, mode.dmBitsPerPel, mode.dmDisplayFrequency,
                rate.Numerator, rate.Denominator, changes, unsigned(unchanged), Qpc());
    if (before) {
      std::printf(",\"call_qpc\":%lld,\"return_qpc\":%lld,\"flags\":%lu,\"result\":%ld", before, after, flags, result);
    }
    std::puts("}");
    std::fflush(stdout);
    Check(unchanged && result == DISP_CHANGE_SUCCESSFUL, "WGL display call failed or desktop changed");
  }

  template <typename Mode>
  static auto Companion(LONG(WINAPI* imported)(Mode*, DWORD)) {
    HMODULE module = nullptr;
    Check(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(imported), &module),
          "WGL display import owner");
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> lease(module, &FreeLibrary);
    if (module != Sibling(renodx::addons::dlss5::bridge::wgl_host::FILENAME)
        || !GetProcAddress(module, "NexusWglControlV1") || !GetProcAddress(module, "NexusWglDelegateV1")) lease.reset();
    return lease;
  }

  template <typename Mode>
  void Run(LONG(WINAPI* imported)(Mode*, DWORD), const uint32_t& changes) {
    // Hold and call the exact imported address verified here. A missing or
    // foreign hook must never fall through to a native fullscreen request.
    const auto lease = Companion(imported);
    Check(lease != nullptr, "WGL display import not routed to the expected companion");
    baseline_ = Snapshot::Read(window_);
    Record("baseline", baseline_, changes);
    const auto invoke = [&](const char* stage, DWORD flags) {
      Check(Forced() && baseline_.Same(Snapshot::Read(window_)) && changes == changes_ && GetForegroundWindow() == window_
                && GetWindowThreadProcessId(window_, nullptr) == GetCurrentThreadId(), "WGL display probe lost ownership");
      auto request = Request<Mode>(baseline_.current);
      Check(Policy::Supported(request, baseline_.current), "WGL probe descriptor rejected");
      const auto before = Qpc();
      const auto result = imported(&request, flags);
      const auto after = Qpc();
      Record(stage, Snapshot::Read(window_), changes, flags, result, before, after);
    };
    invoke("test", CDS_TEST);
    invoke("enter", CDS_FULLSCREEN);
    // Restore with a non-null copy of the same current mode. Never ask
    // USER32 for the global reset implicit in a null descriptor.
    invoke("leave", 0);
  }

 public:
  void Start(HWND window, char abi, const uint32_t& changes) {
    window_ = window;
    abi_ = abi;
    changes_ = changes;
    if (abi == 'A') Run(&ChangeDisplaySettingsA, changes);
    else Run(&ChangeDisplaySettingsW, changes);
  }

  void Finish(uint32_t changes) const {
    Record("final", Snapshot::Read(window_), changes);
  }

  static void CheckDescriptors() {
    Check(!Companion(&ChangeDisplaySettingsA) && !Companion(&ChangeDisplaySettingsW), "WGL test accepted unhooked imports");
    DEVMODEW desktop{};
    desktop.dmPelsWidth = 3840;
    desktop.dmPelsHeight = 2160;
    desktop.dmDisplayFrequency = 120;
    desktop.dmBitsPerPel = 32;
    desktop.dmDisplayFlags = DM_INTERLACED;
    const auto verify = [&](const auto& request) {
      Check(Policy::Supported(request, desktop) && request.dmPelsWidth == desktop.dmPelsWidth
                && request.dmPelsHeight == desktop.dmPelsHeight && request.dmDisplayFrequency == desktop.dmDisplayFrequency
                && request.dmBitsPerPel == desktop.dmBitsPerPel && request.dmDisplayFlags == desktop.dmDisplayFlags
                && !(request.dmFields & (DM_POSITION | DM_DISPLAYORIENTATION | DM_DISPLAYFIXEDOUTPUT)),
            "WGL current-mode descriptor");
    };
    verify(Request<DEVMODEA>(desktop));
    verify(Request<DEVMODEW>(desktop));
    std::puts("CPU: WGL A/W current-mode descriptors and refusal of unhooked imports passed");
  }

 private:
  Snapshot baseline_{};
  HWND window_ = nullptr;
  char abi_ = 0;
  uint32_t changes_ = 0;
};

}  // namespace nr::test::source
