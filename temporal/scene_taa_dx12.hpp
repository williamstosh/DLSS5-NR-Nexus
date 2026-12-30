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
#include "scene_motion_encoding.hpp"
#include "scene_program_dx12.hpp"
#include "scene_taa_sampling.hpp"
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
  static constexpr auto api = database::Api::DX12;
  Binding color, motion, depth, output;
  policy::SceneRegion region;
  uint64_t frame = 0, generation = 0, shape = 0;
  graph::Id pipeline = 0;
  std::optional<bool> reversed;
  float jitter_x = 0, jitter_y = 0;
  bool phase = false, replaceable = false, auxiliary = false;
  Family family = Family::eNone;
  std::array<ConstantWindow, 4> unreadable{};
  uint64_t shader_layout = 0;
  MotionEncoding motion_encoding;
  std::optional<std::array<float, 11>> clip_to_previous;
  std::optional<uint32_t> counter;
  bool reset = false;
  bool guides_only = false;
  // Unjittered, column-vector transform in the game's original depth space.
  std::optional<std::array<double, 16>> world_to_clip;
};

inline bool GuideShader(const shader_dx12::Targets& targets) noexcept {
  using database::Field;
  const auto& program = targets.program;
  return program && !program->pass.starts_with("fsr2") && (targets.Temporal()
      || program->Get(Field::DEPTH).Direct() || program->Get(Field::MOTION).Direct()
      || program->Get(Field::CAMERA).Direct());
}

// Dilation and scene passes have no TAA history or replaceable output.
// An actual write links this draw to the display graph. It is not a
// declaration that the write itself contains scene colour.
inline const Binding* LinkedWrite(const Pass& pass) noexcept {
  const auto& targets = *pass.targets;
  if (targets.program->Get(database::Field::PASS).Direct()) {
    if (targets.output >= pass.writes.size()) return nullptr;
    const auto& output = pass.writes[targets.output];
    return output.resource && output.whole && policy::PictureFormat(output.format) ? &output : nullptr;
  }
  const Binding* best = nullptr;
  for (const auto& output : pass.writes) {
    if (output.resource && output.whole && (!best || uint64_t{output.width} * output.height > uint64_t{best->width} * best->height)) {
      best = &output;
    }
  }
  return best;
}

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
  enum class Role : uint8_t { OTHER, COLOR, HISTORY };
  uint32_t order = 0;
  policy::WindowVotes views;
  bool depth = false;
  uint64_t allocation = 0;
  Role role = Role::OTHER;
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

  void Write(graph::Id image, uint64_t window = 0, bool depth = false, uint64_t allocation = 0,
             Production::Role role = Production::Role::OTHER) {
    if (!image) return;
    auto& target = produced[image];
    target.order = ++order;
    target.allocation = allocation;
    target.role = role;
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
      target.role = from->second.role;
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
      item.role = writes.role;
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
    using database::Field;
    const bool tsr_relay = pass.TsrIntermediate() || (pass.targets && pass.targets->program
        && pass.targets->program->pass == "tsr-resolve" && pass.targets->history < rc
        && pass.targets->program->Get(Field::HISTORY).Direct());
    const auto* targets = (pass.targets && (tsr_relay || GuideShader(*pass.targets)) ? pass.targets : nullptr);
    const bool secondary = targets && !targets->Temporal();
    const auto bound = [&](uint32_t i) {
      return i < rc && pass.reads[i].resource && pass.reads[i].whole && !pass.reads[i].simultaneous;
    };
    uint32_t m = rc, d = rc, rank = 0, hinted_motion = rc, hinted_depth = rc;
    MotionEncoding encoding;
    const auto* slots = pass.targets;
    const bool fixed_motion = targets && bound(targets->motion) && targets->program->Get(Field::MOTION).Direct();
    if (slots && slots->program && bound(slots->motion)) {
      const auto& site = slots->program->Get(Field::MOTION);
      encoding = ParseMotionEncoding(site.value, site.Direct());
      if (encoding.Supported(pass.reads[slots->motion].format)) {
        if (fixed_motion) m = slots->motion;
        else if (site.state == database::State::LEARNING) hinted_motion = slots->motion;
      }
    }
    if (slots && slots->program && bound(slots->depth)) {
      const auto& site = slots->program->Get(Field::DEPTH);
      if (targets && site.Direct()) d = slots->depth;
      else if (site.state == database::State::LEARNING) hinted_depth = slots->depth;
    }
    const bool located_motion = m < rc, located_depth = d < rc;
    const bool fixed_color = targets && bound(targets->color)
        && targets->program->Get(Field::COLOR).Direct() && policy::PictureFormat(pass.reads[targets->color].format);
    const bool fixed_output = targets && targets->output < wc && targets->program->Get(Field::PASS).Direct()
        && policy::PictureFormat(pass.writes[targets->output].format);
    const bool fixed_history = targets && bound(targets->history) && targets->program->Get(Field::HISTORY).Direct();
    using Role = Production::Role;
    uint32_t previous_history = rc, relay = rc;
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
      if (history && targets && !secondary && bound(i) && old->second.role == Role::HISTORY) {
        previous_history = previous_history == rc ? i : UINT32_MAX;
      }
      if (tsr_relay && made && bound(i) && (!image.allocation || !made->allocation || image.allocation == made->allocation)
          && ((fixed_color && targets->color == i && made->role == Role::COLOR)
              || (fixed_history && targets->history == i && made->role == Role::HISTORY))) relay = i;
      if (secondary || !image.whole || !made || (located_depth && located_motion)) continue;
      if (targets && ((fixed_motion && i == targets->motion) || (located_depth && i == targets->depth)
          || (fixed_history && i == targets->history) || (fixed_color && i == targets->color))) continue;
      // Hints break ties after the existing current-write, depth/format
      // and display checks. A guessed slot never displaces a proven view.
      if (image.depth_target || made->depth) {
        if (located_depth) continue;
        if (d == rc || discovery_.Depth() == id) {
          d = i;
        } else if (discovery_.Depth() != reads[d].id) {
          const bool comparable = (i == hinted_depth || d == hinted_depth) && image.format == reads[d].format
              && image.width == reads[d].width && image.height == reads[d].height;
          if (comparable ? i == hinted_depth : order > reads[d].order) d = i;
        }
        continue;
      }
      if (located_motion) continue;
      const auto score = policy::VelocityRank(image.format);
      if (score && (score > rank || discovery_.MotionFits(id) || (i == hinted_motion && score == rank
                    && image.width == reads[m].width && image.height == reads[m].height))) {
        m = i;
        rank = discovery_.MotionFits(id) ? UINT32_MAX : score;
      }
    }
    if (m < rc) reads[m].vectors = true;
    if (fixed_history && reads[targets->history].drawnBefore) previous_history = targets->history;
    if (previous_history < rc) {
      for (uint32_t i = 0; i < rc; ++i) {
        if (i != previous_history) reads[i].drawnBefore = false;
      }
    }
    for (uint32_t i = 0; i < wc; ++i) {
      const auto& image = pass.writes[i];
      writes[i] = {Identity(image.resource), image.width, image.height, image.format};
    }
    auto edge = graph::Describe(!pass.pixel, pipeline, reads.data(), rc, writes.data(), wc);
    if (secondary) edge.temporal = false;
    if (relay < rc && !located_motion && !located_depth) {
      // The current update reads the composited colour, or the final
      // resolve reads the history just written by the update. Unrelated
      // history SRVs beside that exact resource do not own this edge.
      edge.reads = 0;
      edge.historical = 0;
      edge.Read(reads[relay].id);
    }
    if (targets) {
      const auto index = [](const auto& ids, uint32_t count, graph::Id id) {
        return static_cast<uint8_t>(std::find(ids, ids + count, id) - ids);
      };
      if (located_motion) {
        edge.directedMotion = index(edge.read, edge.reads, reads[m].id);
      }
      if (located_depth) {
        edge.directedDepth = index(edge.read, edge.reads, reads[d].id);
      }
      if (fixed_output) edge.directedOutput = index(edge.write, edge.writes, writes[targets->output].id);
      edge.shape = graph::Mix(edge.shape, targets->program->layout);
    }
    list.trace.Record(edge);
    for (uint32_t i = 0; i < wc; ++i) {
      auto role = Role::OTHER;
      if (targets && pass.Producer(i) && policy::PictureFormat(writes[i].format)) {
        if (i == targets->next_history) role = Role::HISTORY;
        else if (i == targets->next_color) role = Role::COLOR;
      }
      list.Write(writes[i].id, 0, false, pass.writes[i].allocation, role);
    }
    const bool direct_m = edge.directedMotion < edge.reads, direct_d = edge.directedDepth < edge.reads;
    const auto candidate_motion = [&] {
      list.Candidate({reads[m].id, reads[m].id, true, 1, policy::VelocityRank(MotionReadingFormat(reads[m].format))});
    };
    if (direct_m) candidate_motion();
    if (direct_d) list.Candidate({reads[d].id, reads[d].id, false, 1});
    const auto guides = [&]() -> std::optional<Offer> {
      if (!targets || !pipeline || edge.clipped) return {};
      const bool use_m = direct_m && discovery_.last.directedMotion == reads[m].id;
      const bool use_d = direct_d && discovery_.last.directedDepth == reads[d].id;
      if (!use_m && !use_d) return {};
      const auto* output = LinkedWrite(pass);
      if (!output) return {};
      const auto& scene = pass.reads[fixed_color ? targets->color : use_m ? m : d];
      Offer offer{.output = *output, .region = {scene.width, scene.height}, .frame = frame_,
                  .generation = generation_, .shape = edge.shape, .pipeline = pipeline,
                  .family = family_, .guides_only = true};
      if (fixed_color) offer.color = scene;
      else offer.color = {.width = scene.width, .height = scene.height};
      if (use_m) {
        offer.motion = pass.reads[m];
        offer.motion_encoding = encoding;
      }
      if (use_d) offer.depth = pass.reads[d];
      return offer;
    };
    if (!edge.temporal) return guides();
    uint32_t color = rc;
    if (fixed_color && reads[targets->color].drawn && fixed_output
        && reads[targets->color].id != writes[targets->output].id) {
      color = targets->color;
    } else {
      if (m == rc) return guides();
      const auto& velocity = reads[m];
      const auto verdict = policy::JudgeComputeEffect(reads.data(), rc, writes.data(), wc, velocity.width, velocity.height);
      if (verdict.effect != policy::GameEffect::eTemporalAa || verdict.picture < 0) return guides();
      color = (fixed_color && reads[targets->color].drawn ? targets->color : static_cast<uint32_t>(verdict.picture));
    }
    if (m < rc && !direct_m) candidate_motion();
    if (d < rc && !direct_d) list.Candidate({reads[d].id, reads[d].id, false, 1});
    const auto slot = (fixed_output ? targets->output : discovery_.last.displayedSlot);
    const auto shape = (fixed_output ? discovery_.last.shape : discovery_.Layout());
    if (!pipeline || pipeline != discovery_.last.pipeline || edge.shape != shape || edge.clipped
        || slot >= wc || !discovery_.last.outputs.Feeds(edge)) return guides();

    const auto& picture = reads[color];
    const auto& output = pass.writes[slot];
    const auto placement = policy::PlaceTaaOutputs(picture, &writes[slot], &output.whole, 1,
                                                   pass.groups_x, pass.groups_y, pass.threads);
    Offer offer{.color = pass.reads[color], .output = output,
                .region = {picture.width, picture.height}, .frame = frame_, .generation = generation_,
                .shape = edge.shape, .pipeline = pipeline};
    if (m < rc) {
      offer.motion = pass.reads[m];
      if (located_motion) offer.motion_encoding = encoding;
    }
    if (d < rc) {
      offer.depth = pass.reads[d];
      if (const auto* depth = find(reads[d].id)) {
        offer.region = depth->views.Resolve(offer.depth.width, offer.depth.height);
        if (!offer.region.part) offer.region = {picture.width, picture.height};
      }
    }
    offer.replaceable = !pass.pixel && placement.dlss >= 0 && pass.groups_z == 1 && offer.color.whole && !output.simultaneous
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

using Sampling = taa::Sampling<Offer>;

// A VS register belongs to the draw's DSV, never to an unrelated TAA
// viewport or to the identically numbered register in the pixel shader.
inline void ReadVertex(const shader_dx12::Targets& targets, uint32_t width, uint32_t height,
                       std::span<const float> values, auto use) {
  if (!width || !height || values.empty() || !targets.vertex_program || targets.vertex_camera == UINT32_MAX) return;
  // The depth owner supplies its real viewport. Applying the shader's
  // render fraction again would shrink a dynamic-resolution view twice.
  Offer offer{.color = {.width = width, .height = height}, .region = {width, height, true}};
  targets.Read(&offer, [&](uint32_t) { return values; }, [] {});
  if (offer.world_to_clip) use(*offer.world_to_clip, offer.phase, offer.jitter_x, offer.jitter_y);
}

// Bridge has no replacement or timing prediction at this point. Export
// only what the original shader really bound, then let the submission
// receipt establish liveness, transitions and the displayed destination.
inline std::optional<fsr2_dx12::Match> SourceInputs(const Pass& pass, auto read) {
  using database::Field;
  if (!pass.targets || !GuideShader(*pass.targets)) return {};
  const auto& targets = *pass.targets;
  const auto* linked = LinkedWrite(pass);
  if (!linked) return {};
  const auto& output = *linked;
  const auto current = [&](uint32_t i, Field field) {
    if (i >= pass.reads.size() || !targets.program->Get(field).Direct()) return Binding{};
    const auto& view = pass.reads[i];
    return (view.resource && view.resource != output.resource && view.whole && !view.simultaneous ? view : Binding{});
  };
  fsr2_dx12::Match match{.color = current(targets.color, Field::COLOR),
                        .depth = current(targets.depth, Field::DEPTH),
                        .motion = current(targets.motion, Field::MOTION), .output = output,
                        .temporal = true, .guides_only = !targets.Temporal(), .layout = targets.program->layout};
  if (match.motion.resource) {
    match.motion_encoding = ParseMotionEncoding(targets.program->Get(Field::MOTION).value, true);
    if (!match.motion_encoding.Supported(match.motion.format)) match.motion = {};
  }
  const auto& scene = match.color.resource ? match.color : match.depth.resource ? match.depth
                    : match.motion.resource ? match.motion : output;
  if (!scene.width || !scene.height) return {};
  Offer offer{.color = scene, .region = {scene.width, scene.height}};
  targets.Read(&offer, read, [] {});
  const auto& region = offer.region;
  for (auto* field : {&match.motion, &match.depth}) {
    if (!field->resource) continue;
    if (field->resource == match.color.resource || region.x + region.width > field->width
        || region.y + region.height > field->height) *field = {};
  }
  match.world_to_clip = offer.world_to_clip;
  if (!match.motion.resource && !match.depth.resource && !offer.phase && !offer.counter && !offer.reset
      && !match.world_to_clip) return {};
  match.phase = offer.phase;
  match.reset = offer.reset;
  match.x = region.x;
  match.y = region.y;
  auto& numbers = match.numbers;
  numbers.renderWidth = region.width;
  numbers.renderHeight = region.height;
  numbers.frame_index = offer.counter;
  numbers.jitterX = offer.jitter_x;
  numbers.jitterY = offer.jitter_y;
  return match;
}

}  // namespace renodx::addons::dlss5::scene_feed::taa_dx12
