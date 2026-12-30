/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <reshade_api.hpp>
#include <bit>
#include <memory>
#if defined(NR_NEXUS_DEV_CONTROL)
#include <reshade.hpp>
#include <cstdio>
#endif
#include "vulkan_guides.hpp"
#include "vulkan_wsi/client.hpp"

namespace renodx::addons::dlss5::bridge::depth_vk {
using Request = vulkan_wsi::DepthRequest;
inline vulkan_wsi::DepthQuery Query() noexcept {
  const auto module = vulkan_wsi::Module();
  return module ? std::bit_cast<vulkan_wsi::DepthQuery>(GetProcAddress(module, "NRNexusVulkanDepthV1")) : nullptr;
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void Report(vulkan_wsi::DepthQuery query, const Request& request) noexcept {
  static thread_local uint32_t frame = 0;
  static thread_local bool received = false;
  if (!request.needed) return;
  ++frame;
  if (frame != 1 && frame % 240 && (!request.lease || received)) return;
  if (request.lease) received = true;
  vulkan_wsi::DepthProbe p;
  p.request.device = request.device;
  p.request.chain = request.chain;
  p.request.queue = request.queue;
  const bool available = query(&p.request, sizeof(p)) != FALSE;
  char text[1024];
  std::snprintf(text, sizeof(text),
      "NR-BRIDGE VulkanDepth frame=%u probe=%u active=%u lease=%u image=%ux%u format=%u samples=%u usage=0x%x"
      " created=%u msaa=%u no_transfer=%u images=%u views=%u declared=%u stored=%u passes=%u fb=%u"
      " acquire=%u matched=%u begin=%u covered=%u pass=%u bound=%u before=%u before_draws=%u before_clears=%u ambiguous=%u"
      " eligible=%u draws=%u clears=%u wanted=%u directed=%u snapshots=%u foreign=%u submitted=%u tracked=%u selected=%u leased=%u",
      frame, unsigned(available), p.active, unsigned(request.lease != 0), p.width, p.height, p.format, p.samples, p.usage,
      p.created, p.multisampled, p.no_transfer, p.images, p.views, p.declared, p.stored, p.passes, p.framebuffers,
      p.acquisitions, p.matched, p.begins, p.covered, p.declared_uses, p.bound, p.before, p.before_draws, p.before_clears, p.ambiguous,
      p.eligible, p.draws, p.clears, p.wanted, p.directed, p.snapshots, p.foreign, p.submitted, p.tracked, p.selected, p.leased);
  reshade::log::message(reshade::log::level::info, text);
  if (!available) return;
  std::snprintf(text, sizeof(text),
      "NR-BRIDGE VulkanDepthLease frame=%u image=%ux%u samples=%u draws=%u leased_msaa=%u msaa_resolves=%u"
      " camera_requested=%u camera_owner=%u camera_active=%u camera_maps=%u camera_sets=%u camera_draws=%u"
      " camera_calls=%u camera_answers=%u",
      frame, p.lease_width, p.lease_height, p.lease_samples, p.lease_draws, p.leased_msaa, p.msaa_resolves,
      p.camera_requested, p.camera_owner, p.camera_active, p.camera_maps, p.camera_sets, p.camera_draws,
      p.camera_calls, p.camera_answers);
  reshade::log::message(reshade::log::level::info, text);
  const auto& pair = p.attempts;
  const auto& a = pair.first;
  const auto& b = pair.second;
  std::snprintf(text, sizeof(text),
      "NR-BRIDGE VulkanDepthCopies frame=%u attempts=%u same_batch=%u same_key=%u same_segment=%u winner=%u"
      " a_draws=%u a_total=%u a_ordinal=%u a_expected=%u a_samples=%u a_one_time=%u a_foreign_replay=%u a_recorded=%u"
      " b_draws=%u b_total=%u b_ordinal=%u b_expected=%u b_samples=%u b_one_time=%u b_foreign_replay=%u b_recorded=%u"
      " msaa_attempts=%u paired=%u paired_batch=%u first_gt=%u second_ge=%u"
      " seal_candidates=%u seal_recorded=%u seal_jobs=%u seal_depth=%u seal_msaa=%u seal_motion=%u"
      " camera_submits=%u camera_queries=%u %s",
      frame, pair.count, pair.same_batch, pair.same_key, pair.same_segment, pair.winner,
      a.draws, a.total, a.ordinal, a.expected, a.samples, a.one_time, a.replayable_family, a.recorded,
      b.draws, b.total, b.ordinal, b.expected, b.samples, b.one_time, b.replayable_family, b.recorded,
      p.msaa_attempts, p.paired, p.same_batch, p.first_gt, p.second_ge,
      p.seal_candidates, p.seal_recorded, p.seal_jobs, p.seal_depth, p.seal_msaa, p.seal_motion,
      p.camera_submits, p.camera_queries, p.camera_state[0] ? p.camera_state : "camera=off");
  reshade::log::message(reshade::log::level::info, text);
  std::snprintf(text, sizeof(text),
      "NR-BRIDGE VulkanDepthHistory frame=%u a_ready=%u b_ready=%u msaa_submitted=%u paired_key=%u paired_segment=%u"
      " won_a=%u won_b=%u won_later=%u a_to_b=%u a_to_b_equal=%u msaa_no_buffer=%u msaa_no_resolve=%u depth_pool_busy=%u msaa_reused=%u msaa_slots=%u",
      frame, pair.first_ready, pair.second_ready, p.msaa_submitted, p.paired_key, p.paired_segment,
      p.won_first, p.won_second, p.won_later, p.replaced_first, p.replaced_equal,
      p.msaa_no_buffer, p.msaa_no_resolve, p.depth_pool_busy, p.msaa_reused, p.msaa_slots);
  reshade::log::message(reshade::log::level::info, text);
  const auto& t = p.peak;
  std::snprintf(text, sizeof(text),
      "NR-BRIDGE VulkanDepthTarget frame=%u all_draws=%u image=%ux%u format=%u samples=%u usage=0x%x"
      " draws=%u covered=%u before=%u eligible=%u direction=%u clears=%u longest=%u load=%u store=%u layout=%u final=%u",
      frame, p.all_draws, t.width, t.height, t.format, t.samples, t.usage, t.draws, t.covered, t.before, t.eligible,
      t.direction, t.clears, t.longest, t.load, t.store, t.layout, t.final_layout);
  reshade::log::message(reshade::log::level::info, text);
}
#endif

struct Lease {
  uint64_t device = 0, token = 0;
  ~Lease() {
    if (const auto query = Query()) {
      Request request{.action = Request::Action::RELEASE, .device = device, .lease = token};
      query(&request, sizeof(request));
    }
  }
};

// Close even an intentionally skipped frame. A newly enabled output starts
// observing on the following acquire, never from an earlier generation.
inline VulkanScene SealScene(reshade::api::command_queue* queue, reshade::api::swapchain* chain,
                             bool depth_needed, bool motion_needed, bool camera_needed = false,
                             bool raster_needed = false, MotionFeedback feedback = {}) noexcept {
  const auto query = Query();
  if (!query || !queue || !chain || queue->get_device() != chain->get_device()
      || queue->get_device()->get_api() != reshade::api::device_api::vulkan) return {};
  using Audit = vulkan_wsi::AuditRequest;
  vulkan_wsi::LayoutRequest layouts{.audit = {.feedback = feedback}};
  auto& audit = layouts.audit;
  auto& raster = audit.raster;
  auto& extended = raster.view;
  raster.flags = (camera_needed ? vulkan_wsi::RasterRequest::CAMERA : 0u)
      | (raster_needed ? vulkan_wsi::RasterRequest::MOVE : 0u);
  auto& fields = extended.scene;
  fields = {
      .depth = {.needed = depth_needed, .device = static_cast<uintptr_t>(chain->get_device()->get_native()),
                .chain = chain->get_native(), .queue = static_cast<uintptr_t>(queue->get_native()),
                .index = chain->get_current_back_buffer_index()},
      .motion_needed = motion_needed,
  };
  auto& request = fields.depth;
  if ((depth_needed || motion_needed) && request.index < chain->get_back_buffer_count()) {
    if (const auto image = chain->get_back_buffer(request.index); image.handle) {
      const auto desc = chain->get_device()->get_resource_desc(image);
      request.width = desc.texture.width;
      request.height = desc.texture.height;
    }
  }
  bool accepted = false;
  if (depth_needed || motion_needed) {
    if (motion_needed) accepted = query(&request, sizeof(layouts)) != FALSE;
    if (!fields.supported) accepted = query(&request, sizeof(audit)) != FALSE;
  }
  if (!fields.supported && depth_needed) accepted = query(&request, sizeof(raster)) != FALSE;
  if (!fields.supported && camera_needed && depth_needed) accepted = query(&request, sizeof(extended)) != FALSE;
  if (!fields.supported && motion_needed) accepted = query(&request, sizeof(fields)) != FALSE;
  if (!fields.supported) accepted = query(&request, sizeof(request)) != FALSE;
#if defined(NR_NEXUS_DEV_CONTROL)
  Report(query, request);
#endif
  if (!accepted) return {};
  const auto hold = [&](uint64_t token) -> std::shared_ptr<void> {
    if (!token) return {};
    try {
      auto lease = std::make_shared<Lease>();
      lease->device = request.device;
      lease->token = token;
      return lease;
    } catch (...) {
      Request release{.action = Request::Action::RELEASE, .device = request.device, .lease = token};
      query(&release, sizeof(release));
      return {};
    }
  };
  VulkanScene scene;
  scene.raster = {.uv = {raster.jitter_u, raster.jitter_v},
      .known = (audit.facts & Audit::JITTER_KNOWN) != 0 || raster.jitter_u != 0.f || raster.jitter_v != 0.f,
      .mixed = (audit.facts & Audit::JITTER_MIXED) != 0};
  if (auto lease = hold(request.lease)) {
    scene.depth = {.buffer = std::bit_cast<VkBuffer>(request.buffer), .format = static_cast<VkFormat>(request.format),
        .extent = {request.width, request.height}, .row_bytes = request.row_bytes, .reversed = request.reversed != 0,
        .generation = request.generation, .hold = std::move(lease), .camera = extended.camera,
        .key = audit.depth_key, .reversed_known = (audit.facts & Audit::DIRECTION_KNOWN) != 0};
  }
  const auto& other = audit.other_depth;
  if (auto lease = hold(other.lease)) {
    scene.other_depth = {.buffer = std::bit_cast<VkBuffer>(other.buffer), .format = static_cast<VkFormat>(other.format),
        .extent = {other.width, other.height}, .row_bytes = other.row_bytes,
        .reversed = (audit.facts & Audit::OTHER_REVERSED) != 0,
        .generation = other.generation, .hold = std::move(lease), .key = other.generation,
        .reversed_known = (audit.facts & Audit::OTHER_DIRECTION_KNOWN) != 0};
  }
  const auto read_motion = [&](const vulkan_wsi::MotionCandidate& motion, uint64_t layout, VulkanMotionCandidate& result) {
    if (auto lease = hold(motion.lease)) {
      result = {.buffer = std::bit_cast<VkBuffer>(motion.buffer), .format = static_cast<VkFormat>(motion.format),
          .extent = {motion.width, motion.height}, .row_bytes = motion.row_bytes,
          .generation = motion.generation, .hold = std::move(lease), .motion_layout = layout};
    }
  };
  read_motion(fields.motion, layouts.motion_layout, scene.motion);
  read_motion(audit.other_motion, layouts.other_motion_layout, scene.other_motion);
  return scene;
}

inline VulkanDepth Seal(reshade::api::command_queue* queue, reshade::api::swapchain* chain, bool needed) noexcept {
  return SealScene(queue, chain, needed, false).depth;
}
}  // namespace renodx::addons::dlss5::bridge::depth_vk
