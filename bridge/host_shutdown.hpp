/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <bit>

namespace renodx::addons::dlss5::bridge {
// Resolve at load time. An add-on can receive AddonUninit inside another
// DLL's process detach, before its own DLL_PROCESS_DETACH notification.
inline const auto process_shutdown_in_progress = std::bit_cast<BOOLEAN(NTAPI*)()>(
    GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress"));

inline bool HostTerminating() noexcept {
  return process_shutdown_in_progress && process_shutdown_in_progress();
}
}  // namespace renodx::addons::dlss5::bridge
