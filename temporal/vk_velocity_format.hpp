/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <dxgiformat.h>
#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::temporal_backend::vulkan {

struct VelocityStorage {
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
  uint32_t bytes = 0;
};

// Preserve raw packed values including the UE empty marker until the
// consumer has the winning reading. SDK tags have their own normalization.
inline constexpr VelocityStorage VelocityFormat(VkFormat format) noexcept {
  switch (format) {
    case VK_FORMAT_R16G16_SFLOAT: return {DXGI_FORMAT_R16G16_FLOAT, 4};
    case VK_FORMAT_R16G16_UNORM: return {DXGI_FORMAT_R16G16_UNORM, 4};
    case VK_FORMAT_R16G16_SNORM: return {DXGI_FORMAT_R16G16_SNORM, 4};
    case VK_FORMAT_R16G16B16A16_UNORM: return {DXGI_FORMAT_R16G16B16A16_UNORM, 8};
    case VK_FORMAT_R16G16B16A16_SNORM: return {DXGI_FORMAT_R16G16B16A16_SNORM, 8};
    case VK_FORMAT_R32G32_SFLOAT: return {DXGI_FORMAT_R32G32_FLOAT, 8};
    default: return {};
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
