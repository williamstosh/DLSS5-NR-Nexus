/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker's live_d3d11.cpp (CloseStats and GameEffectDraw).
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"
#include "capture.hpp"
#include "scene_feedback.hpp"
#include "scene_legacy_draw.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

namespace trace = ::scene_feed::graph;
namespace policy = ::scene_feed::live_policy;

// No handles are retained by the upstream graph. A later upload, clear
// or draw retires only the matching version, even when another slot of
// the same texture is still live. Saved versions remain addressable by id.
class Graph {
  struct Write {
    Surface image;
    uint32_t draws = 0, order = 0, rank = 0;
    bool valid = false, made = false;
    std::optional<bool> reversed, next_direction;
    uint32_t sampled = 0;
    policy::WindowVotes windows;
  };
  struct Match {
    Pass pass;
    std::array<Surface, trace::kWrites> outputs{};
    uint32_t count = 0;
  };
  using Table = std::unordered_map<uint64_t, Write>;
  Table current_, previous_;
  std::vector<Match> matches_;
  trace::Discovery scene_;
  policy::DepthPicker depth_, motion_;
  policy::DepthTurns turns_;
  uint64_t turn_ = 0;
  uint64_t sequence_ = 0, motion_report_ = 0, depth_report_ = 0;
  // Only graph ids survive into the next interval, never borrowed views.
  std::array<trace::Candidate, trace::kFrontier> pool_{};
  size_t count_ = 0;
  struct Keys {
    uint64_t motion = 0, depth = 0;
  } primary_, probe_;
  struct Attachment {
    uint64_t id, signature;
    uint32_t slot, format;

    bool Matches(const database::Recipe& recipe) const noexcept {
      return recipe.count == 4 && recipe.words[0] == slot && recipe.words[1] == format
          && recipe.words[2] == static_cast<uint32_t>(signature) && recipe.words[3] == (signature >> 32)
          && !std::memcmp(recipe.value, "attachment", sizeof("attachment"));
    }

    database::Recipe Recipe() const noexcept {
      database::Recipe recipe;
      recipe.Set("attachment");
      recipe.words = {slot, format, static_cast<uint32_t>(signature), static_cast<uint32_t>(signature >> 32)};
      recipe.count = 4;
      return recipe;
    }
  };
  struct Selection {
    database::Key key;
    database::Reading reading;
    uint64_t located = 0, proven = 0;
    // A recovered mailbox can describe an earlier picture, including its
    // alternative. Never credit a recycled allocation or the current pick.
    struct Sent {
      uint64_t sequence = 0;
      Attachment main{}, alternate{};
    };
    std::array<Sent, 2 * SLOT_COUNT> sent{};

    void Observe(uint64_t sequence, uint64_t accepted, uint64_t rejected = 0, uint64_t other = 0) noexcept {
      const auto& frame = sent[sequence % sent.size()];
      if (frame.sequence != sequence) return;
      for (const auto& item : {frame.main, frame.alternate}) {
        if (!item.id) continue;
        if (item.id == accepted) {
          if (proven != item.signature) {
            if (reading.Direct() && !item.Matches(reading.recipe)) {
              // A later visual comparison takes precedence over the stored choice.
              reading = {};
            }
            database::Record(key, item.Recipe(), database::Evidence::PROVEN);
            proven = item.signature;
          }
        } else if (item.id == rejected || item.id == other) {
          if (proven == item.signature || located == item.signature || item.Matches(reading.recipe)) {
            database::Record(key, item.Recipe(), database::Evidence::CONTRADICTION);
            if (proven == item.signature) proven = 0;
            if (located == item.signature) located = 0;
            if (item.Matches(reading.recipe)) reading = {};
          }
        }
      }
    }
  } motion_selection_, depth_selection_;
  uint32_t width_ = 0, height_ = 0;
  Demand demand_;

  static const Write* Find(const Table& table, uint64_t id) noexcept {
    const auto it = table.find(id);
    return it != table.end() && it->second.valid ? &it->second : nullptr;
  }

  static void Retire(Surface& image) noexcept {
    image.resource = {};
    image.view = {};
  }

  void Verify(Surface& image, uint32_t order) const noexcept {
    if (!image.id) return;
    const auto it = current_.find(image.id);
    if (it != current_.end() && (!it->second.valid || it->second.order > order)) Retire(image);
  }

  bool Sized(const Surface& image) const noexcept {
    return image && policy::SceneSized(image.width, image.height, width_, height_);
  }

  void Written(Surface image, const Draw& draw, bool made, uint64_t shape) {
    auto& write = current_[image.id];
    const auto& view = draw.viewport;
    // Keep viewport origin and extent independent of allocation size.
    // Geometry may end with a small late inset. Prefer the surviving
    // viewport's accumulated draw evidence to the last bound viewport.
    if (!write.valid) write.windows = {};
    write.windows.Add(policy::WindowVotes::Pack(view.x, view.y, view.width, view.height), 1);
    const auto part = write.windows.total >= policy::kMinSceneDraws
        ? write.windows.Resolve(image.width, image.height)
        : policy::RegionOf(view.x, view.y, view.width, view.height, image.width, image.height, true);
    if (part.part) {
      image.x = part.x;
      image.y = part.y;
      image.width = part.width;
      image.height = part.height;
    }
    if (image.depth) {
      if (write.next_direction) write.reversed = std::exchange(write.next_direction, {});
      else if (draw.reversed) write.reversed = draw.reversed;
    }
    if (shape) image.writer = trace::Mix(shape, image.slot);
    write.image = image;
    write.valid = true;
    write.order = draw.order;
    write.made = made;
    write.rank = image.depth ? 0u : policy::VelocityRank(Dxgi(image.format));
    ++write.draws;
  }

  static Surface Sampled(const Surface& binding, const Write& write) noexcept {
    auto image = write.image;
    image.slot = binding.slot;
    image.view = binding.view;
    if (!image.depth) image.format = binding.format;
    return image;
  }

  bool KnownDepth(uint64_t id) const noexcept {
    return id && (id == primary_.depth || id == probe_.depth || id == scene_.Depth() || id == depth_.Main() || id == turn_);
  }

  bool KnownMotion(uint64_t id) const noexcept {
    return id && (id == primary_.motion || id == probe_.motion || scene_.MotionFits(id) || id == motion_.Main());
  }

  Keys Alternatives() const noexcept {
    return {demand_.motion && !scene_.last.directedMotion
                ? scene_.Alternative(pool_.data(), count_, true, primary_.motion, sequence_) : 0,
            demand_.depth && !scene_.last.directedDepth
                ? scene_.Alternative(pool_.data(), count_, false, primary_.depth, sequence_) : 0};
  }

  void Observe(const MotionFeedback& report, uint64_t sequence, uint64_t direct_motion) noexcept {
    // Only the owning mailbox returns a verdict. Age it from the source
    // picture it describes, not from the frame which recovered the slot.
    if (!report.sequence || report.sequence >= sequence) return;
    if (report.accepted_depth && report.sequence > depth_report_) {
      depth_report_ = report.sequence;
      depth_selection_.Observe(report.sequence, report.accepted_depth);
      scene_.feedback.Depth(report.accepted_depth, report.sequence);
    }
    if (report.sequence <= motion_report_) return;
    if (report.key || report.other_rejected || report.accepted_motion) {
      motion_report_ = report.sequence;
      const auto measured = report.accepted_motion == direct_motion ? 0 : report.accepted_motion;
      motion_selection_.Observe(report.sequence, measured, report.key, report.other_rejected);
      for (const auto key : {report.key, report.other_rejected}) {
        if (!key) continue;
        scene_.feedback.Observe(key, false, report.sequence);
        if (scene_.feedback.Rejected(key, sequence)) motion_.Forget(key);
      }
      if (report.accepted_motion) scene_.feedback.Observe(report.accepted_motion, true, report.sequence);
    }
    if (report.standing_motion) scene_.Stands(report.standing_motion, report.sequence);
  }

 public:
  void Begin(uint64_t sequence, uint32_t width, uint32_t height, Demand demand,
             const MotionFeedback& report = {}, uint64_t direct_motion = 0) {
    const bool restart = !sequence_ || sequence <= sequence_ || width != width_ || height != height_;
    if (restart || sequence != sequence_ + 1) {
      const auto feedback = scene_.feedback;
      scene_ = {};
      // A skipped color breaks history, not the identity of live allocations.
      if (!restart) scene_.feedback = feedback;
      else {
        motion_report_ = depth_report_ = (sequence ? sequence - 1 : 0);
        motion_selection_ = {};
        depth_selection_ = {};
      }
      primary_ = {};
      count_ = 0;
      turns_ = {};
      depth_ = {};
      motion_ = {};
      turn_ = 0;
      current_.clear();
    }
    Observe(report, sequence, direct_motion);
    previous_.swap(current_);
    current_.clear();
    matches_.clear();
    sequence_ = sequence;
    width_ = width;
    height_ = height;
    demand_ = demand;
    // At a destructive write the displayed walk is not complete yet.
    // Predict at most one probe per field from the preceding pool, then
    // reselect against this frame's actual output at Finish.
    probe_ = Alternatives();
  }

  void Destroy(api::resource resource) noexcept {
    for (auto* table : {&current_, &previous_}) {
      for (auto& [id, write] : *table) {
        if (write.image.resource.handle != resource.handle) continue;
        depth_.Forget(id);
        motion_.Forget(id);
        write.valid = false;
        Retire(write.image);
      }
    }
    for (auto& entry : matches_) {
      auto& pass = entry.pass;
      for (auto* image : {&pass.color, &pass.depth, &pass.motion, &pass.history, &pass.output}) {
        if (image->resource.handle == resource.handle) Retire(*image);
      }
      for (auto& image : entry.outputs) if (image.resource.handle == resource.handle) Retire(image);
    }
  }

  void ReleaseView(api::resource_view view) noexcept {
    const auto release = [&](Surface& image) {
      if (image.view.handle == view.handle) image.view = {};
    };
    for (auto& [id, write] : current_) release(write.image);
    for (auto& entry : matches_) {
      auto& pass = entry.pass;
      for (auto* image : {&pass.color, &pass.depth, &pass.motion, &pass.history, &pass.output}) release(*image);
      for (auto& image : entry.outputs) release(image);
    }
  }

  void Clear(const Surface& target, const float* depth, bool full, uint32_t order) {
    if (!Sized(target)) return;
    trace::Step step;
    step.kind = trace::Kind::Clear;
    step.preserves = !full;
    step.Write(static_cast<trace::Id>(target.id));
    scene_.trace.Record(step);
    auto& write = current_[target.id];
    write.valid = false;
    write.order = order;
    if (!write.draws) write.image = target;
    if (depth && full) write.next_direction = scene_depth::FromClear(*depth, write.next_direction);
  }

  void Transfer(const Surface& dst, const Surface& src, bool resolve, bool full, uint32_t order) {
    if (!Sized(dst)) return;
    trace::Step step;
    step.kind = resolve ? trace::Kind::Resolve : trace::Kind::Copy;
    step.preserves = !full;
    step.Read(static_cast<trace::Id>(src.id));
    step.Write(static_cast<trace::Id>(dst.id));
    scene_.trace.Record(step);
    auto& write = current_[dst.id];
    const auto* input = Find(current_, src.id);
    write.order = order;
    write.next_direction.reset();
    // A saved pre-overwrite read is still a valid version for this
    // frame. A later upload of unrelated content is not that version.
    if (write.sampled && (!full || !input || !input->draws)) {
      write.valid = false;
      return;
    }
    write.windows = {};
    write.sampled = 0;
    write.valid = true;
    write.image = dst;
    if (full && input) write.image.writer = input->image.writer;
    write.draws = full && input ? input->draws : 0;
    write.rank = full && input && input->rank ? policy::VelocityRank(Dxgi(dst.format)) : 0;
    write.made = input && input->made;
    write.reversed = input ? input->reversed : std::nullopt;
    if (input && input->image.depth) write.image.depth = true;
    if (full && input && src.width == dst.width && src.height == dst.height) {
      write.image.x = input->image.x;
      write.image.y = input->image.y;
      write.image.width = input->image.width;
      write.image.height = input->image.height;
    }
  }

  Pass Record(const Draw& draw) {
    Pass candidate;
    if (!demand_.Any() || draw.sequence != sequence_) return candidate;
    policy::EffectRead reads[trace::kReads];
    policy::EffectWrite writes[trace::kWrites];
    const Surface* read[trace::kReads];
    const Surface* output[trace::kWrites];
    uint32_t rc = 0, wc = 0;
    bool clipped = false;
    for (const auto& target : draw.colors) {
      if (!Sized(target) || (!target.slot && !draw.color_mask)) continue;
      if (wc == trace::kWrites) {
        clipped = true;
        break;
      }
      output[wc] = &target;
      writes[wc++] = {static_cast<trace::Id>(target.id), target.width, target.height, Dxgi(target.format)};
    }
    const bool depth = Sized(draw.depth);
    if (!wc && !(depth && draw.depth_write)) return candidate;
    bool multiple = false;
    uint32_t source_slot = 0;
    uint8_t direct_depth = trace::kReads, direct_motion = trace::kReads;
    for (const auto& input : draw.reads) {
      if (!Sized(input)) continue;
      const auto* current = Find(current_, input.id);
      const auto* prior = !current && !current_.contains(input.id) ? Find(previous_, input.id) : nullptr;
      if (!current && !prior) continue;
      uint32_t slot = 0;
      while (slot < rc && reads[slot].id != input.id) ++slot;
      if (slot < rc) continue;
      if (rc == trace::kReads) {
        clipped = true;
        break;
      }
      const auto format = Dxgi(input.format);
      const bool picture = current && input.id == draw.program.color && !current->image.depth;
      if (picture) candidate.color = Sampled(input, *current);
      const bool vectors = current && !picture && current->rank && policy::VelocityRank(format);
      if (vectors && !scene_.feedback.Rejected(input.id, sequence_)) {
        const bool directed = input.id == draw.program.motion;
        if (directed) direct_motion = static_cast<uint8_t>(rc);
        multiple = direct_motion == trace::kReads && candidate.motion.id != 0;
        const auto sampled = Sampled(input, *current);
        if (directed || !candidate.motion || (direct_motion == trace::kReads
            && (input.id == primary_.motion || (!primary_.motion && input.id == scene_.Motion())))) {
          source_slot = rc;
          candidate.motion = sampled;
        }
        if (input.id == probe_.motion) candidate.alternate_motion = {sampled, draw.order};
      }
      if (current && current->image.depth) {
        const bool directed = input.id == draw.program.depth;
        if (directed) direct_depth = static_cast<uint8_t>(rc);
        const auto sampled = Sampled(input, *current);
        if (directed || !candidate.depth || (direct_depth == trace::kReads
            && (input.id == primary_.depth || (!primary_.depth && input.id == scene_.Depth())))) {
          if (!candidate.motion) source_slot = rc;
          candidate.depth = sampled;
          candidate.reversed = current->reversed;
        }
        if (input.id == probe_.depth) candidate.alternate_depth = {sampled, draw.order, current->reversed};
      }
      read[rc] = &input;
      reads[rc++] = {.id = static_cast<trace::Id>(input.id), .width = input.width, .height = input.height,
                     .format = format, .vectors = vectors, .made = current && current->made,
                     .drawn = current != nullptr, .drawnBefore = prior != nullptr, .order = current ? current->order : 0};
    }
    auto step = trace::Describe(draw.compute, static_cast<trace::Id>(draw.pipeline), reads, rc, writes, wc, !draw.compute);
    // The read array is already deduplicated by subresource. The walk,
    // not the shader match, establishes whether this draw reaches Present.
    step.directedDepth = direct_depth;
    step.directedMotion = direct_motion;
    step.clipped |= clipped;
    if (depth) {
      const auto id = static_cast<trace::Id>(draw.depth.id);
      if (draw.depth_write) {
        step.depth = id;
        step.Write(id);
      } else {
        step.Read(id);
      }
    }
    const auto& viewport = draw.viewport;
    const bool partial = wc && viewport.width > 0 && !draw.compute
        && (viewport.x != 0 || viewport.y != 0 || viewport.width < writes[0].width || viewport.height < writes[0].height);
    step.preserves = !draw.compute && (draw.depth_write || draw.blend || partial || draw.color_mask != 15
                                      || (draw.vertices > 6 && !step.temporal));
    if (step.preserves && !rc) step.kind = trace::Kind::Geometry;
    bool made = false;
    if (wc && (candidate.motion || candidate.depth)) {
      candidate.pipeline = draw.pipeline;
      candidate.layout = step.shape;
      candidate.order = draw.order;
      candidate.viewport = draw.viewport;
      candidate.depth_stable = direct_depth < rc || KnownDepth(candidate.depth.id);
      candidate.motion_stable = direct_motion < rc || KnownMotion(candidate.motion.id);
      if (direct_depth < rc) candidate.alternate_depth = {};
      if (direct_motion < rc) candidate.alternate_motion = {};
      const bool traced = scene_.Layout() == step.shape && scene_.last.pipeline == step.pipeline
                          && scene_.last.outputs.Feeds(step);
      const uint32_t target = traced && scene_.last.displayedSlot < wc ? scene_.last.displayedSlot : 0u;
      candidate.output = *output[target];
      // Upstream compares texture extents for pass identification.
      // Consumers receive the actual viewport, which can be smaller.
      const auto& source = reads[source_slot];
      auto verdict = draw.compute
          ? policy::JudgeComputeEffect(reads, rc, writes, wc, source.width, source.height)
          : policy::JudgePixelEffect(reads, rc, writes, wc, source.width, source.height, traced);
      if (!draw.compute && traced && policy::AsksDirect(verdict.effect, wc)) {
        const auto direct = policy::JudgeDirectEffect(reads, rc, writes, wc, static_cast<int>(target),
                                                      source.width, source.height);
        if (direct.effect == policy::GameEffect::eTemporalAa) verdict = direct;
      }
      made = verdict.makesFromVectors;
      if (!candidate.color && verdict.picture >= 0) {
        const auto& input = *read[verdict.picture];
        if (const auto* picture = Find(current_, input.id)) candidate.color = Sampled(input, *picture);
      }
      if (step.temporal && verdict.effect == policy::GameEffect::eTemporalAa && candidate.color && !multiple) {
        for (uint32_t i = 0; i < rc; ++i) {
          if (!reads[i].drawnBefore || !policy::PictureFormat(reads[i].format)
              || reads[i].width != writes[target].width || reads[i].height != writes[target].height) continue;
          if (reads[i].id == draw.program.history) {
            candidate.history = *read[i];
            break;
          }
          if (!candidate.history || scene_.last.outputs.Has(reads[i].id)) candidate.history = *read[i];
        }
        candidate.temporal = candidate.history && !step.other && !step.clipped;
        candidate.stable = candidate.temporal && traced && scene_.MotionFits(candidate.motion.id)
                           && scene_.last.outputs.Has(static_cast<trace::Id>(candidate.history.id));
      }
      const auto sampled = [&](const Surface& image, uint32_t& order, Probe& probe) {
        if (image) order = current_.at(image.id).sampled = draw.order;
        if (!probe.image) return;
        if (probe.image.id == image.id) {
          probe = {};
        } else {
          current_.at(probe.image.id).sampled = draw.order;
        }
      };
      sampled(candidate.motion, candidate.motion_order, candidate.alternate_motion);
      sampled(candidate.depth, candidate.depth_order, candidate.alternate_depth);
      if (candidate.temporal) {
        auto& entry = matches_.emplace_back();
        entry.pass = candidate;
        entry.pass.alternate_motion = entry.pass.alternate_depth = {};
        entry.count = wc;
        for (uint32_t i = 0; i < wc; ++i) entry.outputs[i] = *output[i];
      }
    }
    scene_.trace.Record(step);
    const auto shape = (step.clipped ? 0 : step.shape);
    for (uint32_t i = 0; i < wc; ++i) Written(*output[i], draw, made, shape);
    if (depth && draw.depth_write) Written(draw.depth, draw, false, shape);
    return candidate;
  }

  Pass BeforeWrite(const Surface& target, uint32_t order) {
    Pass result;
    const auto it = current_.find(target.id);
    if (it == current_.end() || !it->second.valid || !it->second.draws) return result;
    auto& write = it->second;
    if (write.image.depth && KnownDepth(target.id)) {
      result.depth = write.image;
      result.depth_stable = true;
      result.depth_order = order;
      result.reversed = write.reversed;
    } else if (write.rank && KnownMotion(target.id) && !scene_.feedback.Rejected(target.id, sequence_)) {
      result.motion = write.image;
      result.motion_stable = true;
      result.motion_order = order;
    }
    if (result.motion || result.depth) result.order = write.sampled = order;
    return result;
  }

  Pass Finish(const Surface& displayed) {
    std::array<policy::DepthUse, trace::kFrontier> depths, velocities;
    count_ = 0;
    size_t dc = 0, mc = 0;
    for (const auto& [id, write] : current_) {
      if (!write.draws || !(write.image.depth || write.rank)) continue;
      if (!write.image.depth && scene_.feedback.Rejected(id, sequence_)) continue;
      if (count_ == pool_.size()) {
        scene_.trace.Invalidate("candidate_capacity");
        break;
      }
      pool_[count_++] = {static_cast<trace::Id>(id), id, !write.image.depth, write.draws, write.rank};
      if (write.image.depth) {
        depths[dc++] = {id, write.draws, write.image.width, write.image.height};
      } else {
        // The velocity picker follows the same switching rule as depth,
        // with the upstream format rank in the high byte of the vote.
        velocities[mc++] = {id, (write.rank << 24) | (std::min)(write.draws, 0x00ffffffu)};
      }
    }
    const auto old_depth = depth_.Main(), old_motion = motion_.Main();
    scene_.Finish(static_cast<trace::Id>(displayed.id), pool_.data(), count_, sequence_);
    const auto& result = scene_.last;
    Pass out;
    if (result.pipeline) {
      for (const auto& match : matches_) {
        if (static_cast<trace::Id>(match.pass.pipeline) != result.pipeline || match.pass.layout != result.shape
            || match.pass.motion.id != result.passMotion || result.displayedSlot >= match.count) continue;
        out = match.pass;
        out.output = match.outputs[result.displayedSlot];
        Verify(out.output, out.order);
        Verify(out.color, out.order);
        Verify(out.history, out.order);
        Verify(out.depth, out.order);
        Verify(out.motion, out.order);
        break;
      }
    }
    const auto preferred = scene_.Preferred(false, sequence_);
    const auto next = turns_.Update(depths.data(), dc, preferred);
    const auto depth = turn_ && next && current_.contains(turn_) ? turn_ : depth_.Update(depths.data(), dc, preferred);
    turn_ = next;
    const auto motion = motion_.Update(velocities.data(), mc, scene_.Preferred(true, sequence_));
    const auto field = [&](uint64_t key) -> Probe {
      const auto it = current_.find(key);
      if (it == current_.end() || !it->second.draws) return {};
      const auto& write = it->second;
      Probe item{write.image, write.sampled, write.reversed, result.Linked(key)};
      if (!write.valid) Retire(item.image);
      return item;
    };
    const auto select = [&](bool vectors, uint64_t picked, Surface& image, bool& stable) {
      const auto& evidence = vectors ? result.motion : result.depth;
      const auto linked = evidence.Winner();
      // A displayed read wins immediately, before the persistent picker
      // has caught up to a recreation. Ties retain only a linked pick.
      if (image.id && (!linked || linked == image.id)) return;
      auto key = linked ? linked : picked;
      // An off-screen target may outrank every contributor by format
      // alone. A tie still offers two real inputs for visual calibration.
      if (evidence.tied && !result.Linked(key)) key = evidence.key;
      if (!key) return;
      const auto item = field(key);
      if (!item.image.id) return;
      image = item.image;
      (vectors ? out.motion_order : out.depth_order) = item.order;
      if (!out.temporal && item.order) out.order = (std::max)(out.order, item.order);
      stable = key == (vectors ? result.directedMotion : result.directedDepth)
          || key == (vectors ? scene_.Motion() : scene_.Depth()) || key == (vectors ? old_motion : old_depth);
      if (!vectors) out.reversed = item.reversed;
    };
    if (demand_.depth || demand_.camera || demand_.temporal) select(false, depth, out.depth, out.depth_stable);
    if (demand_.motion || demand_.temporal) select(true, motion, out.motion, out.motion_stable);
    primary_ = {out.motion.id, out.depth.id};
    const auto alternate = Alternatives();
    if (alternate.motion) out.alternate_motion = field(alternate.motion);
    if (alternate.depth) out.alternate_depth = field(alternate.depth);

    // The displayed walk remains authoritative. Only a competition between
    // live contributors needs a rule: a single attachment is already direct.
    const auto resolve = [&](bool vectors, Selection& selection, Surface& image, Probe& extra) {
      if (!image || !result.Linked(image.id) || !database::Ready()) return;
      std::array<Attachment, trace::kFrontier> bindings;
      size_t count = 0;
      for (uint32_t i = 0; i < result.linkedCount; ++i) {
        const auto id = result.linked[i];
        const auto* write = Find(current_, id);
        if (!write || write->image.depth == vectors || !write->image.writer) continue;
        const auto& target = write->image;
        const auto format = static_cast<uint32_t>(target.format);
        bindings[count++] = {id, target.Layout(), target.slot, format};
      }
      if (count < 2) return;
      std::sort(bindings.begin(), bindings.begin() + count,
                [](const Attachment& a, const Attachment& b) { return a.signature < b.signature; });
      // Allocation order and extent can change on every frame. Different
      // resources written with indistinguishable bindings still need the audit.
      auto layout = database::Layout({result.shape, result.displayedSlot, count});
      Attachment main{}, other{};
      for (size_t i = 0; i < count; ++i) {
        const auto& item = bindings[i];
        if (i && bindings[i - 1].signature == item.signature) return;
        layout = trace::Mix(layout, item.signature);
        if (item.id == image.id) main = item;
        if (item.id == extra.image.id) other = item;
      }
      if (!main.id) return;
      const auto format = static_cast<uint32_t>(displayed.format);
      if (selection.key.layout != layout || selection.key.format != format || selection.key.api != demand_.source_api) {
        selection = {};
        selection.key = {.api = demand_.source_api, .field = vectors ? database::Field::MOTION : database::Field::DEPTH,
                         .format = format, .layout = layout, .method = vectors ? "motion.legacy-attachment" : "depth.legacy-attachment"};
        selection.reading = database::Lookup(selection.key);
      }
      const auto winner = (vectors ? result.motion : result.depth).Winner();
      const auto& recipe = selection.reading.recipe;
      if (selection.reading.Direct()) {
        for (size_t i = 0; i < count; ++i) {
          const auto& item = bindings[i];
          if (!item.Matches(recipe)) continue;
          // Do not displace a stronger live result, or a sampled temporal
          // version. On a tie the matching attachment can be used immediately.
          if (item.id != main.id) {
            if (winner || out.temporal || (vectors ? scene_.feedback.Standing(sequence_) != 0 : !result.Leads(item.id))
                || scene_.feedback.Verified(vectors, sequence_)) break;
            const auto picked = field(item.id);
            image = picked.image;
            (vectors ? out.motion_order : out.depth_order) = picked.order;
            if (!vectors) out.reversed = picked.reversed;
            out.order = (std::max)(out.motion_order, out.depth_order);
            main = item;
          }
          (vectors ? out.motion_stable : out.depth_stable) = true;
          extra = {};
          other = {};
          break;
        }
      } else if (winner == main.id && selection.located != main.signature && !selection.proven) {
        database::Record(selection.key, main.Recipe(), database::Evidence::LOCATED);
        selection.located = main.signature;
      }
      selection.sent[sequence_ % selection.sent.size()] = {sequence_, main, other};
    };
    if (demand_.motion && mc > 1 && !result.directedMotion) resolve(true, motion_selection_, out.motion, out.alternate_motion);
    if (demand_.depth && dc > 1 && !result.directedDepth) resolve(false, depth_selection_, out.depth, out.alternate_depth);
    // Keep independent picks without claiming they were established by
    // the walk from this output. A tie or another input is not a win.
    out.linked_depth = out.depth.id && out.depth.id == result.depth.Winner();
    out.linked_motion = out.motion.id && out.motion.id == result.motion.Winner();
    primary_ = {out.motion.id, out.depth.id};
    return out;
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy
