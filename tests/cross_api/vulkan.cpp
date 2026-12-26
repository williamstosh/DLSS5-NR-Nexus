/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include "../../bridge/vulkan.hpp"
#include "../vulkan_test_device.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace renodx::addons::dlss5::bridge;
using namespace reshade::api;
using Microsoft::WRL::ComPtr;
namespace vk = nr::test::vk;

constexpr uint32_t WIDTH = 127;
constexpr uint32_t HEIGHT = 69;

void Check(bool condition, const char* reason) {
  if (!condition) throw std::runtime_error(reason);
}

struct Device final : vk::DeviceApiStubs {
  vk::VulkanContext* gpu = nullptr;
  LUID luid{};
  resource_desc desc{};
  uint64_t cache = 0;
  ~Device() { VulkanSource::DestroyDevice(this); }
  uint64_t get_native() const override { return vk::ApiHandle(gpu->device); }
  void get_private_data(const uint8_t*, uint64_t* value) const override { *value = cache; }
  void set_private_data(const uint8_t*, uint64_t value) override { cache = value; }
  device_api get_api() const override { return device_api::vulkan; }
  resource_desc get_resource_desc(resource) const override { return desc; }
  bool get_property(device_properties property, void* data) const override {
    if (property != device_properties::adapter_luid) return false;
    std::memcpy(data, &luid, sizeof(luid));
    return true;
  }
};

// Offscreen Vulkan images use GENERAL for the WSI boundary. The copy itself,
// imported memory, release commands and synchronization are real GPU work.
struct Commands final : vk::CommandListApiStubs {
  Device* api = nullptr;
  VkCommandBuffer active = VK_NULL_HANDLE;
  device* get_device() override { return api; }
  uint64_t get_native() const override { return vk::ApiHandle(active); }
  void barrier(uint32_t count, const resource* handles, const resource_usage* from, const resource_usage* to) override {
    const auto layout = [](resource_usage usage) {
      switch (usage) {
        case resource_usage::undefined: return VK_IMAGE_LAYOUT_UNDEFINED;
        case resource_usage::copy_source: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        case resource_usage::copy_dest: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        case resource_usage::present: return VK_IMAGE_LAYOUT_GENERAL;
        default: throw std::runtime_error("unexpected resource state");
      }
    };
    std::array<VkImageMemoryBarrier, 2> images{};
    Check(count <= images.size(), "barrier count");
    for (uint32_t i = 0; i < count; ++i) {
      images[i] = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = (from[i] == resource_usage::undefined ? 0u : VkAccessFlags(VK_ACCESS_MEMORY_WRITE_BIT)),
          .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
          .oldLayout = layout(from[i]), .newLayout = layout(to[i]),
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = vk::NativeHandle<VkImage>(handles[i].handle),
          .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
    }
    api->gpu->DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(active,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
        count, images.data());
  }
  void copy_texture_region(resource source, uint32_t, const subresource_box* from, resource destination, uint32_t,
                           const subresource_box* to, filter_mode filter) override {
    constexpr VkImageSubresourceLayers layer{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1};
    Check(!from && (to != nullptr) == (api->desc.texture.format == format::b10g10r10a2_unorm),
          "incorrect Vulkan copy or blit selection");
    if (to) {
      Check(!to->left && !to->top && !to->front && to->right == WIDTH && to->bottom == HEIGHT && to->back == 1
                && filter == filter_mode::min_mag_mip_point, "packed 10-bit blit bounds");
      constexpr VkImageBlit blit{.srcSubresource = layer, .srcOffsets = {{}, {WIDTH, HEIGHT, 1}},
          .dstSubresource = layer, .dstOffsets = {{}, {WIDTH, HEIGHT, 1}}};
      api->gpu->DeviceProc<PFN_vkCmdBlitImage>("vkCmdBlitImage")(active, vk::NativeHandle<VkImage>(source.handle),
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk::NativeHandle<VkImage>(destination.handle),
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
      return;
    }
    constexpr VkImageCopy region{.srcSubresource = layer, .dstSubresource = layer, .extent = {WIDTH, HEIGHT, 1}};
    api->gpu->DeviceProc<PFN_vkCmdCopyImage>("vkCmdCopyImage")(active, vk::NativeHandle<VkImage>(source.handle),
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk::NativeHandle<VkImage>(destination.handle),
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  }
};

struct Queue final : command_queue {
  Commands commands;
  uint64_t get_native() const override { return vk::ApiHandle(commands.api->gpu->queue); }
  void get_private_data(const uint8_t*, uint64_t*) const override {}
  void set_private_data(const uint8_t*, uint64_t) override {}
  device* get_device() override { return commands.api; }
  command_queue_type get_type() const override { return command_queue_type::graphics; }
  command_list* get_immediate_command_list() override { return &commands; }
  void wait_idle() const override { throw std::runtime_error("unexpected queue wait"); }
  void flush_immediate_command_list() const override { throw std::runtime_error("premature submit"); }
  void begin_debug_event(const char*, const float*) override {}
  void end_debug_event() override {}
  void insert_debug_marker(const char*, const float*) override {}
  bool wait(fence, uint64_t) override { throw std::runtime_error("unexpected wait"); }
  bool signal(fence, uint64_t) override { throw std::runtime_error("unexpected signal"); }
  uint64_t get_timestamp_frequency() const override { return 0; }
};

struct Window final : swapchain {
  Device* api = nullptr;
  resource color{};
  uint64_t get_native() const override { return 0x123400005678ull; }
  void get_private_data(const uint8_t*, uint64_t*) const override {}
  void set_private_data(const uint8_t*, uint64_t) override {}
  device* get_device() override { return api; }
  void* get_hwnd() const override { return nullptr; }
  resource get_back_buffer(uint32_t) override { return color; }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(color_space) const override { return false; }
  color_space get_color_space() const override { return color_space::unknown; }
};

struct Sink {
  ComPtr<ID3D12Resource> texture;
  ComPtr<ID3D12Fence> ready;
  CaptureSlot slot;
  bool busy = false;
  uint32_t published = 0;
  uint32_t cancelled = 0;
  DXGI_FORMAT expected{};
  LUID luid{};
  bool failed_handle = false;
  ~Sink() {
    if (slot.texture_handle) {
      CloseHandle(slot.texture_handle);
    }
    if (slot.ready_handle) {
      CloseHandle(slot.ready_handle);
    }
  }
  bool Acquire12(ID3D12Device* owner, uint32_t width, uint32_t height, DXGI_FORMAT dx, CaptureSlot* result) {
    if (busy) return false;
    const auto adapter = owner->GetAdapterLuid();
    Check(!std::memcmp(&luid, &adapter, sizeof(luid)), "wrong adapter");
    Check(width == WIDTH && height == HEIGHT && dx == expected, "wrong layout");
    if (!texture) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = dx, .SampleDesc = {1, 0}};
      Check(SUCCEEDED(owner->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture))), "shared texture");
      Check(SUCCEEDED(owner->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready))), "shared fence");
      Check(SUCCEEDED(owner->CreateSharedHandle(texture.Get(), nullptr, GENERIC_ALL, nullptr, &slot.texture_handle))
          && SUCCEEDED(owner->CreateSharedHandle(ready.Get(), nullptr, GENERIC_ALL, nullptr, &slot.ready_handle)),
          "NT handles");
      slot.texture = texture.Get();
      slot.ready = ready.Get();
      slot.generation = 1;
      slot.value = 1ull << 34;
    }
    ++slot.value;
    *result = slot;
    if (failed_handle) {
      result->texture_handle = nullptr;
    }
    return true;
  }
  void Cancel12(const CaptureSlot&) { ++cancelled; }
  bool Publish12(const CaptureSlot& completed) {
    Check(completed.value == slot.value && completed.texture == texture.Get(), "bad receipt");
    ++published;
    return true;
  }

  void Readback(const std::vector<uint8_t>& bytes) const {
    ComPtr<ID3D12Device> owner;
    Check(SUCCEEDED(texture->GetDevice(IID_PPV_ARGS(&owner))), "texture owner");
    const auto desc = texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    uint64_t size = 0;
    owner->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &size);
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = size,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    ComPtr<ID3D12Resource> readback;
    Check(SUCCEEDED(owner->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))), "readback");
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> done;
    const D3D12_COMMAND_QUEUE_DESC type{};
    Check(SUCCEEDED(owner->CreateCommandQueue(&type, IID_PPV_ARGS(&queue)))
        && SUCCEEDED(owner->CreateCommandAllocator(type.Type, IID_PPV_ARGS(&allocator)))
        && SUCCEEDED(owner->CreateCommandList(0, type.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))
        && SUCCEEDED(owner->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done))), "D3D12 reader");
    const D3D12_TEXTURE_COPY_LOCATION src{.pResource = texture.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = readback.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = layout};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Check(SUCCEEDED(list->Close()), "readback close");
    ID3D12CommandList* lists[]{list.Get()};
    queue->ExecuteCommandLists(1, lists);
    Check(SUCCEEDED(queue->Signal(done.Get(), 1)), "readback submit");
    const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Check(event && SUCCEEDED(done->SetEventOnCompletion(1, event)), "readback event");
    const auto wait = WaitForSingleObject(event, 3000);
    CloseHandle(event);
    Check(wait == WAIT_OBJECT_0 && done->GetCompletedValue() == 1, "readback timeout");
    void* data = nullptr;
    Check(SUCCEEDED(readback->Map(0, nullptr, &data)), "readback map");
    const auto stride = bytes.size() / HEIGHT;
    for (uint32_t y = 0; y < HEIGHT; ++y) {
      Check(!std::memcmp(static_cast<const uint8_t*>(data) + y * layout.Footprint.RowPitch,
          bytes.data() + y * stride, stride), "pixel mismatch");
    }
    readback->Unmap(0, nullptr);
  }
};
}  // namespace

int main(int argc, char** argv) {
  try {
    uint32_t vendor = 0x10de;
    if (argc != 1) {
      Check(argc == 3 && std::string_view(argv[1]) == "--vendor", "expected --vendor amd|nvidia");
      const std::string_view name(argv[2]);
      Check(name == "amd" || name == "nvidia", "unknown vendor");
      vendor = name == "amd" ? 0x1002u : 0x10deu;
    }
    Check(vk::ApiHandle(vk::NativeHandle<VkImage>(0x432100001234ull)) == 0x432100001234ull, "narrowed VkImage");
    for (const bool semaphore : {true, false}) {
      vk::VulkanContext gpu(false, {}, {.graphics = true, .transfer_only = true,
          .external_semaphore = semaphore, .vendor_id = vendor});
      Check(!!gpu.DeviceProc<PFN_vkImportSemaphoreWin32HandleKHR>("vkImportSemaphoreWin32HandleKHR") == semaphore,
          "actual external semaphore extension");
      VkPhysicalDeviceIDProperties id{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
      VkPhysicalDeviceProperties2 props{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
      gpu.InstanceProc<PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2")(gpu.physical, &props);
      Check(props.properties.vendorID == vendor, "wrong Vulkan adapter vendor");
      Check(id.deviceLUIDValid, "adapter LUID");
      Device api;
      api.gpu = &gpu;
      std::memcpy(&api.luid, id.deviceLUID, sizeof(api.luid));
      VulkanSource::InitDevice(&api);
      const auto cache = api.cache;
      VulkanSource::InitDevice(&api);
      Check(cache && api.cache == cache, "device state replaced");
      Queue queue;
      queue.commands.api = &api;
      Window window;
      window.api = &api;
      const VkCommandBufferAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
          .commandPool = gpu.command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
      VkCommandBuffer next = VK_NULL_HANDLE;
      vk::Require(gpu.DeviceProc<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(
          gpu.device, &allocate, &next), "alternate immediate buffer");
      VulkanSource source;
      struct Case {
        format api;
        VkFormat vk;
        DXGI_FORMAT dx;
        size_t bpp;
      };
      constexpr Case formats[]{
          {format::r8g8b8a8_unorm, VK_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, 4},
          {format::b8g8r8a8_unorm_srgb, VK_FORMAT_B8G8R8A8_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM, 4},
          {format::r8g8b8a8_typeless, VK_FORMAT_R8G8B8A8_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM, 4},
          {format::b8g8r8a8_typeless, VK_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, 4},
          {format::r10g10b10a2_unorm, VK_FORMAT_A2B10G10R10_UNORM_PACK32, DXGI_FORMAT_R10G10B10A2_UNORM, 4},
          {format::b10g10r10a2_unorm, VK_FORMAT_A2R10G10B10_UNORM_PACK32, DXGI_FORMAT_R10G10B10A2_UNORM, 4},
          {format::r16g16b16a16_float, VK_FORMAT_R16G16B16A16_SFLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, 8}};
      for (const auto& test : formats) {
        Sink sink;
        sink.expected = test.dx;
        sink.luid = api.luid;
        api.desc = {WIDTH, HEIGHT, 1, 1, test.api, 1, memory_heap::gpu_only, resource_usage::copy_source};
        std::vector<uint8_t> data(WIDTH * HEIGHT * test.bpp);
        const VkBufferCreateInfo upload_desc{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = data.size(), .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
        VkBuffer upload = VK_NULL_HANDLE;
        vk::Require(gpu.DeviceProc<PFN_vkCreateBuffer>("vkCreateBuffer")(gpu.device, &upload_desc, nullptr, &upload),
            "upload buffer");
        const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
            .format = test.vk, .extent = {WIDTH, HEIGHT, 1}, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VkImage image = VK_NULL_HANDLE;
        vk::Require(gpu.DeviceProc<PFN_vkCreateImage>("vkCreateImage")(gpu.device, &info, nullptr, &image), "source");
        window.color = {vk::ApiHandle(image)};
        const auto memory = [&](const VkMemoryRequirements& requirements, VkMemoryPropertyFlags flags) {
          const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
              .allocationSize = requirements.size, .memoryTypeIndex = gpu.MemoryType(requirements.memoryTypeBits, flags)};
          VkDeviceMemory block = VK_NULL_HANDLE;
          vk::Require(gpu.DeviceProc<PFN_vkAllocateMemory>("vkAllocateMemory")(
              gpu.device, &allocation, nullptr, &block), "memory");
          return block;
        };
        VkMemoryRequirements requirements{};
        gpu.DeviceProc<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(gpu.device, image, &requirements);
        const auto local = memory(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vk::Require(gpu.DeviceProc<PFN_vkBindImageMemory>("vkBindImageMemory")(gpu.device, image, local, 0), "bind image");
        gpu.DeviceProc<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(gpu.device, upload, &requirements);
        const auto host = memory(requirements, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        vk::Require(gpu.DeviceProc<PFN_vkBindBufferMemory>("vkBindBufferMemory")(gpu.device, upload, host, 0), "bind upload");
        for (uint32_t frame = 0; frame < 7; ++frame) {
          const auto expected_frames = (frame > 2 ? frame - 1 : frame);
          if (frame == 3) {
            ++sink.slot.generation;
          }
          for (size_t i = 0; i < data.size(); ++i) {
            data[i] = static_cast<uint8_t>(i * 17 + i / 13 + frame * 71);
          }
          void* mapped = nullptr;
          vk::Require(gpu.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(gpu.device, host, 0, data.size(), 0, &mapped), "map");
          if (test.api == format::b10g10r10a2_unorm) {
            // Sweep all 1,024 codes of each component and all alpha codes.
            for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) {
              const uint32_t blue = (i + frame * 3) & 1023;
              const uint32_t green = (i * 321 + frame * 13) & 1023;
              const uint32_t red = (i * 87 + frame * 79) & 1023;
              const uint32_t alpha = i & 3;
              const uint32_t input = blue | (green << 10) | (red << 20) | (alpha << 30);
              const uint32_t output = red | (green << 10) | (blue << 20) | (alpha << 30);
              std::memcpy(static_cast<uint8_t*>(mapped) + i * 4, &input, sizeof(input));
              std::memcpy(data.data() + i * 4, &output, sizeof(output));
            }
          } else {
            std::memcpy(mapped, data.data(), data.size());
          }
          gpu.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(gpu.device, host);
          const auto cmd = gpu.command_buffer;
          queue.commands.active = cmd;
          const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
          vk::Require(gpu.DeviceProc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(cmd, &begin), "begin");
          constexpr auto unknown = resource_usage::undefined;
          constexpr auto write = resource_usage::copy_dest;
          constexpr auto present = resource_usage::present;
          queue.commands.barrier(1, &window.color, &unknown, &write);
          constexpr VkBufferImageCopy region{.imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
              .imageExtent = {WIDTH, HEIGHT, 1}};
          gpu.DeviceProc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(
              cmd, upload, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
          queue.commands.barrier(1, &window.color, &write, &present);
          if (!frame) {
            if (test.api == format::b8g8r8a8_typeless) {
              api.luid.LowPart ^= 1;
              Check(!source.Present(&queue, &window, &sink), "reused a device with a stale LUID");
              api.luid.LowPart ^= 1;
              source.Reset();
            }
            sink.busy = true;
            Check(!source.Present(&queue, &window, &sink), "busy slot");
            sink.busy = false;
            sink.failed_handle = true;
            Check(!source.Present(&queue, &window, &sink) && sink.cancelled == 1, "missing handle");
            sink.failed_handle = false;
          }
          Check(source.Present(&queue, &window, &sink), "record transfer");
          Check(!source.FinishPresent(&queue, &window, &sink), "published before host submit");
          Check(sink.published == expected_frames, "unexpected early publication");
          if (frame == 2) {
            Check(!source.Present(&queue, &window, &sink) && sink.cancelled == 1,
                "reused an unsubmitted host command buffer");
          }
          vk::Require(gpu.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(cmd), "end");
          const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
          vk::Require(gpu.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit")(gpu.queue, 1, &submit, VK_NULL_HANDLE), "submit");
          queue.commands.active = next;
          if (frame == 6) {
            // oldSwapchain replacement can be the first event after a WSI
            // failure, before there is another callback to retire the copy.
            source.Reset();
            Check(sink.published == expected_frames && sink.ready->GetCompletedValue() < sink.slot.value,
                "discarded swapchain signalled a failed present");
            break;
          }
          if (frame == 2) {
            // Model an unsuccessful WSI present after the host submitted the
            // copy. No finish_present callback is emitted in that case.
            sink.busy = true;
            const auto timeout = GetTickCount64() + 3000;
            while (sink.cancelled == 1 && GetTickCount64() < timeout) {
              Check(!source.Present(&queue, &window, &sink), "abandoned copy publication");
              Check(!source.FinishPresent(&queue, &window, &sink), "stale callback");
              SwitchToThread();
            }
            Check(sink.cancelled == 2 && sink.published == expected_frames
                && sink.ready->GetCompletedValue() < sink.slot.value, "abandoned copy retirement");
            sink.busy = false;
            continue;
          }
          Check(source.FinishPresent(&queue, &window, &sink) && sink.published == expected_frames + 1, "published");
          Check(source.GetRoute() == (semaphore ? VulkanSource::Route::D3D12_FENCE : VulkanSource::Route::LOCAL_FENCE),
              "actual synchronization route");
          Check(!source.FinishPresent(&queue, &window, &sink), "duplicate publish");
          if (frame == 5) {
            source.Reset();
            Check(source.GetRoute() == VulkanSource::Route::NONE && sink.ready->GetCompletedValue() == sink.slot.value,
                "teardown missed final submission");
          }
          const auto deadline = GetTickCount64() + 3000;
          // Local-fence publication must complete even if the game never
          // presents again. Deliberately do not poll the source here.
          while (sink.ready->GetCompletedValue() < sink.slot.value && GetTickCount64() < deadline) {
            SwitchToThread();
          }
          Check(sink.ready->GetCompletedValue() == sink.slot.value, "D3D12 ready value");
          sink.Readback(data);
        }
        source.Reset();
        gpu.DeviceProc<PFN_vkDestroyBuffer>("vkDestroyBuffer")(gpu.device, upload, nullptr);
        gpu.DeviceProc<PFN_vkDestroyImage>("vkDestroyImage")(gpu.device, image, nullptr);
        const auto release = gpu.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory");
        release(gpu.device, host, nullptr);
        release(gpu.device, local, nullptr);
        std::printf("NATIVE_GPU ptr=%zu gpu=%s vendor=%04x driver=%08x luid=%08lx:%08lx family=%u sync=%s "
                    "api=%u dxgi=%u %ux%u frames=%u equal_bytes=%zu\n",
            sizeof(void*) * 8, props.properties.deviceName, props.properties.vendorID, props.properties.driverVersion,
            api.luid.HighPart, api.luid.LowPart, gpu.queue_family,
            (semaphore ? "external" : "local"), static_cast<uint32_t>(test.api), static_cast<uint32_t>(test.dx),
            WIDTH, HEIGHT, sink.published,
            sink.published * data.size());
      }
      VulkanSource::DestroyDevice(&api);
      Check(!api.cache, "device cache survived destruction");
      VulkanSource::InitDevice(&api);
      Check(api.cache != 0, "device reinitialization");
    }
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
