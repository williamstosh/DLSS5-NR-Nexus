/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include "depth_source_dx11.hpp"

namespace renodx::addons::dlss5::bridge::depth11 {
struct Window {
  uint64_t generation = 0, since = 0, first = 0, last = 0, example = 0;
  uint32_t frames = 0, posted = 0, draws = 0, dsv_draws = 0, write_draws = 0;
  uint32_t exact = 0, other = 0, multiple = 0, unique = 0, late = 0, cropped = 0;
  uint32_t missing = 0, retired = 0, shared = 0, indirect = 0, deferred = 0;
  uint32_t single = 0, msaa = 0, srv = 0, copy = 0, normal = 0, reversed = 0, conflict = 0;
  uint32_t eligible = 0, requests = 0, borrowed = 0, ambiguous = 0, unclassified = 0, inherited = 0;
  uint32_t reserved = 0, retained = 0, prior = 0, local_reset = 0, rejected_prefix = 0, mixed_views = 0;
  uint32_t preclear_strict = 0, preclear_armed = 0, preclear_attempts = 0, preclear_copies = 0, preclear_taken = 0;
  uint32_t preclear_failed = 0, discards = 0, context_swaps = 0;
  Observation sample;
  uint32_t cut_seen = 0, cut_incomplete = 0, cuts = 0, cut_unique = 0, cut_posted = 0, plane_only = 0;
  uint32_t cut_multiple = 0, rewritten = 0, cut_single = 0, cut_srv = 0, cut_copy = 0;
  uint32_t cut_normal = 0, cut_reversed = 0, cut_conflict = 0, cut_aligned = 0, cut_multi_surface = 0;
  uint64_t cut_sequence = 0, cut_writes = 0, cut_repeated_clear = 0;
  BeforeClear cut;

  void Add(const Sample& next, uint64_t sequence, bool accepted) {
    if (!frames) first = sequence;
    last = sequence;
    ++frames;
    posted += accepted;
    draws += next.draws;
    dsv_draws += next.dsv_draws;
    write_draws += next.write_draws;
    exact += next.exact != 0;
    other += next.other != 0;
    multiple += next.live > 1;
    late += next.late != 0;
    cropped += next.cropped != 0;
    missing += next.missing != 0;
    retired += next.retired != 0;
    shared += next.shared;
    indirect += next.indirect != 0;
    deferred += next.deferred != 0;
    eligible += next.Eligible();
    requests += next.claimed;
    borrowed += next.borrowed;
    reserved += next.receipt.resource != 0;
    retained += next.borrowed || next.texture != nullptr || next.plan.attempted;
    preclear_strict += next.Cleared();
    preclear_armed += next.plan.capture != nullptr;
    preclear_attempts += next.plan.attempted;
    preclear_copies += next.plan.recorded;
    preclear_taken += next.borrowed && next.plan.recorded;
    preclear_failed += next.plan.failed;
    discards += next.discards;
    context_swaps += next.context_swaps;
    if (next.Unique() && next.activity.HasPriorWrites()) {
      ++prior;
      local_reset += next.activity.reset_local && !next.activity.mixed_views;
      rejected_prefix += !next.activity.reset_local || next.activity.mixed_views;
      mixed_views += next.activity.mixed_views;
    }
    ambiguous += next.activity.ambiguous;
    unclassified += next.activity.unclassified != 0;
    inherited += next.activity.inherited != 0;
    if (next.spans) {
      ++cut_seen;
      plane_only += next.PlaneOnly();
      cut_incomplete += next.spans > next.cut_intervals;
      cuts += next.cut_intervals != 0;
      cut_multiple += next.cut_intervals > 1 || next.exact > 1;
      cut_multi_surface += next.cut_surfaces > 1;
      rewritten += next.rewritten;
      if (next.UniqueCut() || !cut_unique) {
        cut_sequence = sequence;
        cut = next.before;
      }
      if (next.UniqueCut()) {
        ++cut_unique;
        cut_posted += accepted;
        const auto& interval = next.before.interval;
        cut_writes += interval.segment_writes;
        cut_repeated_clear += next.before.clears > next.before.index;
        cut_single += next.before.surface.simple;
        cut_srv += next.before.surface.srv;
        cut_copy += next.before.surface.copy;
        const auto hint = interval.comparisons | interval.clears;
        cut_normal += hint == 1;
        cut_reversed += hint == 2;
        cut_conflict += hint == 3;
        cut_aligned += (hint == 1 || hint == 2) && interval.comparisons == interval.clears;
      }
    }
    if (next.Unique()) {
      ++unique;
      single += next.representative.simple;
      msaa += next.representative.samples > 1;
      srv += next.representative.srv;
      copy += next.representative.copy;
      const auto hint = next.activity.comparisons | next.activity.clears;
      normal += hint == 1;
      reversed += hint == 2;
      conflict += hint == 3;
    }
    if (next.Unique() || (!sample.Unique() && next.representative.birth)) {
      example = sequence;
      sample = next;
    }
  }

  void Report(uint64_t hwnd, uint32_t width, uint32_t height, uint64_t now) {
    if (!frames || now - since < 1000) return;
    char line[1536]{};
    const auto& dsv = sample.representative;
    std::snprintf(line, sizeof(line),
        "NR-BRIDGE depth11 evidence=cpu_events source_hwnd=%llu generation=%llu size=%ux%u first=%llu last=%llu "
        "frames=%u posted=%u draws=%u dsv_draws=%u write_draws=%u exact=%u other_size=%u late_clear=%u cropped=%u "
        "multiple=%u unique=%u single=%u msaa=%u srv_flag=%u copy_flag=%u normal_hint=%u reverse_hint=%u conflict=%u "
        "missing=%u retired=%u multichain=%u indirect=%u deferred=%u example=%llu resource_generation=%llu "
        "texture=%ux%u format=%u samples=%u writes=%u compare_bits=%u clear_bits=%u "
        "strict_events=%u source_requests=%u source_borrowed=%u ambiguous=%u unclassified=%u inherited=%u "
        "source_reserved=%u source_retained=%u prior_frames=%u local_reset=%u rejected_prefix=%u mixed_views=%u "
        "prior_writes=%u tail_writes=%u "
        "preclear_strict=%u preclear_armed=%u preclear_attempts=%u preclear_recorded=%u preclear_taken=%u "
        "preclear_failed=%u convention_known=0 discard_observed=%u context_swap_observed=%u gpu_proven=0",
        hwnd, generation, width, height, first, last, frames, posted, draws, dsv_draws, write_draws, exact, other,
        late, cropped, multiple, unique, single, msaa, srv, copy, normal, reversed, conflict, missing, retired,
        shared, indirect, deferred, example, dsv.birth, dsv.width, dsv.height, dsv.format, dsv.samples,
        sample.activity.writes, sample.activity.comparisons, sample.activity.clears,
        eligible, requests, borrowed, ambiguous, unclassified, inherited, reserved, retained,
        prior, local_reset, rejected_prefix, mixed_views,
        sample.activity.writes - sample.activity.segment_writes, sample.activity.segment_writes,
        preclear_strict, preclear_armed, preclear_attempts, preclear_copies, preclear_taken,
        preclear_failed, discards, context_swaps);
    reshade::log::message(reshade::log::level::info, line);
    if (cut_seen) {
      std::snprintf(line, sizeof(line),
          "NR-BRIDGE depth11_preclear evidence=cpu_events source_hwnd=%llu generation=%llu size=%ux%u "
          "first=%llu last=%llu frames=%u written_before=%u incomplete=%u full_before=%u multiple=%u "
          "multi_surface=%u rewritten=%u unique=%u unique_posted=%u plane_only=%u "
          "single=%u srv_flag=%u copy_flag=%u normal_hint=%u reverse_hint=%u conflict=%u aligned=%u "
          "writes=%llu cleared_again=%llu example=%llu resource_generation=%llu texture=%ux%u format=%u samples=%u "
          "segment_draws=%u full_view=%u partial_view_or_clear=%u clear_index=%u clears=%u "
          "compare_bits=%u opening_bits=%u closing_bits=%u "
          "convention_known=0 gpu_proven=0",
          hwnd, generation, width, height, first, last, frames, cut_seen, cut_incomplete, cuts, cut_multiple,
          cut_multi_surface, rewritten, cut_unique, cut_posted, plane_only, cut_single, cut_srv, cut_copy,
          cut_normal, cut_reversed, cut_conflict, cut_aligned,
          cut_writes, cut_repeated_clear, cut_sequence, cut.surface.birth, cut.surface.width, cut.surface.height,
          cut.surface.format, cut.surface.samples, cut.interval.segment_writes, cut.interval.full ? 1u : 0u,
          cut.interval.partial ? 1u : 0u, cut.index, cut.clears,
          cut.interval.comparisons, cut.interval.clears, cut.end_bits);
      reshade::log::message(reshade::log::level::info, line);
      const auto& draws_before = cut.interval;
      const auto& a = draws_before.first_view.area;
      const auto& b = draws_before.last_view.area;
      const auto& c = cut.at_clear.area;
      const auto& begin = draws_before.opening_rect;
      const auto& end = cut.closing_rect;
      std::snprintf(line, sizeof(line),
          "NR-BRIDGE depth11_viewport evidence=cpu_events source_hwnd=%llu generation=%llu example=%llu "
          "resource_generation=%llu texture=%ux%u spans=%u writes=%u full_xy=%u cropped_xy=%u "
          "full_range=%u partial_range=%u unknown=%u inherited=%u first_count=%u first_vp=%.7g,%.7g,%.7g,%.7g,%.7g,%.7g "
          "last_first_slot=%u last_count=%u last_vp=%.7g,%.7g,%.7g,%.7g,%.7g,%.7g "
          "clear_count=%u clear_vp=%.7g,%.7g,%.7g,%.7g,%.7g,%.7g dsv_bound=%u same_resource=%u "
          "opening_rects=%u first_opening_rect=%d,%d,%d,%d closing_rects=%u first_closing_rect=%d,%d,%d,%d "
          "scissor_observed=0 sample_only=1",
          hwnd, generation, cut_sequence, cut.surface.birth, cut.surface.width, cut.surface.height,
          cut.spans, draws_before.segment_writes, draws_before.full_xy,
          draws_before.segment_writes - draws_before.unknown - draws_before.full_xy,
          draws_before.full_range, draws_before.segment_writes - draws_before.unknown - draws_before.full_range,
          draws_before.unknown, draws_before.inherited, draws_before.first_view.count,
          a.x, a.y, a.width, a.height, a.min_depth, a.max_depth,
          draws_before.last_view.first, draws_before.last_view.count, b.x, b.y, b.width, b.height, b.min_depth, b.max_depth,
          cut.at_clear.count, c.x, c.y, c.width, c.height, c.min_depth, c.max_depth,
          cut.bound ? 1u : 0u, cut.same_resource ? 1u : 0u,
          draws_before.opening_rects, begin.left, begin.top, begin.right, begin.bottom,
          cut.closing_rects, end.left, end.top, end.right, end.bottom);
      reshade::log::message(reshade::log::level::info, line);
      std::snprintf(line, sizeof(line),
          "NR-BRIDGE depth11_interval evidence=cpu_events source_hwnd=%llu generation=%llu example=%llu "
          "resource_generation=%llu d24=%u opening_view=%llu writer=%llu closing_view=%llu "
          "tainted=%u read_only=%u wrong_thread=%u prior_writes=%u mixed_views=%u unsafe_prefix=%u "
          "invalid_range=%u min_z=%.8g max_z=%.8g ambiguous=%u unclassified=%u equal=%u not_equal=%u always=%u "
          "first_other=%u last_other=%u writes=%u whole_interval=%u "
          "alternate_count=%u alternate_begin=%u alternate_end=%u alternate_min=%.9g alternate_max=%.9g other_ranges=%u",
          hwnd, generation, cut_sequence, cut.surface.birth, cut.surface.D24() ? 1u : 0u,
          draws_before.opening_view, draws_before.writer, cut.closing_view, cut.tainted ? 1u : 0u,
          cut.read_only ? 1u : 0u, cut.wrong_thread ? 1u : 0u, draws_before.writes - draws_before.segment_writes,
          draws_before.mixed_views ? 1u : 0u, draws_before.unsafe_prefix ? 1u : 0u,
          draws_before.invalid_range ? 1u : 0u, draws_before.min_depth, draws_before.max_depth,
          draws_before.ambiguous ? 1u : 0u, draws_before.unclassified, draws_before.equal, draws_before.not_equal, draws_before.always,
          draws_before.first_other, draws_before.last_other, draws_before.segment_writes,
          draws_before.WholeInterval(cut.closing_view, cut.end_bits) ? 1u : 0u,
          draws_before.alternate_ranges, draws_before.alternate_begin, draws_before.alternate_end,
          draws_before.alternate_min, draws_before.alternate_max, draws_before.other_ranges);
      reshade::log::message(reshade::log::level::info, line);
    }
    *this = {.generation = generation, .since = now};
  }
};

inline void Associate(api::command_queue* queue, api::swapchain* chain, const Sample& sample, uint64_t hwnd,
                      uint64_t generation, uint64_t sequence, bool posted) noexcept {
  if (!internal::gpu_enabled) return;
  auto* list = queue->get_immediate_command_list();
  std::shared_ptr<internal::Probe> probe, retired;
  internal::Observe(queue->get_device(), list, [&](Observer&) {
    auto& active = internal::active;
    if (!internal::OwnsProbe(list) || active->chain != chain) {
      retired = std::move(active);
      active = std::make_shared<internal::Probe>(list, chain);
    }
    probe = active;
  });
  retired.reset();
  if (probe) {
    probe->Associate(internal::Context(list), sample.Identify(hwnd, generation, sequence), sample.Evidence(),
                     posted, GetTickCount64());
  }
}
}  // namespace renodx::addons::dlss5::bridge::depth11

#endif
