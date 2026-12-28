/*
 * Portions adapted from MFG Unlocker v1.8.2 live_d3d12.cpp
 * (OnPass, UnrealJitterNow, PredictLocked, TakePass).
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::taa {

namespace policy = ::scene_feed::live_policy;

// Use the original 4 x 1024-float pass layout and 160-frame finder. A UE view
// provides the current raster offset immediately, even during calibration.
template <typename Offer>
class Sampling {
  static constexpr uint32_t BLOCK = 1024, STRIDE = 4 * BLOCK, FRAMES = 160;
  std::unique_ptr<float[]> rows_;
  uint64_t last_ = 0, generation_ = 0, shape_ = 0;
  decltype(Offer::pipeline) pipeline_ = 0;
  uint32_t count_ = 0, next_ = 0, width_ = 0, height_ = 0;
  policy::GameJitterFind known_, prior_;
  std::array<uint64_t, FRAMES> recorded_{};

  // MFG Unlocker PredictLocked: a skipped readback is a hole in the
  // sequence. Only a matching application phase can fill that hole.
  const float* PreviousPhase(uint64_t frame) const noexcept {
    for (uint32_t back = 1; back <= count_; ++back) {
      const auto slot = (next_ + FRAMES - back) % FRAMES;
      const auto age = frame - recorded_[slot];
      if (age >= FRAMES) break;
      if (age % known_.period == 0) return rows_.get() + slot * STRIDE;
    }
    return nullptr;
  }

 public:
  template <typename Read>
  void Observe(Offer& offer, size_t sources, Read read, bool deferred = false) {
    if (!sources) return;
    if (!rows_) rows_ = std::make_unique_for_overwrite<float[]>(FRAMES * STRIDE);
    const bool changed = generation_ != offer.generation || shape_ != offer.shape || pipeline_ != offer.pipeline;
    if (changed || offer.frame <= last_ || offer.frame - last_ >= FRAMES
        || (!known_.found && offer.frame != last_ + 1)) {
      if (changed) prior_ = {};
      else if (known_.found) prior_ = known_;
      generation_ = offer.generation;
      shape_ = offer.shape;
      pipeline_ = offer.pipeline;
      known_ = {};
      count_ = next_ = 0;
    }
    last_ = offer.frame;
    auto row = std::span<float>(rows_.get() + next_ * STRIDE, STRIDE);
    std::ranges::fill(row, std::numeric_limits<float>::quiet_NaN());
    std::array<uint32_t, STRIDE / BLOCK> sizes{};
    for (size_t i = 0; i < (std::min)(sizes.size(), sources); ++i) {
      auto values = row.subspan(i * BLOCK, BLOCK);
      sizes[i] = static_cast<uint32_t>(read(i, values));
      if (!deferred && sizes[i] && !offer.region.part) {
        policy::UnrealViewRegion(values.data(), sizes[i], offer.color.width, offer.color.height, offer.region);
      }
    }
    const auto width = offer.region.width, height = offer.region.height;
    // UE's view is an immediate measurement only when read at this
    // dispatch. Older GPU rows train the periodic finder exclusively.
    for (size_t i = 0; !deferred && i < sizes.size(); ++i) {
      if (!sizes[i]) continue;
      const auto view = policy::ReadUnrealView(row.data() + i * BLOCK, sizes[i], width, height);
      if (!view.found) continue;
      offer.phase = true;
      offer.jitter_x = view.pixelsX;
      offer.jitter_y = view.pixelsY;
      count_ = next_ = 0;
      known_ = {};
      return;
    }
    if (width_ != width || height_ != height) {
      width_ = width;
      height_ = height;
      if (next_) std::ranges::copy(row, rows_.get());
      row = std::span<float>(rows_.get(), STRIDE);
      count_ = next_ = 0;
      if (known_.found) prior_ = known_;
      known_ = {};
    }
    if (known_.found) {
      const auto i = known_.index;
      const auto* previous = PreviousPhase(offer.frame);
      if (i % BLOCK + 1 >= sizes[i / BLOCK] || (previous && (!policy::SameBits(row[i], previous[i])
          || !policy::SameBits(row[i + 1], previous[i + 1])))) {
        prior_ = known_;
        known_ = {};
        count_ = next_ = 0;
        return;
      }
    }
    recorded_[next_] = offer.frame;
    next_ = (next_ + 1) % FRAMES;
    count_ = (std::min)(count_ + 1, FRAMES);
    if (!known_.found) {
      const auto window = std::clamp(3u * prior_.period, 16u, FRAMES);
      if (prior_.found && count_ >= window) {
        const auto* newest = rows_.get() + (count_ - window) * STRIDE;
        known_ = policy::RefindGameJitter(newest, window, STRIDE, prior_, width, height);
      }
      if (!known_.found && count_ == FRAMES) {
        known_ = policy::FindGameJitter(rows_.get(), count_, STRIDE, BLOCK, width, height);
        if (!known_.found) count_ = next_ = 0;
      }
    }
    if (!known_.found || known_.index % BLOCK + 1 >= sizes[known_.index / BLOCK]) return;
    if (!deferred) {
      offer.jitter_x = row[known_.index] * known_.scaleX;
      offer.jitter_y = row[known_.index + 1] * known_.scaleY;
      offer.phase = true;
    }
  }

  // live_d3d12.cpp PredictLocked. Match the application frame modulo
  // the learned period, never use the newest readback as today's offset.
  std::optional<policy::JitterOffset> Predict(const Offer& current) const noexcept {
    if (!known_.found || !known_.period || current.frame <= last_ || generation_ != current.generation
        || pipeline_ != current.pipeline || shape_ != current.shape
        || width_ != current.region.width || height_ != current.region.height) return {};
    const auto i = known_.index;
    if (i % BLOCK + 1 >= current.unreadable[i / BLOCK].bytes / sizeof(float)) return {};
    const auto* before = PreviousPhase(current.frame);
    if (!before) return {};
    const float x = before[i] * known_.scaleX, y = before[i + 1] * known_.scaleY;
    if (!(std::abs(x) < 1.f && std::abs(y) < 1.f)) return {};
    return policy::JitterOffset{x, y};
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::taa
