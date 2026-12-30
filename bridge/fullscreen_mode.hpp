/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <atomic>
#include <bit>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace renodx::addons::dlss5::bridge {

inline constexpr uint32_t FULLSCREEN_AUTO = 2;  // 0 follows the game; 1 forces even ordinary windows.
inline std::atomic_uint32_t fullscreen_mode{FULLSCREEN_AUTO};
inline constexpr char FULLSCREEN_KEY[] = "NRFullscreenMode";

// The original process owns both the preference and the HWND. The two
// directions never share a writer. A fresh session starts with no command.
struct FullscreenControl {
  volatile LONG preference = 0;
  volatile LONG request = -1;

  template <class Apply>
  void Receive(Apply apply) noexcept {
    if (request == -1) return;
    const auto mode = static_cast<uint32_t>(InterlockedExchange(&request, -1));
    if (mode <= FULLSCREEN_AUTO && apply(mode)) InterlockedExchange(&preference, static_cast<LONG>(mode));
  }
};
static_assert(sizeof(FullscreenControl) == 8);

#if defined(NR_NEXUS_CARRIER_HOST)
class FullscreenBinding {
  static inline std::shared_mutex mutex_;
  static inline FullscreenControl* control_ = nullptr;

 public:
  explicit FullscreenBinding(FullscreenControl& channel) noexcept {
    std::unique_lock lock(mutex_);
    control_ = &channel;
  }
  FullscreenBinding(const FullscreenBinding&) = delete;
  FullscreenBinding& operator=(const FullscreenBinding&) = delete;
  ~FullscreenBinding() {
    std::unique_lock lock(mutex_);
    control_ = nullptr;
  }

  static BOOL Exchange(uint32_t request, uint32_t* value) noexcept {
    if (!value || (request != UINT32_MAX && request > FULLSCREEN_AUTO)) return FALSE;
    std::shared_lock lock(mutex_);
    if (!control_) return FALSE;
    const auto current = static_cast<uint32_t>(control_->preference);
    if (current > FULLSCREEN_AUTO) return FALSE;
    *value = current;
    if (request != UINT32_MAX) InterlockedExchange(&control_->request, static_cast<LONG>(request));
    return TRUE;
  }
};

extern "C" __declspec(dllexport) BOOL WINAPI NexusSourceFullscreenV1(uint32_t request, uint32_t* value) noexcept {
  return FullscreenBinding::Exchange(request, value);
}
#endif

// This is a local x64 export. No call target or memory address crosses IPC.
inline bool SourceFullscreen(uint32_t& value, uint32_t request = UINT32_MAX) noexcept {
  using Control = BOOL(WINAPI*)(uint32_t, uint32_t*);
  static const auto control = std::bit_cast<Control>(GetProcAddress(GetModuleHandleW(nullptr), "NexusSourceFullscreenV1"));
  // V1 returns the source's current preference, not an acknowledgement of the
  // queued request. An older receiver rejects 2 or leaves its old value intact.
  return control && control(request, &value) && value <= FULLSCREEN_AUTO;
}

}  // namespace renodx::addons::dlss5::bridge
