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

struct PresentSrTarget {
  std::shared_ptr<PresentWindow> owner;
  PresentSlot* slot = nullptr;
  bool copy_guides = false;
  bool ambiguous_output = false;
};

// A game SR call may write a private image. Present NR and FG can use
// its fields on the single matching output and acquisition.
inline PresentSrTarget FindSrTarget(VkDevice device, VkImage color, VkExtent2D extent,
                                   const scene_feed::Demand& demand, bool observe_sr, bool mixed, bool lite = false) {
  std::shared_lock lock(present_windows.mutex);
  PresentSrTarget target, acquired, reader;
  const bool fg_only = demand.fg && !demand.nr && !mixed;
  size_t matching_outputs = 0, acquired_outputs = 0, acquired_readers = 0;
  for (const auto& [identity, window] : present_windows.windows) {
    if (window->device.device != device) continue;
    // A selected attachment has no output color and may be render-sized.
    // Only a single outstanding output on this device can own its snapshot.
    const auto slot = color ? std::ranges::find(window->images, color, &PresentSlot::image) : window->images.end();
    const bool same_size = !color || (window->extent.width == extent.width && window->extent.height == extent.height);
    if (!same_size && !(lite && slot != window->images.end())) {
      if (slot != window->images.end()) return {};
      continue;
    }
    ++matching_outputs;
    // A retired window can outlive its borrowed DXGI presenter. Inspect the
    // installed route while the registry still protects that presenter.
    const auto route = window->Output();
    const bool observe = observe_sr && !route.video;
    const bool copy = ((demand.nr || mixed) && window->CanPresentNr()) || (demand.fg && route.fg);
    if (slot != window->images.end()) {
      if (!copy && !observe) return {};
      target = {.owner = window, .slot = &*slot, .copy_guides = copy && same_size};
      break;
    }
    const bool associated = (demand.fg && route.fg) || (route.dxgi && demand.nr && route.video)
        || (mixed && window->CanPresentNr()) || (demand.nr && window->nr_capable);
    if (observe || associated) target = {.owner = window, .copy_guides = associated};
    // Hot-enable capability and guide demand do not identify the color
    // destination. Count every acquired output of the matching size.
    if (present_windows.windows.size() > 1) {
      std::shared_lock slots(window->native_guides_mutex);
      if (std::ranges::any_of(window->images, [](const auto& image) {
            return image.acquire_id && image.acquire_id != image.presented_acquire;
          })) {
        acquired = (observe || associated) ? target : PresentSrTarget{};
        ++acquired_outputs;
        if (color && !fg_only && copy && associated) {
          reader = acquired;
          ++acquired_readers;
        }
      }
    }
  }
  if (!target.slot && matching_outputs != 1) {
    if (acquired_outputs == 1) {
      target = acquired;
    } else if (acquired_readers == 1) {
      // Preserve the sole NR reader without claiming its sibling's SR.
      target = reader;
      target.ambiguous_output = true;
    } else {
      return {};
    }
  }
  if (!target.owner || !target.owner->device.game_queue) return {};
  return target;
}

// Caller holds native_guides_mutex. A private SR output can identify one
// acquired image even though it is not itself a swapchain image.
inline PresentSlot* UniqueSrAcquisition(PresentWindow& window) {
  PresentSlot* slot = nullptr;
  for (auto& image : window.images) {
    if (!image.acquire_id || image.acquire_id == image.presented_acquire) continue;
    if (slot) return nullptr;
    slot = &image;
  }
  return slot;
}

// Both the translated NGX path and a successful game SDK fallback use the
// owner's acquisition and queue proof. Caller holds calls and native_guides_mutex.
inline PresentNativeRecording* TrackSrWrite(const PresentSrTarget& target, reshade::api::device* api,
                                           VkCommandBuffer commands, VkImage color, bool success, PresentSlot** reservation = nullptr) {
  auto* slot = target.slot ? target.slot : UniqueSrAcquisition(*target.owner);
  if (!slot || !slot->acquire_id || slot->acquire_id == slot->presented_acquire) return nullptr;
  auto proof = std::make_shared<GuideSubmitProof>();
  proof->expected = target.owner->device.game_queue;
  proof->attachment_depth = !color;
  auto& recordings = color ? slot->native_guides : slot->attachment_depth;
  auto reuse = std::ranges::find_if(recordings, [&](const auto& record) {
    return record->acquire != slot->acquire_id && record->proof->recording_ended.load(std::memory_order_acquire);
  });
  if (reuse == recordings.end()) {
    reuse = recordings.emplace(recordings.end(), std::make_shared<PresentNativeRecording>());
  }
  auto& record = **reuse;
  record.ReleaseViews();
  record.api = api;
  record.acquire = slot->acquire_id;
  record.intermediate = !target.slot;
  record.ambiguous_output = target.ambiguous_output;
  record.guides = {};
  record.velocity_rank = 0;
  record.camera_call = record.camera_pass = 0;
  record.camera_depth = VK_NULL_HANDLE;
  record.mixed_configuration = 0;
  record.sr_success = success;
  record.game_sr = {};
  record.mixed_prefix.reset();
  record.prefix_color = color;
  record.prefix_color_live.reset();
  record.proof = std::move(proof);
  if (reservation) {
    *reservation = slot;
    record.acquire = 0;  // Reserved until the SDK returns success.
  }
  guide_submissions.Register(commands, record.proof, reservation ? *reuse : nullptr);
  return &record;
}

// SDK calls use the tracked layout. A discovered attachment supplies its
// actual final layout directly after the game ends the render pass.
inline auto SnapshotGuidePlanes(PresentWindow* owner, PresentNativeRecording& record,
                                reshade::api::command_list* list, const ComputeShadow* shadow,
                                VkCommandBuffer commands, VkImage color,
                                PFN_vkCmdPipelineBarrier barrier, PFN_vkCmdCopyImageToBuffer copy,
                                std::optional<ComputeShadow::ImageState> attachment = {}) {
  using namespace reshade::api;
  auto* api = record.api;
  return [=, &record](const NVSDK_NGX_ImageViewInfo_VK* input, uint32_t index, uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height, VkImageLayout sdk_layout = VK_IMAGE_LAYOUT_UNDEFINED) {
    if (input == nullptr || width == 0 || height == 0 || x > input->Width || width > input->Width - x
        || y > input->Height || height > input->Height - y || input->Image == color) {
      return vulkan_backend::NativeGuidePlane{};
    }
    const reshade::api::resource image{reinterpret_cast<uint64_t>(input->Image)};
    const auto desc = api->get_resource_desc(image);
    auto subresource = input->SubresourceRange;
    // A remaining range can describe the same single mip and layer as the inline reader.
    if (subresource.levelCount == VK_REMAINING_MIP_LEVELS || subresource.layerCount == VK_REMAINING_ARRAY_LAYERS) {
      if (desc.type != resource_type::texture_2d || subresource.baseMipLevel >= desc.texture.levels
          || subresource.baseArrayLayer >= desc.texture.depth_or_layers) return vulkan_backend::NativeGuidePlane{};
      if (subresource.levelCount == VK_REMAINING_MIP_LEVELS) subresource.levelCount = desc.texture.levels - subresource.baseMipLevel;
      if (subresource.layerCount == VK_REMAINING_ARRAY_LAYERS) subresource.layerCount = desc.texture.depth_or_layers - subresource.baseArrayLayer;
    }
    if (subresource.levelCount != 1 || subresource.layerCount != 1) return vulkan_backend::NativeGuidePlane{};
    auto state = attachment;
    if (shadow) {
      if (const auto found = shadow->image_states.find(image.handle); found != shadow->image_states.end()) {
        state = found->second;
      } else if (index == 1 && input->Format == VK_FORMAT_D24_UNORM_S8_UINT) {
        const auto& final = shadow->native_depth_pass.ended;
        if (final.image == input->Image) state = ComputeShadow::ImageState{final.state.layout, final.state.aspects};
      }
    }
    if (state && (state->ownership_transfer || state->layout == VK_IMAGE_LAYOUT_UNDEFINED
                  || state->layout == VK_IMAGE_LAYOUT_PREINITIALIZED)) return vulkan_backend::NativeGuidePlane{};
    if (sdk_layout != VK_IMAGE_LAYOUT_UNDEFINED) {
      if (state && state->layout != sdk_layout) return vulkan_backend::NativeGuidePlane{};
      if (!state && input->Format != VK_FORMAT_D24_UNORM_S8_UINT) {
        state = ComputeShadow::ImageState{sdk_layout, subresource.aspectMask};
      } else if (!state && sdk_layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        // A depth-only SDK view cannot establish the stencil layout for a
        // combined transition. In-place sampling requires the SRV layout.
        return vulkan_backend::NativeGuidePlane{};
      }
    }
    const bool transferable = (desc.usage & resource_usage::copy_source) != 0;
    // A D24S8 copy transitions both aspects. If only the sampled depth
    // plane has a known layout, read it in place even on a copy source.
    const bool depth_only_layout = input->Format == VK_FORMAT_D24_UNORM_S8_UINT
        && subresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT
        && state && state->aspects == VK_IMAGE_ASPECT_DEPTH_BIT;
    const bool sampled_only = (!transferable || depth_only_layout) && state
        && state->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        && (state->aspects & subresource.aspectMask) == subresource.aspectMask
        && (ControlMaskDepthFormat(input->Format) || input->Format == VK_FORMAT_R16_UNORM);
    // Like the upstream GameView path, sample NGX inputs prepared in
    // another recording in the SDK's shader-read layout. A depth image
    // may also be an ordinary single-channel color target.
    const bool sdk_depth = !state && ((subresource.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
        || (subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT
            && (ControlMaskDepthFormat(input->Format) || input->Format == VK_FORMAT_R16_UNORM)));
    const bool wide = input->Format == VK_FORMAT_R16G16B16A16_SFLOAT || input->Format == VK_FORMAT_R32G32B32A32_SFLOAT;
    const bool general = state && state->layout == VK_IMAGE_LAYOUT_GENERAL;
    const bool sample_motion = index == 0 && !attachment && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT
        && SdkMotionFormat(input->Format) && (!transferable || !state || wide)
        && (!state || ((state->aspects & VK_IMAGE_ASPECT_COLOR_BIT)
            && (general || state->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)));
    const bool sample_general_depth = index == 1 && general && !transferable && !attachment
        && (subresource.aspectMask & state->aspects) == subresource.aspectMask
        && input->Format != VK_FORMAT_D24_UNORM_S8_UINT && input->Format != VK_FORMAT_D32_SFLOAT_S8_UINT
        && (ControlMaskDepthFormat(input->Format) || input->Format == VK_FORMAT_R16_UNORM);
    const bool sample = (sample_motion || (index == 1 && (sampled_only || sdk_depth || sample_general_depth)))
        && desc.type == resource_type::texture_2d && desc.texture.samples == 1
        && (desc.usage & resource_usage::shader_resource) != 0
        && state_restore.load(std::memory_order_relaxed) != 0 && owner->sr_depth.Ensure(api);
    if (!sample && (!state || !transferable)) return vulkan_backend::NativeGuidePlane{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t bytes = 0;
    VkImageAspectFlags copy_aspects = subresource.aspectMask;
    uint32_t pitch_alignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    if (sample) {
      format = sample_motion ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32_FLOAT;
      bytes = sample_motion ? 8u : 4u;
    } else if (attachment && index == 0 && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
      const auto storage = temporal_backend::vulkan::VelocityFormat(input->Format);
      format = storage.view;
      bytes = storage.bytes;
    } else if (index == 0 && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
      switch (input->Format) {
        case VK_FORMAT_R16G16_SFLOAT: format = DXGI_FORMAT_R16G16_FLOAT; bytes = 4; break;
        case VK_FORMAT_R32G32_SFLOAT: format = DXGI_FORMAT_R32G32_FLOAT; bytes = 8; break;
        case VK_FORMAT_R16G16_SNORM: format = DXGI_FORMAT_R16G16_SNORM; bytes = 4; break;
        case VK_FORMAT_R16G16_UNORM: format = DXGI_FORMAT_R16G16_UNORM; bytes = 4; break;
        default: break;
      }
    } else if (index == 1 && input->Format == VK_FORMAT_D24_UNORM_S8_UINT) {
      // Dynamic rendering can identify a separately laid-out depth aspect.
      // The SDK path still needs the original joint transition proof.
      const auto packed = attachment && depth_only_layout ? VK_IMAGE_ASPECT_DEPTH_BIT
          : vulkan_backend::D24S8Transfer(subresource.aspectMask, state->aspects, state->layout);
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
      transition_range.aspectMask = state->aspects;
    }
    const uint64_t required = uint64_t{pitch} * height;
    auto& memory = record.buffers[index];
    if (memory.handle == 0 || record.capacity[index] < required
        || (sample && (api->get_resource_desc(memory).usage & resource_usage::unordered_access) == 0)) {
      reshade::api::resource replacement;
      resource_desc allocation(required, memory_heap::gpu_only, resource_usage::copy_source | resource_usage::copy_dest);
      if (sample || (index == 1 && owner->mfg)) {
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
    if (sample) {
      const auto& sampler = owner->sr_depth;
      resource_view sampled{reinterpret_cast<uint64_t>(input->ImageView)};
      if (!sampled.handle) {
        const resource_view_desc view(desc.texture.format, subresource.baseMipLevel, 1, subresource.baseArrayLayer, 1);
        if (!api->create_resource_view(image, resource_usage::shader_resource, view, &sampled)) return vulkan_backend::NativeGuidePlane{};
        record.owned_views[index] = sampled;
      }
      const buffer_range destination{memory, 0, required};
      const uint32_t constants[]{x, y, width, height, pitch / 4u, bytes / 4u};
      VkImageMemoryBarrier readable{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = input->Image, .subresourceRange = subresource};
      const VkBufferMemoryBarrier writable{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .buffer = buffer, .size = required};
      barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
          0, nullptr, 1, &writable, general ? 1u : 0u, general ? &readable : nullptr);
      list->bind_pipeline(pipeline_stage::all_compute, sampler.program);
      list->push_descriptors(shader_stage::all_compute, sampler.layout, 0,
          {{}, 0, 0, 1, descriptor_type::texture_shader_resource_view, &sampled});
      list->push_descriptors(shader_stage::all_compute, sampler.layout, 0,
          {{}, 1, 0, 1, descriptor_type::shader_storage_buffer, &destination});
      list->push_constants(shader_stage::all_compute, sampler.layout, 1, 0, 6, constants);
      list->dispatch((width + 15u) / 16u, (height + 15u) / 16u, 1);
      if (general) {
        std::swap(readable.oldLayout, readable.newLayout);
        readable.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        readable.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                0, nullptr, 0, nullptr, 1, &readable);
      }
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
}

// Only the creation contract establishes the active output inside a padded
// image. A shared evaluation block can retain a stale OutWidth/OutHeight.
inline VkExtent2D GameSrOutputExtent(const NVSDK_NGX_ImageViewInfo_VK& image,
                                     const NVSDK_NGX_Parameter* parameters, const FeatureState& feature) {
  const VkExtent2D allocation{image.Width, image.Height};
  if (!GetInt(parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, feature.output_subrects_enabled ? 1 : 0)) {
    return allocation;
  }
  const auto x = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X);
  const auto y = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y);
  if (!feature.declared_output_width || !feature.declared_output_height) return x || y ? VkExtent2D{} : allocation;
  const VkExtent2D active{feature.declared_output_width, feature.declared_output_height};
  return SubrectFits(x, y, active.width, active.height, image.Width, image.Height) ? active : VkExtent2D{};
}

inline uint32_t RecordNativePresentGuides(
    VkCommandBuffer commands, const NVSDK_NGX_Parameter* parameters,
    const FeatureState& feature, uint32_t create_flags, const NrGroupReceipt* prefix = nullptr,
    uint64_t mixed_configuration = 0, bool sr_success = true, bool lite_fallback = false) {
  using namespace reshade::api;
  const bool fg = VulkanFgGuidesRequested();
  const bool mixed_observation = mixed_configuration != 0
      && mixed_configuration == configuration_generation.load(std::memory_order_relaxed);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (mixed_observation) ++dev_mixed_association.attempts;
#endif
  const bool mixed_prefix = mixed_observation && sr_success && prefix != nullptr
      && prefix->configuration == mixed_configuration
      && prefix->source_generation != 0 && prefix->source_generation == feature.source_generation
      && prefix->source_sequence != 0 && prefix->source_sequence == feature.sr_sequence
      && prefix->completed_passes != 0;
  // A successful upstream SR write excludes a second Present SR on that output.
  // Its queue proof is useful even when no consumer needs a guide copy.
  const scene_feed::Demand demand{
      .nr = WantsPresentNrGuides() && (lite_fallback || !LiteAutomatic()),
      .fg = fg, .allow_estimation = TemporalGuideEstimationEnabled(),
      .prefer_estimated_motion = PreferEstimatedMotion()};
  if (!demand.Any() && !mixed_observation && !sr_success) return 0;

  auto* block = const_cast<NVSDK_NGX_Parameter*>(parameters);
  const auto get_resource = [&](const char* name) -> const NVSDK_NGX_ImageViewInfo_VK* {
    void* pointer = nullptr;
    if (NVSDK_NGX_FAILED(block->Get(name, &pointer)) || pointer == nullptr) return nullptr;
    const auto& resource = *static_cast<const NVSDK_NGX_Resource_VK*>(pointer);
    if (resource.Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW) return nullptr;
    const auto& image = resource.Resource.ImageViewInfo;
    if (image.Image == VK_NULL_HANDLE || image.Width == 0 || image.Height == 0) return nullptr;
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
  const auto output_extent = GameSrOutputExtent(*output, parameters, feature);
  if (!output_extent.width || !output_extent.height) return 0;
  const auto target = FindSrTarget(native, output->Image, output_extent, demand, sr_success || PresentSrRequested(),
                                   mixed_observation, lite_fallback);
  const auto& owner = target.owner;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (shadow != nullptr && demand.Any()) diagnose_depth(owner != nullptr);
#endif
  if (!owner) return 0;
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
  if (output_extent.width != extent.width || output_extent.height != extent.height
      || (feature.declared_output_width != 0 && feature.declared_output_width != extent.width)
      || (feature.declared_output_height != 0 && feature.declared_output_height != extent.height)) return 0;

  // Inputs prepared on another recording can be the first use of this
  // command list. The snapshot checks known layouts and SDK view access.
  const bool want_fields = sr_success && target.copy_guides && demand.Any();
  const auto barrier = want_fields ? reinterpret_cast<PFN_vkCmdPipelineBarrier>(
      owner->device.device_proc(native, "vkCmdPipelineBarrier")) : nullptr;
  const auto copy = want_fields ? reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
      owner->device.device_proc(native, "vkCmdCopyImageToBuffer")) : nullptr;
  const bool copy_fields = barrier != nullptr && copy != nullptr;
  const auto motion = (copy_fields && demand.WantsGameMotion() ? get_resource(NVSDK_NGX_Parameter_MotionVectors) : nullptr);
  const auto depth = (copy_fields ? get_resource(NVSDK_NGX_Parameter_Depth) : nullptr);
  if (!mixed_observation && !PresentSrRequested() && !owner->CanPresentDlaa() && !motion && !depth) return 0;

  std::unique_lock lock(owner->native_guides_mutex);
  auto* tracked = TrackSrWrite(target, api, commands, output->Image,
                              sr_success && feature.source_generation && feature.sr_sequence);
  if (!tracked) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (mixed_observation) ++dev_mixed_association.acquire_misses;
#endif
    return 0;
  }
  auto& record = *tracked;
  if (cropped_output) {
    record.game_sr.output_x = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X);
    record.game_sr.output_y = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y);
  }
  const auto* input = record.sr_success ? get_resource(NVSDK_NGX_Parameter_Color) : nullptr;
  if (record.sr_success) {
    record.game_sr.source = feature.sr_binding.source;
    record.game_sr.game_mode = feature.sr_binding.game_mode;
    // The dimensions for M/D adaptation can fall back to the allocation.
    // Only an explicit pair of render axes describes the actual SR viewport.
    const auto render = sr::ReadExtent(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,
                                       NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height);
    const auto x = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X);
    const auto y = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y);
    const auto& stream = streamline_output_context;
    const bool viewport = stream.sr_feature == sl::kFeatureCommon || stream.sr_viewport.has_value();
    const bool full_output = !cropped_output || (feature.declared_output_width == extent.width
        && feature.declared_output_height == extent.height);
    const auto single_view = [](const VkImageSubresourceRange& range) {
      return range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && !range.baseMipLevel && !range.baseArrayLayer
          && range.levelCount == 1 && range.layerCount == 1;
    };
    if (input && input->Image != output->Image && viewport && full_output && render.width && render.height
        && single_view(input->SubresourceRange) && single_view(output->SubresourceRange)
        && render.width <= extent.width && render.height <= extent.height
        && SubrectFits(x, y, render.width, render.height, input->Width, input->Height)) {
      record.game_sr.size = {render.width, render.height, extent.width, extent.height};
      record.game_sr.sr_token = feature.sr_binding.token;
    }
  }
  record.mixed_configuration = mixed_observation ? mixed_configuration : 0;
  if (mixed_prefix) {
    record.mixed_prefix = *prefix;
    record.prefix_color_live = std::make_shared<std::atomic_bool>(true);
    {
      std::lock_guard lifetimes(mixed_color_lifetimes_mutex);
      auto& entries = mixed_color_lifetimes[native][output->Image];
      std::erase_if(entries, [](const auto& ref) { return ref.expired(); });
      entries.emplace_back(record.prefix_color_live);
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (mixed_observation) {
    ++dev_mixed_association.records;
    if (mixed_prefix) ++dev_mixed_association.completed_prefixes;
  }
#endif
  if (!copy_fields) return 0;
  const auto snapshot = SnapshotGuidePlanes(owner.get(), record, list, shadow, commands, output->Image, barrier, copy);
  auto [render_width, render_height] = GameRenderExtent(parameters, feature.sr_binding, [&] { return input; });
  if (!render_width && !render_height) {
    render_width = depth ? depth->Width : extent.width;
    render_height = depth ? depth->Height : extent.height;
  }
  if (motion != nullptr) {
    const auto x = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X);
    const auto y = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y);
    const auto geometry = ResolveMotionWindow(create_flags, x, y, render_width, render_height,
        extent.width, extent.height, motion->Width, motion->Height);
    FeatureState scale;
    scale.has_motion_scale_x = GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_MV_Scale_X, scale.motion_scale_x);
    scale.has_motion_scale_y = GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_MV_Scale_Y, scale.motion_scale_y);
    // NGX defaults a zero scale to one. A non-finite declaration cannot
    // establish the displacement units for a different consumer.
    const bool finite_scale = (!scale.has_motion_scale_x || std::isfinite(scale.motion_scale_x))
        && (!scale.has_motion_scale_y || std::isfinite(scale.motion_scale_y));
    ResolveMotionScale(&scale);
    if (!geometry.outside && geometry.width != 0 && geometry.height != 0 && finite_scale) {
      record.guides.motion = snapshot(motion, 0, x, y, geometry.width, geometry.height);
      record.guides.motion_to_uv_x = scale.motion_scale_x / geometry.width;
      record.guides.motion_to_uv_y = scale.motion_scale_y / geometry.height;
    }
  }
  if (depth != nullptr) {
    record.guides.depth = snapshot(depth, 1, GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X),
        GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y), render_width, render_height);
    record.guides.depth.reversed_known = true;
    record.guides.depth_inverted = ResolveDepthInverted(create_flags);
  }
  auto& guides = record.guides;
  guides.game_reset = GetInt(parameters, NVSDK_NGX_Parameter_Reset, 0) != 0;
  guides.motion_jittered = (create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
  float jitter_x = 0.f, jitter_y = 0.f;
  guides.jitter_known = render_width != 0 && render_height != 0
      && GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_X, jitter_x)
      && GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_Y, jitter_y)
      && std::isfinite(jitter_x) && std::isfinite(jitter_y);
  guides.jitter_declared = guides.jitter_known;
  if (guides.jitter_known) {
    guides.jitter_u = jitter_x / render_width;
    guides.jitter_v = jitter_y / render_height;
  }
  if (WatchCamera() && camera_vk::Owns(native) && !guides.HasMotion() && depth && guides.depth.buffer) {
    record.camera_call = ++camera_calls;
    record.camera_origin = {static_cast<int32_t>(GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X)),
                            static_cast<int32_t>(GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y))};
    camera_vk::Called(commands, record.camera_call, {.upscaler = true, .depth = depth->Image, .width = render_width,
        .height = render_height, .jitterX = guides.jitter_known ? jitter_x : 0.f,
        .jitterY = guides.jitter_known ? jitter_y : 0.f, .reset = guides.game_reset});
  }
  return (guides.HasMotion() ? 1u : 0u)
      | (guides.depth.buffer != VK_NULL_HANDLE ? 2u : 0u);
}
