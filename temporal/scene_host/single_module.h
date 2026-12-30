/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

// The upstream compositor and layer detector need only the serializer
// exported by the D3D12 runtime already serving their device.
namespace single_module {
inline HMODULE LoadSystemModule(const wchar_t* name) noexcept {
  return GetModuleHandleW(name);
}

inline void Log(const wchar_t* message) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  OutputDebugStringW(message);
  OutputDebugStringW(L"\n");
#else
  (void)message;
#endif
}
}  // namespace single_module
