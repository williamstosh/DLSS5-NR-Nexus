/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstdint>

namespace renodx::addons::dlss5::bridge::wgl_host {

// An app's public SwapBuffers import encloses both ReShade callbacks and its
// call to the proxy. This lifetime also covers a failed native swap, for
// which ReShade never sends finish_present. No chain pointer is dereferenced.
class Swap {
 public:
  struct Target {
    HDC dc;
    HGLRC context;
    HWND window;
    HWND foreground;
    uint64_t epoch;

    bool operator==(const Target&) const = default;
  };

  explicit Swap(const Target& target) noexcept : target_(target) {
    if (previous_) previous_->closed_ = true;
    current_ = this;
  }
  ~Swap() { current_ = previous_; }
  Swap(const Swap&) = delete;
  Swap& operator=(const Swap&) = delete;

  bool Outermost() const noexcept { return previous_ == nullptr; }

  static bool Active() noexcept { return current_ && !current_->closed_ && !current_->previous_; }

  static bool Prepare(const void* chain, const Target& target) noexcept {
    if (!Active()) return false;
    if (!chain || !target.context || !target.dc || !target.window || !target.foreground || !target.epoch ||
        current_->prepared_ || target != current_->target_) {
      current_->closed_ = true;
      return false;
    }
    current_->prepared_ = true;
    return true;
  }

  static bool Consume(const Target& target) noexcept {
    if (!Active()) return false;
    current_->closed_ = true;
    return current_->prepared_ && current_->target_ == target;
  }

 private:
  static inline thread_local Swap* current_ = nullptr;
  Swap* previous_ = current_;
  Target target_;
  bool prepared_ = false;
  bool closed_ = false;
};

}  // namespace renodx::addons::dlss5::bridge::wgl_host
