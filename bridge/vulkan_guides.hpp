/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <memory>

#include "scene_camera.hpp"
#include "scene_transport.hpp"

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
  SceneProjection camera;
  std::array<float, 2> raster_jitter_uv{};
  uint64_t key = 0;
  bool reversed_known = false, jitter_known = false, jitter_mixed = false;
};

// Cropped, unmodified float channels. The consumer must audit the encoding
// against the corresponding color before publishing motion to a model.
struct VulkanMotionCandidate {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{};
  uint32_t row_bytes = 0;
  uint64_t generation = 0;
  std::shared_ptr<void> hold;
};

struct VulkanScene {
  VulkanDepth depth;
  VulkanMotionCandidate motion;
  VulkanDepth other_depth;
  VulkanMotionCandidate other_motion;
};

}  // namespace renodx::addons::dlss5::bridge
