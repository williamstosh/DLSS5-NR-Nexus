/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>

namespace renodx::addons::dlss5::bridge {

// One submitted snapshot on the Present queue. The depth aspect starts at
// buffer offset zero. Rows are 4-byte aligned, already cropped to the game view.
// The slot keeps the allocation alive until the color copy's GPU receipt.
struct VulkanDepth {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{};
  uint32_t row_bytes = 0;
  bool reversed = false;
  uint64_t generation = 0;
  std::shared_ptr<void> hold;
};

}  // namespace renodx::addons::dlss5::bridge
