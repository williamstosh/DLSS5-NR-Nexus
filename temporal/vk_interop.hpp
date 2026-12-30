/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

#include "../temporal_vulkan_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan {

struct InteropDevice {
  using UnwrapDevice = ID3D12Device* (*)(ID3D12Device*);
  Device native;
  Microsoft::WRL::ComPtr<ID3D12Device> host_proxy;
  Microsoft::WRL::ComPtr<ID3D12Device> dx12;
  PFN_vkCreateBuffer create_buffer = nullptr;
  PFN_vkDestroyBuffer destroy_buffer = nullptr;
  PFN_vkGetBufferMemoryRequirements get_buffer_requirements = nullptr;
  PFN_vkGetMemoryWin32HandlePropertiesKHR get_win32_properties = nullptr;
  PFN_vkAllocateMemory allocate_memory = nullptr;
  PFN_vkFreeMemory free_memory = nullptr;
  PFN_vkBindBufferMemory bind_buffer_memory = nullptr;
  PFN_vkCreateSemaphore create_semaphore = nullptr;
  PFN_vkDestroySemaphore destroy_semaphore = nullptr;
  PFN_vkImportSemaphoreWin32HandleKHR import_semaphore = nullptr;
  VkPhysicalDeviceMemoryProperties memory_properties{};

  explicit InteropDevice(const Device& device, UnwrapDevice unwrap = nullptr) : native(device) {
    create_buffer = reinterpret_cast<PFN_vkCreateBuffer>(native.device_proc(native.device, "vkCreateBuffer"));
    destroy_buffer = reinterpret_cast<PFN_vkDestroyBuffer>(native.device_proc(native.device, "vkDestroyBuffer"));
    get_buffer_requirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(native.device_proc(native.device, "vkGetBufferMemoryRequirements"));
    get_win32_properties = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(native.device_proc(native.device, "vkGetMemoryWin32HandlePropertiesKHR"));
    allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(native.device_proc(native.device, "vkAllocateMemory"));
    free_memory = reinterpret_cast<PFN_vkFreeMemory>(native.device_proc(native.device, "vkFreeMemory"));
    bind_buffer_memory = reinterpret_cast<PFN_vkBindBufferMemory>(native.device_proc(native.device, "vkBindBufferMemory"));
    create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(native.device_proc(native.device, "vkCreateSemaphore"));
    destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(native.device_proc(native.device, "vkDestroySemaphore"));
    import_semaphore = reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(native.device_proc(native.device, "vkImportSemaphoreWin32HandleKHR"));
    const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(native.instance_proc(native.instance, "vkGetPhysicalDeviceProperties2"));
    const auto get_memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(native.instance_proc(native.instance, "vkGetPhysicalDeviceMemoryProperties"));
    if (create_buffer == nullptr || destroy_buffer == nullptr || get_buffer_requirements == nullptr
        || get_win32_properties == nullptr || allocate_memory == nullptr || free_memory == nullptr
        || bind_buffer_memory == nullptr || create_semaphore == nullptr || destroy_semaphore == nullptr
        || import_semaphore == nullptr || get_properties == nullptr || get_memory == nullptr) {
      throw std::runtime_error("Vulkan external-memory/semaphore functions unavailable on this device");
    }
    VkPhysicalDeviceIDProperties identity{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &identity};
    get_properties(native.physical, &properties);
    if (identity.deviceLUIDValid != VK_TRUE) throw std::runtime_error("Vulkan device has no interoperable Windows adapter LUID");
    LUID luid{};
    static_assert(sizeof(luid) == VK_LUID_SIZE);
    std::memcpy(&luid, identity.deviceLUID, sizeof(luid));
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))
        || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))
        || FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dx12)))) {
      throw std::runtime_error("D3D12 device for the exact Vulkan adapter could not be created");
    }
    if (unwrap != nullptr) {
      auto* raw = unwrap(dx12.Get());
      if (raw != nullptr && raw != dx12.Get()) {
        // Keep the borrowed base alive independently of any host proxy ref.
        host_proxy = std::move(dx12);
        dx12 = raw;
      }
    }
    get_memory(native.physical, &memory_properties);
  }
};

// Imported objects are retired only after both APIs' final readers complete.
// The native owner supplies those fences; elapsed source frames are not proof.
struct SharedBuffer {
  InteropDevice* device = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> dx12;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint64_t bytes = 0;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

  SharedBuffer(InteropDevice* owner, uint64_t size) : device(owner), bytes(size) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = bytes, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
        .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (FAILED(device->dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &description,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&dx12)))) {
      throw std::runtime_error("D3D12 shared buffer creation failed");
    }
    const VkExternalMemoryBufferCreateInfo external{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT};
    const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &external,
        .size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (device->create_buffer(device->native.device, &info, nullptr, &buffer) != VK_SUCCESS) {
      throw std::runtime_error("Vulkan interop buffer creation failed");
    }
    HANDLE handle = nullptr;
    if (FAILED(device->dx12->CreateSharedHandle(dx12.Get(), nullptr, GENERIC_ALL, nullptr, &handle))) {
      device->destroy_buffer(device->native.device, buffer, nullptr);
      buffer = VK_NULL_HANDLE;
      throw std::runtime_error("D3D12 shared buffer handle failed");
    }
    VkMemoryRequirements requirements{};
    device->get_buffer_requirements(device->native.device, buffer, &requirements);
    VkMemoryWin32HandlePropertiesKHR properties{.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    const auto queried = device->get_win32_properties(device->native.device,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, handle, &properties);
    uint32_t memory_type = UINT32_MAX;
    if (queried == VK_SUCCESS) {
      const uint32_t compatible = requirements.memoryTypeBits & properties.memoryTypeBits;
      for (uint32_t index = 0; index < device->memory_properties.memoryTypeCount; ++index) {
        if ((compatible & (1u << index)) != 0
            && (device->memory_properties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
          memory_type = index;
          break;
        }
      }
    }
    VkResult allocated = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    if (memory_type != UINT32_MAX) {
      const VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = buffer};
      const VkImportMemoryWin32HandleInfoKHR imported{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
          .pNext = &dedicated, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, .handle = handle};
      const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imported,
          .allocationSize = device->dx12->GetResourceAllocationInfo(0, 1, &description).SizeInBytes, .memoryTypeIndex = memory_type};
      allocated = device->allocate_memory(device->native.device, &allocation, nullptr, &memory);
    }
    // NT handle ownership remains with this importer after a Vulkan import.
    CloseHandle(handle);
    if (allocated != VK_SUCCESS || device->bind_buffer_memory(device->native.device, buffer, memory, 0) != VK_SUCCESS) {
      if (memory != VK_NULL_HANDLE) device->free_memory(device->native.device, memory, nullptr);
      device->destroy_buffer(device->native.device, buffer, nullptr);
      memory = VK_NULL_HANDLE; buffer = VK_NULL_HANDLE;
      throw std::runtime_error("Vulkan import of the D3D12 shared buffer failed");
    }
  }
  SharedBuffer(const SharedBuffer&) = delete;
  SharedBuffer& operator=(const SharedBuffer&) = delete;

  ~SharedBuffer() {
    if (buffer != VK_NULL_HANDLE) device->destroy_buffer(device->native.device, buffer, nullptr);
    if (memory != VK_NULL_HANDLE) device->free_memory(device->native.device, memory, nullptr);
  }

  void Transition(ID3D12GraphicsCommandList* commands, D3D12_RESOURCE_STATES next) {
    if (state == next) return;
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = dx12.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = state, .StateAfter = next}};
    commands->ResourceBarrier(1, &barrier);
    state = next;
  }
};

struct SharedFence {
  InteropDevice* device = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Fence> dx12;
  VkSemaphore semaphore = VK_NULL_HANDLE;

  explicit SharedFence(InteropDevice* owner, bool timeline = false, ID3D12Fence* existing = nullptr) : device(owner) {
    HANDLE handle = nullptr;
    // Optional read-only import of an already shared producer fence. The
    // normal owner still creates and signals its own fence unchanged.
    if (existing) dx12 = existing;
    if ((!dx12 && FAILED(device->dx12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&dx12))))
        || FAILED(device->dx12->CreateSharedHandle(dx12.Get(), nullptr, GENERIC_ALL, nullptr, &handle))) {
      throw std::runtime_error("D3D12 shared fence creation failed");
    }
    // D3D12_FENCE supports binary semaphore imports as specified by Vulkan;
    // submit values retain the fence semantics without changing game features.
    const VkSemaphoreTypeCreateInfo type{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    const VkSemaphoreCreateInfo info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = (timeline ? &type : nullptr)};
    const auto created = device->create_semaphore(device->native.device, &info, nullptr, &semaphore);
    const VkImportSemaphoreWin32HandleInfoKHR imported{.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR,
        .semaphore = semaphore, .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT, .handle = handle};
    const auto result = (created == VK_SUCCESS
        ? device->import_semaphore(device->native.device, &imported) : created);
    CloseHandle(handle);
    if (result != VK_SUCCESS) {
      if (semaphore != VK_NULL_HANDLE) device->destroy_semaphore(device->native.device, semaphore, nullptr);
      semaphore = VK_NULL_HANDLE;
      throw std::runtime_error("Vulkan D3D12-fence import failed");
    }
  }
  SharedFence(const SharedFence&) = delete;
  SharedFence& operator=(const SharedFence&) = delete;

  ~SharedFence() {
    if (semaphore != VK_NULL_HANDLE) device->destroy_semaphore(device->native.device, semaphore, nullptr);
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
