/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "native_dlaa_vulkan.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "../sr/policy.hpp"
#include "../temporal_backend_api.hpp"

namespace renodx::addons::dlss5::native_dlaa {
enum class FrameJitterVk : uint8_t { UNAVAILABLE,
                                     RESOLVED_ZERO,
                                     MEASURED,
                                     EXPERIMENTAL_ZERO };

struct PresentShadersVk {
  std::span<const uint32_t> prepare, vertex, pixel;
};

struct PresentInputVk {
  FrameVk frame;
  // Optional actual writable target; a reusable current-color snapshot may be
  // the read source. Both views cover the same source pixel grid and lease.
  ImageVk target;
  ImageVk confidence;
  uint32_t width = 0, height = 0;
  uint64_t guides_generation = 0, guides_sequence = 0;
  VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  FrameJitterVk jitter = FrameJitterVk::UNAVAILABLE;
  bool motion_ready = false, depth_ready = false;
  // The coordinator supplies actual enabled device features/queue family flags.
  bool storage_image_write_without_format = false;
  VkQueueFlags queue_flags = 0;
  bool estimated_motion_has_jitter = false;
  float code_black = 0.f, code_range = 1.f;
  sr::Settings settings;
};

struct PresentRecordVk {
  StatusVk status;
  bool needs_resolution = false;
  bool recorded_rgb = false;
  bool experimental_zero_jitter = false;
};

namespace internal {

struct PresentConstantsVk {
  uint32_t width = 0, height = 0, x = 0, y = 0;
  uint32_t source_width = 0, source_height = 0, guide_width = 0, guide_height = 0;
  uint32_t flags = 0;
  float code_black = 0.f, code_range = 1.f;
  uint32_t reserved = 0;
};
static_assert(sizeof(PresentConstantsVk) == 48);

template <typename T>
T VkFunction(RuntimeVk* runtime, const char* name) {
  return reinterpret_cast<T>(runtime->device.device_proc(runtime->device.device, name));
}

struct PresentImageVk {
  RuntimeVk* runtime = nullptr;
  ImageVk image;
  VkDeviceMemory memory = VK_NULL_HANDLE;

  ~PresentImageVk() {
    if (runtime == nullptr) return;
    const auto device = runtime->device.device;
    if (image.view != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyImageView>(runtime, "vkDestroyImageView")(device, image.view, nullptr);
    }
    if (image.image != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyImage>(runtime, "vkDestroyImage")(device, image.image, nullptr);
    }
    if (memory != VK_NULL_HANDLE) {
      VkFunction<PFN_vkFreeMemory>(runtime, "vkFreeMemory")(device, memory, nullptr);
    }
  }

  VkResult Initialize(RuntimeVk* owner, VkFormat format, VkExtent2D extent) {
    runtime = owner;
    image = {.device = owner->device.device, .format = format, .extent = extent, .layout = VK_IMAGE_LAYOUT_UNDEFINED, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT};
    const auto device = owner->device.device;
    VkFormatProperties properties{};
    reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(owner->device.instance_proc(owner->device.instance, "vkGetPhysicalDeviceFormatProperties"))(
        owner->device.physical, format, &properties);
    if ((properties.optimalTilingFeatures & (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
        != (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {extent.width, extent.height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = image.usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    auto result = VkFunction<PFN_vkCreateImage>(owner, "vkCreateImage")(device, &info, nullptr, &image.image);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements required{};
    VkFunction<PFN_vkGetImageMemoryRequirements>(owner, "vkGetImageMemoryRequirements")(device, image.image, &required);
    VkPhysicalDeviceMemoryProperties available{};
    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(owner->device.instance_proc(owner->device.instance, "vkGetPhysicalDeviceMemoryProperties"))(
        owner->device.physical, &available);
    uint32_t selected = UINT32_MAX;
    for (uint32_t index = 0; index < available.memoryTypeCount; ++index) {
      if ((required.memoryTypeBits & (1u << index)) != 0
          && (available.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
        selected = index;
        break;
      }
    }
    if (selected == UINT32_MAX) return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkMemoryAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                        .allocationSize = required.size,
                                        .memoryTypeIndex = selected};
    result = VkFunction<PFN_vkAllocateMemory>(owner, "vkAllocateMemory")(device, &allocate, nullptr, &memory);
    if (result == VK_SUCCESS) {
      result = VkFunction<PFN_vkBindImageMemory>(owner, "vkBindImageMemory")(device, image.image, memory, 0);
    }
    if (result != VK_SUCCESS) return result;
    const VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image.image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = image.range};
    return VkFunction<PFN_vkCreateImageView>(owner, "vkCreateImageView")(device, &view, nullptr, &image.view);
  }
};

struct PresentSlotVk {
  RuntimeVk* runtime;
  PresentImageVk color, motion, depth, output;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, 2> sets{};
  VkBuffer constants = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* mapped = nullptr;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  VkImageView target = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  std::shared_ptr<void> source_lifetime, completion_lifetime;

  explicit PresentSlotVk(RuntimeVk* owner) : runtime(owner) {}
  ~PresentSlotVk() {
    const auto device = runtime->device.device;
    if (framebuffer != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyFramebuffer>(runtime, "vkDestroyFramebuffer")(device, framebuffer, nullptr);
    }
    if (pool != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyDescriptorPool>(runtime, "vkDestroyDescriptorPool")(device, pool, nullptr);
    }
    if (mapped != nullptr) {
      VkFunction<PFN_vkUnmapMemory>(runtime, "vkUnmapMemory")(device, memory);
    }
    if (constants != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyBuffer>(runtime, "vkDestroyBuffer")(device, constants, nullptr);
    }
    if (memory != VK_NULL_HANDLE) {
      VkFunction<PFN_vkFreeMemory>(runtime, "vkFreeMemory")(device, memory, nullptr);
    }
  }

  VkResult Initialize(VkExtent2D active, bool prepare_color, bool expand_guides, VkDescriptorSetLayout layout) {
    const VkExtent2D dummy{1, 1};
    auto result = output.Initialize(runtime, VK_FORMAT_R16G16B16A16_SFLOAT, active);
    if (result == VK_SUCCESS) {
      result = color.Initialize(runtime, VK_FORMAT_R16G16B16A16_SFLOAT, (prepare_color ? active : dummy));
    }
    if (result == VK_SUCCESS) {
      result = motion.Initialize(runtime, VK_FORMAT_R16G16_SFLOAT, (expand_guides ? active : dummy));
    }
    if (result == VK_SUCCESS) {
      result = depth.Initialize(runtime, VK_FORMAT_R16_SFLOAT, (expand_guides ? active : dummy));
    }
    if (result != VK_SUCCESS) return result;
    const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sizeof(PresentConstantsVk), .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    const auto device = runtime->device.device;
    result = VkFunction<PFN_vkCreateBuffer>(runtime, "vkCreateBuffer")(device, &info, nullptr, &constants);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements need{};
    VkFunction<PFN_vkGetBufferMemoryRequirements>(runtime, "vkGetBufferMemoryRequirements")(device, constants, &need);
    VkPhysicalDeviceMemoryProperties props{};
    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(runtime->device.instance_proc(runtime->device.instance, "vkGetPhysicalDeviceMemoryProperties"))(
        runtime->device.physical, &props);
    uint32_t selected = UINT32_MAX;
    for (uint32_t index = 0; index < props.memoryTypeCount; ++index) {
      if ((need.memoryTypeBits & (1u << index)) != 0
          && (props.memoryTypes[index].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                 == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        selected = index;
        break;
      }
    }
    if (selected == UINT32_MAX) return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                          .allocationSize = need.size,
                                          .memoryTypeIndex = selected};
    result = VkFunction<PFN_vkAllocateMemory>(runtime, "vkAllocateMemory")(device, &allocation, nullptr, &memory);
    if (result == VK_SUCCESS) {
      result = VkFunction<PFN_vkBindBufferMemory>(runtime, "vkBindBufferMemory")(device, constants, memory, 0);
    }
    if (result == VK_SUCCESS) {
      result = VkFunction<PFN_vkMapMemory>(runtime, "vkMapMemory")(device, memory, 0, sizeof(PresentConstantsVk), 0, &mapped);
    }
    if (result != VK_SUCCESS) return result;
    const std::array<VkDescriptorPoolSize, 3> sizes{{{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 6}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}}};
    const VkDescriptorPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                               .maxSets = 2,
                                               .poolSizeCount = static_cast<uint32_t>(sizes.size()),
                                               .pPoolSizes = sizes.data()};
    result = VkFunction<PFN_vkCreateDescriptorPool>(runtime, "vkCreateDescriptorPool")(device, &pool_info, nullptr, &pool);
    if (result != VK_SUCCESS) return result;
    const std::array<VkDescriptorSetLayout, 2> layouts{layout, layout};
    const VkDescriptorSetAllocateInfo allocate_sets{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                                    .descriptorPool = pool,
                                                    .descriptorSetCount = 2,
                                                    .pSetLayouts = layouts.data()};
    return VkFunction<PFN_vkAllocateDescriptorSets>(runtime, "vkAllocateDescriptorSets")(device, &allocate_sets, sets.data());
  }
};

struct PresentPipelineVk {
  RuntimeVk* runtime;
  VkDescriptorSetLayout descriptors = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkRenderPass render_pass = VK_NULL_HANDLE;
  VkPipeline prepare = VK_NULL_HANDLE, resolve = VK_NULL_HANDLE;
  explicit PresentPipelineVk(RuntimeVk* owner) : runtime(owner) {}
  ~PresentPipelineVk() {
    const auto device = runtime->device.device;
    if (prepare != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyPipeline>(runtime, "vkDestroyPipeline")(device, prepare, nullptr);
    }
    if (resolve != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyPipeline>(runtime, "vkDestroyPipeline")(device, resolve, nullptr);
    }
    if (render_pass != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyRenderPass>(runtime, "vkDestroyRenderPass")(device, render_pass, nullptr);
    }
    if (layout != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyPipelineLayout>(runtime, "vkDestroyPipelineLayout")(device, layout, nullptr);
    }
    if (descriptors != VK_NULL_HANDLE) {
      VkFunction<PFN_vkDestroyDescriptorSetLayout>(runtime, "vkDestroyDescriptorSetLayout")(device, descriptors, nullptr);
    }
  }

  VkResult Initialize(VkFormat target_format, const PresentShadersVk& shaders) {
    const auto device = runtime->device.device;
    std::array<VkDescriptorSetLayoutBinding, 7> bindings{};
    for (uint32_t index = 0; index < bindings.size(); ++index) {
      bindings[index] = {.binding = index,
                         .descriptorType = (index < 3 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : (index < 6 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)),
                         .descriptorCount = 1,
                         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT};
    }
    const VkDescriptorSetLayoutCreateInfo descriptors_info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                           .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                           .pBindings = bindings.data()};
    auto result = VkFunction<PFN_vkCreateDescriptorSetLayout>(runtime, "vkCreateDescriptorSetLayout")(device, &descriptors_info, nullptr, &descriptors);
    if (result != VK_SUCCESS) return result;
    const VkPipelineLayoutCreateInfo layout_info{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                 .setLayoutCount = 1,
                                                 .pSetLayouts = &descriptors};
    result = VkFunction<PFN_vkCreatePipelineLayout>(runtime, "vkCreatePipelineLayout")(device, &layout_info, nullptr, &layout);
    if (result != VK_SUCCESS) return result;
    const VkAttachmentDescription attachment{.format = target_format, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass{.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                                       .colorAttachmentCount = 1,
                                       .pColorAttachments = &color};
    const VkRenderPassCreateInfo pass{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                      .attachmentCount = 1,
                                      .pAttachments = &attachment,
                                      .subpassCount = 1,
                                      .pSubpasses = &subpass};
    result = VkFunction<PFN_vkCreateRenderPass>(runtime, "vkCreateRenderPass")(device, &pass, nullptr, &render_pass);
    if (result != VK_SUCCESS) return result;
    std::array<VkShaderModule, 3> modules{};
    const std::array<std::span<const uint32_t>, 3> bytes{shaders.prepare, shaders.vertex, shaders.pixel};
    for (size_t index = 0; index < modules.size(); ++index) {
      if (bytes[index].empty() || bytes[index][0] != 0x07230203u) {
        result = VK_ERROR_INVALID_SHADER_NV;
        break;
      }
      const VkShaderModuleCreateInfo shader{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                            .codeSize = bytes[index].size_bytes(),
                                            .pCode = bytes[index].data()};
      result = VkFunction<PFN_vkCreateShaderModule>(runtime, "vkCreateShaderModule")(device, &shader, nullptr, &modules[index]);
      if (result != VK_SUCCESS) break;
    }
    if (result == VK_SUCCESS) {
      const VkComputePipelineCreateInfo compute{.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                                .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = modules[0], .pName = "main"},
                                                .layout = layout};
      result = VkFunction<PFN_vkCreateComputePipelines>(runtime, "vkCreateComputePipelines")(device, VK_NULL_HANDLE, 1, &compute, nullptr, &prepare);
    }
    if (result == VK_SUCCESS) {
      const std::array<VkPipelineShaderStageCreateInfo, 2> stages{{{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = modules[1], .pName = "main"},
                                                                   {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = modules[2], .pName = "main"}}};
      const VkPipelineVertexInputStateCreateInfo vertices{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
      const VkPipelineInputAssemblyStateCreateInfo assembly{.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
      const VkPipelineViewportStateCreateInfo viewport{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
      const VkPipelineRasterizationStateCreateInfo raster{.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                          .polygonMode = VK_POLYGON_MODE_FILL,
                                                          .cullMode = VK_CULL_MODE_NONE,
                                                          .frontFace = VK_FRONT_FACE_CLOCKWISE,
                                                          .lineWidth = 1.f};
      const VkPipelineMultisampleStateCreateInfo samples{.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                         .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
      const VkPipelineColorBlendAttachmentState channels{.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
      const VkPipelineColorBlendStateCreateInfo blend{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &channels};
      const std::array<VkDynamicState, 2> dynamics{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
      const VkPipelineDynamicStateCreateInfo dynamic{.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                     .dynamicStateCount = static_cast<uint32_t>(dynamics.size()),
                                                     .pDynamicStates = dynamics.data()};
      const VkGraphicsPipelineCreateInfo graphics{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                                  .stageCount = static_cast<uint32_t>(stages.size()),
                                                  .pStages = stages.data(),
                                                  .pVertexInputState = &vertices,
                                                  .pInputAssemblyState = &assembly,
                                                  .pViewportState = &viewport,
                                                  .pRasterizationState = &raster,
                                                  .pMultisampleState = &samples,
                                                  .pColorBlendState = &blend,
                                                  .pDynamicState = &dynamic,
                                                  .layout = layout,
                                                  .renderPass = render_pass};
      result = VkFunction<PFN_vkCreateGraphicsPipelines>(runtime, "vkCreateGraphicsPipelines")(device, VK_NULL_HANDLE, 1, &graphics, nullptr, &resolve);
    }
    for (const auto module : modules) {
      if (module != VK_NULL_HANDLE) {
        VkFunction<PFN_vkDestroyShaderModule>(runtime, "vkDestroyShaderModule")(device, module, nullptr);
      }
    }
    return result;
  }
};

inline void PresentTransitionVk(RuntimeVk* runtime, VkCommandBuffer commands, const ImageVk& image, VkImageLayout before, VkImageLayout after) {
  const VkImageMemoryBarrier barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .srcAccessMask = (before == VK_IMAGE_LAYOUT_UNDEFINED ? 0u : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT),
                                     .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                     .oldLayout = before,
                                     .newLayout = after,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image.image,
                                     .subresourceRange = image.range};
  VkFunction<PFN_vkCmdPipelineBarrier>(runtime, "vkCmdPipelineBarrier")(commands,
                                                                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

}  // namespace internal

// One actual color writer owns this adapter. It records no submission,
// semaphore wait, presentation, CPU wait or native graphics state restoration.
class PresentVk {
 public:
  PresentVk() = default;
  PresentVk(const PresentVk&) = delete;
  PresentVk& operator=(const PresentVk&) = delete;

  StatusVk Setup(RuntimeVk* runtime, const PresentInputVk& input, const PresentShadersVk& shaders) {
    const auto& frame = input.frame;
    const auto& target = Target(input);
    if (runtime == nullptr || pending_ != 0 || frame.device != runtime->device.device
        || frame.queue != runtime->device.queue || frame.lifetime == nullptr || input.width == 0 || input.height == 0
        || input.width > frame.color.extent.width || input.height > frame.color.extent.height
        || frame.color_x > frame.color.extent.width - input.width || frame.color_y > frame.color.extent.height - input.height
        || frame.motion.extent.width == 0 || frame.motion.extent.height == 0
        || frame.motion.extent.width != frame.depth.extent.width || frame.motion.extent.height != frame.depth.extent.height
        || !input.storage_image_write_without_format || (input.queue_flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "vulkan_dlaa_writer_or_extent_unavailable"};
    }
    const bool sdr = input.color_space == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
                     || input.color_space == VK_COLOR_SPACE_BT709_NONLINEAR_EXT;
    const bool linear = input.color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT
                        || input.color_space == VK_COLOR_SPACE_BT709_LINEAR_EXT
                        || input.color_space == VK_COLOR_SPACE_BT2020_LINEAR_EXT;
    const bool pq = input.color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT;
    if ((!sdr && !linear && !pq) || (pq && IsSrgb(frame.color.format)) || !ColorFormat(frame.color.format)
        || !Readable(runtime, frame.color, true) || !Writable(runtime, target)
        || target.extent.width != frame.color.extent.width || target.extent.height != frame.color.extent.height
        || (target.image == frame.color.image && target.layout != frame.color.layout)
        || frame.motion_x != 0 || frame.motion_y != 0 || frame.depth_x != 0 || frame.depth_y != 0
        || !std::isfinite(input.code_black) || input.code_black < 0.f
        || !std::isfinite(input.code_range) || input.code_range <= 0.f
        || input.code_black + input.code_range > 1.f
        || (input.jitter != FrameJitterVk::MEASURED && input.jitter != FrameJitterVk::RESOLVED_ZERO
            && input.jitter != FrameJitterVk::EXPERIMENTAL_ZERO)
        || (input.estimated_motion_has_jitter && input.jitter != FrameJitterVk::MEASURED)) {
      return {.result = ResultVk::UNSUPPORTED, .reason = "vulkan_dlaa_color_grid_or_sampling_unsupported"};
    }
    const Shape shape{.width = input.width, .height = input.height, .x = frame.color_x, .y = frame.color_y, .source_width = frame.color.extent.width, .source_height = frame.color.extent.height, .guide_width = frame.motion.extent.width, .guide_height = frame.motion.extent.height, .format = frame.color.format, .target_format = target.format, .black = input.code_black, .range = input.code_range, .space = input.color_space, .jitter = input.jitter, .mv_jitter = input.estimated_motion_has_jitter, .sdr = sdr, .pq = pq, .prepare_color = pq || IsSrgb(frame.color.format) || input.code_black != 0.f || input.code_range != 1.f, .expand_guides = frame.motion.extent.width != frame.color.extent.width || frame.motion.extent.height != frame.color.extent.height || frame.color_x != 0 || frame.color_y != 0};
    if (runtime_ == runtime && pipeline_ != nullptr && context_ != nullptr && shape_ == shape && settings_ == input.settings) {
      return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
    }
    const auto destroyed = Destroy();
    if (destroyed.result != ResultVk::READY) return destroyed;
    runtime_ = runtime;
    shape_ = shape;
    settings_ = input.settings;
    auto status = ContextVk::CreateConfigured(runtime, {
        .width = shape.width, .height = shape.height, .hdr = !sdr, .depth_inverted = true,
        .motion_low_resolution = true, .motion_includes_jitter = shape.mv_jitter, .auto_exposure = !sdr},
        &context_, [&](NVSDK_NGX_Parameter* parameters) {
          sr::ApplySettings(parameters, sr::ResolveSettings(settings_, sr::GameMode::NATIVE_AA));
        });
    if (status.result != ResultVk::READY) return status;
    pipeline_ = std::make_unique<internal::PresentPipelineVk>(runtime);
    const auto result = pipeline_->Initialize(shape.target_format, shaders);
    if (result != VK_SUCCESS) {
      pipeline_.reset();
      const auto released = ContextVk::Destroy(&context_);
      if (released.result != ResultVk::READY) return released;
      return {.native = result, .reason = "vulkan_dlaa_pipeline_creation_failed"};
    }
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  PresentRecordVk PrepareFeature(VkCommandBuffer commands, uint64_t recording, std::shared_ptr<void> lifetime) {
    if (context_ == nullptr || pending_ != 0) return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_not_prepared"}};
    auto result = context_->Prepare(commands, recording, std::move(lifetime));
    if (context_->pending == recording) {
      pending_ = recording;
      return {.status = result, .needs_resolution = true};
    }
    return {.status = result};
  }

  PresentRecordVk Record(RuntimeVk* runtime, const PresentInputVk& input, const PresentShadersVk& shaders) {
    const auto& source = input.frame;
    const auto& target = Target(input);
    if (pending_ != 0) return {.status = {.result = ResultVk::BUSY, .reason = "unresolved_vulkan_color_recording"}};
    if (runtime == nullptr) return {.status = {.result = ResultVk::INVALID_INPUT, .reason = "no_vulkan_dlaa_runtime"}};
    if (!input.motion_ready || !input.depth_ready) return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_guides_warming"}};
    if (input.guides_generation != source.generation
        || input.guides_sequence != source.sequence || source.commands == VK_NULL_HANDLE
        || source.recording == 0 || source.generation == 0 || source.sequence == 0
        || source.motion_source == MotionSourceVk::NONE
        || !Readable(runtime, source.motion) || !Readable(runtime, source.depth)
        || (input.confidence.image != VK_NULL_HANDLE && (!Readable(runtime, input.confidence) || input.confidence.extent.width != source.motion.extent.width || input.confidence.extent.height != source.motion.extent.height))
        || (input.jitter == FrameJitterVk::MEASURED && (!std::isfinite(source.jitter_x) || !std::isfinite(source.jitter_y)))) {
      return {.status = {.result = ResultVk::INVALID_INPUT, .reason = "vulkan_dlaa_no_current_guides"}};
    }
    auto status = Setup(runtime, input, shaders);
    if (status.result != ResultVk::READY) return {.status = status};
    if (context_->generation == source.generation && context_->sequence == source.sequence) {
      return {.status = {.result = ResultVk::REPEATED, .sdk = NVSDK_NGX_Result_Success, .reason = "same_source_frame"}};
    }
    status = Collect();
    if (status.result != ResultVk::READY) return {.status = status};
    std::shared_ptr<internal::PresentSlotVk> slot;
    for (const auto& candidate : slots_) {
      if (candidate->fence == VK_NULL_HANDLE && candidate != pending_slot_) {
        slot = candidate;
        break;
      }
    }
    if (slot == nullptr) {
      // Allocate images lazily, up to the same number of concurrent guide
      // leases as the estimator and command recorder.
      if (slots_.size() == temporal_backend::RING_SIZE) return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_gpu_slots_busy"}};
      slot = std::make_shared<internal::PresentSlotVk>(runtime);
      const auto result = slot->Initialize({shape_.width, shape_.height}, shape_.prepare_color, shape_.expand_guides, pipeline_->descriptors);
      if (result != VK_SUCCESS) return {.status = {.native = result, .reason = "vulkan_dlaa_temporaries_failed"}};
      slots_.push_back(slot);
    }
    if (slot->target != target.view) {
      if (slot->framebuffer != VK_NULL_HANDLE) {
        internal::VkFunction<PFN_vkDestroyFramebuffer>(runtime, "vkDestroyFramebuffer")(source.device, slot->framebuffer, nullptr);
        slot->framebuffer = VK_NULL_HANDLE;
      }
      const VkFramebufferCreateInfo framebuffer{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                                .renderPass = pipeline_->render_pass,
                                                .attachmentCount = 1,
                                                .pAttachments = &target.view,
                                                .width = shape_.source_width,
                                                .height = shape_.source_height,
                                                .layers = 1};
      const auto result = internal::VkFunction<PFN_vkCreateFramebuffer>(runtime, "vkCreateFramebuffer")(source.device, &framebuffer, nullptr, &slot->framebuffer);
      if (result != VK_SUCCESS) return {.status = {.native = result, .reason = "vulkan_dlaa_target_framebuffer_failed"}};
      slot->target = target.view;
    }
    const bool amd_current = source.motion_source == MotionSourceVk::AMD && input.confidence.image != VK_NULL_HANDLE;
    const internal::PresentConstantsVk constants{shape_.width, shape_.height, shape_.x, shape_.y,
                                                 shape_.source_width, shape_.source_height, shape_.guide_width, shape_.guide_height,
                                                 (shape_.prepare_color ? 1u : 0u) | (shape_.expand_guides ? 2u : 0u) | (shape_.pq ? 4u : 0u)
                                                     | (IsSrgb(shape_.format) ? 8u : 0u) | (IsSrgb(shape_.target_format) ? 16u : 0u) | (amd_current ? 32u : 0u) | (shape_.sdr ? 64u : 0u),
                                                 input.code_black, input.code_range, 0};
    std::memcpy(slot->mapped, &constants, sizeof(constants));
    pending_ = source.recording;
    pending_slot_ = slot;
    slot->source_lifetime = source.lifetime;
    saved_layouts_ = {slot->color.image.layout, slot->motion.image.layout, slot->depth.image.layout, slot->output.image.layout};
    const auto commands = source.commands;
    std::array<internal::PresentImageVk*, 4> images{&slot->color, &slot->motion, &slot->depth, &slot->output};
    for (auto* image : images) {
      internal::PresentTransitionVk(runtime, commands, image->image, image->image.layout, VK_IMAGE_LAYOUT_GENERAL);
      image->image.layout = VK_IMAGE_LAYOUT_GENERAL;
    }
    internal::PresentTransitionVk(runtime, commands, source.color, source.color.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto sampled_source = source.color;
    sampled_source.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    WriteDescriptors(slot.get(), 0, {sampled_source, source.motion, source.depth});
    if (shape_.prepare_color || shape_.expand_guides) {
      internal::VkFunction<PFN_vkCmdBindPipeline>(runtime, "vkCmdBindPipeline")(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_->prepare);
      internal::VkFunction<PFN_vkCmdBindDescriptorSets>(runtime, "vkCmdBindDescriptorSets")(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_->layout, 0, 1, &slot->sets[0], 0, nullptr);
      internal::VkFunction<PFN_vkCmdDispatch>(runtime, "vkCmdDispatch")(commands, (shape_.width + 7) / 8, (shape_.height + 7) / 8, 1);
    }
    for (size_t index = 0; index < 3; ++index) {
      internal::PresentTransitionVk(runtime, commands, images[index]->image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      images[index]->image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    auto frame = source;
    frame.color = (shape_.prepare_color ? slot->color.image : sampled_source);
    frame.motion = (shape_.expand_guides ? slot->motion.image : source.motion);
    frame.depth = (shape_.expand_guides ? slot->depth.image : source.depth);
    frame.output = slot->output.image;
    frame.color_x = (shape_.prepare_color ? 0u : shape_.x);
    frame.color_y = (shape_.prepare_color ? 0u : shape_.y);
    frame.motion_x = frame.depth_x = (shape_.expand_guides ? 0u : shape_.x);
    frame.motion_y = frame.depth_y = (shape_.expand_guides ? 0u : shape_.y);
    frame.output_x = frame.output_y = 0;
    frame.motion_scale_x = static_cast<float>(shape_.source_width);
    frame.motion_scale_y = static_cast<float>(shape_.source_height);
    frame.jitter_x = (input.jitter == FrameJitterVk::MEASURED ? source.jitter_x : 0.f);
    frame.jitter_y = (input.jitter == FrameJitterVk::MEASURED ? source.jitter_y : 0.f);
    frame.lifetime = slot;
    frame.reset = source.reset || source.motion_source != provider_;
    status = context_->Record(frame);
    if (status.result != ResultVk::READY) {
      internal::PresentTransitionVk(runtime, commands, source.color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, source.color.layout);
      return {.status = status, .needs_resolution = true};
    }
    internal::PresentTransitionVk(runtime, commands, slot->output.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    slot->output.image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const auto confidence = (amd_current ? input.confidence : source.depth);
    WriteDescriptors(slot.get(), 1, {slot->output.image, confidence, source.depth});
    if (target.image != source.color.image) {
      internal::PresentTransitionVk(runtime, commands, source.color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, source.color.layout);
    }
    const auto target_before = (target.image == source.color.image ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : target.layout);
    internal::PresentTransitionVk(runtime, commands, target, target_before, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const VkRenderPassBeginInfo begin{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                      .renderPass = pipeline_->render_pass,
                                      .framebuffer = slot->framebuffer,
                                      .renderArea = {{0, 0}, {shape_.source_width, shape_.source_height}}};
    internal::VkFunction<PFN_vkCmdBeginRenderPass>(runtime, "vkCmdBeginRenderPass")(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.f, 0.f, static_cast<float>(shape_.source_width), static_cast<float>(shape_.source_height), 0.f, 1.f};
    const VkRect2D scissor{{static_cast<int32_t>(shape_.x), static_cast<int32_t>(shape_.y)}, {shape_.width, shape_.height}};
    internal::VkFunction<PFN_vkCmdSetViewport>(runtime, "vkCmdSetViewport")(commands, 0, 1, &viewport);
    internal::VkFunction<PFN_vkCmdSetScissor>(runtime, "vkCmdSetScissor")(commands, 0, 1, &scissor);
    internal::VkFunction<PFN_vkCmdBindPipeline>(runtime, "vkCmdBindPipeline")(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_->resolve);
    internal::VkFunction<PFN_vkCmdBindDescriptorSets>(runtime, "vkCmdBindDescriptorSets")(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_->layout, 0, 1, &slot->sets[1], 0, nullptr);
    internal::VkFunction<PFN_vkCmdDraw>(runtime, "vkCmdDraw")(commands, 3, 1, 0, 0);
    internal::VkFunction<PFN_vkCmdEndRenderPass>(runtime, "vkCmdEndRenderPass")(commands);
    internal::PresentTransitionVk(runtime, commands, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, target.layout);
    pending_provider_ = source.motion_source;
    return {.status = status, .needs_resolution = true, .recorded_rgb = true, .experimental_zero_jitter = input.jitter == FrameJitterVk::EXPERIMENTAL_ZERO};
  }

  bool Commit(uint64_t recording, VkDevice device, VkFence fence, std::shared_ptr<void> lifetime) {
    if (recording == 0 || pending_ != recording || runtime_ == nullptr || device != runtime_->device.device
        || fence == VK_NULL_HANDLE || lifetime == nullptr) return false;
    if (context_->pending != 0 && !context_->Commit(recording, device, fence, lifetime)) return false;
    if (pending_slot_ != nullptr) {
      pending_slot_->fence = fence;
      pending_slot_->completion_lifetime = std::move(lifetime);
    }
    provider_ = pending_provider_;
    pending_provider_ = MotionSourceVk::NONE;
    pending_ = 0;
    pending_slot_.reset();
    return true;
  }

  StatusVk Discard(uint64_t recording) {
    if (pending_ == 0 || recording != pending_) return {.result = ResultVk::INVALID_INPUT, .reason = "no_pending_vulkan_color_recording"};
    if (context_->pending != 0) {
      const auto result = context_->Discard(recording);
      if (result.result != ResultVk::READY) return result;
    }
    if (pending_slot_ != nullptr) {
      const std::array<internal::PresentImageVk*, 4> images{&pending_slot_->color, &pending_slot_->motion, &pending_slot_->depth, &pending_slot_->output};
      for (size_t index = 0; index < images.size(); ++index) {
        images[index]->image.layout = saved_layouts_[index];
      }
      pending_slot_->source_lifetime.reset();
    }
    pending_ = 0;
    pending_slot_.reset();
    pending_provider_ = MotionSourceVk::NONE;
    context_->Reset();
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  StatusVk Collect() {
    if (context_ != nullptr) {
      const auto result = context_->Collect();
      if (result.result != ResultVk::READY) return result;
    }
    for (const auto& slot : slots_) {
      if (slot->fence == VK_NULL_HANDLE) continue;
      const auto result = runtime_->fence_status(runtime_->device.device, slot->fence);
      if (result == VK_SUCCESS) {
        slot->fence = VK_NULL_HANDLE;
        slot->completion_lifetime.reset();
        slot->source_lifetime.reset();
      } else if (result != VK_NOT_READY) {
        return {.native = result, .reason = "vulkan_color_completion_query_failed"};
      }
    }
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  void Reset() noexcept {
    if (context_ != nullptr) {
      context_->Reset();
    }
  }

  StatusVk Destroy() {
    auto result = Collect();
    if (result.result != ResultVk::READY) return result;
    if (pending_ != 0 || std::any_of(slots_.begin(), slots_.end(), [](const auto& slot) { return slot->fence != VK_NULL_HANDLE; })) {
      return {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_color_gpu_still_owned"};
    }
    slots_.clear();
    pipeline_.reset();
    result = ContextVk::Destroy(&context_);
    if (result.result == ResultVk::READY) {
      runtime_ = nullptr;
    }
    return result;
  }

 private:
  struct Shape {
    uint32_t width, height, x, y, source_width, source_height, guide_width, guide_height;
    VkFormat format, target_format;
    float black, range;
    VkColorSpaceKHR space;
    FrameJitterVk jitter;
    bool mv_jitter, sdr, pq, prepare_color, expand_guides;
    bool operator==(const Shape&) const = default;
  };
  RuntimeVk* runtime_ = nullptr;
  ContextVk* context_ = nullptr;
  Shape shape_{};
  sr::Settings settings_;
  std::unique_ptr<internal::PresentPipelineVk> pipeline_;
  std::vector<std::shared_ptr<internal::PresentSlotVk>> slots_;
  std::shared_ptr<internal::PresentSlotVk> pending_slot_;
  uint64_t pending_ = 0;
  std::array<VkImageLayout, 4> saved_layouts_{};
  MotionSourceVk provider_ = MotionSourceVk::NONE, pending_provider_ = MotionSourceVk::NONE;

  static const ImageVk& Target(const PresentInputVk& input) {
    return (input.target.image != VK_NULL_HANDLE ? input.target : input.frame.color);
  }
  static bool Writable(RuntimeVk* runtime, const ImageVk& target) {
    return runtime != nullptr && target.device == runtime->device.device
           && target.image != VK_NULL_HANDLE && target.view != VK_NULL_HANDLE && ColorFormat(target.format)
           && target.samples == VK_SAMPLE_COUNT_1_BIT && target.range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT
           && target.range.levelCount == 1 && target.range.layerCount == 1 && target.range.baseMipLevel == 0
           && target.range.baseArrayLayer == 0 && (target.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0
           && target.layout != VK_IMAGE_LAYOUT_UNDEFINED && target.layout != VK_IMAGE_LAYOUT_PREINITIALIZED;
  }

  static bool IsSrgb(VkFormat format) {
    return format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB;
  }
  static bool ColorFormat(VkFormat format) {
    switch (format) {
      case VK_FORMAT_R8G8B8A8_UNORM:
      case VK_FORMAT_R8G8B8A8_SRGB:
      case VK_FORMAT_B8G8R8A8_UNORM:
      case VK_FORMAT_B8G8R8A8_SRGB:
      case VK_FORMAT_R16G16B16A16_SFLOAT:
      case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return true;
      default:                                 return false;
    }
  }
  static bool Readable(RuntimeVk* runtime, const ImageVk& image, bool color_transition = false) {
    return runtime != nullptr && image.device == runtime->device.device && image.image != VK_NULL_HANDLE && image.view != VK_NULL_HANDLE
           && image.samples == VK_SAMPLE_COUNT_1_BIT && image.range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT
           && image.range.levelCount == 1 && image.range.layerCount == 1 && image.range.baseMipLevel == 0
           && image.range.baseArrayLayer == 0 && image.extent.width != 0 && image.extent.height != 0
           && (image.usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0
           && (image.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || image.layout == VK_IMAGE_LAYOUT_GENERAL
               || (color_transition && image.layout != VK_IMAGE_LAYOUT_UNDEFINED && image.layout != VK_IMAGE_LAYOUT_PREINITIALIZED
                   && (image.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0));
  }
  void WriteDescriptors(internal::PresentSlotVk* slot, uint32_t set_index, const std::array<ImageVk, 3>& sources) {
    std::array<VkDescriptorImageInfo, 6> images{};
    std::array<VkWriteDescriptorSet, 7> writes{};
    const std::array<ImageVk, 3> outputs{slot->color.image, slot->motion.image, slot->depth.image};
    for (uint32_t index = 0; index < 6; ++index) {
      const auto& image = (index < 3 ? sources[index] : outputs[index - 3]);
      images[index] = {.imageView = image.view, .imageLayout = (index < 3 ? image.layout : VK_IMAGE_LAYOUT_GENERAL)};
      writes[index] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = slot->sets[set_index], .dstBinding = index, .descriptorCount = 1, .descriptorType = (index < 3 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), .pImageInfo = &images[index]};
    }
    const VkDescriptorBufferInfo buffer{.buffer = slot->constants, .range = sizeof(internal::PresentConstantsVk)};
    writes[6] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = slot->sets[set_index], .dstBinding = 6, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &buffer};
    internal::VkFunction<PFN_vkUpdateDescriptorSets>(runtime_, "vkUpdateDescriptorSets")(
        runtime_->device.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
  }
};

}  // namespace renodx::addons::dlss5::native_dlaa
