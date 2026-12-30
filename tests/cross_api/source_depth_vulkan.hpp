/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <span>
#include <utility>
#include <vector>

#include "../vulkan_test_device.hpp"
#include "source_depth.hpp"

namespace nr::test::source {

class VulkanDepthScene : public DepthScene {
 public:
  explicit VulkanDepthScene(vk::VulkanContext& gpu) : gpu_(gpu) {}
  ~VulkanDepthScene() { Reset(); }

  struct CameraInput {
    Camera matrices;
    std::array<float, 4> foreground;
  };
  static_assert(sizeof(CameraInput) == 144);

  void Reset() {
    bound = false;
    if (!image_) return;
    const auto destroy_framebuffer = gpu_.DeviceProc<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer");
    for (const auto framebuffer : framebuffers_) destroy_framebuffer(gpu_.device, framebuffer, nullptr);
    framebuffers_.clear();
    const auto destroy_view = gpu_.DeviceProc<PFN_vkDestroyImageView>("vkDestroyImageView");
    for (const auto view : color_views_) destroy_view(gpu_.device, view, nullptr);
    color_views_.clear();
    destroy_view(gpu_.device, std::exchange(depth_view_, VK_NULL_HANDLE), nullptr);
    if (motion_) {
      destroy_view(gpu_.device, std::exchange(motion_view_, VK_NULL_HANDLE), nullptr);
      gpu_.DeviceProc<PFN_vkDestroyImage>("vkDestroyImage")(gpu_.device, std::exchange(motion_, VK_NULL_HANDLE), nullptr);
      gpu_.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory")(gpu_.device, std::exchange(motion_memory_, VK_NULL_HANDLE), nullptr);
    }
    gpu_.DeviceProc<PFN_vkDestroyPipeline>("vkDestroyPipeline")(gpu_.device, std::exchange(pipeline_, VK_NULL_HANDLE), nullptr);
    gpu_.DeviceProc<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout")(gpu_.device, std::exchange(layout_, VK_NULL_HANDLE), nullptr);
    if (camera_layout_) {
      gpu_.DeviceProc<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool")(
          gpu_.device, std::exchange(camera_pool_, VK_NULL_HANDLE), nullptr);
      gpu_.DeviceProc<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout")(
          gpu_.device, std::exchange(camera_layout_, VK_NULL_HANDLE), nullptr);
      camera_set_ = VK_NULL_HANDLE;
    }
    gpu_.DeviceProc<PFN_vkDestroyRenderPass>("vkDestroyRenderPass")(gpu_.device, std::exchange(pass_, VK_NULL_HANDLE), nullptr);
    gpu_.DeviceProc<PFN_vkDestroyImage>("vkDestroyImage")(gpu_.device, std::exchange(image_, VK_NULL_HANDLE), nullptr);
    gpu_.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory")(gpu_.device, std::exchange(memory_, VK_NULL_HANDLE), nullptr);
  }

  void Create(Size size, VkFormat color_format, std::span<const VkImage> colors, bool reversed, bool fields, VkBuffer camera) {
    Check(!camera || !CameraVertex().empty(), "Build the source fixture with -VulkanDepthCamera for --api vk --depth-camera");
    Check(!fields || !Fragment().empty(), "Build the source fixture with -VulkanSceneFields for --api vk --scene-fields");
    constexpr VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    CreateImage(size, depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, image_, memory_);
    if (fields) {
      CreateImage(size, MOTION_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, motion_, motion_memory_);
      motion_view_ = CreateView(motion_, MOTION_FORMAT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    depth_view_ = CreateView(image_, depth_format, VK_IMAGE_ASPECT_DEPTH_BIT);
    CreatePass(color_format, depth_format);
    if (camera) CreateCamera(camera);
    CreatePipeline(reversed);
    color_views_.reserve(colors.size());
    framebuffers_.reserve(colors.size());
    for (const auto color : colors) {
      color_views_.push_back(CreateView(color, color_format, VK_IMAGE_ASPECT_COLOR_BIT));
      const std::array<VkImageView, 3> views{color_views_.back(), depth_view_, motion_view_};
      const VkFramebufferCreateInfo framebuffer{
          .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
          .renderPass = pass_, .attachmentCount = fields ? 3u : 2u, .pAttachments = views.data(),
          .width = size.width, .height = size.height, .layers = 1,
      };
      framebuffers_.push_back(VK_NULL_HANDLE);
      vk::Require(gpu_.DeviceProc<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(
                      gpu_.device, &framebuffer, nullptr, &framebuffers_.back()), "create scene framebuffer");
    }
    ++generation;
  }

  void Draw(VkCommandBuffer cmd, uint32_t index, Size size, Pattern::Box box, const DepthSchedule& schedule,
            uint32_t pan, bool consecutive) const {
    std::array<VkClearValue, 3> clears{};
    clears[1].depthStencil = {schedule.reversed ? 0.f : 1.f, 0};
    const VkRenderPassBeginInfo begin{
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass_, .framebuffer = framebuffers_.at(index), .renderArea = {{0, 0}, {size.width, size.height}},
        .clearValueCount = motion_ ? 3u : 2u, .pClearValues = clears.data(),
    };
    gpu_.DeviceProc<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass")(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    gpu_.DeviceProc<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    if (camera_set_) {
      gpu_.DeviceProc<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets")(
          cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &camera_set_, 0, nullptr);
    }
    if (motion_) {
      const auto previous = Pattern::Foreground(size, pan ? pan - 1 : 0);
      const Push push{size.width, size.height, pan, box.left, previous.left, (pan && consecutive) ? 1u : 0u};
      gpu_.DeviceProc<PFN_vkCmdPushConstants>("vkCmdPushConstants")(
          cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    }
    const auto set_viewport = gpu_.DeviceProc<PFN_vkCmdSetViewport>("vkCmdSetViewport");
    const auto set_scissor = gpu_.DeviceProc<PFN_vkCmdSetScissor>("vkCmdSetScissor");
    const auto draw = gpu_.DeviceProc<PFN_vkCmdDraw>("vkCmdDraw");
    VkViewport viewport{
        0.f, 0.f, static_cast<float>(size.width), static_cast<float>(size.height),
        camera_set_ ? 0.f : static_cast<float>(schedule.FarDepth()), 1.f,
    };
    set_viewport(cmd, 0, 1, &viewport);

    // Each draw covers a disjoint band. With a camera both objects use
    // the projection in each band; otherwise the foreground is drawn last.
    const uint32_t bands = camera_set_ ? 12u : 11u;
    for (uint32_t band = 0; band < bands; ++band) {
      const uint32_t top = size.height * band / bands;
      const uint32_t bottom = size.height * (band + 1) / bands;
      const VkRect2D scissor{{0, static_cast<int32_t>(top)}, {size.width, bottom - top}};
      set_scissor(cmd, 0, 1, &scissor);
      if (camera_set_) draw(cmd, 4, 2, 0, 0);
      else draw(cmd, 3, 1, 0, 0);
    }

    if (!camera_set_) {
      viewport.minDepth = static_cast<float>(schedule.NearDepth());
      set_viewport(cmd, 0, 1, &viewport);
      const VkRect2D foreground{
          {static_cast<int32_t>(box.left), static_cast<int32_t>(box.top)},
          {box.right - box.left, box.bottom - box.top},
      };
      set_scissor(cmd, 0, 1, &foreground);
      draw(cmd, 3, 1, 0, 0);
    }
    gpu_.DeviceProc<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(cmd);
  }

 private:
  static std::span<const uint32_t> CameraVertex() {
#if defined(NR_TEST_VULKAN_DEPTH_CAMERA)
    static constexpr uint32_t code[]{
#include "depth_camera_spv.inc"
    };
    return code;
#else
    return {};
#endif
  }

  void CreateCamera(VkBuffer upload) {
    constexpr auto type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    const VkDescriptorSetLayoutBinding binding{0, type, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo layout{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding,
    };
    vk::Require(gpu_.DeviceProc<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout")(
                    gpu_.device, &layout, nullptr, &camera_layout_), "camera descriptor layout");
    const VkDescriptorPoolSize capacity{type, 1};
    const VkDescriptorPoolCreateInfo pool{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &capacity,
    };
    vk::Require(gpu_.DeviceProc<PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool")(
                    gpu_.device, &pool, nullptr, &camera_pool_), "camera descriptor pool");
    const VkDescriptorSetAllocateInfo allocate{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = camera_pool_,
        .descriptorSetCount = 1, .pSetLayouts = &camera_layout_,
    };
    vk::Require(gpu_.DeviceProc<PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets")(
                    gpu_.device, &allocate, &camera_set_), "camera descriptor set");
    const VkDescriptorBufferInfo buffer{upload, 0, sizeof(CameraInput)};
    const VkWriteDescriptorSet write{
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = camera_set_,
        .descriptorCount = 1, .descriptorType = type, .pBufferInfo = &buffer,
    };
    gpu_.DeviceProc<PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets")(gpu_.device, 1, &write, 0, nullptr);
  }

  static std::span<const uint32_t> Fragment() {
#if defined(NR_TEST_VULKAN_SCENE_FIELDS)
    static constexpr uint32_t code[]{
#include "scene_fields_spv.inc"
    };
    return code;
#else
    return {};
#endif
  }

  void CreateImage(Size size, VkFormat format, VkImageUsageFlags usage, VkImage& target, VkDeviceMemory& memory) {
    const VkImageCreateInfo image{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format,
        .extent = {size.width, size.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    vk::Require(gpu_.DeviceProc<PFN_vkCreateImage>("vkCreateImage")(gpu_.device, &image, nullptr, &target), "create scene image");
    VkMemoryRequirements need{};
    gpu_.DeviceProc<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(gpu_.device, target, &need);
    const VkMemoryAllocateInfo allocate{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = need.size,
        .memoryTypeIndex = gpu_.MemoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    vk::Require(gpu_.DeviceProc<PFN_vkAllocateMemory>("vkAllocateMemory")(gpu_.device, &allocate, nullptr, &memory), "allocate scene image");
    vk::Require(gpu_.DeviceProc<PFN_vkBindImageMemory>("vkBindImageMemory")(gpu_.device, target, memory, 0), "bind scene image");
  }

  VkImageView CreateView(VkImage image, VkFormat format, VkImageAspectFlags aspect) const {
    const VkImageViewCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = {aspect, 0, 1, 0, 1},
    };
    VkImageView view = VK_NULL_HANDLE;
    vk::Require(gpu_.DeviceProc<PFN_vkCreateImageView>("vkCreateImageView")(gpu_.device, &info, nullptr, &view), "create scene view");
    return view;
  }

  void CreatePass(VkFormat color, VkFormat depth) {
    const std::array<VkAttachmentDescription, 3> attachments{{
        {.format = color, .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        {.format = depth, .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
        {.format = MOTION_FORMAT, .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
    }};
    const VkAttachmentReference color_refs[]{{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
                                             {2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}};
    const VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass{
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = motion_ ? 2u : 1u, .pColorAttachments = color_refs, .pDepthStencilAttachment = &depth_ref,
    };
    const VkRenderPassCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = motion_ ? 3u : 2u, .pAttachments = attachments.data(),
        .subpassCount = 1, .pSubpasses = &subpass,
    };
    vk::Require(gpu_.DeviceProc<PFN_vkCreateRenderPass>("vkCreateRenderPass")(gpu_.device, &info, nullptr, &pass_), "create scene pass");
  }

  void CreatePipeline(bool reversed) {
    // SPIR-V 1.3 for shaders/temporal_native_dlaa_vertex.vs_5_0.hlsl.
    // Keep the standalone source fixture usable without a shader compiler.
    constexpr std::array<uint32_t, 177> vertex{
        0x07230203, 0x00010300, 0x000e0000, 0x00000022, 0x00000000, 0x00020011, 0x00000001, 0x0003000e,
        0x00000000, 0x00000001, 0x0007000f, 0x00000000, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
        0x00000003, 0x00030003, 0x00000005, 0x0000026c, 0x00040005, 0x00000001, 0x6e69616d, 0x00000000,
        0x00040047, 0x00000002, 0x0000000b, 0x0000002a, 0x00040047, 0x00000003, 0x0000000b, 0x00000000,
        0x00040015, 0x00000004, 0x00000020, 0x00000000, 0x0004002b, 0x00000004, 0x00000005, 0x00000001,
        0x0004002b, 0x00000004, 0x00000006, 0x00000002, 0x00030016, 0x00000007, 0x00000020, 0x0004002b,
        0x00000007, 0x00000008, 0x40000000, 0x0004002b, 0x00000007, 0x00000009, 0xc0000000, 0x00040017,
        0x0000000a, 0x00000007, 0x00000002, 0x0005002c, 0x0000000a, 0x0000000b, 0x00000008, 0x00000009,
        0x0004002b, 0x00000007, 0x0000000c, 0xbf800000, 0x0004002b, 0x00000007, 0x0000000d, 0x3f800000,
        0x0005002c, 0x0000000a, 0x0000000e, 0x0000000c, 0x0000000d, 0x0004002b, 0x00000007, 0x0000000f,
        0x00000000, 0x00040020, 0x00000010, 0x00000001, 0x00000004, 0x00040017, 0x00000011, 0x00000007,
        0x00000004, 0x00040020, 0x00000012, 0x00000003, 0x00000011, 0x00020013, 0x00000013, 0x00030021,
        0x00000014, 0x00000013, 0x0004003b, 0x00000010, 0x00000002, 0x00000001, 0x0004003b, 0x00000012,
        0x00000003, 0x00000003, 0x00050036, 0x00000013, 0x00000001, 0x00000000, 0x00000014, 0x000200f8,
        0x00000015, 0x0004003d, 0x00000004, 0x00000016, 0x00000002, 0x000500c4, 0x00000004, 0x00000017,
        0x00000016, 0x00000005, 0x000500c7, 0x00000004, 0x00000018, 0x00000017, 0x00000006, 0x00040070,
        0x00000007, 0x00000019, 0x00000018, 0x000500c7, 0x00000004, 0x0000001a, 0x00000016, 0x00000006,
        0x00040070, 0x00000007, 0x0000001b, 0x0000001a, 0x00050050, 0x0000000a, 0x0000001c, 0x00000019,
        0x0000001b, 0x00050085, 0x0000000a, 0x0000001d, 0x0000001c, 0x0000000b, 0x00050081, 0x0000000a,
        0x0000001e, 0x0000001d, 0x0000000e, 0x00050051, 0x00000007, 0x0000001f, 0x0000001e, 0x00000000,
        0x00050051, 0x00000007, 0x00000020, 0x0000001e, 0x00000001, 0x00070050, 0x00000011, 0x00000021,
        0x0000001f, 0x00000020, 0x0000000f, 0x0000000d, 0x0003003e, 0x00000003, 0x00000021, 0x000100fd,
        0x00010038,
    };
    const auto program = camera_set_ ? CameraVertex() : std::span<const uint32_t>(vertex);
    const VkShaderModuleCreateInfo shader{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = program.size_bytes(), .pCode = program.data(),
    };
    const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    const VkPipelineLayoutCreateInfo layout{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = camera_set_ ? 1u : 0u, .pSetLayouts = &camera_layout_,
        .pushConstantRangeCount = motion_ ? 1u : 0u, .pPushConstantRanges = &range,
    };
    vk::Require(gpu_.DeviceProc<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout")(gpu_.device, &layout, nullptr, &layout_), "scene layout");
    const auto create_shader = gpu_.DeviceProc<PFN_vkCreateShaderModule>("vkCreateShaderModule");
    const auto destroy_shader = gpu_.DeviceProc<PFN_vkDestroyShaderModule>("vkDestroyShaderModule");
    VkShaderModule module = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    vk::Require(create_shader(gpu_.device, &shader, nullptr, &module), "create scene vertex shader");
    if (motion_) {
      const auto code = Fragment();
      const VkShaderModuleCreateInfo pixel{
          .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = code.size_bytes(), .pCode = code.data(),
      };
      const auto created = create_shader(gpu_.device, &pixel, nullptr, &fragment);
      if (created != VK_SUCCESS) {
        destroy_shader(gpu_.device, module, nullptr);
        vk::Require(created, "create scene fragment shader");
      }
    }
    const VkPipelineShaderStageCreateInfo stages[]{
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = module, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment, .pName = "main"},
    };
    const VkPipelineVertexInputStateCreateInfo vertex_input{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo assembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = camera_set_ ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    const VkPipelineViewportStateCreateInfo viewport{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1,
    };
    const VkPipelineRasterizationStateCreateInfo raster{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.f,
    };
    const VkPipelineMultisampleStateCreateInfo multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkPipelineDepthStencilStateCreateInfo depth{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = reversed ? VK_COMPARE_OP_GREATER : VK_COMPARE_OP_LESS,
    };
    // The depth-only control keeps the uploaded image. The MRT scene writes
    // both outputs with identical blend state (no independentBlend feature).
    VkPipelineColorBlendAttachmentState color[2]{};
    if (motion_) {
      for (auto& entry : color) {
        entry.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                               | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
      }
    }
    const VkPipelineColorBlendStateCreateInfo blend{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = motion_ ? 2u : 1u, .pAttachments = color,
    };
    constexpr std::array<VkDynamicState, 2> dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamic{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = static_cast<uint32_t>(dynamic_states.size()), .pDynamicStates = dynamic_states.data(),
    };
    const VkGraphicsPipelineCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = motion_ ? 2u : 1u, .pStages = stages, .pVertexInputState = &vertex_input, .pInputAssemblyState = &assembly,
        .pViewportState = &viewport, .pRasterizationState = &raster, .pMultisampleState = &multisample,
        .pDepthStencilState = &depth, .pColorBlendState = &blend, .pDynamicState = &dynamic,
        .layout = layout_, .renderPass = pass_,
    };
    const auto result = gpu_.DeviceProc<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines")(
        gpu_.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_);
    if (fragment) destroy_shader(gpu_.device, fragment, nullptr);
    destroy_shader(gpu_.device, module, nullptr);
    vk::Require(result, "create scene depth pipeline");
  }

  static constexpr VkFormat MOTION_FORMAT = VK_FORMAT_R16G16_SFLOAT;
  struct Push { uint32_t width, height, pan, left, previous_left, moving; };
  vk::VulkanContext& gpu_;
  VkDescriptorSetLayout camera_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool camera_pool_ = VK_NULL_HANDLE;
  VkDescriptorSet camera_set_ = VK_NULL_HANDLE;
  VkImage motion_ = VK_NULL_HANDLE;
  VkDeviceMemory motion_memory_ = VK_NULL_HANDLE;
  VkImageView motion_view_ = VK_NULL_HANDLE;
  VkImage image_ = VK_NULL_HANDLE;
  VkDeviceMemory memory_ = VK_NULL_HANDLE;
  VkImageView depth_view_ = VK_NULL_HANDLE;
  VkRenderPass pass_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkPipeline pipeline_ = VK_NULL_HANDLE;
  std::vector<VkImageView> color_views_;
  std::vector<VkFramebuffer> framebuffers_;
};

}  // namespace nr::test::source
