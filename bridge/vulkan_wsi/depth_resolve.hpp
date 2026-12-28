/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <bit>
#include <cstring>
#include <cstdint>
#include <span>
#include <vector>

namespace renodx::addons::dlss5::bridge::vulkan_wsi {

// The caller owns the recording, submission and scratch-plane lifetime. This
// object only records a resolve after a completed native graphics pass.
class DepthResolve {
 public:
  struct Slot {
    VkImage source = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples{};
    VkImageLayout source_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkExtent2D extent{};
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkImageView source_view = VK_NULL_HANDLE, view = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;

    bool Matches(VkImage input, VkFormat type, VkSampleCountFlagBits count,
                 VkImageLayout layout, VkExtent2D size) const noexcept {
      return source == input && format == type && samples == count && source_layout == layout
          && extent.width == size.width && extent.height == size.height;
    }
  };

  void Bind(VkDevice device, VkPhysicalDevice physical, PFN_vkGetDeviceProcAddr gdpa,
            PFN_vkGetPhysicalDeviceMemoryProperties memory, PFN_vkGetPhysicalDeviceProperties2 properties,
            uint32_t api_version, const VkDeviceCreateInfo& info, std::span<const uint32_t> families,
            PFN_vkGetPhysicalDeviceImageFormatProperties image_formats) noexcept try {
    if (!device || !physical || !gdpa || !memory || !properties || !image_formats) return;
    VkPhysicalDeviceDepthStencilResolveProperties modes{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES,
    };
    VkPhysicalDeviceProperties2 available{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties(physical, &available);
    const auto enabled = [&](const char* name) {
      for (uint32_t index = 0; index < info.enabledExtensionCount; ++index) {
        if (std::strcmp(info.ppEnabledExtensionNames[index], name) == 0) return true;
      }
      return false;
    };
    const bool core = api_version >= VK_API_VERSION_1_2 && available.properties.apiVersion >= VK_API_VERSION_1_2;
    const bool khr = enabled(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME) && enabled(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
    if (!core && !khr) return;
    available.pNext = &modes;
    properties(physical, &available);
    if (!(modes.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT)) return;
    device_ = device;
    physical_ = physical;
    gdpa_ = gdpa;
    memory_ = memory;
    image_formats_ = image_formats;
    families_.assign(families.begin(), families.end());
    dedicated_ = (api_version >= VK_API_VERSION_1_1 && available.properties.apiVersion >= VK_API_VERSION_1_1)
        || enabled(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME);
    stencil_ = (modes.supportedStencilResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) != 0;
    begin_ = Proc<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass");
    end_ = Proc<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass");
    create_pass_ = Proc<PFN_vkCreateRenderPass2>(core ? "vkCreateRenderPass2" : "vkCreateRenderPass2KHR");
    if (!create_pass_ && khr) create_pass_ = Proc<PFN_vkCreateRenderPass2>("vkCreateRenderPass2KHR");
  } catch (...) {}

  bool Supported() const noexcept { return create_pass_ && begin_ && end_; }

  // Source ownership remains with the application. Call this before the
  // downstream vkDestroyImage, whose valid usage already requires all submitted
  // uses of the source image to have finished.
  void Forget(Slot& slot, VkImage source) noexcept {
    if (slot.source != source || !source) return;
    // The source's lifetime ends here. A later copy can still refer to the
    // private target, so the owning Plane retires the remaining objects.
    Proc<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer")(device_, slot.framebuffer, nullptr);
    Proc<PFN_vkDestroyImageView>("vkDestroyImageView")(device_, slot.source_view, nullptr);
    slot.framebuffer = VK_NULL_HANDLE;
    slot.source_view = VK_NULL_HANDLE;
    slot.source = VK_NULL_HANDLE;
  }

  void Release(Slot& slot) noexcept {
    if (slot.framebuffer) Proc<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer")(device_, slot.framebuffer, nullptr);
    if (slot.pass) Proc<PFN_vkDestroyRenderPass>("vkDestroyRenderPass")(device_, slot.pass, nullptr);
    if (slot.source_view) Proc<PFN_vkDestroyImageView>("vkDestroyImageView")(device_, slot.source_view, nullptr);
    if (slot.view) Proc<PFN_vkDestroyImageView>("vkDestroyImageView")(device_, slot.view, nullptr);
    if (slot.image) Proc<PFN_vkDestroyImage>("vkDestroyImage")(device_, slot.image, nullptr);
    if (slot.memory) Proc<PFN_vkFreeMemory>("vkFreeMemory")(device_, slot.memory, nullptr);
    slot = {};
  }

  VkImage Record(Slot& slot, VkCommandBuffer command, VkImage source, VkFormat format,
                 VkSampleCountFlagBits samples, VkImageLayout layout, VkExtent2D extent, VkRect2D area) noexcept {
    if (!Supported() || !command || !source || !samples || samples == VK_SAMPLE_COUNT_1_BIT
        || area.offset.x < 0 || area.offset.y < 0 || !area.extent.width || !area.extent.height
        || uint64_t{static_cast<uint32_t>(area.offset.x)} + area.extent.width > extent.width
        || uint64_t{static_cast<uint32_t>(area.offset.y)} + area.extent.height > extent.height) return VK_NULL_HANDLE;
    const bool packed = format == VK_FORMAT_D24_UNORM_S8_UINT;
    if (packed ? !stencil_ : (format != VK_FORMAT_D16_UNORM && format != VK_FORMAT_D32_SFLOAT)) return VK_NULL_HANDLE;
    switch (layout) {
      case VK_IMAGE_LAYOUT_GENERAL:
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
      case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL:
      case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL: break;
      case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
      case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL:
        if (packed) return VK_NULL_HANDLE;
        break;
      default: return VK_NULL_HANDLE;
    }
    if (!slot.Matches(source, format, samples, layout, extent)) {
      Release(slot);
      slot = {.source = source, .format = format, .samples = samples, .source_layout = layout, .extent = extent};
      if (!Create(slot, packed)) {
        Release(slot);
        return VK_NULL_HANDLE;
      }
    }
    const VkRenderPassBeginInfo begin{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = slot.pass, .framebuffer = slot.framebuffer, .renderArea = area};
    // Fixed-function multisample resolve covers the entire renderArea at its
    // end. Source LOAD uses the pixels from the game's just-ended pass.
    begin_(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
    end_(command);
    return slot.image;
  }

 private:
  template <class T>
  T Proc(const char* name) const noexcept {
    return std::bit_cast<T>(gdpa_(device_, name));
  }

  bool Create(Slot& slot, bool packed) const noexcept {
    const VkImageCreateInfo image{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = slot.format, .extent = {slot.extent.width, slot.extent.height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = (families_.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE),
        .queueFamilyIndexCount = static_cast<uint32_t>(families_.size()), .pQueueFamilyIndices = families_.data(),
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageFormatProperties caps{};
    if (image_formats_(physical_, image.format, image.imageType, image.tiling, image.usage, image.flags, &caps) != VK_SUCCESS
        || !(caps.sampleCounts & VK_SAMPLE_COUNT_1_BIT) || image.extent.width > caps.maxExtent.width
        || image.extent.height > caps.maxExtent.height) return false;
    if (Proc<PFN_vkCreateImage>("vkCreateImage")(device_, &image, nullptr, &slot.image) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    Proc<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(device_, slot.image, &need);
    VkPhysicalDeviceMemoryProperties native{};
    memory_(physical_, &native);
    uint32_t type = VK_MAX_MEMORY_TYPES;
    for (uint32_t index = 0; index < native.memoryTypeCount; ++index) {
      const auto flags = native.memoryTypes[index].propertyFlags;
      if (!(need.memoryTypeBits & (1u << index)) || (flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)))
        continue;
      type = index;
      if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) break;
    }
    if (type == VK_MAX_MEMORY_TYPES) return false;
    const VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = slot.image};
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = (dedicated_ ? &dedicated : nullptr), .allocationSize = need.size, .memoryTypeIndex = type};
    if (Proc<PFN_vkAllocateMemory>("vkAllocateMemory")(device_, &allocation, nullptr, &slot.memory) != VK_SUCCESS
        || Proc<PFN_vkBindImageMemory>("vkBindImageMemory")(device_, slot.image, slot.memory, 0) != VK_SUCCESS) return false;

    const auto aspects = static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT | (packed ? VK_IMAGE_ASPECT_STENCIL_BIT : 0));
    VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = slot.source, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = slot.format, .subresourceRange = {aspects, 0, 1, 0, 1}};
    const auto create_view = Proc<PFN_vkCreateImageView>("vkCreateImageView");
    if (create_view(device_, &view, nullptr, &slot.source_view) != VK_SUCCESS) return false;
    view.image = slot.image;
    if (create_view(device_, &view, nullptr, &slot.view) != VK_SUCCESS) return false;

    const VkAttachmentDescription2 attachments[]{
        {.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
         .format = slot.format, .samples = slot.samples,
         .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = (packed ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE),
         .stencilStoreOp = (packed ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE),
         .initialLayout = slot.source_layout, .finalLayout = slot.source_layout},
        {.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
         .format = slot.format, .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
    };
    const VkAttachmentReference2 source{.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
        .attachment = 0, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, .aspectMask = aspects};
    const VkAttachmentReference2 target{.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
        .attachment = 1, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .aspectMask = aspects};
    const VkSubpassDescriptionDepthStencilResolve resolve{.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE,
        .depthResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
        .stencilResolveMode = (packed ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE),
        .pDepthStencilResolveAttachment = &target};
    const VkSubpassDescription2 subpass{.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, .pNext = &resolve,
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .pDepthStencilAttachment = &source};

    // VkRenderPass Multisample Resolve Operations uses color output even for
    // depth/stencil resolve. Depth/stencil LOAD/STORE uses fragment tests.
    constexpr VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
        | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkAccessFlags attachment_access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
        | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    constexpr VkAccessFlags memory_access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    constexpr VkSubpassDependency2 dependencies[]{
        {.sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
         .srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, .dstStageMask = stages,
         .srcAccessMask = memory_access, .dstAccessMask = attachment_access},
        {.sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
         .srcStageMask = stages, .dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         .srcAccessMask = attachment_access, .dstAccessMask = memory_access},
    };
    const VkRenderPassCreateInfo2 pass{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2,
        .attachmentCount = 2, .pAttachments = attachments, .subpassCount = 1, .pSubpasses = &subpass,
        .dependencyCount = 2, .pDependencies = dependencies};
    if (create_pass_(device_, &pass, nullptr, &slot.pass) != VK_SUCCESS) return false;
    const VkImageView views[]{slot.source_view, slot.view};
    const VkFramebufferCreateInfo framebuffer{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = slot.pass,
        .attachmentCount = 2, .pAttachments = views, .width = slot.extent.width, .height = slot.extent.height, .layers = 1};
    return Proc<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(device_, &framebuffer, nullptr, &slot.framebuffer) == VK_SUCCESS;
  }

  VkDevice device_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr gdpa_ = nullptr;
  PFN_vkGetPhysicalDeviceMemoryProperties memory_ = nullptr;
  PFN_vkGetPhysicalDeviceImageFormatProperties image_formats_ = nullptr;
  PFN_vkCreateRenderPass2 create_pass_ = nullptr;
  PFN_vkCmdBeginRenderPass begin_ = nullptr;
  PFN_vkCmdEndRenderPass end_ = nullptr;
  std::vector<uint32_t> families_;
  bool dedicated_ = false, stencil_ = false;
};

}  // namespace renodx::addons::dlss5::bridge::vulkan_wsi
