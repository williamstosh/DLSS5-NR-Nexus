/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "vk_interop.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan {

// DXGI's RGB10A2 has R in the low bits. Vulkan's A2R10G10B10 has B there.
// A typed nearest blit preserves all four UNORM channels, including PQ codes.
inline PFN_vkCmdBlitImage PackedColorBlit(const Device& device, bool to_dxgi) {
  const auto formats = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
      device.instance_proc(device.instance, "vkGetPhysicalDeviceFormatProperties"));
  const auto queues = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
      device.instance_proc(device.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
  if (!formats || !queues) return nullptr;
  uint32_t count = 0;
  queues(device.physical, &count, nullptr);
  if (device.queue_family >= count) return nullptr;
  std::vector<VkQueueFamilyProperties> families(count);
  queues(device.physical, &count, families.data());
  if (!(families[device.queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) return nullptr;
  VkFormatProperties rgb{}, bgr{};
  formats(device.physical, VK_FORMAT_A2B10G10R10_UNORM_PACK32, &rgb);
  formats(device.physical, VK_FORMAT_A2R10G10B10_UNORM_PACK32, &bgr);
  if (!(rgb.optimalTilingFeatures & (to_dxgi ? VK_FORMAT_FEATURE_BLIT_DST_BIT : VK_FORMAT_FEATURE_BLIT_SRC_BIT))
      || !(bgr.optimalTilingFeatures & (to_dxgi ? VK_FORMAT_FEATURE_BLIT_SRC_BIT : VK_FORMAT_FEATURE_BLIT_DST_BIT))) {
    return nullptr;
  }
  return reinterpret_cast<PFN_vkCmdBlitImage>(device.device_proc(device.device, "vkCmdBlitImage"));
}

inline void BlitPackedColor(PFN_vkCmdBlitImage blit, VkCommandBuffer commands, VkImage source,
                            VkImage destination, VkExtent2D extent) noexcept {
  constexpr VkImageSubresourceLayers layer{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1};
  const VkOffset3D end{static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), 1};
  const VkImageBlit region{.srcSubresource = layer, .srcOffsets = {{}, end},
                           .dstSubresource = layer, .dstOffsets = {{}, end}};
  blit(commands, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
       1, &region, VK_FILTER_NEAREST);
}

// A buffer copy has no view to perform the channel exchange. Only this route
// needs an intermediate image, reused in submission order on its owning queue.
struct PackedColorImage {
  const InteropDevice* owner = nullptr;
  PFN_vkDestroyImage destroy = nullptr;
  PFN_vkCmdBlitImage blit = nullptr;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;

  PackedColorImage() = default;
  PackedColorImage(const PackedColorImage&) = delete;
  PackedColorImage& operator=(const PackedColorImage&) = delete;
  ~PackedColorImage() {
    if (image) destroy(owner->native.device, image, nullptr);
    if (memory) owner->free_memory(owner->native.device, memory, nullptr);
  }

  bool Create(const InteropDevice& interop, VkExtent2D extent, PFN_vkCmdBlitImage convert) {
    if (!convert) return false;
    owner = &interop;
    blit = convert;
    const auto& native = interop.native;
    const auto get = [&](const char* name) { return native.device_proc(native.device, name); };
    const auto create = reinterpret_cast<PFN_vkCreateImage>(get("vkCreateImage"));
    destroy = reinterpret_cast<PFN_vkDestroyImage>(get("vkDestroyImage"));
    const auto requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(get("vkGetImageMemoryRequirements"));
    const auto bind = reinterpret_cast<PFN_vkBindImageMemory>(get("vkBindImageMemory"));
    if (!create || !destroy || !requirements || !bind) return false;
    const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .extent = {extent.width, extent.height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    if (create(native.device, &info, nullptr, &image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    requirements(native.device, image, &req);
    for (uint32_t type = 0; type < interop.memory_properties.memoryTypeCount; ++type) {
      if (!(req.memoryTypeBits & (1u << type))
          || !(interop.memory_properties.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) continue;
      const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
          .allocationSize = req.size, .memoryTypeIndex = type};
      return interop.allocate_memory(native.device, &allocation, nullptr, &memory) == VK_SUCCESS
          && bind(native.device, image, memory, 0) == VK_SUCCESS;
    }
    return false;
  }

  void Transition(VkCommandBuffer commands, PFN_vkCmdPipelineBarrier barrier, bool read) const noexcept {
    constexpr VkAccessFlags source = VK_ACCESS_TRANSFER_READ_BIT, destination = VK_ACCESS_TRANSFER_WRITE_BIT;
    const VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = (read ? destination : source), .dstAccessMask = (read ? source : destination),
        .oldLayout = (read ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED),
        .newLayout = (read ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
    barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &transition);
  }
};

// Read the actual post-effects source, then return its layout to the WSI
// owner. The consuming DIRECT queue waits on this submission's shared fence.
inline void ExportPresentedColor(VkCommandBuffer commands, PFN_vkCmdPipelineBarrier barrier,
    PFN_vkCmdCopyImageToBuffer image_to_buffer, uint32_t queue_family, DXGI_FORMAT format,
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, const Source& source, SharedBuffer* input,
    const PackedColorImage& packed) {
  const VkImageSubresourceRange subresource{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
  VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
      .oldLayout = source.layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = source.color, .subresourceRange = subresource};
  VkBufferMemoryBarrier memory{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
      .dstQueueFamilyIndex = queue_family, .buffer = input->buffer, .size = input->bytes};
  barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      0, 0, nullptr, 1, &memory, 1, &image);
  const uint32_t pixel_bytes = (format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u);
  const VkBufferImageCopy region{.bufferRowLength = footprint.Footprint.RowPitch / pixel_bytes,
      .bufferImageHeight = source.extent.height, .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
      .imageExtent = {source.extent.width, source.extent.height, 1}};
  auto image_to_copy = source.color;
  if (packed.image) {
    packed.Transition(commands, barrier, false);
    BlitPackedColor(packed.blit, commands, source.color, packed.image, source.extent);
    packed.Transition(commands, barrier, true);
    image_to_copy = packed.image;
  }
  image_to_buffer(commands, image_to_copy, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, input->buffer, 1, &region);
  std::swap(image.oldLayout, image.newLayout);
  image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  image.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
  memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  memory.dstAccessMask = 0;
  std::swap(memory.srcQueueFamilyIndex, memory.dstQueueFamilyIndex);
  barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      0, 0, nullptr, 1, &memory, 1, &image);
}

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
