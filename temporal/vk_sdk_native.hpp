/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
// Forced only into the pinned SDK WSI translation units. Every Vulkan call
// resolves below the host, including calls made from SDK presentation threads.
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <atomic>
#include <array>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>
#include "../temporal_vulkan_api.hpp"
#include "ffx_output_limit.hpp"
#include "vk_completion.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan::sdk {
struct QueueBinding {
  VkDevice device = VK_NULL_HANDLE;
  std::shared_ptr<std::shared_mutex> private_calls;
};

// FidelityFX 1.1.4 has one scheduled present slot. Its presenter takes the
// slot before touching the physical image, even when native acquisition fails.
class PresentHandoff {
 public:
  VkResult Await(uint64_t source) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return taken_ >= source || acquire_failure_ != VK_SUCCESS || terminal_ != VK_SUCCESS; });
    if (terminal_ != VK_SUCCESS) return terminal_;
    return (taken_ >= source ? VK_SUCCESS : acquire_failure_);
  }

  void Taken(uint64_t source) {
    std::scoped_lock lock(mutex_);
    taken_ = (std::max)(taken_, source);
    acquire_failure_ = VK_SUCCESS;
    changed_.notify_all();
  }

  void AcquireFailed(VkResult result) {
    std::scoped_lock lock(mutex_);
    if (result < 0) terminal_ = result;
    else acquire_failure_ = result;
    changed_.notify_all();
  }

  void Stop(VkResult result) {
    std::scoped_lock lock(mutex_);
    terminal_ = result;
    changed_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  uint64_t taken_ = 0;
  VkResult acquire_failure_ = VK_SUCCESS;
  VkResult terminal_ = VK_SUCCESS;
};

using PhysicalLimit = ffx_pacing::PhysicalOutputLimit;

inline std::atomic<const PhysicalDiagnosticObserver*> physical_diagnostic_observer{nullptr};

struct WindowWork {
  Device device;
  VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{};
  QueueReceipts receipts;
  PhysicalBinaryWait present_wait;
  PhysicalLimit output_limit;
  PresentHandoff present_handoff;
  HANDLE sdk_present_event = nullptr;

  explicit WindowWork(const Device& device)
      : device(device), receipts{.device = device.device, .proc = device.device_proc},
        present_wait{.device = device.device, .proc = device.device_proc} {}
};

inline thread_local WindowWork* active_window_work = nullptr;
inline thread_local bool* sdk_source_published = nullptr;

struct WindowWorkScope {
  WindowWork* previous = nullptr;
  explicit WindowWorkScope(WindowWork* owner) : previous(std::exchange(active_window_work, owner)) {}
  ~WindowWorkScope() { active_window_work = previous; }
};

struct Registry {
  std::shared_mutex mutex;
  std::unordered_map<VkDevice, Device> devices;
  std::unordered_map<VkQueue, QueueBinding> queues;
  std::unordered_map<VkCommandBuffer, VkDevice> commands;
  std::unordered_map<VkSwapchainKHR, std::shared_ptr<WindowWork>> windows;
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
  WindowWork* owner = nullptr;
  VkCommandBuffer composition = VK_NULL_HANDLE;
  VkImage physical_image = VK_NULL_HANDLE;
  VkQueue composition_queue = VK_NULL_HANDLE;
  PhysicalLimit::Turn turn;
};
inline thread_local NativePresentHook native_present;
inline thread_local PhysicalLimit::Turn* synchronous_present_turn = nullptr;
inline thread_local VkCommandBuffer generation_commands = VK_NULL_HANDLE;
inline thread_local SdkDependency generation_dependency;

inline void RegisterWindow(VkSwapchainKHR swapchain, const std::shared_ptr<WindowWork>& work) {
  std::unique_lock lock(registry.mutex);
  registry.windows[swapchain] = work;
}

inline void UnregisterWindow(VkSwapchainKHR swapchain) {
  std::unique_lock lock(registry.mutex);
  registry.windows.erase(swapchain);
}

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
// Vulkan 1.1 devices can expose the timeline commands only through the
// enabled KHR extension, even when the physical device supports Vulkan 1.2.
inline PFN_vkVoidFunction ResolvePromoted(VkDevice device, PFN_vkGetDeviceProcAddr proc,
    const char* core_name, const char* extension_name) {
  if (proc == nullptr) return nullptr;
  const auto core = proc(device, core_name);
  return (core != nullptr || extension_name == nullptr ? core : proc(device, extension_name));
}

inline PFN_vkVoidFunction Resolve(VkDevice device, const char* name, const char* extension_name = nullptr) {
  std::shared_lock lock(registry.mutex);
  const auto found = registry.devices.find(device);
  if (found == registry.devices.end()) return nullptr;
  return ResolvePromoted(device, found->second.device_proc, name, extension_name);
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

inline VkResult vkAcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
    VkSemaphore semaphore, VkFence fence, uint32_t* index) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto acquire = reinterpret_cast<PFN_vkAcquireNextImageKHR>(sdk::Resolve(device, "vkAcquireNextImageKHR"));
  const auto result = (acquire != nullptr ? acquire(device, swapchain, timeout, semaphore, fence, index)
                                         : VK_ERROR_INITIALIZATION_FAILED);
  if (sdk::active_window_work == nullptr && result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
    std::shared_lock lock(sdk::registry.mutex);
    if (const auto found = sdk::registry.windows.find(swapchain); found != sdk::registry.windows.end()) {
      found->second->present_handoff.AcquireFailed(result);
    }
  }
  return result;
}

inline VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto present = reinterpret_cast<PFN_vkQueuePresentKHR>(sdk::Resolve(queue, "vkQueuePresentKHR"));
  if (present == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  auto armed = std::exchange(sdk::native_present, {});
  auto native_info = *info;
  const bool matched = armed.context != nullptr && info->swapchainCount == 1 && info->pSwapchains[0] == armed.swapchain;
  std::shared_ptr<sdk::WindowWork> owner;
  if (info->swapchainCount == 1) {
    std::shared_lock lock(sdk::registry.mutex);
    if (const auto found = sdk::registry.windows.find(info->pSwapchains[0]); found != sdk::registry.windows.end()) {
      owner = found->second;
    }
  }
  if (matched) {
    native_info.pNext = armed.extensions;
  }
  VkResult result = VK_SUCCESS;
  VkCommandBuffer diagnostic_commands = VK_NULL_HANDLE;
  renodx::addons::dlss5::temporal_backend::vulkan::SdkDependency diagnostic_dependency{};
  void* diagnostic = nullptr;
  const auto diagnostic_observer = sdk::physical_diagnostic_observer.load(std::memory_order_acquire);
  // The existing SDK physical wait orders its real final image. With no
  // semaphore, the recorded Compose submission must be on this same queue.
  if (diagnostic_observer && matched && owner && armed.physical_image
      && (native_info.waitSemaphoreCount != 0 || armed.composition_queue == queue)) {
    diagnostic = diagnostic_observer->record(&owner->device, armed.swapchain, queue, armed.physical_image,
        owner->format, owner->extent, owner->color_space, &diagnostic_commands, &diagnostic_dependency);
  }
  if (owner != nullptr && (native_info.waitSemaphoreCount != 0 || diagnostic_commands != VK_NULL_HANDLE)) {
    const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(sdk::Resolve(queue, "vkQueueSubmit"));
    if (submit == nullptr) {
      if (diagnostic) diagnostic_observer->retire(diagnostic, false);
      return VK_ERROR_INITIALIZATION_FAILED;
    }
    // These are the SDK's physical rendering binaries. Its game-facing waits
    // have already been consumed by the owner's own submitted work.
    result = owner->present_wait.Consume(native_info, [&](const VkSubmitInfo* commands, VkFence fence) {
      return sdk::WithPrivateQueue(queue, [&] { return submit(queue, 1, commands, fence); });
    }, diagnostic_commands, diagnostic_dependency.semaphore, diagnostic_dependency.value);
    native_info.waitSemaphoreCount = 0;
    native_info.pWaitSemaphores = nullptr;
  }
  if (result == VK_SUCCESS) {
    sdk::PhysicalLimit::Turn turn;
    if (owner != nullptr) {
      if (sdk::active_window_work == owner.get() && sdk::synchronous_present_turn != nullptr) {
        turn = std::move(*sdk::synchronous_present_turn);
      } else if (matched && armed.owner == owner.get()) {
        turn = std::move(armed.turn);
      }
      if (!turn.writer.owns_lock()) {
        turn = owner->output_limit.BeforePresent();
      }
    }
    sdk::PhysicalLimit::Clock::time_point called_at;
    result = sdk::WithPrivateQueue(queue, [&] {
      if (turn.writer.owns_lock()) {
        called_at = sdk::PhysicalLimit::Clock::now();
      }
      return present(queue, &native_info);
    });
    if (owner != nullptr && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
      owner->output_limit.Accepted(turn, called_at);
    }
  }
  if (owner != nullptr && result < 0) owner->present_handoff.Stop(result);
  if (matched) {
    armed.completed(armed.context, armed.generated, result);
  }
  if (diagnostic) diagnostic_observer->retire(diagnostic, result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR);
  return result;
}

inline VkResult vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* info, VkFence fence) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(sdk::Resolve(queue, "vkQueueSubmit"));
  if (submit == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto native_submit = [&](const VkSubmitInfo* request) {
    auto* window = sdk::active_window_work;
    if (window == nullptr) {
      window = sdk::native_present.owner;
    }
    if (window == nullptr) {
      return sdk::WithPrivateQueue(queue, [&] { return submit(queue, count, request, fence); });
    }
    if (fence != VK_NULL_HANDLE) {
      const auto accepted = sdk::WithPrivateQueue(queue, [&] { return submit(queue, count, request, fence); });
      if (accepted != VK_SUCCESS) return accepted;
      return window->receipts.Submit([&](VkFence completion) {
        return sdk::WithPrivateQueue(queue, [&] { return submit(queue, 0, nullptr, completion); });
      });
    }
    return window->receipts.Submit([&](VkFence completion) {
      return sdk::WithPrivateQueue(queue, [&] { return submit(queue, count, request, completion); });
    });
  };
  const auto submit_and_prepare_present = [&](const VkSubmitInfo* request) {
    const auto result = native_submit(request);
    auto& armed = sdk::native_present;
    if (result == VK_ERROR_DEVICE_LOST) {
      if (auto* window = (sdk::active_window_work != nullptr ? sdk::active_window_work : armed.owner); window != nullptr) {
        window->present_handoff.Stop(result);
      }
    }
    if (result == VK_SUCCESS && armed.owner != nullptr && armed.composition != VK_NULL_HANDLE
        && count == 1 && request->commandBufferCount == 1 && request->pCommandBuffers[0] == armed.composition) {
      armed.composition_queue = queue;
      if (sdk::active_window_work == nullptr) {
        // The presenter just submitted this image and has yet to enter the
        // SDK's swapchain critical section around vkQueuePresentKHR.
        armed.turn = armed.owner->output_limit.BeforePresent();
      }
    }
    return result;
  };
  if (count != 1 || info->commandBufferCount != 1
      || info->pCommandBuffers[0] != sdk::generation_commands
      || sdk::generation_dependency.semaphore == VK_NULL_HANDLE) {
    return submit_and_prepare_present(info);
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
  return submit_and_prepare_present(&request);
}

inline VkResult vkQueueWaitIdle(VkQueue queue) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  // Fixed FFX calls this only after its own window's real timeline waits.
  // The operation that follows those waits belongs to that window too.
  if (auto* window = sdk::active_window_work; window != nullptr) return window->receipts.Wait();
  static_cast<void>(queue);
  return VK_ERROR_INITIALIZATION_FAILED;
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

inline VkResult vkDeviceWaitIdle(VkDevice device) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  if (auto* window = sdk::active_window_work; window != nullptr) return window->receipts.Wait();
  static_cast<void>(device);
  return VK_ERROR_INITIALIZATION_FAILED;
}

inline void vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* allocator) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  if (auto* window = sdk::active_window_work; window != nullptr) {
    // The vendor joins this owner's presenter before releasing its physical
    // chain. Drain possessions added since its earlier timeline wait as well.
    window->receipts.Wait();
  }
  const auto destroy = reinterpret_cast<PFN_vkDestroySwapchainKHR>(sdk::Resolve(device, "vkDestroySwapchainKHR"));
  destroy(device, swapchain, allocator);
}

#define NEXUS_SDK_NATIVE(name) \
  template <typename First, typename... Rest> \
  inline decltype(auto) name(First first, Rest&&... rest) { \
    const auto function = reinterpret_cast<PFN_##name>( \
        renodx::addons::dlss5::temporal_backend::vulkan::sdk::Resolve(first, #name)); \
    if (function == nullptr) throw std::runtime_error("Pinned Vulkan WSI native dispatch missing: " #name); \
    return function(first, std::forward<Rest>(rest)...); \
  }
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
NEXUS_SDK_NATIVE(vkEndCommandBuffer)
NEXUS_SDK_NATIVE(vkFreeDescriptorSets)
NEXUS_SDK_NATIVE(vkFreeMemory)
NEXUS_SDK_NATIVE(vkGetImageMemoryRequirements)
NEXUS_SDK_NATIVE(vkGetPhysicalDeviceMemoryProperties)
NEXUS_SDK_NATIVE(vkGetPhysicalDeviceQueueFamilyProperties)
NEXUS_SDK_NATIVE(vkGetPhysicalDeviceSurfaceSupportKHR)
NEXUS_SDK_NATIVE(vkGetSwapchainImagesKHR)
NEXUS_SDK_NATIVE(vkResetCommandBuffer)
NEXUS_SDK_NATIVE(vkResetCommandPool)
NEXUS_SDK_NATIVE(vkUpdateDescriptorSets)
#undef NEXUS_SDK_NATIVE

inline VkResult vkGetSemaphoreCounterValue(VkDevice device, VkSemaphore semaphore, uint64_t* value) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto query = reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(
      sdk::Resolve(device, "vkGetSemaphoreCounterValue", "vkGetSemaphoreCounterValueKHR"));
  return (query != nullptr ? query(device, semaphore, value) : VK_ERROR_EXTENSION_NOT_PRESENT);
}

inline VkResult vkWaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo* info, uint64_t timeout) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto wait = reinterpret_cast<PFN_vkWaitSemaphores>(
      sdk::Resolve(device, "vkWaitSemaphores", "vkWaitSemaphoresKHR"));
  return (wait != nullptr ? wait(device, info, timeout) : VK_ERROR_EXTENSION_NOT_PRESENT);
}

// The pinned WSI publishes scheduledInterpolations by signalling this event.
// Its proxy result can instead describe an earlier physical Present.
inline HANDLE NexusFfxCreateEvent(LPSECURITY_ATTRIBUTES attributes, BOOL manual_reset, BOOL initial_state, LPCTSTR name) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  if (sdk::active_window_work == nullptr || sdk::created_native == nullptr || name == nullptr) {
    return ::CreateEvent(attributes, manual_reset, initial_state, name);
  }
  const std::basic_string_view event_name(name);
  const bool present_event = event_name == TEXT("PresentEvent");
  // FidelityFX owns these handles per swapchain. A fixed Win32 name would
  // let an unrelated swapchain consume the auto-reset signal.
  const bool private_event = present_event || event_name == TEXT("InterpolationEvent") || event_name == TEXT("PacerEvent");
  const auto event = ::CreateEvent(attributes, manual_reset, initial_state, private_event ? nullptr : name);
  if (present_event) {
    sdk::active_window_work->sdk_present_event = event;
  }
  return event;
}

inline BOOL NexusFfxSetEvent(HANDLE event) {
  namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
  const auto result = ::SetEvent(event);
  if (sdk::sdk_source_published != nullptr && sdk::active_window_work != nullptr
      && event == sdk::active_window_work->sdk_present_event) {
    *sdk::sdk_source_published = (result != FALSE);
  }
  return result;
}

#undef CreateEvent
#define CreateEvent(...) NexusFfxCreateEvent(__VA_ARGS__)
#define SetEvent(...) NexusFfxSetEvent(__VA_ARGS__)
