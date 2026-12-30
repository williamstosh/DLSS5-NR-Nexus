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
  bool automatic = false, vectors = false, sr = false, delivered = false, preparing_sr = false;
  bool d3d12 = false, independent = false, native_frontend = false;
  bool taa_at_scene_size = false, scene_depth = false;
  bool scale_draw = false, draw_delivered = false;
  uint32_t scene_width = 0, scene_height = 0;  // Measured before the game's own stretch.
  // The Unity render callback has no arguments. Identify the application
  // interval which armed it, even when several outputs share one device.
  void (*scene)(uintptr_t owner, uint64_t sequence) noexcept = nullptr;

  // A vector supplied by the camera we asked for is still a consumer of
  // that request. In particular a successful temporal pass is not a release.
  bool NeedsUnityVectors() const noexcept { return vectors || (sr && delivered); }

  // Select a real source extent before asking the SR consumer to run.
  // A lower game size is already a choice in automatic mode.
  bool StartSourceScale() const noexcept {
    if (!independent || !sr || !ratio || ratio > 10000 || !width || !height || !output_width || !output_height) return false;
    const bool native = width == output_width && height == output_height;
    // PlanResolution can ask for eDlaa as well. A game still at a lower
    // size cannot deliver the requested native frame before that ask.
    return ratio == 10000 ? !automatic && !native : !automatic || native;
  }

  bool GameScale() const noexcept {
    return width && height && (width < output_width || height < output_height);
  }
};

namespace internal {

// PlanResolution counts even a refused attempt. Keep the game size to
// restore separately, through later requests and changes of quality.
struct SourceSize {
  struct Size {
    uint32_t width = 0, height = 0;
    bool Matches(const ScreenFrame& frame) const noexcept {
      return width && width == frame.width && height == frame.height;
    }
  };
  Size initial, original, posted, applied, requested_from;
  uint32_t calls = 0, accepted_call = 0;
  bool unity_called = false, current_applied = false;

  void Posted(const ScreenFrame& frame, uint32_t width, uint32_t height, uint32_t before = 0) noexcept {
    if (!initial.width) original = initial = {frame.width, frame.height};
    posted = {width, height};
    requested_from = {frame.width, frame.height};
    calls = before;
    accepted_call = 0;
    current_applied = false;
  }

  void Observe(const ScreenFrame& frame) noexcept {
    if (posted.Matches(frame)) {
      applied = posted;
      current_applied = true;
    }
  }

  bool Current(const ScreenFrame& frame) const noexcept {
    return current_applied && applied.Matches(frame);
  }

  // Screen.width may differ from the swap chain in borderless mode.
  // Keep the original size and attribute the first actual source extent
  // confirmed after the same successful Unity request, including rounding.
  void UnityScreen(const auto& result, const ScreenFrame& frame) noexcept {
    if (!posted.width) return;
    if (!accepted_call && result.calls != calls && !*result.why
        && result.width == posted.width && result.height == posted.height) {
      accepted_call = result.calls;
      if (!unity_called && result.beforeWidth > 0 && result.beforeHeight > 0) {
        original = {static_cast<uint32_t>(result.beforeWidth), static_cast<uint32_t>(result.beforeHeight)};
      }
      unity_called = true;
    }
    if (current_applied || !accepted_call || result.calls != accepted_call
        || (!frame.native_frontend && (result.screenWidth <= 0 || result.screenHeight <= 0))) return;
    const Size observed{static_cast<uint32_t>(result.screenWidth), static_cast<uint32_t>(result.screenHeight)};
    if (!requested_from.Matches(frame) && frame.width && frame.height && (observed.Matches(frame) || frame.native_frontend)) {
      // The independent frontend receives the actual game ResizeBuffers.
      // Unity's Screen getter can still report the physical display size.
      applied = {frame.width, frame.height};
      current_applied = true;
    }
  }

  bool Owns(const ScreenFrame& frame) const noexcept {
    if (applied.Matches(frame) || posted.Matches(frame)) return !original.Matches(frame);
    return unity_called && !applied.width && initial.Matches(frame);
  }
};

// MFG Unlocker live.cpp, ResolutionLocked and PlanUrp. The carrier can
// only change a camera's scale when the unscaled game picture reaches an
// actual upscaler. A relay of the final color alone can change Screen size.
struct UnityScale {
  ::scene_feed::live_policy::ScaleRecovery recovery;
  ::scene_feed::live_policy::OwnScene own;
  uint32_t draw_width = 0, draw_height = 0;

  float Update(const ScreenFrame& frame, float scale, bool urp, float applied, bool verified, bool stretch) noexcept {
    namespace policy = ::scene_feed::live_policy;
    const auto game_width = frame.scene_width ? frame.scene_width : frame.independent ? 0u : frame.width;
    const auto game_height = frame.scene_height ? frame.scene_height : frame.independent ? 0u : frame.height;
    const bool local = !frame.independent && ((frame.width && frame.height) || recovery.owned || own.on);
    policy::ResolutionInputs in{
        .mode = scale > 0.f ? policy::DlssModeForScale(scale) : policy::DlssMode::eGame,
        .scale = scale, .bridged = true, .atWindow = true, .dlss = frame.sr,
        .engine = local || frame.scale_draw, .urp = urp, .gameWidth = game_width, .gameHeight = game_height,
        .windowWidth = frame.output_width, .windowHeight = frame.output_height};
    uint32_t expected_width = 0, expected_height = 0;
    const bool measured = verified && applied > 0.f && policy::SceneSize(in, applied, expected_width, expected_height);
    own.Update(urp && in.engine && in.dlss, measured, expected_width, expected_height,
               game_width, game_height, in.windowWidth, in.windowHeight);
    // Use an existing lower camera scale in automatic mode. The same
    // OwnScene logic follows it back to a native-sized window.
    if (urp && frame.automatic && in.engine && in.dlss && !recovery.owned && !recovery.blocked && !measured
        && game_width && game_height && game_width < in.windowWidth && game_height < in.windowHeight) own.on = true;
    if (own.on) {
      in.mode = policy::DlssMode::eGame;
      in.scale = 0.;
    }
    const bool missing = !frame.draw_delivered && !(frame.delivered && !frame.independent
        && frame.width == game_width && frame.height == game_height);
    recovery.Observe(in, urp || frame.scale_draw, missing);
    if (recovery.blocked) {
      in.mode = policy::DlssMode::eGame;
      in.scale = 0.;
    }
    const auto plan = policy::PlanUrp(in, policy::PlanResolution(in));
    recovery.owned = measured && applied < 1.f && applied == static_cast<float>(plan.scale);
    const bool own_draw = frame.scale_draw && stretch && own.Ready();
    const bool draw = frame.scale_draw && stretch && !recovery.blocked && (!urp || recovery.owned);
    draw_width = own_draw ? own.width : draw ? recovery.width : 0;
    draw_height = own_draw ? own.height : draw ? recovery.height : 0;
    return urp && plan.ask ? static_cast<float>(plan.scale) : 0.f;
  }
};

// MFG Unlocker live.cpp, unrealup.1. A small TAA followed by a stretch
// has no window-sized target for DLSS. First request just the game's
// temporal upsampling and keep its own screen percentage.
struct UnrealOutput {
  ::scene_feed::live_policy::UnrealUpsample activation;
  uint32_t scene_width = 0;

  bool Update(const ScreenFrame& frame, float percent) noexcept {
    if (frame.delivered && !frame.taa_at_scene_size) activation.Taken();
    else activation.Frame(frame.scene_depth, frame.taa_at_scene_size);
    if (frame.taa_at_scene_size) scene_width = frame.width;
    const bool fits = ::scene_feed::live_policy::ScreenPercentageFits(percent, scene_width, frame.output_width);
    return activation.Update(frame.d3d12 && frame.sr, fits);
  }
};

// MFG Unlocker live.cpp. Creation, Dunia and Respawn first run the
// replacement at the game's own size before requesting a smaller one.
// Only the regular in-engine pass can supply these successful frames.
template <typename Latch>
inline bool UpdateScale(Latch& latch, const ScreenFrame& frame, bool active, bool scene, bool& preparing) noexcept {
  const bool on = latch.Update(active, scene, frame.delivered);
  preparing = active && !frame.automatic && !on && !latch.rest;
  return on;
}

// Upstream applies the requested percentage throughout a DX11 TAA request.
// DX12 waits for actual pass replacement before changing the engine's size.
struct UnrealRatio {
  ::scene_feed::live_policy::UnrealScale hold;
  uint64_t last_taken = 0;
  uint32_t run = 0;

  bool Update(const ScreenFrame& frame, bool asked, bool fits) noexcept {
    if (!asked) {
      *this = {};
      return false;
    }
    // In DX11 the selected size is an input to TAA recognition, not a
    // consequence of successful SR. Loading a new map must not release it
    // and require a delivery at the now-wrong size to apply it again.
    if (!frame.d3d12) return true;
    if (frame.delivered && last_taken != frame.sequence) {
      run = last_taken + 1 == frame.sequence ? run + 1 : 1;
      last_taken = frame.sequence;
    }
    return hold.Update(true, fits, frame.sequence, last_taken, run);
  }
};

// MFG Unlocker live.cpp, SceneEventLocked (Michael Robles, MIT).
// The same Unity message can request a display size and the event.
struct SceneEvent {
  using Policy = ::scene_feed::live_policy::SceneEventInputs;
  Policy input;
  uint64_t seen = 0, at_ask = 0;

  auto Plan(bool wanted, bool busy, uint64_t now, uint64_t steady, uint64_t events) noexcept {
    if (events != seen) {
      seen = events;
      input.lastEventMs = now;
    }
    input.wanted = wanted;
    input.busy = busy;
    input.nowMs = now;
    input.steadyMs = steady;
    return ::scene_feed::live_policy::PlanSceneEvent(input);
  }

  void Asked(bool on) noexcept {
    if (!on) input.waitMs = ::scene_feed::live_policy::kSceneAskMs;
    else if (input.asked) input.waitMs = ::scene_feed::live_policy::NextSceneWait(input.waitMs, seen != at_ask);
    input.asked = on;
    input.lastAskMs = input.nowMs;
    at_ask = seen;
  }
};

}  // namespace internal

struct ScreenState {
  Family family = Family::eNone;
  bool scaled = false, jitter = false, bias = false;
  bool scene = false, urp = false, preparing = false;
  uint32_t draw_width = 0, draw_height = 0;
  float vertical_focal = 0.f;  // A perspective lens, not a frame transform.
  bool orthographic = false;
};

// The rendering add-on and source Bridge link the engine controllers. A
// consumer (the Carrier itself) must never operate the game's camera.
struct ScreenDriver {
  bool (*present)(const ScreenFrame&, ScreenState*) noexcept = nullptr;
  void (*release)(uintptr_t) noexcept = nullptr;
  ScreenState (*applied)(HWND) noexcept = nullptr;
  bool (*offset)(uint32_t, uint32_t, float&, float&) noexcept = nullptr;
  bool (*unity_runtime)() noexcept = nullptr;
  bool (*retained_unity_output)(HWND, uint32_t, uint32_t, uint32_t&, uint32_t&) noexcept = nullptr;
  void (*native_source_resized)(uintptr_t, uint32_t, uint32_t) noexcept = nullptr;
};
inline ScreenDriver driver;

inline bool Present(const ScreenFrame& frame, ScreenState* applied = nullptr) noexcept {
  return driver.present && driver.present(frame, applied);
}

inline void Release(uintptr_t owner = 0) noexcept {
  if (driver.release) driver.release(owner);
}

inline ScreenState Applied(HWND window) noexcept {
  return driver.applied && window ? driver.applied(window) : ScreenState{};
}

inline bool UnityRuntime() noexcept { return driver.unity_runtime && driver.unity_runtime(); }

inline void NativeSourceResized(uintptr_t owner, uint32_t width, uint32_t height) noexcept {
  if (driver.native_source_resized) driver.native_source_resized(owner, width, height);
}

inline bool RetainedUnityOutput(HWND window, uint32_t source_width, uint32_t source_height,
                                uint32_t& width, uint32_t& height) noexcept {
  return driver.retained_unity_output && driver.retained_unity_output(window, source_width, source_height, width, height);
}

}  // namespace renodx::addons::dlss5::scene_feed::engine
