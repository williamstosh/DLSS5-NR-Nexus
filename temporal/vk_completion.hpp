/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

#include <chrono>
#include <mutex>
#include <thread>
#include <shared_mutex>
#include <vector>

namespace renodx::addons::dlss5::temporal_backend::vulkan {

inline VkResult WaitForOwnedFence(VkDevice device, PFN_vkGetDeviceProcAddr proc, VkFence fence) {
  const auto wait = reinterpret_cast<PFN_vkWaitForFences>(proc(device, "vkWaitForFences"));
  const auto result = wait(device, 1, &fence, VK_TRUE, UINT64_MAX);
  if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST) return result;
  // A resource error from the wait is not a completion receipt. Check the
  // same fence directly without touching the device's or other windows' queues.
  const auto status = reinterpret_cast<PFN_vkGetFenceStatus>(proc(device, "vkGetFenceStatus"));
  for (;;) {
    const auto observed = status(device, fence);
    if (observed == VK_SUCCESS || observed == VK_ERROR_DEVICE_LOST) return observed;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// One window's ordinary queue submissions, not the current tail of its VkQueue.
// The waiter never owns a queue lock or includes a different window's receipt.
struct QueueReceipts {
  struct Entry {
    VkFence fence = VK_NULL_HANDLE;
    bool submitted = false;
  };

  std::shared_mutex mutex;
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr proc = nullptr;
  std::vector<Entry> entries;

  template <typename T>
  T Call(const char* name) const {
    return reinterpret_cast<T>(proc(device, name));
  }

  VkResult Submit(const auto& submit) {
    std::unique_lock lock(mutex);
    const auto status = Call<PFN_vkGetFenceStatus>("vkGetFenceStatus");
    const auto reset = Call<PFN_vkResetFences>("vkResetFences");
    for (auto& entry : entries) {
      if (entry.submitted) {
        const auto ready = status(device, entry.fence);
        if (ready == VK_NOT_READY) continue;
        if (ready != VK_SUCCESS) return ready;
        const auto cleared = reset(device, 1, &entry.fence);
        if (cleared != VK_SUCCESS) return cleared;
      }
      const auto accepted = submit(entry.fence);
      entry.submitted = (accepted == VK_SUCCESS);
      return accepted;
    }
    auto& entry = entries.emplace_back();
    const VkFenceCreateInfo info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const auto created = Call<PFN_vkCreateFence>("vkCreateFence")(device, &info, nullptr, &entry.fence);
    if (created != VK_SUCCESS) {
      entries.pop_back();
      return created;
    }
    const auto accepted = submit(entry.fence);
    entry.submitted = (accepted == VK_SUCCESS);
    return accepted;
  }

  VkResult Wait() {
    std::shared_lock lock(mutex);
    for (const auto& entry : entries) {
      if (!entry.submitted) continue;
      const auto status = WaitForOwnedFence(device, proc, entry.fence);
      if (status != VK_SUCCESS) return status;
    }
    return VK_SUCCESS;
  }

  ~QueueReceipts() {
    for (const auto& entry : entries) {
      Call<PFN_vkDestroyFence>("vkDestroyFence")(device, entry.fence, nullptr);
    }
  }
};

// Only the last GPU signal for this present is waited. With unextended WSI we
// consume our binary in a fenced queue submission, before issuing the native
// present without it. The presentation engine then owns no dependency on that
// semaphore; the driver retains the swapchain image memory while displaying it.
struct PhysicalBinaryWait {
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr proc = nullptr;
  VkFence fence = VK_NULL_HANDLE;

  VkResult Consume(const VkPresentInfoKHR& info, const auto& submit, VkCommandBuffer overlay = VK_NULL_HANDLE,
                   VkSemaphore overlay_wait = VK_NULL_HANDLE, uint64_t overlay_value = 0) {
    if (info.waitSemaphoreCount == 0 && overlay == VK_NULL_HANDLE) return VK_SUCCESS;
    std::vector<VkPipelineStageFlags> stages(info.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    std::vector<VkSemaphore> waits;
    std::vector<uint64_t> values;
    VkTimelineSemaphoreSubmitInfo timeline{.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    if (overlay_wait) {
      if (info.waitSemaphoreCount) {
        waits.assign(info.pWaitSemaphores, info.pWaitSemaphores + info.waitSemaphoreCount);
      }
      values.resize(info.waitSemaphoreCount, 0);
      waits.push_back(overlay_wait);
      values.push_back(overlay_value);
      stages.push_back(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
      timeline.waitSemaphoreValueCount = static_cast<uint32_t>(values.size());
      timeline.pWaitSemaphoreValues = values.data();
    }
    if (fence == VK_NULL_HANDLE) {
      const auto create = reinterpret_cast<PFN_vkCreateFence>(proc(device, "vkCreateFence"));
      const VkFenceCreateInfo config{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      const auto result = create(device, &config, nullptr, &fence);
      if (result != VK_SUCCESS) return result;
    } else {
      const auto reset = reinterpret_cast<PFN_vkResetFences>(proc(device, "vkResetFences"));
      const auto result = reset(device, 1, &fence);
      if (result != VK_SUCCESS) return result;
    }
    const VkSubmitInfo consume{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = (overlay_wait ? &timeline : nullptr),
        .waitSemaphoreCount = static_cast<uint32_t>(stages.size()),
        .pWaitSemaphores = (overlay_wait ? waits.data() : info.pWaitSemaphores), .pWaitDstStageMask = stages.data(),
        .commandBufferCount = (overlay == VK_NULL_HANDLE ? 0u : 1u),
        .pCommandBuffers = (overlay == VK_NULL_HANDLE ? nullptr : &overlay)};
    const auto submitted = submit(&consume, fence);
    if (submitted != VK_SUCCESS) return submitted;
    return WaitForOwnedFence(device, proc, fence);
  }

  ~PhysicalBinaryWait() {
    if (fence != VK_NULL_HANDLE) {
      const auto destroy = reinterpret_cast<PFN_vkDestroyFence>(proc(device, "vkDestroyFence"));
      destroy(device, fence, nullptr);
    }
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
