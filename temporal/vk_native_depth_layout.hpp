/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::temporal_backend::vulkan {

// Synchronization2 can legally specify arbitrary identical layout fields for
// a memory-only dependency. Such a barrier cannot establish an image layout.
constexpr bool NativeLayoutEvidenceIgnored(const VkImageMemoryBarrier2& barrier) {
  return barrier.srcQueueFamilyIndex == barrier.dstQueueFamilyIndex && barrier.oldLayout == barrier.newLayout;
}
constexpr bool NativeLayoutEvidenceIgnored(const VkImageMemoryBarrier&) {
  return false;
}

// The legacy command has the same exception when synchronization2 is enabled.
// Without tracking that feature here, do not establish the combined-aspect
// depth layout from any identical layout pair or a queue ownership transfer.
template <typename ImageBarrier>
constexpr VkImageAspectFlags NativeLayoutProvenAspects(const ImageBarrier& barrier) {
  return barrier.srcQueueFamilyIndex == barrier.dstQueueFamilyIndex && barrier.oldLayout != barrier.newLayout
      ? barrier.subresourceRange.aspectMask : 0;
}

// The buffer copy reads only the depth plane (X8_D24), but layout changes
// cover both aspects. A single-aspect transition is not evidence that the
// other plane can safely be transitioned from the same layout.
constexpr VkImageAspectFlags D24S8Transfer(VkImageAspectFlags view,
                                          VkImageAspectFlags observed,
                                          VkImageLayout layout) {
  constexpr VkImageAspectFlags kDepth = VK_IMAGE_ASPECT_DEPTH_BIT;
  constexpr VkImageAspectFlags kJoint = kDepth | VK_IMAGE_ASPECT_STENCIL_BIT;
  if ((view != kDepth && view != kJoint) || observed != kJoint) return 0;
  switch (layout) {
    case VK_IMAGE_LAYOUT_GENERAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL:
      return kDepth;
    default:
      return 0;
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
