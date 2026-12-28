/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../../third_party/mfg-unlocker/source/native/scene_feed/vulkan_camera.h"

#include "../scene_camera.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <span>

namespace renodx::addons::dlss5::bridge::vulkan_wsi {

namespace vk_camera = ::scene_feed::vulkan_camera;

inline SceneProjection DepthProjection(const vk_camera::Frame& frame, VkOffset2D origin, VkExtent2D size) noexcept {
  SceneProjection result;
  auto& rows = result.world_to_clip;
  std::ranges::copy(frame.viewProjection, rows.begin());
  const auto& viewport = frame.viewport;
  if (viewport.width == 0.f) return result;

  // ReadView already made clip Y point up. The copied depth starts at
  // renderArea.offset, so only its center uses the signed viewport height.
  const double sx = static_cast<double>(viewport.width) / size.width;
  const double sy = std::abs(static_cast<double>(viewport.height)) / size.height;
  const double tx = (2. * (static_cast<double>(viewport.x) - origin.x) + viewport.width) / size.width - 1.;
  const double ty = 1. - (2. * (static_cast<double>(viewport.y) - origin.y) + viewport.height) / size.height;
  // Keep the original DSV range. CameraHistory accounts for the shared plane's near-one convention.
  const double sz = static_cast<double>(viewport.maxDepth) - viewport.minDepth;
  for (size_t i = 0; i < 4; ++i) {
    const double w = rows[12 + i];
    rows[i] = sx * rows[i] + tx * w;
    rows[4 + i] = sy * rows[4 + i] + ty * w;
    rows[8 + i] = sz * rows[8 + i] + viewport.minDepth * w;
  }
  return result;
}

// The upstream reader owns one device. Keep its buffer and descriptor
// registrations across demand changes, since maps can outlive a swapchain.
// Only an active recording on the requested output can supply a sample.
class CameraInputs {
  std::atomic_uint64_t epoch_{0};
  uint64_t next_ = 0;
  bool pending_ = false;

 public:
#if defined(NR_NEXUS_DEV_CONTROL)
  std::atomic_uint32_t maps{0}, sets_bound{0};
#endif
  uint64_t Epoch() const noexcept { return epoch_.load(std::memory_order_acquire); }

  // These transitions and submissions run under the DepthSource lock.
  void Stop() noexcept {
    if (epoch_.exchange(0, std::memory_order_acq_rel)) vk_camera::ResetObservation();
    pending_ = false;
  }

  void Configure(VkDevice device, bool requested, VkExtent2D extent) noexcept {
    if (!requested || !vk_camera::Owns(device)) {
      if (Epoch()) Stop();
    } else if (!Epoch()) {
      vk_camera::PresentObserved(extent.width, extent.height, VK_NULL_HANDLE);
      epoch_.store(++next_, std::memory_order_release);
    }
  }

  void Submitted(VkCommandBuffer command) noexcept {
    vk_camera::Submitted(&command, 1);
    pending_ = true;
  }

  void Finish(VkExtent2D extent, VkImage depth = VK_NULL_HANDLE, uint64_t depth_pass = 0) noexcept {
    if (pending_) vk_camera::PresentObserved(extent.width, extent.height, depth, depth_pass);
    pending_ = false;
  }

  void Mapped(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags, void** data) {
    if (!vk_camera::Owns(device)) return;
    vk_camera::Mapped(memory, offset, size, *data);
#if defined(NR_NEXUS_DEV_CONTROL)
    maps.fetch_add(1, std::memory_order_relaxed);
#endif
  }
  void Mapped2(VkDevice device, const VkMemoryMapInfo* info, void** data) {
    Mapped(device, info->memory, info->offset, info->size, info->flags, data);
  }
  void Unmapped(VkDevice device, VkDeviceMemory memory) {
    if (vk_camera::Owns(device)) vk_camera::Unmapped(memory);
  }
  void Unmapped2(VkDevice device, const VkMemoryUnmapInfo* info) { Unmapped(device, info->memory); }
  void Freed(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks*) { Unmapped(device, memory); }
  void Created(VkDevice device, const VkBufferCreateInfo* info, const VkAllocationCallbacks*, VkBuffer* buffer) {
    if (vk_camera::Owns(device)) vk_camera::BufferCreated(*info, *buffer);
  }
  void Bound(VkDevice device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
    if (vk_camera::Owns(device)) vk_camera::BufferBound(buffer, memory, offset);
  }
  void Bound2(VkDevice device, uint32_t count, const VkBindBufferMemoryInfo* bindings) {
    if (!vk_camera::Owns(device)) return;
    for (const auto& entry : std::span(bindings, count))
      vk_camera::BufferBound(entry.buffer, entry.memory, entry.memoryOffset);
  }
  void Destroyed(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks*) {
    if (vk_camera::Owns(device)) vk_camera::BufferDestroyed(buffer);
  }
  void LayoutCreated(VkDevice device, const VkDescriptorSetLayoutCreateInfo* info,
                     const VkAllocationCallbacks*, VkDescriptorSetLayout* layout) {
    if (vk_camera::Owns(device)) vk_camera::LayoutCreated(*info, *layout);
  }
  void LayoutDestroyed(VkDevice device, VkDescriptorSetLayout layout, const VkAllocationCallbacks*) {
    if (vk_camera::Owns(device)) vk_camera::LayoutDestroyed(layout);
  }
  void Allocated(VkDevice device, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* sets) {
    if (vk_camera::Owns(device)) vk_camera::SetsAllocated(*info, sets);
  }
  void Written(VkDevice device, uint32_t writes, const VkWriteDescriptorSet* write,
               uint32_t copies, const VkCopyDescriptorSet* copy) {
    if (vk_camera::Owns(device)) vk_camera::SetsWritten(writes, write, copies, copy);
  }
  void TemplateCreated(VkDevice device, const VkDescriptorUpdateTemplateCreateInfo* info,
                       const VkAllocationCallbacks*, VkDescriptorUpdateTemplate* result) {
    if (vk_camera::Owns(device)) vk_camera::TemplateCreated(*info, *result);
  }
  void TemplateDestroyed(VkDevice device, VkDescriptorUpdateTemplate entry, const VkAllocationCallbacks*) {
    if (vk_camera::Owns(device)) vk_camera::TemplateDestroyed(entry);
  }
  void TemplateWritten(VkDevice device, VkDescriptorSet set, VkDescriptorUpdateTemplate entry, const void* data) {
    if (vk_camera::Owns(device)) vk_camera::SetWritten(set, entry, data);
  }

  void Sets(VkCommandBuffer command, VkPipelineBindPoint point, VkPipelineLayout, uint32_t first,
            uint32_t count, const VkDescriptorSet* sets, uint32_t dynamic_count, const uint32_t* offsets) {
    if (point != VK_PIPELINE_BIND_POINT_GRAPHICS || !Epoch()) return;
    vk_camera::SetsBound(command, false, first, count, sets, dynamic_count, offsets);
#if defined(NR_NEXUS_DEV_CONTROL)
    sets_bound.fetch_add(1, std::memory_order_relaxed);
#endif
  }
  void Sets2(VkCommandBuffer command, const VkBindDescriptorSetsInfo* info) {
    if (info->stageFlags & VK_SHADER_STAGE_ALL_GRAPHICS)
      Sets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, info->layout, info->firstSet, info->descriptorSetCount,
           info->pDescriptorSets, info->dynamicOffsetCount, info->pDynamicOffsets);
  }
  void Viewport(VkCommandBuffer command, uint32_t first, uint32_t count, const VkViewport* values) {
    if (!first && count && Epoch()) vk_camera::ViewportSet(command, *values);
  }
  void Viewports(VkCommandBuffer command, uint32_t count, const VkViewport* values) {
    Viewport(command, 0, count, values);
  }
};

}  // namespace renodx::addons::dlss5::bridge::vulkan_wsi
