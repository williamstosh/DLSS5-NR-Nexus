/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace renodx::addons::dlss5::sr::video {

enum class Mode : uint32_t { OFF, FIT, ENHANCE };
inline constexpr uint32_t DEFAULT_STRENGTH = 50u;
inline std::atomic_uint32_t mode{0}, quality{2}, strength{DEFAULT_STRENGTH}, passes_before{0};
inline std::atomic_uint32_t vulkan_input_percent{100};

inline bool Requested() noexcept {
  return mode.load(std::memory_order_relaxed) != static_cast<uint32_t>(Mode::OFF);
}

inline uint32_t RequestedVulkanInputPercent() noexcept {
  if (mode.load(std::memory_order_relaxed) != static_cast<uint32_t>(Mode::FIT)) return 100u;
  const auto percent = vulkan_input_percent.load(std::memory_order_relaxed);
  return percent >= 25u && percent <= 100u ? percent : 100u;
}

// The standard SR family avoids reinforcing game dithering and film grain.
// At native resolution the same four quality choices select Deblur.
inline constexpr uint32_t QualityLevel(bool upscale, uint32_t level) noexcept {
  return (upscale ? 1u : 12u) + std::clamp(level, 1u, 4u) - 1u;
}

inline constexpr bool SelectPresentSr(bool carrier, bool unified_sr, bool video_sr) noexcept {
  return carrier && unified_sr && !video_sr;
}

inline constexpr bool CanUpscale(uint32_t width, uint32_t height, uint32_t target_width, uint32_t target_height) noexcept {
  return width && height && target_width > width && target_height > height;
}

inline constexpr bool CanPresentSr(uint32_t width, uint32_t height, uint32_t target_width,
                                   uint32_t target_height, bool allow_dlaa) noexcept {
  return CanUpscale(width, height, target_width, target_height)
      || (allow_dlaa && width && height && width == target_width && height == target_height);
}

enum class State : uint8_t { NOT_ATTACHED, PREPARING, ACTIVE, UNAVAILABLE, UNSUPPORTED, FAILED, BUSY, OFF };

struct CarrierFrame {
  uint64_t window = 0, generation = 0, display_epoch = 0, sequence = 0;
  bool operator==(const CarrierFrame&) const = default;
};

struct Observation {
  State state = State::NOT_ATTACHED;
  Mode mode = Mode::OFF;
  uint32_t input_width = 0, input_height = 0, output_width = 0, output_height = 0;
  uint32_t level = 0, sdk_result = 0;
  uint32_t before = 0, after = 0;
  const char* nr_motion = "none";
  uint32_t guide_width = 0, guide_height = 0;
  bool flow_deferred = false;
  uint64_t accepted = 0;
  int preset = 0;
  const char* sr_motion = "none";
  const char* sr_depth = "none";
  bool measured_jitter = false;
  const char* reason = "not_attached";
  CarrierFrame carrier;
  int64_t accepted_ns = 0;
  bool restored_ui = false, preparing_sr = false;
  uint64_t clean_layer_accepted = 0;

  // The overlay can run during the next base. The accepted record itself
  // was matched to the exact carrier sequence at Present.
  bool CurrentCarrier(const CarrierFrame& current, int64_t now, int64_t max_age) const noexcept {
    return state == State::ACTIVE && accepted && accepted_ns > 0 && now >= accepted_ns && now - accepted_ns <= max_age
        && carrier.window && carrier.window == current.window && carrier.generation && carrier.generation == current.generation
        && carrier.display_epoch && carrier.display_epoch == current.display_epoch
        && carrier.sequence && current.sequence >= carrier.sequence
        && CanPresentSr(input_width, input_height, output_width, output_height, true);
  }
};

struct OutputStatus {
  std::shared_mutex mutex;
  const void* owner = nullptr;
  Observation latest;
};
inline OutputStatus output;
// Present SR evaluates a final image. It neither owns a game SR binding
// nor counts as an RTX Video Super Resolution evaluation.
inline OutputStatus present_sr;

inline Observation SnapshotPresentSr() {
  std::shared_lock lock(present_sr.mutex);
  return present_sr.latest;
}

inline Observation Snapshot() {
  std::shared_lock lock(output.mutex);
  return output.latest;
}

}  // namespace renodx::addons::dlss5::sr::video
