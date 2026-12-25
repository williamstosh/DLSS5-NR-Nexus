/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Observe actual Vulkan color transfers only for a selected mixed chain.
// The callbacks follow the application's native record call, not a possibly
// intercepted add-on pre-copy event. No command, fence or wait is inserted.
inline std::atomic_uint64_t mixed_color_configuration{UINT64_MAX};
inline std::mutex mixed_color_observer_mutex;
inline std::atomic_bool mixed_color_observers_attempted{false};
inline std::mutex mixed_color_lifetimes_mutex;
inline std::unordered_map<VkDevice, std::unordered_map<VkImage, std::vector<std::weak_ptr<std::atomic_bool>>>> mixed_color_lifetimes;
inline PFN_vkCmdCopyImage real_mixed_color_copy = nullptr;
inline PFN_vkCmdBlitImage real_mixed_color_blit = nullptr;
inline PFN_vkCmdCopyImage2 real_mixed_color_copy2[2]{};
inline PFN_vkCmdBlitImage2 real_mixed_color_blit2[2]{};
inline detour_guard::Record mixed_color_records[6];
inline thread_local uint32_t mixed_color_depth = 0;

inline bool WholeColorLevel(const VkImageSubresourceLayers& subresource) {
  return subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && subresource.mipLevel == 0
      && subresource.baseArrayLayer == 0 && subresource.layerCount == 1;
}

inline bool WholeColorBox(VkOffset3D offset, VkExtent3D size, VkExtent2D extent) {
  return offset.x == 0 && offset.y == 0 && offset.z == 0 && size.depth == 1
      && size.width == extent.width && size.height == extent.height;
}

inline void ObserveMixedColorTransfer(VkCommandBuffer commands, VkImage source, VkImage destination,
    const VkImageSubresourceLayers& src_layer, VkOffset3D src_offset, VkExtent3D src_size,
    const VkImageSubresourceLayers& dst_layer, VkOffset3D dst_offset, VkExtent3D dst_size) {
  if (source == VK_NULL_HANDLE || destination == VK_NULL_HANDLE || source == destination
      || !WholeColorLevel(src_layer) || !WholeColorLevel(dst_layer)) return;
  const auto configuration = mixed_color_configuration.load(std::memory_order_acquire);
  if (configuration != configuration_generation.load(std::memory_order_relaxed)
      || runtime_lock::State::HeldByThisThread() || InsideDirectCall()) return;
  VkDevice device = VK_NULL_HANDLE;
  {
    std::shared_lock lock(command_lists_mutex);
    const auto found = command_lists.find(commands);
    if (found != command_lists.end() && found->second.device != nullptr) {
      device = reinterpret_cast<VkDevice>(found->second.device->get_native());
    }
  }
  if (device == VK_NULL_HANDLE) return;
  std::shared_ptr<PresentWindow> owner;
  {
    std::shared_lock lock(present_windows.mutex);
    for (const auto& [_, window] : present_windows.windows) {
      if (window->device.device != device || !WholeColorBox(dst_offset, dst_size, window->extent)) continue;
      if (std::ranges::find_if(window->images, [&](const auto& slot) { return slot.image == destination; }) != window->images.end()) {
        owner = window;
        break;
      }
    }
  }
  if (owner == nullptr) return;
  std::shared_lock calls(owner->calls);
  if (!owner->accepting) return;
  std::unique_lock lock(owner->native_guides_mutex);
  const auto found = std::ranges::find_if(owner->images, [&](const auto& slot) { return slot.image == destination; });
  if (found == owner->images.end() || found->acquire_id == 0 || found->acquire_id == found->presented_acquire) return;
  auto& slot = *found;
  MixedColorTransfer transfer{.acquire = slot.acquire_id, .configuration = configuration};
  const bool full_source = WholeColorBox(src_offset, src_size, owner->extent);
  // Recording order across primary command buffers is not submission order.
  // An unrelated whole-image write recorded before any producer can still be
  // submitted after its NR prefix and must invalidate that delivery.
  for (const auto& candidate : slot.native_guides) {
    if (candidate->acquire != slot.acquire_id || !candidate->mixed_prefix
        || candidate->mixed_prefix->configuration != configuration) continue;
    if (full_source && candidate->prefix_color == source && candidate->prefix_color_live != nullptr
        && candidate->prefix_color_live->load(std::memory_order_acquire)) {
      transfer.prefixes.push_back(candidate->proof);
    }
  }
  transfer.proof = std::make_shared<GuideSubmitProof>();
  transfer.proof->expected = owner->device.game_queue;
  guide_submissions.Register(commands, transfer.proof);
  slot.mixed_transfers.push_back(std::move(transfer));
}

// A resource destroyed after its recorded copy still has that exact copy
// receipt. Revocation prevents a reused VkImage handle from lending it to
// a later, unrelated copy.
inline void OnMixedColorResourceDestroyed(reshade::api::device* api, reshade::api::resource resource) {
  if (api == nullptr || api->get_api() != reshade::api::device_api::vulkan
      || mixed_color_configuration.load(std::memory_order_acquire) == UINT64_MAX) return;
  const auto device = reinterpret_cast<VkDevice>(api->get_native());
  const auto image = reinterpret_cast<VkImage>(resource.handle);
  std::lock_guard lock(mixed_color_lifetimes_mutex);
  const auto owner = mixed_color_lifetimes.find(device);
  if (owner == mixed_color_lifetimes.end()) return;
  const auto found = owner->second.find(image);
  if (found == owner->second.end()) return;
  for (const auto& ref : found->second) {
    if (const auto live = ref.lock()) live->store(false, std::memory_order_release);
  }
  owner->second.erase(found);
  if (owner->second.empty()) mixed_color_lifetimes.erase(owner);
}

struct MixedColorCall {
  bool outermost = mixed_color_depth++ == 0;
  ~MixedColorCall() { --mixed_color_depth; }
};

template <typename Region>
inline void ObserveMixedCopyRegions(VkCommandBuffer commands, VkImage source, VkImage destination,
    uint32_t count, const Region* regions) {
  if (regions == nullptr || mixed_color_configuration.load(std::memory_order_relaxed)
      != configuration_generation.load(std::memory_order_relaxed)) return;
  for (uint32_t i = 0; i < count; ++i) {
    const auto& r = regions[i];
    ObserveMixedColorTransfer(commands, source, destination,
        r.srcSubresource, r.srcOffset, r.extent, r.dstSubresource, r.dstOffset, r.extent);
  }
}

template <typename Region>
inline void ObserveMixedBlitRegions(VkCommandBuffer commands, VkImage source, VkImage destination,
    uint32_t count, const Region* regions) {
  if (regions == nullptr || mixed_color_configuration.load(std::memory_order_relaxed)
      != configuration_generation.load(std::memory_order_relaxed)) return;
  const auto box = [](const VkOffset3D (&offsets)[2]) {
    const VkOffset3D origin{std::min(offsets[0].x, offsets[1].x), std::min(offsets[0].y, offsets[1].y),
        std::min(offsets[0].z, offsets[1].z)};
    const VkExtent3D size{static_cast<uint32_t>(std::max(offsets[0].x, offsets[1].x) - origin.x),
        static_cast<uint32_t>(std::max(offsets[0].y, offsets[1].y) - origin.y),
        static_cast<uint32_t>(std::max(offsets[0].z, offsets[1].z) - origin.z)};
    return std::pair{origin, size};
  };
  for (uint32_t i = 0; i < count; ++i) {
    const auto& r = regions[i];
    const auto [src, src_size] = box(r.srcOffsets);
    const auto [dst, dst_size] = box(r.dstOffsets);
    ObserveMixedColorTransfer(commands, source, destination,
        r.srcSubresource, src, src_size, r.dstSubresource, dst, dst_size);
  }
}

inline void VKAPI_CALL HookedMixedColorCopy(VkCommandBuffer commands, VkImage source, VkImageLayout source_layout,
    VkImage destination, VkImageLayout destination_layout, uint32_t count, const VkImageCopy* regions) {
  const MixedColorCall scope;
  const CallbackScope callback;
  real_mixed_color_copy(commands, source, source_layout, destination, destination_layout, count, regions);
  if (callback && scope.outermost) GuardHook([&] { ObserveMixedCopyRegions(commands, source, destination, count, regions); });
}

inline void VKAPI_CALL HookedMixedColorBlit(VkCommandBuffer commands, VkImage source, VkImageLayout source_layout,
    VkImage destination, VkImageLayout destination_layout, uint32_t count, const VkImageBlit* regions, VkFilter filter) {
  const MixedColorCall scope;
  const CallbackScope callback;
  real_mixed_color_blit(commands, source, source_layout, destination, destination_layout, count, regions, filter);
  if (callback && scope.outermost) GuardHook([&] { ObserveMixedBlitRegions(commands, source, destination, count, regions); });
}

template <size_t Slot>
inline void VKAPI_CALL HookedMixedColorCopy2(VkCommandBuffer commands, const VkCopyImageInfo2* info) {
  const MixedColorCall scope;
  const CallbackScope callback;
  real_mixed_color_copy2[Slot](commands, info);
  if (callback && scope.outermost && info != nullptr) GuardHook([&] {
    ObserveMixedCopyRegions(commands, info->srcImage, info->dstImage, info->regionCount, info->pRegions);
  });
}

template <size_t Slot>
inline void VKAPI_CALL HookedMixedColorBlit2(VkCommandBuffer commands, const VkBlitImageInfo2* info) {
  const MixedColorCall scope;
  const CallbackScope callback;
  real_mixed_color_blit2[Slot](commands, info);
  if (callback && scope.outermost && info != nullptr) GuardHook([&] {
    ObserveMixedBlitRegions(commands, info->srcImage, info->dstImage, info->regionCount, info->pRegions);
  });
}

inline const detour_guard::Hook kMixedColorHooks[]{
    {"vkCmdCopyImage", reinterpret_cast<void**>(&real_mixed_color_copy), reinterpret_cast<void*>(&HookedMixedColorCopy), &mixed_color_records[0]},
    {"vkCmdBlitImage", reinterpret_cast<void**>(&real_mixed_color_blit), reinterpret_cast<void*>(&HookedMixedColorBlit), &mixed_color_records[1]},
    {"vkCmdCopyImage2", reinterpret_cast<void**>(&real_mixed_color_copy2[0]), reinterpret_cast<void*>(&HookedMixedColorCopy2<0>), &mixed_color_records[2]},
    {"vkCmdCopyImage2KHR", reinterpret_cast<void**>(&real_mixed_color_copy2[1]), reinterpret_cast<void*>(&HookedMixedColorCopy2<1>), &mixed_color_records[3]},
    {"vkCmdBlitImage2", reinterpret_cast<void**>(&real_mixed_color_blit2[0]), reinterpret_cast<void*>(&HookedMixedColorBlit2<0>), &mixed_color_records[4]},
    {"vkCmdBlitImage2KHR", reinterpret_cast<void**>(&real_mixed_color_blit2[1]), reinterpret_cast<void*>(&HookedMixedColorBlit2<1>), &mixed_color_records[5]},
};

inline void EnsureMixedColorObservers(VkDevice device) {
  if (mixed_color_observers_attempted.load(std::memory_order_acquire) || device == VK_NULL_HANDLE) return;
  std::lock_guard lock(mixed_color_observer_mutex);
  if (mixed_color_observers_attempted.load(std::memory_order_relaxed)) return;
  // NextDeviceLink captured ReShade's downstream dispatch during device
  // creation. Observe the transfer after it actually reaches that layer.
  const auto owner = NativeWsiDeviceFor(device);
  const auto proc = (owner != nullptr ? owner->dispatch.device_proc : nullptr);
  if (proc == nullptr) return;
  real_mixed_color_copy = reinterpret_cast<PFN_vkCmdCopyImage>(proc(device, "vkCmdCopyImage"));
  real_mixed_color_blit = reinterpret_cast<PFN_vkCmdBlitImage>(proc(device, "vkCmdBlitImage"));
  real_mixed_color_copy2[0] = reinterpret_cast<PFN_vkCmdCopyImage2>(proc(device, "vkCmdCopyImage2"));
  real_mixed_color_copy2[1] = reinterpret_cast<PFN_vkCmdCopyImage2>(proc(device, "vkCmdCopyImage2KHR"));
  real_mixed_color_blit2[0] = reinterpret_cast<PFN_vkCmdBlitImage2>(proc(device, "vkCmdBlitImage2"));
  real_mixed_color_blit2[1] = reinterpret_cast<PFN_vkCmdBlitImage2>(proc(device, "vkCmdBlitImage2KHR"));
  if (real_mixed_color_copy2[0] == real_mixed_color_copy2[1]) real_mixed_color_copy2[1] = nullptr;
  if (real_mixed_color_blit2[0] == real_mixed_color_blit2[1]) real_mixed_color_blit2[1] = nullptr;
  const size_t resolved = std::count_if(std::begin(kMixedColorHooks), std::end(kMixedColorHooks),
      [](const auto& hook) { return *hook.real != nullptr; });
  size_t failures = 0;
  const auto attached = detour_guard::AttachAll(kMixedColorHooks, &failures);
  mixed_color_observers_attempted.store(attached != 0 || failures != 0, std::memory_order_release);
  if (attached != 0 || failures != 0) {
    Log(attached == resolved ? reshade::log::level::info : reshade::log::level::warning,
        "Vulkan mixed NR color transfer observers: resolved=" + std::to_string(resolved)
            + " attached=" + std::to_string(attached) + " failed=" + std::to_string(failures));
  }
}

inline void ArmMixedColorObservation(VkDevice device, uint64_t configuration) {
  EnsureMixedColorObservers(device);
  mixed_color_configuration.store(configuration, std::memory_order_release);
}

inline void UninstallMixedColorObservers() {
  std::lock_guard lock(mixed_color_observer_mutex);
  mixed_color_configuration.store(UINT64_MAX, std::memory_order_release);
  {
    std::lock_guard lifetimes(mixed_color_lifetimes_mutex);
    mixed_color_lifetimes.clear();
  }
  for (const auto& hook : kMixedColorHooks) {
    if (hook.record->target != nullptr) NoteDetourRemoval(detour_guard::Detach(hook));
  }
  mixed_color_observers_attempted = false;
}

// Successful native SR can establish a default recommendation even with NR
// and guide consumers off. Direct swapchain images use the actual acquisition
// and existing game-queue submission proof, without allocating guide copies.
inline void ObserveVulkanNativeMd(VkCommandBuffer commands, const NVSDK_NGX_Parameter* parameters,
    uint32_t declared_width, uint32_t declared_height) {
  if (!commands || !parameters || auto_fg_native_md_observed.load(std::memory_order_relaxed)) return;
  const auto get = [&](const char* name) -> const NVSDK_NGX_ImageViewInfo_VK* {
    void* pointer = nullptr;
    if (NVSDK_NGX_FAILED(parameters->Get(name, &pointer)) || !pointer) return nullptr;
    const auto& resource = *static_cast<const NVSDK_NGX_Resource_VK*>(pointer);
    if (resource.Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW) return nullptr;
    const auto& view = resource.Resource.ImageViewInfo;
    return view.Image && view.ImageView && view.Width > 1 && view.Height > 1
        && view.SubresourceRange.layerCount == 1 && view.SubresourceRange.levelCount == 1 ? &view : nullptr;
  };
  const auto* output = get(NVSDK_NGX_Parameter_Output);
  if (!output || output->SubresourceRange.baseMipLevel || output->SubresourceRange.baseArrayLayer) return;
  reshade::api::device* api = nullptr;
  reshade::api::command_list* list = nullptr;
  {
    std::shared_lock lock(command_lists_mutex);
    if (const auto found = command_lists.find(commands); found != command_lists.end()) {
      list = found->second.list;
      api = found->second.device;
    }
  }
  if (!list || !api) return;
  const auto native = reinterpret_cast<VkDevice>(api->get_native());
  // Do not infer that an arbitrary same-size intermediate is a swapchain
  // image. The real snapshot/normalized delivery handles intermediate SR.
  std::shared_ptr<PresentWindow> owner;
  {
    std::shared_lock lock(present_windows.mutex);
    for (const auto& [_, candidate] : present_windows.windows) {
      if (candidate->device.device != native || !std::ranges::any_of(candidate->images,
          [&](const PresentSlot& slot) { return slot.image == output->Image; })) continue;
      if (owner) return;
      owner = candidate;
    }
  }
  if (!owner || owner->native_md_confirmed.load(std::memory_order_relaxed)) return;
  std::shared_lock calls(owner->calls);
  if (!owner->accepting || !owner->device.game_queue
      || output->Width != owner->extent.width || output->Height != owner->extent.height
      || (declared_width && declared_width != output->Width)
      || (declared_height && declared_height != output->Height)) return;
  const auto* motion = get(NVSDK_NGX_Parameter_MotionVectors);
  const auto* depth = get(NVSDK_NGX_Parameter_Depth);
  const auto* shadow = list->get_private_data<ComputeShadow>();
  if (!motion || !depth || !shadow) return;
  const auto tracked = [&](const NVSDK_NGX_ImageViewInfo_VK& view) {
    const auto state = shadow->image_states.find(reinterpret_cast<uint64_t>(view.Image));
    return state != shadow->image_states.end() && state->second.layout != VK_IMAGE_LAYOUT_UNDEFINED
        && state->second.layout != VK_IMAGE_LAYOUT_PREINITIALIZED;
  };
  const bool motion_format = motion->SubresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT
      && (motion->Format == VK_FORMAT_R16G16_SFLOAT || motion->Format == VK_FORMAT_R32G32_SFLOAT
          || motion->Format == VK_FORMAT_R16G16_SNORM);
  const auto depth_aspect = depth->SubresourceRange.aspectMask;
  const bool depth_format = (depth_aspect == VK_IMAGE_ASPECT_COLOR_BIT
        && (depth->Format == VK_FORMAT_R32_SFLOAT || depth->Format == VK_FORMAT_R16_SFLOAT
            || depth->Format == VK_FORMAT_R16_UNORM))
      || ((depth_aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
          && (depth->Format == VK_FORMAT_D32_SFLOAT || depth->Format == VK_FORMAT_D16_UNORM
              || depth->Format == VK_FORMAT_D24_UNORM_S8_UINT));
  const auto device = reinterpret_cast<uintptr_t>(native);
  if (!fg_route_recommendation::NativeMdEvidence{
      .motion = reinterpret_cast<uintptr_t>(motion->Image), .depth = reinterpret_cast<uintptr_t>(depth->Image),
      .color = reinterpret_cast<uintptr_t>(output->Image), .motion_device = tracked(*motion) ? device : 0,
      .depth_device = tracked(*depth) ? device : 0, .output_device = device, .matched_output = true,
      .valid_motion = motion_format, .valid_depth = depth_format}.Confirmed()) return;
  std::unique_lock slots(owner->native_guides_mutex);
  const auto slot = std::ranges::find_if(owner->images, [&](const PresentSlot& item) { return item.image == output->Image; });
  if (slot == owner->images.end() || !slot->acquire_id || slot->acquire_id == slot->presented_acquire
      || (slot->native_md_acquire == slot->acquire_id && slot->native_md_proof
          && !slot->native_md_proof->recording_ended.load(std::memory_order_acquire))) return;
  slot->native_md_acquire = slot->acquire_id;
  slot->native_md_proof = std::make_shared<GuideSubmitProof>();
  slot->native_md_proof->expected = owner->device.game_queue;
  guide_submissions.Register(commands, slot->native_md_proof);
}

// This helper is included inside vk after the active Present owner is known.
inline uint32_t RecordNativePresentGuides(
    VkCommandBuffer commands, const NVSDK_NGX_Parameter* parameters,
    const FeatureState& feature, uint32_t create_flags, const NrGroupReceipt* prefix = nullptr,
    uint64_t mixed_configuration = 0, bool mixed_source_success = true) {
  using namespace reshade::api;
  const auto policy = present_guides.load(std::memory_order_relaxed);
  const bool fg = VulkanFgGuidesRequested();
  const bool mixed_observation = mixed_configuration != 0
      && mixed_configuration == configuration_generation.load(std::memory_order_relaxed);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (mixed_observation) ++dev_mixed_association.attempts;
#endif
  const bool mixed_prefix = mixed_observation && mixed_source_success && prefix != nullptr
      && prefix->configuration == mixed_configuration
      && prefix->source_generation != 0 && prefix->source_generation == feature.source_generation
      && prefix->source_sequence != 0 && prefix->source_sequence == feature.sr_sequence
      && prefix->completed_passes != 0;
  const bool nr = enabled.load(std::memory_order_relaxed)
      && (hook_point.load(std::memory_order_relaxed) == kHookPresent || mixed_prefix)
      && policy != kPresentGuidesNever && temporal_vulkan_present_ready.load(std::memory_order_relaxed);
  const bool dlaa = EffectiveNativeDlaaEnabled();
  if (!fg && !nr && !dlaa && !mixed_observation) return 0;

  auto* block = const_cast<NVSDK_NGX_Parameter*>(parameters);
  const auto get_resource = [&](const char* name) -> const NVSDK_NGX_ImageViewInfo_VK* {
    void* pointer = nullptr;
    if (NVSDK_NGX_FAILED(block->Get(name, &pointer)) || pointer == nullptr) return nullptr;
    const auto& resource = *static_cast<const NVSDK_NGX_Resource_VK*>(pointer);
    if (resource.Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW) return nullptr;
    const auto& image = resource.Resource.ImageViewInfo;
    if (image.Image == VK_NULL_HANDLE || image.ImageView == VK_NULL_HANDLE || image.Width == 0 || image.Height == 0) return nullptr;
    return &image;
  };
  const auto* output = get_resource(NVSDK_NGX_Parameter_Output);
  if (output == nullptr || output->SubresourceRange.baseMipLevel != 0 || output->SubresourceRange.baseArrayLayer != 0) return 0;
  command_list* list = nullptr;
  reshade::api::device* api = nullptr;
  {
    std::shared_lock lock(command_lists_mutex);
    if (const auto found = command_lists.find(commands); found != command_lists.end()) {
      list = found->second.list;
      api = found->second.device;
    }
  }
  if (list == nullptr || api == nullptr) return 0;
  const auto* shadow = list->get_private_data<ComputeShadow>();
  if (shadow == nullptr) return 0;
  const auto native = reinterpret_cast<VkDevice>(api->get_native());
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto diagnose_depth = [&](bool has_owner) {
    const auto* input = get_resource(NVSDK_NGX_Parameter_Depth);
    if (!input || (input->Format != VK_FORMAT_D24_UNORM_S8_UINT && !fg)) return;
    const auto& events = shadow->depth_pass_diagnostics;
    const auto tracked = shadow->image_states.find(reinterpret_cast<uint64_t>(input->Image));
    const bool exact_end = shadow->native_depth_pass.ended.image == input->Image;
    const bool explicit_layout = tracked != shadow->image_states.end();
    const bool informative = exact_end || explicit_layout || events.nested_public_begins != 0;
    static std::array<std::atomic_int64_t, 4> next_observation{};
    auto& next = next_observation[(has_owner ? 2 : 0) + (informative ? 1 : 0)];
    const auto now = SteadyNowNs();
    auto earliest = next.load(std::memory_order_relaxed);
    if (now < earliest || !next.compare_exchange_strong(earliest, now + 2'000'000'000, std::memory_order_relaxed)) return;
    try {
      size_t windows = 0, acquired = 0;
      {
        std::shared_lock lock(present_windows.mutex);
        for (const auto& [identity, window] : present_windows.windows) {
          if (window->device.device != native || !window->mfg || !window->Output().fg || window->extent.width != output->Width
              || window->extent.height != output->Height) continue;
          ++windows;
          std::shared_lock slots(window->native_guides_mutex);
          for (const auto& item : window->images) {
            if (item.acquire_id != 0 && item.acquire_id != item.presented_acquire) ++acquired;
          }
        }
      }
      const auto describe = [&](const NVSDK_NGX_ImageViewInfo_VK* view) -> std::string {
        if (!view) return "missing";
        const resource image{reinterpret_cast<uint64_t>(view->Image)};
        const auto state = shadow->image_states.find(image.handle);
        return std::to_string(view->Width) + "x" + std::to_string(view->Height)
            + "/" + std::to_string(view->Format) + "/" + std::to_string(static_cast<uint32_t>(api->get_resource_desc(image).usage))
            + "/" + std::to_string(state == shadow->image_states.end() ? -1 : static_cast<int32_t>(state->second.layout));
      };
      Log(reshade::log::level::info, std::string("NexusVkDepthRoot owner=")
          + (has_owner ? "window" : "offscreen_or_unavailable")
          + " begins=" + std::to_string(events.native_begins)
          + " public_inside=" + std::to_string(events.nested_public_begins)
          + " public_preserved=" + std::to_string(events.preserved_public_begins)
          + " ends=" + std::to_string(events.native_ends)
          + " exact_end=" + std::to_string(exact_end)
          + " explicit=" + std::to_string(explicit_layout)
          + " mfg_windows=" + std::to_string(windows)
          + " acquired=" + std::to_string(acquired)
          + " sr=" + describe(output)
          + " motion=" + describe(get_resource(NVSDK_NGX_Parameter_MotionVectors))
          + " depth=" + describe(input));
    } catch (...) {}
  };
#endif
  std::shared_ptr<PresentWindow> owner;
  PresentSlot* slot = nullptr;
  bool has_owner = false;
  {
    std::shared_lock lock(present_windows.mutex);
    size_t matching_outputs = 0;
    for (const auto& [identity, window] : present_windows.windows) {
      if (window->device.device != native
          || (!window->CanPresentNr() && !window->Output().fg && (!dlaa || !window->dlaa_color))) continue;
      const auto image = std::ranges::find_if(window->images, [&](const PresentSlot& item) { return item.image == output->Image; });
      if (image != window->images.end()) {
        owner = window;
        slot = &*image;
        break;
      }
      if ((fg || nr || mixed_observation) && window->extent.width == output->Width && window->extent.height == output->Height) {
        ++matching_outputs;
        const auto route = window->Output();
        if ((route.dxgi && ((fg && route.fg) || (nr && route.video)))
            || (mixed_observation && window->CanPresentNr())) {
          owner = window;
        }
      }
    }
    // A full-size SR intermediate can feed a single active DXGI output.
    // The acquisition below and its actual queue submission delimit use.
    if (!slot && matching_outputs != 1) owner.reset();
    // A retired window can outlive its borrowed DXGI presenter. Read the
    // installed route while the registry still protects that presenter.
    has_owner = owner != nullptr && owner->device.game_queue != VK_NULL_HANDLE
        && (((nr || mixed_observation) && owner->CanPresentNr()) || (fg && owner->Output().fg) || (dlaa && owner->dlaa_color));
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  diagnose_depth(has_owner);
#endif
  if (!has_owner) return 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (mixed_observation) ++dev_mixed_association.owners;
#endif
  if (mixed_observation) ArmMixedColorObservation(native, mixed_configuration);
  std::shared_lock calls(owner->calls);
  if (!owner->accepting) return 0;
  // Sub-view output must never supply whole-window motion or depth.
  const auto& extent = owner->extent;
  const bool cropped_output = GetInt(parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects,
                                      feature.output_subrects_enabled ? 1 : 0) != 0;
  if (output->Width != extent.width || output->Height != extent.height
      || (feature.declared_output_width != 0 && feature.declared_output_width != extent.width)
      || (feature.declared_output_height != 0 && feature.declared_output_height != extent.height)
      || (cropped_output && (GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X) != 0
                         || GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y) != 0))) return 0;

  const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(owner->device.device_proc(native, "vkCmdPipelineBarrier"));
  const auto copy = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(owner->device.device_proc(native, "vkCmdCopyImageToBuffer"));
  if (barrier == nullptr || copy == nullptr) return 0;
  std::unique_lock lock(owner->native_guides_mutex);
  const bool intermediate = slot == nullptr;
  if (intermediate) {
    for (auto& image : owner->images) {
      if (!image.acquire_id || image.acquire_id == image.presented_acquire) continue;
      if (slot) {
#if defined(NR_NEXUS_DEV_CONTROL)
        if (mixed_observation) ++dev_mixed_association.acquire_misses;
#endif
        return 0;
      }
      slot = &image;
    }
  }
  if (!slot || !slot->acquire_id || slot->acquire_id == slot->presented_acquire) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (mixed_observation) ++dev_mixed_association.acquire_misses;
#endif
    return 0;
  }
  const auto motion = get_resource(NVSDK_NGX_Parameter_MotionVectors);
  const auto depth = get_resource(NVSDK_NGX_Parameter_Depth);
  if (!mixed_observation && motion == nullptr && depth == nullptr) return 0;

  auto reuse = std::ranges::find_if(slot->native_guides, [&](const auto& record) {
    return record->acquire != slot->acquire_id && record->proof->recording_ended.load(std::memory_order_acquire);
  });
  if (reuse == slot->native_guides.end()) {
    reuse = slot->native_guides.emplace(slot->native_guides.end(), std::make_unique<PresentNativeRecording>());
  }
  auto& record = **reuse;
  record.api = api;
  record.acquire = slot->acquire_id;
  record.intermediate = intermediate;
  record.guides = {};
  record.mixed_configuration = mixed_observation ? mixed_configuration : 0;
  record.mixed_source_success = mixed_observation && mixed_source_success
      && feature.source_generation != 0 && feature.sr_sequence != 0;
  record.mixed_prefix.reset();
  record.prefix_color = VK_NULL_HANDLE;
  record.prefix_color_live.reset();
  if (mixed_prefix) {
    record.mixed_prefix = *prefix;
    record.prefix_color = output->Image;
    record.prefix_color_live = std::make_shared<std::atomic_bool>(true);
    {
      std::lock_guard lifetimes(mixed_color_lifetimes_mutex);
      auto& entries = mixed_color_lifetimes[native][output->Image];
      std::erase_if(entries, [](const auto& ref) { return ref.expired(); });
      entries.emplace_back(record.prefix_color_live);
    }

  }
  record.proof = std::make_shared<GuideSubmitProof>();
  record.proof->expected = owner->device.game_queue;
  guide_submissions.Register(commands, record.proof);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (mixed_observation) {
    ++dev_mixed_association.records;
    if (mixed_prefix) ++dev_mixed_association.completed_prefixes;
  }
#endif
  if (!mixed_source_success || (!fg && !nr && !dlaa)) return 0;
  const auto snapshot = [&](const NVSDK_NGX_ImageViewInfo_VK* input, uint32_t index, uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height) {
    if (input == nullptr || width == 0 || height == 0 || x > input->Width || width > input->Width - x
        || y > input->Height || height > input->Height - y || input->Image == output->Image) {
      return vulkan_backend::NativeGuidePlane{};
    }
    const auto& subresource = input->SubresourceRange;
    if (subresource.levelCount != 1 || subresource.layerCount != 1) return vulkan_backend::NativeGuidePlane{};
    const reshade::api::resource image{reinterpret_cast<uint64_t>(input->Image)};
    const auto desc = api->get_resource_desc(image);
    std::optional<ComputeShadow::ImageState> state;
    if (const auto explicit_state=shadow->image_states.find(image.handle); explicit_state!=shadow->image_states.end()) {
      state = explicit_state->second;
    } else if (index==1 && input->Format==VK_FORMAT_D24_UNORM_S8_UINT) {
      const auto& final = shadow->native_depth_pass.ended;
      if (final.image == input->Image) {
        state = ComputeShadow::ImageState{final.state.layout, final.state.aspects};
      }
    }
    // When a different recording prepared depth, we have the NGX sampled
    // view but no proof of the attachment layout to transition for a copy.
    const bool sample_depth = !state && index == 1 && owner->mfg
        && (subresource.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
        && desc.type == resource_type::texture_2d && desc.texture.samples == 1
        && (desc.usage & resource_usage::shader_resource) != 0
        && state_restore.load(std::memory_order_relaxed) != 0 && owner->sr_depth.Ensure(api);
    if (!sample_depth && (!state || state->layout == VK_IMAGE_LAYOUT_UNDEFINED
        || state->layout == VK_IMAGE_LAYOUT_PREINITIALIZED || (desc.usage & resource_usage::copy_source) == 0)) {
      return vulkan_backend::NativeGuidePlane{};
    }
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t bytes = 0;
    VkImageAspectFlags copy_aspects = subresource.aspectMask;
    uint32_t pitch_alignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    if (sample_depth) {
      format = DXGI_FORMAT_R32_FLOAT;
      bytes = 4;
    } else if (index == 0 && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
      switch (input->Format) {
        case VK_FORMAT_R16G16_SFLOAT: format = DXGI_FORMAT_R16G16_FLOAT; bytes = 4; break;
        case VK_FORMAT_R32G32_SFLOAT: format = DXGI_FORMAT_R32G32_FLOAT; bytes = 8; break;
        case VK_FORMAT_R16G16_SNORM: format = DXGI_FORMAT_R16G16_SNORM; bytes = 4; break;
        default: break;
      }
    } else if (index == 1 && input->Format == VK_FORMAT_D24_UNORM_S8_UINT) {
      const auto packed = vulkan_backend::D24S8Transfer(
          subresource.aspectMask, state->aspects, state->layout);
      if (!packed) return vulkan_backend::NativeGuidePlane{};
      copy_aspects = packed;
      format = DXGI_FORMAT_R24G8_TYPELESS;
      bytes = 4;
      pitch_alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
    } else if (index == 1 && subresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) {
      switch (input->Format) {
        case VK_FORMAT_D32_SFLOAT: format = DXGI_FORMAT_R32_FLOAT; bytes = 4; break;
        case VK_FORMAT_D16_UNORM: format = DXGI_FORMAT_R16_UNORM; bytes = 2; break;
        default: break;
      }
    } else if (index == 1 && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
      switch (input->Format) {
        case VK_FORMAT_R32_SFLOAT: format = DXGI_FORMAT_R32_FLOAT; bytes = 4; break;
        case VK_FORMAT_R16_SFLOAT: format = DXGI_FORMAT_R16_FLOAT; bytes = 2; break;
        case VK_FORMAT_R16_UNORM: format = DXGI_FORMAT_R16_UNORM; bytes = 2; break;
        default: break;
      }
    }
    if (bytes == 0 || width > (UINT32_MAX - (pitch_alignment - 1u)) / bytes) return vulkan_backend::NativeGuidePlane{};
    const uint32_t pitch = (width * bytes + (pitch_alignment - 1u)) & ~(pitch_alignment - 1u);
    auto transition_range = subresource;
    if (format == DXGI_FORMAT_R24G8_TYPELESS) {
      transition_range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    const uint64_t required = uint64_t{pitch} * height;
    auto& memory = record.buffers[index];
    if (memory.handle == 0 || record.capacity[index] < required) {
      reshade::api::resource replacement;
      resource_desc allocation(required, memory_heap::gpu_only, resource_usage::copy_source | resource_usage::copy_dest);
      if (index == 1 && owner->mfg) {
        allocation.usage |= resource_usage::unordered_access;
        allocation.buffer.stride = sizeof(float);
      }
      if (!api->create_resource(allocation, nullptr, resource_usage::copy_dest, &replacement)) return vulkan_backend::NativeGuidePlane{};
      if (memory.handle != 0) {
        api->destroy_resource(memory);
      }
      memory = replacement;
      record.capacity[index] = required;
    }
    const auto buffer = reinterpret_cast<VkBuffer>(memory.handle);
    if (sample_depth) {
      const auto& sampler = owner->sr_depth;
      const resource_view sampled{reinterpret_cast<uint64_t>(input->ImageView)};
      const buffer_range destination{memory, 0, required};
      const uint32_t constants[]{x, y, width, height, pitch / bytes};
      const VkBufferMemoryBarrier writable{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .buffer = buffer, .size = required};
      barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
          0, nullptr, 1, &writable, 0, nullptr);
      list->bind_pipeline(pipeline_stage::all_compute, sampler.program);
      list->push_descriptors(shader_stage::all_compute, sampler.layout, 0,
          {{}, 0, 0, 1, descriptor_type::texture_shader_resource_view, &sampled});
      list->push_descriptors(shader_stage::all_compute, sampler.layout, 0,
          {{}, 1, 0, 1, descriptor_type::shader_storage_buffer, &destination});
      list->push_constants(shader_stage::all_compute, sampler.layout, 1, 0, 5, constants);
      list->dispatch((width + 15u) / 16u, (height + 15u) / 16u, 1);
      RestoreComputeState(list);
      return vulkan_backend::NativeGuidePlane{.buffer = buffer, .format = format, .extent = {width, height},
          .row_bytes = pitch, .pixel_bytes = bytes};
    }
    VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = state->layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = input->Image, .subresourceRange = transition_range};
    const VkBufferMemoryBarrier writable{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buffer, .size = required};
    barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        0, nullptr, 1, &writable, 1, &transition);
    const VkBufferImageCopy region{.bufferRowLength = pitch / bytes, .bufferImageHeight = height,
        .imageSubresource = {.aspectMask = copy_aspects, .mipLevel = subresource.baseMipLevel,
            .baseArrayLayer = subresource.baseArrayLayer, .layerCount = 1},
        .imageOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0},
        .imageExtent = {width, height, 1}};
    copy(commands, input->Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    std::swap(transition.oldLayout, transition.newLayout);
    transition.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    transition.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
        0, nullptr, 0, nullptr, 1, &transition);
    return vulkan_backend::NativeGuidePlane{.buffer = buffer, .format = format, .extent = {width, height},
        .row_bytes = pitch, .pixel_bytes = bytes};
  };
  const uint32_t render_width = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,
                                       depth != nullptr ? depth->Width : extent.width);
  const uint32_t render_height = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height,
                                        depth != nullptr ? depth->Height : extent.height);
  if (motion != nullptr) {
    const auto x = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X);
    const auto y = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y);
    const auto geometry = ResolveMotionWindow(create_flags, x, y, render_width, render_height,
        extent.width, extent.height, motion->Width, motion->Height);
    FeatureState scale;
    scale.has_motion_scale_x = GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_MV_Scale_X, scale.motion_scale_x);
    scale.has_motion_scale_y = GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_MV_Scale_Y, scale.motion_scale_y);
    ResolveMotionScale(&scale);
    if (!geometry.outside && geometry.width != 0 && geometry.height != 0
        && std::isfinite(scale.motion_scale_x) && std::isfinite(scale.motion_scale_y)) {
      record.guides.motion = snapshot(motion, 0, x, y, geometry.width, geometry.height);
      record.guides.motion_to_uv_x = scale.motion_scale_x / geometry.width;
      record.guides.motion_to_uv_y = scale.motion_scale_y / geometry.height;
    }
  }
  if (depth != nullptr) {
    record.guides.depth = snapshot(depth, 1, GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X),
        GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y), render_width, render_height);
    record.guides.depth_inverted = ResolveDepthInverted(create_flags);
  }
  auto& guides = record.guides;
  guides.motion_jittered = (create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
  float jitter_x = 0.f, jitter_y = 0.f;
  guides.jitter_known = render_width != 0 && render_height != 0
      && GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_X, jitter_x)
      && GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_Y, jitter_y)
      && std::isfinite(jitter_x) && std::isfinite(jitter_y);
  if (guides.jitter_known) {
    guides.jitter_u = jitter_x / render_width;
    guides.jitter_v = jitter_y / render_height;
  }
  return (guides.motion.buffer != VK_NULL_HANDLE && (!guides.motion_jittered || guides.jitter_known) ? 1u : 0u)
      | (guides.depth.buffer != VK_NULL_HANDLE ? 2u : 0u);
}
