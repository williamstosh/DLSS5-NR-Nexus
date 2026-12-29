/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <bit>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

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
  SourceSize::Size logical;
  bridge::wgl_host::Imports imports;
};
inline UnityClient unity_client;

inline auto OriginalScreenToClient() noexcept {
  static const auto original = std::bit_cast<decltype(&ScreenToClient)>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "ScreenToClient"));
  return original;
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
    }
  }
  unity_client.logical = (window ? source.applied : SourceSize::Size{});
}

}  // namespace renodx::addons::dlss5::scene_feed::engine::internal
