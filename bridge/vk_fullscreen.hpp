/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#pragma once

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <new>
#include <memory>

#if !defined(NR_NEXUS_VK_FULLSCREEN_LAYER) && !defined(NR_NEXUS_VK_WSI_LAYER)
#include "vulkan_wsi/client.hpp"
#if __has_include(<include/reshade_api.hpp>)
#include <include/reshade_api.hpp>
#else
#include <reshade_api.hpp>
#endif
#endif

namespace renodx::addons::dlss5::bridge {

// The active layer owns one policy pair per VkDevice and one receipt per
// swapchain generation. Neither layer retains an add-on callback.
class VulkanFullscreen {
#ifndef NR_NEXUS_VK_WSI_LAYER
  static constexpr GUID POLICY_KEY{0x5fc8dede, 0x4bf3, 0x4f65, {0x87, 0x73, 0x42, 0x20, 0x2a, 0x87, 0x76, 0x66}};
  // Old patched hosts reduce every nonzero policy to Force. This version
  // marker is published only by hosts preserving the Auto/Force distinction.
  static constexpr GUID AUTO_KEY{0xd71d39d3, 0x4a23, 0x4412, {0x95, 0x3b, 0x37, 0xe6, 0x81, 0xa5, 0x03, 0x97}};
  static constexpr GUID STATUS_KEY{0x90d42704, 0xf15d, 0x475e, {0xa4, 0xe2, 0xe4, 0xbb, 0x84, 0xfe, 0x2b, 0xa6}};

  struct alignas(8) Policy {
    volatile LONG64 owners[2]{};
  };
  struct alignas(8) Receipt {
    volatile LONG64 value = 0;
    volatile LONG notices = 0;
  };

  template <typename T, typename Object>
  static T* Lookup(Object* object, const GUID& key) noexcept {
    uint64_t address = 0;
    if (object) object->get_private_data(reinterpret_cast<const uint8_t*>(&key), &address);
    return reinterpret_cast<T*>(static_cast<uintptr_t>(address));
  }

  static uint64_t Load(volatile LONG64* slot) noexcept {
    return static_cast<uint64_t>(InterlockedCompareExchange64(slot, 0, 0));
  }
#endif

 public:
  struct Status {
    bool available = false;
    bool intent = false;
    bool applied = false;
    bool acquired = false;
    bool blocked = false;
    int32_t result = 0;
    uint32_t requested = 0;
    uint32_t effective = 0;
  };

#ifndef NR_NEXUS_VK_WSI_LAYER
  // 0 follows, 1 forces borderless, 2 handles explicit acquisition only. Call only for a live device,
  // including clearing one's own slot before unload. Win32 user handles
  // have 32 significant bits on x64.
  static bool SetPolicy(reshade::api::device* device, bool bridge, uint32_t mode,
                        HWND target = nullptr) noexcept {
    if (!device || device->get_api() != reshade::api::device_api::vulkan || mode > 2) return false;
    auto* settings = Lookup<Policy>(device, POLICY_KEY);
#ifndef NR_NEXUS_VK_FULLSCREEN_LAYER
    if (!settings) {
      const auto query = vulkan_wsi::Resolve();
      if (!query) return false;
      vulkan_wsi::Request request{.action = vulkan_wsi::Request::Action::POLICY, .window = HandleToULong(target),
                                  .device = device->get_native(), .frontend = bridge, .mode = mode};
      if (query(&request, sizeof(request))) return true;
      if (mode == 2) {
        // An older official WSI rejects mode 2. Release a previous Force
        // policy rather than leaving it applied after a hot switch to Auto.
        request.mode = 0;
        query(&request, sizeof(request));
      }
      return false;
    }
#endif
    if (!settings) return false;
    if (mode == 2 && !Lookup<Policy>(device, AUTO_KEY)) {
      InterlockedExchange64(&settings->owners[bridge], 0);
      return false;
    }
    const uint64_t value = mode ? mode | (uint64_t{HandleToULong(target)} << 32) : 0;
    InterlockedExchange64(&settings->owners[bridge], static_cast<LONG64>(value));
    return true;
  }

  // An ALLOWED hint does not attest to the display mode. Only a successful
  // native acquire sets 'acquired'. A declined request retains its VkResult.
  static Status Read(reshade::api::swapchain* chain) noexcept {
    auto* receipt = Lookup<Receipt>(chain, STATUS_KEY);
#ifndef NR_NEXUS_VK_FULLSCREEN_LAYER
    if (!receipt && chain && chain->get_device()) {
      using Wsi = vulkan_wsi::Request;
      if (const auto query = vulkan_wsi::Resolve()) {
        auto request = vulkan_wsi::Inspect(chain);
        if (query(&request, sizeof(request)) && (request.flags & Wsi::FSE)) {
          return {true, (request.flags & Wsi::INTENT) != 0, (request.flags & Wsi::APPLIED) != 0,
                  (request.flags & Wsi::ACQUIRED) != 0, (request.flags & Wsi::BLOCKED) != 0,
                  request.result, request.requested, request.effective};
        }
      }
    }
#endif
    if (!receipt) return {};
    const auto value = Load(&receipt->value);
    return {true, (value & 0x10) != 0, (value & 0x20) != 0, (value & 0x40) != 0, (value & 0x80) != 0,
            static_cast<int32_t>(value >> 32), static_cast<uint32_t>(value & 3), static_cast<uint32_t>((value >> 2) & 3)};
  }

#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
  // Called only by the layer at object initialization and destruction.
  // ReShade's GUID map is not synchronized. Never insert or erase entries
  // when changing policy or reporting a native result.
  template <typename T, typename Object>
  static T* Install(Object* object, const GUID& key) noexcept {
    if (!object || Lookup<T>(object, key)) return nullptr;
    auto* storage = new (std::nothrow) T{};
    if (storage) {
#if defined(_CPPUNWIND)
      try {
#endif
        object->set_private_data(reinterpret_cast<const uint8_t*>(&key), reinterpret_cast<uintptr_t>(storage));
#if defined(_CPPUNWIND)
      } catch (...) {
        delete storage;
        return nullptr;
      }
#endif
    }
    return storage;
  }

  template <typename T, typename Object>
  static void Remove(Object* object, const GUID& key) noexcept {
    if (auto* storage = Lookup<T>(object, key)) {
      object->set_private_data(reinterpret_cast<const uint8_t*>(&key), 0);
      delete storage;
    }
  }

  static void InitDevice(reshade::api::device* device, const VkDeviceCreateInfo& info, bool commands) noexcept {
    if (!commands) return;
    for (uint32_t i = 0; i < info.enabledExtensionCount; ++i) {
      if (std::strcmp(info.ppEnabledExtensionNames[i], VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME) == 0) {
        if (auto* settings = Install<Policy>(device, POLICY_KEY)) {
#if defined(_CPPUNWIND)
          try {
#endif
            device->set_private_data(reinterpret_cast<const uint8_t*>(&AUTO_KEY), reinterpret_cast<uintptr_t>(settings));
#if defined(_CPPUNWIND)
          } catch (...) {}  // Legacy modes remain available when the marker cannot be stored.
#endif
        }
        return;
      }
    }
  }
  static void DestroyDevice(reshade::api::device* device) noexcept {
    if (Lookup<Policy>(device, AUTO_KEY)) device->set_private_data(reinterpret_cast<const uint8_t*>(&AUTO_KEY), 0);
    Remove<Policy>(device, POLICY_KEY);
  }

  static uint32_t PolicyFor(reshade::api::device* device, HWND window) noexcept {
    auto* settings = Lookup<Policy>(device, POLICY_KEY);
    if (!settings || !window) return 0;
    for (int owner = 1; owner >= 0; --owner) {
      const auto value = Load(&settings->owners[owner]);
      const auto target = static_cast<uint32_t>(value >> 32);
      if (!value || (target && target != HandleToULong(window))) continue;
      return static_cast<uint32_t>(value);
    }
    return 0;
  }

  static uint32_t Mode(reshade::api::device* device, HWND window) noexcept {
    const auto mode = PolicyFor(device, window);
    DWORD pid = 0;
    if (!mode || !GetWindowThreadProcessId(window, &pid) || pid != GetCurrentProcessId()
        || GetAncestor(window, GA_ROOT) != window || (GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD)
        || (GetWindowLongPtrW(window, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return 0;
    return mode;
  }
#endif
#endif

#if defined(NR_NEXUS_VK_FULLSCREEN_LAYER) || defined(NR_NEXUS_VK_WSI_LAYER)

  // Only the fixed, typed nodes below can be copied safely. Do not guess the
  // length of unknown extensions or overwrite application-owned pNext nodes.
  struct Request {
    VkSurfaceFullScreenExclusiveInfoEXT fullscreen{};
    VkSurfaceFullScreenExclusiveWin32InfoEXT monitor{};
    VkImageFormatListCreateInfo formats{};
    VkDeviceGroupSwapchainCreateInfoKHR group{};
    VkSwapchainPresentModesCreateInfoKHR modes{};
    VkSwapchainPresentScalingCreateInfoKHR scaling{};
#ifdef NR_NEXUS_VK_WSI_LAYER
    VkSwapchainLatencyCreateInfoNV latency{};
#endif
    uint32_t mode = 0;
    bool known = true;
    Status status{};

    template <typename T>
    void* Copy(T& node, const VkBaseInStructure* input) {
      if (node.sType != 0) {
        known = false;
        return nullptr;
      }
      node = *reinterpret_cast<const T*>(input);
      node.pNext = Clone(input->pNext);
      return &node;
    }

    void* Clone(const VkBaseInStructure* input) {
      if (!input) return nullptr;
      switch (input->sType) {
        case VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT: return Copy(fullscreen, input);
        case VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT: return Copy(monitor, input);
        case VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO: return Copy(formats, input);
        case VK_STRUCTURE_TYPE_DEVICE_GROUP_SWAPCHAIN_CREATE_INFO_KHR: return Copy(group, input);
        case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR: return Copy(modes, input);
        case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_KHR: return Copy(scaling, input);
#ifdef NR_NEXUS_VK_WSI_LAYER
        case VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV: return Copy(latency, input);
#endif
        default:
          known = false;
          return nullptr;
      }
    }

    void Prepare(VkSwapchainCreateInfoKHR& info, uint32_t policy) {
      mode = policy;
      if (info.flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) return;
      void* copy = Clone(static_cast<const VkBaseInStructure*>(info.pNext));
      if (!known) return;
      if (mode == 1) info.pNext = copy;
      status.requested = status.effective = fullscreen.fullScreenExclusive;
      status.intent = status.requested == VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT
          || status.requested == VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
    }

    // Changing a fullscreen hint can change the capabilities and legal
    // present modes. Keep the game's original choice on any uncertainty.
    template <typename Dispatch>
    bool Compatible(const Dispatch& next, VkPhysicalDevice physical, VkDevice device,
                    const VkSwapchainCreateInfoKHR& info) const {
      if (!next.GetPhysicalDeviceSurfaceCapabilities2KHR || !next.GetPhysicalDeviceSurfaceFormats2KHR
          || !next.GetPhysicalDeviceSurfacePresentModes2EXT) return false;
      const VkSurfaceFullScreenExclusiveInfoEXT hint{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
          nullptr, VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT};
      const VkPhysicalDeviceSurfaceInfo2KHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, &hint, info.surface};
      VkSurfaceCapabilities2KHR caps{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, nullptr, {}};
      if (next.GetPhysicalDeviceSurfaceCapabilities2KHR(physical, &query, &caps) != VK_SUCCESS) return false;
      const auto& c = caps.surfaceCapabilities;
      const auto size = info.imageExtent;
      if (info.minImageCount < c.minImageCount || (c.maxImageCount && info.minImageCount > c.maxImageCount)
          || size.width < c.minImageExtent.width || size.width > c.maxImageExtent.width
          || size.height < c.minImageExtent.height || size.height > c.maxImageExtent.height
          || (c.currentExtent.width != UINT32_MAX
              && (size.width != c.currentExtent.width || size.height != c.currentExtent.height))
          || info.imageArrayLayers > c.maxImageArrayLayers || (info.imageUsage & ~c.supportedUsageFlags)
          || !(info.preTransform & c.supportedTransforms) || !(info.compositeAlpha & c.supportedCompositeAlpha)) return false;
      if (group.sType) {
        VkDeviceGroupPresentModeFlagsKHR supported = 0;
        if (!next.GetDeviceGroupSurfacePresentModes2EXT
            || next.GetDeviceGroupSurfacePresentModes2EXT(device, &query, &supported) != VK_SUCCESS
            || (group.modes & ~supported)) return false;
      }
      uint32_t count = 0;
      if (next.GetPhysicalDeviceSurfacePresentModes2EXT(physical, &query, &count, nullptr) != VK_SUCCESS || !count) return false;
      std::unique_ptr<VkPresentModeKHR[]> present_modes(new (std::nothrow) VkPresentModeKHR[count]);
      if (!present_modes || next.GetPhysicalDeviceSurfacePresentModes2EXT(physical, &query, &count, present_modes.get()) != VK_SUCCESS) return false;
      const auto supports = [&](VkPresentModeKHR value) {
        for (uint32_t i = 0; i < count; ++i) {
          if (present_modes[i] == value) return true;
        }
        return false;
      };
      if (!supports(info.presentMode)) return false;
      for (uint32_t i = 0; i < modes.presentModeCount; ++i) {
        if (!supports(modes.pPresentModes[i])) return false;
      }
      if (modes.sType || scaling.sType) {
        // VUID-07763 additionally requires a set compatible with the initial
        // mode. Merely enumerating the surface modes is insufficient.
        VkSurfacePresentModeKHR initial{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR, nullptr, info.presentMode};
        auto conditional = hint;
        conditional.pNext = &initial;
        auto surface = query;
        surface.pNext = &conditional;
        VkSurfacePresentScalingCapabilitiesKHR limits{};
        limits.sType = VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR;
        VkSurfacePresentModeCompatibilityKHR compatible{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR,
            scaling.sType ? &limits : nullptr, count, present_modes.get()};
        caps.pNext = &compatible;
        if (next.GetPhysicalDeviceSurfaceCapabilities2KHR(physical, &surface, &caps) != VK_SUCCESS
            || compatible.presentModeCount > count || (scaling.scalingBehavior & ~limits.supportedPresentScaling)
            || (scaling.presentGravityX & ~limits.supportedPresentGravityX)
            || (scaling.presentGravityY & ~limits.supportedPresentGravityY)) return false;
        count = compatible.presentModeCount;
        for (uint32_t i = 0; i < modes.presentModeCount; ++i) {
          if (!supports(modes.pPresentModes[i])) return false;
        }
      }
      count = 0;
      if (next.GetPhysicalDeviceSurfaceFormats2KHR(physical, &query, &count, nullptr) != VK_SUCCESS || !count) return false;
      std::unique_ptr<VkSurfaceFormat2KHR[]> surface_formats(new (std::nothrow) VkSurfaceFormat2KHR[count]{});
      if (!surface_formats) return false;
      for (uint32_t i = 0; i < count; ++i) surface_formats[i].sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR;
      if (next.GetPhysicalDeviceSurfaceFormats2KHR(physical, &query, &count, surface_formats.get()) != VK_SUCCESS) return false;
      for (uint32_t i = 0; i < count; ++i) {
        const auto& format = surface_formats[i].surfaceFormat;
        if (format.format == info.imageFormat && format.colorSpace == info.imageColorSpace) return true;
      }
      return false;
    }

    template <typename Dispatch>
    bool Apply(const Dispatch& next, VkPhysicalDevice physical, VkDevice device, VkSwapchainCreateInfoKHR& info) noexcept {
      // DEFAULT/ALLOWED are permissions, not a request to leave windowed
      // presentation. Auto leaves creation untouched and acts at acquire.
      if (mode != 1 || !known || (info.flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR)) return false;
      status.effective = fullscreen.fullScreenExclusive;
      if (status.effective == VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT
          || status.effective == VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT) return false;
      if (!Compatible(next, physical, device, info)) return false;
      if (!fullscreen.sType) {
        fullscreen.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT;
        fullscreen.pNext = const_cast<void*>(info.pNext);
        info.pNext = &fullscreen;
      }
      fullscreen.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
      status.effective = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
      status.applied = true;
      return true;
    }
  };

  static bool Block(Status status, uint32_t mode) noexcept {
    return status.available && status.effective == VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT
        && !status.acquired && mode != 0;
  }
#endif

#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
  static void Store(Receipt* receipt, Status status) noexcept {
    const uint64_t value = status.requested | (status.effective << 2) | (status.intent ? 0x10u : 0u)
        | (status.applied ? 0x20u : 0u) | (status.acquired ? 0x40u : 0u) | (status.blocked ? 0x80u : 0u)
        | (static_cast<uint64_t>(static_cast<uint32_t>(status.result)) << 32);
    InterlockedExchange64(&receipt->value, static_cast<LONG64>(value));
  }

  static void Init(reshade::api::swapchain* chain, Status status) noexcept {
    if (Lookup<Policy>(chain->get_device(), POLICY_KEY)) {
      if (auto* receipt = Install<Receipt>(chain, STATUS_KEY)) Store(receipt, status);
    }
  }
  static void Destroy(reshade::api::swapchain* chain) noexcept { Remove<Receipt>(chain, STATUS_KEY); }

  static bool Block(reshade::api::swapchain* chain) noexcept {
    return Block(Read(chain), Mode(chain->get_device(), static_cast<HWND>(chain->get_hwnd())));
  }

  static bool Record(reshade::api::swapchain* chain, bool acquire, VkResult result, bool blocked) noexcept {
    auto* receipt = Lookup<Receipt>(chain, STATUS_KEY);
    if (!receipt) return false;
    auto status = Read(chain);
    status.result = result;
    status.blocked = status.applied = blocked;
    if (acquire) status.intent = true;
    if (result == VK_SUCCESS) status.acquired = status.intent = acquire;
    Store(receipt, status);
    const LONG bit = blocked ? 1 : result != VK_SUCCESS ? 2 : acquire ? 4 : 8;
    return (InterlockedOr(&receipt->notices, bit) & bit) == 0;
  }

  static void Lost(reshade::api::swapchain* chain, VkResult result) noexcept {
    if (result != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) return;
    auto* receipt = Lookup<Receipt>(chain, STATUS_KEY);
    if (!receipt) return;
    auto status = Read(chain);
    status.acquired = false;
    status.result = result;
    Store(receipt, status);
  }
#endif
};

}  // namespace renodx::addons::dlss5::bridge
