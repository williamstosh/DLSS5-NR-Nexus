/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <mutex>

#include "../bridge/host_shutdown.hpp"
#include "../reshade_config.hpp"
#include "scene_motion_reading.hpp"

namespace renodx::addons::dlss5::scene_feed {

// Use the game's existing ReShade configuration (also when redirected).
// ReShade can reload the file on Set, so only a changed proof schedules
// work. Neither a cache miss nor a failed save affects the live audit.
class MotionConfig {
  std::mutex mutex_;
  MotionReading reading_;
  bool saving_ = false;

  static inline constexpr char SECTION[] = "SceneFeed";
  static inline constexpr char KEY[] = "LearnedMotion";

  static void CALLBACK Save(PTP_CALLBACK_INSTANCE callback, void* module) noexcept;

 public:
  void Load() noexcept {
    MotionReading initial;
    size_t bytes = sizeof(initial.text);
    try {
      if (!configuration::Get(nullptr, SECTION, KEY, initial.text, &bytes) || bytes > sizeof(initial.text)) initial = {};
    } catch (...) {
      initial = {};
    }
    const std::lock_guard lock(mutex_);
    reading_ = initial;
  }

  void Exchange(MotionReading* read, const MotionReading* proven) noexcept {
    const std::lock_guard lock(mutex_);
    if (read) *read = reading_;
    if (!proven || !proven->text[0] || proven->text[sizeof(proven->text) - 1] || *proven == reading_
        || std::string_view(proven->text).find_first_of("\r\n") != std::string_view::npos) return;
    if (!saving_) {
      HMODULE module = nullptr;
      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(Save), &module)) return;
      if (!TrySubmitThreadpoolCallback(Save, module, nullptr)) {
        FreeLibrary(module);
        return;
      }
      saving_ = true;
    }
    reading_ = *proven;
  }
};

inline MotionConfig motion_config;

inline void CALLBACK MotionConfig::Save(PTP_CALLBACK_INSTANCE callback, void* module) noexcept {
  FreeLibraryWhenCallbackReturns(callback, static_cast<HMODULE>(module));
  HMODULE host = nullptr;
  auto& config = motion_config;
  if (bridge::HostTerminating() || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
          reinterpret_cast<LPCWSTR>(reshade::internal::get_reshade_module_handle()), &host)) {
    const std::lock_guard lock(config.mutex_);
    config.saving_ = false;
    return;
  }
  {
    std::unique_lock lock(config.mutex_);
    MotionReading value;
    do {
      value = config.reading_;
      lock.unlock();
      try {
        configuration::Set(nullptr, SECTION, KEY, static_cast<const char*>(value.text));
      } catch (...) {
        // Configuration is optional. Never fail presentation for a hint.
      }
      lock.lock();
    } while (value != config.reading_);
    config.saving_ = false;
  }
  FreeLibrary(host);
}

}  // namespace renodx::addons::dlss5::scene_feed
