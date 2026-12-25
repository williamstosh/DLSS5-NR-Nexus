/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <type_traits>

namespace renodx::addons::dlss5::temporal::vulkan {

// Snapshot the exact logical owners before Win32 can dispatch callbacks or
// reuse an HWND. Only actual successful destruction retires their presenters.
// A failed snapshot never changes the application's native DestroyWindow.
template <typename Snapshot, typename Retire>
BOOL DestroyOwnedWindow(decltype(&::DestroyWindow) destroy, HWND window, bool owned,
                        Snapshot snapshot, Retire retire) noexcept {
  const DWORD incoming_error = GetLastError();
  std::invoke_result_t<Snapshot> owners;
  if (owned) {
    try {
      owners = snapshot();
    } catch (...) {
      // The normal explicit Vulkan destruction path is still available.
    }
  }
  SetLastError(incoming_error);
  const BOOL destroyed = destroy(window);
  const DWORD native_error = GetLastError();
  if (destroyed && !owners.empty()) {
    try {
      retire(owners);
    } catch (...) {
      // Never replace the success or failure from the native window API.
    }
  }
  SetLastError(native_error);
  return destroyed;
}

}  // namespace renodx::addons::dlss5::temporal::vulkan
