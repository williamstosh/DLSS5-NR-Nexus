/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// This fake ICD is included by the WSI fixture after Make<T>.
struct ResolveView { VkImageView handle; VkImage image; };
struct ResolveFramebuffer { VkFramebuffer handle; VkRenderPass pass; std::array<VkImageView, 2> views; };
std::vector<VkImage> msaa_images;
std::vector<ResolveView> msaa_views;
std::vector<VkRenderPass> msaa_passes;
std::vector<ResolveFramebuffer> msaa_framebuffers;
constexpr VkExtent3D msaa_extent{2048, 1152, 1};
VkImage msaa_source{}, resolving{}, resolved{};
uint32_t resolves = 0, msaa_copies = 0, resolve_images = 0, resolve_framebuffers = 0;
bool fail_resolve = false, source_released = false;

void VKAPI_CALL GetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2* properties) {
  properties->properties.apiVersion = VK_API_VERSION_1_2;
  if (auto* modes = static_cast<VkPhysicalDeviceDepthStencilResolveProperties*>(properties->pNext)) {
    modes->supportedDepthResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    modes->supportedStencilResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
  }
}

VkResult VKAPI_CALL GetPhysicalDeviceImageFormatProperties(VkPhysicalDevice, VkFormat format, VkImageType type,
    VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties* out) {
  valid &= format == storage && type == VK_IMAGE_TYPE_2D && tiling == VK_IMAGE_TILING_OPTIMAL && !flags
      && usage == (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  *out = {.maxExtent = {4096, 4096, 1}, .maxMipLevels = 1, .maxArrayLayers = 1, .sampleCounts = VK_SAMPLE_COUNT_1_BIT};
  return VK_SUCCESS;
}

VkResult VKAPI_CALL CreateImage(VkDevice, const VkImageCreateInfo* info, const VkAllocationCallbacks*, VkImage* out) {
  *out = Make<VkImage>();
  constexpr auto usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  if (msaa_source && info->samples == VK_SAMPLE_COUNT_1_BIT && info->usage == usage && info->format == storage) {
    valid &= info->mipLevels == 1 && info->arrayLayers == 1 && info->extent.depth == 1;
    msaa_images.push_back(*out);
    ++resolve_images;
  }
  return VK_SUCCESS;
}

void VKAPI_CALL DestroyImage(VkDevice, VkImage image, const VkAllocationCallbacks*) {
  const bool unbound = std::ranges::none_of(msaa_views, [image](const auto& view) { return view.image == image; });
  valid &= unbound;
  if (image == msaa_source) source_released = unbound;
  std::erase(msaa_images, image);
}

VkResult VKAPI_CALL CreateImageView(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView* out) {
  *out = Make<VkImageView>();
  if (std::ranges::find(msaa_images, info->image) != msaa_images.end()
      || (msaa_source && msaa_source == info->image && info->subresourceRange.aspectMask == joint)) {
    valid &= info->format == storage && info->subresourceRange.aspectMask == joint;
    msaa_views.push_back({*out, info->image});
  }
  return VK_SUCCESS;
}

void VKAPI_CALL DestroyImageView(VkDevice, VkImageView view, const VkAllocationCallbacks*) {
  valid &= std::ranges::none_of(msaa_framebuffers, [view](const auto& fb) { return fb.views[0] == view || fb.views[1] == view; });
  std::erase_if(msaa_views, [view](const auto& candidate) { return candidate.handle == view; });
}

void VKAPI_CALL GetImageMemoryRequirements(VkDevice, VkImage image, VkMemoryRequirements* requirements) {
  valid &= std::ranges::find(msaa_images, image) != msaa_images.end();
  *requirements = {.size = msaa_extent.width * msaa_extent.height * 4, .alignment = 4, .memoryTypeBits = 1};
}

VkResult VKAPI_CALL BindImageMemory(VkDevice, VkImage image, VkDeviceMemory memory, VkDeviceSize offset) {
  valid &= memory && !offset && std::ranges::find(msaa_images, image) != msaa_images.end();
  return VK_SUCCESS;
}

VkResult VKAPI_CALL CreateRenderPass2(VkDevice, const VkRenderPassCreateInfo2* info, const VkAllocationCallbacks*, VkRenderPass* out) {
  const auto* subpass = info->pSubpasses;
  if (info->subpassCount != 1 || !subpass || !subpass->pNext
      || static_cast<const VkBaseInStructure*>(subpass->pNext)->sType != VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE) {
    *out = Make<VkRenderPass>();
    return VK_SUCCESS;
  }
  const auto* resolve = static_cast<const VkSubpassDescriptionDepthStencilResolve*>(subpass->pNext);
  valid &= info->attachmentCount == 2 && info->pAttachments && info->dependencyCount == 2 && info->pDependencies
      && !subpass->colorAttachmentCount && subpass->pDepthStencilAttachment && resolve->pDepthStencilResolveAttachment
      && resolve->depthResolveMode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT && resolve->stencilResolveMode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
  if (info->attachmentCount == 2 && info->pAttachments) {
    const auto& source = info->pAttachments[0];
    const auto& target = info->pAttachments[1];
    valid &= source.format == storage && source.samples == VK_SAMPLE_COUNT_4_BIT && source.initialLayout == layout
        && source.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && source.storeOp == VK_ATTACHMENT_STORE_OP_STORE
        && source.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD && source.stencilStoreOp == VK_ATTACHMENT_STORE_OP_STORE
        && source.finalLayout == layout && target.format == source.format && target.samples == VK_SAMPLE_COUNT_1_BIT
        && target.finalLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && target.storeOp == VK_ATTACHMENT_STORE_OP_STORE;
  }
  if (info->dependencyCount == 2 && info->pDependencies) {
    const auto& incoming = info->pDependencies[0];
    const auto& outgoing = info->pDependencies[1];
    constexpr auto stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
        | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    valid &= incoming.srcSubpass == VK_SUBPASS_EXTERNAL && incoming.dstSubpass == 0
        && (incoming.dstStageMask & stages) == stages && (incoming.dstAccessMask & VK_ACCESS_COLOR_ATTACHMENT_READ_BIT)
        && outgoing.srcSubpass == 0 && outgoing.dstSubpass == VK_SUBPASS_EXTERNAL
        && (outgoing.srcStageMask & stages) == stages && (outgoing.srcAccessMask & VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT)
        && (outgoing.dstAccessMask & VK_ACCESS_MEMORY_READ_BIT);
  }
  if (fail_resolve) {
    *out = VK_NULL_HANDLE;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }
  *out = Make<VkRenderPass>();
  msaa_passes.push_back(*out);
  return VK_SUCCESS;
}

void VKAPI_CALL DestroyRenderPass(VkDevice, VkRenderPass pass, const VkAllocationCallbacks*) {
  valid &= std::ranges::none_of(msaa_framebuffers, [pass](const auto& fb) { return fb.pass == pass; });
  std::erase(msaa_passes, pass);
}

VkResult VKAPI_CALL CreateFramebuffer(VkDevice, const VkFramebufferCreateInfo* info, const VkAllocationCallbacks*, VkFramebuffer* out) {
  *out = Make<VkFramebuffer>();
  if (std::ranges::find(msaa_passes, info->renderPass) == msaa_passes.end()) return VK_SUCCESS;
  if (info->attachmentCount != 2 || !info->pAttachments || info->layers != 1) {
    valid = false;
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const auto source = std::ranges::find(msaa_views, info->pAttachments[0], &ResolveView::handle);
  const auto target = std::ranges::find(msaa_views, info->pAttachments[1], &ResolveView::handle);
  valid &= source != msaa_views.end() && source->image == msaa_source && target != msaa_views.end() && target->image != msaa_source;
  msaa_framebuffers.push_back({*out, info->renderPass, {info->pAttachments[0], info->pAttachments[1]}});
  ++resolve_framebuffers;
  return VK_SUCCESS;
}

void VKAPI_CALL DestroyFramebuffer(VkDevice, VkFramebuffer framebuffer, const VkAllocationCallbacks*) {
  std::erase_if(msaa_framebuffers, [framebuffer](const auto& item) { return item.handle == framebuffer; });
}

void MsaaBegin(const VkRenderPassBeginInfo* info) {
  const auto fb = std::ranges::find(msaa_framebuffers, info->framebuffer, &ResolveFramebuffer::handle);
  if (fb == msaa_framebuffers.end()) return;
  const auto target = std::ranges::find(msaa_views, fb->views[1], &ResolveView::handle);
  valid &= !resolving && info->renderPass == fb->pass && !info->clearValueCount && info->renderArea.extent.width
      && info->renderArea.extent.height && target != msaa_views.end();
  if (target != msaa_views.end()) resolving = target->image;
}

void MsaaEnd() {
  if (!resolving) return;
  resolved = resolving;
  resolving = VK_NULL_HANDLE;
  ++resolves;
}

bool MsaaCopy(VkImage image) {
  if (std::ranges::find(msaa_images, image) == msaa_images.end()) {
    valid &= !msaa_source || image != msaa_source;
    return false;
  }
  valid &= !resolving && image == resolved;
  ++msaa_copies;
  return true;
}

PFN_vkVoidFunction ResolveMsaa(const char* name) {
#define ENTRY_MSAA(fn) if (std::strcmp(name, "vk" #fn) == 0) return std::bit_cast<PFN_vkVoidFunction>(&fn)
  ENTRY_MSAA(GetPhysicalDeviceProperties2);
  ENTRY_MSAA(GetPhysicalDeviceImageFormatProperties);
  ENTRY_MSAA(CreateImage);
  ENTRY_MSAA(DestroyImage);
  ENTRY_MSAA(CreateImageView);
  ENTRY_MSAA(DestroyImageView);
  ENTRY_MSAA(GetImageMemoryRequirements);
  ENTRY_MSAA(BindImageMemory);
  ENTRY_MSAA(CreateRenderPass2);
  ENTRY_MSAA(DestroyRenderPass);
  ENTRY_MSAA(CreateFramebuffer);
  ENTRY_MSAA(DestroyFramebuffer);
#undef ENTRY_MSAA
  if (std::strcmp(name, "vkCreateRenderPass2KHR") == 0) return std::bit_cast<PFN_vkVoidFunction>(&CreateRenderPass2);
  if (std::strcmp(name, "vkGetPhysicalDeviceProperties2KHR") == 0)
    return std::bit_cast<PFN_vkVoidFunction>(&GetPhysicalDeviceProperties2);
  return nullptr;
}
