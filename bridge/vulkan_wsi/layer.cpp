/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "camera_log.hpp"
#include "contract.hpp"
#include "depth.hpp"
#include "../../temporal/scene_rule.hpp"
#define NR_NEXUS_VK_WSI_LAYER 1
#include "../vk_fullscreen.hpp"

namespace renodx::addons::dlss5::bridge::vulkan_wsi {
namespace {

using Fse = VulkanFullscreen;
using Handle = uint64_t;
namespace rules = scene_feed::database;

struct RuleOwner {
  std::shared_mutex mutex;
  HMODULE frontend = nullptr;
} rule_owner;

// The loader may keep this layer alive after the Bridge front end exits.
// Never keep a callback or a module reference between learning events.
void __stdcall ExchangeRules(uint32_t size, const rules::Key* key, rules::Evidence evidence,
                             const rules::Recipe* recipe, rules::Reading* reading) noexcept {
  HMODULE owner = nullptr;
  {
    std::shared_lock lock(rule_owner.mutex);
    owner = rule_owner.frontend;
  }
  HMODULE held = nullptr;
  if (!owner || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(owner), &held)) return;
  const auto exchange = std::bit_cast<rules::Exchange>(GetProcAddress(held, "NexusSceneRulesV1"));
  bool current = false;
  {
    std::shared_lock lock(rule_owner.mutex);
    current = held == owner && owner == rule_owner.frontend;
  }
  if (current && exchange) {
    auto source = *key;
    source.route = rules::Route::BRIDGE;
    exchange(size, &source, evidence, recipe, reading);
  }
  FreeLibrary(held);
}

template <typename T>
Handle Id(T value) {
  if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uintptr_t>(value);
  else return value;
}

// Physical devices share their instance dispatch table. Queues share their
// device dispatch table. Only the loader's dispatchable handles are read here.
template <typename T>
void* Key(T dispatchable) {
  return *reinterpret_cast<void* const*>(dispatchable);
}

struct Instance {
  VkInstance native{};
  PFN_vkGetInstanceProcAddr gipa{};
  PFN_GetPhysicalDeviceProcAddr gppa{};
  uint32_t api_version = VK_API_VERSION_1_0;
  PFN_vkGetPhysicalDeviceProperties2 properties{};
  PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR capabilities{};
  std::unordered_map<Handle, HWND> windows;
};

struct Swapchain {
  uint64_t generation = 0;
  HWND window = nullptr;
  Fse::Status status{};
  bool ambiguous = false;
  bool pq = false;
  VkHdrMetadataEXT metadata{};
};

// Only successful calls and actually ended passes are evidence. A private
// framebuffer referencing an application's image must be released before it.
#define NR_DEPTH_ENTRIES(X) \
  X(MapMemory, camera.Mapped) X(MapMemory2, camera.Mapped2) X(MapMemory2KHR, camera.Mapped2) \
  X(UnmapMemory, camera.Unmapped) X(UnmapMemory2, camera.Unmapped2) X(UnmapMemory2KHR, camera.Unmapped2) \
  X(FreeMemory, camera.Freed) X(CreateBuffer, camera.Created) X(DestroyBuffer, camera.Destroyed) \
  X(BindBufferMemory, camera.Bound) X(BindBufferMemory2, camera.Bound2) X(BindBufferMemory2KHR, camera.Bound2) \
  X(CreateDescriptorSetLayout, camera.LayoutCreated) X(DestroyDescriptorSetLayout, camera.LayoutDestroyed) \
  X(AllocateDescriptorSets, camera.Allocated) X(UpdateDescriptorSets, camera.Written) \
  X(CreateDescriptorUpdateTemplate, camera.TemplateCreated) X(CreateDescriptorUpdateTemplateKHR, camera.TemplateCreated) \
  X(DestroyDescriptorUpdateTemplate, camera.TemplateDestroyed) X(DestroyDescriptorUpdateTemplateKHR, camera.TemplateDestroyed) \
  X(UpdateDescriptorSetWithTemplate, camera.TemplateWritten) X(UpdateDescriptorSetWithTemplateKHR, camera.TemplateWritten) \
  X(CmdBindDescriptorSets, camera.Sets) X(CmdBindDescriptorSets2, camera.Sets2) X(CmdBindDescriptorSets2KHR, camera.Sets2) \
  X(CreateGraphicsPipelines, raster_pipelines.Created) X(DestroyPipeline, raster_pipelines.Destroyed) \
  X(CmdBindPipeline, PipelineBound) X(CmdSetDepthTestEnable, DepthTest) X(CmdSetDepthTestEnableEXT, DepthTest) \
  X(CmdSetDepthCompareOp, DepthCompare) X(CmdSetDepthCompareOpEXT, DepthCompare) \
  X(CmdSetViewport, camera.Viewport) X(CmdSetViewportWithCount, camera.Viewports) X(CmdSetViewportWithCountEXT, camera.Viewports) \
  X(CreateImage, ImageCreated) X(DestroyImage, ImageDestroyed) \
  X(CreateImageView, ViewCreated) X(DestroyImageView, ViewDestroyed) \
  X(CreateRenderPass, PassCreated) X(CreateRenderPass2, PassCreated) X(CreateRenderPass2KHR, PassCreated) \
  X(DestroyRenderPass, PassDestroyed) X(CreateFramebuffer, FramebufferCreated) X(DestroyFramebuffer, FramebufferDestroyed) \
  X(CreateCommandPool, PoolCreated) X(AllocateCommandBuffers, Allocate) X(FreeCommandBuffers, Release) X(DestroyCommandPool, DestroyPool) \
  X(ResetCommandPool, ResetPool) X(ResetCommandBuffer, Reset) X(BeginCommandBuffer, Begin) \
  X(CmdBeginRendering, BeginDynamic) X(CmdBeginRenderingKHR, BeginDynamic) \
  X(CmdEndRendering, EndPass) X(CmdEndRenderingKHR, EndPass) \
  X(CmdBeginRenderPass, BeginPass) X(CmdBeginRenderPass2, BeginPass) X(CmdBeginRenderPass2KHR, BeginPass) \
  X(CmdEndRenderPass, EndPass) X(CmdEndRenderPass2, EndPass) X(CmdEndRenderPass2KHR, EndPass) \
  X(CmdClearAttachments, ClearedInside) X(CmdClearDepthStencilImage, ClearedDepth) \
  X(CmdDraw, Draw) X(CmdDrawIndexed, Draw) X(CmdDrawIndirect, Indirect) X(CmdDrawIndexedIndirect, Indirect) \
  X(CmdSetEvent, EarlySignal) X(CmdSetEvent2, EarlySignal) X(CmdSetEvent2KHR, EarlySignal) \
  X(CmdResetEvent, EarlySignal) X(CmdResetEvent2, EarlySignal) X(CmdResetEvent2KHR, EarlySignal) \
  X(CmdWriteTimestamp, EarlySignal) X(CmdWriteTimestamp2, EarlySignal) X(CmdWriteTimestamp2KHR, EarlySignal) \
  X(CmdEndQuery, EarlySignal) X(CmdEndQueryIndexedEXT, EarlySignal) X(CmdExecuteCommands, EarlySignal) \
  X(QueueSubmit, Submit) X(QueueSubmit2, Submit) X(QueueSubmit2KHR, Submit)

struct DepthDispatch {
#define NR_DEPTH_MEMBER(fn, event) PFN_vk##fn fn{};
  NR_DEPTH_ENTRIES(NR_DEPTH_MEMBER)
#undef NR_DEPTH_MEMBER
  void Load(VkDevice device, PFN_vkGetDeviceProcAddr resolve) {
#define NR_DEPTH_LOAD(fn, event) fn = std::bit_cast<PFN_vk##fn>(resolve(device, "vk" #fn));
    NR_DEPTH_ENTRIES(NR_DEPTH_LOAD)
#undef NR_DEPTH_LOAD
  }
};

struct Device {
  DepthDispatch dispatch;
  DepthSource depth;
  std::shared_ptr<Instance> instance;
  VkPhysicalDevice physical{};
  VkDevice native{};
  PFN_vkGetDeviceProcAddr gdpa{};
  PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR GetPhysicalDeviceSurfaceCapabilities2KHR{};
  PFN_vkGetPhysicalDeviceSurfaceFormats2KHR GetPhysicalDeviceSurfaceFormats2KHR{};
  PFN_vkGetPhysicalDeviceSurfacePresentModes2EXT GetPhysicalDeviceSurfacePresentModes2EXT{};
  PFN_vkGetDeviceGroupSurfacePresentModes2EXT GetDeviceGroupSurfacePresentModes2EXT{};
  PFN_vkAcquireNextImageKHR acquire{};
  PFN_vkAcquireNextImage2KHR acquire2{};
  PFN_vkQueuePresentKHR present{};
  PFN_vkWaitForPresentKHR wait{};
  PFN_vkWaitForPresent2KHR wait2{};
  PFN_vkGetSwapchainStatusKHR status{};
  PFN_vkAcquireFullScreenExclusiveModeEXT enter{};
  PFN_vkReleaseFullScreenExclusiveModeEXT leave{};
  PFN_vkSetHdrMetadataEXT set_hdr{};
  bool fse = false;
  bool hdr = false;
  bool attached = false;
  struct Policy {
    uint32_t mode = 0;
    uint32_t target = 0;
  } owners[2]{};
  std::unordered_map<Handle, Swapchain> chains;

  uint32_t WindowMode(HWND window) const {
    for (int i = 1; i >= 0; --i) {
      const auto& policy = owners[i];
      if (policy.mode && (!policy.target || policy.target == HandleToULong(window))) return policy.mode;
    }
    return 0;
  }
};

// Serialize registry changes and receipt copies only. Never hold this lock
// across a downstream command, a call into the loader or a Win32 window query.
std::mutex registry;
std::unordered_map<void*, std::shared_ptr<Instance>> instances;
std::unordered_map<void*, std::shared_ptr<Device>> devices;
uint64_t serial = 0;

template <typename T, typename Dispatchable>
std::shared_ptr<T> Find(const std::unordered_map<void*, std::shared_ptr<T>>& objects, Dispatchable object) {
  std::lock_guard lock(registry);
  const auto it = objects.find(Key(object));
  return it != objects.end() ? it->second : nullptr;
}

// Device destruction is externally synchronized with every command on it.
// Avoid a registry lock on each draw, including when observation is disabled.
std::atomic_uint64_t dispatch_epoch{0};
template <typename T>
Device& DepthDevice(T handle) {
  thread_local void* previous = nullptr;
  thread_local Device* current = nullptr;
  thread_local uint64_t epoch = 0;
  const auto now = dispatch_epoch.load(std::memory_order_acquire);
  const auto key = Key(handle);
  if (!current || previous != key || epoch != now) {
    current = Find(devices, handle).get();
    previous = key;
    epoch = now;
  }
  return *current;
}

// Match the dispatch entry itself. Several non-dispatchable handles are
// the same integer type on Win32 and therefore share a function signature.
template <auto Entry>
inline constexpr bool release_before_dispatch = false;
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::DestroyImage> = true;
// Revoke mapped addresses while the application still owns them. A failed
// unmap can cost an observation, never a read through a dangling pointer.
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::UnmapMemory> = true;
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::UnmapMemory2> = true;
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::UnmapMemory2KHR> = true;
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::FreeMemory> = true;
// Apply the offset before the actual draw, while the pipeline and original
// viewport state still belong to that draw.
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::CmdDraw> = true;
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::CmdDrawIndexed> = true;
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::CmdDrawIndirect> = true;
template <>
inline constexpr bool release_before_dispatch<&DepthDispatch::CmdDrawIndexedIndirect> = true;

template <typename Signature, auto Entry, auto Event>
struct DepthHook;

template <auto Entry, auto Event, typename R, typename T, typename... Args>
struct DepthHook<R(VKAPI_PTR*)(T, Args...), Entry, Event> {
  static R VKAPI_CALL Invoke(T object, Args... args) {
    auto& device = DepthDevice(object);
    [[maybe_unused]] const auto notify = [&] {
      if (!device.depth.attached.load(std::memory_order_acquire)) return;
      if constexpr (!std::is_same_v<T, VkQueue>) {
        try {
          Event(device.depth, object, args...);
          using Function = R(VKAPI_PTR*)(T, Args...);
          if constexpr (std::is_same_v<Function, PFN_vkCmdSetViewport>) {
            if (auto* raster = device.depth.Raster(object)) raster->Viewports(args..., device.dispatch.*Entry, nullptr);
          } else if constexpr (std::is_same_v<Function, PFN_vkCmdSetViewportWithCountEXT>) {
            if (auto* raster = device.depth.Raster(object)) raster->Viewports(0, args..., nullptr, device.dispatch.*Entry);
          }
        } catch (...) {}
      }
    };
    if constexpr (std::is_same_v<R(VKAPI_PTR*)(T, Args...), PFN_vkCmdBeginRendering>) {
      const bool keep = device.depth.attached.load(std::memory_order_acquire) && device.depth.BeginDynamic(object, args...);
      return scene::ForwardRendering(device.dispatch.*Entry, object, args..., keep);
    } else if constexpr (std::is_same_v<T, VkQueue>) {
      return device.depth.Submit(object, args..., device.dispatch.*Entry);
    } else if constexpr (std::is_void_v<R>) {
      if constexpr (release_before_dispatch<Entry>) notify();
      (device.dispatch.*Entry)(object, args...);
      if constexpr (!release_before_dispatch<Entry>) notify();
    } else {
      if constexpr (release_before_dispatch<Entry>) notify();
      const auto result = (device.dispatch.*Entry)(object, args...);
      if constexpr (!release_before_dispatch<Entry>) {
        if (result == VK_SUCCESS) notify();
      }
      return result;
    }
  }
};

PFN_vkVoidFunction DepthEntry(const char* name, PFN_vkVoidFunction next) {
#define NR_DEPTH_ENTRY(fn, event) \
  if (std::strcmp(name, "vk" #fn) == 0) { \
    using Hook = DepthHook<PFN_vk##fn, &DepthDispatch::fn, [](DepthSource& depth, auto... args) { depth.event(args...); }>; \
    return std::bit_cast<PFN_vkVoidFunction>(&Hook::Invoke); \
  }
  NR_DEPTH_ENTRIES(NR_DEPTH_ENTRY)
#undef NR_DEPTH_ENTRY
#undef NR_DEPTH_ENTRIES
  return next;
}

template <typename Link>
Link* NextLink(const void* next, VkStructureType type) {
  for (auto* node = static_cast<const VkBaseInStructure*>(next); node; node = node->pNext) {
    if (node->sType != type) continue;
    auto* link = reinterpret_cast<Link*>(const_cast<VkBaseInStructure*>(node));
    if (link->function == VK_LAYER_LINK_INFO && link->u.pLayerInfo) return link;
  }
  return nullptr;
}

VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator,
                                   VkInstance* out) {
  auto* link = NextLink<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
  if (!link) return VK_ERROR_INITIALIZATION_FAILED;
  auto* next = link->u.pLayerInfo;
  const auto gipa = next->pfnNextGetInstanceProcAddr;
  const auto gppa = next->pfnNextGetPhysicalDeviceProcAddr;
  const auto create = std::bit_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
  if (!create) return VK_ERROR_INITIALIZATION_FAILED;
  link->u.pLayerInfo = next->pNext;
  const auto result = create(info, allocator, out);
  if (result != VK_SUCCESS) return result;
  try {
    auto state = std::make_shared<Instance>();
    state->native = *out;
    state->gipa = gipa;
    state->gppa = gppa;
    if (info->pApplicationInfo && info->pApplicationInfo->apiVersion)
      state->api_version = info->pApplicationInfo->apiVersion;
    if (state->api_version >= VK_API_VERSION_1_1)
      state->properties = std::bit_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(*out, "vkGetPhysicalDeviceProperties2"));
    for (uint32_t i = 0; !state->properties && i < info->enabledExtensionCount; ++i) {
      if (!std::strcmp(info->ppEnabledExtensionNames[i], VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
        state->properties = std::bit_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(*out, "vkGetPhysicalDeviceProperties2KHR"));
    }
    state->capabilities = std::bit_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
        gipa(*out, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    std::lock_guard lock(registry);
    instances.emplace(Key(*out), std::move(state));
  } catch (const std::bad_alloc&) {
    std::bit_cast<PFN_vkDestroyInstance>(gipa(*out, "vkDestroyInstance"))(*out, allocator);
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
  return result;
}

void VKAPI_CALL DestroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator) {
  if (!instance) return;
  auto state = Find(instances, instance);
  const auto destroy = std::bit_cast<PFN_vkDestroyInstance>(state->gipa(instance, "vkDestroyInstance"));
  {
    std::lock_guard lock(registry);
    instances.erase(Key(instance));
  }
  destroy(instance, allocator);
}

VkResult VKAPI_CALL CreateWin32SurfaceKHR(VkInstance instance, const VkWin32SurfaceCreateInfoKHR* info,
                                         const VkAllocationCallbacks* allocator, VkSurfaceKHR* out) {
  auto state = Find(instances, instance);
  const auto create = std::bit_cast<PFN_vkCreateWin32SurfaceKHR>(state->gipa(instance, "vkCreateWin32SurfaceKHR"));
  const auto result = create(instance, info, allocator, out);
  if (result == VK_SUCCESS) {
    try {
      std::lock_guard lock(registry);
      state->windows.emplace(Id(*out), info->hwnd);
    } catch (const std::bad_alloc&) {
      // Missing attribution must not break native presentation.
    }
  }
  return result;
}

void VKAPI_CALL DestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks* allocator) {
  auto state = Find(instances, instance);
  const auto destroy = std::bit_cast<PFN_vkDestroySurfaceKHR>(state->gipa(instance, "vkDestroySurfaceKHR"));
  {
    std::lock_guard lock(registry);
    state->windows.erase(Id(surface));
  }
  destroy(instance, surface, allocator);
}

VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                 const VkAllocationCallbacks* allocator, VkDevice* out) {
  auto* link = NextLink<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
  const auto parent = Find(instances, physical);
  if (!link || !parent) return VK_ERROR_INITIALIZATION_FAILED;
  auto* next = link->u.pLayerInfo;
  const auto gipa = next->pfnNextGetInstanceProcAddr;
  const auto gdpa = next->pfnNextGetDeviceProcAddr;
  const auto create = std::bit_cast<PFN_vkCreateDevice>(gipa(parent->native, "vkCreateDevice"));
  if (!create || !gdpa) return VK_ERROR_INITIALIZATION_FAILED;
  link->u.pLayerInfo = next->pNext;
  const auto result = create(physical, info, allocator, out);
  if (result != VK_SUCCESS) return result;
  try {
    auto state = std::make_shared<Device>();
    state->instance = parent;
    state->physical = physical;
    state->native = *out;
    state->gdpa = gdpa;
    state->dispatch.Load(*out, gdpa);
    state->depth.Bind(*out, physical, *info, gdpa, std::bit_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(parent->native, "vkGetPhysicalDeviceMemoryProperties")), parent->properties, parent->api_version,
        std::bit_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(gipa(parent->native, "vkGetPhysicalDeviceImageFormatProperties")));
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
      const auto* name = info->ppEnabledExtensionNames[i];
      state->fse |= std::strcmp(name, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME) == 0;
      state->hdr |= std::strcmp(name, VK_EXT_HDR_METADATA_EXTENSION_NAME) == 0;
    }
    state->acquire = std::bit_cast<PFN_vkAcquireNextImageKHR>(gdpa(*out, "vkAcquireNextImageKHR"));
    state->acquire2 = std::bit_cast<PFN_vkAcquireNextImage2KHR>(gdpa(*out, "vkAcquireNextImage2KHR"));
    state->present = std::bit_cast<PFN_vkQueuePresentKHR>(gdpa(*out, "vkQueuePresentKHR"));
    state->wait = std::bit_cast<PFN_vkWaitForPresentKHR>(gdpa(*out, "vkWaitForPresentKHR"));
    state->wait2 = std::bit_cast<PFN_vkWaitForPresent2KHR>(gdpa(*out, "vkWaitForPresent2KHR"));
    state->status = std::bit_cast<PFN_vkGetSwapchainStatusKHR>(gdpa(*out, "vkGetSwapchainStatusKHR"));
    state->enter = std::bit_cast<PFN_vkAcquireFullScreenExclusiveModeEXT>(gdpa(*out, "vkAcquireFullScreenExclusiveModeEXT"));
    state->leave = std::bit_cast<PFN_vkReleaseFullScreenExclusiveModeEXT>(gdpa(*out, "vkReleaseFullScreenExclusiveModeEXT"));
    state->set_hdr = std::bit_cast<PFN_vkSetHdrMetadataEXT>(gdpa(*out, "vkSetHdrMetadataEXT"));
    state->fse = state->fse && state->enter && state->leave;
    state->hdr = state->hdr && state->set_hdr;
    if (state->fse) {
      state->GetPhysicalDeviceSurfaceCapabilities2KHR = std::bit_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
          gipa(parent->native, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
      state->GetPhysicalDeviceSurfaceFormats2KHR = std::bit_cast<PFN_vkGetPhysicalDeviceSurfaceFormats2KHR>(
          gipa(parent->native, "vkGetPhysicalDeviceSurfaceFormats2KHR"));
      state->GetPhysicalDeviceSurfacePresentModes2EXT = std::bit_cast<PFN_vkGetPhysicalDeviceSurfacePresentModes2EXT>(
          gipa(parent->native, "vkGetPhysicalDeviceSurfacePresentModes2EXT"));
      state->GetDeviceGroupSurfacePresentModes2EXT = std::bit_cast<PFN_vkGetDeviceGroupSurfacePresentModes2EXT>(
          gdpa(*out, "vkGetDeviceGroupSurfacePresentModes2EXT"));
    }
    std::lock_guard lock(registry);
    devices.emplace(Key(*out), std::move(state));
  } catch (const std::bad_alloc&) {
    std::bit_cast<PFN_vkDestroyDevice>(gdpa(*out, "vkDestroyDevice"))(*out, allocator);
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
  return result;
}

void VKAPI_CALL DestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator) {
  if (!device) return;
  const auto state = Find(devices, device);
  const auto destroy = std::bit_cast<PFN_vkDestroyDevice>(state->gdpa(device, "vkDestroyDevice"));
  {
    std::lock_guard lock(registry);
    devices.erase(Key(device));
    dispatch_epoch.fetch_add(1, std::memory_order_release);
  }
  state->depth.Destroy();
  destroy(device, allocator);
}

// The borderless policy is scoped to a top-level source window in this process.
bool SourceWindow(HWND window) {
  DWORD pid = 0;
  return window && GetWindowThreadProcessId(window, &pid) && pid == GetCurrentProcessId()
      && GetAncestor(window, GA_ROOT) == window && !(GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD)
      && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE));
}

// Report the actual availability of exclusive access before a game allocates
// an application-controlled chain. The query has no logical device argument.
// Preserve the driver's answer before attach or when possible owners differ.
VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice physical,
    const VkPhysicalDeviceSurfaceInfo2KHR* info, VkSurfaceCapabilities2KHR* caps) {
  const auto instance = Find(instances, physical);
  if (!instance || !instance->capabilities) return VK_ERROR_EXTENSION_NOT_PRESENT;
  const auto result = instance->capabilities(physical, info, caps);
  if (result != VK_SUCCESS) return result;
  auto* output = static_cast<VkBaseOutStructure*>(caps->pNext);
  while (output && output->sType != VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT) {
    output = output->pNext;
  }
  if (!output) return result;
  auto* fse = reinterpret_cast<VkSurfaceCapabilitiesFullScreenExclusiveEXT*>(output);
  if (!fse->fullScreenExclusiveSupported) return result;
  HWND target = nullptr;
  {
    std::lock_guard lock(registry);
    const auto surface = instance->windows.find(Id(info->surface));
    if (surface == instance->windows.end()) return result;
    for (const auto& [key, device] : devices) {
      if (device->instance != instance || device->physical != physical || !device->fse) continue;
      if (!device->attached || device->WindowMode(surface->second) != 1) return result;
      target = surface->second;
    }
  }
  if (SourceWindow(target)) fse->fullScreenExclusiveSupported = VK_FALSE;
  return result;
}

VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                      const VkAllocationCallbacks* allocator, VkSwapchainKHR* out) {
  const auto state = Find(devices, device);
  const auto create = std::bit_cast<PFN_vkCreateSwapchainKHR>(state->gdpa(device, "vkCreateSwapchainKHR"));
  Swapchain chain{};
  state->depth.Retire(Id(info->oldSwapchain));
  uint32_t mode = 0;
  {
    std::lock_guard lock(registry);
    // oldSwapchain is retired on *attempt*, even when the next create fails.
    // An acquired image can still be presented, but its receipt cannot be reused.
    if (info->oldSwapchain) state->chains.erase(Id(info->oldSwapchain));
    if (state->attached && !(info->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR)) {
      const auto it = state->instance->windows.find(Id(info->surface));
      if (it != state->instance->windows.end()) chain.window = it->second;
      mode = state->WindowMode(chain.window);
    }
  }
  if (!chain.window) return create(device, info, allocator, out);
  chain.pq = state->hdr && info->imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
  Fse::Request request{};
  auto local = *info;
  if (state->fse) {
    request.Prepare(local, mode && SourceWindow(chain.window) ? mode : 0u);
    request.Apply(*state, state->physical, device, local);
    chain.status = request.status;
    chain.status.available = request.known;
  }
  const auto result = create(device, chain.status.applied ? &local : info, allocator, out);
  if (result == VK_SUCCESS && (chain.pq || chain.status.available)) {
    try {
      std::lock_guard lock(registry);
      chain.generation = ++serial;
      state->chains.insert_or_assign(Id(*out), chain);
    } catch (const std::bad_alloc&) {
      // With no receipt, do not report a mode or synthesize metadata.
    }
  }
  return result;
}

void VKAPI_CALL DestroySwapchainKHR(VkDevice device, VkSwapchainKHR chain, const VkAllocationCallbacks* allocator) {
  const auto state = Find(devices, device);
  const auto destroy = std::bit_cast<PFN_vkDestroySwapchainKHR>(state->gdpa(device, "vkDestroySwapchainKHR"));
  {
    std::lock_guard lock(registry);
    state->chains.erase(Id(chain));
  }
  state->depth.Retire(Id(chain));
  destroy(device, chain, allocator);
}

void VKAPI_CALL SetHdrMetadataEXT(VkDevice device, uint32_t count, const VkSwapchainKHR* chains,
                                  const VkHdrMetadataEXT* metadata) {
  const auto state = Find(devices, device);
  state->set_hdr(device, count, chains, metadata);
  std::lock_guard lock(registry);
  for (uint32_t i = 0; i < count; ++i) {
    auto it = state->chains.find(Id(chains[i]));
    if (it == state->chains.end() || !it->second.pq) continue;
    // A void Vulkan call supplies a request, not proof of display acceptance.
    it->second.metadata = metadata[i].sType == VK_STRUCTURE_TYPE_HDR_METADATA_EXT && !metadata[i].pNext
        ? metadata[i] : VkHdrMetadataEXT{};
  }
}

VkResult Exclusive(VkDevice device, VkSwapchainKHR chain, bool acquire) {
  const auto state = Find(devices, device);
  HWND candidate = nullptr;
  if (acquire) {
    std::lock_guard lock(registry);
    auto it = state->chains.find(Id(chain));
    if (it != state->chains.end() && Fse::Block(it->second.status, state->WindowMode(it->second.window))) {
      candidate = it->second.window;
    }
  }
  const bool blocked = candidate && SourceWindow(candidate);
  const auto result = blocked ? VK_ERROR_INITIALIZATION_FAILED :
      acquire ? state->enter(device, chain) : state->leave(device, chain);
  std::lock_guard lock(registry);
  auto it = state->chains.find(Id(chain));
  if (it != state->chains.end()) {
    auto& status = it->second.status;
    status.blocked = status.applied = blocked;
    status.result = result;
    if (acquire) status.intent = true;
    if (result == VK_SUCCESS) {
      it->second.ambiguous = false;
      status.acquired = status.intent = acquire;
    }
  }
  return result;
}

VkResult VKAPI_CALL AcquireFullScreenExclusiveModeEXT(VkDevice device, VkSwapchainKHR chain) {
  return Exclusive(device, chain, true);
}

VkResult VKAPI_CALL ReleaseFullScreenExclusiveModeEXT(VkDevice device, VkSwapchainKHR chain) {
  return Exclusive(device, chain, false);
}

VkResult Observe(Device& state, VkSwapchainKHR chain, VkResult result) {
  if (result != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) return result;
  std::lock_guard lock(registry);
  auto it = state.chains.find(Id(chain));
  if (it != state.chains.end()) {
    it->second.ambiguous = false;
    it->second.status.acquired = false;
    it->second.status.result = result;
  }
  return result;
}

VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice device, VkSwapchainKHR chain, uint64_t timeout, VkSemaphore semaphore,
                                       VkFence fence, uint32_t* index) {
  const auto state = Find(devices, device);
  const auto result = state->acquire(device, chain, timeout, semaphore, fence, index);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) state->depth.Acquire(Id(chain), *index);
  return Observe(*state, chain, result);
}

VkResult VKAPI_CALL AcquireNextImage2KHR(VkDevice device, const VkAcquireNextImageInfoKHR* info, uint32_t* index) {
  const auto state = Find(devices, device);
  const auto result = state->acquire2(device, info, index);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) state->depth.Acquire(Id(info->swapchain), *index);
  return Observe(*state, info->swapchain, result);
}

VkResult VKAPI_CALL GetSwapchainStatusKHR(VkDevice device, VkSwapchainKHR chain) {
  const auto state = Find(devices, device);
  return Observe(*state, chain, state->status(device, chain));
}

VkResult VKAPI_CALL WaitForPresentKHR(VkDevice device, VkSwapchainKHR chain, uint64_t id, uint64_t timeout) {
  const auto state = Find(devices, device);
  return Observe(*state, chain, state->wait(device, chain, id, timeout));
}

VkResult VKAPI_CALL WaitForPresent2KHR(VkDevice device, VkSwapchainKHR chain, const VkPresentWait2InfoKHR* info) {
  const auto state = Find(devices, device);
  return Observe(*state, chain, state->wait2(device, chain, info));
}

VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
  const auto state = Find(devices, queue);
  const auto result = state->present(queue, info);
  state->depth.Presented(queue, *info);
  // A surface loss or out-of-date image outranks an exclusive loss in the
  // aggregate. Never read pResults after failures to enqueue (e.g. OOM).
  if (!state->fse || (result != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT
      && result != VK_ERROR_SURFACE_LOST_KHR && result != VK_ERROR_OUT_OF_DATE_KHR)) return result;
  if (info->pResults) {
    for (uint32_t i = 0; i < info->swapchainCount; ++i) {
      Observe(*state, info->pSwapchains[i], info->pResults[i]);
    }
  } else if (info->swapchainCount == 1) {
    Observe(*state, info->pSwapchains[0], result);
  } else {
    // Aggregate failure alone does not identify a chain. Suppress stale
    // "acquired" claims without converting this to a per-chain loss.
    std::lock_guard lock(registry);
    for (uint32_t i = 0; i < info->swapchainCount; ++i) {
      auto it = state->chains.find(Id(info->pSwapchains[i]));
      if (it != state->chains.end() && it->second.status.acquired) it->second.ambiguous = true;
    }
  }
  return result;
}

PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name);

// Both entry points can return device commands. Keep the downstream
// availability check for optional extensions and forward every unknown name.
PFN_vkVoidFunction DeviceEntry(const char* name, PFN_vkVoidFunction next) {
  if (!next) return nullptr;
#define NR_WSI_ENTRY(fn) if (std::strcmp(name, "vk" #fn) == 0) return std::bit_cast<PFN_vkVoidFunction>(&fn)
  NR_WSI_ENTRY(GetDeviceProcAddr);
  NR_WSI_ENTRY(DestroyDevice);
  NR_WSI_ENTRY(CreateSwapchainKHR);
  NR_WSI_ENTRY(DestroySwapchainKHR);
  NR_WSI_ENTRY(SetHdrMetadataEXT);
  NR_WSI_ENTRY(AcquireFullScreenExclusiveModeEXT);
  NR_WSI_ENTRY(ReleaseFullScreenExclusiveModeEXT);
  NR_WSI_ENTRY(QueuePresentKHR);
  NR_WSI_ENTRY(AcquireNextImageKHR);
  NR_WSI_ENTRY(AcquireNextImage2KHR);
  NR_WSI_ENTRY(GetSwapchainStatusKHR);
  NR_WSI_ENTRY(WaitForPresentKHR);
  NR_WSI_ENTRY(WaitForPresent2KHR);
  return DepthEntry(name, next);
}

PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name) {
  if (!device || !name) return nullptr;
  const auto state = Find(devices, device);
  return state ? DeviceEntry(name, state->gdpa(device, name)) : nullptr;
}

PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char* name) {
  if (!name) return nullptr;
  NR_WSI_ENTRY(GetInstanceProcAddr);
  NR_WSI_ENTRY(CreateInstance);
  NR_WSI_ENTRY(CreateDevice);
  if (!instance) return nullptr;
  const auto state = Find(instances, instance);
  if (!state) return nullptr;
  const auto next = state->gipa(instance, name);
  if (!next) return nullptr;
  NR_WSI_ENTRY(DestroyInstance);
  NR_WSI_ENTRY(CreateWin32SurfaceKHR);
  NR_WSI_ENTRY(DestroySurfaceKHR);
  NR_WSI_ENTRY(GetPhysicalDeviceSurfaceCapabilities2KHR);
#undef NR_WSI_ENTRY
  return DeviceEntry(name, next);
}

PFN_vkVoidFunction VKAPI_CALL GetPhysicalDeviceProcAddr(VkInstance instance, const char* name) {
  if (!instance || !name) return nullptr;
  const auto state = Find(instances, instance);
  const auto next = state && state->gppa ? state->gppa(instance, name) : nullptr;
  if (next && state->capabilities && std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0) {
    return std::bit_cast<PFN_vkVoidFunction>(&GetPhysicalDeviceSurfaceCapabilities2KHR);
  }
  return next;
}

}  // namespace

extern "C" void WINAPI NRNexusVulkanBindSceneRulesV1(HMODULE frontend, BOOL ready) noexcept {
  if (!frontend) return;
  std::unique_lock lock(rule_owner.mutex);
  if (!ready && rule_owner.frontend != frontend) return;
  rule_owner.frontend = (ready ? frontend : nullptr);
  rules::exchange.store(ready ? ExchangeRules : nullptr, std::memory_order_release);
}

extern "C" BOOL WINAPI NRNexusVulkanWsiV1(Request* request, uint32_t size) {
  if (!request || size != sizeof(Request)) return FALSE;
  std::lock_guard lock(registry);
  // Client-provided identities are values, not dispatchable pointers.
  for (const auto& [key, device] : devices) {
    if (Id(device->native) != request->device) continue;
    if (request->action == Request::Action::POLICY) {
      if (request->frontend > 1 || request->mode > 2) return FALSE;
      device->attached = true;
      if (request->frontend) {
        vk_camera::Open(device->native, true);
        device->depth.attached.store(true, std::memory_order_release);
      }
      device->owners[request->frontend] = {request->mode, request->window};
      return TRUE;
    }
    if (!device->attached) return FALSE;
    const auto it = device->chains.find(request->chain);
    if (it == device->chains.end()) return FALSE;
    const auto& chain = it->second;
    if (HandleToULong(chain.window) != request->window) return FALSE;
    if (request->action == Request::Action::METADATA) {
      if (!chain.pq || request->generation != chain.generation) return FALSE;
      request->flags = Request::PQ;
      if (chain.metadata.sType == VK_STRUCTURE_TYPE_HDR_METADATA_EXT) {
        request->flags |= Request::HDR;
        static_assert(sizeof(chain.metadata) - offsetof(VkHdrMetadataEXT, displayPrimaryRed) == sizeof(request->metadata));
        std::memcpy(request->metadata, &chain.metadata.displayPrimaryRed, sizeof(request->metadata));
      }
      return TRUE;
    }
    if (request->action != Request::Action::INSPECT || request->generation) return FALSE;
    request->generation = chain.generation;
    const auto& status = chain.status;
    request->flags = chain.pq ? Request::PQ : 0u;
    if (status.available && !chain.ambiguous) {
      request->flags |= Request::FSE | (status.intent ? Request::INTENT : 0u) | (status.applied ? Request::APPLIED : 0u)
          | (status.acquired ? Request::ACQUIRED : 0u) | (status.blocked ? Request::BLOCKED : 0u);
    }
    request->requested = status.requested;
    request->effective = status.effective;
    request->result = status.result;
    return TRUE;
  }
  return FALSE;
}

extern "C" BOOL WINAPI NRNexusVulkanDepthV1(DepthRequest* request, uint32_t size) {
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool probe = size == sizeof(DepthProbe) && request && request->action == DepthProbe::action;
#else
  constexpr bool probe = false;
#endif
  auto* layouts = (size == sizeof(LayoutRequest) ? reinterpret_cast<LayoutRequest*>(request) : nullptr);
  auto* audit = (layouts || size == sizeof(AuditRequest) ? reinterpret_cast<AuditRequest*>(request) : nullptr);
  auto* raster = audit || size == sizeof(RasterRequest) ? reinterpret_cast<RasterRequest*>(request) : nullptr;
  const bool extended = raster || size == sizeof(CameraRequest);
  const bool scene = request && (extended || size == sizeof(SceneRequest)) && request->action == DepthRequest::Action::SEAL;
  if (!request || (size != sizeof(DepthRequest) && !probe && !scene)) return FALSE;
  std::shared_ptr<Device> owner;
  {
    std::lock_guard lock(registry);
    for (const auto& [_, device] : devices) {
      if (Id(device->native) == request->device) {
        owner = device;
        break;
      }
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) return owner && owner->depth.ReadProbe(*reinterpret_cast<DepthProbe*>(request));
#endif
  if (!owner) return FALSE;
  if (scene) {
    auto* fields = reinterpret_cast<SceneRequest*>(request);
    fields->supported = 1;
    fields->motion = {};
    const bool camera = raster ? (raster->flags & RasterRequest::CAMERA) != 0 : extended;
    auto* projection = camera ? &reinterpret_cast<CameraRequest*>(fields)->camera : nullptr;
    if (projection) *projection = {};
    if (audit) {
      audit->facts = 0;
      audit->depth_key = 0;
      audit->other_motion = audit->other_depth = {};
    }
    if (layouts) layouts->motion_layout = layouts->other_motion_layout = 0;
    return owner->depth.Request(*request, fields->motion_needed ? &fields->motion : nullptr, projection, raster, audit, layouts);
  }
  return owner->depth.Request(*request);
}

}  // namespace renodx::addons::dlss5::bridge::vulkan_wsi

extern "C" VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version) {
  using namespace renodx::addons::dlss5::bridge::vulkan_wsi;
  if (!version || version->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT || version->loaderLayerInterfaceVersion < 2) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  version->loaderLayerInterfaceVersion = 2;
  version->pfnGetInstanceProcAddr = GetInstanceProcAddr;
  version->pfnGetDeviceProcAddr = GetDeviceProcAddr;
  version->pfnGetPhysicalDeviceProcAddr = GetPhysicalDeviceProcAddr;
  return VK_SUCCESS;
}

#ifdef _WIN64
#pragma comment(linker, "/EXPORT:vkNegotiateLoaderLayerInterfaceVersion")
#pragma comment(linker, "/EXPORT:NRNexusVulkanWsiV1")
#pragma comment(linker, "/EXPORT:NRNexusVulkanDepthV1")
#pragma comment(linker, "/EXPORT:NRNexusVulkanBindSceneRulesV1")
#else
#pragma comment(linker, "/EXPORT:vkNegotiateLoaderLayerInterfaceVersion=_vkNegotiateLoaderLayerInterfaceVersion@4")
#pragma comment(linker, "/EXPORT:NRNexusVulkanWsiV1=_NRNexusVulkanWsiV1@8")
#pragma comment(linker, "/EXPORT:NRNexusVulkanDepthV1=_NRNexusVulkanDepthV1@8")
#pragma comment(linker, "/EXPORT:NRNexusVulkanBindSceneRulesV1=_NRNexusVulkanBindSceneRulesV1@8")
#endif
