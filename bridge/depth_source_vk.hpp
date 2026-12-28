/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <reshade_api.hpp>
#include <bit>
#include <memory>
#include "vulkan_guides.hpp"
#include "vulkan_wsi/client.hpp"

namespace renodx::addons::dlss5::bridge::depth_vk {
using Request = vulkan_wsi::DepthRequest;
inline vulkan_wsi::DepthQuery Query() noexcept {
  const auto module = vulkan_wsi::Module();
  return module ? std::bit_cast<vulkan_wsi::DepthQuery>(GetProcAddress(module, "NRNexusVulkanDepthV1")) : nullptr;
}

struct Lease {
  uint64_t device = 0, token = 0;
  ~Lease() {
    if (const auto query = Query()) {
      Request request{.action = Request::Action::RELEASE, .device = device, .lease = token};
      query(&request, sizeof(request));
    }
  }
};

// Close even an intentionally skipped frame. A newly enabled output starts
// observing on the following acquire, never from an earlier generation.
inline VulkanDepth Seal(reshade::api::command_queue* queue, reshade::api::swapchain* chain, bool needed) noexcept {
  const auto query = Query();
  if (!query || !queue || !chain || queue->get_device() != chain->get_device()
      || queue->get_device()->get_api() != reshade::api::device_api::vulkan) return {};
  Request request{.needed = needed, .device = static_cast<uintptr_t>(chain->get_device()->get_native()),
                  .chain = chain->get_native(), .queue = static_cast<uintptr_t>(queue->get_native()),
                  .index = chain->get_current_back_buffer_index()};
  if (needed && request.index < chain->get_back_buffer_count()) {
    if (const auto image = chain->get_back_buffer(request.index); image.handle) {
      const auto desc = chain->get_device()->get_resource_desc(image);
      request.width = desc.texture.width;
      request.height = desc.texture.height;
    }
  }
  if (!query(&request, sizeof(request)) || !request.lease) return {};
  try {
    auto hold = std::make_shared<Lease>();
    hold->device = request.device;
    hold->token = request.lease;
    return {.buffer = std::bit_cast<VkBuffer>(request.buffer), .format = static_cast<VkFormat>(request.format),
        .extent = {request.width, request.height}, .row_bytes = request.row_bytes, .reversed = request.reversed != 0,
        .generation = request.generation, .hold = std::move(hold)};
  } catch (...) {
    request.action = Request::Action::RELEASE;
    query(&request, sizeof(request));
    return {};
  }
}
}  // namespace renodx::addons::dlss5::bridge::depth_vk
