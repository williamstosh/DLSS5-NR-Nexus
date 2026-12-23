/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace renodx::addons::dlss5::ui::overlay_modifiers {

// ReShade 6.9 forwards WM_KEYDOWN's generic VK but not its side-identifying scan code.
// Observe only modifier bits on this overlay's own window thread. Never consume or modify a message.
inline constexpr std::uint32_t SideBit(std::uint32_t vk) {
  return vk >= VK_LSHIFT && vk <= VK_RMENU ? 1u << (vk - VK_LSHIFT)
      : vk == VK_LWIN ? 1u << 6 : vk == VK_RWIN ? 1u << 7 : 0u;
}
inline std::atomic<HWND> window{nullptr};
inline std::atomic_uint32_t sides{0};
inline std::mutex subscription_mutex;
inline HHOOK subscription = nullptr;

inline LRESULT CALLBACK Observe(int code, WPARAM flags, LPARAM data) {
  if (code == HC_ACTION && flags == PM_REMOVE) {
    const auto& msg = *reinterpret_cast<const MSG*>(data);
    const HWND target = window.load();
    if (target != nullptr && msg.hwnd == target) {
      const bool down = msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN;
      if (down || msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP) {
        auto vk = static_cast<std::uint32_t>(msg.wParam);
        if (vk == VK_SHIFT) {
          vk = MapVirtualKeyW((msg.lParam >> 16) & 0xff, MAPVK_VSC_TO_VK_EX);
        } else if (vk == VK_CONTROL || vk == VK_MENU) {
          const bool right = (msg.lParam & (1u << 24)) != 0;
          vk = vk == VK_CONTROL ? (right ? VK_RCONTROL : VK_LCONTROL) : (right ? VK_RMENU : VK_LMENU);
        }
        if (const auto bit = SideBit(vk); bit != 0) {
          if (down) sides.fetch_or(bit);
          else sides.fetch_and(~bit);
        }
      } else if (msg.message == WM_KILLFOCUS || (msg.message == WM_ACTIVATEAPP && !msg.wParam)) {
        sides = 0;
      }
    }
  }
  return CallNextHookEx(nullptr, code, flags, data);
}

inline void Track(HWND target) {
  if (window.load() == target) return;
  std::scoped_lock lock(subscription_mutex);
  if (window.load() == target) return;
  window = nullptr;
  if (subscription != nullptr) {
    UnhookWindowsHookEx(subscription);
    subscription = nullptr;
  }
  sides = 0;
  if (target == nullptr) return;
  DWORD pid = 0;
  const DWORD thread = GetWindowThreadProcessId(target, &pid);
  if (thread == 0 || pid != GetCurrentProcessId()) return;
  subscription = SetWindowsHookExW(WH_GETMESSAGE, Observe, nullptr, thread);
  if (subscription != nullptr) window = target;
}

}  // namespace renodx::addons::dlss5::ui::overlay_modifiers
