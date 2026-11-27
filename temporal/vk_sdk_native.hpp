/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
// Forced only into the pinned SDK WSI translation units. Every Vulkan call
// resolves below the host, including calls made from SDK presentation threads.
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include "../temporal_vulkan_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan::sdk {
struct QueueBinding {
  VkDevice device = VK_NULL_HANDLE;
  std::shared_ptr<std::shared_mutex> private_calls;
};

struct Registry {
  std::shared_mutex mutex;
  std::unordered_map<VkDevice, Device> devices;
  std::unordered_map<VkQueue, QueueBinding> queues;
  std::unordered_map<VkCommandBuffer, VkDevice> commands;
};
inline Registry registry;
inline thread_local VkSwapchainKHR* created_native = nullptr;
inline thread_local const VkSwapchainCreateInfoKHR* original_creation = nullptr;
inline thread_local bool original_storage_supported = true;

struct NativePresentHook {
  void* context = nullptr;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  const void* extensions = nullptr;
  void (*completed)(void*, bool, VkResult) noexcept = nullptr;
  bool generated = false;
};
inline thread_local NativePresentHook native_present;
inline thread_local VkCommandBuffer generation_commands = VK_NULL_HANDLE;
inline thread_local SdkDependency generation_dependency;

inline void Register(const Device& input) {
  std::unique_lock lock(registry.mutex);
  registry.devices[input.device] = input;
  for (auto queue : {input.game_queue, input.present_queue, input.acquire_queue}) {
    if (queue == VK_NULL_HANDLE) continue;
    auto& binding = registry.queues[queue];
    binding.device = input.device;
    if (queue != input.game_queue && binding.private_calls == nullptr) {
      binding.private_calls = std::make_shared<std::shared_mutex>();
    }
  }
}
inline void Unregister(VkDevice device) {
  std::unique_lock lock(registry.mutex);
  std::erase_if(registry.commands, [&](const auto& entry) { return entry.second == device; });
  std::erase_if(registry.queues, [&](const auto& entry) { return entry.second.device == device; });
  registry.devices.erase(device);
}
inline PFN_vkVoidFunction Resolve(VkDevice device, const char* name) {
  std::shared_lock lock(registry.mutex);
  const auto found = registry.devices.find(device);
  return found != registry.devices.end() ? found->second.device_proc(device, name) : nullptr;
}
inline PFN_vkVoidFunction Resolve(VkPhysicalDevice physical, const char* name) {
  std::shared_lock lock(registry.mutex);
  for (const auto& [device, input] : registry.devices) {
    if (input.physical == physical) return input.instance_proc(input.instance, name);
  }
  return nullptr;
}
inline PFN_vkVoidFunction Resolve(VkQueue queue, const char* name) {
  VkDevice device = VK_NULL_HANDLE;
  {
    std::shared_lock lock(registry.mutex);
    const auto found = registry.queues.find(queue);
    if (found != registry.queues.end()) {
      device = found->second.device;
    }
  }
  return Resolve(device, name);
}
// Two swapchains each have an SDK presentation worker. Their calls to the
// same reserved native queue still obey Vulkan's external synchronization.
inline decltype(auto) WithPrivateQueue(VkQueue queue, const auto& call) {
  std::shared_ptr<std::shared_mutex> calls;
  {
    std::shared_lock lock(registry.mutex);
    if (const auto binding = registry.queues.find(queue); binding != registry.queues.end()) {
      calls = binding->second.private_calls;
    }
  }
  if (calls != nullptr) {
    std::unique_lock lock(*calls);
    return call();
  }
  return call();
}

inline PFN_vkVoidFunction Resolve(VkCommandBuffer commands, const char* name) {
  VkDevice device = VK_NULL_HANDLE;
  { std::shared_lock lock(registry.mutex); const auto found = registry.commands.find(commands);
    if (found != registry.commands.end()) device = found->second; }
  return Resolve(device, name);
}
}  // namespace renodx::addons::dlss5::temporal_backend::vulkan::sdk

inline PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice device, const char* name) {
  return renodx::addons::dlss5::temporal_backend::vulkan::sdk::Resolve(device, name);
}
inline VkResult vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* output) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto result = reinterpret_cast<PFN_vkAllocateCommandBuffers>(sdk::Resolve(device, "vkAllocateCommandBuffers"))(device, info, output);
  if (result == VK_SUCCESS) { std::unique_lock lock(sdk::registry.mutex);
    for (uint32_t index = 0; index < info->commandBufferCount; ++index) sdk::registry.commands[output[index]] = device; }
  return result;
}
inline void vkFreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count, const VkCommandBuffer* buffers) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  reinterpret_cast<PFN_vkFreeCommandBuffers>(sdk::Resolve(device, "vkFreeCommandBuffers"))(device, pool, count, buffers);
  std::unique_lock lock(sdk::registry.mutex);
  for (uint32_t index = 0; index < count; ++index) sdk::registry.commands.erase(buffers[index]);
}
inline VkResult vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info,
    const VkAllocationCallbacks* allocator, VkSwapchainKHR* output) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  auto native_info = *info;
  if (sdk::original_creation != nullptr) {
    native_info.pNext = sdk::original_creation->pNext;
  }
  const auto result = reinterpret_cast<PFN_vkCreateSwapchainKHR>(sdk::Resolve(device, "vkCreateSwapchainKHR"))(
      device, &native_info, allocator, output);
  if (result == VK_SUCCESS && sdk::created_native != nullptr) *sdk::created_native = *output;
  return result;
}

inline VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto present = reinterpret_cast<PFN_vkQueuePresentKHR>(sdk::Resolve(queue, "vkQueuePresentKHR"));
  if (present == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto armed = std::exchange(sdk::native_present, {});
  if (armed.context == nullptr || info->swapchainCount != 1 || info->pSwapchains[0] != armed.swapchain) {
    return sdk::WithPrivateQueue(queue, [&] { return present(queue, info); });
  }
  auto native_info = *info;
  native_info.pNext = armed.extensions;
  const auto result = sdk::WithPrivateQueue(queue, [&] { return present(queue, &native_info); });
  armed.completed(armed.context, armed.generated, result);
  return result;
}

inline VkResult vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* info, VkFence fence) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(sdk::Resolve(queue, "vkQueueSubmit"));
  if (submit == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  if (count != 1 || info->commandBufferCount != 1
      || info->pCommandBuffers[0] != sdk::generation_commands
      || sdk::generation_dependency.semaphore == VK_NULL_HANDLE) {
    return sdk::WithPrivateQueue(queue, [&] { return submit(queue, count, info, fence); });
  }
  // FidelityFX 1.1.4 submits the callback's one command buffer with a
  // timeline descriptor and at most six internal waits. Append the GPU fence
  // for this exact generated image, not to unrelated base or SDK submissions.
  const auto dependency = std::exchange(sdk::generation_dependency, {});
  sdk::generation_commands = VK_NULL_HANDLE;
  auto request = *info;
  std::array<VkSemaphore, 8> waits{};
  std::array<VkPipelineStageFlags, 8> stages{};
  std::array<uint64_t, 8> values{};
  if (request.waitSemaphoreCount >= waits.size()) return VK_ERROR_INITIALIZATION_FAILED;
  VkTimelineSemaphoreSubmitInfo timeline{.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
  if (request.pNext != nullptr) {
    const auto* original = static_cast<const VkTimelineSemaphoreSubmitInfo*>(request.pNext);
    if (original->sType != VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) return VK_ERROR_INITIALIZATION_FAILED;
    timeline = *original;
    std::copy_n(original->pWaitSemaphoreValues, request.waitSemaphoreCount, values.begin());
  }
  std::copy_n(request.pWaitSemaphores, request.waitSemaphoreCount, waits.begin());
  std::copy_n(request.pWaitDstStageMask, request.waitSemaphoreCount, stages.begin());
  waits[request.waitSemaphoreCount] = dependency.semaphore;
  values[request.waitSemaphoreCount] = dependency.value;
  stages[request.waitSemaphoreCount] = VK_PIPELINE_STAGE_TRANSFER_BIT;
  ++request.waitSemaphoreCount;
  timeline.waitSemaphoreValueCount = request.waitSemaphoreCount;
  timeline.pWaitSemaphoreValues = values.data();
  request.pNext = &timeline;
  request.pWaitSemaphores = waits.data();
  request.pWaitDstStageMask = stages.data();
  return sdk::WithPrivateQueue(queue, [&] { return submit(queue, count, &request, fence); });
}

inline VkResult vkQueueWaitIdle(VkQueue queue) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto wait = reinterpret_cast<PFN_vkQueueWaitIdle>(sdk::Resolve(queue, "vkQueueWaitIdle"));
  return wait != nullptr ? sdk::WithPrivateQueue(queue, [&] { return wait(queue); }) : VK_ERROR_INITIALIZATION_FAILED;
}

inline VkResult vkCreateImage(VkDevice device, const VkImageCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkImage* output) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto create = reinterpret_cast<PFN_vkCreateImage>(sdk::Resolve(device, "vkCreateImage"));
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto* swapchain = sdk::original_creation;
  if (swapchain == nullptr || info->format != swapchain->imageFormat) {
    return create(device, info, allocator, output);
  }
  auto replacement = *info;
  if (!sdk::original_storage_supported) {
    // Pure FI is produced in D3D12; Vulkan imports it by transfer. No shader
    // stores into a Vulkan sRGB view. Keep the exact sRGB sampling contract.
    replacement.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
  }
  VkImageFormatListCreateInfo view_formats{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
  if ((swapchain->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) != 0) {
    replacement.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    for (auto* node = static_cast<const VkBaseInStructure*>(swapchain->pNext); node != nullptr; node = node->pNext) {
      if (node->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) continue;
      view_formats = *reinterpret_cast<const VkImageFormatListCreateInfo*>(node);
      view_formats.pNext = replacement.pNext;
      replacement.pNext = &view_formats;
      break;
    }
  }
  if (swapchain->imageSharingMode == VK_SHARING_MODE_CONCURRENT) {
    replacement.sharingMode = swapchain->imageSharingMode;
    replacement.queueFamilyIndexCount = swapchain->queueFamilyIndexCount;
    replacement.pQueueFamilyIndices = swapchain->pQueueFamilyIndices;
  }
  return create(device, &replacement, allocator, output);
}

#define NEXUS_SDK_NATIVE(name) \
  template <typename First, typename... Rest> \
  inline decltype(auto) name(First first, Rest&&... rest) { \
    const auto function = reinterpret_cast<PFN_##name>( \
        renodx::addons::dlss5::temporal_backend::vulkan::sdk::Resolve(first, #name)); \
    if (function == nullptr) throw std::runtime_error("Pinned Vulkan WSI native dispatch missing: " #name); \
    return function(first, std::forward<Rest>(rest)...); \
  }
NEXUS_SDK_NATIVE(vkAcquireNextImageKHR)
NEXUS_SDK_NATIVE(vkAllocateDescriptorSets)
NEXUS_SDK_NATIVE(vkAllocateMemory)
NEXUS_SDK_NATIVE(vkBeginCommandBuffer)
NEXUS_SDK_NATIVE(vkBindImageMemory)
NEXUS_SDK_NATIVE(vkCmdBeginRenderPass)
NEXUS_SDK_NATIVE(vkCmdBindDescriptorSets)
NEXUS_SDK_NATIVE(vkCmdBindPipeline)
NEXUS_SDK_NATIVE(vkCmdCopyImage)
NEXUS_SDK_NATIVE(vkCmdDraw)
NEXUS_SDK_NATIVE(vkCmdEndRenderPass)
NEXUS_SDK_NATIVE(vkCmdPipelineBarrier)
NEXUS_SDK_NATIVE(vkCmdPushConstants)
NEXUS_SDK_NATIVE(vkCmdSetScissor)
NEXUS_SDK_NATIVE(vkCmdSetViewport)
NEXUS_SDK_NATIVE(vkCreateCommandPool)
NEXUS_SDK_NATIVE(vkCreateDescriptorPool)
NEXUS_SDK_NATIVE(vkCreateDescriptorSetLayout)
NEXUS_SDK_NATIVE(vkCreateFramebuffer)
NEXUS_SDK_NATIVE(vkCreateGraphicsPipelines)
NEXUS_SDK_NATIVE(vkCreateImageView)
NEXUS_SDK_NATIVE(vkCreatePipelineLayout)
NEXUS_SDK_NATIVE(vkCreateRenderPass)
NEXUS_SDK_NATIVE(vkCreateSemaphore)
NEXUS_SDK_NATIVE(vkCreateShaderModule)
NEXUS_SDK_NATIVE(vkDestroyCommandPool)
NEXUS_SDK_NATIVE(vkDestroyDescriptorPool)
NEXUS_SDK_NATIVE(vkDestroyDescriptorSetLayout)
NEXUS_SDK_NATIVE(vkDestroyFramebuffer)
NEXUS_SDK_NATIVE(vkDestroyImage)
NEXUS_SDK_NATIVE(vkDestroyImageView)
NEXUS_SDK_NATIVE(vkDestroyPipeline)
NEXUS_SDK_NATIVE(vkDestroyPipelineLayout)
NEXUS_SDK_NATIVE(vkDestroyRenderPass)
NEXUS_SDK_NATIVE(vkDestroySemaphore)
NEXUS_SDK_NATIVE(vkDestroyShaderModule)
NEXUS_SDK_NATIVE(vkDestroySwapchainKHR)
NEXUS_SDK_NATIVE(vkDeviceWaitIdle)
NEXUS_SDK_NATIVE(vkEndCommandBuffer)
NEXUS_SDK_NATIVE(vkFreeDescriptorSets)
NEXUS_SDK_NATIVE(vkFreeMemory)
NEXUS_SDK_NATIVE(vkGetImageMemoryRequirements)
NEXUS_SDK_NATIVE(vkGetPhysicalDeviceMemoryProperties)
NEXUS_SDK_NATIVE(vkGetPhysicalDeviceQueueFamilyProperties)
NEXUS_SDK_NATIVE(vkGetPhysicalDeviceSurfaceSupportKHR)
NEXUS_SDK_NATIVE(vkGetSemaphoreCounterValue)
NEXUS_SDK_NATIVE(vkGetSwapchainImagesKHR)
NEXUS_SDK_NATIVE(vkResetCommandBuffer)
NEXUS_SDK_NATIVE(vkResetCommandPool)
NEXUS_SDK_NATIVE(vkUpdateDescriptorSets)
NEXUS_SDK_NATIVE(vkWaitSemaphores)
#undef NEXUS_SDK_NATIVE
