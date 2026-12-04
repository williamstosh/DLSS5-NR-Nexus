/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::temporal_backend::vulkan {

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
