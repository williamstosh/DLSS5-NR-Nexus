/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <chrono>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::fg_limit {

using Clock = std::chrono::steady_clock;

// One clock per output. A source callback accounts for the pictures in its
// group. A callback on each physical picture accounts for one instead.
class SourceClock {
 public:
  Clock::time_point Deadline(uint32_t output_fps, uint32_t group_frames) const noexcept {
    if (output_fps == 0 || output_fps != target_fps_ || group_frames == 0) return {};
    const auto interval = std::chrono::duration<double>(static_cast<double>(group_frames) / output_fps);
    return accepted_ + std::chrono::ceil<Clock::duration>(interval);
  }

  // Busy, failed and test-only calls leave the preceding accepted turn intact.
  // Anchoring at the actual turn also consumes time already spent in the SDK.
  void Accepted(uint32_t output_fps, uint32_t group_frames, Clock::time_point when, bool waited) noexcept {
    if (output_fps == 0 || group_frames == 0) {
      Reset();
      return;
    }
    if (target_fps_ != output_fps) waits_ = 0;
    target_fps_ = output_fps;
    accepted_ = when;
    if (waited) ++waits_;
  }

  uint64_t Waits() const noexcept { return waits_; }

  void Reset() noexcept { *this = {}; }

 private:
  Clock::time_point accepted_{};
  uint32_t target_fps_ = 0;
  uint64_t waits_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_backend::fg_limit
