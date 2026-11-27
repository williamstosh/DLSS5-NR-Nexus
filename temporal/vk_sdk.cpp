/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "vk_sdk.hpp"

extern "C" __declspec(dllexport) bool NexusTemporalQueryVulkanSdk(
    renodx::addons::dlss5::temporal_backend::vulkan::SdkApi* output) noexcept {
  namespace vk = renodx::addons::dlss5::temporal_backend::vulkan;
  if (output == nullptr || output->abi_version != vk::ABI_VERSION) return false;
  *output = vk::sdk::API;
  return true;
}
