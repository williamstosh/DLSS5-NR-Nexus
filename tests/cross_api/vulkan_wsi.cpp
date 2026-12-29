/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Mock Vulkan loader links below a real layer DLL. No ICD, display or graphical
// application is loaded. The second run substitutes the owner-window predicates.
#include <windows.h>
#include <vulkan/vk_layer.h>
#include <vulkan_test_api_stubs.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <vector>
#include <tuple>

#include "../../bridge/vk_fullscreen.hpp"
#include "../../bridge/vulkan.hpp"
#include "../../temporal/scene_rule.hpp"
#include "../../third_party/mfg-unlocker/tests/scene_feed/vulkan_camera_truth.h"
#include "parity_receipt.hpp"

namespace {
using namespace reshade::api;
namespace bridge = renodx::addons::dlss5::bridge;
namespace wsi = bridge::vulkan_wsi;
namespace rules = renodx::addons::dlss5::scene_feed::database;
using Fse = bridge::VulkanFullscreen;
using Request = wsi::Request;

bool rule_route = true, rule_located = false, rule_retired = false;

void Check(bool condition, const char* label) {
  if (!condition) throw std::runtime_error(label);
}

void* instance_key = &instance_key;
void* physical_key = &instance_key;
void* device_key = &device_key;
void* queue_key = &device_key;
void* other_key = &other_key;
VkInstance instance = reinterpret_cast<VkInstance>(&instance_key);
VkPhysicalDevice physical = reinterpret_cast<VkPhysicalDevice>(&physical_key);
VkDevice device1 = reinterpret_cast<VkDevice>(&device_key);
VkDevice device2 = reinterpret_cast<VkDevice>(&other_key);
VkQueue queue1 = reinterpret_cast<VkQueue>(&queue_key);
VkDevice output_device = device1;
uint32_t expected_extensions = 0;
VkLayerInstanceLink instance_tail{};
VkLayerDeviceLink device_tail{};
const HWND WINDOW = static_cast<HWND>(ULongToHandle(123));
constexpr uint64_t FIRST = 0x1234567800000001ull;
constexpr uint64_t SECOND = 0xabcdef0100000001ull;
VkSwapchainKHR next_chain{};
VkResult create_result = VK_SUCCESS;
VkResult acquire_result = VK_SUCCESS;
VkResult present_result = VK_SUCCESS;
VkFullScreenExclusiveEXT observed{};
unsigned entered = 0;
unsigned hdr_calls = 0;
unsigned destroyed = 0;

struct Device final : nr::test::vk::DeviceApiStubs {
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(device1); }
  device_api get_api() const override { return device_api::vulkan; }
  void get_private_data(const uint8_t*, uint64_t* value) const override { *value = 0; }
};

struct Chain final : swapchain {
  Device owner;
  uint64_t native = FIRST;
  uint64_t storage = 0;
  uint64_t get_native() const override { return native; }
  void get_private_data(const uint8_t*, uint64_t* value) const override { *value = storage; }
  void set_private_data(const uint8_t*, uint64_t value) override { storage = value; }
  device* get_device() override { return &owner; }
  void* get_hwnd() const override { return WINDOW; }
  resource get_back_buffer(uint32_t) override { return {}; }
  uint32_t get_back_buffer_count() const override { return 2; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(color_space) const override { return false; }
  color_space get_color_space() const override { return color_space::hdr10_pq; }
};

VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks*, VkInstance* out) {
  Check(static_cast<const VkLayerInstanceCreateInfo*>(info->pNext)->u.pLayerInfo == &instance_tail, "instance link");
  *out = instance;
  return VK_SUCCESS;
}

VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info,
                                 const VkAllocationCallbacks*, VkDevice* out) {
  Check(gpu == physical && static_cast<const VkLayerDeviceCreateInfo*>(info->pNext)->u.pLayerInfo == &device_tail,
        "device link");
  Check(info->enabledExtensionCount == expected_extensions, "do not force extra extensions");
  *out = output_device;
  return VK_SUCCESS;
}

void VKAPI_CALL DestroyInstance(VkInstance, const VkAllocationCallbacks*) { ++destroyed; }
void VKAPI_CALL DestroyDevice(VkDevice, const VkAllocationCallbacks*) { ++destroyed; }
void VKAPI_CALL DestroySurfaceKHR(VkInstance, VkSurfaceKHR, const VkAllocationCallbacks*) { ++destroyed; }
void VKAPI_CALL DestroySwapchainKHR(VkDevice, VkSwapchainKHR, const VkAllocationCallbacks*) { ++destroyed; }

VkResult VKAPI_CALL CreateWin32SurfaceKHR(VkInstance, const VkWin32SurfaceCreateInfoKHR*,
                                         const VkAllocationCallbacks*, VkSurfaceKHR* out) {
  *out = std::bit_cast<VkSurfaceKHR>(FIRST + 1);
  return VK_SUCCESS;
}

VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice, const VkSwapchainCreateInfoKHR* info,
                                      const VkAllocationCallbacks*, VkSwapchainKHR* out) {
  observed = VK_FULL_SCREEN_EXCLUSIVE_DEFAULT_EXT;
  for (auto* node = static_cast<const VkBaseInStructure*>(info->pNext); node; node = node->pNext) {
    if (node->sType == VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT) {
      observed = reinterpret_cast<const VkSurfaceFullScreenExclusiveInfoEXT*>(node)->fullScreenExclusive;
    }
  }
  if (create_result == VK_SUCCESS) *out = next_chain;
  return create_result;
}

VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR*,
                                                             VkSurfaceCapabilities2KHR* caps) {
  auto& c = caps->surfaceCapabilities;
  for (auto* node = static_cast<VkBaseOutStructure*>(caps->pNext); node; node = node->pNext) {
    if (node->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT) {
      reinterpret_cast<VkSurfaceCapabilitiesFullScreenExclusiveEXT*>(node)->fullScreenExclusiveSupported = VK_TRUE;
    }
  }
  c.minImageCount = 2;
  c.maxImageCount = 4;
  c.currentExtent = c.maxImageExtent = {1920, 1080};
  c.maxImageArrayLayers = 1;
  c.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  c.supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  c.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  return VK_SUCCESS;
}

VkResult VKAPI_CALL GetPhysicalDeviceSurfaceFormats2KHR(VkPhysicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR*,
                                                       uint32_t* count, VkSurfaceFormat2KHR* values) {
  *count = 1;
  if (values) values->surfaceFormat = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT};
  return VK_SUCCESS;
}

VkResult VKAPI_CALL GetPhysicalDeviceSurfacePresentModes2EXT(VkPhysicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR*,
                                                            uint32_t* count, VkPresentModeKHR* values) {
  *count = 1;
  if (values) *values = VK_PRESENT_MODE_FIFO_KHR;
  return VK_SUCCESS;
}

VkResult VKAPI_CALL AcquireFullScreenExclusiveModeEXT(VkDevice, VkSwapchainKHR) {
  ++entered;
  return acquire_result;
}
VkResult VKAPI_CALL ReleaseFullScreenExclusiveModeEXT(VkDevice, VkSwapchainKHR) { return VK_SUCCESS; }
VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR*) {
  Check(queue == queue1, "queue identity");
  return present_result;
}
VkResult VKAPI_CALL WaitForPresentKHR(VkDevice, VkSwapchainKHR, uint64_t, uint64_t) {
  return VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
}
void VKAPI_CALL SetHdrMetadataEXT(VkDevice, uint32_t, const VkSwapchainKHR*, const VkHdrMetadataEXT*) { ++hdr_calls; }
void VKAPI_CALL OtherCommand() {}

#include "vulkan_wsi_depth.hpp"

PFN_vkVoidFunction VKAPI_CALL NextDevice(VkDevice, const char* name) {
#define ENTRY(fn) if (!std::strcmp(name, "vk" #fn)) return std::bit_cast<PFN_vkVoidFunction>(&fn)
  ENTRY(DestroyDevice);
  ENTRY(CreateSwapchainKHR);
  ENTRY(DestroySwapchainKHR);
  ENTRY(AcquireFullScreenExclusiveModeEXT);
  ENTRY(ReleaseFullScreenExclusiveModeEXT);
  ENTRY(QueuePresentKHR);
  ENTRY(SetHdrMetadataEXT);
  ENTRY(WaitForPresentKHR);
  ENTRY(OtherCommand);
  return depth_mock::Resolve(name);
}

PFN_vkVoidFunction VKAPI_CALL NextInstance(VkInstance, const char* name) {
  ENTRY(CreateInstance);
  ENTRY(CreateDevice);
  ENTRY(DestroyInstance);
  ENTRY(CreateWin32SurfaceKHR);
  ENTRY(DestroySurfaceKHR);
  ENTRY(GetPhysicalDeviceSurfaceCapabilities2KHR);
  ENTRY(GetPhysicalDeviceSurfaceFormats2KHR);
  ENTRY(GetPhysicalDeviceSurfacePresentModes2EXT);
#undef ENTRY
  if (!std::strcmp(name, "vkGetDeviceProcAddr")) return std::bit_cast<PFN_vkVoidFunction>(&NextDevice);
  return NextDevice(nullptr, name);
}

void Exercise(HMODULE module, bool mock_window) {
  const auto negotiate = std::bit_cast<PFN_vkNegotiateLoaderLayerInterfaceVersion>(
      GetProcAddress(module, "vkNegotiateLoaderLayerInterfaceVersion"));
  const auto query = std::bit_cast<wsi::Query>(GetProcAddress(module, "NRNexusVulkanWsiV1"));
  Check(negotiate && query, "undecorated exports");
  VkNegotiateLayerInterface contract{.sType = LAYER_NEGOTIATE_INTERFACE_STRUCT, .loaderLayerInterfaceVersion = 1};
  Check(negotiate(&contract) == VK_ERROR_INITIALIZATION_FAILED, "old loader");
  contract.loaderLayerInterfaceVersion = 3;
  Check(negotiate(&contract) == VK_SUCCESS && contract.loaderLayerInterfaceVersion == 2, "v2 negotiation");
  auto gi = contract.pfnGetInstanceProcAddr;
  auto gd = contract.pfnGetDeviceProcAddr;
  VkLayerInstanceLink link{&instance_tail, NextInstance, NextInstance};
  VkLayerInstanceCreateInfo il{.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO, .function = VK_LAYER_LINK_INFO};
  il.u.pLayerInfo = &link;
  const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = mock_window ? VK_API_VERSION_1_2 : VK_API_VERSION_1_1};
  const VkInstanceCreateInfo ii{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pNext = &il, .pApplicationInfo = &app};
  VkInstance current{};
  Check(std::bit_cast<PFN_vkCreateInstance>(gi(nullptr, "vkCreateInstance"))(&ii, nullptr, &current) == VK_SUCCESS,
        "instance create");
  Check(contract.pfnGetPhysicalDeviceProcAddr(instance, "vkOtherCommand") == &OtherCommand, "physical extension forwarding");
#define I(fn) std::bit_cast<PFN_vk##fn>(gi(instance, "vk" #fn))
#define D(fn) std::bit_cast<PFN_vk##fn>(gd(device1, "vk" #fn))
  const char* extensions[]{VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME,
                           VK_EXT_HDR_METADATA_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
                           VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME};
  expected_extensions = mock_window ? 3u : 5u;
  for (auto device : {device1, device2}) {
    output_device = device;
    VkLayerDeviceLink next{&device_tail, NextInstance, NextDevice};
    VkLayerDeviceCreateInfo dl{.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, .function = VK_LAYER_LINK_INFO};
    dl.u.pLayerInfo = &next;
    VkLayerDeviceCreateInfo child{.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, .function = VK_LOADER_DATA_CALLBACK};
    child.u.pfnSetDeviceLoaderData = depth_mock::LoaderData;
    dl.pNext = &child;
    constexpr float priorities[]{1.f, 1.f};
    const VkDeviceQueueCreateInfo families[]{
        {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = priorities},
        {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 1, .queueCount = 2, .pQueuePriorities = priorities},
        {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 2, .queueCount = 1, .pQueuePriorities = priorities},
        {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .flags = VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT,
         .queueFamilyIndex = 2, .queueCount = 1, .pQueuePriorities = priorities}};
    VkDeviceCreateInfo di{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dl,
                          .queueCreateInfoCount = 4, .pQueueCreateInfos = families, .enabledExtensionCount = expected_extensions,
                          .ppEnabledExtensionNames = extensions};
    VkDevice created{};
    Check(I(CreateDevice)(physical, &di, nullptr, &created) == VK_SUCCESS && created == device, "device create");
  }
  Check(gd(device1, "vkOtherCommand") == &OtherCommand && gi(instance, "vkOtherCommand") == &OtherCommand
            && !gd(device1, "vkWaitForPresent2KHR") && !gi(instance, "vkWaitForPresent2KHR"), "optional forwarding");
  Check(I(SetHdrMetadataEXT) == D(SetHdrMetadataEXT) && I(SetHdrMetadataEXT) != &SetHdrMetadataEXT
            && I(GetDeviceProcAddr) == gd, "both dispatch paths");
  VkSurfaceKHR surface{};
  VkWin32SurfaceCreateInfoKHR si{.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, .hwnd = WINDOW};
  Check(I(CreateWin32SurfaceKHR)(instance, &si, nullptr, &surface) == VK_SUCCESS, "surface create");
  Chain chain;
  wsi::UseOfficialHost(GetModuleHandleW(nullptr));
  Check(!wsi::Resolve(), "legacy host precedence");
  bridge::VulkanHdrMetadata metadata;
  metadata.Attach(&chain);
  Check(chain.storage != 0, "legacy GUID slot");
  metadata.Detach(&chain);
  wsi::UseOfficialHost(module);
  Check(wsi::Resolve() == query, "official host discovers current layer");
  Check(Fse::SetPolicy(&chain.owner, true, mock_window, WINDOW), "configure source");
  VkSurfaceCapabilitiesFullScreenExclusiveEXT support{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT};
  VkSurfaceProtectedCapabilitiesKHR protection{VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR, &support, VK_TRUE};
  VkSurfaceCapabilities2KHR caps{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, &protection};
  VkPhysicalDeviceSurfaceInfo2KHR info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, nullptr, surface};
  const auto capabilities = I(GetPhysicalDeviceSurfaceCapabilities2KHR);
  const auto from_physical = std::bit_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
      contract.pfnGetPhysicalDeviceProcAddr(instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
  Check(capabilities && from_physical && capabilities(physical, &info, &caps) == VK_SUCCESS
            && support.fullScreenExclusiveSupported, "preserve capabilities with an unbound peer");
  Request policy{};
  policy.action = Request::Action::POLICY;
  policy.device = reinterpret_cast<uintptr_t>(device2);
  policy.mode = 1;
  policy.window = HandleToULong(WINDOW);
  Check(query(&policy, sizeof(policy)) && from_physical(physical, &info, &caps) == VK_SUCCESS
            && (support.fullScreenExclusiveSupported != VK_FALSE) == !mock_window && protection.supportsProtected
            && protection.pNext == &support && caps.surfaceCapabilities.minImageCount == 2,
        "only withdraw physical exclusive support on a bound, forced source");
  policy.mode = 2;
  Check(query(&policy, sizeof(policy)) && from_physical(physical, &info, &caps) == VK_SUCCESS
            && support.fullScreenExclusiveSupported, "Auto preserves physical exclusive capability");
  policy.mode = 1;
  ++policy.window;
  Check(query(&policy, sizeof(policy)) && capabilities(physical, &info, &caps) == VK_SUCCESS
            && support.fullScreenExclusiveSupported, "preserve capability for conflicting windows");
  policy.mode = 0;
  Check(query(&policy, sizeof(policy)), "restore peer policy");
  VkSurfaceFullScreenExclusiveInfoEXT fse{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT, nullptr,
                                          VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT};
  VkSwapchainLatencyCreateInfoNV latency{VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV, &fse, VK_TRUE};
  VkSwapchainCreateInfoKHR ci{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .pNext = &latency, .surface = surface,
      .minImageCount = 3, .imageFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .imageColorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT,
      .imageExtent = {1920, 1080}, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
      .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
      .presentMode = VK_PRESENT_MODE_FIFO_KHR};
  VkSwapchainKHR first{}, second{};
  next_chain = std::bit_cast<VkSwapchainKHR>(FIRST);
  Check(D(CreateSwapchainKHR)(device1, &ci, nullptr, &first) == VK_SUCCESS, "first create");
  wsi::BindSceneRules(GetModuleHandleW(nullptr), true);
  wsi::BindSceneRules(module, false);  // A stale owner's detach cannot withdraw this front end.
  depth_mock::Exercise(module, gd, gi, first);
  Check(rule_located && rule_retired && rule_route,
        "submitted Vulkan depth reaches the Bridge rule owner and stops on detach");
  Check(observed == (mock_window ? VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT : VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT)
            && fse.fullScreenExclusive == VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT && latency.pNext == &fse,
        "DXVK typed pNext copied only on override");
  auto status = Fse::Read(&chain);
  Check(status.available && status.intent && !status.acquired && status.applied == mock_window, "hint is not acquire");
  metadata.Attach(&chain);
  Check(!chain.storage, "no second GUID writer");
  auto receipt = wsi::Inspect(&chain);
  Check(query(&receipt, sizeof(receipt)) && receipt.generation && (receipt.flags & Request::PQ), "PQ source binding");
  receipt.action = Request::Action::METADATA;
  auto mismatch = receipt;
  mismatch.device = reinterpret_cast<uintptr_t>(device2);
  Check(!query(&mismatch, sizeof(mismatch)), "other device");
  mismatch = receipt;
  ++mismatch.window;
  Check(!query(&mismatch, sizeof(mismatch)) && !query(&receipt, sizeof(receipt) - 1), "wrong HWND or size");
  next_chain = std::bit_cast<VkSwapchainKHR>(SECOND);
  fse.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
  Check(D(CreateSwapchainKHR)(device1, &ci, nullptr, &second) == VK_SUCCESS && first != second
            && observed == VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT, "application-controlled creation preserved");

  const VkSwapchainKHR handles[]{first, second};
  VkHdrMetadataEXT values[2]{};
  for (auto& value : values) value.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
  values[0].maxLuminance = 931;
  values[0].displayPrimaryRed = {0.75f, 0.25f};
  values[1].maxLuminance = 602;
  I(SetHdrMetadataEXT)(device1, 2, handles, values);
  constexpr auto PQ = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  const auto data = metadata.Read(PQ);
  Check(hdr_calls == 1 && data.kind == bridge::HdrMetadataKind::HDR10 && data.value.MaxMasteringLuminance == 931
            && data.value.RedPrimary[0] == 37500 && data.value.RedPrimary[1] == 12500
            && metadata.Read(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709).kind == bridge::HdrMetadataKind::UNKNOWN,
        "metadata forwarded once and attributed to PQ only");
  values[0].maxLuminance = std::numeric_limits<float>::quiet_NaN();
  D(SetHdrMetadataEXT)(device1, 1, handles, values);
  Check(metadata.Read(PQ).kind == bridge::HdrMetadataKind::UNKNOWN, "nonfinite metadata rejected");
  values[0].maxLuminance = 710;
  values[0].pNext = &fse;
  D(SetHdrMetadataEXT)(device1, 1, handles, values);
  Check(metadata.Read(PQ).kind == bridge::HdrMetadataKind::UNKNOWN, "invalid metadata invalidates previous snapshot");
  values[0].pNext = nullptr;
  D(SetHdrMetadataEXT)(device1, 1, handles, values);
  chain.native = SECOND;
  bridge::VulkanHdrMetadata other;
  other.Attach(&chain);
  Check(other.Read(PQ).value.MaxMasteringLuminance == 602, "complete 64-bit swapchain identity");
  if (mock_window) {
    Check(Fse::SetPolicy(&chain.owner, true, 2, WINDOW), "Auto accepted by the official WSI layer");
    Check(D(AcquireFullScreenExclusiveModeEXT)(device1, second) == VK_ERROR_INITIALIZATION_FAILED && !entered
              && Fse::Read(&chain).blocked && !Fse::Read(&chain).acquired, "owned window blocks acquire without false success");
  }
  Check(Fse::SetPolicy(&chain.owner, true, 0), "clear policy");
  acquire_result = VK_ERROR_SURFACE_LOST_KHR;
  Check(D(AcquireFullScreenExclusiveModeEXT)(device1, second) == acquire_result && !Fse::Read(&chain).acquired
            && Fse::Read(&chain).result == acquire_result, "unsuccessful acquire");
  acquire_result = VK_SUCCESS;
  Check(D(AcquireFullScreenExclusiveModeEXT)(device1, second) == VK_SUCCESS && entered == 2
            && Fse::Read(&chain).acquired, "native acquire");
  VkResult results[]{VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT, VK_SUCCESS};
  VkPresentInfoKHR submit{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 2, .pSwapchains = handles,
                          .pResults = results};
  present_result = VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
  Check(D(QueuePresentKHR)(queue1, &submit) == present_result && Fse::Read(&chain).acquired, "other chain lost");
  results[1] = present_result;
  Check(D(QueuePresentKHR)(queue1, &submit) == present_result && !Fse::Read(&chain).acquired, "per-chain lost");
  Check(D(AcquireFullScreenExclusiveModeEXT)(device1, second) == VK_SUCCESS
            && D(WaitForPresentKHR)(device1, second, 1, 0) == present_result && !Fse::Read(&chain).acquired, "wait lost");
  Check(D(AcquireFullScreenExclusiveModeEXT)(device1, second) == VK_SUCCESS
            && D(ReleaseFullScreenExclusiveModeEXT)(device1, second) == VK_SUCCESS && !Fse::Read(&chain).acquired,
        "release");
  submit.pResults = nullptr;
  Check(D(AcquireFullScreenExclusiveModeEXT)(device1, second) == VK_SUCCESS
            && D(QueuePresentKHR)(queue1, &submit) == present_result && !Fse::Read(&chain).available,
        "ambiguous aggregate is not a per-chain receipt");
  Check(D(ReleaseFullScreenExclusiveModeEXT)(device1, second) == VK_SUCCESS && Fse::Read(&chain).available
            && !Fse::Read(&chain).acquired, "recover after unambiguous release");
  present_result = VK_ERROR_OUT_OF_DATE_KHR;
  Check(D(AcquireFullScreenExclusiveModeEXT)(device1, second) == VK_SUCCESS
            && D(QueuePresentKHR)(queue1, &submit) == present_result && !Fse::Read(&chain).available
            && D(WaitForPresentKHR)(device1, second, 1, 0) == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT
            && Fse::Read(&chain).available && !Fse::Read(&chain).acquired, "aggregate masked loss and recovery");
  other.Detach(&chain);
  D(DestroySwapchainKHR)(device1, second, nullptr);
  chain.native = FIRST;
  ci.oldSwapchain = first;
  create_result = VK_ERROR_OUT_OF_DATE_KHR;
  Check(D(CreateSwapchainKHR)(device1, &ci, nullptr, &second) == create_result
            && !query(&receipt, sizeof(receipt)) && metadata.Read(PQ).kind == bridge::HdrMetadataKind::UNKNOWN,
        "old chain retired on failed replacement");
  D(DestroySwapchainKHR)(device1, first, nullptr);
  ci.oldSwapchain = VK_NULL_HANDLE;
  create_result = VK_SUCCESS;
  next_chain = first;
  Check(D(CreateSwapchainKHR)(device1, &ci, nullptr, &first) == VK_SUCCESS, "reused handle");
  D(SetHdrMetadataEXT)(device1, 1, handles, values);
  Check(!query(&receipt, sizeof(receipt)) && metadata.Read(PQ).kind == bridge::HdrMetadataKind::UNKNOWN,
        "old generation cannot read a new chain");
  metadata.Detach(&chain);
  metadata.Attach(&chain);
  Check(metadata.Read(PQ).value.MaxMasteringLuminance == 710, "new binding");
  metadata.Detach(&chain);
  D(DestroySwapchainKHR)(device1, first, nullptr);
  Check(!Fse::Read(&chain).available, "retired");
  D(DestroyDevice)(device2, nullptr);
  D(DestroyDevice)(device1, nullptr);
  Check(depth_mock::valid && depth_mock::msaa_images.empty() && depth_mock::msaa_views.empty()
            && depth_mock::msaa_framebuffers.empty() && depth_mock::msaa_passes.empty(),
        "all private resolve objects retire with the device");
  I(DestroySurfaceKHR)(instance, surface, nullptr);
  I(DestroyInstance)(instance, nullptr);
  Check(destroyed == 7 && !Fse::SetPolicy(&chain.owner, true, 1), "lifetime cleanup");
#undef D
#undef I
}

}  // namespace

extern "C" void WINAPI NexusSceneRulesV1(uint32_t size, const rules::Key* key, rules::Evidence evidence,
                                        const rules::Recipe* recipe, rules::Reading* reading) noexcept {
  rule_route &= !rule_retired && size == sizeof(rules::Reading) && key->api == rules::Api::VULKAN
                && key->route == rules::Route::BRIDGE && key->layout;
  if (evidence == rules::Evidence::LOOKUP) {
    rule_route &= !recipe && reading;
    if (reading && std::strcmp(key->method, "vk.depth.clear") == 0) {
      // The submitted scene actually clears to zero (reversed).
      reading->state = rules::State::CONFIRMED;
      reading->recipe = {.value = "clear", .words = {0}, .count = 1};
    }
  } else if (evidence == rules::Evidence::LOCATED) {
    rule_route &= recipe && !reading;
    rule_located |= key->field == rules::Field::DEPTH;
  } else {
    rule_route &= recipe && !reading && evidence == rules::Evidence::CONTRADICTION
                  && std::strcmp(key->method, "vk.depth.clear") == 0 && recipe->count == 1 && !recipe->words[0];
    rule_retired = true;
    // A real callback may finish while unbinding. No layer lock may
    // span the call, and all later observations must stay local.
    wsi::BindSceneRules(GetModuleHandleW(nullptr), false);
  }
}

extern "C" void WINAPI ReShadeNexusSetFullscreenPolicyV1(BOOL) {}
#ifdef _WIN64
#pragma comment(linker, "/EXPORT:ReShadeNexusSetFullscreenPolicyV1")
#pragma comment(linker, "/EXPORT:NexusSceneRulesV1")
#else
#pragma comment(linker, "/EXPORT:ReShadeNexusSetFullscreenPolicyV1=_ReShadeNexusSetFullscreenPolicyV1@4")
#pragma comment(linker, "/EXPORT:NexusSceneRulesV1=_NexusSceneRulesV1@20")
#endif

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 3, "expected DLL and window mode");
    const auto module = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    Check(module != nullptr, "layer load");
    Exercise(module, argv[2][0] == L'1');
    Check(FreeLibrary(module) && !wsi::Resolve(), "loader teardown");
    wsi::BindSceneRules(GetModuleHandleW(nullptr), true);
    Check(!wsi::Resolve(), "asynchronous notification never loads a missing layer");
    nr::test::cross_api::Receipt("vulkan-wsi");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "Vulkan WSI failure: %s\n", error.what());
    return 1;
  }
}
