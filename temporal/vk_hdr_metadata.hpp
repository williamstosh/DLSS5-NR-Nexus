/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in the Vulkan owner namespace by both the native and bridge paths.
inline constexpr DXGI_HDR_METADATA_HDR10 EncodeVulkanHdr10(const VkHdrMetadataEXT& metadata) noexcept {
  const auto unit = [](float v) { return static_cast<UINT16>(std::clamp(v, 0.f, 1.f) * 50000.f + 0.5f); };
  return DXGI_HDR_METADATA_HDR10{
      .RedPrimary = {unit(metadata.displayPrimaryRed.x), unit(metadata.displayPrimaryRed.y)},
      .GreenPrimary = {unit(metadata.displayPrimaryGreen.x), unit(metadata.displayPrimaryGreen.y)},
      .BluePrimary = {unit(metadata.displayPrimaryBlue.x), unit(metadata.displayPrimaryBlue.y)},
      .WhitePoint = {unit(metadata.whitePoint.x), unit(metadata.whitePoint.y)},
      // DXGI stores the maximum in whole nits and the minimum in 0.0001 nit.
      .MaxMasteringLuminance = static_cast<UINT>(std::clamp(metadata.maxLuminance, 0.f, 10000.f)),
      .MinMasteringLuminance = static_cast<UINT>(std::clamp(metadata.minLuminance, 0.f, 10000.f) * 10000.f),
      .MaxContentLightLevel = static_cast<UINT16>(std::clamp(metadata.maxContentLightLevel, 0.f, 65535.f)),
      .MaxFrameAverageLightLevel = static_cast<UINT16>(std::clamp(metadata.maxFrameAverageLightLevel, 0.f, 65535.f))};
}
