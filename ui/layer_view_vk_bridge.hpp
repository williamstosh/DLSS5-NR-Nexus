/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "layer_view_fsr_companion.hpp"
#include "layer_view_final_state.hpp"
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
// The Vulkan-to-DX12 physical frontend already creates the exact interop
// device; reuse its imported buffer/fence transport for native NR/SR previews.
// The actual game queue copies only the accepted thumbnail, not scene color.
struct VkDx12ThumbnailTransport {
  std::mutex mutex;
  std::shared_ptr<vk_bridge::InteropDevice> device;
  std::unique_ptr<vk_bridge::SharedBuffer> buffer;
  std::unique_ptr<vk_bridge::SharedFence> fence;
  ComPtr<ID3D12Resource> dx_buffer, image;
  ComPtr<ID3D12Fence> source_fence, copy_fence;
  ComPtr<ID3D12CommandQueue> copy_queue;
  std::shared_ptr<const Preview> source, metadata;
  uintptr_t source_queue = 0;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint64_t source_value = 0, copy_value = 0;
  bool signaled = false;

  // A slot is reused only after its real Vulkan export and every physical
  // display lease retire. Releasing Vk imports leaves the COM objects alive.
  bool Retired() noexcept { std::lock_guard lock(mutex); return !source; }
  bool Matches(const Preview& preview) noexcept {
    std::lock_guard lock(mutex);
    return metadata && metadata->request.generation == preview.request.generation
        && metadata->details.frame_serial == preview.details.frame_serial;
  }
  std::shared_ptr<const Preview> CollectSource(reshade::api::command_queue* queue) noexcept {
    std::lock_guard lock(mutex);
    if (source && queue && source_queue == queue->get_native()) {
      if (!signaled) signaled = queue->signal({reinterpret_cast<uint64_t>(fence->semaphore)}, source_value);
      const auto complete = source_fence->GetCompletedValue();
      if (signaled && complete != UINT64_MAX && complete >= source_value) source.reset();
    }
    // Metadata does not hold the native producer surface after the actual
    // export fence retires; display reads the independent transferred image.
    return !source && signaled ? metadata : nullptr;
  }
  void ReleaseVk() noexcept {
    std::lock_guard lock(mutex);
    buffer.reset();
    fence.reset();
    source.reset();
    device.reset();
  }

  bool Export(std::shared_ptr<vk_bridge::InteropDevice> interop,
              reshade::api::command_queue* queue, const std::shared_ptr<const Preview>& preview) {
    namespace api = reshade::api;
    std::lock_guard lock(mutex);
    const auto native = interop->native;
    if (!queue || !preview->width || !preview->height || native.queue_family == UINT32_MAX) return false;
    const auto actual_queue = reinterpret_cast<VkQueue>(queue->get_native());
    // These are the native owner's observed same-family queues.
    if (actual_queue != native.game_queue && actual_queue != native.present_queue && actual_queue != native.acquire_queue)
      return false;
    const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(native.device_proc(native.device, "vkCmdPipelineBarrier"));
    const auto copy = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(native.device_proc(native.device, "vkCmdCopyImageToBuffer"));
    auto* list = queue->get_immediate_command_list();
    if (!barrier || !copy || !list) return false;
    const auto command = reinterpret_cast<VkCommandBuffer>(list->get_native());
    if (!command) return false;
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = preview->width, .Height = preview->height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0}};
    uint64_t bytes = 0;
    interop->dx12->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    if (!bytes) return false;
    if (!device || device.get() != interop.get()) {
      buffer.reset(); fence.reset(); source_fence.Reset(); dx_buffer.Reset(); image.Reset();
      device = std::move(interop);
      source_value = 0;
    }
    if (!buffer || buffer->bytes != bytes) {
      auto shared = std::make_unique<vk_bridge::SharedBuffer>(device.get(), bytes);
      dx_buffer = shared->dx12;
      buffer = std::move(shared);
    }
    if (!fence) {
      fence = std::make_unique<vk_bridge::SharedFence>(device.get(), true);
      source_fence = fence->dx12;
    }
    if (!image || image->GetDesc().Width != desc.Width || image->GetDesc().Height != desc.Height) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      ComPtr<ID3D12Resource> texture;
      if (FAILED(device->dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                       DIAGNOSTIC_READ, nullptr, IID_PPV_ARGS(&texture)))) return false;
      image = std::move(texture);
    }
    auto details = std::make_shared<Preview>(*preview);
    details->resource = 0; details->view = 0; details->shared_handle = 0;
    details->lease.reset(); details->ready = {}; details->vk_import = {};
    metadata = std::move(details);
    copy_fence.Reset(); copy_queue.Reset(); copy_value = 0;
    source = preview;
    source_queue = queue->get_native();
    ++source_value;
    signaled = false;

    const api::resource texture{preview->resource};
    list->barrier(texture, api::resource_usage::shader_resource, api::resource_usage::copy_source);
    VkBufferMemoryBarrier memory{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
        .dstQueueFamilyIndex = native.queue_family, .buffer = buffer->buffer, .size = buffer->bytes};
    barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 1, &memory, 0, nullptr);
    const VkBufferImageCopy region{.bufferOffset = footprint.Offset,
        .bufferRowLength = footprint.Footprint.RowPitch / 8u, .bufferImageHeight = preview->height,
        .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .imageExtent = {preview->width, preview->height, 1}};
    copy(command, reinterpret_cast<VkImage>(preview->resource), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         buffer->buffer, 1, &region);
    memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    memory.dstAccessMask = 0;
    std::swap(memory.srcQueueFamilyIndex, memory.dstQueueFamilyIndex);
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 0, nullptr, 1, &memory, 0, nullptr);
    list->barrier(texture, api::resource_usage::copy_source, api::resource_usage::shader_resource);
    queue->flush_immediate_command_list();
    signaled = queue->signal({reinterpret_cast<uint64_t>(fence->semaphore)}, source_value);
    return signaled;
  }

  // No CPU wait. The already submitted native signal supplies the GPU
  // visibility; subsequent physical frames reuse the same immutable image.
  bool Record(ID3D12GraphicsCommandList* commands, ID3D12CommandQueue* queue) noexcept {
    std::lock_guard lock(mutex);
    if (!signaled || !image || !dx_buffer || !source_fence) return false;
    if (copy_value) {
      if (copy_queue.Get() == queue || copy_fence->GetCompletedValue() >= copy_value) return true;
      return SUCCEEDED(queue->Wait(copy_fence.Get(), copy_value));
    }
    const auto complete = source_fence->GetCompletedValue();
    if (complete == UINT64_MAX || complete < source_value
        || FAILED(queue->Wait(source_fence.Get(), source_value))) return false;
    DiagnosticBarrier(commands, dx_buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    DiagnosticBarrier(commands, image.Get(), DIAGNOSTIC_READ, D3D12_RESOURCE_STATE_COPY_DEST);
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = dx_buffer.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = image.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    DiagnosticBarrier(commands, image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, DIAGNOSTIC_READ);
    DiagnosticBarrier(commands, dx_buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    copy_queue = queue;
    return true;
  }
  void Submitted(ID3D12Fence* retired, uint64_t value) noexcept {
    std::lock_guard lock(mutex);
    if (!copy_value) { copy_fence = retired; copy_value = value; }
  }
};

inline std::mutex vk_dx12_thumbnail_mutex;
inline auto& vk_dx12_devices = *new std::unordered_map<HWND, std::shared_ptr<vk_bridge::InteropDevice>>;
inline auto& vk_dx12_pool = *new std::vector<std::shared_ptr<VkDx12ThumbnailTransport>>;

inline void RegisterVkDx12Thumbnail(HWND window, const vk_bridge::InteropDevice& device) noexcept {
  try {
    std::lock_guard lock(vk_dx12_thumbnail_mutex);
    if (const auto old = vk_dx12_devices.find(window); old != vk_dx12_devices.end()
        && old->second->native.device == device.native.device && old->second->dx12.Get() == device.dx12.Get()) return;
    vk_dx12_devices[window] = std::make_shared<vk_bridge::InteropDevice>(device);
  } catch (...) {}
}

inline void ForgetVkDx12Thumbnails(VkDevice device) noexcept {
  std::vector<std::shared_ptr<VkDx12ThumbnailTransport>> retired;
  {
    std::lock_guard lock(vk_dx12_thumbnail_mutex);
    std::erase_if(vk_dx12_devices, [&](const auto& item) { return item.second->native.device == device; });
    std::erase_if(vk_dx12_pool, [&](const auto& item) {
      if (item->device && item->device->native.device != device) return false;
      retired.push_back(item);
      return true;
    });
  }
  for (const auto& entry : retired) entry->ReleaseVk();
}

inline void PrepareVkDx12Thumbnail(HWND window, reshade::api::device* host, reshade::api::command_queue* queue,
                                   const Request& request) noexcept {
  try {
    const auto preview = request.mode == Mode::OFF ? nullptr
        : ReadPreview(request.consumer, host->get_native(), queue->get_native());
    const auto current = ReadFinalDx12Image(window, request);
    const auto final_device = ReadFinalGuiDevice();
    if (!final_device && request.mode != Mode::OFF) return;
    std::shared_ptr<VkDx12ThumbnailTransport> transport, ready;
    std::shared_ptr<const Preview> metadata;
    std::shared_ptr<vk_bridge::InteropDevice> interop;
    bool already_exported = false;
    {
      std::lock_guard lock(vk_dx12_thumbnail_mutex);
      const auto found = vk_dx12_devices.find(window);
      if (found == vk_dx12_devices.end() || reinterpret_cast<uintptr_t>(found->second->native.device) != host->get_native()) return;
      interop = found->second;
      if (request.mode != Mode::OFF) {
        ComPtr<IUnknown> actual, expected;
        if (FAILED(final_device.As(&actual)) || FAILED(interop->dx12.As(&expected)) || actual != expected) return;
      }
      size_t count = 0;
      for (auto it = vk_dx12_pool.begin(); it != vk_dx12_pool.end();) {
        auto& slot = *it;
        if (slot->device && slot->device != interop) { ++it; continue; }
        const auto complete = slot->CollectSource(queue);
        if (preview && slot->Matches(*preview)) already_exported = true;
        if (request.mode == Mode::OFF) {
          if (slot.use_count() == 1 && slot->Retired()) {
            it = vk_dx12_pool.erase(it);
            continue;
          }
        } else if (complete && complete->request.generation == request.generation
                   && complete->request.consumer == request.consumer
                   && (!current || complete->details.frame_serial > current->preview->details.frame_serial)
                   && (!metadata || complete->details.frame_serial > metadata->details.frame_serial)) {
          ready = slot;
          metadata = complete;
        }
        // The existing retained or most recent complete result is never reused
        // while a physical display reader still leases it.
        if (slot.use_count() == 1 && slot->Retired() && !transport) transport = slot;
        ++count; ++it;
      }
      if (request.mode != Mode::OFF && preview && preview->details.api == Api::VULKAN && !already_exported) {
        if (transport && ready == transport) transport.reset();
        if (!transport && count < 8) {
          transport = std::make_shared<VkDx12ThumbnailTransport>();
          transport->device = interop;
          vk_dx12_pool.push_back(transport);
        }
      } else {
        transport.reset();
      }
    }
    // Only publish a completed source transfer. The actual physical queue
    // retains its GPU visibility dependency without delaying normal FG output.
    if (ready) {
      auto image = std::make_shared<FinalDx12Image>();
      image->preview = std::move(metadata);
      image->image = ready->image;
      image->transport = ready;
      image->record = +[](void* self, ID3D12GraphicsCommandList* commands, ID3D12CommandQueue* output) noexcept {
        return static_cast<VkDx12ThumbnailTransport*>(self)->Record(commands, output);
      };
      image->submitted = +[](void* self, ID3D12Fence* retired, uint64_t value) noexcept {
        static_cast<VkDx12ThumbnailTransport*>(self)->Submitted(retired, value);
      };
      PublishFinalDx12Image(window, std::move(image));
    }
    if (transport) transport->Export(std::move(interop), queue, preview);
  } catch (...) {}
}

inline void ForgetVkThumbnailDevice(VkDevice device) noexcept {
  ForgetVkDx12Thumbnails(device);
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
