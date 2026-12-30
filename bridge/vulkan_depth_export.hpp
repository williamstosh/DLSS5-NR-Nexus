/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgiformat.h>
#include <vulkan/vulkan.h>

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>

#include "capture.hpp"
#include "vulkan_guides.hpp"

namespace renodx::addons::dlss5::bridge {

// One pipeline per swapchain. A descriptor set and the transfer buffer can
// only be changed after the owning color slot has retired on both APIs.
class VulkanDepthExport {
 public:
  struct Support {
    VkExtent3D half{}, full{};
    uint32_t storage_range = 0, local_types = 0;
  };

  struct Slot {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkBuffer scratch = VK_NULL_HANDLE;
    VkDeviceMemory allocation = VK_NULL_HANDLE;
    HANDLE handle = nullptr;
    uint64_t generation = 0;
    VulkanDepth source;
  };

  void Release(Slot* slot) const {
    if (slot->scratch) {
      Proc<PFN_vkDestroyBuffer>("vkDestroyBuffer")(device_, slot->scratch, nullptr);
    }
    if (slot->allocation) {
      Proc<PFN_vkFreeMemory>("vkFreeMemory")(device_, slot->allocation, nullptr);
    }
    if (slot->image) {
      Proc<PFN_vkDestroyImage>("vkDestroyImage")(device_, slot->image, nullptr);
    }
    if (slot->memory) {
      Proc<PFN_vkFreeMemory>("vkFreeMemory")(device_, slot->memory, nullptr);
    }
    *slot = {};
  }

  void Reset() {
    if (pipeline_) {
      Proc<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device_, pipeline_, nullptr);
    }
    if (pool_) {
      Proc<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool")(device_, pool_, nullptr);
    }
    if (layout_) {
      Proc<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout")(device_, layout_, nullptr);
    }
    if (bindings_) {
      Proc<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout")(device_, bindings_, nullptr);
    }
    pipeline_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    bindings_ = VK_NULL_HANDLE;
    sets_ = {};
  }

  // The destination is the same R16/R32 NT texture used by the GL bridge.
  // It is a transfer destination, not a storage image. Pack two R16 pixels
  // per word so the game need not enable any 16-bit shader/storage features.
  template <class Sink, class Import>
  void Record(VkDevice device, PFN_vkGetDeviceProcAddr resolve, uint32_t family, const Support& support,
              VkCommandBuffer commands, const CaptureSlot& color, VkExtent2D extent, const VulkanDepth& source,
              std::span<const uint8_t> shader, Sink* sink, const Import& import_image, Slot* slot, bool alternate = false) {
    if (!source.buffer || !source.generation || !source.extent.width || !source.extent.height) return;
    uint32_t bits;
    switch (source.format) {
      case VK_FORMAT_D16_UNORM:
      case VK_FORMAT_D16_UNORM_S8_UINT: bits = 16; break;
      case VK_FORMAT_X8_D24_UNORM_PACK32:
      case VK_FORMAT_D24_UNORM_S8_UINT: bits = 24; break;
      case VK_FORMAT_D32_SFLOAT:
      case VK_FORMAT_D32_SFLOAT_S8_UINT: bits = 32; break;
      default: return;
    }
    if (source.row_bytes % 4 || source.row_bytes / (bits == 16 ? 2u : 4u) < source.extent.width) return;
    const auto fits = [extent](VkExtent3D limit) {
      return extent.width <= limit.width && extent.height <= limit.height;
    };
    const bool copyable = bits == 32 && source.reversed
        && source.extent.width == extent.width && source.extent.height == extent.height;
    const uint64_t available = uint64_t{source.row_bytes} * source.extent.height;
    const bool conversion = available <= support.storage_range && !shader.empty();
    const bool prefer_half = conversion && fits(support.half);
    if (!prefer_half && (!(conversion || copyable) || !fits(support.full))) return;
    const auto acquire = [&](uint32_t mode) {
      if constexpr (requires { sink->Depth12(color, mode, true); }) {
        return sink->Depth12(color, mode, alternate);
      } else {
        return sink->Depth12(color, mode);
      }
    };
    const auto target = acquire(prefer_half ? 1u : 2u);
    if (!target.texture_handle || !target.generation) return;

    device_ = device;
    resolve_ = resolve;
    const auto attach = [&](const auto& output, VkFormat format) {
      if (slot->generation == output.generation && slot->handle == output.texture_handle) return true;
      Release(slot);
      if (!import_image(output.texture_handle, format, &slot->image, &slot->memory)) {
        Release(slot);
        return false;
      }
      slot->generation = output.generation;
      slot->handle = output.texture_handle;
      return true;
    };
    bool half = target.format == DXGI_FORMAT_R16_FLOAT;
    if (half) {
      if (!prefer_half) return;
      if (!attach(target, VK_FORMAT_R16_SFLOAT)) {
        // As in the GL bridge, promote this lease before recording any write
        // if the driver's external import rejects a D3D12 half-float plane.
        if (!fits(support.full)) return;
        const auto fallback = acquire(2u);
        if (!fallback.texture_handle || !fallback.generation || fallback.format != DXGI_FORMAT_R32_FLOAT
            || !attach(fallback, VK_FORMAT_R32_SFLOAT)) return;
        half = false;
      }
    } else if (target.format != DXGI_FORMAT_R32_FLOAT || !fits(support.full)
               || !attach(target, VK_FORMAT_R32_SFLOAT)) {
      return;
    }
    const bool direct = !half && copyable;
    const uint32_t columns = (half ? (extent.width + 1) / 2 : extent.width);
    const uint64_t bytes = uint64_t{columns} * extent.height * 4;
    if (!direct && (!conversion || bytes > support.storage_range)) return;
    struct Constants {
      uint32_t width, height, output_width, output_height;
      uint32_t row_words, depth_bits, reversed, half_output;
    };
    if (!direct && !pipeline_) {
      if (shader.size() % 4) return;
      std::unique_ptr<uint32_t[]> code(new (std::nothrow) uint32_t[shader.size() / 4]);
      if (!code) return;
      std::memcpy(code.get(), shader.data(), shader.size());
      const VkDescriptorSetLayoutBinding buffers[]{
          {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
      const VkDescriptorSetLayoutCreateInfo descriptors{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
          .bindingCount = 2, .pBindings = buffers};
      const VkPushConstantRange constants{.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(Constants)};
      const VkPipelineLayoutCreateInfo layout{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
          .setLayoutCount = 1, .pSetLayouts = &bindings_, .pushConstantRangeCount = 1, .pPushConstantRanges = &constants};
      const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * SLOT_COUNT};
      const VkDescriptorPoolCreateInfo pool{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
          .maxSets = SLOT_COUNT, .poolSizeCount = 1, .pPoolSizes = &size};
      const VkShaderModuleCreateInfo module{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
          .codeSize = shader.size_bytes(), .pCode = code.get()};
      VkShaderModule object = VK_NULL_HANDLE;
      if (Proc<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout")(device, &descriptors, nullptr, &bindings_) != VK_SUCCESS
          || Proc<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout")(device, &layout, nullptr, &layout_) != VK_SUCCESS
          || Proc<PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool")(device, &pool, nullptr, &pool_) != VK_SUCCESS
          || Proc<PFN_vkCreateShaderModule>("vkCreateShaderModule")(device, &module, nullptr, &object) != VK_SUCCESS) {
        Reset();
        return;
      }
      const VkComputePipelineCreateInfo compute{.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
          .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                    .module = object, .pName = "main"}, .layout = layout_};
      const auto result = Proc<PFN_vkCreateComputePipelines>("vkCreateComputePipelines")(
          device, VK_NULL_HANDLE, 1, &compute, nullptr, &pipeline_);
      Proc<PFN_vkDestroyShaderModule>("vkDestroyShaderModule")(device, object, nullptr);
      std::array<VkDescriptorSetLayout, SLOT_COUNT> layouts;
      layouts.fill(bindings_);
      const VkDescriptorSetAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
          .descriptorPool = pool_, .descriptorSetCount = SLOT_COUNT, .pSetLayouts = layouts.data()};
      if (result != VK_SUCCESS
          || Proc<PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets")(device, &allocate, sets_.data()) != VK_SUCCESS) {
        Reset();
        return;
      }
    }
    if (!direct && !slot->scratch) {
      const VkBufferCreateInfo buffer{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
          .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
      if (Proc<PFN_vkCreateBuffer>("vkCreateBuffer")(device, &buffer, nullptr, &slot->scratch) != VK_SUCCESS) return;
      VkMemoryRequirements requirements{};
      Proc<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(device, slot->scratch, &requirements);
      const auto local = requirements.memoryTypeBits & support.local_types;
      const VkMemoryAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
          .memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(local ? local : requirements.memoryTypeBits))};
      if (Proc<PFN_vkAllocateMemory>("vkAllocateMemory")(device, &allocate, nullptr, &slot->allocation) != VK_SUCCESS
          || Proc<PFN_vkBindBufferMemory>("vkBindBufferMemory")(device, slot->scratch, slot->allocation, 0) != VK_SUCCESS) {
        Release(slot);
        return;
      }
    }

    const auto barrier = Proc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    VkBufferMemoryBarrier input{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VkAccessFlags(direct ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_SHADER_READ_BIT),
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = source.buffer, .size = available};
    barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            direct ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 1, &input, 0, nullptr);
    if (!direct) {
      const auto set = sets_[color.index];
      const VkDescriptorBufferInfo from{source.buffer, 0, available}, to{slot->scratch, 0, bytes};
      const VkWriteDescriptorSet write[]{
          {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &from},
          {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &to}};
      Proc<PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets")(device, 2, write, 0, nullptr);
      Proc<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
      Proc<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets")(
          commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
      const Constants constants{source.extent.width, source.extent.height, extent.width, extent.height,
          source.row_bytes / 4, bits, source.reversed, half};
      Proc<PFN_vkCmdPushConstants>("vkCmdPushConstants")(
          commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
      Proc<PFN_vkCmdDispatch>("vkCmdDispatch")(commands, (columns + 15) / 16, (extent.height + 15) / 16, 1);
      input.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      input.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      input.buffer = slot->scratch;
      input.size = bytes;
      barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              0, 0, nullptr, 1, &input, 0, nullptr);
    }
    VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = slot->image,
        .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
    barrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &image);
    const VkBufferImageCopy region{.bufferRowLength = (direct ? source.row_bytes / 4 : (half ? columns * 2 : columns)),
        .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .imageExtent = {extent.width, extent.height, 1}};
    Proc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(commands, input.buffer, slot->image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image.dstAccessMask = 0;
    image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    image.srcQueueFamilyIndex = family;
    image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &image);
    slot->source = source;
  }

 private:
  template <class T>
  T Proc(const char* name) const {
    return reinterpret_cast<T>(resolve_(device_, name));
  }

  VkDevice device_ = VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr resolve_ = nullptr;
  VkDescriptorSetLayout bindings_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  VkPipeline pipeline_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, SLOT_COUNT> sets_{};
};

}  // namespace renodx::addons::dlss5::bridge
