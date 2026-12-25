/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <shared_mutex>

namespace renodx::addons::dlss5::hdr {

enum class Backend : uint32_t { OFF, RENOFX, HANS, TRUEHDR };
enum class Encoding : uint32_t { HDR10 = 1, SCRGB = 2 };

inline constexpr uint32_t DEFAULT_BACKEND = 0, DEFAULT_OUTPUT = 1;
inline constexpr uint32_t DEFAULT_PEAK_NITS = 1000, DEFAULT_PAPER_WHITE_NITS = 203;
inline constexpr uint32_t DEFAULT_HIGHLIGHTS = 100, DEFAULT_SATURATION = 100, DEFAULT_CONTRAST = 100;
inline constexpr uint32_t DEFAULT_HUD_PROTECTION = 50;

inline std::atomic_uint32_t backend{DEFAULT_BACKEND}, output{DEFAULT_OUTPUT};
inline std::atomic_uint32_t peak_nits{DEFAULT_PEAK_NITS}, paper_white_nits{DEFAULT_PAPER_WHITE_NITS};
inline std::atomic_uint32_t highlights{DEFAULT_HIGHLIGHTS}, saturation{DEFAULT_SATURATION}, contrast{DEFAULT_CONTRAST};
inline std::atomic_uint32_t hud_protection{DEFAULT_HUD_PROTECTION};

inline bool Requested() noexcept {
  const auto selected = backend.load(std::memory_order_relaxed);
  return selected > 0 && selected <= static_cast<uint32_t>(Backend::TRUEHDR);
}

struct Settings {
  Backend backend;
  uint32_t peak_nits, paper_white_nits;
  uint32_t highlights, saturation, contrast, hud_protection;
  bool operator==(const Settings&) const = default;
};

inline Settings ReadSettings() noexcept {
  const auto value = backend.load(std::memory_order_relaxed);
  const auto mode = (value <= static_cast<uint32_t>(Backend::TRUEHDR) ? static_cast<Backend>(value) : Backend::OFF);
  return {
      .backend = mode,
      .peak_nits = std::clamp(peak_nits.load(std::memory_order_relaxed), 400u, mode == Backend::TRUEHDR ? 2000u : 4000u),
      .paper_white_nits = std::clamp(paper_white_nits.load(std::memory_order_relaxed), 80u, 400u),
      .highlights = (std::min)(highlights.load(std::memory_order_relaxed), 100u),
      .saturation = (std::min)(saturation.load(std::memory_order_relaxed), 200u),
      .contrast = (std::min)(contrast.load(std::memory_order_relaxed), 200u),
      .hud_protection = (std::min)(hud_protection.load(std::memory_order_relaxed), 100u),
  };
}

enum class State : uint8_t { NOT_ATTACHED, NO_HDR_DISPLAY, NATIVE, EXTERNAL, PREPARING, ACTIVE, FALLBACK, FAILED, OFF };

struct Status {
  State state = State::NOT_ATTACHED;
  uint32_t backend = 0, output = 0, requested_output = 0, peak_nits = 0;
  uint32_t shader_mode = 0, paper_white_nits = 0;
  uint32_t width = 0, height = 0;
  uint64_t accepted = 0;
  float gpu_ms = -1.f;
  uint64_t scratch_bytes = 0;
  uint32_t sdk_result = 0;
  const char* reason = "not_attached";
};

struct OutputStatus {
  std::shared_mutex mutex;
  const void* owner = nullptr;
  Status latest;
};
inline OutputStatus published;

inline Status Snapshot() {
  std::shared_lock lock(published.mutex);
  return published.latest;
}

}  // namespace renodx::addons::dlss5::hdr
