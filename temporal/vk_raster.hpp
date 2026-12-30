/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 ImDreamt
 * Copyright (c) 2026 Michael Robles
 * Adapted from MFGAdaUnlock-RenoDx 069406c5, scene_feed/vendor/scene_feed/
 * {vulkan_observer_policy.h,vulkan_observer.cpp}. See THIRD_PARTY_NOTICES.md.
 */
#pragma once

#include <psapi.h>
#include <vulkan/vulkan.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "vk_raster_policy.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan::raster {

namespace policy = ::scene_feed::vulkan_observer;

// DXVK says its name in the version resource of its DLLs, whatever they are called.
inline bool SaysDxvk(HMODULE module) noexcept {
  const HRSRC found = FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16));  // RT_VERSION
  const HGLOBAL loaded = found ? LoadResource(module, found) : nullptr;
  const auto* const text = loaded ? static_cast<const wchar_t*>(LockResource(loaded)) : nullptr;
  const size_t length = text ? SizeofResource(module, found) / sizeof(wchar_t) : 0;
  for (size_t i = 0; i + 4 <= length; ++i)
    if (!wmemcmp(text + i, L"DXVK", 4)) return true;
  return false;
}
inline bool OnDxvk() noexcept {
  static const bool found = [] {
    HMODULE modules[1024];
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &bytes)) return false;
    for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < std::size(modules); ++i)
      if (SaysDxvk(modules[i])) return true;
    return false;
  }();
  return found;
}

// Device objects are shared by concurrent recorders. Viewports and dynamic
// states remain command-local. No registry lock is taken on a draw.
class Pipelines {
 public:
  bool Active() const noexcept { return active_.load(std::memory_order_acquire); }
  bool Observed() const noexcept { return observed_.load(std::memory_order_acquire); }

  void Enable(bool requested) noexcept {
    const bool enabled = requested && OnDxvk();
    if (enabled) observed_.store(true, std::memory_order_release);
    active_.store(enabled, std::memory_order_release);
  }

  void Created(VkDevice, VkPipelineCache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos,
               const VkAllocationCallbacks*, VkPipeline* pipelines) {
    if (!Active() || !infos || !pipelines) return;
    std::unique_lock lock(mutex_);
    for (uint32_t i = 0; i < count; ++i) {
      if (pipelines[i]) pipelines_[pipelines[i]] = ReadPipeline(infos[i]);
    }
  }

  void Destroyed(VkDevice, VkPipeline pipeline, const VkAllocationCallbacks*) {
    if (!pipeline || !Observed()) return;
    std::unique_lock lock(mutex_);
    pipelines_.erase(pipeline);
  }

  uint8_t Bits(VkPipeline pipeline) const {
    std::shared_lock lock(mutex_);
    const auto found = pipelines_.find(pipeline);
    if (found != pipelines_.end()) return found->second;
    // As in RenoDX, an earlier DXVK pipeline can predate this observer.
    return policy::eDynamicTest | policy::eDynamicCompare | policy::eDynamicViewport | policy::eDynamicViewportCount;
  }

 private:
  uint8_t ReadPipeline(const VkGraphicsPipelineCreateInfo& info) const {
    using namespace ::scene_feed::vulkan_observer;
    uint8_t bits = 0;
    // Its parts, where it is put together from libraries.
    for (auto* next = static_cast<const VkBaseInStructure*>(info.pNext); next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR) {
        const auto* const parts = reinterpret_cast<const VkPipelineLibraryCreateInfoKHR*>(next);
        for (uint32_t i = 0; i < parts->libraryCount; ++i)
          if (const auto part = pipelines_.find(parts->pLibraries[i]); part != pipelines_.end()) bits |= part->second;
      }
    if (info.pDynamicState)
      for (uint32_t i = 0; i < info.pDynamicState->dynamicStateCount; ++i) switch (int32_t(info.pDynamicState->pDynamicStates[i])) {
          case VK_DYNAMIC_STATE_VIEWPORT:                bits |= eDynamicViewport; break;
          case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT_EXT: bits |= eDynamicViewportCount; break;
          case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT:   bits |= eDynamicTest; break;
          case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT:    bits |= eDynamicCompare; break;
          default:                                       break;
        }
    // Without rasterization the pointer is not read, and may be anything.
    const bool drawn = !info.pRasterizationState || !info.pRasterizationState->rasterizerDiscardEnable;
    if (drawn && info.pDepthStencilState) {
      if (info.pDepthStencilState->depthTestEnable) bits |= eDepthTest;
      if (AnyDepth(int32_t(info.pDepthStencilState->depthCompareOp))) bits |= eAnyDepth;
    }
    return bits;
  }

  std::atomic_bool active_{false}, observed_{false};
  mutable std::shared_mutex mutex_;
  std::unordered_map<VkPipeline, uint8_t> pipelines_;
};

struct Recording {
  static constexpr uint32_t kViewports = 16;
  std::array<VkViewport, kViewports> viewports{};
  uint32_t count = 0, applied = 0;
  PFN_vkCmdSetViewport set = nullptr;
  PFN_vkCmdSetViewportWithCountEXT set_with_count = nullptr;
  uint8_t pipeline = policy::eDynamicTest | policy::eDynamicCompare | policy::eDynamicViewport | policy::eDynamicViewportCount;
  bool depth_test = true, any_depth = false;

  void Viewports(uint32_t first, uint32_t size, const VkViewport* values, PFN_vkCmdSetViewport ordinary,
                 PFN_vkCmdSetViewportWithCountEXT with_count) noexcept {
    if (!values || !size || first > count || size > kViewports || first + size > kViewports) {
      count = applied = 0;
      return;
    }
    const bool all = with_count || (!first && size >= count);
    std::copy_n(values, size, viewports.data() + first);
    count = all ? size : (std::max)(count, first + size);
    if (all)
      applied = 0;
    else if (applied)
      applied = UINT32_MAX;
    set = ordinary;
    set_with_count = with_count;
  }

  // Each adjustment starts from the game's unsullied viewport state. The
  // stored dispatch is the next layer, never the application's hook.
  void Put(VkCommandBuffer command, VkExtent2D extent, uint32_t step) noexcept {
    if (step == applied || !count) return;
    const auto offset = policy::JitterOf(step);
    std::array<VkViewport, kViewports> values;
    for (uint32_t i = 0; i < count; ++i) {
      auto& v = values[i] = viewports[i];
      if (step && policy::CoversTarget(v.x, v.y, v.width, v.height, extent.width, extent.height)) {
        v.x += offset.x;
        v.y += offset.y;
      }
    }
    if (set_with_count)
      set_with_count(command, count, values.data());
    else
      set(command, 0, count, values.data());
    applied = step;
  }

  void Drawing(VkCommandBuffer command, VkExtent2D extent, uint32_t step, uint32_t draws, policy::JitterUse& use) noexcept {
    if (!step && !applied) return;
    uint32_t move = 0;
    if (step && policy::ComparesDepth(pipeline, depth_test, any_depth)) {
      const bool settable = count && (pipeline & (set_with_count ? policy::eDynamicViewportCount : policy::eDynamicViewport));
      for (uint32_t i = 0; settable && i < count; ++i) {
        const auto& v = viewports[i];
        if (policy::CoversTarget(v.x, v.y, v.width, v.height, extent.width, extent.height)) {
          move = step;
          break;
        }
      }
      use.Add(move ? draws : 0, settable ? 0 : draws, move);
    }
    Put(command, extent, move);
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan::raster
