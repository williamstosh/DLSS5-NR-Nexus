/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <dxgi.h>
#include <guiddef.h>

#include <cstddef>
#include <cstdint>
#include <optional>

namespace renodx::addons::dlss5::temporal_backend::dlss_mfg {

inline constexpr GUID LIVE_RATE_DXGI{0xd8a26831, 0x1a60, 0x4c25, {0xa2, 0x9f, 0xf7, 0xfc, 0x3a, 0x42, 0xc0, 0x0f}};

struct DynamicOptions {
  bool enabled = false;
  uint32_t target_fps = 0;
  uint32_t maximum = 0;
  bool operator==(const DynamicOptions&) const = default;
};

// The unset/new-install Auto preference may use a supported fixed Streamline
// writer. An explicit Dynamic choice retains its original request and feedback.
constexpr DynamicOptions ResolveNativeDynamicIntent(DynamicOptions requested, bool implicit_auto,
                                                    std::optional<bool> supported) noexcept {
  return implicit_auto && supported == false ? DynamicOptions{} : requested;
}

using ReadDynamic = DynamicOptions (*)() noexcept;

// Empty relinquishes the Nexus contribution to the one active Reflex wait.
using ReadReflexLimit = std::optional<uint32_t> (*)() noexcept;

// The window/session owns the context. Normal game callbacks stay process-local;
// a migrating output can use its own candidate without changing saved settings.
template <class T>
class WindowRead {
 public:
  using Global = T (*)() noexcept;
  using Bound = T (*)(const void*) noexcept;
  constexpr WindowRead(std::nullptr_t = nullptr) noexcept {}
  constexpr WindowRead(Global fn) noexcept : global_(fn) {}
  constexpr WindowRead(Bound fn, const void* context) noexcept : bound_(fn), context_(context) {}
  constexpr explicit operator bool() const noexcept { return global_ || bound_; }
  T operator()() const noexcept { return bound_ ? bound_(context_) : global_(); }
  constexpr bool operator==(const WindowRead&) const = default;
 private:
  Global global_ = nullptr;
  Bound bound_ = nullptr;
  const void* context_ = nullptr;
};

// Preserve the caller's nonzero interval and the semantics of every
// special Present (test, nonblocking, restart or partial updates).
constexpr bool RequestVsync(bool enabled, uint32_t interval, uint32_t flags) noexcept {
  return enabled && interval == 0 && (flags & ~DXGI_PRESENT_ALLOW_TEARING) == 0;
}

constexpr bool SupportsFps(uint32_t fps) noexcept {
  return fps >= 20 && fps <= 1000;
}

constexpr uint32_t FrameLimitUs(uint32_t fps) noexcept {
  return SupportsFps(fps) ? (1'000'000u + fps / 2) / fps : 0u;
}

struct VrrPreset {
  int fps;
  int hz;
};

// The RHI frame limiter presets are shared by the driver and Reflex menus.
inline constexpr VrrPreset VRR_PRESETS[]{{59, 60}, {73, 75}, {97, 100}, {116, 120}, {138, 144}, {157, 165}, {171, 180},
                                         {189, 200}, {224, 240}, {258, 280}, {275, 300}, {324, 360}, {416, 480}};

constexpr uint32_t VrrPresetFps(uint32_t hz) noexcept {
  for (const auto cap : VRR_PRESETS) {
    if (static_cast<uint32_t>(cap.hz) == hz) return static_cast<uint32_t>(cap.fps);
  }
  return 0;
}

// The integer VRR preset can be a few microseconds slower than the
// driver's own ceiling. A second minimum then disables its DFG step-up.
constexpr bool PreferNativeVrr(std::optional<uint32_t> limit_us, uint32_t preset_fps) noexcept {
  return SupportsFps(preset_fps) && limit_us && *limit_us == FrameLimitUs(preset_fps);
}

// The application profile is latched when the NVIDIA driver loads. A
// stricter interval can take effect in the same Reflex Sleep. Clearing an
// already active profile cap requires restarting the application.
constexpr std::optional<uint32_t> ReflexLimit(bool use_driver, uint32_t fps, uint32_t startup_cap,
                                              std::optional<uint32_t> saved_driver_cap) noexcept {
  const auto requested = (use_driver ? saved_driver_cap.value_or(startup_cap) : fps);
  const auto interval = FrameLimitUs(requested);
  if (!interval || (startup_cap && requested >= startup_cap)) return std::nullopt;
  return interval;
}

// The game's saved interval remains authoritative when it is stricter.
// Re-evaluate on every new game request, including a transition to Off.
constexpr std::optional<uint32_t> AdditionalLimit(uint32_t game_interval, std::optional<uint32_t> requested) noexcept {
  return requested.value_or(0) > game_interval ? requested : std::nullopt;
}

struct LiveRateStatus {
  uint32_t delivered = 0;
  uint32_t refused = 0;
  uint32_t requested_phases = 0;
  DynamicOptions dynamic{};
  bool dynamic_supported = false;
  bool dynamic_refused = false;
  bool driver_override = false;
  bool driver_status_valid = false;
  bool driver_dynamic = false;
  // Previously alignment padding; only valid with the current producer's mark.
  // Keep all old fields and the size of the shared DXGI receipt unchanged.
  uint8_t device_max_generated = 0;
  uint8_t dynamic_capability_known = 0;
  uint8_t capability_mark = 0;
  uint32_t driver_maximum = 0;
  uint32_t driver_target_fps = 0;
  uint32_t reflex_limit_us = 0;
  bool reflex_limit_refused = false;
  uint32_t native_vrr_fps = 0;
  bool tensor_requested = false;
  bool tensor_active = false;
  // Last completed driver marker group, separately from the current SL
  // delta. An asynchronous submission is not a scan-out or a model receipt.
  uint8_t submitted = 0;
  uint32_t startup_maximum = 0;
  bool operator==(const LiveRateStatus&) const = default;

  // A successful SetReflexSync can coexist with Streamline choosing the
  // rate itself. That selector keeps the dynamic ceiling read at startup.
  uint32_t CurrentMaximum() const noexcept {
    if (!driver_status_valid) return 0;
    if (driver_dynamic && startup_maximum && driver_maximum > startup_maximum) return 0;
    const auto limit = driver_dynamic ? driver_maximum : startup_maximum;
    return delivered > limit ? 0 : limit;
  }

  bool MaximumNeedsRestart() const noexcept {
    return dynamic.enabled && startup_maximum && (!dynamic.maximum || dynamic.maximum > startup_maximum
        || (dynamic.maximum < startup_maximum && driver_status_valid && !driver_dynamic));
  }

  // The controller retains its last fixed fallback. A frontend reporting
  // this source may publish only its matching generated group or explicit B.
  void MatchSource(bool accepted, bool generated) noexcept {
    if (!accepted) submitted = 0;
    if (!accepted || (!generated && delivered > 1)) delivered = 0;
    if (!accepted || !generated) tensor_active = false;
  }
};

static_assert(offsetof(LiveRateStatus, driver_maximum) == offsetof(LiveRateStatus, driver_dynamic) + 4);

struct LiveRate {
  uint32_t requested = 0;
  LiveRateStatus status{};
  DynamicOptions mode{};

  uint32_t Select(uint32_t next, uint32_t startup, uint32_t maximum, DynamicOptions intent = {},
                  WindowRead<std::optional<uint32_t>> fixed_limit = nullptr) noexcept {
    if (intent.enabled || !fixed_limit) fixed_confirmed_ = false;
    if (next < 2) return (status.delivered >= 2 ? status.delivered : startup);
    // A refusal belongs to the SL mode and target. A driver-only ceiling
    // change must not re-issue the same rejected SL options every frame.
    intent.maximum = 0;
    if (!intent.enabled) intent.target_fps = 0;
    if (next != requested || mode != intent) {
      requested = next;
      mode = intent;
      status.refused = 0;
      if (next - 1 > maximum) status.refused = next;
    }
    if (status.refused != 0) {
      const auto fallback = (status.delivered == 1 ? startup : status.delivered);
      return fallback == status.refused ? 0u : fallback;
    }
    // A prepared pair owns its denominator. Repeated reads cannot advance
    // the transition, and a simultaneous cap edit keeps the direct switch.
    const auto from = status.delivered;
    if (fixed_limit && fixed_confirmed_ && from >= 2 && from <= 6 && next <= 6 && (next > from + 1 || from > next + 1)
        && fixed_limit().value_or(0) == status.reflex_limit_us) {
      return next > from ? from + 1 : from - 1;
    }
    return requested;
  }

  // A B-only turn keeps delivered as a refusal fallback, but cannot be
  // used as the starting point for another intermediate rate.
  void RecordFixed(bool confirmed) noexcept {
    fixed_confirmed_ = confirmed && !mode.enabled && !status.dynamic.enabled && !status.dynamic_refused
        && !status.driver_override && !status.driver_dynamic && !status.refused
        && (status.reflex_limit_us || status.native_vrr_fps) && !status.reflex_limit_refused;
  }

  void Refuse(uint32_t multiplier) noexcept {
    fixed_confirmed_ = false;
    if (multiplier == requested) status.refused = multiplier;
  }

 private:
  bool fixed_confirmed_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::dlss_mfg
