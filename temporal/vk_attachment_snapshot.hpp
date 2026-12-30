/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Called after the game has ended its pass. The observer owns attachment
// selection and the final layout. No game image is retained for Present.
inline bool RecordAttachmentDepth(VkCommandBuffer commands, VkImage image, VkFormat format,
                                  VkImageSubresourceRange range, VkImageLayout layout, VkRect2D area,
                                  std::optional<bool> reversed, uint32_t draws, const AttachmentDepthUse* observation) noexcept try {
  if (!scene_feed::Enabled() || !image || area.offset.x < 0 || area.offset.y < 0) return false;
  const auto generation = scene_feed::Generation();
  const auto demand = RequestedAttachmentDepth();
  if (!demand.Any()) return false;
  reshade::api::command_list* list = nullptr;
  {
    std::shared_lock lock(command_lists_mutex);
    const auto found = command_lists.find(commands);
    if (found == command_lists.end()) return false;
    list = found->second.list;
  }
  if (!list) return false;
  auto* api = list->get_device();
  const auto device = reinterpret_cast<VkDevice>(api->get_native());
  const auto target = FindSrTarget(device, VK_NULL_HANDLE, {}, demand, demand.sr, false);
  const auto& window = target.owner;
  if (!window) return false;
  std::shared_lock calls(window->calls);
  if (!window->accepting || !window->device.device_proc) return false;
  std::unique_lock lock(window->native_guides_mutex);
  auto* slot = UniqueSrAcquisition(*window);
  if (!slot || !AttachmentDepthConsumers(*window, *slot, demand).Any()) return false;
  auto velocity_rank = VelocityRankVk(format);
  uint64_t candidate_key = 0, depth_key = 0;
  bool other_depth = false, raster_active = false;
  ::scene_feed::vulkan_observer::JitterUse raster_use;
  if (observation && velocity_rank) {
    std::scoped_lock census_lock(attachment_depth_mutex);
    const auto entry = attachment_depth_windows.find({device, window->identity.generation});
    if (entry == attachment_depth_windows.end()) return false;
    auto& state = entry->second;
    if (!state.want_motion || state.discovery_generation != generation || state.configuration != configuration_generation.load()
        || !::scene_feed::live_policy::SceneSized(area.extent.width, area.extent.height,
            state.motion_output.width, state.motion_output.height)) return false;
    auto& velocity = state.velocities[observation->key];
    static std::atomic_uint64_t image_keys{0};
    if (!velocity.key) velocity.key = ++image_keys;
    if (observation->clear) velocity.copy.Clear();
    if (observation->suspended) {
      velocity.copy.Add(observation->draws);
      return false;
    }
    if (!velocity.copy.End(observation->draws)) return false;
    candidate_key = velocity.key;
    if (state.selected_velocity && state.selected_velocity != candidate_key) {
      const auto recorded = observation->primary_saved || std::ranges::any_of(slot->attachment_depth, [&](const auto& item) {
        return item->acquire == slot->acquire_id && item->discovery_generation == generation
            && item->guides.candidate_key == state.selected_velocity && item->proof->latest.load(std::memory_order_acquire);
      });
      if (recorded) {
        AttachmentDepthCensus::Pool alternatives;
        alternatives.Add(candidate_key, velocity.copy.Draws(), true);
        if (!state.census.OtherMotion(alternatives, state.selected_velocity)) return false;
      }
    }
    velocity_rank = state.Priority(observation->key, velocity_rank);
    draws = velocity.copy.Draws();
  } else if (observation) {
    // The same existing output/acquire selection governs training and the
    // private GPU snapshot. Neither can join the next window's interval.
    auto* shadow = list->get_private_data<ComputeShadow>();
    if (!shadow) return false;
    {
      std::scoped_lock census_lock(attachment_depth_mutex);
      const auto entry = attachment_depth_windows.find({device, window->identity.generation});
      if (entry == attachment_depth_windows.end()) return false;
      auto& state = entry->second;
      if (!state.census.Covers(observation->extent) || state.pending.size() >= 512
          || state.configuration != configuration_generation.load(std::memory_order_relaxed)
          || state.discovery_generation != generation) return false;
      auto& recording = shadow->attachment_depth_recording;
      if (!recording) {
        auto proof = std::make_shared<GuideSubmitProof>();
        proof->expected = window->device.game_queue;
        proof->attachment_depth = true;
        guide_submissions.Register(commands, proof);
        recording = std::move(proof);
      }
      state.pending.push_back({*observation, recording, slot->acquire_id});
      const auto copy = state.census.End(*observation);
      if (!copy.wanted) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
      state.dev_copy_requested_acquire = slot->acquire_id;
#endif
      reversed = copy.reversed;
      depth_key = state.census.Identity(observation->key);
      other_depth = state.census.OtherDepth(observation->key);
      raster_active = state.census.Moving();
      raster_use = copy.jitter;
      if (!observation->clear || !AttachmentDepthCensus::ReversedFromClear(*observation->clear)) {
        // A CLEAR-only pass can precede the scene draws. Only this recording
        // establishes order here. Other commands train direction on submission.
        for (auto prior = state.pending.rbegin(); prior != state.pending.rend(); ++prior) {
          if (prior->acquire == slot->acquire_id && prior->recording == recording
              && prior->use.key == observation->key && prior->use.clear) {
            if (const auto known = AttachmentDepthCensus::ReversedFromClear(*prior->use.clear)) {
              reversed = known;
              break;
            }
          }
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      state.dev_direction_known = reversed.has_value();
#endif
      draws = copy.draws;
    }
  }
  // A later pass in this acquisition may follow an already submitted SDK
  // snapshot. Do not copy a second time for a field that reader has.
  if (const auto* active = SubmittedSrOutput(*slot)) {
    const auto supplied = SubmittedOutputGuides(*slot, *active);
    if (velocity_rank ? supplied.HasMotion() : supplied.depth.buffer != VK_NULL_HANDLE) return false;
  }
  const auto get = window->device.device_proc;
  const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(get(device, "vkCmdPipelineBarrier"));
  const auto copy = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(get(device, "vkCmdCopyImageToBuffer"));
  if (!barrier || !copy) return false;
  const auto desc = api->get_resource_desc({reinterpret_cast<uint64_t>(image)});
  if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.samples != 1) return false;
  NVSDK_NGX_ImageViewInfo_VK input{};
  input.Image = image;
  input.Format = format;
  input.Width = desc.texture.width;
  input.Height = desc.texture.height;
  input.SubresourceRange = range;

  auto* record = TrackSrWrite(target, api, commands, VK_NULL_HANDLE, false, &slot);
  if (!record) return false;
  const auto snapshot = SnapshotGuidePlanes(window.get(), *record, list, nullptr, commands, VK_NULL_HANDLE, barrier, copy,
                                           ComputeShadow::ImageState{layout, range.aspectMask});
  auto& guides = record->guides;
  if (velocity_rank) {
    guides.candidate = snapshot(&input, 0, static_cast<uint32_t>(area.offset.x), static_cast<uint32_t>(area.offset.y),
                                area.extent.width, area.extent.height);
    if (!guides.candidate.buffer) return false;
    guides.candidate_key = candidate_key;
    if (observation) guides.motion_layout = observation->site.Layout(format, observation->peer_format);
    record->velocity_rank = velocity_rank;
    record->discovery_generation = generation;
    record->depth_draws = draws;
    record->acquire = slot->acquire_id;
    return true;
  }
  guides.depth = snapshot(&input, 1, static_cast<uint32_t>(area.offset.x), static_cast<uint32_t>(area.offset.y),
                           area.extent.width, area.extent.height);
  if (!guides.depth.buffer) return false;
  guides.depth.observed_depth = depth_key;
  // This import copies the game's Z bits. An explicit direction resolves
  // the view even when no informative clear has been seen on this image.
  const auto direction = depth_mode.load(std::memory_order_relaxed);
  guides.depth.reversed_known = reversed.has_value() || direction == 1 || direction == 2;
  guides.depth.alternate = other_depth;
  guides.jitter_mixed = raster_use.Mixed();
  if ((raster_use.step || (raster_active && raster_use.still)) && !guides.jitter_mixed) {
    const auto offset = ::scene_feed::vulkan_observer::JitterOf(raster_use.step);
    guides.jitter_known = true;
    guides.jitter_u = offset.x / area.extent.width;
    guides.jitter_v = offset.y / area.extent.height;
  }
  if (WatchCamera() && camera_vk::Owns(device)) {
    record->camera_call = ++camera_calls;
    record->camera_pass = camera_vk::Called(commands, record->camera_call,
        {.depth = image, .width = area.extent.width, .height = area.extent.height, .exact_depth = true});
    record->camera_depth = image;
    record->camera_origin = area.offset;
  }
  guides.depth_inverted = ResolveDepthInverted(scene_depth::RawInverted(reversed) ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0u);
  record->discovery_generation = generation;
  record->depth_draws = draws;
  record->acquire = slot->acquire_id;
  return true;
} catch (...) {
  return false;
}
