/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <atomic>
#include <bit>

#include "../host_shutdown.hpp"
#include "../wgl_host/imports.hpp"

namespace renodx::addons::dlss5::bridge::embedded_dx9 {

using Forced = bool (*)() noexcept;
using Report = void (*)(DWORD capacity, DWORD result) noexcept;

namespace detail {
inline std::atomic<Forced> policy{nullptr};
inline std::atomic<Report> receipt{nullptr};
inline thread_local bool reading = false;

// DXVK Native 37690dde consults this option in NormalizePresentParameters
// for creation and Reset. Give only this renderer the requested answer.
// Do not change the process environment or any D3D9 in/out descriptors.
inline DWORD WINAPI Read(LPCWSTR name, LPWSTR buffer, DWORD capacity) {
  const auto error = GetLastError();
  const auto forced = policy.load();
  if (forced && !reading && !HostTerminating() && name &&
      CompareStringOrdinal(name, -1, L"DXVK_FORCE_WINDOWED", -1, TRUE) == CSTR_EQUAL) {
    reading = true;
    if (forced()) {
      const DWORD result = buffer && capacity >= 2 ? 1 : 2;
      if (result == 1) {
        buffer[0] = L'1';
        buffer[1] = L'\0';
      }
      if (const auto report = receipt.load()) report(capacity, result);
      reading = false;
      SetLastError(error);
      return result;
    }
    reading = false;
  }
  SetLastError(error);
  return GetEnvironmentVariableW(name, buffer, capacity);
}
}  // namespace detail

// The caller verifies the paired renderer/importing engine before attaching.
// Keep the resolved import under its normal Imports::Detach lifetime.
inline bool Attach(wgl_host::Imports& imports, HMODULE renderer, Forced forced, Report report = nullptr) noexcept {
  if (!forced || !renderer || renderer != GetModuleHandleW(L"dxvk_d3d9.dll") ||
      !GetProcAddress(renderer, "Direct3DCreate9")) return false;
  const auto original = std::bit_cast<decltype(&GetEnvironmentVariableW)>(
      GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetEnvironmentVariableW"));
  if (!imports.Attach(renderer, "KERNEL32.dll", "GetEnvironmentVariableW", original, &detail::Read)) return false;
  detail::receipt.store(report);
  detail::policy.store(forced);
  return true;
}

}  // namespace renodx::addons::dlss5::bridge::embedded_dx9
