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
#include <string_view>

#include "scene_rule.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::taa {

namespace policy = ::scene_feed::live_policy;

// Use the original 4 x 1024-float pass layout and 160-frame finder. A UE view
// provides the current raster offset immediately, even during calibration.
template <typename Offer>
class Sampling {
  static constexpr uint32_t BLOCK = 1024, STRIDE = 4 * BLOCK, FRAMES = 160;
  std::unique_ptr<float[]> rows_, guide_row_;
  uint64_t last_ = 0, generation_ = 0, shape_ = 0;
  decltype(Offer::pipeline) pipeline_ = 0;
  uint32_t count_ = 0, next_ = 0, width_ = 0, height_ = 0;
  policy::GameJitterFind known_, prior_;
  std::array<uint64_t, FRAMES> recorded_{};
  std::optional<uint32_t> counter_;
  std::optional<std::array<double, 16>> projection_;

  struct Site {
    database::Key key;
    database::Recipe recipe;
    bool direct = false, reported = false;

    void Select(database::Key current) noexcept {
      key = current;
      const auto reading = database::Lookup(key);
      recipe = (reading.Known() ? reading.recipe : database::Recipe{});
      direct = reading.Direct();
      reported = direct;
    }

    void Found(std::string_view name, uint32_t source, uint32_t offset, uint32_t period = 0) noexcept {
      if (!key.layout || reported) return;
      recipe = {.words = {source, offset, period}, .count = (period ? 3u : 2u)};
      recipe.Set(name);
      database::Record(key, recipe, database::Evidence::PROVEN);
      reported = true;
    }
  } jitter_, dimensions_;
  policy::GameJitterFind periodic_;

  void Select(const Offer& offer, size_t sources, bool deferred) noexcept {
    if constexpr (requires { offer.shader_layout; offer.api; }) {
      const auto layout = (offer.shader_layout && database::Ready()
          ? database::Layout({offer.shader_layout, sources, deferred}) : 0);
      const auto format = static_cast<uint32_t>(offer.color.format);
      if (layout == jitter_.key.layout && (!layout || (format == jitter_.key.format && offer.api == jitter_.key.api))) return;
      jitter_ = {};
      dimensions_ = {};
      periodic_ = {};
      known_ = prior_ = {};
      count_ = next_ = 0;
      if (!layout) return;
      jitter_.Select({.api = offer.api, .field = database::Field::JITTER, .format = format,
                      .layout = layout, .method = "jitter.temporal"});
      if (!deferred) {
        dimensions_.Select({.api = offer.api, .field = database::Field::DIMENSIONS, .format = format,
                            .layout = layout, .method = "dimensions.temporal"});
      }
      const auto& recipe = jitter_.recipe;
      const auto& words = recipe.words;
      if (recipe.count != 3 || words[0] >= STRIDE / BLOCK || words[0] >= sources || words[1] >= BLOCK - 1
          || words[2] < policy::kMinGameJitterPeriod || words[2] > FRAMES / 2) return;
      for (const char* unit : {"pixels", "clip", "uv"}) {
        if (std::string_view(unit) == recipe.value) {
          periodic_ = {.found = true, .index = words[0] * BLOCK + words[1], .period = words[2], .unit = unit};
          prior_ = periodic_;
          break;
        }
      }
    }
  }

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
  // A DEFAULT buffer can only be sampled on the GPU. Even a known slot
  // needs real phase samples before it can predict the current frame.
  std::optional<uint32_t> DeferredSource(const Offer& current) noexcept {
    Select(current, current.unreadable.size(), true);
    if (!jitter_.direct || !periodic_.found) return {};
    const auto source = periodic_.index / BLOCK;
    if ((periodic_.index % BLOCK + 2) * sizeof(float) > current.unreadable[source].bytes) return {};
    return source;
  }

  template <typename Read, typename Targets = std::nullptr_t>
  void Observe(Offer& offer, size_t sources, Read read, bool deferred = false, Targets targets = nullptr) {
    if (!sources) {
      projection_.reset();
      return;
    }
    // Standalone guides read only named fields from this draw. Keep their
    // projection and counter continuity without a temporal search window.
    bool guides = false;
    if constexpr (requires { targets->program; offer.counter; offer.guides_only; }) {
      guides = !deferred && targets && targets->program && offer.guides_only;
    }
    if (!guides) {
      Select(offer, sources, deferred);
      if (!rows_) rows_ = std::make_unique_for_overwrite<float[]>(FRAMES * STRIDE);
    }
    const bool changed = generation_ != offer.generation || shape_ != offer.shape || pipeline_ != offer.pipeline;
    const bool consecutive = !changed && offer.frame == last_ + 1;
    if (changed || offer.frame <= last_ || offer.frame - last_ >= FRAMES
        || (!known_.found && offer.frame != last_ + 1)) {
      if (changed) prior_ = periodic_;
      else if (known_.found) prior_ = known_;
      generation_ = offer.generation;
      shape_ = offer.shape;
      pipeline_ = offer.pipeline;
      known_ = {};
      count_ = next_ = 0;
    }
    last_ = offer.frame;
    auto row = guides ? std::span<float>{} : std::span<float>(rows_.get() + next_ * STRIDE, STRIDE);
    std::array<uint32_t, STRIDE / BLOCK> sizes{};
    std::array<bool, STRIDE / BLOCK> sampled{};
    const auto sample = [&](size_t i) {
      if (i >= sizes.size() || i >= sources || sampled[i]) return;
      sampled[i] = true;
      if (row.empty()) {
        if (!guide_row_) guide_row_ = std::make_unique_for_overwrite<float[]>(STRIDE);
        row = {guide_row_.get(), STRIDE};
      }
      auto values = row.subspan(i * BLOCK, BLOCK);
      sizes[i] = static_cast<uint32_t>(read(i, values));
    };
    const auto find_region = [&] {
      if (deferred || offer.region.part) return;
      if constexpr (requires { offer.guides_only; }) {
        if (offer.guides_only) return;
      }
      const auto& rect = dimensions_.recipe;
      const auto block = rect.words[0], corner = rect.words[1];
      bool located = false;
      if (rect.count == 2 && std::string_view("unreal.rect") == rect.value && block < sizes.size() && corner < BLOCK / 4) {
        sample(block);
        if (corner * 4 < sizes[block]) {
          located = policy::UnrealViewRegion(row.data() + block * BLOCK + corner * 4,
              (std::min)(20u, sizes[block] - corner * 4), offer.color.width, offer.color.height, offer.region);
        }
      }
      if (!located || !dimensions_.direct) {
        auto viewport_source = located ? block : UINT32_MAX;
        for (uint32_t i = 0; i < sizes.size() && !offer.region.part; ++i) {
          sample(i);
          if (sizes[i] && policy::UnrealViewRegion(row.data() + i * BLOCK, sizes[i],
                                                  offer.color.width, offer.color.height, offer.region)) viewport_source = i;
        }
        // An earlier full-size view can precede the scene subrectangle.
        // Keep the final winner's location, never the measured extents.
        if (viewport_source != UINT32_MAX && dimensions_.key.layout && !dimensions_.reported) {
          const auto* values = row.data() + viewport_source * BLOCK;
          for (uint32_t j = 0; j + 12 <= sizes[viewport_source]; j += 4) {
            if (values[j + 4] != offer.region.width || values[j + 5] != offer.region.height) continue;
            policy::SceneRegion check{};
            if (policy::UnrealViewRegion(values + j, (std::min)(20u, sizes[viewport_source] - j),
                                         offer.color.width, offer.color.height, check)) {
              dimensions_.Found("unreal.rect", viewport_source, j / 4);
              break;
            }
          }
        }
      }
    };
    if constexpr (requires { targets->program; offer.counter; }) {
      if (!deferred && targets && targets->program) {
        targets->Read(&offer, [&](uint32_t i) -> std::span<const float> {
          if (i >= sizes.size() || i >= sources) return {};
          sample(i);
          return row.subspan(i * BLOCK, sizes[i]);
        }, find_region, consecutive && projection_ ? &*projection_ : nullptr);
        if (consecutive && counter_ && offer.counter && *counter_ + 1 != *offer.counter) {
          offer.reset = true;
          offer.clip_to_previous.reset();
        }
        counter_ = offer.counter;
        if (offer.world_to_clip && targets->program->Get(database::Field::CAMERA).value == "vp") {
          projection_ = offer.world_to_clip;
        } else {
          projection_.reset();
        }
        if (offer.phase || offer.reset) {
          known_ = {};
          count_ = next_ = 0;
        }
        if (offer.phase || guides) return;
      } else {
        counter_.reset();
        projection_.reset();
        find_region();
      }
    } else {
      find_region();
    }
    const auto width = offer.region.width, height = offer.region.height;
    if (jitter_.direct && periodic_.found && width && height) {
      const auto index = periodic_.index;
      const auto source = index / BLOCK;
      sample(source);
      if (index % BLOCK + 1 < sizes[source]) {
        const auto unit = std::string_view(periodic_.unit);
        const float scale = (unit == "clip" ? .5f : 1.f);
        periodic_.scaleX = (unit == "pixels" ? 1.f : width * scale);
        periodic_.scaleY = (unit == "pixels" ? 1.f : height * scale);
        const float x = row[index] * periodic_.scaleX, y = row[index + 1] * periodic_.scaleY;
        if (std::abs(x) < 1.f && std::abs(y) < 1.f) {
          if (deferred) {
            if (width != width_ || height != height_) {
              count_ = next_ = 0;
              width_ = width;
              height_ = height;
              rows_[index] = row[index];
              rows_[index + 1] = row[index + 1];
            }
            known_ = periodic_;
            recorded_[next_] = offer.frame;
            next_ = (next_ + 1) % FRAMES;
            count_ = (std::min)(count_ + 1, FRAMES);
          } else {
            offer.jitter_x = x;
            offer.jitter_y = y;
            offer.phase = true;
          }
          return;
        }
        database::Record(jitter_.key, jitter_.recipe, database::Evidence::CONTRADICTION);
        jitter_.direct = false;
        jitter_.reported = false;
        periodic_ = {};
      }
      // A missing buffer is not evidence against the previous layout.
      known_ = prior_ = {};
      count_ = 0;
    }
    // UE's view is an immediate measurement only when read at this
    // dispatch. Older GPU rows train the periodic finder exclusively.
    const auto& view_site = jitter_.recipe;
    const auto block = view_site.words[0], projection = view_site.words[1];
    if (!deferred && view_site.count == 2 && std::string_view("unreal") == view_site.value
        && block < sizes.size() && projection <= BLOCK / 4 - 8) {
      sample(block);
      if ((projection + 8) * 4 <= sizes[block]) {
        const auto view = policy::ReadUnrealView(row.data() + block * BLOCK + projection * 4, 32, width, height,
            {.found = true, .projection = 0, .withoutOffset = true});
        if (view.found) {
          offer.phase = true;
          offer.jitter_x = view.pixelsX;
          offer.jitter_y = view.pixelsY;
          count_ = next_ = 0;
          known_ = {};
          jitter_.Found("unreal", block, projection);
          return;
        }
      }
    }
    for (uint32_t i = 0; i < sizes.size(); ++i) {
      sample(i);
      std::ranges::fill(row.subspan(i * BLOCK + sizes[i], BLOCK - sizes[i]), std::numeric_limits<float>::quiet_NaN());
      if (deferred) continue;
      if (!sizes[i]) continue;
      const auto view = policy::ReadUnrealView(row.data() + i * BLOCK, sizes[i], width, height);
      if (!view.found) continue;
      jitter_.Found("unreal", i, static_cast<uint32_t>(view.projection));
      offer.phase = true;
      offer.jitter_x = view.pixelsX;
      offer.jitter_y = view.pixelsY;
      count_ = next_ = 0;
      known_ = {};
      return;
    }
    if (width_ != width || height_ != height || (!count_ && next_)) {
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
    jitter_.Found(known_.unit, known_.index / BLOCK, known_.index % BLOCK, known_.period);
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
    if constexpr (requires { current.shader_layout; current.api; }) {
      if (jitter_.key.layout && (jitter_.key.layout != database::Layout({current.shader_layout, current.unreadable.size(), true})
          || jitter_.key.format != static_cast<uint32_t>(current.color.format) || jitter_.key.api != current.api)) return {};
    }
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
