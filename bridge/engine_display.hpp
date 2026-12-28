/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cwchar>

#include "host_shutdown.hpp"
#include "official_dx9/embedded.hpp"
#include "wgl_fullscreen.hpp"
#include "wgl_host/imports.hpp"

namespace renodx::addons::dlss5::bridge::engine_display {

// Some engines switch the desktop between Direct3DCreate9 and CreateDevice,
// before ordinary add-on initialization. Only observe a matched engine and
// renderer pair. The display ledger must survive temporary device teardown.
inline WglFullscreen ledger;
inline HMODULE owner = nullptr;
inline bool direct = false;
inline bool desktop = false;
inline bool normalized = false;
inline void (*read_policy)() noexcept = nullptr;

inline bool Siblings(HMODULE first, HMODULE second) noexcept {
  if (!first || !second) return false;
  WCHAR a[MAX_PATH]{}, b[MAX_PATH]{};
  const auto na = GetModuleFileNameW(first, a, MAX_PATH);
  const auto nb = GetModuleFileNameW(second, b, MAX_PATH);
  if (!na || !nb || na >= MAX_PATH || nb >= MAX_PATH) return false;
  const auto* end = std::wcsrchr(a, L'\\');
  const auto* other = std::wcsrchr(b, L'\\');
  return end && other && end - a == other - b && !_wcsnicmp(a, b, end - a);
}

inline LONG WINAPI Change(DEVMODEA* mode, DWORD flags) {
  DWORD error = GetLastError();
  HMODULE caller = nullptr;
  if (HostTerminating() || (flags & CDS_TEST)
      || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             static_cast<LPCWSTR>(_ReturnAddress()), &caller) || caller != owner) {
    SetLastError(error);
    return ChangeDisplaySettingsA(mode, flags);
  }
  read_policy();
  const auto invoke = [&](DEVMODEA* request, DWORD options) {
    SetLastError(error);
    const auto status = ChangeDisplaySettingsA(request, options);
    error = GetLastError();
    return status;
  };
  wgl::Win32 io{.tag = "NR-ENGINE-FSE/1"};
  const auto result = ledger.Change({owner}, nullptr, mode, flags, nullptr, nullptr, io, invoke);
  SetLastError(error);
  return result;
}

// Called by the early companion while the loader owns the module list. Do
// not read settings, log or create a graphics object until a source call.
inline bool Attach(wgl_host::Imports& imports, HMODULE device, bool native, void (*policy)() noexcept) noexcept {
  const auto engine = GetModuleHandleW(L"engine.dll");
  const auto renderer = GetModuleHandleW(native ? L"shaderapidx9.dll" : L"shaderapivk.dll");
  if (!policy || !device || !Siblings(engine, renderer) || !GetProcAddress(engine, "CreateInterface")
      || !GetProcAddress(renderer, "CreateInterface")
      || (!native && (!Siblings(renderer, device) || !wgl::DxvkModule(device)))
      || !wgl_host::Imports::Binds(renderer, native ? "d3d9.dll" : "dxvk_d3d9.dll", "Direct3DCreate9", device))
    return false;
  owner = engine;
  direct = native;
  read_policy = policy;
  desktop = imports.Attach(engine, "USER32.dll", "ChangeDisplaySettingsA", &ChangeDisplaySettingsA, &Change);
  normalized = !native && embedded_dx9::Attach(imports, device,
      []() noexcept {
        read_policy();
        return ledger.Forced() && (!wgl::automatic.load() || ledger.Owned());
      },
      [](DWORD, DWORD result) noexcept {
        static std::atomic_bool reported{false};
        if (result == 1 && !reported.exchange(true))
          wgl::reshade::log::message(wgl::reshade::log::level::info, "NR-ENGINE-FSE/1 DXVK_FORCE_WINDOWED=1");
      });
  return desktop || normalized;
}

}  // namespace renodx::addons::dlss5::bridge::engine_display
