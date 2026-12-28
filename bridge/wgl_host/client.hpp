/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <initializer_list>
#include <iterator>

namespace renodx::addons::dlss5::bridge::wgl_host {

// Process-local ABI. The component never owns a frontend object or calls back
// into a module that can disappear with ReShade's temporary GL context.
using Delegate = BOOL(WINAPI*)(const void*, HDC);
using Control = BOOL(WINAPI*)(HMODULE, HMODULE, DWORD);
inline constexpr DWORD ENABLED = 1;
inline constexpr DWORD FORCED = 2;
inline constexpr DWORD UNBIND = 4;
inline constexpr DWORD AUTO = 8;
#ifdef _WIN64
inline constexpr wchar_t FILENAME[] = L"nexus-wgl64.dll";
#else
inline constexpr wchar_t FILENAME[] = L"nexus-wgl32.dll";
#endif

class Client {
  static inline HMODULE owner_ = nullptr;
  static inline HMODULE addon_ = nullptr;
  static inline HMODULE host_ = nullptr;
  static inline Control control_ = nullptr;
  static inline Delegate delegate_ = nullptr;
  static inline DWORD enabled_ = 0;
  using Read = BOOL(WINAPI*)(HWND);
  static inline Read read_ = nullptr;

  static DWORD Flags(uint32_t mode, Read reader) noexcept {
    return mode == 1 ? FORCED : mode == 2 && reader ? AUTO : 0;
  }

 public:
  // Only opt into a companion already loaded for this host. ReShade resolves
  // ProxyLibrary relative to its base, LoadFromDllMain relative to AddonPath.
  static Delegate Bind(HMODULE addon, HMODULE host, bool enabled, uint32_t mode) noexcept {
    if (auto builtin = GetProcAddress(host, "ReShadeNexusDelegateWglSwap")) return std::bit_cast<Delegate>(builtin);
    if (!addon || !host || owner_ || !GetModuleHandleW(FILENAME)) return nullptr;
    for (const auto sibling : {host, addon}) {
      wchar_t path[MAX_PATH]{};
      const auto length = GetModuleFileNameW(sibling, path, MAX_PATH);
      if (!length || length >= MAX_PATH) continue;
      auto* tail = std::wcsrchr(path, L'\\');
      if (!tail || tail + 1 - path > static_cast<ptrdiff_t>(MAX_PATH - std::size(FILENAME))) continue;
      std::wmemcpy(tail + 1, FILENAME, std::size(FILENAME));
      HMODULE component = nullptr;
      if (!GetModuleHandleExW(0, path, &component)) continue;
      const auto control = std::bit_cast<Control>(GetProcAddress(component, "NexusWglControlV1"));
      const auto delegate = std::bit_cast<Delegate>(GetProcAddress(component, "NexusWglDelegateV1"));
      const auto reader = std::bit_cast<Read>(GetProcAddress(component, "NexusWglExclusiveV1"));
      const DWORD flags = (enabled ? ENABLED : 0) | Flags(mode, reader);
      if (control && delegate && control(addon, host, flags)) {
        owner_ = component;
        addon_ = addon;
        host_ = host;
        read_ = reader;
        control_ = control;
        delegate_ = delegate;
        enabled_ = flags & ENABLED;
        return delegate;
      }
      FreeLibrary(component);
    }
    return nullptr;
  }

  static bool Independent(Delegate delegate) noexcept { return delegate && delegate_ == delegate; }

  static Read Reader() noexcept { return read_; }

  static void Policy(uint32_t mode) noexcept {
    if (control_) control_(addon_, host_, enabled_ | Flags(mode, read_));
  }

  static void Unbind() noexcept {
    if (!owner_) return;
    control_(addon_, host_, UNBIND);
    control_ = nullptr;
    read_ = nullptr;
    delegate_ = nullptr;
    addon_ = host_ = nullptr;
    FreeLibrary(owner_);
    owner_ = nullptr;
  }
};

}  // namespace renodx::addons::dlss5::bridge::wgl_host
