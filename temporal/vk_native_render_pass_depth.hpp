/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include <cstdint>
#include <vulkan/vulkan.h>
namespace renodx::addons::dlss5::temporal_backend::vulkan {
struct NativeDepthAttachmentEnd {
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageAspectFlags aspects = 0;
  explicit constexpr operator bool() const { return aspects!=0; }
};
// Command-recording-local proof: a declared final layout takes effect only
// at the matching native end. No unsubmitted/other-queue layout is imported.
struct NativeDepthPassState {
  struct Image { VkImage image = VK_NULL_HANDLE; NativeDepthAttachmentEnd state{}; };
  Image open{}, ended{};

  constexpr void Reset() { open = {}; ended = {}; }
  // ReShade begin also reports subpass changes and can run inside the
  // forwarded native begin. It does not own an open native pass.
  constexpr void ObservePublicBegin() { ended = {}; }
  constexpr void Invalidate(VkImage image) {
    if (ended.image == image) ended = {};
  }
  template <typename Barrier>
  constexpr void ObserveImageBarrier(const Barrier& barrier) {
    if (barrier.oldLayout != barrier.newLayout ||
        barrier.srcQueueFamilyIndex != barrier.dstQueueFamilyIndex) {
      Invalidate(barrier.image);
    }
  }

  constexpr void Begin(VkImage image, NativeDepthAttachmentEnd state) {
    if (image && state) open = {image, state};
  }
  constexpr void End() {
    if (open.image) {
      ended = open;
      open = {};
    }
  }
};
constexpr NativeDepthAttachmentEnd NativeDepthAttachmentFinal(
    VkFormat attachmentFormat, VkFormat viewFormat, VkImageLayout finalLayout,
    const VkImageSubresourceRange& subresource, bool separate_stencil_layout, bool image_has_single_mip_layer) {
  constexpr auto joint=VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  // This route initially handles the combined-depth case only. A stencil
  // pNext, a view of only one aspect, or unresolved range must not create a
  // joint proof. The image-description contract stays as strict as barriers.
  if (attachmentFormat!=VK_FORMAT_D24_UNORM_S8_UINT || viewFormat!=attachmentFormat ||
      separate_stencil_layout || !image_has_single_mip_layer ||
      subresource.aspectMask!=joint || subresource.baseMipLevel || subresource.baseArrayLayer ||
      (subresource.levelCount!=1 && subresource.levelCount!=VK_REMAINING_MIP_LEVELS) ||
      (subresource.layerCount!=1 && subresource.layerCount!=VK_REMAINING_ARRAY_LAYERS)) return {};
  switch(finalLayout) {
    case VK_IMAGE_LAYOUT_GENERAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL:
      return {finalLayout,joint};
    default:return {};
  }
}
}
