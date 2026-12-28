/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../bridge/vulkan_wsi/contract.hpp"
#include "../vulkan_test_device.hpp"
#include "source_depth_vulkan.hpp"
#include "source_frame.hpp"
#include "source_signal.hpp"

namespace nr::test::source {

using vk::Require;

// OFF starts the original fixture. NONE enables the device extension but
// deliberately leaves the fullscreen pNext absent.
enum class VulkanFullscreenRequest { OFF, NONE, DEFAULT, ALLOWED, DISALLOWED, APPLICATION };

inline const char* VulkanFullscreenName(VulkanFullscreenRequest request) {
  switch (request) {
    case VulkanFullscreenRequest::OFF: return "off";
    case VulkanFullscreenRequest::NONE: return "none";
    case VulkanFullscreenRequest::DEFAULT: return "default";
    case VulkanFullscreenRequest::ALLOWED: return "allowed";
    case VulkanFullscreenRequest::DISALLOWED: return "disallowed";
    case VulkanFullscreenRequest::APPLICATION: return "application";
  }
  throw std::runtime_error("invalid Vulkan fullscreen request");
}

// An application-controlled chain may be replaced before it ever presents.
// Inspect it while the loader still owns the layer, without changing policy.
inline void TraceVulkanWsi(char (&json)[192], VkDevice device, VkSwapchainKHR chain, HWND window) {
  namespace wsi = renodx::addons::dlss5::bridge::vulkan_wsi;
  if (!chain) return;
  const auto module = GetModuleHandleW(sizeof(void*) == 8 ? L"nexus-vulkan-wsi64.dll" : L"nexus-vulkan-wsi32.dll");
  if (!module) return;
  const auto inspect = std::bit_cast<wsi::Query>(GetProcAddress(module, "NRNexusVulkanWsiV1"));
  wsi::Request request{};
  request.device = vk::ApiHandle(device);
  request.chain = vk::ApiHandle(chain);
  request.window = HandleToULong(window);
  if (!inspect || !inspect(&request, sizeof(request)) || !request.generation || !(request.flags & wsi::Request::FSE)) return;
  const auto flag = [&](wsi::Request::Flag bit) { return unsigned((request.flags & bit) != 0); };
  std::snprintf(json, sizeof(json), "{\"generation\":%llu,\"requested\":%u,\"effective\":%u,"
                "\"applied\":%u,\"acquired\":%u,\"blocked\":%u,\"result\":%d}",
                request.generation, request.requested, request.effective, flag(wsi::Request::APPLIED),
                flag(wsi::Request::ACQUIRED), flag(wsi::Request::BLOCKED), request.result);
}

inline bool ExtendedColor(Signal signal) {
  return signal == Signal::HDR10 || signal == Signal::SCRGB;
}

inline std::optional<VkSurfaceFormatKHR> VulkanFormat(Signal signal, const std::vector<VkSurfaceFormatKHR>& available) {
  VkSurfaceFormatKHR target{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
  if (signal == Signal::SCRGB) {
    target = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT};
  } else if (signal == Signal::HDR10 || signal == Signal::SDR10) {
    target.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    if (signal == Signal::HDR10) target.colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
  }
  const auto offered = [&] {
    return std::ranges::any_of(available, [&](const auto& entry) {
      return entry.format == target.format && entry.colorSpace == target.colorSpace;
    });
  };
  if (offered()) return target;
  if (target.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
    target.format = VK_FORMAT_A2R10G10B10_UNORM_PACK32;
    if (offered()) return target;
  }
  return std::nullopt;
}

inline void SwapRedBlue10(void* data, size_t pixels) {
  auto* bytes = static_cast<uint8_t*>(data);
  for (size_t i = 0; i < pixels; ++i) {
    uint32_t value;
    std::memcpy(&value, bytes + i * 4, sizeof(value));
    value = (value & 0xc00ffc00U) | ((value & 0x3ffU) << 20) | ((value >> 20) & 0x3ffU);
    std::memcpy(bytes + i * 4, &value, sizeof(value));
  }
}

inline std::optional<VkHdrMetadataEXT> VulkanMetadata(MetadataStage stage) {
  if (stage == MetadataStage::CLEAR) return std::nullopt;
  const auto payload = MetadataSchedule::Payload(stage);
  const auto xy = [](const UINT16* point) -> VkXYColorEXT {
    return {point[0] / 50000.f, point[1] / 50000.f};
  };
  return VkHdrMetadataEXT{.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
      .displayPrimaryRed = xy(payload.RedPrimary), .displayPrimaryGreen = xy(payload.GreenPrimary),
      .displayPrimaryBlue = xy(payload.BluePrimary), .whitePoint = xy(payload.WhitePoint),
      .maxLuminance = static_cast<float>(payload.MaxMasteringLuminance),
      .minLuminance = payload.MinMasteringLuminance / 10000.f,
      .maxContentLightLevel = static_cast<float>(payload.MaxContentLightLevel),
      .maxFrameAverageLightLevel = static_cast<float>(payload.MaxFrameAverageLightLevel)};
}

struct VulkanSurfaceChange {
  const char* operation;
  VkResult result;
  int64_t before;
  int64_t after;
};

inline bool VulkanClientExtent(Size client) {
  return client.width >= 320 && client.height >= 128 && client.width <= 8192 && client.height <= 8192;
}

inline bool VulkanSurfaceMatches(const VkSurfaceCapabilitiesKHR& caps, Size client) {
  const auto extent = caps.currentExtent;
  const bool variable = extent.width == UINT32_MAX && extent.height == UINT32_MAX;
  return VulkanClientExtent(client) && (variable || (extent.width == client.width && extent.height == client.height))
      && client.width >= caps.minImageExtent.width && client.width <= caps.maxImageExtent.width
      && client.height >= caps.minImageExtent.height && client.height <= caps.maxImageExtent.height;
}

struct VulkanRecovery {
  uint32_t total = 0;
  uint32_t last = UINT32_MAX;
  uint32_t retries = 0;

  bool Allow(uint32_t frame, Size extent) {
    if (frame != last) retries = 0;
    if (retries >= 2 || total >= 8 || !VulkanClientExtent(extent)) return false;
    last = frame;
    ++retries;
    ++total;
    return true;
  }
};

class Vulkan final : public Renderer {
  using Fse = VulkanFullscreenRequest;

  struct RetiredChain {
    VkDevice device;
    PFN_vkDestroySwapchainKHR destroy;
    VkSwapchainKHR handle;
    void Reset(VkSwapchainKHR next = VK_NULL_HANDLE) {
      if (handle) destroy(device, handle, nullptr);
      handle = next;
    }
    ~RetiredChain() { Reset(); }
  };

 public:
  Vulkan(HWND window, bool external_semaphore, uint32_t requested, Vsync sync, Signal signal, bool metadata,
         VulkanFullscreenRequest fse = VulkanFullscreenRequest::OFF, DepthSchedule depth = {}, bool scene_fields = false)
      : Renderer(sync), window_(window), signal_(signal), image_(signal), fse_(fse), depth_schedule_(depth),
        scene_fields_(scene_fields),
        gpu_(false, [signal, metadata, fse](VkInstance instance, VkPhysicalDevice) -> std::vector<std::string> {
          if (!instance) {
            std::vector<std::string> required{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
            if (ExtendedColor(signal) || fse != Fse::OFF) {
              // VulkanContext has loaded the loader, but has not created an instance yet.
              const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
                  GetProcAddress(GetModuleHandleW(L"vulkan-1.dll"), "vkEnumerateInstanceExtensionProperties"));
              Check(enumerate != nullptr, "vkEnumerateInstanceExtensionProperties unavailable");
              uint32_t count = 0;
              Require(enumerate(nullptr, &count, nullptr), "count instance extensions");
              std::vector<VkExtensionProperties> extensions(count);
              Require(enumerate(nullptr, &count, extensions.data()), "instance extensions");
              const auto add = [&](const char* name) {
                if (!std::ranges::any_of(extensions, [name](const auto& entry) {
                      return !std::strcmp(entry.extensionName, name);
                    })) throw std::runtime_error(std::string("required Vulkan extension unavailable: ") + name);
                required.emplace_back(name);
              };
              if (ExtendedColor(signal)) add(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
              if (fse != Fse::OFF) add(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
            }
            return required;
          }
          std::vector<std::string> required{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
          if (metadata) required.emplace_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
          if (fse != Fse::OFF) required.emplace_back(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME);
          return required;
        }, {.graphics = true, .transfer_only = true, .external_semaphore = external_semaphore,
            .vendor_id = (requested ? requested : 0x10deU)}) {
    if (fse_ == Fse::APPLICATION) {
      acquire_exclusive_ = gpu_.DeviceProc<PFN_vkAcquireFullScreenExclusiveModeEXT>("vkAcquireFullScreenExclusiveModeEXT");
      release_exclusive_ = gpu_.DeviceProc<PFN_vkReleaseFullScreenExclusiveModeEXT>("vkReleaseFullScreenExclusiveModeEXT");
      Check(acquire_exclusive_ && release_exclusive_, "Vulkan fullscreen exclusive commands unavailable");
    }
    if (metadata) {
      set_device_ = gpu_.DeviceProc<PFN_vkSetHdrMetadataEXT>("vkSetHdrMetadataEXT");
      set_instance_ = gpu_.InstanceProc<PFN_vkSetHdrMetadataEXT>("vkSetHdrMetadataEXT");
      Check(set_device_ || set_instance_, "vkSetHdrMetadataEXT unavailable");
    }
    VkPhysicalDeviceIDProperties identity{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &identity};
    gpu_.InstanceProc<PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2")(gpu_.physical, &properties);
    Check(identity.deviceLUIDValid, "Vulkan device LUID");
    static_assert(sizeof(luid) == sizeof(identity.deviceLUID));
    std::memcpy(&luid, identity.deviceLUID, sizeof(luid));
    vendor_id = properties.properties.vendorID;
    device_id = properties.properties.deviceID;
    const VkWin32SurfaceCreateInfoKHR info{.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
        .hinstance = GetModuleHandleW(nullptr), .hwnd = window};
    Require(gpu_.InstanceProc<PFN_vkCreateWin32SurfaceKHR>("vkCreateWin32SurfaceKHR")(
                gpu_.instance, &info, nullptr, &surface_), "create surface");
  }

  ~Vulkan() override {
    FlushFse();
    ReleaseChain();
    gpu_.InstanceProc<PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR")(gpu_.instance, surface_, nullptr);
  }

  // Keep started/finished as the first and last records of a successful run.
  // Initialization failures still flush their receipts in the destructor.
  void FlushFse() {
    trace_ready_ = true;
    if (pending_trace_.empty()) return;
    std::fputs(pending_trace_.c_str(), stdout);
    std::fflush(stdout);
    pending_trace_.clear();
  }

  void EndFse() {
    if (fse_ == Fse::OFF) return;
    FlushFse();
    ReleaseChain();
    Require(release_result_, "release fullscreen exclusive");
  }

  void Resize(Size size) override { Rebuild(size, fse_ != Fse::OFF); }
  Size Extent() const { return size_; }
  const DepthScene& Depth() const { return depth_; }
  SceneFieldCounts SceneCounts() const { return fields_; }

  Size ResizeWindow(Size requested, uint32_t frame, int64_t before) {
    // SetWindowPos can succeed while WM_WINDOWPOSCHANGING keeps the existing
    // borderless client. Build a new generation even if the extent is stable.
    const auto client = ClientSize();
    const auto previous = generation_;
    const auto old = vk::ApiHandle(chain_);
    const auto window = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window_));
    std::printf("{\"event\":\"vk_resize\",\"stage\":\"requested\",\"frame\":%u,\"hwnd\":%llu,"
                "\"qpc\":%lld,\"return_qpc\":%lld,\"requested_width\":%u,\"requested_height\":%u,"
                "\"client_width\":%u,\"client_height\":%u,\"vk_swapchain_generation\":%u,\"swapchain\":%llu}\n",
                frame, window, before, Qpc(), requested.width, requested.height, client.width, client.height, previous, old);
    std::fflush(stdout);
    Check(!IsIconic(window_) && VulkanClientExtent(client), "invalid Vulkan resize client extent");
    Rebuild(client, true);
    std::printf("{\"event\":\"vk_resize\",\"stage\":\"rebuilt\",\"frame\":%u,\"hwnd\":%llu,"
                "\"qpc\":%lld,\"return_qpc\":%lld,\"vk_result\":%d,\"prior_generation\":%u,"
                "\"old_swapchain\":%llu,\"swapchain\":%llu,\"vk_image_extent\":[%u,%u],"
                "\"vk_surface_extent\":[%u,%u],\"requested_width\":%u,\"requested_height\":%u,"
                "\"client_width\":%u,\"client_height\":%u",
                frame, window, rebuild_start_, create_end_, static_cast<int>(create_result_), previous, old,
                vk::ApiHandle(chain_), size_.width, size_.height, surface_extent_.width, surface_extent_.height,
                requested.width, requested.height, client.width, client.height);
    PrintSignal();
    std::puts("}");
    std::fflush(stdout);
    return size_;
  }

  void Recover(const VulkanSurfaceChange& change, const MetadataSchedule& metadata, uint32_t frame) {
    const auto client = ClientSize();
    const auto previous = generation_;
    const auto old = vk::ApiHandle(chain_);
    const auto window = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window_));
    std::printf("{\"event\":\"vk_surface\",\"stage\":\"invalidated\",\"frame\":%u,\"hwnd\":%llu,"
                "\"operation\":\"%s\",\"vk_result\":%d,\"qpc\":%lld,\"return_qpc\":%lld,"
                "\"vk_swapchain_generation\":%u,\"swapchain\":%llu,\"vk_image_extent\":[%u,%u],"
                "\"client_width\":%u,\"client_height\":%u}\n",
                frame, window, change.operation, static_cast<int>(change.result), change.before, change.after,
                previous, old, size_.width, size_.height, client.width, client.height);
    std::fflush(stdout);
    Check(!IsIconic(window_) && recovery_.Allow(frame, client), "Vulkan retry budget exhausted or invalid client extent");
    Rebuild(client, true);
    std::printf("{\"event\":\"vk_surface\",\"stage\":\"rebuilt\",\"frame\":%u,\"hwnd\":%llu,"
                "\"qpc\":%lld,\"return_qpc\":%lld,\"vk_result\":%d,\"prior_generation\":%u,"
                "\"old_swapchain\":%llu,\"swapchain\":%llu,\"vk_image_extent\":[%u,%u],\"rebuild_count\":%u",
                frame, window, rebuild_start_, create_end_, static_cast<int>(create_result_), previous, old,
                vk::ApiHandle(chain_), size_.width, size_.height, recovery_.total);
    PrintSignal();
    std::puts("}");
    std::fflush(stdout);
    if (signal_ != Signal::SDR8) Configure(size_, metadata, frame, true, true);
  }

 private:
  Size ClientSize() const {
    RECT rect{};
    Check(GetClientRect(window_, &rect), "Vulkan surface client rectangle");
    return {static_cast<uint32_t>(rect.right), static_cast<uint32_t>(rect.bottom)};
  }

  void Rebuild(Size size, bool replace) {
    suboptimal_.reset();
    rebuild_start_ = Qpc();
    RetiredChain old{gpu_.device, gpu_.DeviceProc<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR"),
                     ReleaseChain(replace)};
    Require(release_result_, "release fullscreen before rebuild");
    VkBool32 supported = VK_FALSE;
    Require(gpu_.InstanceProc<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>("vkGetPhysicalDeviceSurfaceSupportKHR")(
                gpu_.physical, gpu_.queue_family, surface_, &supported), "surface support");
    Check(supported == VK_TRUE, "Vulkan queue cannot present");
    if (!CreateChain(size, fse_, old.handle)) {
      // A successful creation retired oldSwapchain even if the later acquire
      // failed. The next creation must replace the newly created chain.
      if (chain_) old.Reset(ReleaseChain(true));
      Check(CreateChain(size, Fse::DISALLOWED, old.handle), "fullscreen fallback failed");
    }
    old.Reset();
    CreateBuffers(size);
  }

  bool CreateChain(Size size, Fse request, VkSwapchainKHR old) {
    attempt_ = request;
    const bool controlled = request == Fse::APPLICATION;
    VkSurfaceFullScreenExclusiveWin32InfoEXT win32{.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT};
    if (controlled) {
      win32.hmonitor = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
      Check(win32.hmonitor != nullptr, "fullscreen monitor unavailable");
    }
    VkSurfaceFullScreenExclusiveInfoEXT hint{.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
        .pNext = controlled ? &win32 : nullptr, .fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DEFAULT_EXT};
    if (controlled) hint.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
    if (request == Fse::ALLOWED) hint.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT;
    if (request == Fse::DISALLOWED) hint.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    const auto original = hint.fullScreenExclusive;
    const VkPhysicalDeviceSurfaceInfo2KHR query{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR,
        .pNext = request == Fse::OFF || request == Fse::NONE ? nullptr : &hint, .surface = surface_};
    VkSurfaceCapabilitiesKHR caps{};
    std::vector<VkSurfaceFormatKHR> available;
    std::vector<VkPresentModeKHR> list;
    uint32_t count = 0;
    if (request == Fse::OFF) {
      Require(gpu_.InstanceProc<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>("vkGetPhysicalDeviceSurfaceCapabilitiesKHR")(
                  gpu_.physical, surface_, &caps), "surface capabilities");
      const auto formats = gpu_.InstanceProc<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR");
      Require(formats(gpu_.physical, surface_, &count, nullptr), "format count");
      available.resize(count);
      Require(formats(gpu_.physical, surface_, &count, available.data()), "surface formats");
      available.resize(count);
      const auto modes = gpu_.InstanceProc<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>("vkGetPhysicalDeviceSurfacePresentModesKHR");
      Require(modes(gpu_.physical, surface_, &count, nullptr), "present mode count");
      list.resize(count);
      Require(modes(gpu_.physical, surface_, &count, list.data()), "present modes");
    } else {
      const auto capabilities = gpu_.InstanceProc<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>("vkGetPhysicalDeviceSurfaceCapabilities2KHR");
      const auto formats = gpu_.InstanceProc<PFN_vkGetPhysicalDeviceSurfaceFormats2KHR>("vkGetPhysicalDeviceSurfaceFormats2KHR");
      const auto modes = gpu_.InstanceProc<PFN_vkGetPhysicalDeviceSurfacePresentModes2EXT>("vkGetPhysicalDeviceSurfacePresentModes2EXT");
      Check(capabilities && formats && modes, "fullscreen surface queries unavailable");
      VkSurfaceCapabilitiesFullScreenExclusiveEXT support{.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT};
      VkSurfaceCapabilities2KHR result{.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, .pNext = &support};
      Require(capabilities(gpu_.physical, &query, &result), "fullscreen surface capabilities");
      caps = result.surfaceCapabilities;
      supported_ = support.fullScreenExclusiveSupported == VK_TRUE;
      TraceFse("capabilities", VK_SUCCESS, old);
      if (controlled && !supported_) return false;
      Require(formats(gpu_.physical, &query, &count, nullptr), "fullscreen format count");
      std::vector<VkSurfaceFormat2KHR> pairs(count, {.sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR});
      Require(formats(gpu_.physical, &query, &count, pairs.data()), "fullscreen formats");
      for (uint32_t i = 0; i < count; ++i) available.push_back(pairs[i].surfaceFormat);
      Require(modes(gpu_.physical, &query, &count, nullptr), "fullscreen present mode count");
      list.resize(count);
      Require(modes(gpu_.physical, &query, &count, list.data()), "fullscreen present modes");
    }
    list.resize(count);
    surface_extent_ = caps.currentExtent;
    if (!VulkanSurfaceMatches(caps, size)) {
      std::fprintf(stderr, "Vulkan selected %ux%u, current surface %ux%u, range %ux%u..%ux%u\n",
                   size.width, size.height, surface_extent_.width, surface_extent_.height, caps.minImageExtent.width,
                   caps.minImageExtent.height, caps.maxImageExtent.width, caps.maxImageExtent.height);
      throw std::runtime_error("Vulkan surface size");
    }
    const auto selected = VulkanFormat(signal_, available);
    if (!selected) {
      std::fprintf(stderr, "Vulkan surface has no matching format/color space for %s. Offered pairs:", Encoding(signal_, false));
      for (const auto& pair : available) {
        std::fprintf(stderr, " %u/%u", static_cast<unsigned>(pair.format), static_cast<unsigned>(pair.colorSpace));
      }
      std::fputc('\n', stderr);
      throw std::runtime_error("unsupported Vulkan signal");
    }
    format_ = *selected;
    constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                                       | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    Check((caps.supportedUsageFlags & usage) == usage, "Vulkan swapchain transfer support");
    immediate_ = std::ranges::find(list, VK_PRESENT_MODE_IMMEDIATE_KHR) != list.end();
    mailbox_ = std::ranges::find(list, VK_PRESENT_MODE_MAILBOX_KHR) != list.end();
    mode_ = VK_PRESENT_MODE_FIFO_KHR;
    if (vsync != Vsync::ON && immediate_) {
      mode_ = VK_PRESENT_MODE_IMMEDIATE_KHR;
    } else if (vsync == Vsync::OFF && mailbox_) {
      // Mailbox can replace queued images but still displays at vblank.
      mode_ = VK_PRESENT_MODE_MAILBOX_KHR;
    }
    const VkSwapchainCreateInfoKHR chain_info{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .pNext = query.pNext, .surface = surface_,
        .minImageCount = std::max(caps.minImageCount, 2U), .imageFormat = format_.format,
        .imageColorSpace = format_.colorSpace, .imageExtent = {size.width, size.height}, .imageArrayLayers = 1,
        .imageUsage = usage, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = mode_, .clipped = VK_TRUE, .oldSwapchain = old};
    const auto create_chain = gpu_.DeviceProc<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR");
    create_start_ = Qpc();
    VkSwapchainKHR created = VK_NULL_HANDLE;
    create_result_ = create_chain(gpu_.device, &chain_info, nullptr, &created);
    create_end_ = Qpc();
    if (create_result_ != VK_SUCCESS) TraceFse("create", create_result_, old);
    Require(create_result_, "create swapchain");
    chain_ = created;
    ++generation_;
    TraceFse("create", create_result_, old);
    Check(hint.fullScreenExclusive == original, "Vulkan layer overwrote app fullscreen hint");
    if (controlled) {
      const auto acquired = acquire_exclusive_(gpu_.device, chain_);
      exclusive_ = acquired == VK_SUCCESS;
      TraceFse("acquire", acquired, old);
      if (acquired == VK_ERROR_INITIALIZATION_FAILED) return false;
      Require(acquired, "acquire fullscreen exclusive");
    }
    return true;
  }

  void CreateBuffers(Size size) {
    uint32_t count = 0;
    const auto images = gpu_.DeviceProc<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
    Require(images(gpu_.device, chain_, &count, nullptr), "image count");
    images_.resize(count);
    Require(images(gpu_.device, chain_, &count, images_.data()), "images");
    images_.resize(count);
    const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    auto create = gpu_.DeviceProc<PFN_vkCreateSemaphore>("vkCreateSemaphore");
    Require(create(gpu_.device, &semaphore, nullptr, &acquired_), "acquire semaphore");
    rendered_.resize(count);
    for (auto& ready : rendered_) {
      Require(create(gpu_.device, &semaphore, nullptr, &ready), "render semaphore");
    }
    const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    Require(gpu_.DeviceProc<PFN_vkCreateFence>("vkCreateFence")(gpu_.device, &fence, nullptr, &done_), "upload fence");
    // The uniform range starts at offset zero. The color copy skips it.
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (depth_schedule_.camera) usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    const VkBufferCreateInfo upload{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = ColorOffset() + static_cast<VkDeviceSize>(size.width) * size.height * image_.Bytes(),
        .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    Require(gpu_.DeviceProc<PFN_vkCreateBuffer>("vkCreateBuffer")(gpu_.device, &upload, nullptr, &upload_), "upload buffer");
    VkMemoryRequirements need{};
    gpu_.DeviceProc<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(gpu_.device, upload_, &need);
    const auto type = gpu_.MemoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const VkMemoryAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = need.size, .memoryTypeIndex = type};
    Require(gpu_.DeviceProc<PFN_vkAllocateMemory>("vkAllocateMemory")(gpu_.device, &allocate, nullptr, &memory_), "upload memory");
    Require(gpu_.DeviceProc<PFN_vkBindBufferMemory>("vkBindBufferMemory")(gpu_.device, upload_, memory_, 0), "bind upload");
    Require(gpu_.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(gpu_.device, memory_, 0, VK_WHOLE_SIZE, 0, &mapped_), "map upload");
    if (depth_schedule_.enabled || scene_fields_) {
      depth_.Create(size, format_.format, images_, depth_schedule_.reversed, scene_fields_,
                    depth_schedule_.camera ? upload_ : VK_NULL_HANDLE);
      consecutive_ = false;
    }
    image_.Resize(size.width);
    size_ = size;
  }

  size_t ColorOffset() const { return depth_schedule_.camera ? sizeof(VulkanDepthScene::CameraInput) : 0; }

 public:
  void Configure(Size size, const MetadataSchedule& schedule, uint32_t frame, bool new_buffers, bool replay = false) {
    const auto hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window_));
    const bool reset = frame == schedule.clear && !replay;
    // Vulkan metadata persists for the swapchain. Retire it and leave the new
    // chain untouched. An all-zero payload would still be a metadata update.
    if (reset && !new_buffers) {
      Resize(size);
      new_buffers = true;
    }
    if (new_buffers) {
      std::printf("{\"event\":\"signal\",\"frame\":%u,\"hwnd\":%llu,\"qpc\":%lld,\"return_qpc\":%lld,"
                  "\"vk_result\":%d", frame, hwnd, create_start_, create_end_, static_cast<int>(create_result_));
      PrintSignal();
      std::puts("}");
      std::fflush(stdout);
    }
    if (signal_ != Signal::HDR10 || schedule.disabled) return;
    if (reset) {
      std::printf("{\"event\":\"metadata_reset\",\"stage\":\"recreate_without_metadata\",\"frame\":%u,"
                  "\"hwnd\":%llu,\"qpc\":%lld,\"return_qpc\":%lld,\"vk_swapchain_generation\":%u,"
                  "\"setter_called\":false}\n", frame, hwnd, rebuild_start_, create_end_, generation_);
      std::fflush(stdout);
    }
    const auto stage = schedule.Stage(frame);
    const auto metadata = VulkanMetadata(stage);
    if (!metadata) return;
    const bool changed = stage == MetadataStage::CHANGE;
    const bool via_instance = set_instance_ && (changed || !set_device_);
    const auto set = via_instance ? set_instance_ : set_device_;
    Check(set != nullptr, "missing Vulkan HDR metadata setter");
    const auto before = Qpc();
    set(gpu_.device, 1, &chain_, &*metadata);
    const auto after = Qpc();
    // vkSetHdrMetadataEXT returns void. The bridge and the presentation target
    // must supply their own evidence of receipt and application.
    std::printf("{\"event\":\"%s\",\"stage\":\"%s\",\"api\":\"vkSetHdrMetadataEXT\",\"proc\":\"%s\","
                "\"frame\":%u,\"hwnd\":%llu,\"qpc\":%lld,\"return_qpc\":%lld,\"vk_swapchain_generation\":%u,"
                "\"new_buffers\":%u,\"bytes\":%zu,\"mastering_max_nits\":%.0f,\"mastering_min_0001_nits\":%.0f,"
                "\"max_cll\":%.0f,\"max_fall\":%.0f}\n",
                replay ? "metadata_reapply" : "metadata", changed ? "change" : "initial",
                via_instance ? "vkGetInstanceProcAddr" : "vkGetDeviceProcAddr",
                frame, hwnd, before, after, generation_, static_cast<unsigned>(new_buffers), sizeof(*metadata),
                metadata->maxLuminance, metadata->minLuminance * 10000., metadata->maxContentLightLevel,
                metadata->maxFrameAverageLightLevel);
    std::fflush(stdout);
  }

  void Draw(const Pattern& pattern, uint32_t frame, bool still) override {
    if (suboptimal_) {
      // An acquired SUBOPTIMAL image still has to consume the semaphore.
      // Rebuild on the next draw only when there is a real extent change.
      const auto change = std::exchange(suboptimal_, std::nullopt);
      const auto client = ClientSize();
      if (client.width != size_.width || client.height != size_.height) throw *change;
    }
    constexpr uint64_t timeout_ns = 5000000000ULL;
    Require(gpu_.DeviceProc<PFN_vkWaitForFences>("vkWaitForFences")(gpu_.device, 1, &done_, VK_TRUE, timeout_ns), "wait upload");
    if (depth_schedule_.camera) {
      pattern.Draw(static_cast<uint8_t*>(mapped_) + ColorOffset(), size_.width * image_.Bytes(), size_, frame, still, true);
    } else {
      image_.Draw(pattern, mapped_, size_.width * image_.Bytes(), size_, frame, still);
    }
    if (format_.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) {
      SwapRedBlue10(mapped_, static_cast<size_t>(size_.width) * size_.height);
    }
    const auto before = Qpc();
    const auto acquired = gpu_.DeviceProc<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR")(
        gpu_.device, chain_, timeout_ns, acquired_, VK_NULL_HANDLE, &index_);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) throw VulkanSurfaceChange{"acquire", acquired, before, Qpc()};
    if (acquired == VK_SUBOPTIMAL_KHR) suboptimal_ = VulkanSurfaceChange{"acquire", acquired, before, Qpc()};
    if (acquired == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) {
      exclusive_ = false;
      TraceFse("image_lost", acquired);
    }
    if (acquired != VK_SUBOPTIMAL_KHR) Require(acquired, "acquire");
    const auto cmd = gpu_.command_buffer;
    Require(gpu_.DeviceProc<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(cmd, 0), "reset upload list");
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    Require(gpu_.DeviceProc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(cmd, &begin), "begin upload");
    VkImageMemoryBarrier barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = images_.at(index_), .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    const auto transition = gpu_.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    transition(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    const VkBufferImageCopy copy{.bufferOffset = ColorOffset(), .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {size_.width, size_.height, 1}};
    gpu_.DeviceProc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(
        cmd, upload_, barrier.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    const bool draw_depth = scene_fields_ || depth_schedule_.DrawAt(frame);
    VkPipelineStageFlags color_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    if (draw_depth) {
      // The RenderPass loads the color uploaded into this acquired image.
      color_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      transition(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, color_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
      const auto pan = still ? 0u : frame;
      const auto box = depth_schedule_.camera ? Pattern::Foreground(size_, pan, true) : DepthScene::Foreground(signal_, size_, pan);
      if (depth_schedule_.camera) {
        // The same fence protects the coherent upload and its vertex uniforms.
        const VulkanDepthScene::CameraInput camera{
            DepthScene::Matrices(size_, box, depth_schedule_.reversed), DepthScene::Bounds(size_, box, true)};
        std::memcpy(mapped_, &camera, sizeof(camera));
      }
      depth_.Draw(cmd, index_, size_, box, depth_schedule_, pan, consecutive_);
      barrier.srcAccessMask = barrier.dstAccessMask;
    }
    barrier.dstAccessMask = 0;
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    transition(cmd, color_stage, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    Require(gpu_.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(cmd), "end upload");
    Require(gpu_.DeviceProc<PFN_vkResetFences>("vkResetFences")(gpu_.device, 1, &done_), "reset upload");
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    // Present waits retire per acquired image, independently from the upload fence.
    const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1,
        .pWaitSemaphores = &acquired_, .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &cmd,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &rendered_[index_]};
    Require(gpu_.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit")(gpu_.queue, 1, &submit, done_), "submit upload");
    depth_.bound = draw_depth;
  }

  HRESULT Present() override {
    const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
        .pWaitSemaphores = &rendered_[index_], .swapchainCount = 1, .pSwapchains = &chain_, .pImageIndices = &index_};
    const auto before = Qpc();
    const auto result = gpu_.DeviceProc<PFN_vkQueuePresentKHR>("vkQueuePresentKHR")(gpu_.queue, &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) throw VulkanSurfaceChange{"present", result, before, Qpc()};
    if (result == VK_SUBOPTIMAL_KHR) suboptimal_ = VulkanSurfaceChange{"present", result, before, Qpc()};
    if (result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) {
      exclusive_ = false;
      TraceFse("present_lost", result);
    }
    if (result != VK_SUBOPTIMAL_KHR) Require(result, "present");
    // A failed Present can retry the same stamp after a swapchain rebuild.
    if (depth_schedule_.camera && depth_.bound) ++depth_.camera_frames;
    if (scene_fields_ && depth_.bound) {
      ++fields_.frames;
      fields_.resets += !consecutive_;
      consecutive_ = true;
    }
    return (result == VK_SUCCESS ? S_OK : S_FALSE);
  }

  void PrintPresentMode() const override {
    const char* mode = "FIFO";
    if (mode_ == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = "IMMEDIATE";
    if (mode_ == VK_PRESENT_MODE_MAILBOX_KHR) mode = "MAILBOX";
    std::printf(",\"vk_present_mode\":\"%s\",\"vk_immediate_supported\":%u,\"vk_mailbox_supported\":%u",
                mode, static_cast<unsigned>(immediate_), static_cast<unsigned>(mailbox_));
    PrintSignal();
  }

 private:
  void TraceFse(const char* operation, VkResult result, VkSwapchainKHR old = VK_NULL_HANDLE) {
    if (fse_ == Fse::OFF) return;
    // Application-side observations cannot attest to native or physical
    // fullscreen when a Vulkan layer is present. Match the layer's receipt.
    const auto qpc = Qpc();
    char wsi[192] = "null";
    TraceVulkanWsi(wsi, gpu_.device, chain_, window_);
    char line[768]{};
    std::snprintf(line, sizeof(line), "{\"event\":\"vk_fse\",\"operation\":\"%s\",\"qpc\":%lld,\"hwnd\":%llu,"
                "\"requested\":\"%s\",\"attempt\":\"%s\",\"supported\":%u,\"api_acquired\":%u,"
                "\"physical_exclusive\":null,\"vk_result\":%d,\"vk_swapchain_generation\":%u,"
                "\"swapchain\":%llu,\"old_swapchain\":%llu,\"wsi\":%s}\n",
                operation, qpc, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window_)),
                VulkanFullscreenName(fse_), VulkanFullscreenName(attempt_), static_cast<unsigned>(supported_),
                static_cast<unsigned>(exclusive_), static_cast<int>(result), generation_, vk::ApiHandle(chain_), vk::ApiHandle(old), wsi);
    if (!trace_ready_) {
      pending_trace_.append(line);
      return;
    }
    std::fputs(line, stdout);
    std::fflush(stdout);
  }

  void PrintSignal() const {
    std::printf(",\"vk_format\":%u,\"vk_color_space\":%u,\"vk_rb_swizzle\":%u,\"vk_swapchain_generation\":%u,"
                "\"vk_ext_swapchain_colorspace\":%u,\"vk_ext_hdr_metadata\":%u",
                static_cast<unsigned>(format_.format), static_cast<unsigned>(format_.colorSpace),
                static_cast<unsigned>(format_.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32), generation_,
                static_cast<unsigned>(ExtendedColor(signal_)), static_cast<unsigned>(set_device_ || set_instance_));
    if (fse_ != Fse::OFF) {
      std::printf(",\"vk_fse_requested\":\"%s\",\"vk_fse_attempt\":\"%s\",\"vk_fse_api_acquired\":%u,"
                  "\"vk_fse_physical_exclusive\":null,\"vk_fse_fallback\":%u", VulkanFullscreenName(fse_),
                  VulkanFullscreenName(attempt_), static_cast<unsigned>(exclusive_), static_cast<unsigned>(attempt_ != fse_));
    }
  }

  VkSwapchainKHR ReleaseChain(bool replace = false) {
    if (!chain_) return VK_NULL_HANDLE;
    const auto idle = gpu_.DeviceProc<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(gpu_.device);
    if (replace) Require(idle, "wait for retired Vulkan swapchain");
    depth_.Reset();
    if (exclusive_) {
      const auto result = release_exclusive_(gpu_.device, chain_);
      if (result == VK_SUCCESS) exclusive_ = false;
      TraceFse("release", result);
      if (result != VK_SUCCESS) release_result_ = result;
      exclusive_ = false;
    }
    if (mapped_) {
      gpu_.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(gpu_.device, memory_);
      mapped_ = nullptr;
    }
    gpu_.DeviceProc<PFN_vkDestroyBuffer>("vkDestroyBuffer")(gpu_.device, upload_, nullptr);
    gpu_.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory")(gpu_.device, memory_, nullptr);
    gpu_.DeviceProc<PFN_vkDestroyFence>("vkDestroyFence")(gpu_.device, done_, nullptr);
    const auto destroy = gpu_.DeviceProc<PFN_vkDestroySemaphore>("vkDestroySemaphore");
    destroy(gpu_.device, acquired_, nullptr);
    for (auto ready : rendered_) {
      destroy(gpu_.device, ready, nullptr);
    }
    rendered_.clear();
    const auto retired = replace ? chain_ : VK_NULL_HANDLE;
    if (!replace) gpu_.DeviceProc<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR")(gpu_.device, chain_, nullptr);
    chain_ = VK_NULL_HANDLE;
    upload_ = VK_NULL_HANDLE;
    memory_ = VK_NULL_HANDLE;
    done_ = VK_NULL_HANDLE;
    acquired_ = VK_NULL_HANDLE;
    return retired;
  }

  Size size_{};
  VkExtent2D surface_extent_{};
  VulkanRecovery recovery_{};
  std::optional<VulkanSurfaceChange> suboptimal_;
  HWND window_;
  Signal signal_;
  SignalPattern image_;
  Fse fse_ = Fse::OFF;
  DepthSchedule depth_schedule_;
  bool scene_fields_ = false, consecutive_ = false;
  SceneFieldCounts fields_;
  Fse attempt_ = Fse::OFF;
  bool exclusive_ = false;
  bool supported_ = false;
  bool trace_ready_ = false;
  std::string pending_trace_;
  VkResult release_result_ = VK_SUCCESS;
  PFN_vkAcquireFullScreenExclusiveModeEXT acquire_exclusive_ = nullptr;
  PFN_vkReleaseFullScreenExclusiveModeEXT release_exclusive_ = nullptr;
  vk::VulkanContext gpu_;
  VulkanDepthScene depth_{gpu_};
  PFN_vkSetHdrMetadataEXT set_device_ = nullptr;
  PFN_vkSetHdrMetadataEXT set_instance_ = nullptr;
  VkSurfaceFormatKHR format_{};
  VkResult create_result_ = VK_NOT_READY;
  uint32_t generation_ = 0;
  int64_t rebuild_start_ = 0;
  int64_t create_start_ = 0;
  int64_t create_end_ = 0;
  VkSurfaceKHR surface_ = VK_NULL_HANDLE;
  VkSwapchainKHR chain_ = VK_NULL_HANDLE;
  VkPresentModeKHR mode_ = VK_PRESENT_MODE_FIFO_KHR;
  bool immediate_ = false;
  bool mailbox_ = false;
  std::vector<VkImage> images_;
  std::vector<VkSemaphore> rendered_;
  VkSemaphore acquired_ = VK_NULL_HANDLE;
  VkFence done_ = VK_NULL_HANDLE;
  VkBuffer upload_ = VK_NULL_HANDLE;
  VkDeviceMemory memory_ = VK_NULL_HANDLE;
  uint32_t index_ = 0;
  void* mapped_ = nullptr;
};

}  // namespace nr::test::source
