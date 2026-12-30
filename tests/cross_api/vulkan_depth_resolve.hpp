/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included by vulkan.cpp. Reuse its graphics queue and its coherent upload
// allocation before the first color upload. No WSI or external client needed.
namespace ms_depth {
using Resolve = vulkan_wsi::DepthResolve;
constexpr VkFormat FORMAT = VK_FORMAT_D24_UNORM_S8_UINT;
constexpr VkSampleCountFlagBits SAMPLES = VK_SAMPLE_COUNT_4_BIT;
constexpr VkExtent2D SIZE{31, 17};
constexpr VkRect2D AREA{{0, 0}, SIZE};
constexpr VkImageAspectFlags BOTH = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
constexpr uint32_t PIXELS = SIZE.width * SIZE.height;
constexpr uint32_t PLANE = PIXELS * 4;
static_assert(PLANE * 3 + PIXELS <= WIDTH * HEIGHT * 4);

// The production destination deliberately discards S8. Resolve the original
// attachment again with a separate STORE pass to verify the retained stencil.
// This runs after both production D24 results are already in the host buffer.
void CheckSource(vk::VulkanContext& gpu, const Resolve::Slot& slot, VkRenderPass* pass, VkFramebuffer* framebuffer) {
  const VkAttachmentDescription2 attachments[]{
      {.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, .format = FORMAT, .samples = SAMPLES,
       .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
       .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
       .initialLayout = slot.source_layout, .finalLayout = slot.source_layout},
      {.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, .format = FORMAT, .samples = VK_SAMPLE_COUNT_1_BIT,
       .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
       .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
       .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
  };
  const VkAttachmentReference2 from{.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
      .attachment = 0, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, .aspectMask = BOTH};
  const VkAttachmentReference2 to{.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
      .attachment = 1, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .aspectMask = BOTH};
  const VkSubpassDescriptionDepthStencilResolve resolve{.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE,
      .depthResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, .stencilResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
      .pDepthStencilResolveAttachment = &to};
  const VkSubpassDescription2 subpass{.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, .pNext = &resolve,
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .pDepthStencilAttachment = &from};
  constexpr auto all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  constexpr auto access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  const VkSubpassDependency2 dependencies[]{
      {.sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
       .srcStageMask = all, .dstStageMask = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
       .srcAccessMask = access, .dstAccessMask = access},
      {.sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
       .srcStageMask = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
       .srcAccessMask = access, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT},
  };
  const VkRenderPassCreateInfo2 info{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2,
      .attachmentCount = 2, .pAttachments = attachments, .subpassCount = 1, .pSubpasses = &subpass,
      .dependencyCount = 2, .pDependencies = dependencies};
  vk::Require(gpu.DeviceProc<PFN_vkCreateRenderPass2>("vkCreateRenderPass2")(gpu.device, &info, nullptr, pass), "D24S8 witness");
  const VkImageView views[]{slot.source_view, slot.view};
  const VkFramebufferCreateInfo fb{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = *pass,
      .attachmentCount = 2, .pAttachments = views, .width = SIZE.width, .height = SIZE.height, .layers = 1};
  vk::Require(gpu.DeviceProc<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(gpu.device, &fb, nullptr, framebuffer), "D24S8 views");
  const VkRenderPassBeginInfo begin{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = *pass, .framebuffer = *framebuffer, .renderArea = AREA};
  gpu.DeviceProc<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass")(gpu.command_buffer, &begin, VK_SUBPASS_CONTENTS_INLINE);
  gpu.DeviceProc<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(gpu.command_buffer);
}

void Exercise(vk::VulkanContext& gpu, VkBuffer buffer, VkDeviceMemory host, const auto& memory, bool attachment) {
  constexpr auto usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  const auto properties = gpu.InstanceProc<PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2");
  const auto formats = gpu.InstanceProc<PFN_vkGetPhysicalDeviceImageFormatProperties>("vkGetPhysicalDeviceImageFormatProperties");
  VkPhysicalDeviceProperties2 caps{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  properties(gpu.physical, &caps);
  const char* label = attachment ? "attachment" : "read-only";
  const auto supported = [&](VkImageUsageFlags flags, VkSampleCountFlagBits count) {
    VkImageFormatProperties format_caps{};
    const auto result = formats(gpu.physical, FORMAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, flags, 0, &format_caps);
    if (result == VK_ERROR_FORMAT_NOT_SUPPORTED) return false;
    vk::Require(result, "D24S8 format support");
    return (format_caps.sampleCounts & count) != 0;
  };
  if (caps.properties.apiVersion < VK_API_VERSION_1_2 || !supported(usage, SAMPLES)
      || !supported(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SAMPLE_COUNT_1_BIT)) {
    std::printf("SKIP VulkanDepthMS layout=%s reason=core12-or-D24S8-usage\n", label);
    return;
  }
  VkPhysicalDeviceDepthStencilResolveProperties modes{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
  caps.pNext = &modes;
  properties(gpu.physical, &caps);
  if (!(modes.supportedDepthResolveModes & modes.supportedStencilResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT)) {
    std::printf("SKIP VulkanDepthMS layout=%s reason=sample-zero\n", label);
    return;
  }

  Resolve resolver;
  Resolve::Slot slot;
  // VulkanContext requests core 1.2 without the optional KHR resolve path.
  const VkDeviceCreateInfo core{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  resolver.Bind(gpu.device, gpu.physical, gpu.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr"),
                gpu.InstanceProc<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties"),
                properties, VK_API_VERSION_1_2, core, std::span(&gpu.queue_family, 1), formats);
  Check(resolver.Supported(), "missing core depth resolve entry");
  const VkImageCreateInfo desc{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
      .format = FORMAT, .extent = {SIZE.width, SIZE.height, 1}, .mipLevels = 1, .arrayLayers = 1,
      .samples = SAMPLES, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
  VkImage source = VK_NULL_HANDLE;
  vk::Require(gpu.DeviceProc<PFN_vkCreateImage>("vkCreateImage")(gpu.device, &desc, nullptr, &source), "4x D24S8");
  VkMemoryRequirements need{};
  gpu.DeviceProc<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(gpu.device, source, &need);
  const auto local = memory(need, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  vk::Require(gpu.DeviceProc<PFN_vkBindImageMemory>("vkBindImageMemory")(gpu.device, source, local, 0), "4x attachment");

  const VkClearDepthStencilValue clear = attachment ? VkClearDepthStencilValue{.25f, 0x17} : VkClearDepthStencilValue{.75f, 0xb6};
  const auto layout = attachment ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  const auto cmd = gpu.command_buffer;
  const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  vk::Require(gpu.DeviceProc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(cmd, &begin), "begin D24S8");
  const auto barrier = gpu.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
  VkImageMemoryBarrier setup{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = source, .subresourceRange = {BOTH, 0, 1, 0, 1}};
  barrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &setup);
  gpu.DeviceProc<PFN_vkCmdClearDepthStencilImage>("vkCmdClearDepthStencilImage")(
      cmd, source, setup.newLayout, &clear, 1, &setup.subresourceRange);
  setup.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  setup.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
  setup.oldLayout = setup.newLayout;
  setup.newLayout = layout;
  barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1, &setup);

  const auto copy = [&](uint32_t offset, VkImageAspectFlags aspect) {
    const VkBufferImageCopy region{.bufferOffset = offset, .imageSubresource = {aspect, 0, 0, 1},
        .imageExtent = {SIZE.width, SIZE.height, 1}};
    gpu.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
        cmd, slot.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
  };
  for (uint32_t i = 0; i < 2; ++i) {
    const auto previous = slot.image;
    const auto result = resolver.Record(slot, cmd, source, FORMAT, SAMPLES, layout, SIZE, AREA);
    Check(result && result != source && result == slot.image && (!i || result == previous)
          && slot.source_layout == layout, "4x resolve or same-source reuse");
    copy(i * PLANE, VK_IMAGE_ASPECT_DEPTH_BIT);
  }
  VkRenderPass pass = VK_NULL_HANDLE;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  CheckSource(gpu, slot, &pass, &framebuffer);
  copy(2 * PLANE, VK_IMAGE_ASPECT_DEPTH_BIT);
  copy(3 * PLANE, VK_IMAGE_ASPECT_STENCIL_BIT);
  const VkMemoryBarrier visible{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
  barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &visible, 0, nullptr, 0, nullptr);
  vk::Require(gpu.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(cmd), "end D24S8");
  const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
  vk::Require(gpu.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit")(gpu.queue, 1, &submit, VK_NULL_HANDLE), "submit D24S8");
  vk::Require(gpu.DeviceProc<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(gpu.queue), "wait D24S8");
  gpu.DeviceProc<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer")(gpu.device, framebuffer, nullptr);
  gpu.DeviceProc<PFN_vkDestroyRenderPass>("vkDestroyRenderPass")(gpu.device, pass, nullptr);
  resolver.Forget(slot, source);
  resolver.Release(slot);
  gpu.DeviceProc<PFN_vkDestroyImage>("vkDestroyImage")(gpu.device, source, nullptr);
  gpu.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory")(gpu.device, local, nullptr);

  void* data = nullptr;
  vk::Require(gpu.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(gpu.device, host, 0, 3 * PLANE + PIXELS, 0, &data), "map D24S8");
  const auto* words = static_cast<const uint32_t*>(data);
  const auto* stencil = static_cast<const uint8_t*>(data) + 3 * PLANE;
  const auto expected = std::lround(clear.depth * 0xffffff);
  bool valid = true;
  for (uint32_t i = 0; i < PIXELS; ++i) {
    const auto first = words[i] & 0xffffffu;
    valid &= std::abs(static_cast<long>(first) - expected) <= 1 && (words[PIXELS + i] & 0xffffffu) == first
             && (words[2 * PIXELS + i] & 0xffffffu) == first && stencil[i] == clear.stencil;
  }
  gpu.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(gpu.device, host);
  Check(valid, "D24S8 sample-zero mismatch, repeat or source not preserved");
  std::printf("NATIVE_GPU VulkanDepthMS layout=%s D24S8 samples=4->1 clear=%.2f stencil=%02x repeat=2 verified_pixels=%u\n",
              label, clear.depth, clear.stencil, PIXELS);
}
}  // namespace ms_depth
