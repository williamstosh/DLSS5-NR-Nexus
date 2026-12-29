/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_final_state.hpp"
#include "../temporal_vulkan_api.hpp"
#include <embed/vk_layer_final_vert.h>
#include <embed/vk_layer_final_frag.h>
#include <cstring>
#include <cstdio>
#if defined(NR_NEXUS_DEV_CONTROL)
#if __has_include(<include/reshade.hpp>)
#include <include/reshade.hpp>
#else
#include <reshade.hpp>
#endif
#endif
#include <vector>

namespace renodx::addons::dlss5::ui::layer_view {
namespace native_vk = temporal_backend::vulkan;

// The SDK's real presentation wait submits this diagnostic command after its
// own final composition. The same fence retires the actual preview read.
class FinalOutputVk {
 public:
  FinalOutputVk(const native_vk::Device& device, HWND window) : device_(device), window_(window) {
    if (window_) AttachFinalVkWindow(window_);
  }
  ~FinalOutputVk() {
    Reset();
    if (window_) DetachFinalVkWindow(window_);
  }
  void BindWindow(HWND window) {
    std::unique_lock lock(mutex);
    if (!window || window_ == window) return;
    if (window_) DetachFinalVkWindow(window_);
    window_ = window;
    AttachFinalVkWindow(window_);
#if defined(NR_NEXUS_DEV_CONTROL)
    char message[160];
    std::snprintf(message, sizeof(message), "Layer View physical Vulkan bound real host HWND=%p device=%p",
                  window_, device_.device);
    reshade::log::message(reshade::log::level::info, message);
#endif
  }
  template <typename T>
  T Call(const char* name) const noexcept {
    return reinterpret_cast<T>(device_.device_proc(device_.device, name));
  }

  struct Read {
    std::shared_ptr<FinalOutputVk> owner;
    std::unique_lock<std::mutex> lock;
    std::shared_ptr<const Preview> preview;
    std::shared_ptr<const FinalVkImage> imported;
    VkImageView target = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    ~Read() {
      if (framebuffer) owner->Call<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer")(owner->device_.device, framebuffer, nullptr);
      if (target) owner->Call<PFN_vkDestroyImageView>("vkDestroyImageView")(owner->device_.device, target, nullptr);
    }
  };

  bool Record(Read* read, VkImage target, VkFormat format, VkExtent2D extent,
              VkColorSpaceKHR space, VkCommandBuffer* output, native_vk::SdkDependency* dependency) {
    const auto request = GetRequest();
    if (request.mode == Mode::OFF || !window_) return false;
    const auto native = reinterpret_cast<uintptr_t>(device_.device);
    VkImageView source = VK_NULL_HANDLE;
    read->imported = ReadFinalVkImage(window_, request, native);
    if (read->imported) {
      source = reinterpret_cast<VkImageView>(read->imported->view);
      read->preview = read->imported->preview;
    }
    if (!source || !read->preview) {
      if (!FinalGuiInput(window_, request)) display.store(Display::WAITING, std::memory_order_relaxed);
      return false;
    }
    if (!pipeline_ || format_ != format) {
      Reset();
      if (!Initialize(format)) {
        Reset();
        return false;
      }
    }
    const auto device = device_.device;
    const VkImageSubresourceRange range{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
    const VkImageViewCreateInfo image_view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = target,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = range};
    if (Call<PFN_vkCreateImageView>("vkCreateImageView")(device, &image_view, nullptr, &read->target) != VK_SUCCESS) return false;
    const VkFramebufferCreateInfo framebuffer{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = render_pass_, .attachmentCount = 1, .pAttachments = &read->target,
        .width = extent.width, .height = extent.height, .layers = 1};
    if (Call<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(device, &framebuffer, nullptr, &read->framebuffer) != VK_SUCCESS) return false;
    const VkDescriptorImageInfo image{.imageView = source, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descriptor_,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &image};
    Call<PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets")(device, 1, &write, 0, nullptr);
    if (Call<PFN_vkResetCommandPool>("vkResetCommandPool")(device, command_pool_, 0) != VK_SUCCESS) return false;
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (Call<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(commands_, &begin) != VK_SUCCESS) return false;
    VkImageMemoryBarrier barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target, .subresourceRange = range};
    const auto transition = Call<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    transition(commands_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    const VkRenderPassBeginInfo render{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = render_pass_,
        .framebuffer = read->framebuffer, .renderArea = {.extent = extent}};
    Call<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass")(commands_, &render, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{.width = static_cast<float>(extent.width), .height = static_cast<float>(extent.height), .maxDepth = 1.f};
    const VkRect2D scissor{.extent = extent};
    Call<PFN_vkCmdSetViewport>("vkCmdSetViewport")(commands_, 0, 1, &viewport);
    Call<PFN_vkCmdSetScissor>("vkCmdSetScissor")(commands_, 0, 1, &scissor);
    Call<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(commands_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    Call<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets")(commands_, VK_PIPELINE_BIND_POINT_GRAPHICS,
        layout_, 0, 1, &descriptor_, 0, nullptr);
    struct Mapping {
      float width, height, opacity;
      uint32_t encoding;
      std::array<float, 4> preserve;
    };
    static_assert(sizeof(Mapping) == 32);
    uint32_t encoding = (format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB ? 3u : 0u);
    if (space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) encoding = 1u;
    else if (space == VK_COLOR_SPACE_HDR10_ST2084_EXT) encoding = 2u;
    const Mapping mapping{static_cast<float>(extent.width), static_cast<float>(extent.height),
        request.mode == Mode::ALL ? request.opacity : 1.f, encoding, FinalPreservedArea(window_)};
    Call<PFN_vkCmdPushConstants>("vkCmdPushConstants")(commands_, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(mapping), &mapping);
    Call<PFN_vkCmdDraw>("vkCmdDraw")(commands_, 3, 1, 0, 0);
    Call<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(commands_);
    std::swap(barrier.oldLayout, barrier.newLayout);
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = 0;
    transition(commands_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    if (Call<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(commands_) != VK_SUCCESS) return false;
    *output = commands_;
    *dependency = {.semaphore = reinterpret_cast<VkSemaphore>(read->imported->fence),
                   .value = read->imported->completion};
    return true;
  }

  std::mutex mutex;
  HWND Window() const noexcept { return window_; }
  VkDevice Device() const noexcept { return device_.device; }

 private:
  bool Initialize(VkFormat format) {
    const auto device = device_.device;
    const VkCommandPoolCreateInfo pool{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = device_.queue_family};
    if (Call<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, &pool, nullptr, &command_pool_) != VK_SUCCESS) return false;
    const VkCommandBufferAllocateInfo commands{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool_, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (Call<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &commands, &commands_) != VK_SUCCESS) return false;
    const VkDescriptorSetLayoutBinding binding{.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    const VkDescriptorSetLayoutCreateInfo descriptors{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding};
    if (Call<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout")(device, &descriptors, nullptr, &descriptors_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1};
    const VkDescriptorPoolCreateInfo descriptor_pool{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size};
    if (Call<PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool")(device, &descriptor_pool, nullptr, &descriptor_pool_) != VK_SUCCESS) return false;
    const VkDescriptorSetAllocateInfo set{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = descriptor_pool_,
        .descriptorSetCount = 1, .pSetLayouts = &descriptors_};
    if (Call<PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets")(device, &set, &descriptor_) != VK_SUCCESS) return false;
    const VkPushConstantRange constants{.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = 32};
    const VkPipelineLayoutCreateInfo layout{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &descriptors_, .pushConstantRangeCount = 1, .pPushConstantRanges = &constants};
    if (Call<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout")(device, &layout, nullptr, &layout_) != VK_SUCCESS) return false;
    const VkAttachmentDescription attachment{.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass{.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &color};
    const VkRenderPassCreateInfo pass{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
        .pAttachments = &attachment, .subpassCount = 1, .pSubpasses = &subpass};
    if (Call<PFN_vkCreateRenderPass>("vkCreateRenderPass")(device, &pass, nullptr, &render_pass_) != VK_SUCCESS) return false;
    std::array<VkShaderModule, 2> modules{};
    const std::array shaders{std::span<const uint8_t>(__vk_layer_final_vert), std::span<const uint8_t>(__vk_layer_final_frag)};
    bool ready = true;
    for (size_t index = 0; index < modules.size(); ++index) {
      // Embed files store bytes, but Vulkan requires aligned uint32_t words.
      std::vector<uint32_t> words(shaders[index].size_bytes() / sizeof(uint32_t));
      std::memcpy(words.data(), shaders[index].data(), shaders[index].size_bytes());
      const VkShaderModuleCreateInfo shader{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
          .codeSize = shaders[index].size_bytes(), .pCode = words.data()};
      if (Call<PFN_vkCreateShaderModule>("vkCreateShaderModule")(device, &shader, nullptr, &modules[index]) != VK_SUCCESS) {
        ready = false;
        break;
      }
    }
    if (ready) {
      const VkPipelineShaderStageCreateInfo stages[]{
          {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = modules[0], .pName = "main"},
          {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = modules[1], .pName = "main"}};
      const VkPipelineVertexInputStateCreateInfo vertices{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
      const VkPipelineInputAssemblyStateCreateInfo assembly{.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
          .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
      const VkPipelineViewportStateCreateInfo viewport{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
      const VkPipelineRasterizationStateCreateInfo raster{.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
          .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1.f};
      const VkPipelineMultisampleStateCreateInfo samples{.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
          .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
      const VkPipelineColorBlendAttachmentState channels{.blendEnable = VK_TRUE,
          .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
          .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
          .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
      const VkPipelineColorBlendStateCreateInfo blend{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
          .attachmentCount = 1, .pAttachments = &channels};
      const VkDynamicState dynamics[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
      const VkPipelineDynamicStateCreateInfo dynamic{.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
          .dynamicStateCount = 2, .pDynamicStates = dynamics};
      const VkGraphicsPipelineCreateInfo graphics{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
          .stageCount = 2, .pStages = stages, .pVertexInputState = &vertices, .pInputAssemblyState = &assembly,
          .pViewportState = &viewport, .pRasterizationState = &raster, .pMultisampleState = &samples,
          .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = layout_, .renderPass = render_pass_};
      ready = Call<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines")(device, VK_NULL_HANDLE, 1, &graphics, nullptr, &pipeline_) == VK_SUCCESS;
    }
    for (const auto module : modules) {
      if (module) Call<PFN_vkDestroyShaderModule>("vkDestroyShaderModule")(device, module, nullptr);
    }
    format_ = format;
    return ready;
  }

  void Reset() noexcept {
    const auto device = device_.device;
    if (pipeline_) Call<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device, std::exchange(pipeline_, VK_NULL_HANDLE), nullptr);
    if (render_pass_) Call<PFN_vkDestroyRenderPass>("vkDestroyRenderPass")(device, std::exchange(render_pass_, VK_NULL_HANDLE), nullptr);
    if (layout_) Call<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout")(device, std::exchange(layout_, VK_NULL_HANDLE), nullptr);
    if (descriptor_pool_) Call<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool")(device, std::exchange(descriptor_pool_, VK_NULL_HANDLE), nullptr);
    if (descriptors_) Call<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout")(device, std::exchange(descriptors_, VK_NULL_HANDLE), nullptr);
    if (command_pool_) Call<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device, std::exchange(command_pool_, VK_NULL_HANDLE), nullptr);
    descriptor_ = VK_NULL_HANDLE;
    commands_ = VK_NULL_HANDLE;
  }

  native_vk::Device device_;
  HWND window_;
  VkFormat format_ = VK_FORMAT_UNDEFINED;
  VkRenderPass render_pass_ = VK_NULL_HANDLE;
  VkPipeline pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout descriptors_ = VK_NULL_HANDLE;
  VkDescriptorSet descriptor_ = VK_NULL_HANDLE;
  VkCommandPool command_pool_ = VK_NULL_HANDLE;
  VkCommandBuffer commands_ = VK_NULL_HANDLE;
};

inline std::mutex final_vk_mutex;
inline std::unordered_map<VkSwapchainKHR, std::weak_ptr<FinalOutputVk>> final_vk_writers;

inline std::shared_ptr<FinalOutputVk> AttachFinalVk(const native_vk::Device& device, VkSwapchainKHR chain, HWND window) noexcept {
  try {
    if (!chain) return {};
    // The lower SDK create may precede the host's window association. Keep
    // the actual native chain even when its HWND is not yet known.
    auto writer = std::make_shared<FinalOutputVk>(device, window);
    std::lock_guard lock(final_vk_mutex);
    final_vk_writers[chain] = writer;
#if defined(NR_NEXUS_DEV_CONTROL)
    char message[200];
    std::snprintf(message, sizeof(message), "Layer View physical Vulkan registered chain=%p HWND=%p device=%p",
                  chain, window, device.device);
    reshade::log::message(reshade::log::level::info, message);
#endif
    return writer;
  } catch (...) { return {}; }
}
// Only the matching native swapchain and its VkDevice can supply the late
// HWND. Never infer it from an unrelated foreground/UI window.
inline bool BindFinalVkHost(VkSwapchainKHR chain, VkDevice device, HWND window) noexcept {
  if (!chain || !device || !window) return false;
  try {
    std::shared_ptr<FinalOutputVk> writer;
    {
      std::lock_guard lock(final_vk_mutex);
      if (const auto found = final_vk_writers.find(chain); found != final_vk_writers.end()) writer = found->second.lock();
    }
    if (!writer || writer->Device() != device) return false;
    writer->BindWindow(window);
    return true;
  } catch (...) { return false; }
}

inline constexpr native_vk::PhysicalDiagnosticObserver PHYSICAL_VK_OBSERVER{
    .record = +[](const native_vk::Device* device, VkSwapchainKHR chain, VkQueue, VkImage target,
                  VkFormat format, VkExtent2D extent, VkColorSpaceKHR space, VkCommandBuffer* commands,
                  native_vk::SdkDependency* dependency) noexcept -> void* {
      if (GetRequest().mode == Mode::OFF) return nullptr;
      try {
        std::shared_ptr<FinalOutputVk> writer;
        {
          std::lock_guard lock(final_vk_mutex);
          if (const auto it = final_vk_writers.find(chain); it != final_vk_writers.end()) {
            writer = it->second.lock();
            if (!writer) final_vk_writers.erase(it);
          }
        }
        if (!writer || writer->Device() != device->device) return nullptr;
        auto slot = std::make_unique<FinalOutputVk::Read>();
        slot->owner = std::move(writer);
        slot->lock = std::unique_lock(slot->owner->mutex);
        if (!slot->owner->Record(slot.get(), target, format, extent, space, commands, dependency)) return nullptr;
        return slot.release();
      } catch (...) { return nullptr; }
    },
    .retire = +[](void* context, bool presented) noexcept {
      std::unique_ptr<FinalOutputVk::Read> read(static_cast<FinalOutputVk::Read*>(context));
      if (presented && read->preview) {
        try { PublishFinalDisplay(read->owner->Window(), *read->preview); }
        catch (...) {}
      }
    }};

}  // namespace renodx::addons::dlss5::ui::layer_view
