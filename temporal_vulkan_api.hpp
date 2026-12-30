/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::vulkan {

inline constexpr uint32_t ABI_VERSION = 1;

struct Device {
  uint32_t abi_version = ABI_VERSION;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkGetInstanceProcAddr instance_proc = nullptr;
  PFN_vkGetDeviceProcAddr device_proc = nullptr;
  VkQueue game_queue = VK_NULL_HANDLE;
  VkQueue present_queue = VK_NULL_HANDLE;
  VkQueue acquire_queue = VK_NULL_HANDLE;
  uint32_t queue_family = UINT32_MAX;
};

struct Window {
  VkDevice device = VK_NULL_HANDLE;
  VkSwapchainKHR native = VK_NULL_HANDLE;
  uint64_t generation = 0;
};

struct Source {
  Window window;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkImage color = VK_NULL_HANDLE;
  VkImageView color_view = VK_NULL_HANDLE;
  VkImageLayout layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  VkExtent2D extent{};
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  uint64_t source_epoch = 0;
  uint64_t source_sequence = 0;
  int64_t observed_ns = 0;
  bool reset = false;
  float minimum_luminance = 0.f;
  float maximum_luminance = 1000.f;
  VkRect2D visible{};
  int64_t media_base_due_qpc = 0, media_middle_due_qpc = 0;
  uintptr_t media_clock = 0;
  bool media_identified = false;
};

struct Guides {
  VkImage motion = VK_NULL_HANDLE;
  VkImageView motion_view = VK_NULL_HANDLE;
  VkImage depth = VK_NULL_HANDLE;
  VkImageView depth_view = VK_NULL_HANDLE;
  VkImage confidence = VK_NULL_HANDLE;
  VkImageView confidence_view = VK_NULL_HANDLE;
  VkExtent2D extent{};
  VkImageLayout motion_layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageLayout depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
  uint64_t source_epoch = 0, source_sequence = 0;
  bool motion_ready = false, depth_ready = false;
};

// The companion owns the SDK proxy. Callers and ReShade only see the real
// driver swapchain identity. Generation records against the provided images.
struct SdkDependency {
  VkSemaphore semaphore = VK_NULL_HANDLE;
  uint64_t value = 0;
};
using SdkGenerate = bool (*)(void*, VkCommandBuffer, VkImage, VkImage, uint64_t, bool, SdkDependency*) noexcept;
struct SdkConfiguration {
  uint64_t backend_sequence = 0;
  VkExtent2D extent{};
  bool enabled = false;
  SdkGenerate generate = nullptr;
  void* context = nullptr;
};
struct SdkPresentCounts {
  uint64_t base = 0, generated = 0;
  VkResult native_result = VK_SUCCESS;
};
struct SdkApi {
  uint32_t abi_version = ABI_VERSION;
  VkResult (*create)(const Device*, const VkSwapchainCreateInfoKHR*, const VkAllocationCallbacks*, void**, VkSwapchainKHR*) noexcept = nullptr;
  void (*destroy)(void*) noexcept = nullptr;
  VkResult (*images)(void*, uint32_t*, VkImage*) noexcept = nullptr;
  VkResult (*acquire)(void*, uint64_t, VkSemaphore, VkFence, uint32_t*) noexcept = nullptr;
  VkResult (*present)(void*, VkQueue, const VkPresentInfoKHR*, const SdkConfiguration*) noexcept = nullptr;
  void (*hdr)(void*, const VkHdrMetadataEXT*) noexcept = nullptr;
  bool (*wait)(void*) noexcept = nullptr;
  void (*counts)(void*, SdkPresentCounts*) noexcept = nullptr;
  void (*release_device)(VkDevice) noexcept = nullptr;
};
using QuerySdkApi = bool (*)(SdkApi*) noexcept;

// Optional diagnostics are recorded only against the SDK's actual physical
// output, after its final composition and before native WSI delivery.
struct PhysicalDiagnosticObserver {
  void* (*record)(const Device*, VkSwapchainKHR, VkQueue, VkImage, VkFormat, VkExtent2D,
                  VkColorSpaceKHR, VkCommandBuffer*, SdkDependency*) noexcept;
  void (*retire)(void*, bool) noexcept;
};
using SetPhysicalDiagnosticObserver = void (*)(const PhysicalDiagnosticObserver*) noexcept;

// Registration copies the function table. Calls remain within the registered
// module lifetime; returning false leaves the original WSI call untouched.
struct Services {
  uint32_t abi_version = ABI_VERSION;
  void* context = nullptr;
  void (*device_created)(void*, const Device*) noexcept = nullptr;
  void (*device_destroyed)(void*, VkDevice) noexcept = nullptr;
  bool (*create)(void*, const Device*, const VkSwapchainCreateInfoKHR*,
      const VkAllocationCallbacks*, VkSwapchainKHR*, VkResult*) noexcept = nullptr;
  bool (*destroy)(void*, VkDevice, VkSwapchainKHR, const VkAllocationCallbacks*) noexcept = nullptr;
  bool (*images)(void*, VkDevice, VkSwapchainKHR, uint32_t*, VkImage*, VkResult*) noexcept = nullptr;
  bool (*acquire)(void*, VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t*, VkResult*) noexcept = nullptr;
  bool (*acquire2)(void*, VkDevice, const VkAcquireNextImageInfoKHR*, uint32_t*, VkResult*) noexcept = nullptr;
  bool (*present)(void*, VkQueue, const VkPresentInfoKHR*, VkResult*) noexcept = nullptr;
  bool (*hdr)(void*, VkDevice, uint32_t, const VkSwapchainKHR*, const VkHdrMetadataEXT*) noexcept = nullptr;
  bool (*wait_present2)(void*, VkDevice, VkSwapchainKHR, const VkPresentWait2InfoKHR*, VkResult*) noexcept = nullptr;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
