/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include "vk_sdk_native.hpp"  // Defines VK_NO_PROTOTYPES before other Vulkan headers.

#include "ffx_pacing_settings.hpp"
#include "vk_present_extensions.hpp"
#include "vk_sdk_formats.hpp"

#include <FrameInterpolationSwapchainVK.h>
#include <FrameInterpolationSwapchainVK_UiComposition.h>

namespace renodx::addons::dlss5::temporal_backend::vulkan::sdk {

struct SubmittedPresent {
  SdkConfiguration configuration;
  PresentExtensions base;
  PresentExtensions generated;

  SubmittedPresent(const VkPresentInfoKHR& info, const SdkConfiguration& config)
      : configuration(config), base(info, 0, false), generated(info, 0, true) {}
};

struct Swapchain {
  std::shared_mutex mutex;
  Device device;
  FrameInterpolationSwapChainVK sdk;
  std::shared_ptr<WindowWork> work;
  VkSwapchainKHR native = VK_NULL_HANDLE;
  VkAllocationCallbacks allocator{};
  bool custom_allocator = false;
  bool initialized = false;
  uint64_t sequence = 0;
  uint64_t last_async_source = 0;
  bool last_async_capped = false;
  std::unordered_map<uint64_t, std::shared_ptr<SubmittedPresent>> pending;
  ffx_pacing::Application pacing;
  std::atomic_uint64_t base_count{0}, generated_count{0};
  std::atomic<VkResult> native_result{VK_SUCCESS};
  std::atomic<VkResult> unreported_result{VK_SUCCESS};

  Swapchain(const Device& device, const VkAllocationCallbacks* callbacks)
      : device(device), work(std::make_shared<WindowWork>(device)), custom_allocator(callbacks != nullptr) {
    if (callbacks != nullptr) {
      allocator = *callbacks;
    }
  }

  ~Swapchain() {
    if (initialized) {
      work->present_handoff.Stop(VK_ERROR_OUT_OF_DATE_KHR);
      work->output_limit.Configure(0);
      const WindowWorkScope scoped(work.get());
      sdk.destroySwapchain(device.device, custom_allocator ? &allocator : nullptr);
      UnregisterWindow(native);
    }
  }

  static void Complete(void* context, bool generated, VkResult result) noexcept {
    auto* self = static_cast<Swapchain*>(context);
    const auto frame = std::exchange(completing, {});
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
      if (generated) {
        ++self->generated_count;
      } else {
        ++self->base_count;
      }
    }
    if (result != VK_SUCCESS) {
      self->unreported_result.store(result, std::memory_order_relaxed);
    }
    self->native_result.store(result, std::memory_order_relaxed);
    if (!generated && frame.id != 0) {
      std::unique_lock lock(self->mutex);
      self->pending.erase(frame.id);
    }
  }

  struct Completing {
    uint64_t id = 0;
    std::shared_ptr<SubmittedPresent> submission;
  };
  static inline thread_local Completing completing;

  static FfxErrorCode Compose(const FfxPresentCallbackDescription* info, void* context) {
    auto* self = static_cast<Swapchain*>(context);
    completing = {};
    {
      std::shared_lock lock(self->mutex);
      const auto found = self->pending.find(info->frameID);
      if (found != self->pending.end()) {
        completing = {.id = info->frameID, .submission = found->second};
      }
    }
    const auto* submit = completing.submission.get();
    if (active_window_work == nullptr && !info->isInterpolatedFrame && submit != nullptr) {
      // The present-queue worker has removed this source from the SDK's
      // single scheduled slot. The proxy may enqueue the next source now.
      self->work->present_handoff.Taken(info->frameID);
    }
    native_present = {.context = self, .swapchain = self->native,
        .extensions = (submit == nullptr ? nullptr : info->isInterpolatedFrame ? submit->generated.first : submit->base.first),
        .completed = Complete, .generated = info->isInterpolatedFrame, .owner = self->work.get(),
        .composition = static_cast<VkCommandBuffer>(info->commandList),
        .physical_image = static_cast<VkImage>(info->outputSwapChainBuffer.resource)};

    if (info->currentUI.resource != nullptr) return ffxFrameInterpolationUiComposition(info, nullptr);
    // The input already contains any inseparable game HUD or subtitles. Copy
    // bytes, including alpha and HDR code values, without a second compositor.
    const auto commands = static_cast<VkCommandBuffer>(info->commandList);
    const auto source = static_cast<VkImage>(info->currentBackBuffer.resource);
    const auto target = static_cast<VkImage>(info->outputSwapChainBuffer.resource);
    const auto source_layout = (info->currentBackBuffer.state == FFX_RESOURCE_STATE_UNORDERED_ACCESS
        ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkImageSubresourceRange range{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
    VkImageMemoryBarrier barriers[] = {
        {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = source_layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = source, .subresourceRange = range},
        {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = target, .subresourceRange = range}};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0u, nullptr, 0u, nullptr, 2u, barriers);
    const VkImageSubresourceLayers layers{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1};
    const VkImageCopy region{.srcSubresource = layers, .dstSubresource = layers,
        .extent = {info->outputSwapChainBuffer.description.width, info->outputSwapChainBuffer.description.height, 1}};
    vkCmdCopyImage(commands, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
    for (auto& barrier : barriers) {
      std::swap(barrier.oldLayout, barrier.newLayout);
      barrier.srcAccessMask = barrier.dstAccessMask;
      barrier.dstAccessMask = 0;
    }
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 0u, nullptr, 0u, nullptr, 2u, barriers);
    return FFX_OK;
  }

  static FfxErrorCode Generate(const FfxFrameGenerationDispatchDescription* info, void* context) {
    auto* self = static_cast<Swapchain*>(context);
    SdkConfiguration config;
    {
      std::shared_lock lock(self->mutex);
      const auto found = self->pending.find(info->frameID);
      if (found != self->pending.end()) {
        config = found->second->configuration;
      }
    }
    SdkDependency dependency;
    if (!config.enabled || config.generate == nullptr
        || !config.generate(config.context, static_cast<VkCommandBuffer>(info->commandList),
            static_cast<VkImage>(info->presentColor.resource), static_cast<VkImage>(info->outputs[0].resource),
            config.backend_sequence, info->reset, &dependency)) {
      // The pinned WSI passes its mutable local descriptor and reads this
      // field after invoking the nominally const callback. Zero keeps the
      // actual base presentation without accidentally reusing an old output.
      const_cast<FfxFrameGenerationDispatchDescription*>(info)->numInterpolatedFrames = 0;
    } else if (dependency.semaphore != VK_NULL_HANDLE) {
      generation_commands = static_cast<VkCommandBuffer>(info->commandList);
      generation_dependency = dependency;
    }
    return FFX_OK;
  }

  ffx_pacing::Result ApplyPacing(uint64_t generation, const ffx_pacing::Settings& settings,
                                 ffx_pacing::Receipt* receipt) {
    std::unique_lock lock(mutex);
    if (pacing.receipt.application_generation != 0 && pacing.receipt.application_generation != generation) {
      return ffx_pacing::Result::UNAVAILABLE;
    }
    const auto result = ffx_pacing::ApplyVulkan(&pacing, &sdk, generation, settings);
    *receipt = pacing.receipt;
    return result;
  }

  VkResult Present(VkQueue queue, const VkPresentInfoKHR& original, const SdkConfiguration& config) {
    const WindowWorkScope scoped(work.get());
    const bool capped = work->output_limit.Read().target_fps != 0;
    if (last_async_source != 0 && (capped || last_async_capped)) {
      const auto acquire_failure = work->present_handoff.Await(last_async_source);
      if (acquire_failure != VK_SUCCESS) {
        if (acquire_failure < 0) return acquire_failure;
        // A failed real-image acquire can suppress Compose. Let the SDK's
        // own timeline retire this exceptional group before offering another.
        if (!sdk.waitForPresents()) return acquire_failure;
        work->present_handoff.Taken(last_async_source);
      }
    }
    auto submission = std::make_shared<SubmittedPresent>(original, config);
    // Actual Present failure may prevent an SDK compositor callback. Retire
    // exceptional backlog against SDK completion instead of a frame-age guess.
    size_t backlog = 0;
    {
      std::shared_lock lock(mutex);
      backlog = pending.size();
    }
    if (backlog > 16 && sdk.waitForPresents()) {
      std::unique_lock lock(mutex);
      pending.clear();
    }
    const uint64_t id = ++sequence;
    bool stopping_pacer = false;
    {
      std::unique_lock lock(mutex);
      pending.emplace(id, std::move(submission));
      if (config.enabled) {
        pacing.workers_active = true;
      } else {
        stopping_pacer = pacing.workers_active;
      }
    }
    const FfxFrameGenerationConfig configuration{
        .swapChain = reinterpret_cast<FfxSwapchain>(&sdk),
        .presentCallback = Compose, .presentCallbackContext = this,
        .frameGenerationCallback = Generate, .frameGenerationCallbackContext = this,
        .frameGenerationEnabled = config.enabled,
        .interpolationRect = {0, 0, static_cast<int32_t>(config.extent.width), static_cast<int32_t>(config.extent.height)},
        .frameID = id};
    sdk.setFrameGenerationConfig(&configuration);
    if (stopping_pacer) {
      // The real disabled transition has joined the SDK pacing readers. Do
      // not hold the pending/observer lock during that existing SDK wait.
      std::unique_lock lock(mutex);
      pacing.workers_active = false;
      if (pacing.receipt.result == ffx_pacing::Result::WAITING_FOR_INACTIVE) {
        ffx_pacing::ApplyVulkan(&pacing, &sdk, pacing.receipt.application_generation, pacing.receipt.requested);
      }
    }
    const VkSwapchainKHR proxy = reinterpret_cast<VkSwapchainKHR>(&sdk);
    auto request = original;
    request.pNext = nullptr;
    request.pSwapchains = &proxy;
    request.pResults = nullptr;
    PhysicalLimit::Turn base_turn;
    const auto previous_turn = synchronous_present_turn;
    const auto previous_publication = sdk_source_published;
    bool published = false;
    sdk_source_published = (config.enabled ? &published : nullptr);
    if (!config.enabled) {
      // The SDK presents B inline in this mode. Take its one physical turn
      // on the caller before entering the SDK's critical sections.
      base_turn = work->output_limit.BeforePresent();
      synchronous_present_turn = &base_turn;
    }
    const auto restore_call = [&](int*) {
      synchronous_present_turn = previous_turn;
      sdk_source_published = previous_publication;
    };
    int scope = 0;
    const std::unique_ptr<int, decltype(restore_call)> call_scope(&scope, restore_call);
    const auto result = sdk.queuePresent(queue, &request);
    if (published) {
      last_async_source = id;
      last_async_capped = capped;
    } else if (config.enabled) {
      std::unique_lock lock(mutex);
      pending.erase(id);
      return (result == VK_SUCCESS ? VK_ERROR_INITIALIZATION_FAILED : result);
    } else {
      last_async_source = 0;
      last_async_capped = false;
    }
    const auto driver = unreported_result.exchange(VK_SUCCESS, std::memory_order_relaxed);
    if (result == VK_SUCCESS && driver != VK_SUCCESS) return driver;
    return result;
  }
};

struct ActiveSwapchains {
  std::shared_mutex mutex;
  std::unordered_set<Swapchain*> owners;
};
inline ActiveSwapchains active_swapchains;

inline const SdkApi API{
    .create = [](const Device* input, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* allocator,
                 void** output, VkSwapchainKHR* native) noexcept -> VkResult {
      if (!input || !info || !output || !native || input->abi_version != ABI_VERSION) return VK_ERROR_INITIALIZATION_FAILED;
      *output = nullptr;
      *native = VK_NULL_HANDLE;
      if (!input->game_queue || !input->present_queue || !input->acquire_queue || info->imageArrayLayers != 1
          || info->minImageCount > FFX_FRAME_INTERPOLATION_SWAP_CHAIN_MAX_BUFFER_COUNT
          || (info->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) != 0) return VK_ERROR_FEATURE_NOT_PRESENT;
      if (ResolvePromoted(input->device, input->device_proc, "vkWaitSemaphores", "vkWaitSemaphoresKHR") == nullptr
          || ResolvePromoted(input->device, input->device_proc,
              "vkGetSemaphoreCounterValue", "vkGetSemaphoreCounterValueKHR") == nullptr) {
        return VK_ERROR_FEATURE_NOT_PRESENT;
      }
      const auto support = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(
          input->instance_proc(input->instance, "vkGetPhysicalDeviceSurfaceSupportKHR"));
      const auto capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
          input->instance_proc(input->instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
      auto get_format = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
          input->instance_proc(input->instance, "vkGetPhysicalDeviceFormatProperties"));
      VkBool32 present = VK_FALSE;
      VkSurfaceCapabilitiesKHR caps{};
      if (!support || !capabilities || !get_format || support(input->physical, input->queue_family, info->surface, &present) != VK_SUCCESS
          || !present || capabilities(input->physical, info->surface, &caps) != VK_SUCCESS
          || (caps.supportedUsageFlags & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
              != (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return VK_ERROR_FEATURE_NOT_PRESENT;
      VkFormatProperties format{};
      get_format(input->physical, info->imageFormat, &format);
      const bool storage_supported = (format.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
      if (!storage_supported && (info->imageUsage & VK_IMAGE_USAGE_STORAGE_BIT) != 0) return VK_ERROR_FORMAT_NOT_SUPPORTED;
      try {
        Register(*input);
        auto owner = std::make_unique<Swapchain>(*input, allocator);
        const auto previous_native = std::exchange(created_native, &owner->native);
        const auto previous_creation = std::exchange(original_creation, info);
        const bool previous_storage = std::exchange(original_storage_supported, storage_supported);
        const auto restore = [&](int*) {
          created_native = previous_native;
          original_creation = previous_creation;
          original_storage_supported = previous_storage;
        };
        int scope = 0;
        const std::unique_ptr<int, decltype(restore)> restore_scope(&scope, restore);
        auto adjusted = *info;
        adjusted.pNext = nullptr;
        const VkFrameInterpolationInfoFFX queues{
            .physicalDevice = input->physical, .device = input->device,
            .gameQueue = {input->game_queue, input->queue_family, nullptr},
            .presentQueue = {input->present_queue, input->queue_family, nullptr},
            .imageAcquireQueue = {input->acquire_queue, input->queue_family, nullptr},
            .compositionMode = VK_COMPOSITION_MODE_PRESENT_QUEUE_FFX, .pAllocator = allocator};
        owner->initialized = true;
        const WindowWorkScope scoped(owner->work.get());
        const auto result = owner->sdk.init(&adjusted, &queues);
        if (result != VK_SUCCESS) return result;
        if (owner->native == VK_NULL_HANDLE || owner->work->sdk_present_event == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
        owner->work->color_space = info->imageColorSpace;
        owner->work->format = info->imageFormat;
        owner->work->extent = info->imageExtent;
        RegisterWindow(owner->native, owner->work);
        {
          std::unique_lock lock(active_swapchains.mutex);
          active_swapchains.owners.insert(owner.get());
        }
        *native = owner->native;
        *output = owner.release();
        return VK_SUCCESS;
      } catch (...) {
        return VK_ERROR_INITIALIZATION_FAILED;
      }
    },
    .destroy = [](void* context) noexcept {
      auto* owner = static_cast<Swapchain*>(context);
      {
        std::unique_lock lock(active_swapchains.mutex);
        if (active_swapchains.owners.erase(owner) == 0) return;
      }
      delete owner; },
    .images = [](void* context, uint32_t* count, VkImage* images) noexcept {
      auto* owner = static_cast<Swapchain*>(context);
      return owner->sdk.getSwapchainImages(owner->device.device, count, images); },
    .acquire = [](void* context, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) noexcept {
      auto* owner = static_cast<Swapchain*>(context);
      const WindowWorkScope scoped(owner->work.get());
      return owner->sdk.acquireNextImage(owner->device.device, reinterpret_cast<VkSwapchainKHR>(&owner->sdk),
          timeout, semaphore, fence, index); },
    .present = [](void* context, VkQueue queue, const VkPresentInfoKHR* info, const SdkConfiguration* config) noexcept {
      if (!context || !info || info->swapchainCount != 1 || !config) return VK_ERROR_INITIALIZATION_FAILED;
      try {
        return static_cast<Swapchain*>(context)->Present(queue, *info, *config);
      } catch (...) {
        return VK_ERROR_UNKNOWN;
      } },
    .hdr = [](void* context, const VkHdrMetadataEXT* metadata) noexcept {
      auto* owner = static_cast<Swapchain*>(context);
      owner->sdk.setHdrMetadata(owner->device.device, metadata); },
    .wait = [](void* context) noexcept {
      auto* owner = static_cast<Swapchain*>(context);
      owner->work->output_limit.Configure(0);
      const WindowWorkScope scoped(owner->work.get());
      const auto drained = owner->sdk.waitForPresents();
      if (drained) {
        owner->work->present_handoff.Taken(owner->last_async_source);
        owner->last_async_source = 0;
        owner->last_async_capped = false;
      } else {
        owner->work->present_handoff.Stop(VK_ERROR_UNKNOWN);
      }
      return drained; },
    .counts = [](void* context, SdkPresentCounts* output) noexcept {
      const auto* owner = static_cast<Swapchain*>(context);
      *output = {.base = owner->base_count.load(std::memory_order_relaxed),
          .generated = owner->generated_count.load(std::memory_order_relaxed),
          .native_result = owner->native_result.load(std::memory_order_relaxed)}; },
    .release_device = [](VkDevice device) noexcept { Unregister(device); }};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan::sdk
