/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <windows.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>

#include <cstdio>
#include <stdexcept>
#include <thread>

#include <vulkan_test_api_stubs.hpp>

#include "parity_receipt.hpp"

#define NR_NEXUS_VK_FULLSCREEN_LAYER 1
#include "../../bridge/vk_fullscreen.hpp"

namespace {
using Fse = renodx::addons::dlss5::bridge::VulkanFullscreen;
using namespace reshade::api;

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

struct Device final : nr::test::vk::DeviceApiStubs {
  uint64_t storage = 0, marker = 0;
  GUID key{};
  bool old_host = false;
  unsigned writes = 0;
  device_api get_api() const override { return device_api::vulkan; }
  void get_private_data(const uint8_t* id, uint64_t* value) const override {
    *value = !std::memcmp(id, &key, sizeof(key)) ? storage : old_host ? 0 : marker;
  }
  void set_private_data(const uint8_t* id, uint64_t value) override {
    if (!writes++) std::memcpy(&key, id, sizeof(key));
    (!std::memcmp(id, &key, sizeof(key)) ? storage : marker) = value;
  }
};

struct Chain final : swapchain {
  Device* owner = nullptr;
  uint64_t storage = 0;
  uint64_t get_native() const override { return 0x1234567800000001ull; }
  void get_private_data(const uint8_t*, uint64_t* value) const override { *value = storage; }
  void set_private_data(const uint8_t*, uint64_t value) override { storage = value; }
  device* get_device() override { return owner; }
  void* get_hwnd() const override { return nullptr; }
  resource get_back_buffer(uint32_t) override { return {}; }
  uint32_t get_back_buffer_count() const override { return 2; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(color_space) const override { return false; }
  color_space get_color_space() const override { return color_space::unknown; }
};

enum class Failure { NONE, FORMAT, EXTENT, CAPABILITIES, PRESENT_MODE, COMPATIBLE_SET, GROUP };
Failure failure{};
unsigned queries = 0;

VkResult VKAPI_CALL Capabilities(VkPhysicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR* query,
                                 VkSurfaceCapabilities2KHR* caps) {
  ++queries;
  const auto* hint = static_cast<const VkSurfaceFullScreenExclusiveInfoEXT*>(query->pNext);
  if (!hint || hint->fullScreenExclusive != VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT
      || failure == Failure::CAPABILITIES) return VK_ERROR_SURFACE_LOST_KHR;
  auto& result = caps->surfaceCapabilities;
  result.minImageCount = 2;
  result.maxImageCount = 4;
  result.currentExtent = {1920, 1080};
  result.maxImageExtent = {failure == Failure::EXTENT ? 1280u : 4096u, 2160};
  result.maxImageArrayLayers = 1;
  result.supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  result.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  result.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  if (caps->pNext) {
    const auto* initial = static_cast<const VkSurfacePresentModeKHR*>(hint->pNext);
    auto* set = static_cast<VkSurfacePresentModeCompatibilityKHR*>(caps->pNext);
    if (!initial || initial->presentMode != VK_PRESENT_MODE_MAILBOX_KHR || set->presentModeCount < 2) {
      return VK_ERROR_INITIALIZATION_FAILED;
    }
    set->pPresentModes[0] = VK_PRESENT_MODE_MAILBOX_KHR;
    set->pPresentModes[1] = VK_PRESENT_MODE_FIFO_KHR;
    set->presentModeCount = failure == Failure::COMPATIBLE_SET ? 1u : 2u;
  }
  return VK_SUCCESS;
}

VkResult VKAPI_CALL Modes(VkPhysicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR*, uint32_t* count,
                          VkPresentModeKHR* values) {
  *count = 2;
  if (values) {
    values[0] = VK_PRESENT_MODE_FIFO_KHR;
    values[1] = failure == Failure::PRESENT_MODE ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
  }
  return VK_SUCCESS;
}

VkResult VKAPI_CALL Formats(VkPhysicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR*, uint32_t* count,
                            VkSurfaceFormat2KHR* values) {
  *count = 1;
  if (values) {
    if (values->sType != VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR || values->pNext) return VK_ERROR_INITIALIZATION_FAILED;
    values->surfaceFormat.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    values->surfaceFormat.colorSpace = failure == Failure::FORMAT ? VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
                                                                 : VK_COLOR_SPACE_HDR10_ST2084_EXT;
  }
  return VK_SUCCESS;
}

VkResult VKAPI_CALL Group(VkDevice, const VkPhysicalDeviceSurfaceInfo2KHR*, VkDeviceGroupPresentModeFlagsKHR* flags) {
  *flags = failure == Failure::GROUP ? 0u : uint32_t{VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR};
  return VK_SUCCESS;
}

struct Dispatch {
  PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR GetPhysicalDeviceSurfaceCapabilities2KHR = Capabilities;
  PFN_vkGetPhysicalDeviceSurfacePresentModes2EXT GetPhysicalDeviceSurfacePresentModes2EXT = Modes;
  PFN_vkGetPhysicalDeviceSurfaceFormats2KHR GetPhysicalDeviceSurfaceFormats2KHR = Formats;
  PFN_vkGetDeviceGroupSurfacePresentModes2EXT GetDeviceGroupSurfacePresentModes2EXT = Group;
};

VkSwapchainCreateInfoKHR Description(const void* chain) {
  return {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .pNext = chain, .minImageCount = 3,
      .imageFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .imageColorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT,
      .imageExtent = {1920, 1080}, .imageArrayLayers = 1,
      .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
      .presentMode = VK_PRESENT_MODE_MAILBOX_KHR};
}

void Creation() {
  constexpr VkPresentModeKHR modes[]{VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_FIFO_KHR};
  const VkSurfaceFullScreenExclusiveInfoEXT allowed{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
      nullptr, VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT};
  const VkDeviceGroupSwapchainCreateInfoKHR group{VK_STRUCTURE_TYPE_DEVICE_GROUP_SWAPCHAIN_CREATE_INFO_KHR,
      &allowed, VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR};
  const VkSwapchainPresentModesCreateInfoKHR list{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR,
      &group, 2, modes};
  const VkImageFormatListCreateInfo formats{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, &list, 0, nullptr};
  const Dispatch next;
  auto info = Description(&formats);
  Fse::Request follow;
  follow.Prepare(info, 0);
  Check(!follow.Apply(next, nullptr, nullptr, info) && info.pNext == &formats && !queries, "follow modified caller");
  Fse::Request automatic;
  automatic.Prepare(info, 2);
  Check(!automatic.Apply(next, nullptr, nullptr, info) && info.pNext == &formats && !queries,
        "Auto does not override an allowed hint or query a new output contract");
  for (const auto test : {Failure::NONE, Failure::FORMAT, Failure::EXTENT, Failure::CAPABILITIES,
                          Failure::PRESENT_MODE, Failure::COMPATIBLE_SET, Failure::GROUP}) {
    info = Description(&formats);
    Fse::Request request;
    request.Prepare(info, 1);
    failure = test;
    const bool changed = request.Apply(next, nullptr, nullptr, info);
    Check(changed == (test == Failure::NONE), "capability fallback");
    Check(info.pNext == &request.formats && request.formats.pNext == &request.modes
              && request.modes.pNext == &request.group && request.group.pNext == &request.fullscreen
              && request.modes.pPresentModes == modes, "pNext order or dynamic mode list changed");
    Check(allowed.fullScreenExclusive == VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT && formats.pNext == &list
              && info.presentMode == VK_PRESENT_MODE_MAILBOX_KHR && info.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT,
          "changed game state");
    Check(request.status.intent && request.status.applied == changed && !request.status.acquired
              && request.status.effective == (changed ? 2u : 1u), "unattested result");
  }
  failure = Failure::NONE;
  Fse::Request absent;
  info = Description(nullptr);
  absent.Prepare(info, 1);
  Check(absent.Apply(next, nullptr, nullptr, info) && info.pNext == &absent.fullscreen
            && !absent.status.intent && absent.status.effective == 2, "default hint");
  Fse::Request unknown;
  const VkBaseInStructure extension{VK_STRUCTURE_TYPE_APPLICATION_INFO, reinterpret_cast<const VkBaseInStructure*>(&allowed)};
  info = Description(&extension);
  unknown.Prepare(info, 1);
  Check(!unknown.Apply(next, nullptr, nullptr, info) && info.pNext == &extension && !unknown.known, "unknown pNext");
  Fse::Request protected_content;
  info = Description(&formats);
  info.flags |= VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR;
  protected_content.Prepare(info, 1);
  Check(!protected_content.Apply(next, nullptr, nullptr, info) && info.pNext == &formats, "protected surface");
}

void Lifecycle() {
  Device device;
  const auto window = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x80000001u));
  const auto other = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x2001u));
  const char* extension = VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME;
  VkDeviceCreateInfo info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  Fse::InitDevice(&device, info, true);
  Check(!Fse::SetPolicy(&device, true, 1), "extension not enabled");
  info.enabledExtensionCount = 1;
  info.ppEnabledExtensionNames = &extension;
  Fse::InitDevice(&device, info, false);
  Check(!Fse::SetPolicy(&device, true, 1), "commands unavailable");
  Fse::InitDevice(&device, info, true);
  Check(!Fse::PolicyFor(&device, window) && !Fse::SetPolicy(&device, false, 3), "non-default policy");
  Check(Fse::SetPolicy(&device, false, 2, window) && Fse::PolicyFor(&device, window) == 2,
        "Auto reaches the live device without becoming Force");
  device.old_host = true;
  Check(Fse::SetPolicy(&device, false, 1, window) && !Fse::SetPolicy(&device, false, 2, window)
            && !Fse::PolicyFor(&device, window), "old patched host releases Force on Auto");
  device.old_host = false;
  Check(Fse::SetPolicy(&device, false, 1, other) && Fse::SetPolicy(&device, true, 1, window), "owner slots");
  std::thread writer([&] {
    for (unsigned i = 0; i < 10000; ++i) Fse::SetPolicy(&device, false, i % 2, other);
  });
  for (unsigned i = 0; i < 10000; ++i) Check(Fse::PolicyFor(&device, window) == 1, "other owner invalidated");
  writer.join();
  Check(Fse::SetPolicy(&device, true, 0) && !Fse::PolicyFor(&device, window) && Fse::PolicyFor(&device, other) == 1
            && device.writes == 2, "unload crossed owners or modified map");

  Chain chain;
  chain.owner = &device;
  const VkSurfaceFullScreenExclusiveInfoEXT app{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
      nullptr, VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT};
  const VkSurfaceFullScreenExclusiveWin32InfoEXT monitor{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT,
      &app, reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(1))};
  auto desc = Description(&monitor);
  Fse::Request request;
  request.Prepare(desc, 1);
  Check(!request.Apply(Dispatch{}, nullptr, nullptr, desc) && request.monitor.hmonitor == monitor.hmonitor
            && request.status.effective == 3, "application control clobbered");
  Fse::Init(&chain, request.status);
  Check(Fse::Block(Fse::Read(&chain), 1) && Fse::Block(Fse::Read(&chain), 2) && !Fse::Block(Fse::Read(&chain), 0), "explicit acquisition policy");
  Check(Fse::Record(&chain, true, VK_ERROR_INITIALIZATION_FAILED, true)
            && !Fse::Record(&chain, true, VK_ERROR_INITIALIZATION_FAILED, true), "duplicate diagnostics");
  auto status = Fse::Read(&chain);
  Check(status.blocked && status.applied && !status.acquired && status.result == VK_ERROR_INITIALIZATION_FAILED,
        "declined acquisition reported success");
  Fse::Record(&chain, true, VK_SUCCESS, false);
  status = Fse::Read(&chain);
  Check(status.acquired && !status.blocked && !status.applied && !Fse::Block(status, 1), "real retry");
  Fse::Record(&chain, false, VK_ERROR_OUT_OF_DEVICE_MEMORY, false);
  Check(Fse::Read(&chain).acquired, "failed release erased native acquisition");
  Fse::Lost(&chain, VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT);
  Check(!Fse::Read(&chain).acquired && Fse::Block(Fse::Read(&chain), 1), "focus loss");
  Fse::Record(&chain, true, VK_SUCCESS, false);
  Fse::Record(&chain, false, VK_SUCCESS, false);
  Check(!Fse::Read(&chain).acquired && !Fse::Read(&chain).intent, "native release");
  Fse::Destroy(&chain);
  Check(!Fse::Read(&chain).available && !chain.storage, "retired generation");
  Fse::Init(&chain, {});
  Check(!Fse::Read(&chain).acquired && !Fse::Read(&chain).intent && !Fse::Block(Fse::Read(&chain), 1), "reuse");
  Fse::Destroy(&chain);
  Fse::DestroyDevice(&device);
  Check(!device.storage && !device.marker && device.writes == 4 && !Fse::SetPolicy(&device, true, 1), "device retired");
}
}  // namespace

int main() {
  try {
    Creation();
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen vulkan-create follow=unchanged pnext=preserved "
              "supported=disallowed unsupported=passthrough unknown=passthrough protected=passthrough");
    Lifecycle();
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen vulkan-lifetime blocked=unacquired retry=acquired "
              "failed-release=retained lost=cleared recreated=empty");
    std::puts("PASS MOCK Vulkan fullscreen: policy, pNext, capabilities, Acquire/Release, mode loss, recreation");
    nr::test::cross_api::Receipt("cross-api-vk-fullscreen");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
