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

template <typename Fn, typename Info, typename Attachment>
inline VkResult CreateAlternateRenderPass(Fn create, VkDevice device, const Info* original,
    const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = create(device, original, allocator, pass);
  const auto owner = NativeWsiDeviceFor(device);
  // Engines can create a render-pass layout before creating their first
  // window. Prepare the compatible form on a device with an actual reserved
  // presentation route, then select it only for a proved replacement image.
  if (result != VK_SUCCESS || owner == nullptr || owner->dispatch.present_queue == VK_NULL_HANDLE) return result;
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
  {
    std::unique_lock lock(render_pass_alternates.mutex);
    if (auto owner = render_pass_alternates.passes.extract(pass); !owner.empty()) {
      alternate = owner.mapped().alternate;
    }
  }
  if (alternate != VK_NULL_HANDLE) {
    destroy(device, alternate, allocator);
  }
  destroy(device, pass, allocator);
}
template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkFramebuffer* framebuffer) {
  const auto create = UnownedNativeEntry<PFN_vkCreateFramebuffer>("vkCreateFramebuffer", Slot);
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = create(device, info, allocator, framebuffer);
  if (result == VK_SUCCESS && info->pAttachments != nullptr && info->attachmentCount != 0
      && replacement_images.active.load(std::memory_order_relaxed)) {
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
  {
    std::unique_lock lock(render_pass_alternates.mutex);
    render_pass_alternates.framebuffers.erase(framebuffer);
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
  if (result == VK_SUCCESS && replacement_images.active.load(std::memory_order_relaxed)) {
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
  {
    std::unique_lock lock(render_pass_alternates.mutex);
    render_pass_alternates.views.erase(view);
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
  actual.renderPass = CompatibleRenderPass(*info);
  begin(commands, &actual, contents);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdBeginRenderPass2(VkCommandBuffer commands, const VkRenderPassBeginInfo* info,
    const VkSubpassBeginInfo* subpass) {
  const auto begin = UnownedNativeEntry<PFN_vkCmdBeginRenderPass2>("vkCmdBeginRenderPass2", Slot);
  if (begin == nullptr) return;
  auto actual = *info;
  actual.renderPass = CompatibleRenderPass(*info);
  begin(commands, &actual, subpass);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdBeginRenderPass2KHR(VkCommandBuffer commands, const VkRenderPassBeginInfo* info,
    const VkSubpassBeginInfo* subpass) {
  const auto begin = UnownedNativeEntry<PFN_vkCmdBeginRenderPass2KHR>("vkCmdBeginRenderPass2KHR", Slot);
  if (begin == nullptr) return;
  auto actual = *info;
  actual.renderPass = CompatibleRenderPass(*info);
  begin(commands, &actual, subpass);
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdPipelineBarrier(VkCommandBuffer commands, VkPipelineStageFlags src,
    VkPipelineStageFlags dst, VkDependencyFlags flags, uint32_t memories, const VkMemoryBarrier* memory,
    uint32_t buffers, const VkBufferMemoryBarrier* buffer, uint32_t images, const VkImageMemoryBarrier* image) {
  const auto original = UnownedNativeEntry<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier", Slot);
  if (original == nullptr) return;
  const auto translated = TranslatePresentLayouts(images, image);
  original(commands, src, dst, flags, memories, memory, buffers, buffer, images,
      translated.empty() ? image : translated.data());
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
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdPipelineBarrier2(VkCommandBuffer commands, const VkDependencyInfo* info) {
  NativeBarrier2("vkCmdPipelineBarrier2", Slot, commands, info);
}
template <size_t Slot>
inline void VKAPI_CALL HookedNativeCmdPipelineBarrier2KHR(VkCommandBuffer commands, const VkDependencyInfo* info) {
  NativeBarrier2("vkCmdPipelineBarrier2KHR", Slot, commands, info);
}
