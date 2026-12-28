/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstdint>

#include "scene_engine.hpp"

namespace renodx::addons::dlss5::scene_feed::engine {

// A game-side request belongs to one application output. An independent
// Carrier output can stay at display size when the source chain resizes.
struct ScreenFrame {
  uintptr_t owner = 0;
  HWND window = nullptr;
  uint64_t sequence = 0;
  Id engine = Id::UNKNOWN;
  Family family = Family::eNone;
  uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
  uint32_t ratio = 0;  // Basis points. Zero leaves the engine's choice alone.
  bool automatic = false, vectors = false, sr = false, delivered = false;
  bool d3d12 = false, independent = false;

  // A vector supplied by the camera we asked for is still a consumer of
  // that request. In particular a successful temporal pass is not a release.
  bool NeedsUnityVectors() const noexcept { return vectors || (sr && delivered); }

  // An explicit lower ratio cannot produce a 1:1 SR receipt. Only the
  // independent game-size request may precede the first successful SR.
  bool StartSourceScale() const noexcept {
    return independent && sr && !automatic && ratio && ratio < 10000
        && width && height && width == output_width && height == output_height;
  }

  bool GameScale() const noexcept {
    return width && height && (width < output_width || height < output_height);
  }
};

namespace internal {

// UE4's DX11 pass can be waiting specifically for the selected render
// extent. Give that first setting the same bounded recovery as DX12, then
// rely on real submissions for any further retries.
struct UnrealRatio {
  ::scene_feed::live_policy::UnrealScale hold;
  uint64_t last_taken = 0;
  uint32_t run = 0;

  bool Update(const ScreenFrame& frame, bool asked, bool fits) noexcept {
    if (!asked) {
      *this = {};
      return false;
    }
    if (frame.delivered && last_taken != frame.sequence) {
      run = last_taken + 1 == frame.sequence ? run + 1 : 1;
      last_taken = frame.sequence;
    }
    if (!frame.d3d12 && !hold.attempts && frame.width && frame.height
        && (frame.delivered || !frame.automatic)) {
      hold.on = true;
      hold.since = frame.sequence;
      ++hold.attempts;
    }
    return hold.Update(true, fits, frame.sequence, last_taken, run);
  }
};

}  // namespace internal

struct ScreenState {
  Family family = Family::eNone;
  bool scaled = false, jitter = false, bias = false;
  float vertical_focal = 0.f;  // A perspective lens, not a frame transform.
};

// The rendering add-on and source Bridge link the engine controllers. A
// consumer (the Carrier itself) must never operate the game's camera.
struct ScreenDriver {
  bool (*present)(const ScreenFrame&) noexcept = nullptr;
  void (*release)(uintptr_t) noexcept = nullptr;
  ScreenState (*applied)(HWND) noexcept = nullptr;
  bool (*offset)(uint32_t, uint32_t, float&, float&) noexcept = nullptr;
};
inline ScreenDriver driver;

inline bool Present(const ScreenFrame& frame) noexcept {
  return driver.present && driver.present(frame);
}

inline void Release(uintptr_t owner = 0) noexcept {
  if (driver.release) driver.release(owner);
}

inline ScreenState Applied(HWND window) noexcept {
  return driver.applied && window ? driver.applied(window) : ScreenState{};
}

}  // namespace renodx::addons::dlss5::scene_feed::engine
