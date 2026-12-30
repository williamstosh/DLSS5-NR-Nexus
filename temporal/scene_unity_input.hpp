/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <type_traits>

#include "../brand.h"
#include "../bridge/wgl_host/imports.hpp"
#include "scene_engine_runtime.hpp"

namespace renodx::addons::dlss5::scene_feed::engine::internal {

// Unity normally stretches an internal render target and maps the mouse
// itself. Older players instead resize their logical DXGI buffers while the
// independent output keeps the real HWND at display size.
struct UnityClient {
  std::shared_mutex mutex;
  HWND window = nullptr;
  SourceSize::Size logical, original;
  bridge::wgl_host::Imports imports;
};
inline UnityClient unity_client;

inline auto OriginalScreenToClient() noexcept {
  static const auto original = std::bit_cast<decltype(&ScreenToClient)>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "ScreenToClient"));
  return original;
}

// Unity writes the rounded render size to its Screenmanager preferences
// before presenting the first resized frame. Persist the player's display
// size instead. Leave every other preference and the Win32 result alone.
template <class Char>
inline auto OriginalUnityWrite() noexcept {
  constexpr bool wide = std::is_same_v<Char, wchar_t>;
  using Write = std::conditional_t<wide, decltype(&RegSetValueExW), decltype(&RegSetValueExA)>;
  static const auto original = std::bit_cast<Write>(
      GetProcAddress(GetModuleHandleW(L"advapi32.dll"), wide ? "RegSetValueExW" : "RegSetValueExA"));
  return original;
}

template <class Char>
inline DWORD UnityDisplaySetting(const Char* name, DWORD value) noexcept {
  // These are the engine's PlayerPrefs names, shared across games.
  const std::basic_string_view<Char> setting(name);
  const bool width = std::ranges::equal(setting, std::string_view("Screenmanager Resolution Width_h182942802"));
  if (!width && !std::ranges::equal(setting, std::string_view("Screenmanager Resolution Height_h2627697771"))) return value;
  std::shared_lock lock(unity_client.mutex);
  const auto member = width ? &SourceSize::Size::width : &SourceSize::Size::height;
  const auto display = unity_client.original.*member;
  return display && value == unity_client.logical.*member ? display : value;
}

template <class Char>
inline LSTATUS WINAPI UnityWriteSetting(HKEY key, const Char* name, DWORD reserved, DWORD type, const BYTE* data, DWORD bytes) {
  DWORD value;
  if (type == REG_DWORD && bytes == sizeof(value) && data && name) {
    std::memcpy(&value, data, sizeof(value));
    if (const auto display = UnityDisplaySetting(name, value); display != value) {
      value = display;
      data = reinterpret_cast<const BYTE*>(&value);
    }
  }
  return OriginalUnityWrite<Char>()(key, name, reserved, type, data, bytes);
}

// Both cursor polling and mouse messages enter Unity in screen coordinates.
// Leave the message's ClientToScreen leg, raw deltas and host imports alone.
inline BOOL WINAPI UnityScreenToClient(HWND window, POINT* point) {
  const BOOL result = OriginalScreenToClient()(window, point);
  if (!result) return result;
  const auto error = GetLastError();
  SourceSize::Size logical;
  {
    std::shared_lock lock(unity_client.mutex);
    if (window == unity_client.window) logical = unity_client.logical;
  }
  RECT client{};
  if (logical.width && GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
    const auto map = [](LONG coordinate, uint32_t extent, LONG physical) {
      // Floor rather than round. Points just outside the client must stay
      // outside and the last visible pixel must remain inside.
      const auto scaled = static_cast<int64_t>(coordinate) * extent;
      return static_cast<LONG>(scaled / physical - (scaled % physical < 0));
    };
    point->x = map(point->x, logical.width, client.right);
    point->y = map(point->y, logical.height, client.bottom);
  }
  SetLastError(error);
  return result;
}

inline void FollowUnityClient(const ScreenFrame& frame, const SourceSize& source) noexcept {
  // Keep the applied extent during a pending quality change. A requested
  // size, a scaled camera or a user resize alone cannot establish this map.
  const bool scaled = frame.native_frontend && frame.GameScale() && source.applied.Matches(frame);
  const HWND window = (scaled ? frame.window : nullptr);
  // Control serializes publishers. Input threads only read this mapping.
  if (window == unity_client.window && (!window || unity_client.logical.Matches(frame))) return;
  std::unique_lock lock(unity_client.mutex);
  if (window != unity_client.window) {
    unity_client.imports.Detach();
    unity_client.window = window;
    if (window) {
      auto player = GetModuleHandleW(L"UnityPlayer.dll");
      if (!player) {
        player = GetModuleHandleW(nullptr);
      }
      if (!unity_client.imports.Attach(player, "USER32.dll", "ScreenToClient", OriginalScreenToClient(), &UnityScreenToClient)) {
        OutputDebugStringA(NR_NEXUS_ADDON_NAME ": Unity player has no available ScreenToClient import. Leaving input unchanged.\n");
      }
      unity_client.imports.Attach(player, "ADVAPI32.dll", "RegSetValueExW", OriginalUnityWrite<wchar_t>(), &UnityWriteSetting<wchar_t>);
      unity_client.imports.Attach(player, "ADVAPI32.dll", "RegSetValueExA", OriginalUnityWrite<char>(), &UnityWriteSetting<char>);
    }
  }
  unity_client.logical = (window ? source.applied : SourceSize::Size{});
  unity_client.original = (window ? source.original : SourceSize::Size{});
}

}  // namespace renodx::addons::dlss5::scene_feed::engine::internal
