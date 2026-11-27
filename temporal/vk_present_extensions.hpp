/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <memory>
#include <stdexcept>
#include <vector>

#include "../temporal_vulkan_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan {

// The public structures carrying arrays are indexed by the application
// batch. The SDK asynchronously presents one swapchain, so retain selected
// payloads independently of the lifetime of the application's present call.
struct PresentExtensions {
  std::vector<std::shared_ptr<void>> storage;
  const void* first = nullptr;
  VkBaseOutStructure* last = nullptr;

  template <typename T>
  const T* Array(const T* pointer, size_t count) {
    if (count == 0) return nullptr;
    auto value = std::make_shared<std::vector<T>>(pointer, pointer + count);
    const auto* result = value->data();
    storage.push_back(std::move(value));
    return result;
  }

  template <typename T>
  void Append(T value) {
    value.pNext = nullptr;
    auto item = std::make_shared<T>(value);
    auto* base = reinterpret_cast<VkBaseOutStructure*>(item.get());
    if (last != nullptr) {
      last->pNext = base;
    } else {
      first = base;
    }
    last = base;
    storage.push_back(std::move(item));
  }

  PresentExtensions(const VkPresentInfoKHR& info, uint32_t index, bool generated) {
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node != nullptr; node = node->pNext) {
      switch (node->sType) {
        case VK_STRUCTURE_TYPE_DISPLAY_PRESENT_INFO_KHR:
          Append(*reinterpret_cast<const VkDisplayPresentInfoKHR*>(node));
          break;
        case VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_INFO_KHR: {
          auto value = *reinterpret_cast<const VkDeviceGroupPresentInfoKHR*>(node);
          value.swapchainCount = 1;
          value.pDeviceMasks = Array(value.pDeviceMasks + index, 1);
          Append(value);
          break;
        }
        case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR: {
          auto value = *reinterpret_cast<const VkSwapchainPresentModeInfoKHR*>(node);
          value.swapchainCount = 1;
          value.pPresentModes = Array(value.pPresentModes + index, 1);
          Append(value);
          break;
        }
        case VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR: {
          if (generated) break;
          auto value = *reinterpret_cast<const VkPresentRegionsKHR*>(node);
          auto region = value.pRegions[index];
          region.pRectangles = Array(region.pRectangles, region.rectangleCount);
          value.swapchainCount = 1;
          value.pRegions = Array(&region, 1);
          Append(value);
          break;
        }
        case VK_STRUCTURE_TYPE_PRESENT_ID_KHR: {
          if (generated) break;
          auto value = *reinterpret_cast<const VkPresentIdKHR*>(node);
          value.swapchainCount = 1;
          value.pPresentIds = Array(value.pPresentIds + index, 1);
          Append(value);
          break;
        }
        case VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR: {
          if (generated) break;
          auto value = *reinterpret_cast<const VkPresentId2KHR*>(node);
          value.swapchainCount = 1;
          value.pPresentIds = Array(value.pPresentIds + index, 1);
          Append(value);
          break;
        }
        case VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE: {
          if (generated) break;
          auto value = *reinterpret_cast<const VkPresentTimesInfoGOOGLE*>(node);
          value.swapchainCount = 1;
          value.pTimes = Array(value.pTimes + index, 1);
          Append(value);
          break;
        }
        case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR: {
          if (generated) break;
          auto value = *reinterpret_cast<const VkSwapchainPresentFenceInfoKHR*>(node);
          value.swapchainCount = 1;
          value.pFences = Array(value.pFences + index, 1);
          Append(value);
          break;
        }
        case VK_STRUCTURE_TYPE_FRAME_BOUNDARY_EXT: {
          if (generated || index + 1 != info.swapchainCount) break;
          auto value = *reinterpret_cast<const VkFrameBoundaryEXT*>(node);
          value.pImages = Array(value.pImages, value.imageCount);
          value.pBuffers = Array(value.pBuffers, value.bufferCount);
          value.pTag = Array(static_cast<const uint8_t*>(value.pTag), value.tagSize);
          Append(value);
          break;
        }
        case static_cast<VkStructureType>(1000613000): // VK_STRUCTURE_TYPE_SET_PRESENT_CONFIG_NV in the pinned registry.
          if (!generated && index + 1 == info.swapchainCount) {
            Append(*reinterpret_cast<const VkSetPresentConfigNV*>(node));
          }
          break;
        case VK_STRUCTURE_TYPE_FRAME_BOUNDARY_TENSORS_ARM: {
          if (generated || index + 1 != info.swapchainCount) break;
          auto value = *reinterpret_cast<const VkFrameBoundaryTensorsARM*>(node);
          value.pTensors = Array(value.pTensors, value.tensorCount);
          Append(value);
          break;
        }
        default:
          throw std::runtime_error("Unknown Vulkan present extension outside the pinned registry");
      }
    }
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
