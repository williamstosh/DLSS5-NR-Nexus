/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

namespace {
bool simulate_module_error = false;

HHOOK RegisterFixtureHook(int kind, HOOKPROC callback, HINSTANCE module, DWORD thread) {
  if (simulate_module_error && module) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return nullptr;
  }
  return SetWindowsHookExW(kind, callback, module, thread);
}
}  // namespace

#define SetWindowsHookExW RegisterFixtureHook
#include "../../bridge/identity.hpp"
#undef SetWindowsHookExW

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
bridge::SourceInput observer;
HHOOK local = nullptr;

LRESULT CALLBACK QueueObserver(int code, WPARAM action, LPARAM data) {
  return CallNextHookEx(nullptr, code, action, data);
}
}  // namespace

extern "C" __declspec(dllexport) bool ObserveFixture(HWND window, bool queue_only) {
  if (queue_only) {
    if (local) return false;
    simulate_module_error = true;
    local = bridge::RegisterInputObserver(QueueObserver, GetCurrentThreadId());
    simulate_module_error = false;
    return local != nullptr;
  }
  if (local) return UnhookWindowsHookEx(std::exchange(local, nullptr)) != FALSE;
  if (window) return observer.Attach(window);
  observer.Detach();
  return true;
}
