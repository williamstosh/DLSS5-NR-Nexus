/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in vulkan_wsi.cpp. The real x86/x64 layer owns the dispatch,
// selection and lifetime. The fake ICD only records the commands it saw.
namespace depth_mock {
void* cmd_key = &device_key;
void* motion_key = &device_key;
const auto motion_cmd = reinterpret_cast<VkCommandBuffer>(&motion_key);
void* peer_key = &device_key;
const auto cmd = reinterpret_cast<VkCommandBuffer>(&cmd_key);
const auto peer = reinterpret_cast<VkQueue>(&peer_key);
constexpr auto layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
constexpr auto storage = VK_FORMAT_D24_UNORM_S8_UINT;
constexpr auto joint = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
uint64_t next = 101;
uint32_t copies = 0, restores = 0, motion_copies = 0, motion_restores = 0;
VkRect2D motion_area{};
bool ended = false, valid = true;
VkResult submitted = VK_SUCCESS;
void* private_key = &device_key;
const auto private_cmd = reinterpret_cast<VkCommandBuffer>(&private_key);
VkCommandPool private_pool{};
VkBuffer mutable_plane{}, frozen_plane{};
VkBuffer velocity_scratch{}, velocity_copy{};
uint32_t split_tails = 0;
VkBuffer prior_msaa_plane{}, last_msaa_plane{};
VkImage prior_msaa_resolve{}, last_msaa_resolve{};
const auto app_fence = std::bit_cast<VkFence>(uint64_t{33});
uint32_t extra = 0, markers = 0, modern = 0, grouped = 0;
VkResult VKAPI_CALL LoaderData(VkDevice device, void* child) {
  return device == device1 && child == private_cmd ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

template <typename T>
T Make() { return std::bit_cast<T>(++next); }

#include "vulkan_wsi_depth_resolve.hpp"

VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t* index) {
  *index = 1;
  return VK_SUCCESS;
}

#define MOCK_CREATE(name) \
  VkResult VKAPI_CALL Create##name(VkDevice, const Vk##name##CreateInfo*, const VkAllocationCallbacks*, Vk##name* out) { \
    *out = Make<Vk##name>(); \
    return VK_SUCCESS; \
  }
MOCK_CREATE(RenderPass)
MOCK_CREATE(Buffer)
MOCK_CREATE(Fence)
MOCK_CREATE(DescriptorSetLayout)
MOCK_CREATE(DescriptorUpdateTemplate)
#undef MOCK_CREATE

alignas(16) std::array<std::byte, 4096> uniform_ring{};
VkResult VKAPI_CALL MapMemory(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** data) {
  *data = uniform_ring.data();
  return VK_SUCCESS;
}
void VKAPI_CALL UnmapMemory(VkDevice, VkDeviceMemory) {}
void VKAPI_CALL DestroyDescriptorSetLayout(VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*) {}
void VKAPI_CALL DestroyDescriptorUpdateTemplate(VkDevice, VkDescriptorUpdateTemplate, const VkAllocationCallbacks*) {}
VkResult VKAPI_CALL AllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet* sets) {
  *sets = Make<VkDescriptorSet>();
  return VK_SUCCESS;
}
void VKAPI_CALL UpdateDescriptorSetWithTemplate(VkDevice, VkDescriptorSet, VkDescriptorUpdateTemplate, const void*) {}
void VKAPI_CALL CmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t,
                                      uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*) {}
void VKAPI_CALL CmdSetViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport*) {}

VkResult VKAPI_CALL CreateCommandPool(VkDevice, const VkCommandPoolCreateInfo* info,
                                     const VkAllocationCallbacks*, VkCommandPool* pool) {
  *pool = Make<VkCommandPool>();
  if (info->flags & VK_COMMAND_POOL_CREATE_TRANSIENT_BIT) private_pool = *pool;
  return VK_SUCCESS;
}
void VKAPI_CALL DestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) {}
VkResult VKAPI_CALL ResetFences(VkDevice, uint32_t, const VkFence*) { return VK_SUCCESS; }
bool retire_jobs = true;
VkResult VKAPI_CALL GetFenceStatus(VkDevice, VkFence) { return retire_jobs ? VK_SUCCESS : VK_NOT_READY; }
VkResult VKAPI_CALL ResetCommandPool(VkDevice, VkCommandPool, VkCommandPoolResetFlags) { return VK_SUCCESS; }
VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }
void VKAPI_CALL CmdSetEvent(VkCommandBuffer, VkEvent, VkPipelineStageFlags) {}
void VKAPI_CALL CmdCopyBuffer(VkCommandBuffer command, VkBuffer from, VkBuffer to, uint32_t count, const VkBufferCopy* regions) {
  valid &= command == private_cmd && from != to && count == 1 && regions->size == 1920 * 1080 * 4;
  if (from == velocity_scratch) velocity_copy = to;
  mutable_plane = from;
  frozen_plane = to;
  ++extra;
}
void VKAPI_CALL DestroyCommandPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*) {}
void VKAPI_CALL DestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*) {}
void VKAPI_CALL GetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
  p->memoryTypeCount = 1;
  p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
}
void VKAPI_CALL GetBufferMemoryRequirements(VkDevice, VkBuffer, VkMemoryRequirements* p) {
  *p = {1920 * 1080 * 8, 4, 1};
}
VkResult VKAPI_CALL AllocateMemory(VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory* out) {
  *out = Make<VkDeviceMemory>();
  return VK_SUCCESS;
}
void VKAPI_CALL FreeMemory(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) {}
VkResult VKAPI_CALL BindBufferMemory(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
VkResult VKAPI_CALL AllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* out) {
  *out = info->commandPool == private_pool ? private_cmd : cmd;
  if (info->commandBufferCount == 2) out[1] = motion_cmd;
  return VK_SUCCESS;
}
VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
VkResult VKAPI_CALL ResetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags) { return VK_SUCCESS; }
void VKAPI_CALL CmdBeginRenderPass(VkCommandBuffer, const VkRenderPassBeginInfo* info, VkSubpassContents) {
  MsaaBegin(info);
  ended = false;
}
VkAttachmentStoreOp dynamic_store{};
void VKAPI_CALL CmdBeginRendering(VkCommandBuffer, const VkRenderingInfo* info) {
  ended = false;
  dynamic_store = info->pDepthAttachment->storeOp;
}
void VKAPI_CALL CmdEndRendering(VkCommandBuffer) { ended = true; }
void VKAPI_CALL CmdBeginRenderingKHR(VkCommandBuffer cmd_buffer, const VkRenderingInfo* info) {
  CmdBeginRendering(cmd_buffer, info);
}
void VKAPI_CALL CmdEndRenderingKHR(VkCommandBuffer cmd_buffer) { CmdEndRendering(cmd_buffer); }
void VKAPI_CALL CmdDraw(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t) {}
uint32_t cleared_inside = 0, cleared_image = 0;
void VKAPI_CALL CmdClearAttachments(VkCommandBuffer command, uint32_t count, const VkClearAttachment* attachments,
                                   uint32_t regions, const VkClearRect* rects) {
  valid &= command == cmd && !ended && count == 1 && attachments && regions == 1 && rects;
  ++cleared_inside;
}
void VKAPI_CALL CmdClearDepthStencilImage(VkCommandBuffer command, VkImage image, VkImageLayout state,
                                         const VkClearDepthStencilValue* value, uint32_t count,
                                         const VkImageSubresourceRange* ranges) {
  valid &= command == cmd && ended && image && state == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && value && count == 1 && ranges;
  ++cleared_image;
}
void VKAPI_CALL CmdEndRenderPass(VkCommandBuffer) {
  MsaaEnd();
  ended = true;
}
void VKAPI_CALL CmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
    uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*, uint32_t count, const VkImageMemoryBarrier* image) {
  if (!count && !image) return;
  valid &= ended && count == 1;
  if (image->subresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
    const bool read = image->oldLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
        && image->newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const bool restore = image->oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
        && image->newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    valid &= read || restore;
    motion_restores += restore;
    return;
  }
  valid &= image->subresourceRange.aspectMask == joint;
  if (image->oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && image->newLayout == layout) ++restores;
}
void VKAPI_CALL CmdCopyImageToBuffer(VkCommandBuffer, VkImage image, VkImageLayout source, VkBuffer target, uint32_t count,
                                       const VkBufferImageCopy* region) {
  valid &= ended && source == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && count == 1;
  if (region->imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
    valid &= region->imageOffset.x == motion_area.offset.x && region->imageOffset.y == motion_area.offset.y
        && region->imageExtent.width == motion_area.extent.width && region->imageExtent.height == motion_area.extent.height
        && region->bufferRowLength == motion_area.extent.width;
    velocity_scratch = target;
    velocity_copy = {};
    ++motion_copies;
    return;
  }
  valid &= region->imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && region->bufferRowLength == 1920;
  if (MsaaCopy(image)) {
    prior_msaa_plane = last_msaa_plane;
    last_msaa_plane = target;
    prior_msaa_resolve = last_msaa_resolve;
    last_msaa_resolve = image;
    return;
  }
  ++copies;
}
VkResult VKAPI_CALL QueueSubmit(VkQueue, uint32_t count, const VkSubmitInfo* info, VkFence fence) {
  if (!count) {
    valid &= !info && fence && fence != app_fence;
    ++markers;
  } else if (info->commandBufferCount == 3) {
    valid &= count == 1 && info->pCommandBuffers[0] == cmd && info->pCommandBuffers[1] == motion_cmd
        && info->pCommandBuffers[2] == private_cmd && fence;
    ++split_tails;
  } else if (info->commandBufferCount == 2) {
    valid &= info->pCommandBuffers[0] == cmd && info->pCommandBuffers[1] == private_cmd && fence;
    if (info->pNext) {
      const auto* prefix = static_cast<const VkTimelineSemaphoreSubmitInfo*>(info->pNext);
      const auto* group = static_cast<const VkDeviceGroupSubmitInfo*>(prefix->pNext);
      valid &= fence == app_fence && group->commandBufferCount == 2
          && group->pCommandBufferDeviceMasks[0] == 1 && group->pCommandBufferDeviceMasks[1] == 1;
      ++grouped;
    }
  }
  return submitted;
}
VkResult VKAPI_CALL QueueSubmit2(VkQueue, uint32_t, const VkSubmitInfo2* info, VkFence fence) {
  if (info->commandBufferInfoCount == 3) {
    const auto* commands = info->pCommandBufferInfos;
    valid &= commands[0].commandBuffer == motion_cmd && commands[1].commandBuffer == cmd
        && commands[2].commandBuffer == private_cmd && commands[2].deviceMask == 1 && fence;
    ++split_tails;
  } else if (info->commandBufferInfoCount == 2) {
    valid &= info->pCommandBufferInfos[0].commandBuffer == cmd && info->pCommandBufferInfos[1].commandBuffer == private_cmd
        && info->pCommandBufferInfos[1].deviceMask == 1 && fence && fence != app_fence;
    ++modern;
  }
  return submitted;
}

PFN_vkVoidFunction Resolve(const char* name) {
  if (const auto msaa = ResolveMsaa(name)) return msaa;
#define ENTRY_MOCK(fn) if (!std::strcmp(name, "vk" #fn)) return std::bit_cast<PFN_vkVoidFunction>(&fn)
  ENTRY_MOCK(GetPhysicalDeviceMemoryProperties);
  ENTRY_MOCK(AcquireNextImageKHR);
  ENTRY_MOCK(CreateRenderPass);
  ENTRY_MOCK(CreateBuffer);
  ENTRY_MOCK(CreateFence);
  ENTRY_MOCK(ResetFences);
  ENTRY_MOCK(GetFenceStatus);
  ENTRY_MOCK(DestroyFence);
  ENTRY_MOCK(ResetCommandPool);
  ENTRY_MOCK(EndCommandBuffer);
  ENTRY_MOCK(CmdCopyBuffer);
  ENTRY_MOCK(CmdSetEvent);
  ENTRY_MOCK(CreateCommandPool);
  ENTRY_MOCK(DestroyCommandPool);
  ENTRY_MOCK(DestroyBuffer);
  ENTRY_MOCK(GetBufferMemoryRequirements);
  ENTRY_MOCK(AllocateMemory);
  ENTRY_MOCK(FreeMemory);
  ENTRY_MOCK(BindBufferMemory);
  ENTRY_MOCK(MapMemory);
  ENTRY_MOCK(UnmapMemory);
  ENTRY_MOCK(CreateDescriptorSetLayout);
  ENTRY_MOCK(DestroyDescriptorSetLayout);
  ENTRY_MOCK(CreateDescriptorUpdateTemplate);
  ENTRY_MOCK(DestroyDescriptorUpdateTemplate);
  ENTRY_MOCK(AllocateDescriptorSets);
  ENTRY_MOCK(UpdateDescriptorSetWithTemplate);
  ENTRY_MOCK(CmdBindDescriptorSets);
  ENTRY_MOCK(CmdSetViewport);
  ENTRY_MOCK(AllocateCommandBuffers);
  ENTRY_MOCK(BeginCommandBuffer);
  ENTRY_MOCK(ResetCommandBuffer);
  ENTRY_MOCK(CmdBeginRenderPass);
  ENTRY_MOCK(CmdEndRenderPass);
  ENTRY_MOCK(CmdBeginRendering);
  ENTRY_MOCK(CmdEndRendering);
  ENTRY_MOCK(CmdBeginRenderingKHR);
  ENTRY_MOCK(CmdEndRenderingKHR);
  ENTRY_MOCK(CmdDraw);
  ENTRY_MOCK(CmdClearAttachments);
  ENTRY_MOCK(CmdClearDepthStencilImage);
  ENTRY_MOCK(CmdPipelineBarrier);
  ENTRY_MOCK(CmdCopyImageToBuffer);
  ENTRY_MOCK(QueueSubmit);
  ENTRY_MOCK(QueueSubmit2);
#undef ENTRY_MOCK
  return nullptr;
}

void Exercise(HMODULE module, PFN_vkGetDeviceProcAddr gd, PFN_vkGetInstanceProcAddr gi, VkSwapchainKHR chain) {
#define DEPTH_D(fn) std::bit_cast<PFN_vk##fn>(gd(device1, "vk" #fn))
#define DEPTH_I(fn) std::bit_cast<PFN_vk##fn>(gi(instance, "vk" #fn))
  const auto query = std::bit_cast<wsi::DepthQuery>(GetProcAddress(module, "NRNexusVulkanDepthV1"));
  Check(query && DEPTH_D(CmdEndRenderPass) != &CmdEndRenderPass && DEPTH_I(CmdDraw) == DEPTH_D(CmdDraw), "depth dispatch");
  VkImage image{};
  const VkImageCreateInfo create{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
      .format = storage, .extent = {1920, 1080, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
      .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
  DEPTH_D(CreateImage)(device1, &create, nullptr, &image);
  VkImageView view{};
  const VkImageViewCreateInfo named{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = storage, .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
  DEPTH_D(CreateImageView)(device1, &named, nullptr, &view);
  VkRenderPass pass{};
  const VkAttachmentDescription desc{.format = storage, .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .finalLayout = layout};
  const VkAttachmentReference reference{0, layout};
  const VkSubpassDescription subpass{.pDepthStencilAttachment = &reference};
  const VkRenderPassCreateInfo render{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
      .pAttachments = &desc, .subpassCount = 1, .pSubpasses = &subpass};
  DEPTH_D(CreateRenderPass)(device1, &render, nullptr, &pass);
  VkFramebuffer fb{};
  const VkFramebufferCreateInfo framebuffer{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass,
      .attachmentCount = 1, .pAttachments = &view, .width = 1920, .height = 1080, .layers = 1};
  DEPTH_D(CreateFramebuffer)(device1, &framebuffer, nullptr, &fb);
  VkCommandBuffer app_commands[2]{};
  auto& command = app_commands[0];
  VkCommandPool pool{};
  const auto select_family = [&](uint32_t family, VkCommandPoolCreateFlags flags = 0) {
    if (pool) DEPTH_D(DestroyCommandPool)(device1, pool, nullptr);
    const VkCommandPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = flags | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    DEPTH_D(CreateCommandPool)(device1, &info, nullptr, &pool);
    const VkCommandBufferAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 2};
    DEPTH_D(AllocateCommandBuffers)(device1, &allocate, app_commands);
  };
  select_family(0);
  const auto seal = [&](bool wanted = true) {
    wsi::DepthRequest request{.needed = wanted, .device = reinterpret_cast<uintptr_t>(device1),
        .chain = std::bit_cast<uint64_t>(chain), .queue = reinterpret_cast<uintptr_t>(queue1),
        .index = 1, .width = 1920, .height = 1080};
    query(&request, sizeof(request));
    return request;
  };
  const auto execute = [&](VkQueue target) {
    const VkSubmitInfo info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command};
    Check(DEPTH_D(QueueSubmit)(target, 1, &info, VK_NULL_HANDLE) == submitted, "forward Vulkan submit result");
  };
  enum class Route { NORMAL, GROUP, MODERN, EARLY, LATE, DEFER };
  const auto acquire = [&](VkSwapchainKHR target) {
    uint32_t index = 0;
    Check(DEPTH_D(AcquireNextImageKHR)(device1, target, 0, VK_NULL_HANDLE, VK_NULL_HANDLE, &index) == VK_SUCCESS && index == 1,
          "acquire expected output");
  };
  const auto record = [&](VkCommandBufferUsageFlags flags = 0, Route route = Route::NORMAL, VkPipelineStageFlags2 signal = 0) {
    if (route != Route::LATE) acquire(chain);
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = flags};
    DEPTH_D(BeginCommandBuffer)(command, &begin);
    const VkClearValue clear{.depthStencil = {0.f, 42}};
    const VkRenderPassBeginInfo start{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass,
        .framebuffer = fb, .renderArea = {.extent = {1920, 1080}}, .clearValueCount = 1, .pClearValues = &clear};
    DEPTH_D(CmdBeginRenderPass)(command, &start, VK_SUBPASS_CONTENTS_INLINE);
    for (unsigned i = 0; i < 128; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    DEPTH_D(CmdEndRenderPass)(command);
    if (route == Route::EARLY) DEPTH_D(CmdSetEvent)(command, Make<VkEvent>(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    if (route == Route::DEFER) return;
    if (route == Route::GROUP) {
      constexpr uint32_t mask = 1;
      const VkDeviceGroupSubmitInfo group{.sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO,
          .commandBufferCount = 1, .pCommandBufferDeviceMasks = &mask};
      const VkTimelineSemaphoreSubmitInfo prefix{.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .pNext = &group};
      const VkSubmitInfo info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &prefix,
          .commandBufferCount = 1, .pCommandBuffers = &command};
      Check(DEPTH_D(QueueSubmit)(queue1, 1, &info, app_fence) == submitted && group.commandBufferCount == 1
                && prefix.pNext == &group && info.commandBufferCount == 1, "application submit structures remain unchanged");
    } else if (route == Route::MODERN) {
      const VkCommandBufferSubmitInfo entry{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
          .commandBuffer = command, .deviceMask = 1};
      const VkSemaphoreSubmitInfo done{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = Make<VkSemaphore>(), .stageMask = signal};
      const VkSubmitInfo2 info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1,
          .pCommandBufferInfos = &entry, .signalSemaphoreInfoCount = signal ? 1u : 0u, .pSignalSemaphoreInfos = signal ? &done : nullptr};
      Check(DEPTH_D(QueueSubmit2)(queue1, 1, &info, VK_NULL_HANDLE) == submitted && done.stageMask == signal, "submit2 seal");
    } else {
      execute(queue1);
      if (route == Route::LATE) acquire(chain);
    }
  };
  Check(!seal().lease, "arm only");
  record(0, Route::LATE);
#if defined(NR_NEXUS_DEV_CONTROL)
  wsi::DepthProbe probe;
  probe.request.device = reinterpret_cast<uintptr_t>(device1);
  probe.request.chain = std::bit_cast<uint64_t>(chain);
  probe.request.queue = reinterpret_cast<uintptr_t>(queue1);
  Check(query(&probe.request, sizeof(probe)) && probe.active && probe.before == 1 && probe.before_draws == 128
            && probe.before_clears == 1 && !probe.leased && probe.eligible == 1, "observe a complete pass before acquire");
#endif
  Check(!seal().lease && !copies, "learn only from work submitted before acquire");
  record(0, Route::LATE);
  DEPTH_D(ResetCommandBuffer)(command, 0);
  auto first = seal();
  Check(first.lease && first.buffer && first.reversed && first.format == storage && first.row_bytes == 1920 * 4
            && first.generation && first.width == 1920 && first.height == 1080 && !seal().lease,
        "copy survives command reset until the exact source consumes it once");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && probe.created && probe.samples == 1 && probe.usage == create.usage
            && probe.matched == 2 && probe.draws == 256 && probe.clears == 2 && probe.snapshots == 1
            && probe.submitted == 2 && probe.leased == 1, "probe reports only the accepted lease and actual submissions");
  // A busy, ineligible depth attachment should win only the diagnostic sample.
  auto multi = create;
  multi.samples = VK_SAMPLE_COUNT_4_BIT;
  multi.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  VkImage multi_image{};
  DEPTH_D(CreateImage)(device1, &multi, nullptr, &multi_image);
  auto multi_named = named;
  multi_named.image = multi_image;
  VkImageView multi_view{};
  DEPTH_D(CreateImageView)(device1, &multi_named, nullptr, &multi_view);
  auto multi_attachment = desc;
  multi_attachment.samples = multi.samples;
  multi_attachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  auto multi_info = render;
  multi_info.pAttachments = &multi_attachment;
  VkRenderPass multi_pass{};
  DEPTH_D(CreateRenderPass)(device1, &multi_info, nullptr, &multi_pass);
  auto multi_framebuffer = framebuffer;
  multi_framebuffer.renderPass = multi_pass;
  multi_framebuffer.pAttachments = &multi_view;
  VkFramebuffer multi_fb{};
  DEPTH_D(CreateFramebuffer)(device1, &multi_framebuffer, nullptr, &multi_fb);
  const VkCommandBufferBeginInfo multi_begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  DEPTH_D(BeginCommandBuffer)(command, &multi_begin);
  const VkClearValue multi_clear{.depthStencil = {1.f, 0}};
  const VkRenderPassBeginInfo multi_start{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = multi_pass, .framebuffer = multi_fb, .renderArea = {.extent = {1920, 1080}},
      .clearValueCount = 1, .pClearValues = &multi_clear};
  DEPTH_D(CmdBeginRenderPass)(command, &multi_start, VK_SUBPASS_CONTENTS_INLINE);
  for (unsigned i = 0; i < 256; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
  DEPTH_D(CmdEndRenderPass)(command);
  execute(queue1);
  Check(query(&probe.request, sizeof(probe)) && probe.peak.samples == 4 && probe.peak.usage == multi.usage
            && probe.peak.draws == 256 && probe.peak.covered == 256 && probe.peak.before == 256 && !probe.peak.eligible
            && probe.peak.direction == 1 && probe.peak.clears == 1 && !seal().lease && copies == 1,
        "discarded MSAA depth is recorded only in diagnostics");
#endif
  record();
  execute(peer);
  Check(!seal().lease, "actual foreign replay withdraws the earlier queue proof");
  record();
  execute(peer);
  const VkCommandBufferSubmitInfo cb{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd};
  const VkSubmitInfo2 batch{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &cb};
  DEPTH_I(QueueSubmit2)(queue1, 1, &batch, VK_NULL_HANDLE);
  auto second = seal();
  Check(second.lease && second.generation == first.generation && second.buffer != first.buffer,
        "later submit2 recovers the owner without overwriting the first leased snapshot");
  first.action = second.action = wsi::DepthRequest::Action::RELEASE;
  Check(query(&first, sizeof(first)) && !query(&first, sizeof(first)) && query(&second, sizeof(second)), "exact lease retirement");
  submitted = VK_ERROR_OUT_OF_HOST_MEMORY;
  record();
  Check(!seal().lease, "failed submission does not publish");
  submitted = VK_SUCCESS;
  record();
  Check(!seal(false).lease, "disabling discards the current image");
  const auto stopped = copies;
  record();
  Check(!seal().lease && copies == stopped && valid && restores == copies, "no disabled copies and all joint layouts restored");
  record();
  Check(!seal().lease, "resume learns a fresh frame");
  record();
  auto recovered = seal();
  Check(recovered.lease && recovered.buffer == first.buffer, "retired allocation available for reuse");
  recovered.action = wsi::DepthRequest::Action::RELEASE;
  Check(query(&recovered, sizeof(recovered)), "release recovered lease");
  const auto release_snapshot = [&](wsi::DepthRequest snapshot) {
    snapshot.action = wsi::DepthRequest::Action::RELEASE;
    Check(snapshot.lease && query(&snapshot, sizeof(snapshot)), "release ordinary snapshot");
  };
  record(VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
  release_snapshot(seal());
  Check(!extra && !markers, "ordinary single-queue submissions stay untouched");
  const auto present_without_frontend = [&](VkSwapchainKHR target) {
    const uint32_t index = 1;
    const VkPresentInfoKHR info{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .swapchainCount = 1, .pSwapchains = &target, .pImageIndices = &index};
    Check(DEPTH_D(QueuePresentKHR)(queue1, &info) == VK_SUCCESS, "present at actual source queue boundary");
  };
  record(0, Route::LATE);
  present_without_frontend(chain);
  Check(!seal().lease, "skipped frontend cannot leak the preceding submission");
  record(0, Route::DEFER);
  Check(!seal().lease, "unsubmitted recording cannot claim a frame");
  execute(queue1);
  release_snapshot(seal());
  Check(!seal().lease, "submission after the previous present belongs only to the current interval");
  record(0, Route::LATE);
  const auto other = Make<VkSwapchainKHR>();
  acquire(other);
  Check(!seal().lease, "explicitly competing swapchain disqualifies an unbound submission");
  present_without_frontend(other);
  for (const auto family : {1u, 2u}) {
    select_family(family);
    const auto before = copies;
    const auto seals = extra;
    record(VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
    Check(!seal().lease && copies == before, "concurrent mutable writes are never injected");
    record(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    release_snapshot(seal());
    Check(extra == seals, "one-time recording has no extra copy");
    record(0, Route::GROUP);
    const auto snapshot = seal();
    execute(peer);
    Check(snapshot.buffer == std::bit_cast<uint64_t>(frozen_plane)
              && snapshot.buffer != std::bit_cast<uint64_t>(mutable_plane) && extra == seals + 1,
          "post-claim foreign replay can only update the recording's scratch");
    release_snapshot(snapshot);
    record(0, Route::MODERN);
    release_snapshot(seal());
    record(0, Route::EARLY);
    Check(!seal().lease && extra == seals + 2, "early in-command completion does not publish mutable data");
    submitted = VK_ERROR_OUT_OF_HOST_MEMORY;
    record();
    Check(!seal().lease, "failed augmented submit is not retried or published");
    submitted = VK_SUCCESS;
    record(0, Route::LATE);
    const auto late = seal();
    Check(late.lease && late.buffer == std::bit_cast<uint64_t>(frozen_plane),
          "pre-acquire mutable submission uses the existing private seal");
    release_snapshot(late);
  }
  Check(valid && modern == 2 && grouped == 2 && markers == 2, "preserved group prefix, command masks and caller fences");
  record(0, Route::MODERN, VK_PIPELINE_STAGE_2_COPY_BIT);
  release_snapshot(seal());
  record(0, Route::MODERN, VK_PIPELINE_STAGE_2_TRANSFER_BIT);
  release_snapshot(seal());
  record(0, Route::MODERN, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
  Check(!seal().lease && modern == 4 && valid, "only signals covering the mutable read permit a seal");
  // Leave one scratch and one sealed snapshot beside six direct reader leases.
  std::array<wsi::DepthRequest, 6> busy{};
  for (auto& reader : busy) {
    record(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    reader = seal();
    Check(reader.lease != 0, "hold direct reader lease");
  }
  record();
  const auto sealed = seal();
  Check(sealed.lease && sealed.buffer == std::bit_cast<uint64_t>(frozen_plane), "last two slots used by the seal job");
  retire_jobs = false;
  record(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
  Check(!seal().lease, "pending job and leased outputs cannot be recycled");
  retire_jobs = true;
  record(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
  const auto direct = seal();
  Check(direct.lease && direct.buffer == std::bit_cast<uint64_t>(mutable_plane) && direct.buffer != sealed.buffer,
        "direct capture reclaims only the completed scratch when the pool is full");
  release_snapshot(direct);
  release_snapshot(sealed);
  for (const auto& reader : busy) release_snapshot(reader);
  // A LOAD pass can receive its depth clear in another command buffer
  // before acquire. A later clear on that image must not relabel the copy.
  select_family(0);
  auto loaded = desc;
  loaded.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  loaded.initialLayout = layout;
  auto render_load = render;
  render_load.pAttachments = &loaded;
  VkRenderPass load_pass{};
  DEPTH_D(CreateRenderPass)(device1, &render_load, nullptr, &load_pass);
  const auto begin_commands = [&] {
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    DEPTH_D(BeginCommandBuffer)(command, &begin);
  };
  const auto submit_commands = [&] {
    DEPTH_D(EndCommandBuffer)(command);
    execute(queue1);
  };
  const auto clear_image = [&](float depth, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT) {
    begin_commands();
    VkImageMemoryBarrier barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {joint, 0, 1, 0, 1}};
    DEPTH_D(CmdPipelineBarrier)(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    const VkClearDepthStencilValue value{depth, 0};
    const VkImageSubresourceRange range{aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    DEPTH_D(CmdClearDepthStencilImage)(command, image, barrier.newLayout, &value, 1, &range);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = layout;
    DEPTH_D(CmdPipelineBarrier)(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    submit_commands();
  };
  const auto scene = [&](float depth, uint32_t width, bool draw_before = false) {
    begin_commands();
    const VkRenderPassBeginInfo start{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = load_pass,
        .framebuffer = fb, .renderArea = {.extent = {1920, 1080}}};
    DEPTH_D(CmdBeginRenderPass)(command, &start, VK_SUBPASS_CONTENTS_INLINE);
    const auto draw = [&] {
      for (unsigned i = 0; i < 128; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    };
    if (draw_before) draw();
    const VkClearAttachment clear{.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue = {.depthStencil = {depth, 0}}};
    const VkClearRect region{.rect = {.extent = {width, 1080}}, .layerCount = 1};
    DEPTH_D(CmdClearAttachments)(command, 1, &clear, 1, &region);
    if (!draw_before) draw();
    DEPTH_D(CmdEndRenderPass)(command);
    submit_commands();
  };
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)), "reset depth sample");
#endif
  clear_image(1.f);
  clear_image(0.f, VK_IMAGE_ASPECT_STENCIL_BIT);
  scene(0.f, 960);
  clear_image(0.f);
  acquire(chain);
  const auto forward = seal();
  Check(forward.lease && !forward.reversed, "only preceding full depth writes determine direction");
  release_snapshot(forward);
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && probe.peak.direction == 1 && probe.peak.clears == 1,
        "LOAD pass shows the full image clear before its draws");
#endif
  clear_image(.5f);
  scene(1.f, 960);
  acquire(chain);
  const auto prior = seal();
  Check(prior.lease && prior.reversed, "partial or ambiguous clear preserves the submitted direction");
  release_snapshot(prior);
  const auto before_clear = copies;
  scene(1.f, 1920, true);
  acquire(chain);
  Check(!seal().lease && copies == before_clear, "in-pass clear drops all earlier draws from the surviving segment");
  scene(0.f, 1920);
  acquire(chain);
  const auto inside = seal();
  Check(inside.lease && inside.reversed && valid && cleared_inside == 4 && cleared_image == 4,
        "full in-pass depth clear directs subsequent draws and both commands reach the ICD");
  release_snapshot(inside);
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && probe.peak.direction == 2 && probe.peak.clears == 3,
        "one image clear and two full in-pass clears reach the same depth sample");
#endif
  select_family(2, VK_COMMAND_POOL_CREATE_PROTECTED_BIT);
  const auto before_protected = copies;
  record(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
  Check(!seal().lease && copies == before_protected, "protected command pools stay outside ordinary capture");
  DEPTH_D(DestroyCommandPool)(device1, pool, nullptr);
  Check(!seal(false).lease, "cleanly disarm");

  // A color-pass snapshot is raw input. Enable it independently of depth
  // and leave the same submitted recording/lease rules in force.
  pool = VK_NULL_HANDLE;
  select_family(0);
  VkImageView dynamic_motion{};
  const auto make_motion = [&](VkFormat format, bool depth, VkAttachmentStoreOp store = VK_ATTACHMENT_STORE_OP_STORE) {
    constexpr auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    auto motion_image_info = create;
    motion_image_info.format = format;
    motion_image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage mv_image{};
    DEPTH_D(CreateImage)(device1, &motion_image_info, nullptr, &mv_image);
    auto view_info = named;
    view_info.image = mv_image;
    view_info.format = format;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageView mv_view{};
    DEPTH_D(CreateImageView)(device1, &view_info, nullptr, &mv_view);
    dynamic_motion = mv_view;
    const VkAttachmentDescription color{.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = store, .finalLayout = color_layout};
    const VkAttachmentDescription declarations[]{color, desc};
    const VkAttachmentReference color_ref{0, color_layout};
    const VkAttachmentReference depth_ref{1, layout};
    const VkSubpassDescription mv_subpass{.colorAttachmentCount = 1, .pColorAttachments = &color_ref,
        .pDepthStencilAttachment = depth ? &depth_ref : nullptr};
    auto pass_info = render;
    pass_info.attachmentCount = depth ? 2 : 1;
    pass_info.pAttachments = declarations;
    pass_info.pSubpasses = &mv_subpass;
    VkRenderPass mv_pass{};
    DEPTH_D(CreateRenderPass)(device1, &pass_info, nullptr, &mv_pass);
    const VkImageView mv_views[]{mv_view, view};
    auto fb_info = framebuffer;
    fb_info.renderPass = mv_pass;
    fb_info.attachmentCount = pass_info.attachmentCount;
    fb_info.pAttachments = mv_views;
    VkFramebuffer mv_fb{};
    DEPTH_D(CreateFramebuffer)(device1, &fb_info, nullptr, &mv_fb);
    return std::tuple{mv_pass, mv_fb, pass_info.attachmentCount};
  };
  const auto seal_scene = [&](bool depth, bool motion) {
    wsi::SceneRequest request{
        .depth = {.needed = depth, .device = reinterpret_cast<uintptr_t>(device1),
                  .chain = std::bit_cast<uint64_t>(chain), .queue = reinterpret_cast<uintptr_t>(queue1),
                  .index = 1, .width = 1920, .height = 1080},
        .motion_needed = motion,
    };
    query(&request.depth, sizeof(request));
    Check(request.supported == 1, "scene ABI recognized during warmup and on empty frames");
    return request;
  };
  const auto release_motion = [&](const wsi::MotionCandidate& candidate) {
    wsi::DepthRequest release{.action = wsi::DepthRequest::Action::RELEASE,
        .device = reinterpret_cast<uintptr_t>(device1), .lease = candidate.lease};
    Check(candidate.lease && query(&release, sizeof(release)), "release independent motion lease");
  };
  const auto record_motion = [&](VkCommandBuffer list, const auto& target, VkRect2D area, VkCommandBufferUsageFlags flags) {
    motion_area = area;
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = flags};
    DEPTH_D(BeginCommandBuffer)(list, &begin);
    VkClearValue clear[2]{};
    clear[1].depthStencil.depth = 0.f;
    const auto [render_pass, target_framebuffer, attachment_count] = target;
    const VkRenderPassBeginInfo start{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = render_pass,
        .framebuffer = target_framebuffer, .renderArea = area, .clearValueCount = attachment_count, .pClearValues = clear};
    DEPTH_D(CmdBeginRenderPass)(list, &start, VK_SUBPASS_CONTENTS_INLINE);
    for (unsigned i = 0; i < 128; ++i) DEPTH_D(CmdDraw)(list, 3, 1, 0, 0);
    DEPTH_D(CmdEndRenderPass)(list);
    DEPTH_D(EndCommandBuffer)(list);
  };
  const auto draw_motion = [&](const auto& target, VkRect2D area, VkQueue queue = queue1,
                               VkCommandBufferUsageFlags flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) {
    record_motion(command, target, area, flags);
    execute(queue);
    acquire(chain);
  };
  const auto pair = make_motion(VK_FORMAT_R16G16_SFLOAT, true);
  constexpr VkRect2D full{{0, 0}, {1920, 1080}};
  Check(!seal_scene(true, true).motion.lease, "new demand observes the next rendering");
  for (unsigned i = 0; i < 4; ++i) {
    draw_motion(pair, full);
    const auto both = seal_scene(true, true);
    Check(both.motion.lease && both.motion.format == VK_FORMAT_R16G16_SFLOAT && both.motion.row_bytes == 1920 * 4,
          "preserve RG16F channel bytes on the same submitted source frame");
    if (i == 3) {
      Check(both.depth.lease && both.depth.buffer != both.motion.buffer && both.depth.lease != both.motion.lease,
            "depth and motion get independent GPU buffers and leases at one seal");
    }
    if (both.depth.lease) release_snapshot(both.depth);
    release_motion(both.motion);
  }
  const auto draw_dynamic = [&](bool observe_depth) {
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    const VkRenderingAttachmentInfo depth{.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view,
        .imageLayout = layout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = {.depthStencil = {0.f, 42}}};
    const VkRenderingAttachmentInfo mv{.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dynamic_motion,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo rendering{.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = VK_RENDERING_SUSPENDING_BIT,
        .renderArea = full, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &mv, .pDepthAttachment = &depth};
    const auto before = copies, vectors_before = motion_copies;
    DEPTH_D(BeginCommandBuffer)(command, &begin);
    DEPTH_D(CmdBeginRendering)(command, &rendering);
    Check(dynamic_store == (observe_depth ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE)
              && depth.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE, "only an active reader retains the stored depth");
    for (unsigned i = 0; i < 127; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    DEPTH_D(CmdEndRendering)(command);
    Check(copies == before && motion_copies == vectors_before, "suspended rendering records no transfers");
    rendering.flags = VK_RENDERING_RESUMING_BIT;
    DEPTH_D(CmdBeginRenderingKHR)(command, &rendering);
    DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    DEPTH_D(CmdEndRenderingKHR)(command);
    DEPTH_D(EndCommandBuffer)(command);
    execute(queue1);
    acquire(chain);
  };
  draw_dynamic(true);
  const auto dynamic_pair = seal_scene(true, true);
  Check(dynamic_pair.motion.lease && dynamic_pair.depth.lease && dynamic_pair.depth.reversed && valid,
        "core and KHR dynamic rendering keep one submitted depth/motion run across resume");
  release_snapshot(dynamic_pair.depth);
  release_motion(dynamic_pair.motion);
  select_family(1);
  const auto prior_seals = extra;
  draw_motion(pair, full, queue1, 0);
  const auto paired_seal = seal_scene(true, true);
  Check(paired_seal.depth.lease && paired_seal.motion.lease && extra == prior_seals + 2
            && paired_seal.depth.buffer != paired_seal.motion.buffer, "one seal command freezes both planes of one batch");
  execute(peer);
  release_snapshot(paired_seal.depth);
  release_motion(paired_seal.motion);

  const auto velocity = make_motion(VK_FORMAT_R16G16_SFLOAT, false);
  for (const auto route : {Route::NORMAL, Route::MODERN, Route::EARLY}) {
    record(0, Route::DEFER);
    DEPTH_D(EndCommandBuffer)(command);
    record_motion(app_commands[1], velocity, full, 0);
    const auto before = extra;
    const auto tails = split_tails;
    if (route == Route::NORMAL) {
      const VkSubmitInfo info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
          .commandBufferCount = 2, .pCommandBuffers = app_commands};
      Check(DEPTH_D(QueueSubmit)(queue1, 1, &info, VK_NULL_HANDLE) == VK_SUCCESS, "split depth then motion");
    } else {
      const VkCommandBufferSubmitInfo entries[]{
          {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = app_commands[1], .deviceMask = 1},
          {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = command, .deviceMask = 1}};
      const VkSemaphoreSubmitInfo signal{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = Make<VkSemaphore>(), .stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT};
      const bool early = route == Route::EARLY;
      const VkSubmitInfo2 infos[]{
          {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = early ? 1u : 2u, .pCommandBufferInfos = entries,
           .signalSemaphoreInfoCount = early ? 1u : 0u, .pSignalSemaphoreInfos = early ? &signal : nullptr},
          {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = entries + 1}};
      Check(DEPTH_D(QueueSubmit2)(queue1, early ? 2 : 1, infos, VK_NULL_HANDLE) == VK_SUCCESS, "split motion then depth");
    }
    const auto result = seal_scene(true, true);
    Check(valid && result.depth.lease, "split submit retains depth");
    if (route == Route::EARLY) {
      Check(!result.motion.lease && extra == before + 1 && !velocity_copy,
            "depth tail cannot borrow motion across an earlier submit signal");
    } else {
      Check(result.motion.lease && result.motion.buffer == std::bit_cast<uint64_t>(velocity_copy)
                && result.depth.buffer != result.motion.buffer && split_tails == tails + 1 && extra == before + 2,
            "one tail freezes both replayable command buffers in either order");
      release_motion(result.motion);
    }
    release_snapshot(result.depth);
  }
  select_family(0);
  const auto audit_pair = [&](uint64_t promote) {
    record_motion(command, pair, full, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    record_motion(app_commands[1], velocity, full, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    const VkSubmitInfo submissions[]{
        {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = app_commands},
        {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = app_commands + 1}};
    Check(DEPTH_D(QueueSubmit)(queue1, 2, submissions, VK_NULL_HANDLE) == VK_SUCCESS, "two submitted velocity candidates");
    acquire(chain);
    wsi::LayoutRequest layouts{};
    auto& request = layouts.audit;
    auto& fields = request.raster.view.scene;
    fields.depth = {.needed = 1, .device = reinterpret_cast<uintptr_t>(device1),
                    .chain = std::bit_cast<uint64_t>(chain), .queue = reinterpret_cast<uintptr_t>(queue1),
                    .index = 1, .width = 1920, .height = 1080};
    fields.motion_needed = 1;
    request.feedback.accepted_motion = promote;
    Check(query(&fields.depth, promote ? sizeof(request) : sizeof(layouts)) && fields.supported && fields.depth.lease && fields.motion.lease
              && request.depth_key && (request.facts & wsi::AuditRequest::DIRECTION_KNOWN) && fields.depth.reversed,
          "extended query retains submitted primary D and direction");
    release_snapshot(fields.depth);
    release_motion(fields.motion);
    if (promote) {
      Check(fields.motion.generation == promote && !request.other_motion.lease,
            "motion audit promotes the runner-up without a second steady lease");
    } else {
      Check(layouts.motion_layout && layouts.other_motion_layout && layouts.motion_layout != layouts.other_motion_layout,
            "different pass bindings keep distinct structural readings across the WSI boundary");
      Check(request.other_motion.lease && request.other_motion.buffer != fields.motion.buffer
                && request.other_motion.generation != fields.motion.generation,
            "submitted runner-up retains its own buffer, identity and lease");
      release_motion(request.other_motion);
    }
    return request.other_motion.generation;
  };
  const auto promote = audit_pair(0);
  audit_pair(promote);
  Check(!seal_scene(true, false).motion.lease, "withdraw only motion demand");
  const auto motion_stopped = motion_copies;
  draw_motion(pair, full);
  const auto depth_only = seal_scene(true, false);
  Check(depth_only.depth.lease && !depth_only.motion.lease && motion_copies == motion_stopped, "depth carries on while motion is off");
  release_snapshot(depth_only.depth);

  const auto vectors = make_motion(VK_FORMAT_R32G32_SFLOAT, false);
  const auto discarded = make_motion(VK_FORMAT_R32G32_SFLOAT, false, VK_ATTACHMENT_STORE_OP_DONT_CARE);
  constexpr VkRect2D cropped{{3, 5}, {1901, 1069}};
  seal_scene(false, true);
  motion_area = full;
  draw_dynamic(false);
  const auto dynamic_motion_only = seal_scene(false, true);
  Check(!dynamic_motion_only.depth.lease && dynamic_motion_only.motion.lease && valid,
        "motion-only demand leaves the game's dynamic depth store untouched");
  release_motion(dynamic_motion_only.motion);
  draw_motion(vectors, cropped);
  const auto motion_only = seal_scene(false, true);
  Check(!motion_only.depth.lease && motion_only.motion.lease && motion_only.motion.format == VK_FORMAT_R32G32_SFLOAT
            && motion_only.motion.width == 1901 && motion_only.motion.height == 1069 && motion_only.motion.row_bytes == 1901 * 8,
        "motion-only RG32F snapshot retains its active crop and full precision");
  const auto key = motion_only.motion.generation;
  release_motion(motion_only.motion);
  draw_motion(vectors, cropped);
  const auto again = seal_scene(false, true);
  Check(again.motion.generation == key, "motion key follows image identity across frames and pool slots");
  release_motion(again.motion);
  for (const auto format : {VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_UNORM,
                            VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_UNORM}) {
    const auto packed = make_motion(format, false);
    draw_motion(packed, cropped);
    const auto channels = seal_scene(false, true);
    const bool wide = format == VK_FORMAT_R16G16B16A16_SNORM || format == VK_FORMAT_R16G16B16A16_UNORM;
    Check(channels.motion.lease && channels.motion.format == format
              && channels.motion.row_bytes == cropped.extent.width * (wide ? 8 : 4),
          "all packed channels survive the source-side snapshot");
    release_motion(channels.motion);
  }
  const auto before_discard = motion_copies;
  draw_motion(discarded, cropped);
  Check(!seal_scene(false, true).motion.lease && motion_copies == before_discard, "discarded color attachment is not a motion candidate");
  draw_motion(vectors, cropped, peer);
  Check(!seal_scene(false, true).motion.lease, "foreign queue cannot publish motion");
  submitted = VK_ERROR_OUT_OF_HOST_MEMORY;
  draw_motion(vectors, cropped);
  Check(!seal_scene(false, true).motion.lease, "failed submission cannot publish motion");
  submitted = VK_SUCCESS;
  Check(valid && motion_copies == motion_restores, "motion uses a color barrier, crop and declared final layout");
  seal(false);
  Check(!seal().lease, "arm before MSAA depth");
  auto ms_image = create;
  ms_image.extent = msaa_extent;
  ms_image.samples = VK_SAMPLE_COUNT_4_BIT;
  // The explicit KHR case carries the observed transfer and sampling flags.
  // Core 1.2 also exercises a game image with no transfer permission.
  if (expected_extensions == 3) ms_image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  else ms_image.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
  DEPTH_D(CreateImage)(device1, &ms_image, nullptr, &msaa_source);
  auto ms_named = named;
  ms_named.image = msaa_source;
  VkImageView ms_view{};
  DEPTH_D(CreateImageView)(device1, &ms_named, nullptr, &ms_view);
  auto ms_attachment = desc;
  ms_attachment.samples = ms_image.samples;
  ms_attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  ms_attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
  auto ms_color = ms_image;
  ms_color.format = VK_FORMAT_R8G8B8A8_UNORM;
  ms_color.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  VkImage color_image{};
  DEPTH_D(CreateImage)(device1, &ms_color, nullptr, &color_image);
  auto color_info = named;
  color_info.image = color_image;
  color_info.format = ms_color.format;
  color_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  VkImageView color_view{};
  DEPTH_D(CreateImageView)(device1, &color_info, nullptr, &color_view);
  const VkAttachmentReference ms_color_ref{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  const VkAttachmentDescription ms_attachments[]{ms_attachment,
      {.format = ms_color.format, .samples = ms_color.samples, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
       .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .finalLayout = ms_color_ref.layout}};
  auto ms_subpass = subpass;
  ms_subpass.colorAttachmentCount = 1;
  ms_subpass.pColorAttachments = &ms_color_ref;
  auto ms_render = render;
  ms_render.attachmentCount = 2;
  ms_render.pAttachments = ms_attachments;
  ms_render.pSubpasses = &ms_subpass;
  VkRenderPass ms_pass{};
  DEPTH_D(CreateRenderPass)(device1, &ms_render, nullptr, &ms_pass);
  auto ms_framebuffer = framebuffer;
  ms_framebuffer.renderPass = ms_pass;
  ms_framebuffer.width = ms_image.extent.width;
  ms_framebuffer.height = ms_image.extent.height;
  const VkImageView ms_views[]{ms_view, color_view};
  ms_framebuffer.attachmentCount = 2;
  ms_framebuffer.pAttachments = ms_views;
  VkFramebuffer ms_fb{};
  DEPTH_D(CreateFramebuffer)(device1, &ms_framebuffer, nullptr, &ms_fb);
  enum class ClearKind { NONE, DEPTH, PARTIAL_DEPTH, COLOR };
  const auto ms_record = [&](VkQueue queue, VkCommandBufferUsageFlags flags, VkDescriptorSet camera_set = VK_NULL_HANDLE,
                             bool repeated = false, ClearKind split = ClearKind::NONE,
                             const VkViewport* measured = nullptr, uint32_t previous_draws = 0) {
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = flags};
    DEPTH_D(BeginCommandBuffer)(command, &begin);
    if (camera_set) {
      const VkViewport viewport{0.f, 1080.f, 1920.f, -1080.f, 0.f, 1.f};
      if (!measured) DEPTH_D(CmdSetViewport)(command, 0, 1, &viewport);
      constexpr uint32_t dynamic_offset = 1024;
      DEPTH_D(CmdBindDescriptorSets)(command, VK_PIPELINE_BIND_POINT_GRAPHICS, Make<VkPipelineLayout>(),
                                    0, 1, &camera_set, 1, &dynamic_offset);
    }
    const bool subview = measured && measured->width > 0.f;
    const VkClearValue clear{.depthStencil = {camera_set ? 0.f : 1.f, 42}};
    const VkRenderPassBeginInfo start{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = ms_pass, .framebuffer = ms_fb, .renderArea = subview ? VkRect2D{{64, 36}, full.extent} : full,
        .clearValueCount = 1, .pClearValues = &clear};
    if (repeated) {
      DEPTH_D(CmdBeginRenderPass)(command, &start, VK_SUBPASS_CONTENTS_INLINE);
      for (unsigned i = 0; i < 144; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
      DEPTH_D(CmdEndRenderPass)(command);
    }
    DEPTH_D(CmdBeginRenderPass)(command, &start, VK_SUBPASS_CONTENTS_INLINE);
    if (split != ClearKind::NONE) {
      const unsigned old_draws = (previous_draws ? previous_draws : (split == ClearKind::DEPTH ? 640u : 128u));
      for (unsigned i = 0; i < old_draws; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
      // Bind the next camera before the clear. Neither the viewport nor
      // this dynamic offset is reissued with the surviving geometry.
      constexpr uint32_t second_offset = 0;
      DEPTH_D(CmdBindDescriptorSets)(command, VK_PIPELINE_BIND_POINT_GRAPHICS, Make<VkPipelineLayout>(),
                                    0, 1, &camera_set, 1, &second_offset);
      VkClearAttachment wipe{};
      wipe.aspectMask = split == ClearKind::COLOR ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
      VkClearRect coverage{.rect = full, .layerCount = 1};
      if (split == ClearKind::PARTIAL_DEPTH) coverage.rect.extent.width /= 2;
      DEPTH_D(CmdClearAttachments)(command, 1, &wipe, 1, &coverage);
    }
    // Same constants and viewport size. Neither the first nor the last draw owns this camera.
    const auto inset = [&] {
      auto alternate = *measured;
      alternate.x += 96.f;
      alternate.minDepth = 0.f;
      DEPTH_D(CmdSetViewport)(command, 0, 1, &alternate);
      DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    };
    if (subview) {
      inset();
      DEPTH_D(CmdSetViewport)(command, 0, 1, measured);
    }
    for (unsigned i = 0; i < 128; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    if (subview) inset();
    DEPTH_D(CmdEndRenderPass)(command);
    DEPTH_D(EndCommandBuffer)(command);
    execute(queue);
    acquire(chain);
  };
  const auto ms_frame = [&](VkQueue queue = queue1, VkCommandBufferUsageFlags flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) {
    ms_record(queue, flags);
    return seal();
  };
  const auto direct_copies = copies;
  Check(!ms_frame().lease && !resolves, "learn prior to any private depth resolve");
  fail_resolve = true;
  Check(!ms_frame().lease && !resolves && copies == direct_copies, "failed setup never copies a multisampled image");
  fail_resolve = false;
  const auto first_msaa = ms_frame();
  Check(first_msaa.lease && !first_msaa.reversed && first_msaa.format == storage && first_msaa.row_bytes == 1920 * 4
            && resolves == 1 && msaa_copies == 1 && valid, "recover with a private single-sample depth copy");
  release_snapshot(first_msaa);
  const auto created_images = resolve_images, created_fbs = resolve_framebuffers;
  const auto reused = ms_frame();
  Check(reused.lease && reused.buffer == first_msaa.buffer && resolve_images == created_images && resolve_framebuffers == created_fbs,
        "retired source recording and lease allow the same resolve slot to be reused");
  release_snapshot(reused);
  Check(!ms_frame(peer).lease, "foreign queue cannot publish resolved depth");
  submitted = VK_ERROR_OUT_OF_HOST_MEMORY;
  Check(!ms_frame().lease, "failed submission cannot publish resolved depth");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && !probe.attempts.count && !probe.attempts.winner
            && probe.msaa_no_resolve && probe.msaa_submitted < probe.msaa_attempts,
        "unsubmitted and failed resolves have separate recording and selection receipts");
#endif
  submitted = VK_SUCCESS;
  // The constant ring, layout and template predate camera demand. All
  // three offsets must be honored, including the dynamic slice at bind.
  const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = uniform_ring.size()};
  VkDeviceMemory ring_memory{};
  DEPTH_D(AllocateMemory)(device1, &allocation, nullptr, &ring_memory);
  void* mapped = nullptr;
  DEPTH_D(MapMemory)(device1, ring_memory, 0, VK_WHOLE_SIZE, 0, &mapped);
  VkBuffer ring{};
  const VkBufferCreateInfo ring_info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = uniform_ring.size() - 1024, .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
  DEPTH_D(CreateBuffer)(device1, &ring_info, nullptr, &ring);
  DEPTH_D(BindBufferMemory)(device1, ring, ring_memory, 1024);
  constexpr auto type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
  const VkDescriptorSetLayoutBinding binding{.binding = 3, .descriptorType = type, .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT};
  const VkDescriptorSetLayoutCreateInfo layout_info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1, .pBindings = &binding};
  VkDescriptorSetLayout set_layout{};
  DEPTH_D(CreateDescriptorSetLayout)(device1, &layout_info, nullptr, &set_layout);
  const VkDescriptorSetAllocateInfo set_info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = Make<VkDescriptorPool>(), .descriptorSetCount = 1, .pSetLayouts = &set_layout};
  VkDescriptorSet camera_set{};
  DEPTH_D(AllocateDescriptorSets)(device1, &set_info, &camera_set);
  const VkDescriptorUpdateTemplateEntry entry{3, 0, 1, type, 0, sizeof(VkDescriptorBufferInfo)};
  const VkDescriptorUpdateTemplateCreateInfo template_info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,
      .descriptorUpdateEntryCount = 1, .pDescriptorUpdateEntries = &entry, .descriptorSetLayout = set_layout};
  VkDescriptorUpdateTemplate fill{};
  DEPTH_D(CreateDescriptorUpdateTemplate)(device1, &template_info, nullptr, &fill);
  const VkDescriptorBufferInfo slice{ring, 1024, sizeof(truth::Block)};
  DEPTH_D(UpdateDescriptorSetWithTemplate)(device1, camera_set, fill, &slice);
  const auto seal_camera = [&] {
    wsi::CameraRequest extended{};
    auto& depth = extended.scene.depth;
    depth = {.needed = 1, .device = reinterpret_cast<uintptr_t>(device1), .chain = std::bit_cast<uint64_t>(chain),
             .queue = reinterpret_cast<uintptr_t>(queue1), .index = 1, .width = 1920, .height = 1080};
    const bool accepted = query(&depth, sizeof(extended)) != FALSE;
    Check(extended.scene.supported && accepted == (depth.lease != 0), "camera query closes one depth request");
    if (accepted) release_snapshot(depth);
    return extended;
  };
  Check(!seal_camera().camera, "cannot infer a camera before a submitted scene");
  auto retained_attachments = std::to_array(ms_attachments);
  retained_attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  retained_attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  retained_attachments[0].initialLayout = layout;
  auto retained_render = ms_render;
  retained_render.pAttachments = retained_attachments.data();
  VkRenderPass retained_pass{};
  DEPTH_D(CreateRenderPass)(device1, &retained_render, nullptr, &retained_pass);
  constexpr VkRect2D retained_area{{0, 4}, {1920, 1072}};
  const auto record_retained = [&](bool replace_depth) {
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    DEPTH_D(BeginCommandBuffer)(command, &begin);
    constexpr VkViewport viewport{0.f, 1080.f, 1920.f, -1080.f, 0.f, 1.f};
    DEPTH_D(CmdSetViewport)(command, 0, 1, &viewport);
    const auto bind = [&](uint32_t offset) {
      DEPTH_D(CmdBindDescriptorSets)(command, VK_PIPELINE_BIND_POINT_GRAPHICS, Make<VkPipelineLayout>(),
                                    0, 1, &camera_set, 1, &offset);
    };
    bind(1024);
    const VkClearValue clear{.depthStencil = {0.f, 42}};
    VkRenderPassBeginInfo start{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = ms_pass, .framebuffer = ms_fb, .renderArea = full, .clearValueCount = 1, .pClearValues = &clear};
    DEPTH_D(CmdBeginRenderPass)(command, &start, VK_SUBPASS_CONTENTS_INLINE);
    for (unsigned i = 0; i < 128; ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    DEPTH_D(CmdEndRenderPass)(command);
    start.renderPass = retained_pass;
    start.renderArea = replace_depth ? full : retained_area;
    start.clearValueCount = 0;
    start.pClearValues = nullptr;
    DEPTH_D(CmdBeginRenderPass)(command, &start, VK_SUBPASS_CONTENTS_INLINE);
    if (replace_depth) {
      const VkClearAttachment overwrite{.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue = clear};
      const VkClearRect coverage{.rect = full, .layerCount = 1};
      DEPTH_D(CmdClearAttachments)(command, 1, &overwrite, 1, &coverage);
    }
    // The tail records no usable camera data. Only a real full depth clear
    // removes the geometry recorded by the earlier pass.
    bind(0);
    for (unsigned i = 0; i < (replace_depth ? 144u : 1u); ++i) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
    DEPTH_D(CmdEndRenderPass)(command);
    DEPTH_D(EndCommandBuffer)(command);
    execute(queue1);
    acquire(chain);
  };
  truth::Camera retained_pose{};
  unsigned retained_answers = 0;
  std::memset(static_cast<std::byte*>(mapped) + 2048, 0, sizeof(truth::Block));
  for (uint32_t frame = 0; frame < 96; ++frame) {
    const auto previous = retained_pose;
    retained_pose = truth::Step(previous, frame);
    const auto block = truth::GBufferBlock(retained_pose, previous, false);
    std::memcpy(static_cast<std::byte*>(mapped) + 3072, block.data(), sizeof(block));
    const auto copies_before = resolves;
    record_retained(false);
    const auto result = seal_camera();
    if (!result.camera) continue;
    Check(resolves == copies_before + 2 && result.scene.depth.height == retained_area.extent.height
              && result.scene.depth.buffer == std::bit_cast<uint64_t>(last_msaa_plane),
          "the camera is returned with the later LOAD snapshot from the same depth segment");
    double expected[16]{};
    truth::Matrix(retained_pose, true, false, false, expected);
    for (size_t i = 4; i < 8; ++i) expected[i] *= 1080. / retained_area.extent.height;
    for (size_t i = 0; i < 16; ++i)
      Check(std::abs(result.camera.world_to_clip[i] - expected[i]) < 1.e-5 * (1. + std::abs(expected[i])),
            "the retained geometry supplies the current absolute projection");
    ++retained_answers;
  }
  Check(retained_answers > 1, "learn geometry that survives the camera-free LOAD tail");
  record_retained(true);
  const auto overwritten = seal_camera();
  Check(overwritten.scene.depth.lease && overwritten.scene.depth.buffer == std::bit_cast<uint64_t>(last_msaa_plane)
            && !overwritten.camera,
        "a full clear before the first tail draw discards even the camera of a prior pass");
  DEPTH_D(DestroyRenderPass)(device1, retained_pass, nullptr);
  // Run the single-pass and in-pass-clear cases from a fresh camera search.
  seal();
  seal_camera();
  truth::Camera pose{};
  unsigned answers = 0;
  for (uint32_t frame = 0; frame < 96; ++frame) {
    const auto before = pose;
    pose = truth::Step(before, frame);
    const auto block = truth::GBufferBlock(pose, before, false);
    auto discarded = pose;
    discarded.yaw += 0.8;
    discarded.eye[0] += 23.0;
    const auto first = truth::GBufferBlock(discarded, discarded, false);
    // Both views have enough draws to be judged mixed if training uses the
    // whole image. Only the second one's pixels remain after the full clear.
    std::memcpy(static_cast<std::byte*>(mapped) + 3072, first.data(), sizeof(first));
    std::memcpy(static_cast<std::byte*>(mapped) + 2048, block.data(), sizeof(block));
    ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set, false, ClearKind::DEPTH, nullptr, 256);
    const auto result = seal_camera();
    if (!result.camera) continue;
    Check(result.scene.depth.lease && result.scene.depth.reversed, "absolute camera belongs to this resolved depth");
    double expected[16]{};
    truth::Matrix(pose, true, false, false, expected);
    for (size_t i = 0; i < 16; ++i)
      Check(std::abs(result.camera.world_to_clip[i] - expected[i]) < 1.e-5 * (1. + std::abs(expected[i])),
            "current unjittered world projection with negative viewport height");
    ++answers;
  }
  Check(answers > 1, "upstream camera learned the surviving depth after repeated full clears");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && probe.lease_width == 1920 && probe.lease_height == 1080
            && probe.lease_samples == 4 && probe.lease_draws == 128 && probe.msaa_resolves == resolves
            && probe.leased_msaa < probe.msaa_resolves && probe.camera_requested && probe.camera_owner
            && probe.camera_active && probe.camera_maps && probe.camera_sets && probe.camera_draws
            && probe.camera_calls && probe.camera_answers == answers + retained_answers,
        "actual leased MSAA target, recorded resolves and selected absolute cameras have independent receipts");
#endif
  const auto last = truth::GBufferBlock(pose, pose, false);
  std::memcpy(static_cast<std::byte*>(mapped) + 3072, last.data(), sizeof(last));
  auto other_pose = pose;
  other_pose.yaw += 0.8;
  other_pose.eye[0] += 23.0;
  const auto other_block = truth::GBufferBlock(other_pose, other_pose, false);
  std::memcpy(static_cast<std::byte*>(mapped) + 2048, other_block.data(), sizeof(other_block));
  for (const auto split : {ClearKind::DEPTH, ClearKind::PARTIAL_DEPTH, ClearKind::COLOR}) {
    ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set, false, split);
    const auto result = seal_camera();
    Check(result.scene.depth.lease && result.scene.depth.reversed, "clear test must keep the current depth");
    if (split != ClearKind::DEPTH) {
      Check(!result.camera, "partial depth and color clears do not hide mixed views on surviving depth");
      continue;
    }
    double expected[16]{};
    truth::Matrix(other_pose, true, false, false, expected);
    Check(static_cast<bool>(result.camera), "full depth clear preserves current descriptor binding");
    for (size_t i = 0; i < 16; ++i)
      Check(std::abs(result.camera.world_to_clip[i] - expected[i]) < 1.e-5 * (1. + std::abs(expected[i])),
            "discarded draws cannot supply the camera after a full in-pass depth clear");
  }
  // The 960x540 subview is offset (240,135) inside the copied 1920x1080 area.
  // A zero-initialized entry omits CmdSetViewport and keeps the original inference.
  for (const auto& viewport : {VkViewport{}, VkViewport{304.f, 171.f, 960.f, 540.f, .25f, .75f},
                              VkViewport{304.f, 711.f, 960.f, -540.f, .25f, .75f}}) {
    const auto block = truth::GBufferBlock(pose, pose, viewport.height >= 0.f);
    std::memcpy(static_cast<std::byte*>(mapped) + 3072, block.data(), sizeof(block));
    ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set, false, ClearKind::NONE, &viewport);
    const auto result = seal_camera();
    Check(result.scene.depth.lease && result.scene.depth.reversed && result.camera, "viewport belongs to current depth");
    double expected[16]{};
    truth::Matrix(pose, true, false, false, expected);
    if (viewport.width > 0.f) {
      for (size_t k = 0; k < 4; ++k) {
        const double w = expected[12 + k];
        expected[k] = .5 * expected[k] - .25 * w;
        expected[4 + k] = .5 * expected[4 + k] + .25 * w;
        expected[8 + k] = .5 * expected[8 + k] + .25 * w;
      }
    }
    for (size_t i = 0; i < 16; ++i)
      Check(std::abs(result.camera.world_to_clip[i] - expected[i]) < 1.e-5 * (1. + std::abs(expected[i])),
            "chosen draw maps to copied render area and original depth range");
  }
  select_family(1);
  ms_record(queue1, 0, camera_set);
  const auto camera_seal = seal_camera();
  Check(camera_seal.camera && camera_seal.scene.depth.buffer == std::bit_cast<uint64_t>(frozen_plane),
        "submit-time seal associates the camera with the selected immutable plane");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && probe.attempts.count == 1 && probe.attempts.winner == 1
            && probe.attempts.first.replayable_family && !probe.attempts.first.one_time && probe.seal_msaa
            && probe.camera_queries && probe.camera_submits && probe.camera_state[0],
        "a replayable submission appends a private seal job for its camera-bearing depth");
#endif
  execute(queue1);
  acquire(chain);
  const auto replayed = seal_camera();
  Check(replayed.scene.depth.lease && !replayed.camera, "replay never republishes an old camera");
  ms_record(peer, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set);
  const auto foreign = seal_camera();
  Check(!foreign.scene.depth.lease && !foreign.camera, "other queue supplies neither depth nor camera");
  DEPTH_D(UnmapMemory)(device1, ring_memory);
  ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set);
  const auto missing = seal_camera();
  Check(missing.scene.depth.lease && !missing.camera, "unmapped data cannot satisfy a camera request");
  DEPTH_D(MapMemory)(device1, ring_memory, 0, VK_WHOLE_SIZE, 0, &mapped);
  ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set);
  Check(static_cast<bool>(seal_camera().camera), "current mapping recovers without rebuilding the descriptor");
  submitted = VK_ERROR_OUT_OF_HOST_MEMORY;
  ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set);
  const auto failed = seal_camera();
  Check(!failed.scene.depth.lease && !failed.camera, "failed submission cannot contribute a camera");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && !probe.lease_samples && !probe.lease_draws,
        "an empty submission clears the previous leased image details");
#endif
  submitted = VK_SUCCESS;
  ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, camera_set);
  const auto reset = seal_camera();
  Check(reset.scene.depth.lease && !reset.camera, "failed observation does not leak into the next successful depth");
  DEPTH_D(UnmapMemory)(device1, ring_memory);
  DEPTH_D(DestroyBuffer)(device1, ring, nullptr);
  DEPTH_D(FreeMemory)(device1, ring_memory, nullptr);
  DEPTH_D(DestroyDescriptorUpdateTemplate)(device1, fill, nullptr);
  DEPTH_D(DestroyDescriptorSetLayout)(device1, set_layout, nullptr);
  ms_record(queue1, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, VK_NULL_HANDLE, true);
  const auto repeated_ms = seal();
  Check(repeated_ms.lease && valid && prior_msaa_plane != last_msaa_plane
            && prior_msaa_resolve != last_msaa_resolve && repeated_ms.buffer == std::bit_cast<uint64_t>(prior_msaa_plane),
        "a later clear does not overwrite a busier scene in the same recording");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(query(&probe.request, sizeof(probe)) && probe.attempts.count == 2 && probe.attempts.same_batch
            && probe.attempts.same_key && !probe.attempts.same_segment && probe.attempts.winner == 1
            && probe.attempts.first.draws == 144 && probe.attempts.second.total == 128
            && probe.attempts.first.one_time && !probe.attempts.second.replayable_family
            && probe.attempts.second.ordinal == 1 && probe.attempts.second.expected == 1
            && probe.first_gt && probe.msaa_attempts >= probe.msaa_resolves,
        "the trace separates recording attempts, clear runs, lease winner and submit jobs");
#endif
  release_snapshot(repeated_ms);
#if defined(NR_NEXUS_DEV_CONTROL)
  // The producer may already have recorded the next offscreen scene
  // when the preceding Present closes. Only its later submit owns it.
  for (uint32_t first_draws : {112u, 128u}) {
    const auto history = probe;
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    DEPTH_D(BeginCommandBuffer)(command, &begin);
    const VkClearValue clear{.depthStencil = {1.f, 42}};
    const VkRenderPassBeginInfo start{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = ms_pass,
        .framebuffer = ms_fb, .renderArea = full, .clearValueCount = 1, .pClearValues = &clear};
    for (uint32_t draws : {first_draws, 128u}) {
      DEPTH_D(CmdBeginRenderPass)(command, &start, VK_SUBPASS_CONTENTS_INLINE);
      for (uint32_t n = 0; n < draws; ++n) DEPTH_D(CmdDraw)(command, 3, 1, 0, 0);
      DEPTH_D(CmdEndRenderPass)(command);
    }
    DEPTH_D(EndCommandBuffer)(command);
    acquire(chain);
    Check(!seal().lease && query(&probe.request, sizeof(probe)) && !probe.attempts.count
              && probe.msaa_attempts == history.msaa_attempts + 2 && probe.paired == history.paired,
          "recording ahead cannot appear in the preceding presentation");
    present_without_frontend(chain);
    execute(queue1);
    acquire(chain);
    const auto delayed = seal();
    Check(delayed.lease && prior_msaa_plane == last_msaa_plane && prior_msaa_resolve == last_msaa_resolve
              && delayed.buffer == std::bit_cast<uint64_t>(last_msaa_plane),
          "a winning later snapshot in one recording reuses its own resolve and buffer");
    Check(delayed.lease && query(&probe.request, sizeof(probe)) && probe.attempts.count == 2
              && probe.attempts.same_batch && probe.attempts.same_key && !probe.attempts.same_segment
              && probe.attempts.first.total == first_draws && probe.attempts.second.total == 128
              && probe.attempts.first_ready && probe.attempts.second_ready && probe.attempts.winner == 2
              && probe.won_second == history.won_second + 1 && probe.replaced_first == history.replaced_first + 1
              && probe.replaced_equal == history.replaced_equal + (first_draws == 128u ? 1u : 0u),
          "the submitted pair and actual replacement survive a prior Present, including a tie");
    release_snapshot(delayed);
  }
#endif
  const auto previous_seals = extra;
  const auto leased = ms_frame(queue1, 0);
  Check(leased.lease && leased.buffer == std::bit_cast<uint64_t>(frozen_plane) && extra == previous_seals + 1
            && valid && resolves == msaa_copies && copies == direct_copies, "mutable MSAA work still uses the submit seal");
  DEPTH_D(ResetCommandBuffer)(command, 0);
  DEPTH_D(DestroyFramebuffer)(device1, ms_fb, nullptr);
  DEPTH_D(DestroyRenderPass)(device1, ms_pass, nullptr);
  DEPTH_D(DestroyImageView)(device1, color_view, nullptr);
  DEPTH_D(DestroyImage)(device1, color_image, nullptr);
  DEPTH_D(DestroyImageView)(device1, ms_view, nullptr);
  DEPTH_D(DestroyImage)(device1, msaa_source, nullptr);
  Check(valid && source_released && msaa_framebuffers.empty() && !msaa_images.empty(),
        "only bindings to the source retire before destruction, independently of the reader");
  release_snapshot(leased);
  DEPTH_D(DestroyCommandPool)(device1, pool, nullptr);
  seal(false);
#undef DEPTH_D
#undef DEPTH_I
}
}  // namespace depth_mock
