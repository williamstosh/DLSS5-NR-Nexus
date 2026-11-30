/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "vk_sdk.hpp"

extern "C" __declspec(dllexport) bool NexusTemporalQueryVulkanSdk(
    renodx::addons::dlss5::temporal_backend::vulkan::SdkApi* output) noexcept {
  namespace vk = renodx::addons::dlss5::temporal_backend::vulkan;
  if (output == nullptr || output->abi_version != vk::ABI_VERSION) return false;
  *output = vk::sdk::API;
  return true;
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::ffx_pacing::Result
NexusTemporalApplyFfxPacingVulkan(
    void* sdk_proxy, uint64_t generation, const renodx::addons::dlss5::temporal_backend::ffx_pacing::Settings* settings,
    renodx::addons::dlss5::temporal_backend::ffx_pacing::Receipt* receipt) noexcept {
  namespace backend = renodx::addons::dlss5::temporal_backend;
  namespace pacing = backend::ffx_pacing;
  namespace sdk = backend::vulkan::sdk;
  if (receipt == nullptr) return pacing::Result::INVALID_SETTINGS;
  const auto request = pacing::UnavailableReceipt(generation, settings);
  *receipt = request;
  if (settings == nullptr || sdk_proxy == nullptr || generation == 0) return receipt->result;
  try {
    auto* owner = static_cast<sdk::Swapchain*>(sdk_proxy);
    std::shared_lock lock(sdk::active_swapchains.mutex);
    if (sdk::active_swapchains.owners.contains(owner)) {
      return owner->ApplyPacing(generation, request.requested, receipt);
    }
  } catch (...) {
  }
  return receipt->result;
}
