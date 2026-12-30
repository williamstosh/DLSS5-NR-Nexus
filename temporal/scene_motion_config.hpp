/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <mutex>

#include "../reshade_config.hpp"
#include "scene_motion_reading.hpp"

namespace renodx::addons::dlss5::scene_feed {

// Use the game's existing ReShade configuration (also when redirected).
// Observers can run on different threads. Publish a changed proof here and
// let the host's Present callback update its INI before the usual flush.
class MotionConfig {
  std::mutex mutex_;
  MotionReading reading_;
  std::atomic<bool> pending_{false};

  static inline constexpr char SECTION[] = "SceneFeed";
  static inline constexpr char KEY[] = "LearnedMotion";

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
    pending_.store(false, std::memory_order_relaxed);
  }

  void Exchange(MotionReading* read, const MotionReading* proven) noexcept {
    const std::lock_guard lock(mutex_);
    if (read) *read = reading_;
    if (!proven || !proven->text[0] || proven->text[sizeof(proven->text) - 1] || *proven == reading_
        || std::string_view(proven->text).find_first_of("\r\n") != std::string_view::npos) return;
    reading_ = *proven;
    pending_.store(true, std::memory_order_release);
  }

  void Commit() noexcept {
    if (!pending_.load(std::memory_order_acquire)) return;
    MotionReading value;
    {
      const std::lock_guard lock(mutex_);
      if (!pending_.exchange(false, std::memory_order_relaxed)) return;
      value = reading_;
    }
    try {
      configuration::Set(nullptr, SECTION, KEY, static_cast<const char*>(value.text));
    } catch (...) {
      // Configuration is optional. Never fail presentation for a hint.
    }
  }
};

inline MotionConfig motion_config;

}  // namespace renodx::addons::dlss5::scene_feed
