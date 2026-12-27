/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included by vk_wsi.hpp. Each native entry is still addressed through its
// own implementation's trampoline; compatibility never changes a game handle.
struct RenderPassAlternates {
  struct Pass {
    VkRenderPass alternate = VK_NULL_HANDLE;
    std::vector<uint32_t> attachments;
  };
  std::shared_mutex mutex;
  std::unordered_map<VkRenderPass, Pass> passes;
  std::unordered_map<VkFramebuffer, std::vector<VkImageView>> framebuffers;
  std::unordered_set<VkImageView> views;
};

inline RenderPassAlternates render_pass_alternates;

struct NativeDepthPassMetadata {
  struct Attachment {
    uint32_t index;
    VkFormat format;
    VkImageLayout final_layout;
    bool separate_stencil;
    VkAttachmentLoadOp load;
    VkSampleCountFlagBits samples;
    bool writable;
  };
  struct View { VkImage image; VkFormat format; VkImageSubresourceRange range; };
  std::shared_mutex mutex;
  std::map<std::pair<VkDevice,VkRenderPass>,std::vector<Attachment>> passes;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::map<std::pair<VkDevice, VkRenderPass>, DevDepthDeclaration> dev_declarations;
#endif
  std::map<std::pair<VkDevice,VkFramebuffer>,std::vector<VkImageView>> buffers;
  std::map<std::pair<VkDevice,VkImageView>,View> views;
};
inline NativeDepthPassMetadata native_depth_pass;
inline void BeginNativeDepthPass(VkCommandBuffer, VkRenderPassBeginInfo&);
inline void EndNativeDepthPass(VkCommandBuffer);
template <typename Barrier>
inline void ObserveNativeDepthImageBarriers(VkCommandBuffer, uint32_t, const Barrier*, bool publish_layout = true);

// Defined with the Vulkan command observations below the native WSI entry points.
inline void ForgetAttachmentDepthDevice(VkDevice device);

inline void ForgetNativeDepthDevice(VkDevice device) {
  ForgetAttachmentDepthDevice(device);
  std::unique_lock lock(native_depth_pass.mutex);
  const auto same=[&](const auto& entry) {return entry.first.first==device;};
  std::erase_if(native_depth_pass.passes,same);
#if defined(NR_NEXUS_DEV_CONTROL)
  std::erase_if(native_depth_pass.dev_declarations, same);
#endif
  std::erase_if(native_depth_pass.buffers,same);
  std::erase_if(native_depth_pass.views,same);
}

constexpr bool NativeDepthPassFormat(VkFormat format) noexcept {
  return format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT;
}

template <typename Info>
inline void RememberNativeDepthPass(VkDevice device,VkRenderPass pass,const Info& source) {
  std::vector<NativeDepthPassMetadata::Attachment> stored;
  // No claimed proof for multiview or separate depth/stencil layouts.
  if (source.pNext || !source.pAttachments || !source.attachmentCount || source.attachmentCount>32 || !source.pSubpasses)
    return;
  uint32_t depth_index = VK_ATTACHMENT_UNUSED;
  bool single_depth = true;
  for(uint32_t sub=0;sub<source.subpassCount;++sub) {
    if constexpr (requires { source.pSubpasses[sub].viewMask; }) {
      if (source.pSubpasses[sub].viewMask || source.pSubpasses[sub].pNext) return;
    }
    const auto* ref=source.pSubpasses[sub].pDepthStencilAttachment;
    if (!ref || ref->attachment==VK_ATTACHMENT_UNUSED || ref->attachment>=source.attachmentCount) continue;
    const auto& a = source.pAttachments[ref->attachment];
    single_depth &= depth_index == VK_ATTACHMENT_UNUSED || depth_index == ref->attachment;
    depth_index = ref->attachment;
    if (!NativeDepthPassFormat(a.format)) continue;
    const bool packed = a.format == VK_FORMAT_D24_UNORM_S8_UINT;
    if constexpr (requires { ref->aspectMask; }) {
      const auto aspects = (packed ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT);
      if (ref->pNext || (ref->aspectMask && ref->aspectMask != aspects)) continue;
    }
    if (a.storeOp != VK_ATTACHMENT_STORE_OP_STORE || (a.flags & VK_ATTACHMENT_DESCRIPTION_MAY_ALIAS_BIT)) {
      if (packed) return;
      continue;
    }
    bool separate = false;
    if constexpr (requires { a.pNext; }) separate = a.pNext != nullptr;
    const bool writable = ref->layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
        || ref->layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL || ref->layout == VK_IMAGE_LAYOUT_GENERAL
        || ref->layout == VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    const auto previous = std::ranges::find(stored, ref->attachment, &NativeDepthPassMetadata::Attachment::index);
    if (previous == stored.end()) {
      stored.push_back({ref->attachment, a.format, a.finalLayout, separate, a.loadOp, a.samples, writable});
    } else {
      previous->writable |= writable;
    }
  }
  if (!single_depth) {
    // The existing SDK reader knows its D24S8 image. Discovery cannot pick
    // a depth role across a pass with more than one actual attachment.
    std::erase_if(stored, [](const auto& attachment) { return attachment.format != VK_FORMAT_D24_UNORM_S8_UINT; });
    if (stored.size() == 1) {
      stored.front().writable = false;
    }
  }
  std::unique_lock lock(native_depth_pass.mutex);
  if (stored.size()==1 && native_depth_pass.passes.size()<4096)
    native_depth_pass.passes.insert_or_assign({device,pass},std::move(stored));
}

// Ordinary devices share the trampoline, but must not add or retire a
// replacement device's alternate pass, framebuffer or image view.
inline bool UsesRenderPassAlternates(VkDevice device) {
  const auto owner = NativeWsiDeviceFor(device);
  return owner && owner->dispatch.acquire_queue;
}

template <typename Fn, typename Info, typename Attachment>
inline VkResult CreateAlternateRenderPass(Fn create, VkDevice device, const Info* original,
    const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = create(device, original, allocator, pass);
  if (result==VK_SUCCESS && original && pass) {
    try { RememberNativeDepthPass(device,*pass,*original); } catch (...) {}
#if defined(NR_NEXUS_DEV_CONTROL)
    try {
      const auto declaration = DevDepthDeclaration::Describe(*original);
      std::unique_lock lock(native_depth_pass.mutex);
      if (native_depth_pass.dev_declarations.size() < 4096) {
        native_depth_pass.dev_declarations.insert_or_assign({device, *pass}, declaration);
      }
    } catch (...) {}
#endif
  }
  // Engines can create a render-pass layout before creating their first
  // window. Prepare the compatible form on a device with an actual reserved
  // presentation route, then select it only for a proved replacement image.
  if (result != VK_SUCCESS || !UsesRenderPassAlternates(device)) return result;
  try {
    std::vector<Attachment> adjusted;
    RenderPassAlternates::Pass alternate;
    constexpr auto present = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    for (uint32_t i = 0; i < original->attachmentCount; ++i) {
      const auto& source = original->pAttachments[i];
      if (source.initialLayout != present && source.finalLayout != present) continue;
      if (adjusted.empty()) {
        adjusted.assign(original->pAttachments, original->pAttachments + original->attachmentCount);
      }
      auto& attachment = adjusted[i];
      if (attachment.initialLayout == present) {
        attachment.initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      }
      if (attachment.finalLayout == present) {
        attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      }
      alternate.attachments.push_back(i);
    }
    if (adjusted.empty()) return result;
    auto info = *original;
    info.pAttachments = adjusted.data();
    if (create(device, &info, allocator, &alternate.alternate) == VK_SUCCESS) {
      std::unique_lock lock(render_pass_alternates.mutex);
      render_pass_alternates.passes.emplace(*pass, std::move(alternate));
    }
  } catch (...) {
    // Vulkan still owns the application's successful original render pass.
  }
  return result;
}

inline VkRenderPass CompatibleRenderPass(const VkRenderPassBeginInfo& info) {
  if (!replacement_images.active.load(std::memory_order_relaxed)) return info.renderPass;
  std::shared_lock lock(render_pass_alternates.mutex);
  const auto pass = render_pass_alternates.passes.find(info.renderPass);
  if (pass == render_pass_alternates.passes.end()) return info.renderPass;
  std::span<const VkImageView> views;
  const auto framebuffer = render_pass_alternates.framebuffers.find(info.framebuffer);
  if (framebuffer != render_pass_alternates.framebuffers.end()) {
    views = framebuffer->second;
  } else {
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node != nullptr; node = node->pNext) {
      if (node->sType != VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) continue;
      const auto* attachments = reinterpret_cast<const VkRenderPassAttachmentBeginInfo*>(node);
      views = {attachments->pAttachments, attachments->attachmentCount};
      break;
    }
  }
  // Layout does not affect Vulkan render-pass compatibility. Leave unrelated
  // framebuffer attachments and actual native swapchains on the original.
  if (std::ranges::all_of(pass->second.attachments, [&](uint32_t index) {
        return index < views.size() && render_pass_alternates.views.contains(views[index]);
      })) return pass->second.alternate;
  return info.renderPass;
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateRenderPass(VkDevice device, const VkRenderPassCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
  return CreateAlternateRenderPass<PFN_vkCreateRenderPass, VkRenderPassCreateInfo, VkAttachmentDescription>(
      UnownedNativeEntry<PFN_vkCreateRenderPass>("vkCreateRenderPass", Slot), device, info, allocator, pass);
}
template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateRenderPass2(VkDevice device, const VkRenderPassCreateInfo2* info,
    const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
  return CreateAlternateRenderPass<PFN_vkCreateRenderPass2, VkRenderPassCreateInfo2, VkAttachmentDescription2>(
      UnownedNativeEntry<PFN_vkCreateRenderPass2>("vkCreateRenderPass2", Slot), device, info, allocator, pass);
}
template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateRenderPass2KHR(VkDevice device, const VkRenderPassCreateInfo2* info,
    const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
  return CreateAlternateRenderPass<PFN_vkCreateRenderPass2KHR, VkRenderPassCreateInfo2, VkAttachmentDescription2>(
      UnownedNativeEntry<PFN_vkCreateRenderPass2KHR>("vkCreateRenderPass2KHR", Slot), device, info, allocator, pass);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeDestroyRenderPass(VkDevice device, VkRenderPass pass,
    const VkAllocationCallbacks* allocator) {
  const auto destroy = UnownedNativeEntry<PFN_vkDestroyRenderPass>("vkDestroyRenderPass", Slot);
  if (destroy == nullptr) return;
  VkRenderPass alternate = VK_NULL_HANDLE;
  if (UsesRenderPassAlternates(device)) {
    std::unique_lock lock(render_pass_alternates.mutex);
    if (auto owner = render_pass_alternates.passes.extract(pass); !owner.empty()) {
      alternate = owner.mapped().alternate;
    }
  }
  if (alternate != VK_NULL_HANDLE) {
    destroy(device, alternate, allocator);
  }
  {
    std::unique_lock lock(native_depth_pass.mutex);
    native_depth_pass.passes.erase({device,pass});
#if defined(NR_NEXUS_DEV_CONTROL)
    native_depth_pass.dev_declarations.erase({device, pass});
#endif
  }
  destroy(device, pass, allocator);
}
template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkFramebuffer* framebuffer) {
  const auto create = UnownedNativeEntry<PFN_vkCreateFramebuffer>("vkCreateFramebuffer", Slot);
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = create(device, info, allocator, framebuffer);
  if (result==VK_SUCCESS && info && framebuffer && info->pAttachments &&
      !(info->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && info->attachmentCount<=32) {
    try {
      std::unique_lock lock(native_depth_pass.mutex);
      const auto attachments = std::span(info->pAttachments, info->attachmentCount);
      // D32S8 views are tracked for SR sampling only.
      const bool has_depth = std::ranges::any_of(attachments, [device](VkImageView view) {
        const auto found = native_depth_pass.views.find({device, view});
        return found != native_depth_pass.views.end() && NativeDepthPassFormat(found->second.format);
      });
      if (has_depth && native_depth_pass.buffers.size() < 8192) {
        native_depth_pass.buffers.emplace(std::make_pair(device, *framebuffer),
            std::vector<VkImageView>(attachments.begin(), attachments.end()));
      }
    } catch (...) {}
  }
  if (result == VK_SUCCESS && info->pAttachments != nullptr && info->attachmentCount != 0
      && replacement_images.active.load(std::memory_order_relaxed) && UsesRenderPassAlternates(device)) {
    try {
      std::unique_lock lock(render_pass_alternates.mutex);
      const auto end = info->pAttachments + info->attachmentCount;
      if (std::any_of(info->pAttachments, end, [](VkImageView view) { return render_pass_alternates.views.contains(view); })) {
        render_pass_alternates.framebuffers.emplace(*framebuffer, std::vector<VkImageView>(info->pAttachments, end));
      }
    } catch (...) {
    }
  }
  return result;
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeDestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer,
    const VkAllocationCallbacks* allocator) {
  if (UsesRenderPassAlternates(device)) {
    std::unique_lock lock(render_pass_alternates.mutex);
    render_pass_alternates.framebuffers.erase(framebuffer);
  }
  {
    std::unique_lock lock(native_depth_pass.mutex);
    native_depth_pass.buffers.erase({device,framebuffer});
  }
  if (const auto destroy = UnownedNativeEntry<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer", Slot)) {
    destroy(device, framebuffer, allocator);
  }
}
template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateImageView(VkDevice device, const VkImageViewCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkImageView* view) {
  const auto create = UnownedNativeEntry<PFN_vkCreateImageView>("vkCreateImageView", Slot);
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = create(device, info, allocator, view);
  if (result == VK_SUCCESS && info && view
      && (NativeDepthPassFormat(info->format) || info->format == VK_FORMAT_D32_SFLOAT_S8_UINT)) {
    try {
      std::unique_lock lock(native_depth_pass.mutex);
      if (native_depth_pass.views.size()<4096)
        native_depth_pass.views.insert_or_assign({device,*view},
            NativeDepthPassMetadata::View{info->image,info->format,info->subresourceRange});
    } catch (...) {}
  }
  if (result == VK_SUCCESS && replacement_images.active.load(std::memory_order_relaxed) && UsesRenderPassAlternates(device)) {
    try {
      std::shared_lock lock(replacement_images.mutex);
      if (replacement_images.images.contains(info->image)) {
        std::unique_lock view_lock(render_pass_alternates.mutex);
        render_pass_alternates.views.emplace(*view);
      }
    } catch (...) {
    }
  }
  return result;
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeDestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks* allocator) {
  if (UsesRenderPassAlternates(device)) {
    std::unique_lock lock(render_pass_alternates.mutex);
    render_pass_alternates.views.erase(view);
  }
  {
    std::unique_lock lock(native_depth_pass.mutex);
    native_depth_pass.views.erase({device,view});
  }
  if (const auto destroy = UnownedNativeEntry<PFN_vkDestroyImageView>("vkDestroyImageView", Slot)) {
    destroy(device, view, allocator);
  }
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdBeginRenderPass(VkCommandBuffer commands, const VkRenderPassBeginInfo* info,
    VkSubpassContents contents) {
  const auto begin = UnownedNativeEntry<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass", Slot);
  if (begin == nullptr) return;
  auto actual = *info;
  BeginNativeDepthPass(commands, actual);
  begin(commands, &actual, contents);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdBeginRenderPass2(VkCommandBuffer commands, const VkRenderPassBeginInfo* info,
    const VkSubpassBeginInfo* subpass) {
  const auto begin = UnownedNativeEntry<PFN_vkCmdBeginRenderPass2>("vkCmdBeginRenderPass2", Slot);
  if (begin == nullptr) return;
  auto actual = *info;
  BeginNativeDepthPass(commands, actual);
  begin(commands, &actual, subpass);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdBeginRenderPass2KHR(VkCommandBuffer commands, const VkRenderPassBeginInfo* info,
    const VkSubpassBeginInfo* subpass) {
  const auto begin = UnownedNativeEntry<PFN_vkCmdBeginRenderPass2KHR>("vkCmdBeginRenderPass2KHR", Slot);
  if (begin == nullptr) return;
  auto actual = *info;
  BeginNativeDepthPass(commands, actual);
  begin(commands, &actual, subpass);
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeEndDepthPass(VkCommandBuffer cmd) {
  const auto end=UnownedNativeEntry<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass",Slot);
  if (end) { end(cmd); EndNativeDepthPass(cmd); }
}
template <size_t Slot,bool Khr>
inline void VKAPI_CALL HookedNativeEndDepthPass2(VkCommandBuffer cmd,const VkSubpassEndInfo* info) {
  const auto end=UnownedNativeEntry<PFN_vkCmdEndRenderPass2>(Khr?"vkCmdEndRenderPass2KHR":"vkCmdEndRenderPass2",Slot);
  if (end) { end(cmd,info); EndNativeDepthPass(cmd); }
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdPipelineBarrier(VkCommandBuffer commands, VkPipelineStageFlags src,
    VkPipelineStageFlags dst, VkDependencyFlags flags, uint32_t memories, const VkMemoryBarrier* memory,
    uint32_t buffers, const VkBufferMemoryBarrier* buffer, uint32_t images, const VkImageMemoryBarrier* image) {
  const auto original = UnownedNativeEntry<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier", Slot);
  if (original == nullptr) return;
  const auto translated = TranslatePresentLayouts(images, image);
  const auto* actual = translated.empty() ? image : translated.data();
  original(commands, src, dst, flags, memories, memory, buffers, buffer, images, actual);
  ObserveNativeDepthImageBarriers(commands, images, actual);
}

template <size_t Slot, bool Khr>
inline void VKAPI_CALL HookedNativeDepthSetEvent2(VkCommandBuffer cmd, VkEvent event, const VkDependencyInfo* info) {
  const auto set = UnownedNativeEntry<PFN_vkCmdSetEvent2>(Khr ? "vkCmdSetEvent2KHR" : "vkCmdSetEvent2", Slot);
  if (set == nullptr) return;
  set(cmd, event, info);
  // Execution may begin on the signal side but the signal alone does not
  // own the dependent access scope. Only invalidate here; wait can publish.
  ObserveNativeDepthImageBarriers(cmd, info->imageMemoryBarrierCount, info->pImageMemoryBarriers, false);
}

inline void NativeBarrier2(const char* name, size_t slot, VkCommandBuffer commands, const VkDependencyInfo* info) {
  const auto original = UnownedNativeEntry<PFN_vkCmdPipelineBarrier2>(name, slot);
  if (original == nullptr) return;
  const auto translated = TranslatePresentLayouts(info->imageMemoryBarrierCount, info->pImageMemoryBarriers);
  auto actual = *info;
  if (!translated.empty()) {
    actual.pImageMemoryBarriers = translated.data();
  }
  original(commands, &actual);
  ObserveNativeDepthImageBarriers(commands, actual.imageMemoryBarrierCount, actual.pImageMemoryBarriers);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdPipelineBarrier2(VkCommandBuffer commands, const VkDependencyInfo* info) {
  NativeBarrier2("vkCmdPipelineBarrier2", Slot, commands, info);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdPipelineBarrier2KHR(VkCommandBuffer commands, const VkDependencyInfo* info) {
  NativeBarrier2("vkCmdPipelineBarrier2KHR", Slot, commands, info);
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeDepthWaitEvents(VkCommandBuffer cmd, uint32_t count, const VkEvent* events,
    VkPipelineStageFlags src, VkPipelineStageFlags dst, uint32_t memories, const VkMemoryBarrier* memory,
    uint32_t buffers, const VkBufferMemoryBarrier* buffer, uint32_t images, const VkImageMemoryBarrier* image) {
  const auto wait = UnownedNativeEntry<PFN_vkCmdWaitEvents>("vkCmdWaitEvents", Slot);
  if (!wait) return;
  wait(cmd, count, events, src, dst, memories, memory, buffers, buffer, images, image);
  ObserveNativeDepthImageBarriers(cmd, images, image);
}
template <size_t Slot, bool Khr>
inline void VKAPI_CALL HookedNativeDepthWaitEvents2(VkCommandBuffer cmd, uint32_t count,
    const VkEvent* events, const VkDependencyInfo* info) {
  const auto wait=UnownedNativeEntry<PFN_vkCmdWaitEvents2>(Khr ? "vkCmdWaitEvents2KHR" : "vkCmdWaitEvents2", Slot);
  if (!wait) return;
  wait(cmd, count, events, info);
  for (uint32_t i=0; i<count; ++i) {
    ObserveNativeDepthImageBarriers(cmd, info[i].imageMemoryBarrierCount, info[i].pImageMemoryBarriers);
  }
}
