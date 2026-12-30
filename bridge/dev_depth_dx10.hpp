/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <windows.h>
#include <d3d10_1.h>
#include <wrl/client.h>
#include <reshade.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "depth_source_dx11.hpp"
#include "dx10.hpp"
#include "protocol.hpp"

namespace renodx::addons::dlss5::bridge::depth10::dev {
namespace api = reshade::api;
namespace core = renodx::addons::dlss5::bridge::depth11;

struct View {
  uint64_t resource = 0;
  uint32_t dsv = 0, bind = 0, quality = 0, dimension = 0;
  uint32_t first_write = 0, last_write = 0, copies = 0, clear_count = 0;
  uint32_t last_func = 0;
};

struct Counts {
  uint32_t off = 0, masked = 0, never = 0, copies = 0;
  bool requested = false, retained = false, borrowed = false, camera_borrowed = false;
  camera_vs::Tally::Evidence camera;
};

// Count only clears and qualified writes on the representative allocation.
// A different callback thread is not a violation while the demand is idle.
struct Threads {
  DWORD first = 0, last = 0;
  uint32_t calls = 0, wrong = 0;
  bool mixed = false;

  void Record(DWORD demand) noexcept {
    last = GetCurrentThreadId();
    if (!calls++) first = last;
    mixed |= first != last;
    wrong += demand && demand != last;
  }
};

struct ResourceEvents {
  uint32_t copies = 0;
  Threads clear, draw;
};

struct Frame {
  core::Observation events;
  View view;
  Counts counts;
  ResourceEvents resource;
  DWORD demand_tid = 0, present_tid = 0;
  core::ImmediateHandoff handoff;
  bool overlap = false;
  uint32_t feature = 0, width = 0, height = 0;
  uint64_t sequence = 0;
};

// A relay may publish a prior capture. Preserve its own source identity,
// never the DSV from the Present that happened to complete the query.
struct Stamp {
  uint64_t serial = 0, sequence = 0, ordinal = 0, birth = 0;
  bool unique = false, cleared = false;
};

struct Interval {
  uint64_t first = 0, last = 0;
  uint32_t observed = 0, finished = 0, linked = 0, posted = 0, unmatched = 0, delayed = 0;
  uint32_t exact = 0, unique = 0, multi = 0, late = 0, rewritten = 0, cropped = 0;
  uint32_t missing = 0, auto_draw = 0, retired = 0, shared = 0, ambiguous = 0;
  uint32_t off = 0, masked = 0, never = 0, copies = 0, draws = 0, writes = 0;
  uint32_t same_post = 0, posted_live = 0, posted_clear = 0;
  uint32_t eligible = 0, requested = 0, retained = 0, borrowed = 0;
  uint32_t armed = 0, wrong_clear_frames = 0, wrong_draw_frames = 0;
  uint32_t camera_armed = 0, camera_bound = 0, camera_readable = 0, camera_copied = 0;
  uint32_t camera_selected = 0, camera_saved = 0, camera_borrowed = 0;
  uint64_t camera_bytes = 0;
  uint32_t mixed_clear_frames = 0, mixed_draw_frames = 0, split_frames = 0;
  uint64_t wrong_clears = 0, wrong_draws = 0;
  uint32_t handoffs = 0, unclosed = 0, mixed = 0, overlaps = 0;
  uint64_t hwnd = 0, generation = 0, lag = 0;
  uint32_t route = 0, submitted = 0, presented = 0, visible = 0;
  Stamp delivered;
  Frame example;

  void Add(const Frame& frame) {
    const auto& e = frame.events;
    if (!observed++) first = e.ordinal;
    last = e.ordinal;
    exact += e.exact != 0;
    unique += e.Unique() && e.exact == 1;
    multi += e.exact > 1;
    late += e.late != 0;
    rewritten += e.rewritten;
    cropped += e.cropped != 0;
    missing += e.missing != 0;
    auto_draw += e.indirect != 0;
    retired += e.retired != 0;
    shared += e.shared;
    ambiguous += e.activity.ambiguous;
    draws += e.draws;
    writes += e.write_draws;
    off += frame.counts.off;
    masked += frame.counts.masked;
    never += frame.counts.never;
    copies += frame.counts.copies;
    eligible += e.Eligible();
    requested += frame.counts.requested;
    retained += frame.counts.retained;
    borrowed += frame.counts.borrowed;
    const auto& camera = frame.counts.camera;
    camera_armed += camera.armed;
    camera_bound += camera.bound;
    camera_readable += camera.readable;
    camera_copied += camera.copied != 0;
    camera_bytes += uint64_t{camera.copied} * sizeof(float);
    camera_selected += camera.selected;
    camera_saved += camera.selected && camera.from_saved;
    camera_borrowed += frame.counts.camera_borrowed;
    const auto& clear = frame.resource.clear;
    const auto& draw = frame.resource.draw;
    armed += frame.demand_tid != 0;
    wrong_clear_frames += clear.wrong != 0;
    wrong_draw_frames += draw.wrong != 0;
    wrong_clears += clear.wrong;
    wrong_draws += draw.wrong;
    mixed_clear_frames += clear.mixed;
    mixed_draw_frames += draw.mixed;
    split_frames += clear.first && draw.first && clear.first != draw.first;
    handoffs += frame.handoff.writer != 0;
    unclosed += frame.handoff.pending;
    mixed += frame.handoff.mixed;
    overlaps += frame.overlap;
    if (e.exact || (!example.events.exact && (e.representative.birth || !example.events.representative.birth))) {
      example = frame;
    }
  }

  void Report() const {
    const auto& e = example.events;
    const auto& surface = e.representative;
    const auto& dsv = example.view;
    char line[1408]{};
    std::snprintf(line, sizeof(line),
        "NR-BRIDGE depth10 evidence=cpu_events source_hwnd=%llu generation=%llu fl=%04x size=%ux%u "
        "first=%llu last=%llu observed=%u finish_callbacks=%u linked=%u posted=%u same_post=%u delayed=%u "
        "unmatched=%u posted_live=%u posted_cleared=%u route=%u posted_age=%llu posted_sequence=%llu "
        "posted_ordinal=%llu posted_resource_generation=%llu submitted_total=%u presented_total=%u visible=%u "
        "draws=%u writes=%u test_off=%u write_mask_off=%u never=%u copies_to_depth=%u exact=%u unique=%u "
        "multiple_exact=%u late_clear=%u rewritten=%u cropped=%u missing=%u draw_auto=%u retired=%u "
        "multichain=%u ambiguous=%u example=%llu sequence=%llu resource_generation=%llu texture=%ux%u "
        "texture_format=%u dsv_format=%u bind=0x%x dimension=%u samples=%u quality=%u simple=%u srv=%u "
        "copy_flag=%u dsv_live=%u first_write_draw=%u last_write_draw=%u last_write_func=%u view_clears=%u copies=%u "
        "event_eligible=%u requested=%u retained=%u borrowed=%u gpu_proven=0 display_proven=0",
        hwnd, generation, example.feature, example.width, example.height, first, last, observed, finished,
        linked, posted, same_post, delayed, unmatched, posted_live, posted_clear, route, lag, delivered.sequence,
        delivered.ordinal, delivered.birth, submitted, presented, visible, draws, writes, off, masked, never,
        copies, exact, unique, multi, late, rewritten, cropped, missing, auto_draw, retired, shared, ambiguous,
        e.ordinal, example.sequence, surface.birth, surface.width, surface.height, surface.format,
        dsv.dsv, dsv.bind, dsv.dimension, surface.samples, dsv.quality, surface.simple ? 1u : 0u,
        surface.srv ? 1u : 0u, surface.copy ? 1u : 0u, dsv.resource ? 1u : 0u,
        dsv.first_write, dsv.last_write, dsv.last_func, dsv.clear_count, dsv.copies, eligible, requested, retained, borrowed);
    reshade::log::message(reshade::log::level::info, line);
    const auto& a = e.activity;
    const auto& c = e.before;
    const auto& b = c.interval;
    const auto& p = a.last_view.area;
    const auto& q = b.last_view.area;
    std::snprintf(line, sizeof(line),
        "NR-BRIDGE depth10_segments source_hwnd=%llu generation=%llu example=%llu sequence=%llu "
        "resource_generation=%llu exact_targets=%u live_targets=%u total_writes=%u tail_writes=%u "
        "tail_clear_bits=%u tail_compare_bits=%u tail_ambiguous=%u tail_mixed_views=%u tail_inherited=%u "
        "tail_full_xy=%u tail_full_z=%u tail_view_count=%u tail_vp=%.8g,%.8g,%.8g,%.8g,%.8g,%.8g "
        "prior_resource_generation=%llu prior_spans=%u prior_writes=%u clear_index=%u clears=%u "
        "opening_bits=%u closing_bits=%u prior_compare_bits=%u prior_ambiguous=%u prior_mixed_views=%u "
        "prior_inherited=%u prior_full_xy=%u prior_full_z=%u prior_view_count=%u prior_vp=%.8g,%.8g,%.8g,%.8g,%.8g,%.8g "
        "bound_at_clear=%u same_resource=%u rewritten=%u convention_known=0",
        hwnd, generation, e.ordinal, example.sequence, surface.birth, e.exact, e.live, a.writes, a.segment_writes,
        a.clears, a.comparisons, a.ambiguous ? 1u : 0u, a.mixed_views ? 1u : 0u, a.inherited,
        a.full_xy, a.full_range, a.last_view.count, p.x, p.y, p.width, p.height, p.min_depth, p.max_depth,
        c.surface.birth, c.spans, b.segment_writes, c.index, c.clears, b.clears, c.end_bits, b.comparisons,
        b.ambiguous ? 1u : 0u, b.mixed_views ? 1u : 0u, b.inherited, b.full_xy, b.full_range, b.last_view.count,
        q.x, q.y, q.width, q.height, q.min_depth, q.max_depth,
        c.bound ? 1u : 0u, c.same_resource ? 1u : 0u, e.rewritten ? 1u : 0u);
    reshade::log::message(reshade::log::level::info, line);
    const auto& clear = example.resource.clear;
    const auto& draw = example.resource.draw;
    std::snprintf(line, sizeof(line),
        "NR-BRIDGE depth10_threads source_hwnd=%llu generation=%llu first=%llu last=%llu observed=%u "
        "armed_frames=%u wrong_clear_frames=%u wrong_draw_frames=%u wrong_clears=%llu wrong_draws=%llu "
        "mixed_clear_frames=%u mixed_draw_frames=%u split_frames=%u example=%llu sequence=%llu "
        "resource_generation=%llu demand_tid=%lu present_tid=%lu clear_tid=%lu last_clear_tid=%lu "
        "draw_tid=%lu last_draw_tid=%lu example_clears=%u example_draws=%u example_wrong_clear=%u example_wrong_draw=%u "
        "handoff_frames=%u unclosed_frames=%u mixed_handoff_frames=%u overlap_frames=%u "
        "camera_armed=%u camera_bound=%u camera_readable=%u camera_copied=%u camera_bytes=%llu "
        "camera_selected=%u camera_saved=%u camera_borrowed=%u example_camera=%u example_vs_slot=%u example_float_offset=%u",
        hwnd, generation, first, last, observed, armed, wrong_clear_frames, wrong_draw_frames, wrong_clears, wrong_draws,
        mixed_clear_frames, mixed_draw_frames, split_frames, e.ordinal, example.sequence, surface.birth,
        example.demand_tid, example.present_tid, clear.first, clear.last, draw.first, draw.last,
        clear.calls, draw.calls, clear.wrong, draw.wrong, handoffs, unclosed, mixed, overlaps,
        camera_armed, camera_bound, camera_readable, camera_copied, camera_bytes, camera_selected, camera_saved,
        camera_borrowed, example.counts.camera.selected ? 1u : 0u, example.counts.camera.slot, example.counts.camera.offset);
    reshade::log::message(reshade::log::level::info, line);
  }
};

struct Chain {
  Interval interval;
  std::array<Stamp, 8> ring{};
  uint64_t serial = 0, generation = 0, since = 0;
  Frame current;
  bool pending = false;

  void Begin(const Frame& frame) {
    if (pending) interval.Add(current);
    current = frame;
    pending = true;
    if (!since) since = GetTickCount64();
  }

  void Associate(const Session& page, const Dx10Source::Diagnostics& stats, bool accepted) {
    if (!pending) return;
    if (generation != page.route.generation || stats.presents <= serial) {
      if (generation && generation != page.route.generation) interval = {};
      ring = {};
      generation = page.route.generation;
    }
    serial = stats.presents;
    current.sequence = static_cast<uint64_t>(page.source_sequence);
    ++interval.linked;
    interval.hwnd = page.route.source_window;
    interval.generation = generation;
    interval.route = static_cast<uint32_t>(stats.route);
    interval.submitted = static_cast<uint32_t>(page.submitted);
    interval.presented = static_cast<uint32_t>(page.presented);
    interval.visible = static_cast<uint32_t>(page.visible);
    const auto& e = current.events;
    if (serial) {
      ring[serial % ring.size()] = {serial, current.sequence, e.ordinal, e.representative.birth,
                                    current.view.resource && e.exact == 1 && e.Unique(),
                                    current.view.resource && e.exact == 1 && e.late == 1 && e.Complete()};
    }
    if (!accepted) return;
    ++interval.posted;
    interval.lag = stats.frames_late;
    interval.delivered = {};
    const auto id = serial > stats.frames_late ? serial - stats.frames_late : 0;
    const auto& stamp = ring[id % ring.size()];
    if (!id || id != stamp.serial) {
      ++interval.unmatched;
      return;
    }
    interval.delivered = stamp;
    interval.same_post += id == serial;
    interval.delayed += id != serial;
    interval.posted_live += stamp.unique;
    interval.posted_clear += stamp.cleared;
  }

  bool Finish(Interval& report, uint64_t now) {
    if (!pending) return false;
    pending = false;
    ++interval.finished;
    interval.Add(current);
    if (now - since < 1000) return false;
    report = std::exchange(interval, {});
    since = now;
    return true;
  }
};

// This side channel holds CPU records only. It neither extends a native
// resource lifetime nor supplies any part of the production decision.
struct Trace {
  std::unordered_map<uint64_t, View> views;
  std::unordered_map<uint64_t, ResourceEvents> resources;
  DWORD demand_tid = 0;
  std::unordered_map<api::swapchain*, Chain> chains;
  uint32_t feature = 0;
  uint64_t bound = 0;
  View* view = nullptr;
  D3D10_DEPTH_STENCIL_DESC state{TRUE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_LESS};
  Counts counts;

  void Bind(uint64_t id) {
    bound = id;
    const auto it = views.find(id);
    view = it == views.end() ? nullptr : &it->second;
  }

  void AddView(uint64_t id, uint64_t resource, const D3D10_TEXTURE2D_DESC& texture,
               const D3D10_DEPTH_STENCIL_VIEW_DESC& slice) {
    resources.try_emplace(resource);
    views[id] = {resource, static_cast<UINT>(slice.Format), texture.BindFlags,
                 texture.SampleDesc.Quality, static_cast<UINT>(slice.ViewDimension)};
    if (id == bound) Bind(id);
  }

  void Draw(const core::Observation& events, uint32_t vertices, uint32_t instances, uint32_t before) {
    if (!view || !vertices || !instances) return;
    if (!state.DepthEnable) ++counts.off;
    else if (state.DepthWriteMask == D3D10_DEPTH_WRITE_MASK_ZERO) ++counts.masked;
    else if (state.DepthFunc == D3D10_COMPARISON_NEVER) ++counts.never;
    if (events.write_draws == before) return;
    if (const auto it = resources.find(view->resource); it != resources.end()) it->second.draw.Record(demand_tid);
    if (!view->first_write) view->first_write = events.draws;
    view->last_write = events.draws;
    view->last_func = static_cast<uint32_t>(state.DepthFunc);
  }

  void Clear(uint64_t id) {
    const auto it = views.find(id);
    if (it == views.end()) return;
    ++it->second.clear_count;
    if (const auto target = resources.find(it->second.resource); target != resources.end()) {
      target->second.clear.Record(demand_tid);
    }
  }

  void Copy(uint64_t dest) {
    if (const auto it = resources.find(dest); it != resources.end()) {
      ++it->second.copies;
      ++counts.copies;
    }
  }

  void Seal(const core::Observer& events, const core::Sample& sample, uint32_t width, uint32_t height,
            const core::ImmediateHandoff& handoff) {
    Frame frame;
    frame.feature = feature;
    frame.width = width;
    frame.height = height;
    frame.events = sample;
    frame.demand_tid = std::exchange(demand_tid, 0ul);
    frame.present_tid = sample.thread;
    frame.handoff = handoff;
    frame.counts = std::exchange(counts, {});
    frame.counts.retained = sample.texture != nullptr;
    frame.counts.camera = sample.camera_evidence;
    for (auto& [id, item] : views) {
      if (item.last_write > frame.view.last_write && events.Match(id, frame.events.representative.birth)) {
        frame.view = item;
      }
      item.first_write = item.last_write = item.last_func = item.clear_count = 0;
    }
    for (auto& [id, data] : resources) {
      if (id == frame.view.resource) {
        frame.view.copies = data.copies;
        frame.resource = data;
      }
      data = {};
    }
    if (auto it = chains.find(sample.chain); it != chains.end()) it->second.Begin(frame);
  }
};
}  // namespace renodx::addons::dlss5::bridge::depth10::dev
#endif
