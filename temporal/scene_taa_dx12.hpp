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
#include <unordered_map>
#include <vector>

#include "scene_fsr2_dx12.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"

namespace renodx::addons::dlss5::scene_feed::taa_dx12 {

namespace graph = ::scene_feed::graph;
namespace policy = ::scene_feed::live_policy;
using fsr2_dx12::Binding;
using fsr2_dx12::Pass;
using ::scene_feed::engine_motion::Family;

inline graph::Id Identity(ID3D12Resource* resource) noexcept {
  return reinterpret_cast<graph::Id>(resource);
}

struct ConstantWindow {
  uint64_t address = 0;
  uint32_t bytes = 0;
};

struct Offer {
  Binding color, motion, depth, output;
  policy::SceneRegion region;
  uint64_t frame = 0, generation = 0, shape = 0;
  graph::Id pipeline = 0;
  std::optional<bool> reversed;
  float jitter_x = 0, jitter_y = 0;
  bool phase = false, replaceable = false, auxiliary = false;
  Family family = Family::eNone;
  std::array<ConstantWindow, 4> unreadable{};
};

// Only an executed, displayed TAA can describe the game's own working
// resolution. A successful replacement is not required for this observation.
struct PassSize {
  uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
  bool depth = false;
};
struct RecordedSize {
  graph::Id pipeline, target;
  PassSize size;
};

struct Production {
  uint32_t order = 0;
  policy::WindowVotes views;
  bool depth = false;
  uint64_t allocation = 0;
};

// Recording may be abandoned, reset or submitted more than once. Only the
// executed lists contribute to the displayed path and to next frame's history.
struct Batch {
  graph::Trace trace;
  std::unordered_map<graph::Id, Production> produced;
  std::vector<graph::Candidate> candidates;
  std::vector<RecordedSize> sizes;
  bool drew_depth = false;
  uint32_t order = 0;

  void Reset() noexcept {
    trace.Reset();
    produced.clear();
    candidates.clear();
    sizes.clear();
    drew_depth = false;
    order = 0;
  }

  void Overwrite(graph::Id image) noexcept {
    const auto at = produced.find(image);
    if (at == produced.end()) return;
    graph::Step edge;
    edge.kind = graph::Kind::Clear;
    edge.Write(image);
    trace.Record(edge);
    at->second = {};
  }

  void Write(graph::Id image, uint64_t window = 0, bool depth = false, uint64_t allocation = 0) {
    if (!image) return;
    auto& target = produced[image];
    target.order = ++order;
    target.allocation = allocation;
    target.depth |= depth;
    drew_depth |= depth;
    if (window) target.views.Add(window, 1);
  }

  void Transfer(graph::Id destination, graph::Id source) {
    if (!destination || !source || destination == source) return;
    trace.Transfer(destination, source);
    Write(destination);
    if (const auto from = produced.find(source); from != produced.end()) {
      auto& target = produced[destination];
      target.depth = from->second.depth;
      target.views = from->second.views;
    }
  }

  void Candidate(const graph::Candidate& value) {
    for (auto& item : candidates) {
      if (item.resource == value.resource && item.motion == value.motion) {
        item.draws += value.draws;
        return;
      }
    }
    if (candidates.size() < graph::kFrontier) candidates.push_back(value);
  }
};

class DisplayPath {
  graph::Discovery discovery_;
  Batch submitted_;
  std::unordered_map<graph::Id, Production> previous_;
  uint64_t frame_ = 1, generation_ = 0;
  Family family_ = Family::eNone;

 public:
  void Begin(uint64_t generation) {
    if (generation_ == generation) return;
    generation_ = generation;
    family_ = Family::eNone;
    discovery_ = {};
    submitted_.Reset();
    previous_.clear();
    ++frame_;
  }

  void Submit(const Batch& recording) {
    discovery_.trace.Append(recording.trace);
    for (const auto& [image, writes] : recording.produced) {
      auto& item = submitted_.produced[image];
      if (!writes.order) {
        item = {};
        continue;
      }
      item.order = submitted_.order + writes.order;
      item.allocation = writes.allocation;
      item.depth = writes.depth;
      for (const auto& vote : writes.views.entries) {
        if (vote.draws) item.views.Add(vote.window, static_cast<uint32_t>(vote.draws));
      }
    }
    submitted_.order += recording.order;
    submitted_.drew_depth |= recording.drew_depth;
    submitted_.sizes.insert(submitted_.sizes.end(), recording.sizes.begin(), recording.sizes.end());
    for (const auto& candidate : recording.candidates) submitted_.Candidate(candidate);
  }

  bool Finish(graph::Id displayed, PassSize* size = nullptr) {
    if (size) *size = {};
    if (!displayed || !submitted_.produced.contains(displayed)) return false;
    discovery_.Finish(displayed, submitted_.candidates.data(), submitted_.candidates.size(), frame_++);
    if (size) {
      const auto& path = discovery_.last;
      for (const auto& item : submitted_.sizes) {
        if (item.pipeline == path.pipeline && path.outputs.Has(item.target)) *size = item.size;
      }
      size->depth |= submitted_.drew_depth;
    }
    previous_.swap(submitted_.produced);
    submitted_.Reset();
    return discovery_.last.pipeline != 0;
  }

  void SetFamily(Family family) noexcept { family_ = family; }

  // Same game PSO, role layout and the feedback texture of the last
  // displayed pass. Do not let an earlier denoiser replace the main image.
  std::optional<Offer> Observe(Batch& list, graph::Id pipeline, const Pass& pass) const {
    if (pass.writes.empty()) return {};
    std::array<policy::EffectRead, graph::kReads> reads{};
    std::array<policy::EffectWrite, graph::kWrites> writes{};
    if (pass.reads.size() > reads.size() || pass.writes.size() > writes.size()) return {};
    const auto rc = static_cast<uint32_t>(pass.reads.size());
    const auto wc = static_cast<uint32_t>(pass.writes.size());
    const auto find = [&](graph::Id id) -> const Production* {
      if (const auto at = list.produced.find(id); at != list.produced.end()) return at->second.order ? &at->second : nullptr;
      if (const auto at = submitted_.produced.find(id); at != submitted_.produced.end() && at->second.order) return &at->second;
      return nullptr;
    };
    uint32_t m = rc, d = rc, rank = 0;
    for (uint32_t i = 0; i < rc; ++i) {
      const auto& image = pass.reads[i];
      const auto id = Identity(image.resource);
      const auto* made = find(id);
      const auto order = made ? made->order + (list.produced.contains(id) ? submitted_.order : 0) : 0;
      // The same COM address may now belong to a different allocation.
      // Compare actual descriptor generations only when both are available.
      const auto old = previous_.find(id);
      const bool history = old != previous_.end() && old->second.order && !list.produced.contains(id)
          && !submitted_.produced.contains(id)
          && (!image.allocation || !old->second.allocation || image.allocation == old->second.allocation);
      reads[i] = {id, image.width, image.height, image.format, false, false, made != nullptr, history, order};
      if (!image.whole || !made) continue;
      if (image.depth_target || made->depth) {
        if (d == rc || discovery_.Depth() == id || (discovery_.Depth() != reads[d].id && order > reads[d].order)) d = i;
        continue;
      }
      const auto score = policy::VelocityRank(image.format);
      if (score && (score > rank || discovery_.MotionFits(id))) {
        m = i;
        rank = discovery_.MotionFits(id) ? UINT32_MAX : score;
      }
    }
    if (m < rc) reads[m].vectors = true;
    for (uint32_t i = 0; i < wc; ++i) {
      const auto& image = pass.writes[i];
      writes[i] = {Identity(image.resource), image.width, image.height, image.format};
    }
    auto edge = graph::Describe(true, pipeline, reads.data(), rc, writes.data(), wc);
    list.trace.Record(edge);
    for (uint32_t i = 0; i < wc; ++i) list.Write(writes[i].id, 0, false, pass.writes[i].allocation);
    if (m == rc || !edge.temporal) return {};
    const auto& velocity = reads[m];
    const auto verdict = policy::JudgeComputeEffect(reads.data(), rc, writes.data(), wc, velocity.width, velocity.height);
    if (verdict.effect != policy::GameEffect::eTemporalAa || verdict.picture < 0) return {};
    list.Candidate({velocity.id, velocity.id, true, 1, policy::VelocityRank(velocity.format)});
    if (d < rc) list.Candidate({reads[d].id, reads[d].id, false, 1});
    const auto slot = discovery_.last.displayedSlot;
    if (!pipeline || pipeline != discovery_.last.pipeline || edge.shape != discovery_.Layout() || edge.clipped
        || slot >= wc || !discovery_.last.outputs.Feeds(edge)) return {};

    const auto& picture = reads[verdict.picture];
    const auto& output = pass.writes[slot];
    const auto placement = policy::PlaceTaaOutputs(picture, &writes[slot], &output.whole, 1,
                                                   pass.groups_x, pass.groups_y, pass.threads);
    Offer offer{.color = pass.reads[verdict.picture], .motion = pass.reads[m], .output = output,
                .region = {picture.width, picture.height}, .frame = frame_, .generation = generation_,
                .shape = edge.shape, .pipeline = pipeline};
    if (d < rc) {
      offer.depth = pass.reads[d];
      if (const auto* depth = find(reads[d].id)) {
        offer.region = depth->views.Resolve(offer.depth.width, offer.depth.height);
        if (!offer.region.part) offer.region = {picture.width, picture.height};
      }
    }
    offer.replaceable = placement.dlss >= 0 && pass.groups_z == 1 && offer.color.whole && !output.simultaneous
        && policy::CoversImage(pass.groups_x, pass.groups_y, output.width, output.height, pass.threads);
    // Keep auxiliary histories, counters and reduced outputs exactly as the
    // game wrote them, including buffer UAVs with no corresponding texture.
    offer.auxiliary = wc > 1 || pass.unknown_writes;
    offer.family = family_;
    list.sizes.push_back({pipeline, Identity(output.resource),
        {offer.region.width, offer.region.height, output.width, output.height, d < rc}});
    return offer;
  }
};

// Use the original 4 x 1024-float pass layout and 160-frame finder. A UE view
// provides the current raster offset immediately, even during calibration.
class Sampling {
  static constexpr uint32_t BLOCK = 1024, STRIDE = 4 * BLOCK, FRAMES = 160;
  std::unique_ptr<float[]> rows_;
  uint64_t last_ = 0, generation_ = 0, shape_ = 0;
  graph::Id pipeline_ = 0;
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

}  // namespace renodx::addons::dlss5::scene_feed::taa_dx12
