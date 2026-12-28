/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "layer_view_fsr_companion.hpp"
#include "../temporal/vk_interop.hpp"

namespace renodx::addons::dlss5::ui::layer_view {
namespace vk_bridge = temporal_backend::vulkan;

// This is a thumbnail transport, not a scene input. Reuse the project's
// D3D12_RESOURCE Win32 shared buffer and D3D12 fence importer. ReShade's
// shared texture import uses OPAQUE_WIN32, so the Vulkan image displayed by
// ImGui is a regular, ReShade-owned texture populated by one GPU copy.
struct VkThumbnailTransport {
  std::mutex mutex;
  std::shared_ptr<vk_bridge::InteropDevice> device;
  std::unique_ptr<vk_bridge::SharedBuffer> buffer;
  std::unique_ptr<vk_bridge::SharedFence> fence;
  std::shared_ptr<OwnedGuideCapture::Completion> completion;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint64_t ready_value = 0;
  uint32_t width = 0, height = 0;
  VkQueue queue = VK_NULL_HANDLE;
  bool released = false;

  bool Retired() const noexcept {
    if (!completion) return true;
    if (completion->abandoned.load(std::memory_order_acquire)
        && !completion->submitted.load(std::memory_order_acquire)) return true;
    const auto value = completion->value.load(std::memory_order_acquire);
    return value && completion->fence->GetCompletedValue() >= value;
  }

  void Release() noexcept {
    std::lock_guard lock(mutex);
    released = true;
    buffer.reset();
    fence.reset();
    completion.reset();
    device.reset();
  }

  bool Record(vk_bridge::InteropDevice* interop, ID3D12GraphicsCommandList* commands,
              ID3D12Resource* private_image, ID3D12Fence* producer, uint64_t value,
              VkQueue gui_queue, std::shared_ptr<OwnedGuideCapture::Completion> signal) {
    std::lock_guard lock(mutex);
    if (released || !interop || !commands || !private_image || !producer || !value || !gui_queue || !signal) return false;
    const auto desc = private_image->GetDesc();
    if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
        || desc.Width > UINT32_MAX || !desc.Width || !desc.Height || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1) return false;
    // The interop object is copied, not recreated. It holds the exact native
    // device dispatch table and COM device; actual Vulkan device destruction
    // retires these buffers explicitly after the host's existing GPU drain.
    if (device && (device->native.device != interop->native.device || device->dx12.Get() != interop->dx12.Get())) {
      // AcquireVkThumbnail has already proved this slot retired and unleased.
      buffer.reset(); fence.reset(); completion.reset(); device.reset();
    }
    if (!device) device = std::make_shared<vk_bridge::InteropDevice>(*interop);
    uint64_t bytes = 0;
    device->dx12->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    if (!bytes) return false;
    if (!buffer || buffer->bytes != bytes) buffer = std::make_unique<vk_bridge::SharedBuffer>(device.get(), bytes);
    // Import the SAME producer fence already signaled by the generator.
    if (!fence || fence->dx12.Get() != producer) fence = std::make_unique<vk_bridge::SharedFence>(device.get(), true, producer);
    completion = std::move(signal);
    ready_value = value; width = static_cast<uint32_t>(desc.Width); height = desc.Height; queue = gui_queue;

    // The private shared diagnostic image rests in COMMON. Its producer,
    // original source inputs, and SDK result are otherwise untouched.
    DiagnosticBarrier(commands, private_image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    buffer->Transition(commands, D3D12_RESOURCE_STATE_COPY_DEST);
    const D3D12_TEXTURE_COPY_LOCATION src{.pResource = private_image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = buffer->dx12.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = footprint};
    commands->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    buffer->Transition(commands, D3D12_RESOURCE_STATE_COMMON);
    DiagnosticBarrier(commands, private_image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    return true;
  }

  bool Import(reshade::api::device* host, reshade::api::command_queue* host_queue,
              reshade::api::resource* image, reshade::api::resource_view* view) noexcept {
    namespace api = reshade::api;
    if (!host || !host_queue || !image || !view) return false;
    try {
      std::lock_guard lock(mutex);
      if (released || !device || !buffer || !fence || !completion || !completion->accepted.load(std::memory_order_acquire)
          || host->get_api() != api::device_api::vulkan || host->get_native() != reinterpret_cast<uintptr_t>(device->native.device)
          || host_queue->get_native() != reinterpret_cast<uintptr_t>(queue) || device->native.queue_family == UINT32_MAX) return false;
      // Existing receipt already confirms that D3D12 finished. Use the same
      // imported fence as a Vulkan dependency for external memory visibility.
      const auto target = completion->value.load(std::memory_order_acquire);
      if (!target || target != ready_value || completion->fence->GetCompletedValue() < target
          || completion->fence->GetCompletedValue() == UINT64_MAX) return false;
      const auto native = device->native;
      const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(native.device_proc(native.device, "vkCmdPipelineBarrier"));
      const auto copy = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(native.device_proc(native.device, "vkCmdCopyBufferToImage"));
      auto* list = host_queue->get_immediate_command_list();
      if (!barrier || !copy || !list) return false;
      const auto command = reinterpret_cast<VkCommandBuffer>(list->get_native());
      if (!command) return false;
      const api::resource_desc desc{width, height, 1, 1, api::format::r16g16b16a16_float, 1,
          api::memory_heap::gpu_only, api::resource_usage::copy_dest | api::resource_usage::shader_resource};
      if (!host->create_resource(desc, nullptr, api::resource_usage::undefined, image)) return false;
      if (!host->create_resource_view(*image, api::resource_usage::shader_resource,
                                      api::resource_view_desc(desc.texture.format), view)) {
        host->destroy_resource(std::exchange(*image, {}));
        return false;
      }
      // The locked ReShade Vulkan queue::wait wraps a native timeline
      // semaphore directly, so use its existing submission operation.
      if (!host_queue->wait({reinterpret_cast<uint64_t>(fence->semaphore)}, target)) {
        host->destroy_resource_view(std::exchange(*view, {}));
        host->destroy_resource(std::exchange(*image, {}));
        return false;
      }
      // Same cross-API acquire/copy/release contract already used in
      // Vulkan Generator::RecordImport. ReShade records the private image
      // barriers so its actual immediate command list is marked dirty.
      list->barrier(*image, api::resource_usage::undefined, api::resource_usage::copy_dest);
      VkBufferMemoryBarrier memory{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
          .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
          .dstQueueFamilyIndex = native.queue_family, .buffer = buffer->buffer, .size = buffer->bytes};
      barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          0, 0, nullptr, 1, &memory, 0, nullptr);
      const VkBufferImageCopy region{.bufferOffset = footprint.Offset,
          .bufferRowLength = footprint.Footprint.RowPitch / 8u, .bufferImageHeight = height,
          .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
          .imageExtent = {width, height, 1}};
      copy(command, buffer->buffer, reinterpret_cast<VkImage>(image->handle), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      memory.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      memory.dstAccessMask = 0;
      std::swap(memory.srcQueueFamilyIndex, memory.dstQueueFamilyIndex);
      barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          0, 0, nullptr, 1, &memory, 0, nullptr);
      list->barrier(*image, api::resource_usage::copy_dest, api::resource_usage::shader_resource);
      // Submission (not a wait) of the existing host immediate list orders
      // the thumbnail before the ordinary GUI draw on this same queue.
      host_queue->flush_immediate_command_list();
      return true;
    } catch (...) {
      return false;
    }
  }
};

inline std::mutex vk_thumbnail_mutex;
// Explicitly retired on the actual game device's destruction; process exit
// need not invoke Vulkan through an already unloaded layer.
inline auto& vk_thumbnail_pool = *new std::vector<std::shared_ptr<VkThumbnailTransport>>;
inline std::shared_ptr<VkThumbnailTransport> AcquireVkThumbnail(vk_bridge::InteropDevice* device) {
  std::lock_guard lock(vk_thumbnail_mutex);
  size_t count = 0;
  for (auto& texture : vk_thumbnail_pool) {
    if (!texture->device) {
      if (texture.use_count() == 1) return texture;
      continue;
    }
    if (texture->device->native.device != device->native.device) continue;
    ++count;
    if (texture.use_count() == 1 && texture->Retired()) return texture;
  }
  if (count >= 8) return {};
  return vk_thumbnail_pool.emplace_back(std::make_shared<VkThumbnailTransport>());
}
inline void ForgetVkThumbnailDevice(VkDevice device) noexcept {
  std::vector<std::shared_ptr<VkThumbnailTransport>> retired;
  {
    std::lock_guard lock(vk_thumbnail_mutex);
    std::erase_if(vk_thumbnail_pool, [&](const auto& item) {
      if (item->device && item->device->native.device != device) return false;
      retired.push_back(item);
      return true;
    });
  }
  for (const auto& transport : retired) transport->Release();
}

inline void AttachVulkanThumbnail(void* opaque, vk_bridge::InteropDevice* device, ID3D12GraphicsCommandList* commands,
                                 ID3D12Fence* fence, uint64_t value, VkQueue queue) noexcept {
  if (!opaque || !device) return;
  try {
    auto& ticket = *static_cast<OwnedGuideCapture*>(opaque);
    if (!ticket.preview || !ticket.preview->resource || !ticket.completion) return;
    auto transport = AcquireVkThumbnail(device);
    if (!transport) return;
    auto frame = std::make_shared<Preview>(*ticket.preview);
    frame->vk_device = reinterpret_cast<uintptr_t>(device->native.device);
    frame->vk_import = [transport](reshade::api::device* host, reshade::api::command_queue* owner,
                                   reshade::api::resource* image, reshade::api::resource_view* view) {
      return transport->Import(host, owner, image, view);
    };
    if (transport->Record(device, commands, reinterpret_cast<ID3D12Resource*>(frame->resource),
                          fence, value, queue, ticket.completion)) {
      ticket.preview = std::move(frame);
    }
  } catch (...) {
    // Accepted FSR guides and interpolation never depend on viewing a thumbnail.
  }
}
} // namespace renodx::addons::dlss5::ui::layer_view
