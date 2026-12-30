/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include "../../bridge/vulkan.hpp"
#include "../../bridge/vulkan_wsi/depth_resolve.hpp"
#include "../vulkan_test_device.hpp"

#include <DirectXPackedVector.h>
#include <embed/vk_bridge_depth.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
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

#include "vulkan_depth_resolve.hpp"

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

// Inject the depth-only transfer bytes at the same boundary as depth_vk::Seal.
// The Vulkan conversion, shared-image import, color receipt and D3D12 readback are real.
struct DepthPattern {
  VulkanDepth input;
  std::vector<float> samples;

  void Record(vk::VulkanContext& gpu, VkCommandBuffer cmd, resource snapshot, uint32_t frame, bool half) {
    const bool d16 = frame == 0;
    const bool d24 = frame == 1 || frame == 2;
    const VkExtent2D extent = d24 ? VkExtent2D{61, 33} : VkExtent2D{WIDTH, HEIGHT};
    const uint32_t stride = d16 ? 2u : 4u;
    input = {.buffer = vk::NativeHandle<VkBuffer>(snapshot.handle),
        .format = d16 ? VK_FORMAT_D16_UNORM : d24 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT,
        .extent = extent, .row_bytes = (extent.width * stride + 3u) & ~3u,
        .reversed = d16 ? half : d24 ? !half : frame == 4, .generation = 100u + frame};

    // Poison the odd D16 tail and D24's unused X8. For forward D32,
    // rounding 1 - 2^-14 to half before inversion would lose the final 2^-14.
    constexpr float values[]{0.f, 1.f, .25f, .75f, .125f, .5f, .625f, 1.f - 1.f / 16384.f};
    std::vector<uint32_t> words(input.row_bytes / 4 * extent.height, 0xababababu);
    for (uint32_t y = 0; y < extent.height; ++y) {
      auto* row = reinterpret_cast<uint8_t*>(words.data()) + y * input.row_bytes;
      for (uint32_t x = 0; x < extent.width; ++x) {
        const uint32_t index = (x + 3 * y + frame) % 8;
        float z = values[index];
        uint32_t code = std::bit_cast<uint32_t>(z);
        if (d16 || d24) {
          const uint32_t maximum = d16 ? 65535u : 16777215u;
          code = index == 7 ? (d16 ? 0x1234u : 0x123456u)
                            : static_cast<uint32_t>(std::lround(static_cast<double>(z) * maximum));
          z = static_cast<float>(code) / static_cast<float>(maximum);
          if (d24) code |= 0xa5000000u;
        }
        std::memcpy(row + x * stride, &code, stride);
        samples.push_back(input.reversed ? z : 1.f - z);
      }
    }
    static_assert(WIDTH * HEIGHT * 4 <= 65536);  // vkCmdUpdateBuffer limit
    gpu.DeviceProc<PFN_vkCmdUpdateBuffer>("vkCmdUpdateBuffer")(
        cmd, input.buffer, 0, words.size() * sizeof(uint32_t), words.data());
  }

  void Verify(const uint8_t* row, uint32_t y, bool half) const {
    const auto sy = static_cast<uint32_t>((y + 0.5) * input.extent.height / HEIGHT);
    for (uint32_t x = 0; x < WIDTH; ++x) {
      const auto sx = static_cast<uint32_t>((x + 0.5) * input.extent.width / WIDTH);
      const float z = samples[sy * input.extent.width + sx];
      if (half) {
        uint16_t actual;
        std::memcpy(&actual, row + x * 2, sizeof(actual));
        if (actual == DirectX::PackedVector::XMConvertFloatToHalf(z)) continue;
      } else {
        float actual;
        std::memcpy(&actual, row + x * 4, sizeof(actual));
        if (std::abs(actual - z) <= 1.5e-7f) continue;
      }
      std::fprintf(stderr, "Depth format=%u reversed=%d target=R%u at (%u,%u) expected=%.9g\n",
          static_cast<uint32_t>(input.format), input.reversed, half ? 16u : 32u, x, y, z);
      throw std::runtime_error("depth readback mismatch");
    }
  }
};

struct Sink {
  ComPtr<ID3D12Resource> texture;
  ComPtr<ID3D12Fence> ready;
  ComPtr<ID3D12Resource> depth;
  HANDLE depth_handle = nullptr;
  DXGI_FORMAT depth_format{};
  uint64_t published_depth = 0;
  ComPtr<ID3D12Resource> motion;
  HANDLE motion_handle = nullptr;
  uint64_t published_motion = 0;
  ComPtr<ID3D12Resource> other_depth, other_motion;
  HANDLE other_depth_handle = nullptr, other_motion_handle = nullptr;
  SceneSupplement facts;
  std::array<float, 2> phase_uv{};
  uint64_t sequence = 0;
  uint64_t CurrentSequence() const noexcept { return sequence; }
  bool published_reversed = false;
  CaptureSlot slot;
  bool busy = false;
  uint32_t published = 0;
  uint32_t cancelled = 0;
  DXGI_FORMAT expected{};
  LUID luid{};
  bool failed_handle = false;
  ~Sink() {
    if (other_depth_handle) CloseHandle(other_depth_handle);
    if (other_motion_handle) CloseHandle(other_motion_handle);
    if (depth_handle) CloseHandle(depth_handle);
    if (motion_handle) CloseHandle(motion_handle);
    if (slot.texture_handle) {
      CloseHandle(slot.texture_handle);
    }
    if (slot.ready_handle) {
      CloseHandle(slot.ready_handle);
    }
  }
  static ComPtr<ID3D12Resource> Share(ID3D12Device* owner, DXGI_FORMAT dx, HANDLE* handle) {
    ComPtr<ID3D12Resource> image;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = WIDTH, .Height = HEIGHT, .DepthOrArraySize = 1, .MipLevels = 1, .Format = dx, .SampleDesc = {1, 0}};
    Check(SUCCEEDED(owner->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&image))), "shared texture");
    Check(SUCCEEDED(owner->CreateSharedHandle(image.Get(), nullptr, GENERIC_ALL, nullptr, handle)), "NT texture handle");
    return image;
  }
  struct Plane {
    HANDLE texture_handle;
    DXGI_FORMAT format;
    uint64_t generation;
  };
  Plane Depth12(const CaptureSlot& color, UINT mode, bool alternate = false) {
    Check(color.index == slot.index && color.value == slot.value && color.texture == texture.Get(), "wrong depth slot");
    Check(mode == 1 || (mode == 2 && depth_format == DXGI_FORMAT_R32_FLOAT), "R16 depth unavailable");
    if (alternate) {
      ComPtr<ID3D12Device> owner;
      Check(SUCCEEDED(texture->GetDevice(IID_PPV_ARGS(&owner))), "alternate depth device");
      if (!other_depth) other_depth = Share(owner.Get(), depth_format, &other_depth_handle);
      return {other_depth_handle, depth_format, slot.generation};
    }
    if (!depth) {
      ComPtr<ID3D12Device> owner;
      Check(SUCCEEDED(texture->GetDevice(IID_PPV_ARGS(&owner))), "depth device");
      depth = Share(owner.Get(), depth_format, &depth_handle);
    }
    return {depth_handle, depth_format, slot.generation};
  }
  Plane Motion12(const CaptureSlot& color, DXGI_FORMAT dx, bool alternate = false) {
    Check(color.index == slot.index && color.value == slot.value && color.texture == texture.Get(), "wrong motion slot");
    Check(dx == DXGI_FORMAT_R16G16_FLOAT, "unexpected motion format");
    if (alternate) {
      ComPtr<ID3D12Device> owner;
      Check(SUCCEEDED(texture->GetDevice(IID_PPV_ARGS(&owner))), "alternate motion device");
      if (!other_motion) other_motion = Share(owner.Get(), dx, &other_motion_handle);
      return {other_motion_handle, dx, slot.generation};
    }
    if (!motion) {
      ComPtr<ID3D12Device> owner;
      Check(SUCCEEDED(texture->GetDevice(IID_PPV_ARGS(&owner))), "motion device");
      motion = Share(owner.Get(), dx, &motion_handle);
    }
    return {motion_handle, dx, slot.generation};
  }
  bool Acquire12(ID3D12Device* owner, uint32_t width, uint32_t height, DXGI_FORMAT dx, CaptureSlot* result) {
    if (busy) return false;
    const auto adapter = owner->GetAdapterLuid();
    Check(!std::memcmp(&luid, &adapter, sizeof(luid)), "wrong adapter");
    Check(width == WIDTH && height == HEIGHT && dx == expected, "wrong layout");
    if (!texture) {
      texture = Share(owner, dx, &slot.texture_handle);
      Check(SUCCEEDED(owner->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready))), "shared fence");
      Check(SUCCEEDED(owner->CreateSharedHandle(ready.Get(), nullptr, GENERIC_ALL, nullptr, &slot.ready_handle)),
          "NT fence handle");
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
    published_depth = 0;
    published_motion = 0;
    facts = {};
    phase_uv = {};
    ++published;
    return true;
  }

  bool Publish12(const CaptureSlot& completed, uint64_t generation, bool reversed) {
    if (!Publish12(completed)) return false;
    published_depth = generation;
    published_reversed = reversed;
    return true;
  }

  bool Publish12(const CaptureSlot& completed, uint64_t generation, bool reversed, DXGI_FORMAT dx,
                 uint32_t width, uint32_t height, uint64_t key) {
    Check(dx == DXGI_FORMAT_R16G16_FLOAT && width == WIDTH && height == HEIGHT, "motion description");
    if (!Publish12(completed, generation, reversed)) return false;
    published_motion = key;
    return true;
  }

  bool Publish12(const CaptureSlot& completed, uint64_t generation, bool reversed, DXGI_FORMAT dx,
                 uint32_t width, uint32_t height, uint64_t key, const SceneProjection&, std::array<float, 2> phase,
                 SceneSupplement extra) {
    const bool ok = key ? Publish12(completed, generation, reversed, dx, width, height, key)
                        : Publish12(completed, generation, reversed);
    phase_uv = phase;
    facts = extra;
    return ok;
  }

  static void Readback(ID3D12Resource* image, const auto& verify) {
    ComPtr<ID3D12Device> owner;
    Check(SUCCEEDED(image->GetDevice(IID_PPV_ARGS(&owner))), "texture owner");
    const auto desc = image->GetDesc();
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
    const D3D12_TEXTURE_COPY_LOCATION src{.pResource = image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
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
    for (uint32_t y = 0; y < HEIGHT; ++y) {
      verify(static_cast<const uint8_t*>(data) + y * layout.Footprint.RowPitch, y);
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
            .size = data.size(), .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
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
        vk::Device storage(&gpu);
        resource snapshot{};
        uint32_t depth_frames = 0;
        if (test.api == format::r8g8b8a8_unorm) {
          ms_depth::Exercise(gpu, upload, host, memory, semaphore);
          // Reuse the two synchronization runs to exercise both export precisions.
          sink.depth_format = semaphore ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R32_FLOAT;
          constexpr auto usage = resource_usage::copy_source | resource_usage::copy_dest | resource_usage::unordered_access;
          Check(storage.create_resource({WIDTH * HEIGHT * 4, memory_heap::gpu_only, usage}, nullptr,
              resource_usage::copy_dest, &snapshot), "depth snapshot");
        }
        for (uint32_t frame = 0; frame < 7; ++frame) {
          const auto expected_frames = (frame > 2 ? frame - 1 : frame);
          sink.sequence = 100 + 3 * frame;  // Distinguish an actual source receipt from arithmetic sequence - 1.
          // Reacquire the same imports after the failed WSI present before
          // exercising replacement. A new generation would mask stale data.
          if (frame == (snapshot.handle ? 4u : 3u)) {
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
          DepthPattern pattern;
          const bool half = sink.depth_format == DXGI_FORMAT_R16_FLOAT;
          if (snapshot.handle && frame != 5) pattern.Record(gpu, cmd, snapshot, frame, half);
          // With no shader the R32 reversed, matching-size case must take the direct path.
          std::span<const uint8_t> shader = __vk_bridge_depth;
          if (!half && frame == 4) shader = {};
          // Motion is an opaque RG16F candidate. Reuse the same four-byte
          // transfer source to verify publication and cancellation byte for byte.
          VulkanMotionCandidate candidate;
          if (snapshot.handle && (frame == 1 || frame == 2)) {
            candidate = {.buffer = upload, .format = VK_FORMAT_R16G16_SFLOAT, .extent = {WIDTH, HEIGHT},
                .row_bytes = WIDTH * 4, .generation = 200u + frame, .hold = std::make_shared<unsigned>(frame)};
          }
          const std::weak_ptr<void> motion_lease = candidate.hold;
          DepthPattern alternate;
          VulkanMotionCandidate side;
          if (candidate.buffer) {
            pattern.input.key = 91;
            pattern.input.reversed_known = true;
            alternate = pattern;
            alternate.input.key = alternate.input.generation = 92;
            alternate.input.reversed = !pattern.input.reversed;
            for (auto& sample : alternate.samples) sample = 1.f - sample;
            side = candidate;
            side.generation = 93;
            side.extent.width = WIDTH - 1;
          }
          const VulkanRaster raster{
              .uv = frame == 5 ? std::array{.001f, -.002f} : std::array<float, 2>{},
              .known = frame == 1 || frame == 5, .mixed = frame == 4};
          Check(source.Present(&queue, &window, &sink, pattern.input, shader, candidate, alternate.input, side, raster),
                "record transfer");
          side.hold.reset();
          candidate.hold.reset();
          if (candidate.buffer) Check(!motion_lease.expired(), "pending transfer owns the observed motion lease");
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
            Check(motion_lease.expired(), "discarded copy retires its motion lease with the color slot");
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
          const auto stride = data.size() / HEIGHT;
          Sink::Readback(sink.texture.Get(), [&](const uint8_t* row, uint32_t y) {
            Check(!std::memcmp(row, data.data() + y * stride, stride), "pixel mismatch");
          });
          Check(sink.published_depth == pattern.input.generation, "missing or stale depth receipt");
          Check(sink.facts.jitter_known == raster.known && sink.phase_uv == raster.uv
                    && sink.facts.jitter_mixed == raster.mixed && !sink.facts.jitter_declared && !sink.facts.reset,
                "submitted phase, including zero, mixed and without any depth lease");
          if (frame && (pattern.input.buffer || raster.known || raster.mixed)) {
            Check(sink.facts.reference == sink.sequence - 3, "source reference survives a skipped WSI delivery");
          }
          Check(sink.published_motion == candidate.generation, "missing motion or stale candidate after cancellation");
          if (candidate.buffer) {
            Check(sink.facts.depth_key == 91 && sink.facts.reversed_known && sink.facts.jitter_known
                      && !sink.facts.jitter_declared && !sink.facts.jitter_mixed && sink.facts.other_depth_key == 92
                      && sink.facts.other_motion_key == 93 && sink.facts.other_reference == sink.facts.reference
                      && sink.facts.other_width == WIDTH - 1
                      && sink.facts.other_depth_width == WIDTH && sink.facts.other_depth_height == HEIGHT
                      && sink.facts.other_reversed_known && sink.facts.other_reversed == alternate.input.reversed,
                  "alternate fields, directions and zero phase at the color receipt");
            Sink::Readback(sink.other_depth.Get(), [&](const uint8_t* row, uint32_t y) {
              alternate.Verify(row, y, half);
            });
            Sink::Readback(sink.other_motion.Get(), [&](const uint8_t* row, uint32_t y) {
              Check(!std::memcmp(row, data.data() + y * stride, (WIDTH - 1) * 4), "alternate motion grid");
            });
            Sink::Readback(sink.motion.Get(), [&](const uint8_t* row, uint32_t y) {
              Check(!std::memcmp(row, data.data() + y * stride, stride), "raw motion pixels at the color receipt");
            });
          }
          if (pattern.input.buffer) {
            Check(sink.depth && sink.published_reversed == pattern.input.reversed, "wrong depth direction");
            Sink::Readback(sink.depth.Get(), [&](const uint8_t* row, uint32_t y) {
              pattern.Verify(row, y, half);
            });
            ++depth_frames;
          }
        }
        source.Reset();
        if (snapshot.handle) {
          storage.destroy_resource(snapshot);
          Check(depth_frames == 4, "depth frame coverage");
          std::printf("NATIVE_GPU VulkanMotion sync=%s bytes=ok abandoned=retired same_slot=clean\n",
                      semaphore ? "external" : "local");
          std::printf("NATIVE_GPU VulkanDepth sync=%s target=%s D16=%s D24=%s D32=forward+%s "
                      "size=%ux%u verified_pixels=%u\n",
              semaphore ? "external" : "local", semaphore ? "R16" : "R32",
              semaphore ? "reversed" : "forward", semaphore ? "forward" : "reversed",
              semaphore ? "reversed" : "direct-reversed", WIDTH, HEIGHT, depth_frames * WIDTH * HEIGHT);
        }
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
