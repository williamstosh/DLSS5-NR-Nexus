/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <reshade_api.hpp>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <span>
#include <vector>

#include "../temporal/vk_completion.hpp"
#include "../temporal/vk_velocity_format.hpp"
#include "capture.hpp"
#include "protocol.hpp"
#include "vulkan_depth_export.hpp"
#include "vulkan_wsi/client.hpp"

#pragma comment(lib, "dxguid.lib")

namespace renodx::addons::dlss5::internal::vk {
#include "../temporal/vk_hdr_metadata.hpp"
}

namespace renodx::addons::dlss5::bridge {

// Local to one ReShade swapchain lifetime. The separate WSI layer copies out
// the latest request for this exact generation. Older hosts fill the GUID slot.
class VulkanHdrMetadata {
 public:
  void Attach(reshade::api::swapchain* chain) noexcept {
    if (chain->get_color_space() != reshade::api::color_space::hdr10_pq) return;
    snapshot_ = {};
    if (vulkan_wsi::official_host) {
      if (const auto query = vulkan_wsi::Resolve()) {
        auto binding = vulkan_wsi::Inspect(chain);
        if (query(&binding, sizeof(binding)) && binding.generation && (binding.flags & vulkan_wsi::Request::PQ)) {
          binding_ = binding;
          binding_.action = vulkan_wsi::Request::Action::METADATA;
          query_ = query;
        }
      }
      return;
    }
    try {
      chain->set_private_data(reinterpret_cast<const uint8_t*>(&KEY), reinterpret_cast<uintptr_t>(&snapshot_));
      attached_ = true;
    } catch (...) {
      // A missing local slot must not prevent the game from presenting.
      attached_ = false;
    }
  }

  void Detach(reshade::api::swapchain* chain) noexcept {
    if (attached_) chain->set_private_data(reinterpret_cast<const uint8_t*>(&KEY), 0);
    attached_ = false;
    query_ = nullptr;
    binding_ = {};
    snapshot_ = {};
  }

  HdrMetadata Read(DXGI_COLOR_SPACE_TYPE color) const noexcept {
    if (color != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) return {};
    auto metadata = snapshot_;
    if (query_) {
      auto request = binding_;
      if (!query_(&request, sizeof(request)) || !(request.flags & vulkan_wsi::Request::HDR)) return {};
      metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
      static_assert(sizeof(metadata) - offsetof(VkHdrMetadataEXT, displayPrimaryRed) == sizeof(request.metadata));
      std::memcpy(&metadata.displayPrimaryRed, request.metadata, sizeof(request.metadata));
    } else if (!attached_ || metadata.sType != VK_STRUCTURE_TYPE_HDR_METADATA_EXT || metadata.pNext) return {};
    for (const auto point : {metadata.displayPrimaryRed, metadata.displayPrimaryGreen, metadata.displayPrimaryBlue,
                             metadata.whitePoint}) {
      if (!std::isfinite(point.x) || !std::isfinite(point.y)) return {};
    }
    if (!std::isfinite(metadata.maxLuminance) || !std::isfinite(metadata.minLuminance)
        || !std::isfinite(metadata.maxContentLightLevel) || !std::isfinite(metadata.maxFrameAverageLightLevel)) return {};
    return {.kind = HdrMetadataKind::HDR10, .value = ::renodx::addons::dlss5::internal::vk::EncodeVulkanHdr10(metadata)};
  }

 private:
  static constexpr GUID KEY{0x63c61e88, 0x418a, 0x4a5a, {0x8f, 0x0f, 0xff, 0x36, 0x7f, 0x77, 0x70, 0x5f}};
  static_assert(sizeof(VkHdrMetadataEXT) == (sizeof(void*) == 8 ? 64 : 56));
  VkHdrMetadataEXT snapshot_{};
  vulkan_wsi::Request binding_{};
  vulkan_wsi::Query query_ = nullptr;
  bool attached_ = false;
};

// One owner per swapchain. Present and FinishPresent run under the host's
// queue lock. Reset must run at destroy_swapchain, before layer device teardown.
class VulkanSource {
 public:
  enum class Route { NONE, D3D12_FENCE, LOCAL_FENCE, POLLED_FENCE };

 private:
  enum class CopyPhase { IDLE, RECORDED, ABANDONED, RETIRING };

  // One export device per source VkDevice, never per swapchain. The Vulkan
  // queues, command pools and shared slot leases retire with their output.
  struct __declspec(uuid("8352f9e8-4a75-41c4-a764-3452d82da26f")) DeviceState {
    std::mutex mutex;
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    VkDevice native = VK_NULL_HANDLE;
    uint32_t family = VK_QUEUE_FAMILY_IGNORED;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent3D limit{};
    bool semaphore = false;
    VulkanDepthExport::Support depth;
  };

  struct MotionImport {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    HANDLE handle = nullptr;
    uint64_t generation = 0;
    VulkanMotionCandidate source;
  };

  struct Import {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkSemaphore signal = VK_NULL_HANDLE;
    VkCommandBuffer release = VK_NULL_HANDLE;
    VkFence completion = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkWaitForFences wait = nullptr;
    HMODULE module = nullptr;
    PTP_WORK relay = nullptr;
    volatile LONG notified = 0;
    Microsoft::WRL::ComPtr<ID3D12Fence> ready;
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    uint64_t generation = 0;
    uint64_t inflight = 0;
    VulkanDepthExport::Slot depth, other_depth;
    MotionImport motion, other_motion;

    void ReleaseSources() noexcept {
      depth.source = {};
      motion.source = {};
      other_depth.source = {};
      other_motion.source = {};
    }
  };

  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  uint64_t swapchain_ = 0;
  PFN_vkGetDeviceProcAddr resolve_ = nullptr;
  PFN_vkImportSemaphoreWin32HandleKHR import_semaphore_ = nullptr;
  PFN_vkGetMemoryWin32HandlePropertiesKHR memory_properties_ = nullptr;
  PFN_vkGetFenceStatus fence_status_ = nullptr;
  PFN_vkResetFences reset_fences_ = nullptr;
  PFN_vkQueueSubmit submit_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Device> dx12_;
  uint32_t family_ = VK_QUEUE_FAMILY_IGNORED;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  std::array<Import, SLOT_COUNT> imports_;
  // A second conversion on this command buffer needs its own descriptor
  // set. Both imports remain leased until the same color fence completes.
  VulkanDepthExport depth_, other_depth_;
  VulkanDepthExport::Support depth_support_;
  CaptureSlot pending_{};
  VulkanRaster pending_raster_;
  uint64_t source_sequence_ = 0, reference_ = 0, pending_reference_ = 0;
  uint64_t immediate_ = 0;
  Route route_ = Route::NONE;
  CopyPhase phase_ = CopyPhase::IDLE;
  bool failed_ = false;

  template <typename T>
  T Proc(const char* name) const {
    return reinterpret_cast<T>(resolve_(device_, name));
  }

  static HRESULT CreateExportDevice(IDXGIAdapter* adapter, ID3D12Device** owner) {
    // WSI recreation can borrow the process-wide D3D12 singleton until the
    // driver's vkDestroyDevice, after ReShade's destroy_device callback. Keep
    // this export-only device out of that singleton in both directions.
    auto module = GetModuleHandleW(L"d3d12.dll");
    if (!module) {
      // Resolve the front-end's delay import without creating a singleton.
      const auto probe = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr);
      if (FAILED(probe)) return probe;
      module = GetModuleHandleW(L"d3d12.dll");
    }
    const auto get = module ? reinterpret_cast<PFN_D3D12_GET_INTERFACE>(GetProcAddress(module, "D3D12GetInterface")) : nullptr;
    if (get) {
      Microsoft::WRL::ComPtr<ID3D12DeviceFactory> factory;
      HRESULT hr = get(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(&factory));
      if (SUCCEEDED(hr)) {
        if (!factory) return E_UNEXPECTED;
        hr = factory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON);
        if (SUCCEEDED(hr)) {
          hr = factory->CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(owner));
          if (hr != DXGI_ERROR_UNSUPPORTED && hr != DXGI_ERROR_ALREADY_EXISTS) return hr;
        } else if (hr != E_NOTIMPL && hr != DXGI_ERROR_UNSUPPORTED) {
          return hr;
        }
      } else if (hr != E_NOINTERFACE && hr != CLASS_E_CLASSNOTAVAILABLE
                 && hr != E_NOTIMPL && hr != DXGI_ERROR_UNSUPPORTED) {
        return hr;
      }
    }
    // Older runtimes or drivers may only support a singleton. Do not retry
    // real device-loss or allocation errors on a different device.
    return D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(owner));
  }

  // The slot owns the fence and both sides of the import until this callback
  // has returned. No game queue ever waits for a signal from another process.
  static void CALLBACK Relay(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
    auto& entry = *static_cast<Import*>(context);
    const auto result = entry.wait(entry.device, 1, &entry.completion, VK_TRUE, UINT64_MAX);
    const bool success = result == VK_SUCCESS && SUCCEEDED(entry.ready->Signal(entry.inflight));
    InterlockedExchange(&entry.notified, success ? 1 : -1);
  }

  VkResult SealDiscardedCopy() {
    if (phase_ == CopyPhase::RETIRING) return VK_SUCCESS;
    auto& entry = imports_[pending_.index];
    const auto reset = reset_fences_(device_, 1, &entry.completion);
    if (reset != VK_SUCCESS) return reset;
    // Zero command submissions give us a receipt for the preceding host copy.
    // There is no semaphore dependency, no flush of the next immediate list,
    // and no signal to the consumer for the discarded frame.
    const auto result = submit_(queue_, 0, nullptr, entry.completion);
    if (result == VK_SUCCESS) {
      phase_ = CopyPhase::RETIRING;
    }
    return result;
  }

  void FreeMotion(MotionImport* motion) {
    if (motion->image) Proc<PFN_vkDestroyImage>("vkDestroyImage")(device_, motion->image, nullptr);
    if (motion->memory) Proc<PFN_vkFreeMemory>("vkFreeMemory")(device_, motion->memory, nullptr);
    *motion = {};
  }

  void Free(Import* imported) {
    if (imported->relay) {
      WaitForThreadpoolWorkCallbacks(imported->relay, TRUE);
      CloseThreadpoolWork(imported->relay);
    }
    if (imported->module) {
      FreeLibrary(imported->module);
    }
    if (imported->inflight) {
      const auto result = temporal_backend::vulkan::WaitForOwnedFence(device_, resolve_, imported->completion);
      if (result == VK_SUCCESS && !imported->signal && imported->notified != 1) {
        imported->ready->Signal(imported->inflight);
      }
    }
    if (imported->release) {
      Proc<PFN_vkFreeCommandBuffers>("vkFreeCommandBuffers")(device_, pool_, 1, &imported->release);
    }
    if (imported->completion) {
      Proc<PFN_vkDestroyFence>("vkDestroyFence")(device_, imported->completion, nullptr);
    }
    if (imported->signal) {
      Proc<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device_, imported->signal, nullptr);
    }
    if (imported->image) {
      Proc<PFN_vkDestroyImage>("vkDestroyImage")(device_, imported->image, nullptr);
    }
    if (imported->memory) {
      Proc<PFN_vkFreeMemory>("vkFreeMemory")(device_, imported->memory, nullptr);
    }
    depth_.Release(&imported->depth);
    other_depth_.Release(&imported->other_depth);
    FreeMotion(&imported->motion);
    FreeMotion(&imported->other_motion);
    *imported = {};
  }

 public:
  VulkanSource() = default;
  VulkanSource(const VulkanSource&) = delete;
  VulkanSource& operator=(const VulkanSource&) = delete;
  ~VulkanSource() { Reset(); }

  static void InitDevice(reshade::api::device* api) {
    if (!api || api->get_api() != reshade::api::device_api::vulkan) return;
    try {
      if (!api->get_private_data<DeviceState>()) {
        api->create_private_data<DeviceState>();
      }
    } catch (...) {
      // Without the cache the swapchain owns the device reference itself.
    }
  }

  static void DestroyDevice(reshade::api::device* api) {
    if (api && api->get_api() == reshade::api::device_api::vulkan && api->get_private_data<DeviceState>()) {
      api->destroy_private_data<DeviceState>();
    }
  }

  Route GetRoute() const { return route_; }

  void Reset() {
    if (pool_ != VK_NULL_HANDLE) {
      // ReShade also calls destroy_swapchain while replacing oldSwapchain,
      // before Vulkan requires its users to have drained. WSI errors can
      // skip finish_present entirely, leaving no release submission to wait.
      const auto discarded = phase_ == CopyPhase::IDLE ? nullptr : &imports_[pending_.index];
      auto status = discarded ? SealDiscardedCopy() : VK_SUCCESS;
      for (auto& entry : imports_) {
        if (&entry != discarded) {
          Free(&entry);
        }
      }
      if (discarded) {
        // A resource error is not a completion receipt. Release the other
        // slots above before retrying, never wait on an unsubmitted fence.
        while (status != VK_SUCCESS && status != VK_ERROR_DEVICE_LOST) {
          Sleep(1);
          status = SealDiscardedCopy();
        }
        if (status == VK_SUCCESS) {
          temporal_backend::vulkan::WaitForOwnedFence(device_, resolve_, discarded->completion);
        }
        Free(discarded);
      }
      depth_.Reset();
      other_depth_.Reset();
      Proc<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device_, pool_, nullptr);
    }
    device_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    swapchain_ = 0;
    source_sequence_ = reference_ = pending_reference_ = 0;
    pending_raster_ = {};
    pool_ = VK_NULL_HANDLE;
    pending_ = {};
    immediate_ = 0;
    route_ = Route::NONE;
    phase_ = CopyPhase::IDLE;
    failed_ = false;
    dx12_.Reset();
  }

  // Games without VK_KHR_external_semaphore_win32 still share the texture.
  // Relay the local queue completion only after the GPU has released ownership.
  bool Poll() {
    if (failed_) return false;
    for (auto& entry : imports_) {
      if (!entry.inflight) continue;
      if (entry.relay) {
        const auto state = InterlockedCompareExchange(&entry.notified, 0, 0);
        if (!state) continue;
        if (state == 1) {
          entry.inflight = 0;
          entry.ReleaseSources();
          continue;
        }
      }
      const auto result = fence_status_(device_, entry.completion);
      if (result == VK_NOT_READY) continue;
      if (result != VK_SUCCESS || (!entry.signal && FAILED(entry.ready->Signal(entry.inflight)))) {
        failed_ = true;
        return false;
      }
      entry.inflight = 0;
      entry.ReleaseSources();
    }
    return true;
  }

  template <class Sink>
  bool Present(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, Sink* sink,
               const VulkanDepth& depth = {}, std::span<const uint8_t> shader = {},
               const VulkanMotionCandidate& motion = {}, const VulkanDepth& other_depth = {},
               const VulkanMotionCandidate& other_motion = {}, VulkanRaster raster = {}) {
    using namespace reshade::api;
    if (!queue || !swapchain || !sink || !Poll()
        || (queue->get_type() & command_queue_type::graphics) == 0
        || swapchain->get_back_buffer_count() == 0) return false;
    auto* api = queue->get_device();
    auto* commands = queue->get_immediate_command_list();
    if (!api || api->get_api() != device_api::vulkan || swapchain->get_device() != api
        || !commands || commands->get_device() != api || !commands->get_native()) return false;
    const auto source = swapchain->get_current_back_buffer();
    if (!source.handle) return false;
    const auto desc = api->get_resource_desc(source);
    if (desc.type != resource_type::texture_2d || desc.texture.depth_or_layers != 1
        || desc.texture.levels != 1 || desc.texture.samples != 1 || !desc.texture.width || !desc.texture.height
        || (desc.usage & resource_usage::copy_source) == 0) return false;
    DXGI_FORMAT format_dx = DXGI_FORMAT_UNKNOWN;
    VkFormat format_vk = VK_FORMAT_UNDEFINED;
    switch (desc.texture.format) {
      // ReShade enables mutable sRGB/linear views on WSI and advertises
      // those images as typeless. Both views have the same byte layout.
      case format::r8g8b8a8_typeless:
      case format::r8g8b8a8_unorm:
      case format::r8g8b8a8_unorm_srgb:
        format_dx = DXGI_FORMAT_R8G8B8A8_UNORM;
        format_vk = VK_FORMAT_R8G8B8A8_UNORM;
        break;
      case format::b8g8r8a8_typeless:
      case format::b8g8r8a8_unorm:
      case format::b8g8r8a8_unorm_srgb:
        format_dx = DXGI_FORMAT_B8G8R8A8_UNORM;
        format_vk = VK_FORMAT_B8G8R8A8_UNORM;
        break;
      case format::b10g10r10a2_unorm:
      case format::r10g10b10a2_unorm:
        format_dx = DXGI_FORMAT_R10G10B10A2_UNORM;
        format_vk = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        break;
      case format::r16g16b16a16_float:
        format_dx = DXGI_FORMAT_R16G16B16A16_FLOAT;
        format_vk = VK_FORMAT_R16G16B16A16_SFLOAT;
        break;
      default: return false;
    }
    const bool swizzle = desc.texture.format == format::b10g10r10a2_unorm;
    const auto native = reinterpret_cast<VkDevice>(static_cast<uintptr_t>(api->get_native()));
    const auto owner = reinterpret_cast<VkQueue>(static_cast<uintptr_t>(queue->get_native()));
    if (!native || !owner || !swapchain->get_native()) return false;
    if (!device_) {
      failed_ = true;
      device_ = native;
      queue_ = owner;
      swapchain_ = swapchain->get_native();
      const auto loader = GetModuleHandleW(L"vulkan-1.dll");
      if (!loader) return false;
      const auto instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
      resolve_ = reinterpret_cast<PFN_vkGetDeviceProcAddr>(GetProcAddress(loader, "vkGetDeviceProcAddr"));
      if (!instance_proc || !resolve_) return false;
      memory_properties_ = Proc<PFN_vkGetMemoryWin32HandlePropertiesKHR>("vkGetMemoryWin32HandlePropertiesKHR");
      import_semaphore_ = Proc<PFN_vkImportSemaphoreWin32HandleKHR>("vkImportSemaphoreWin32HandleKHR");
      fence_status_ = Proc<PFN_vkGetFenceStatus>("vkGetFenceStatus");
      reset_fences_ = Proc<PFN_vkResetFences>("vkResetFences");
      submit_ = Proc<PFN_vkQueueSubmit>("vkQueueSubmit");
      LUID luid{};
      if (!memory_properties_ || !fence_status_ || !reset_fences_ || !submit_
          || !api->get_property(device_properties::adapter_luid, &luid)) {
        return false;
      }

      DeviceState local;
      auto* state = api->get_private_data<DeviceState>();
      if (!state) {
        state = &local;
      }
      std::lock_guard lock(state->mutex);
      if (state->owner) {
        const auto adapter = state->owner->GetAdapterLuid();
        if (state->native != native || std::memcmp(&adapter, &luid, sizeof(luid))) return false;
        if (FAILED(state->owner->GetDeviceRemovedReason())) {
          state->owner.Reset();
        }
      }
      // The ReShade API exposes a VkQueue and LUID, not its family number.
      // Enumerate metadata once, without creating another Vulkan device. Only
      // a unique graphics family on that adapter identifies this queue safely.
      const auto input_format = swizzle ? VK_FORMAT_A2R10G10B10_UNORM_PACK32 : format_vk;
      if (!state->owner || state->format != input_format) {
        struct Query {
          VkInstance instance = VK_NULL_HANDLE;
          PFN_vkDestroyInstance destroy = nullptr;
          ~Query() {
            if (instance && destroy) {
              destroy(instance, nullptr);
            }
          }
        } query;
        const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
        const VkInstanceCreateInfo info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(instance_proc(nullptr, "vkCreateInstance"));
        if (!create || create(&info, nullptr, &query.instance) != VK_SUCCESS) return false;
        query.destroy = reinterpret_cast<PFN_vkDestroyInstance>(instance_proc(query.instance, "vkDestroyInstance"));
        const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
            instance_proc(query.instance, "vkEnumeratePhysicalDevices"));
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            instance_proc(query.instance, "vkGetPhysicalDeviceProperties2"));
        const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            instance_proc(query.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        const auto formats = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
            instance_proc(query.instance, "vkGetPhysicalDeviceImageFormatProperties2"));
        uint32_t count = 0;
        if (!enumerate || !properties || !families || !formats
            || enumerate(query.instance, &count, nullptr) != VK_SUCCESS || !count) return false;
        std::vector<VkPhysicalDevice> devices(count);
        if (enumerate(query.instance, &count, devices.data()) != VK_SUCCESS) return false;
        family_ = VK_QUEUE_FAMILY_IGNORED;
        for (uint32_t i = 0; i < count; ++i) {
          VkPhysicalDeviceIDProperties id{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
          VkPhysicalDeviceProperties2 props{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
          properties(devices[i], &props);
          static_assert(sizeof(luid) == VK_LUID_SIZE);
          if (!id.deviceLUIDValid || std::memcmp(id.deviceLUID, &luid, sizeof(luid)) != 0) continue;
          if (swizzle) {
            const auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
                instance_proc(query.instance, "vkGetPhysicalDeviceFormatProperties"));
            if (!features) return false;
            VkFormatProperties from{}, to{};
            features(devices[i], input_format, &from);
            features(devices[i], format_vk, &to);
            if (!(from.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)
                || !(to.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) return false;
          }
          uint32_t size = 0;
          families(devices[i], &size, nullptr);
          std::vector<VkQueueFamilyProperties> entries(size);
          families(devices[i], &size, entries.data());
          for (uint32_t j = 0; j < size; ++j) {
            if (!(entries[j].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (family_ != VK_QUEUE_FAMILY_IGNORED) return false;
            family_ = j;
          }
          const VkPhysicalDeviceExternalImageFormatInfo external{
              .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
              .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT};
          const auto import_limit = [&](VkFormat format) {
            const VkPhysicalDeviceImageFormatInfo2 input{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                .pNext = &external, .format = format, .type = VK_IMAGE_TYPE_2D, .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT};
            VkExternalImageFormatProperties caps{.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
            VkImageFormatProperties2 output{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &caps};
            if (formats(devices[i], &input, &output) != VK_SUCCESS
                || !(caps.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)
                || !(caps.externalMemoryProperties.compatibleHandleTypes & external.handleType)) return VkExtent3D{};
            return output.imageFormatProperties.maxExtent;
          };
          const auto limit = import_limit(format_vk);
          if (desc.texture.width > limit.width || desc.texture.height > limit.height) return false;
          state->limit = limit;
          state->depth = {.half = import_limit(VK_FORMAT_R16_SFLOAT), .full = import_limit(VK_FORMAT_R32_SFLOAT)};
          if (family_ < size && (entries[family_].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
            state->depth.storage_range = props.properties.limits.maxStorageBufferRange;
            const auto get_memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                instance_proc(query.instance, "vkGetPhysicalDeviceMemoryProperties"));
            VkPhysicalDeviceMemoryProperties memory{};
            get_memory(devices[i], &memory);
            for (uint32_t j = 0; j < memory.memoryTypeCount; ++j) {
              if (memory.memoryTypes[j].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
                state->depth.local_types |= 1u << j;
              }
            }
          }
          if (import_semaphore_) {
            const auto get_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
                instance_proc(query.instance, "vkGetPhysicalDeviceExternalSemaphoreProperties"));
            const VkPhysicalDeviceExternalSemaphoreInfo request{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
                .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT};
            VkExternalSemaphoreProperties semaphore{.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
            if (get_caps) {
              get_caps(devices[i], &request, &semaphore);
            }
            if (!(semaphore.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT)) {
              import_semaphore_ = nullptr;
            }
          }
        }
        if (family_ == VK_QUEUE_FAMILY_IGNORED) return false;
        state->family = family_;
        state->format = input_format;
        state->semaphore = import_semaphore_ != nullptr;
      } else {
        if (desc.texture.width > state->limit.width || desc.texture.height > state->limit.height) return false;
        family_ = state->family;
        if (!state->semaphore) {
          import_semaphore_ = nullptr;
        }
      }

      depth_support_ = state->depth;
      if (!state->owner) {
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))
            || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))
            || FAILED(CreateExportDevice(adapter.Get(), &dx12_))
            || dx12_->GetNodeCount() != 1) return false;
        state->owner = dx12_;
        state->native = native;
      } else {
        dx12_ = state->owner;
      }
      const VkCommandPoolCreateInfo pool{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family_};
      if (Proc<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device_, &pool, nullptr, &pool_) != VK_SUCCESS) return false;
      failed_ = false;
    }
    if (native != device_ || owner != queue_ || swapchain->get_native() != swapchain_) return false;
    // The game's vectors refer to the preceding source image, even if
    // that image could not acquire a transport slot. Ignore retries of
    // the same Present and never count a Carrier or generated frame.
    if constexpr (requires { sink->CurrentSequence(); }) {
      const auto sequence = sink->CurrentSequence();
      if (source_sequence_ != sequence) {
        reference_ = source_sequence_ < sequence ? source_sequence_ : 0;
        source_sequence_ = sequence;
      }
    }
    // ReShade omits finish_present on WSI errors. Never publish that frame
    // under the next frame's identity, or cancel before its actual GPU tail.
    if (phase_ != CopyPhase::IDLE) {
      auto& abandoned = imports_[pending_.index];
      if (phase_ != CopyPhase::RETIRING) {
        phase_ = CopyPhase::ABANDONED;
        if (commands->get_native() == immediate_) return false;
        if (SealDiscardedCopy() != VK_SUCCESS) {
          failed_ = true;
          return false;
        }
      }
      const auto result = fence_status_(device_, abandoned.completion);
      if (result == VK_NOT_READY) return false;
      if (result != VK_SUCCESS) {
        failed_ = true;
        return false;
      }
      abandoned.ReleaseSources();
      sink->Cancel12(pending_);
      pending_ = {};
      phase_ = CopyPhase::IDLE;
    }
    CaptureSlot slot;
    if (!sink->Acquire12(dx12_.Get(), desc.texture.width, desc.texture.height, format_dx, &slot)) return false;
    if (slot.index >= imports_.size() || !slot.texture || !slot.texture_handle || !slot.ready || !slot.value
        || imports_[slot.index].inflight) {
      sink->Cancel12(slot);
      return false;
    }
    const auto import_image = [&](HANDLE handle, VkFormat format, VkImage* image, VkDeviceMemory* memory) {
      constexpr auto handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
      const VkExternalMemoryImageCreateInfo external{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
          .handleTypes = handle_type};
      const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &external,
          .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {desc.texture.width, desc.texture.height, 1},
          .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
          .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
      if (Proc<PFN_vkCreateImage>("vkCreateImage")(device_, &info, nullptr, image) != VK_SUCCESS) return false;
      VkMemoryRequirements requirements{};
      Proc<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(device_, *image, &requirements);
      VkMemoryWin32HandlePropertiesKHR properties{.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
      if (memory_properties_(device_, handle_type, handle, &properties) != VK_SUCCESS) return false;
      const auto compatible = requirements.memoryTypeBits & properties.memoryTypeBits;
      if (!compatible) return false;
      const VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
          .image = *image};
      const VkImportMemoryWin32HandleInfoKHR imported{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
          .pNext = &dedicated, .handleType = handle_type, .handle = handle};
      const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
          .pNext = &imported, .allocationSize = requirements.size,
          .memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(compatible))};
      if (Proc<PFN_vkAllocateMemory>("vkAllocateMemory")(device_, &allocation, nullptr, memory) != VK_SUCCESS
          || Proc<PFN_vkBindImageMemory>("vkBindImageMemory")(device_, *image, *memory, 0) != VK_SUCCESS) {
        return false;
      }
      return true;
    };
    auto& entry = imports_[slot.index];
    if (entry.generation != slot.generation || entry.texture.Get() != slot.texture || entry.ready.Get() != slot.ready) {
      Free(&entry);
      const auto cancel = [&] {
        Free(&entry);
        sink->Cancel12(slot);
        return false;
      };
      if (!import_image(slot.texture_handle, format_vk, &entry.image, &entry.memory)) return cancel();
      if (import_semaphore_ && slot.ready_handle) {
        const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (Proc<PFN_vkCreateSemaphore>("vkCreateSemaphore")(device_, &semaphore, nullptr, &entry.signal) == VK_SUCCESS) {
          const VkImportSemaphoreWin32HandleInfoKHR shared{.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR,
              .semaphore = entry.signal, .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT,
              .handle = slot.ready_handle};
          if (import_semaphore_(device_, &shared) != VK_SUCCESS) {
            Proc<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device_, entry.signal, nullptr);
            entry.signal = VK_NULL_HANDLE;
          }
        }
      }
      const VkFenceCreateInfo receipt{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      const VkCommandBufferAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
          .commandPool = pool_, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
      const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      if (Proc<PFN_vkCreateFence>("vkCreateFence")(device_, &receipt, nullptr, &entry.completion) != VK_SUCCESS
          || Proc<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device_, &allocate, &entry.release) != VK_SUCCESS
          || Proc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(entry.release, &begin) != VK_SUCCESS) return cancel();
      const VkImageMemoryBarrier release{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = family_,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL, .image = entry.image,
          .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
      Proc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(entry.release,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &release);
      if (Proc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(entry.release) != VK_SUCCESS) return cancel();
      entry.generation = slot.generation;
      entry.texture = slot.texture;
      entry.ready = slot.ready;
      if (!entry.signal) {
        // Waiting for the next source Present to poll completion adds a full
        // frame on hosts that did not request external semaphore support.
        entry.device = device_;
        entry.wait = Proc<PFN_vkWaitForFences>("vkWaitForFences");
        if (entry.wait && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Relay), &entry.module)) {
          entry.relay = CreateThreadpoolWork(Relay, &entry, nullptr);
        }
      }
    }
    // The game wait semaphores have not been consumed yet. Never flush this
    // list here. ReShade submits it with the application's actual waits.
    // Full overwrite discards the previous external contents at UNDEFINED.
    const resource destination{std::bit_cast<uint64_t>(entry.image)};
    const resource resources[]{source, destination};
    const resource_usage before[]{resource_usage::present, resource_usage::undefined};
    const resource_usage after[]{resource_usage::copy_source, resource_usage::copy_dest};
    commands->barrier(2, resources, before, after);
    // The pinned ReShade Vulkan host takes equal-pitch implicit boxes as
    // a raw copy. An explicit full destination with an implicit source uses
    // its blit path, preserving RGB semantics for packed A2R10G10B10.
    const subresource_box full{0, 0, 0, desc.texture.width, desc.texture.height, 1};
    commands->copy_texture_region(source, 0, nullptr, destination, 0, swizzle ? &full : nullptr,
                                  filter_mode::min_mag_mip_point);
    commands->barrier(source, resource_usage::copy_source, resource_usage::present);
    if constexpr (requires { sink->Depth12(slot, 1u); sink->Publish12(slot, uint64_t{}, false); }) {
      // The host submits this same immediate list with the game's waits.
      // FinishPresent signals the single existing color fence after both releases.
      depth_.Record(device_, resolve_, family_, depth_support_,
          reinterpret_cast<VkCommandBuffer>(static_cast<uintptr_t>(commands->get_native())),
          slot, {desc.texture.width, desc.texture.height}, depth, shader, sink, import_image, &entry.depth);
      if constexpr (requires { sink->Depth12(slot, 1u, true); }) {
        if (other_depth.buffer) {
          other_depth_.Record(device_, resolve_, family_, depth_support_,
              reinterpret_cast<VkCommandBuffer>(static_cast<uintptr_t>(commands->get_native())),
              slot, {desc.texture.width, desc.texture.height}, other_depth, shader, sink, import_image, &entry.other_depth, true);
        }
      }
    }
    if constexpr (requires {
      sink->Motion12(slot, DXGI_FORMAT_R16G16_FLOAT);
      sink->Publish12(slot, uint64_t{}, false, DXGI_FORMAT_R16G16_FLOAT, uint32_t{}, uint32_t{}, uint64_t{});
    }) {
      const auto transfer = [&](const VulkanMotionCandidate& field, MotionImport& output, bool alternate) {
        const auto [format, bytes] = temporal_backend::vulkan::VelocityFormat(field.format);
        if (field.buffer && field.hold && field.generation && format != DXGI_FORMAT_UNKNOWN
            && field.extent.width && field.extent.height && field.row_bytes % bytes == 0
            && field.row_bytes / bytes >= field.extent.width
            && field.extent.width <= desc.texture.width && field.extent.height <= desc.texture.height) {
          const auto target = [&] {
            if constexpr (requires { sink->Motion12(slot, format, true); }) {
              return sink->Motion12(slot, format, alternate);
            } else {
              return sink->Motion12(slot, format);
            }
          }();
          if (target.texture_handle && target.generation && target.format == format) {
            if (output.handle != target.texture_handle || output.generation != target.generation) {
              FreeMotion(&output);
              if (import_image(target.texture_handle, field.format, &output.image, &output.memory)) {
                output.handle = target.texture_handle;
                output.generation = target.generation;
              } else {
                FreeMotion(&output);
              }
            }
            if (output.image) {
              const auto command = reinterpret_cast<VkCommandBuffer>(static_cast<uintptr_t>(commands->get_native()));
              const auto barrier = Proc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
              const VkBufferMemoryBarrier input{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                  .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                  .buffer = field.buffer, .size = uint64_t{field.row_bytes} * field.extent.height};
              VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                  .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                  .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
                  .dstQueueFamilyIndex = family_, .image = output.image,
                  .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
              barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      0, 0, nullptr, 1, &input, 1, &image);
              // Keep the game grid, in the upper-left of the color slot.
              const VkBufferImageCopy copy{.bufferRowLength = field.row_bytes / bytes,
                  .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
                  .imageExtent = {field.extent.width, field.extent.height, 1}};
              Proc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(command, input.buffer, output.image,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
              image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
              image.dstAccessMask = 0;
              image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
              image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
              image.srcQueueFamilyIndex = family_;
              image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
              barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                      0, 0, nullptr, 0, nullptr, 1, &image);
              output.source = field;
            }
          }
        }
      };
      transfer(motion, entry.motion, false);
      if constexpr (requires { sink->Motion12(slot, DXGI_FORMAT_R16G16_FLOAT, true); }) {
        if (other_motion.buffer) transfer(other_motion, entry.other_motion, true);
      }
    }
    pending_ = slot;
    pending_raster_ = raster;
    pending_reference_ = reference_;
    immediate_ = commands->get_native();
    phase_ = CopyPhase::RECORDED;
    return true;
  }

  template <class Sink>
  bool FinishPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, Sink* sink) {
    if (failed_ || phase_ != CopyPhase::RECORDED || !sink || !queue || !swapchain || swapchain->get_native() != swapchain_
        || reinterpret_cast<VkQueue>(static_cast<uintptr_t>(queue->get_native())) != queue_) return false;
    const auto* commands = queue->get_immediate_command_list();
    // The pinned host advances its immediate buffer only on successful submit.
    if (!commands || commands->get_native() == immediate_) return false;
    auto& entry = imports_[pending_.index];
    const VkD3D12FenceSubmitInfoKHR values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
        .signalSemaphoreValuesCount = 1, .pSignalSemaphoreValues = &pending_.value};
    const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = (entry.signal ? &values : nullptr),
        .commandBufferCount = 1, .pCommandBuffers = &entry.release, .signalSemaphoreCount = (entry.signal ? 1u : 0u),
        .pSignalSemaphores = (entry.signal ? &entry.signal : nullptr)};
    if (reset_fences_(device_, 1, &entry.completion) != VK_SUCCESS
        || submit_(queue_, 1, &submit, entry.completion) != VK_SUCCESS) {
      // No receipt for the host copy. Quarantine this lease until reset.
      failed_ = true;
      return false;
    }
    entry.inflight = pending_.value;
    if (entry.relay) {
      InterlockedExchange(&entry.notified, 0);
      SubmitThreadpoolWork(entry.relay);
      route_ = Route::LOCAL_FENCE;
    } else {
      route_ = (entry.signal ? Route::D3D12_FENCE : Route::POLLED_FENCE);
    }
    const auto slot = pending_;
    pending_ = {};
    phase_ = CopyPhase::IDLE;
    const auto generation = entry.depth.source.generation;
    const bool reversed = entry.depth.source.reversed;
    // Poll may retire the import and release the source lease.
    const auto camera = entry.depth.source.camera;
    const auto raster = pending_raster_.uv;
    const auto motion_key = entry.motion.source.generation;
    const auto motion_format = temporal_backend::vulkan::VelocityFormat(entry.motion.source.format).view;
    const auto motion_extent = entry.motion.source.extent;
    // The transfer copies image rows verbatim, including negative-height
    // Vulkan viewports. Both depth exports normalize to the entire color slot.
    SceneSupplement facts;
    const auto& z = entry.depth.source;
    const auto& second_z = entry.other_depth.source;
    const auto& second_m = entry.other_motion.source;
    const auto motion_layout = entry.motion.source.motion_layout;
    const auto other_motion_layout = second_m.motion_layout;
    facts.depth_key = z.key;
    facts.reversed_known = z.reversed_known;
    facts.reference = pending_reference_;
    facts.jitter_known = pending_raster_.known;
    facts.jitter_mixed = pending_raster_.mixed;
    if (second_z.generation) {
      facts.other_depth_key = second_z.key;
      facts.other_reversed = second_z.reversed;
      facts.other_reversed_known = second_z.reversed_known;
      const auto normalized = entry.texture->GetDesc();
      facts.other_depth_width = static_cast<uint32_t>(normalized.Width);
      facts.other_depth_height = normalized.Height;
    }
    if (second_m.generation) {
      facts.other_reference = pending_reference_;
      facts.other_motion_key = second_m.generation;
      facts.other_motion_format = temporal_backend::vulkan::VelocityFormat(second_m.format).view;
      facts.other_width = second_m.extent.width;
      facts.other_height = second_m.extent.height;
    }
    if (route_ == Route::POLLED_FENCE && !Poll()) return false;
    if constexpr (requires {
      sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height,
                      motion_key, camera, raster, facts);
    }) {
      if (generation || motion_key || facts.other_depth_key || facts.other_motion_key
          || facts.jitter_known || facts.jitter_mixed) {
        if constexpr (requires {
          sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height,
                          motion_key, camera, raster, facts, motion_layout, other_motion_layout);
        }) {
          return sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height,
                                 motion_key, camera, raster, facts, motion_layout, other_motion_layout);
        }
        return sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height,
                               motion_key, camera, raster, facts);
      }
    }
    if constexpr (requires {
      sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height, motion_key, camera, raster);
    }) {
      if (generation && (raster[0] || raster[1])) {
        return sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height,
                               motion_key, camera, raster);
      }
    }
    if constexpr (requires {
      sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height, motion_key);
    }) {
      if (motion_key) {
        if constexpr (requires {
          sink->Publish12(slot, generation, reversed, motion_format, motion_extent.width, motion_extent.height, motion_key, camera);
        }) {
          return sink->Publish12(slot, generation, reversed, motion_format,
                                 motion_extent.width, motion_extent.height, motion_key, camera);
        } else {
          return sink->Publish12(slot, generation, reversed, motion_format,
                                 motion_extent.width, motion_extent.height, motion_key);
        }
      }
    }
    if constexpr (requires { sink->Publish12(slot, generation, reversed, camera); }) {
      if (generation) return sink->Publish12(slot, generation, reversed, camera);
    } else if constexpr (requires { sink->Publish12(slot, generation, reversed); }) {
      if (generation) return sink->Publish12(slot, generation, reversed);
    }
    return sink->Publish12(slot);
  }
};

}  // namespace renodx::addons::dlss5::bridge
