/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <shared_mutex>

namespace renodx::addons::dlss5::hdr {

enum class Backend : uint32_t { OFF, RENOFX, HANS, TRUEHDR };
enum class Encoding : uint32_t { UNKNOWN = 0, HDR10 = 1, SCRGB = 2, SDR = 3 };
// A consumer specifies a color contract, never a player's output preference.
// A floating-point shader calculation alone does not require a linear texture.
enum class OutputPolicy : uint8_t { EITHER, PQ_REQUIRED, SCRGB_REQUIRED };

inline constexpr Encoding SelectOutputEncoding(OutputPolicy policy, bool pq_supported, bool scrgb_supported) noexcept {
  if (policy != OutputPolicy::SCRGB_REQUIRED && pq_supported) return Encoding::HDR10;
  if (policy != OutputPolicy::PQ_REQUIRED && scrgb_supported) return Encoding::SCRGB;
  return Encoding::UNKNOWN;
}

inline constexpr uint32_t DEFAULT_BACKEND = 0;
inline constexpr uint32_t DEFAULT_PEAK_NITS = 0, DEFAULT_PAPER_WHITE_NITS = 203;
inline constexpr uint32_t FALLBACK_PEAK_NITS = 1000;
inline constexpr uint32_t DEFAULT_HIGHLIGHTS = 100, DEFAULT_SATURATION = 100, DEFAULT_CONTRAST = 100;
inline constexpr uint32_t DEFAULT_HUD_PROTECTION = 50, DEFAULT_HANS_STRENGTH = 100;

inline std::atomic_uint32_t backend{DEFAULT_BACKEND};
inline std::atomic_uint32_t peak_nits{DEFAULT_PEAK_NITS}, paper_white_nits{DEFAULT_PAPER_WHITE_NITS};
// An external installer owns this independent key: a positive value is an explicit peak,
// not a detected monitor snapshot. Zero follows the game display; the player override wins.
inline std::atomic_uint32_t rhi_peak_nits{0};
inline constexpr char RHI_PEAK_KEY[] = "NRHdrRhiPeakNits";
inline constexpr bool ValidPeakOverride(uint32_t nits) noexcept {
  return nits == 0 || (nits >= 400 && nits <= 4000);
}
enum class PeakSource : uint8_t { FALLBACK, DISPLAY, RHI, MANUAL };
enum class ProfileScope : uint8_t { UNKNOWN, USER, SYSTEM };
struct DisplayBrightness {
  uint32_t peak_nits = 0;
  float fullscreen_nits = 0.f, minimum_nits = 0.f, sdr_white_nits = 0.f;
  uint64_t monitor = 0;
  bool hdr_active = false;
  ProfileScope advanced_profile = ProfileScope::UNKNOWN;
  bool operator==(const DisplayBrightness&) const = default;
};
struct Peak {
  uint32_t nits;
  PeakSource source;
};
inline Peak ResolvePeak(const DisplayBrightness& display, Backend mode) noexcept {
  const auto manual = peak_nits.load(std::memory_order_relaxed);
  const auto rhi = rhi_peak_nits.load(std::memory_order_relaxed);
  const auto source = manual && ValidPeakOverride(manual) ? PeakSource::MANUAL
                      : rhi && ValidPeakOverride(rhi) ? PeakSource::RHI
                      : display.hdr_active && display.peak_nits ? PeakSource::DISPLAY : PeakSource::FALLBACK;
  const auto nits = source == PeakSource::MANUAL ? manual : source == PeakSource::RHI ? rhi
                    : source == PeakSource::DISPLAY ? display.peak_nits : FALLBACK_PEAK_NITS;
  return {std::clamp(nits, 400u, mode == Backend::TRUEHDR ? 2000u : 4000u), source};
}

inline std::atomic_uint32_t highlights{DEFAULT_HIGHLIGHTS}, saturation{DEFAULT_SATURATION}, contrast{DEFAULT_CONTRAST};
inline std::atomic_uint32_t hud_protection{DEFAULT_HUD_PROTECTION}, hans_strength{DEFAULT_HANS_STRENGTH};

inline bool Requested() noexcept {
  const auto selected = backend.load(std::memory_order_relaxed);
  return selected > 0 && selected <= static_cast<uint32_t>(Backend::TRUEHDR);
}

struct Settings {
  Backend backend;
  uint32_t peak_nits, paper_white_nits;
  uint32_t highlights, saturation, contrast, hud_protection;
  uint32_t hans_strength = DEFAULT_HANS_STRENGTH;
  bool operator==(const Settings&) const = default;
};

inline Settings ReadSettings(const DisplayBrightness& display = {}) noexcept {
  const auto value = backend.load(std::memory_order_relaxed);
  const auto mode = (value <= static_cast<uint32_t>(Backend::TRUEHDR) ? static_cast<Backend>(value) : Backend::OFF);
  return {
      .backend = mode,
      .peak_nits = ResolvePeak(display, mode).nits,
      .paper_white_nits = std::clamp(paper_white_nits.load(std::memory_order_relaxed), 80u, 400u),
      .highlights = (std::min)(highlights.load(std::memory_order_relaxed), 100u),
      .saturation = (std::min)(saturation.load(std::memory_order_relaxed), 200u),
      .contrast = (std::min)(contrast.load(std::memory_order_relaxed), 200u),
      .hud_protection = (std::min)(hud_protection.load(std::memory_order_relaxed), 100u),
      .hans_strength = (std::min)(hans_strength.load(std::memory_order_relaxed), 100u),
  };
}

enum class State : uint8_t { NOT_ATTACHED, NO_HDR_DISPLAY, NATIVE, EXTERNAL, PREPARING, ACTIVE, FALLBACK, FAILED, OFF, PRESERVED };

struct Status {
  State state = State::NOT_ATTACHED;
  uint32_t backend = 0, output = 0, requested_output = 0, peak_nits = 0;
  uint32_t shader_mode = 0, paper_white_nits = 0;
  uint32_t width = 0, height = 0;
  uint64_t accepted = 0;
  float gpu_ms = -1.f;
  uint64_t scratch_bytes = 0;
  uint32_t sdk_result = 0;
  uint32_t d3d12_hresult = 0;
  const char* reason = "not_attached";
  DisplayBrightness display;
  PeakSource peak_source = PeakSource::FALLBACK;
  // The actual HDR image handed to the next stage, and the final physical target.
  // Zero internal encoding means a native unwrapped owner has no Nexus handoff.
  uint32_t internal_encoding = 0, internal_format = 0, output_format = 0;
  // Actual sampled/observed source, not an assumed encoding from bit depth.
  uint32_t input_encoding = 0, input_format = 0, input_color_space = UINT32_MAX;
  // 0 unknown/not SDR, 1 sRGB, 2 linear, 3 gamma 2.2, 4 BT.1886 (zero black).
  uint32_t input_sdr_transfer = 0;
  // Existing game-owned surfaces expose accepted DXGI ordinals, not the
  // HRESULT returned by the original Present call.
  bool ordinal_receipt = false;
};

struct OutputStatus {
  std::shared_mutex mutex;
  const void* owner = nullptr;
  // Observed application swapchain identity; never dereferenced or treated as
  // a conversion output owner. Generation distinguishes reused addresses.
  uintptr_t unwrapped_source = 0;
  uint64_t unwrapped_generation = 0;
  Status latest;
};
inline OutputStatus published;

inline Status Snapshot() {
  std::shared_lock lock(published.mutex);
  return published.latest;
}

}  // namespace renodx::addons::dlss5::hdr
