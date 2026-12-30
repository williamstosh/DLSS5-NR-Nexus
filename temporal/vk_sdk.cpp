/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "vk_sdk.hpp"
#include "../temporal_fg_api.hpp"

extern "C" __declspec(dllexport) void NexusTemporalSetPhysicalDiagnosticObserverVk(
    const renodx::addons::dlss5::temporal_backend::vulkan::PhysicalDiagnosticObserver* observer) noexcept {
  renodx::addons::dlss5::temporal_backend::vulkan::sdk::physical_diagnostic_observer.store(observer, std::memory_order_release);
}

extern "C" __declspec(dllexport) bool NexusTemporalQueryVulkanSdk(
    renodx::addons::dlss5::temporal_backend::vulkan::SdkApi* output) noexcept {
  namespace vk = renodx::addons::dlss5::temporal_backend::vulkan;
  if (output == nullptr || output->abi_version != vk::ABI_VERSION) return false;
  *output = vk::sdk::API;
  return true;
}

extern "C" __declspec(dllexport) bool NexusTemporalSetFfxOutputLimitVk(
    void* sdk_proxy, uint32_t fps,
    renodx::addons::dlss5::temporal_backend::OutputLimitStatus* receipt) noexcept {
  namespace backend = renodx::addons::dlss5::temporal_backend;
  namespace sdk = backend::vulkan::sdk;
  if (receipt == nullptr) return false;
  *receipt = {};
  auto* owner = static_cast<sdk::Swapchain*>(sdk_proxy);
  std::shared_lock lock(sdk::active_swapchains.mutex);
  if (!sdk::active_swapchains.owners.contains(owner)) return false;
  owner->work->output_limit.Configure(fps);
  const auto status = owner->work->output_limit.Read();
  // Returning a bound request is separate from confirming a physical acceptance.
  *receipt = {.target_fps = status.target_fps,
              .owner = (status.executing ? backend::PacingOwner::NEXUS : backend::PacingOwner::UNCONFIRMED),
              .software_waits = status.software_waits};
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
