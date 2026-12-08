/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>
#include "vulkan_test_device.hpp"
#include <embed/vk_look_chain_exit.h>
#include <embed/vk_look_compose.h>
#include <look_stage.hpp>
#include <temporal/vk_interop.hpp>

namespace {
namespace vk_test = nr::test::vk;
namespace look = renodx::addons::dlss5::look;
using vk_test::Require;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;
constexpr uint32_t WIDTH = 35;
constexpr uint32_t HEIGHT = 18;
constexpr uint32_t MV_W = 41;
constexpr uint32_t MV_H = 22;
constexpr uint32_t MV_X = 3;
constexpr uint32_t MV_Y = 2;
constexpr uint32_t TAG_W = (WIDTH + 15u) / 16u;
constexpr uint32_t TAG_H = (HEIGHT + 15u) / 16u;
constexpr uint32_t CENTER_X = 16;
constexpr uint32_t CENTER_Y = 7;
constexpr size_t CENTER = CENTER_Y * WIDTH + CENTER_X;
constexpr size_t PIXEL_COUNT = WIDTH * HEIGHT;
constexpr float OLD_EDIT = .039f;
constexpr float NEW_EDIT = .054f;
constexpr float REPLACEMENT_EDIT = .088f;
constexpr float HISTORY_WEIGHT = .7f;
using Float4 = std::array<float, 4>;
using Half4 = std::array<uint16_t, 4>;
using Word4 = std::array<uint32_t, 4>;
using Half2 = std::array<uint16_t, 2>;

void Check(bool value, const char* what) {
  if (!value) throw std::runtime_error(what);
}

void Equal(float seen, float expected, float tolerance, const char* what) {
  std::cout << what << ": seen=" << seen << " expected=" << expected << '\n';
  Check(std::isfinite(seen) && std::abs(seen - expected) <= tolerance, what);
}

float Decode(float x) {
  return x <= .04045f ? x / 12.92f : std::pow((x + .055f) / 1.055f, 2.4f);
}

float Encode(float x) {
  return x < .0031308f ? 12.92f * x : 1.055f * std::pow(x, 1.f / 2.4f) - .055f;
}

struct Image {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkExtent3D extent{};
  VkDeviceSize allocated = 0;
};

struct Sample {
  const Image* proxy;
  const Image* neural;
  const Image* motion;
  const Image* confidence;
  const Image* mask;
  const Image* reference = nullptr;
};

struct Half {
  Image payload;
  Image tags;
};

struct Fixture {
  vk_test::VulkanContext context{true};
  std::vector<Image> images;
  VkBuffer stage_buffer = VK_NULL_HANDLE;
  VkDeviceMemory stage_memory = VK_NULL_HANDLE;
  std::byte* mapped = nullptr;
  VkDeviceSize next_upload = 0;
  VkFence fence = VK_NULL_HANDLE;
  VkDescriptorSetLayout descriptors = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkPipeline chain_exit = VK_NULL_HANDLE;
  uint32_t submissions = 0;
  static constexpr VkDeviceSize STAGE_CAPACITY = 512 * 1024;
  static constexpr VkDeviceSize READBACK_OFFSET = STAGE_CAPACITY / 2;

#define VK(name) context.DeviceProc<PFN_##name>(#name)
  void Initialize() {
    VkPhysicalDeviceProperties props{};
    context.InstanceProc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(context.physical, &props);
    std::cout << "adapter=" << props.deviceName << " driverVersion=" << props.driverVersion
              << " apiVersion=" << props.apiVersion << " queueFamily=" << context.queue_family << '\n';
    Check(sizeof(look::Constants) == 140u && props.limits.maxPushConstantsSize >= sizeof(look::Constants),
          "production 140-byte push-constant interface unavailable");
    VkFormatProperties format_props{};
    context.InstanceProc<PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties")(
        context.physical, VK_FORMAT_R32_UINT, &format_props);
    Check((format_props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT) != 0,
          "R32_UINT image atomic unavailable");

    const VkBufferCreateInfo buffer_info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = STAGE_CAPACITY, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    Require(VK(vkCreateBuffer)(context.device, &buffer_info, nullptr, &stage_buffer), "vkCreateBuffer");
    VkMemoryRequirements req{};
    VK(vkGetBufferMemoryRequirements)(context.device, stage_buffer, &req);
    const VkMemoryAllocateInfo alloc{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
        .memoryTypeIndex = context.MemoryType(req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    Require(VK(vkAllocateMemory)(context.device, &alloc, nullptr, &stage_memory), "vkAllocateMemory(staging)");
    Require(VK(vkBindBufferMemory)(context.device, stage_buffer, stage_memory, 0), "vkBindBufferMemory");
    void* staging = nullptr;
    Require(VK(vkMapMemory)(context.device, stage_memory, 0, alloc.allocationSize, 0, &staging), "vkMapMemory");
    mapped = static_cast<std::byte*>(staging);
    const VkFenceCreateInfo fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    Require(VK(vkCreateFence)(context.device, &fence_info, nullptr, &fence), "vkCreateFence");

    // Same set-0 slot types as Vulkan Look; NumDescriptors=1 for each native binding.
    std::array<VkDescriptorSetLayoutBinding, 20> bindings{};
    for (uint32_t i = 0; i < bindings.size(); ++i) {
      const bool sampled = i < 5 || i == 16 || i == 17;
      bindings[i] = {.binding = i, .descriptorType = (sampled ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
          : i == 12 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    }
    const VkDescriptorSetLayoutCreateInfo ds{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = static_cast<uint32_t>(bindings.size()), .pBindings = bindings.data()};
    Require(VK(vkCreateDescriptorSetLayout)(context.device, &ds, nullptr, &descriptors), "vkCreateDescriptorSetLayout");
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(look::Constants)};
    const VkPipelineLayoutCreateInfo pl{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &descriptors, .pushConstantRangeCount = 1, .pPushConstantRanges = &range};
    Require(VK(vkCreatePipelineLayout)(context.device, &pl, nullptr, &layout), "vkCreatePipelineLayout");
    const auto create = [&](std::span<const uint8_t> code, VkPipeline* result) {
      Check(code.size() >= 20 && code.size() % sizeof(uint32_t) == 0, "missing or malformed production Look SPIR-V");
      std::vector<uint32_t> words(code.size() / sizeof(uint32_t));
      std::memcpy(words.data(), code.data(), code.size());
      Check(words[0] == 0x07230203u, "production Look SPIR-V magic");
      const VkShaderModuleCreateInfo shader{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
          .codeSize = code.size(), .pCode = words.data()};
      VkShaderModule module = VK_NULL_HANDLE;
      Require(VK(vkCreateShaderModule)(context.device, &shader, nullptr, &module), "vkCreateShaderModule");
      const VkComputePipelineCreateInfo cp{.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
          .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
              .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main"}, .layout = layout};
      const VkResult created = VK(vkCreateComputePipelines)(context.device, VK_NULL_HANDLE, 1, &cp, nullptr, result);
      VK(vkDestroyShaderModule)(context.device, module, nullptr);
      Require(created, "vkCreateComputePipelines");
    };
    create(__vk_look_compose, &pipeline);
    create(__vk_look_chain_exit, &chain_exit);
  }

  ~Fixture() {
    VK(vkDeviceWaitIdle)(context.device);
    if (pipeline) VK(vkDestroyPipeline)(context.device, pipeline, nullptr);
    if (chain_exit) VK(vkDestroyPipeline)(context.device, chain_exit, nullptr);
    if (layout) VK(vkDestroyPipelineLayout)(context.device, layout, nullptr);
    if (descriptors) VK(vkDestroyDescriptorSetLayout)(context.device, descriptors, nullptr);
    if (fence) VK(vkDestroyFence)(context.device, fence, nullptr);
    for (const Image& image : images) {
      if (image.view) VK(vkDestroyImageView)(context.device, image.view, nullptr);
      if (image.image) VK(vkDestroyImage)(context.device, image.image, nullptr);
      if (image.memory) VK(vkFreeMemory)(context.device, image.memory, nullptr);
    }
    if (mapped) VK(vkUnmapMemory)(context.device, stage_memory);
    if (stage_buffer) VK(vkDestroyBuffer)(context.device, stage_buffer, nullptr);
    if (stage_memory) VK(vkFreeMemory)(context.device, stage_memory, nullptr);
  }

  Image CreateImage(VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage) {
    Image& result = images.emplace_back();
    result.extent = {width, height, 1};
    const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = format, .extent = result.extent, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    Require(VK(vkCreateImage)(context.device, &info, nullptr, &result.image), "vkCreateImage");
    VkMemoryRequirements req{};
    VK(vkGetImageMemoryRequirements)(context.device, result.image, &req);
    result.allocated = req.size;
    const VkMemoryAllocateInfo alloc{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
        .memoryTypeIndex = context.MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    Require(VK(vkAllocateMemory)(context.device, &alloc, nullptr, &result.memory), "vkAllocateMemory(image)");
    Require(VK(vkBindImageMemory)(context.device, result.image, result.memory, 0), "vkBindImageMemory");
    const VkImageViewCreateInfo view_info{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = result.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    Require(VK(vkCreateImageView)(context.device, &view_info, nullptr, &result.view), "vkCreateImageView");
    return result;
  }

  void Barrier(VkCommandBuffer cmd, const Image& image, VkImageLayout from, VkImageLayout to,
      VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src, VkPipelineStageFlags dst) {
    const VkImageMemoryBarrier barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src_access, .dstAccessMask = dst_access, .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image.image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VK(vkCmdPipelineBarrier)(cmd, src, dst, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  }

  void InitialTransfer(VkCommandBuffer cmd, const Image& image) {
    Barrier(cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  }

  void FinishTransfer(VkCommandBuffer cmd, const Image& image, bool sampled) {
    Barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        (sampled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL), VK_ACCESS_TRANSFER_WRITE_BIT,
        (sampled ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT),
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  }

  template<typename T> void Upload(VkCommandBuffer cmd, const Image& image, const std::vector<T>& data, bool sample = true) {
    InitialTransfer(cmd, image);
    const auto bytes = data.size() * sizeof(T);
    Check(next_upload + bytes <= READBACK_OFFSET, "staging upload overflow");
    std::memcpy(mapped + next_upload, data.data(), bytes);
    const VkBufferImageCopy copy{.bufferOffset = next_upload,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = image.extent};
    VK(vkCmdCopyBufferToImage)(cmd, stage_buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    next_upload = (next_upload + bytes + 15u) & ~VkDeviceSize{15};
    FinishTransfer(cmd, image, sample);
  }

  void ClearHistory(VkCommandBuffer cmd, const Image& image) {
    InitialTransfer(cmd, image);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VK(vkCmdClearColorImage)(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
    FinishTransfer(cmd, image, false);
  }

  VkCommandBuffer NewRecording() {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    const VkCommandBufferAllocateInfo alloc{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = context.command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    Require(VK(vkAllocateCommandBuffers)(context.device, &alloc, &cmd), "vkAllocateCommandBuffers");
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    Require(VK(vkBeginCommandBuffer)(cmd, &begin), "vkBeginCommandBuffer");
    return cmd;
  }

  void Submit(VkCommandBuffer cmd, bool end = true) {
    if (end) Require(VK(vkEndCommandBuffer)(cmd), "vkEndCommandBuffer");
    const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    Require(VK(vkResetFences)(context.device, 1, &fence), "vkResetFences");
    Require(VK(vkQueueSubmit)(context.queue, 1, &submit, fence), "vkQueueSubmit");
    Require(VK(vkWaitForFences)(context.device, 1, &fence, VK_TRUE, 10'000'000'000ULL), "vkWaitForFences");
    ++submissions;
  }

  template<typename T> std::vector<T> Read(const Image& image) {
    const auto size = static_cast<size_t>(image.extent.width) * image.extent.height;
    Check(READBACK_OFFSET + size * sizeof(T) <= STAGE_CAPACITY, "staging readback overflow");
    const auto cmd = NewRecording();
    Barrier(cmd, image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkBufferImageCopy copy{.bufferOffset = READBACK_OFFSET,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = image.extent};
    VK(vkCmdCopyImageToBuffer)(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stage_buffer, 1, &copy);
    Barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    const VkBufferMemoryBarrier host{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = stage_buffer, .offset = READBACK_OFFSET, .size = size * sizeof(T)};
    VK(vkCmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
        0, nullptr, 1, &host, 0, nullptr);
    Submit(cmd);
    std::vector<T> result(size);
    std::memcpy(result.data(), mapped + READBACK_OFFSET, size * sizeof(T));
    return result;
  }

  void RecordCompose(VkCommandBuffer cmd, const Sample& input, const Image& color,
      const Image& band, const Image& band_ranges, const Half& write, const Half& read, const look::Constants& constants,
      bool endpoint = false) {
    struct Binding { uint32_t binding; const Image* image; bool sampled; };
    const std::array bindings{
        Binding{0, input.reference == nullptr ? input.proxy : input.reference, true}, Binding{1, input.proxy, true},
        Binding{2, input.neural, true}, Binding{3, input.proxy, true},
        Binding{4, input.motion, true}, Binding{5, &color, false}, Binding{6, &band, false},
        Binding{7, &band, false}, Binding{8, &band_ranges, false}, Binding{9, &band_ranges, false},
        Binding{14, &write.payload, false}, Binding{15, &read.payload, false},
        Binding{16, input.confidence, true}, Binding{17, input.mask, true},
        Binding{18, &write.tags, false}, Binding{19, &read.tags, false},
    };
    std::array<VkDescriptorImageInfo, bindings.size()> images_to_bind{};
    std::array<VkWriteDescriptorSet, bindings.size()> writes{};
    for (size_t i = 0; i < bindings.size(); ++i) {
      images_to_bind[i] = {.imageView = bindings[i].image->view,
          .imageLayout = (bindings[i].sampled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL)};
      writes[i] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = bindings[i].binding,
          .descriptorCount = 1, .descriptorType = (bindings[i].sampled ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
              : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), .pImageInfo = &images_to_bind[i]};
    }
    const VkMemoryBarrier global{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    VK(vkCmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &global, 0, nullptr, 0, nullptr);
    VK(vkCmdBindPipeline)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, endpoint ? chain_exit : pipeline);
    VK(vkCmdPushDescriptorSetKHR)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0,
        static_cast<uint32_t>(writes.size()), writes.data());
    VK(vkCmdPushConstants)(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
    VK(vkCmdDispatch)(cmd, TAG_W, TAG_H, 1);
    VK(vkCmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &global, 0, nullptr, 0, nullptr);
  }
#undef VK
};

namespace interop = renodx::addons::dlss5::temporal_backend::vulkan;
using Microsoft::WRL::ComPtr;

void Hr(HRESULT result, const char* name) {
  if (FAILED(result)) {
    std::cerr << name << ": HRESULT=0x" << std::hex << static_cast<uint32_t>(result) << std::dec << '\n';
    throw std::runtime_error(name);
  }
}

// Follow temporal/vk_estimator.hpp's real RG16F texture-to-shared-buffer and
// Vulkan import direction. A closed D3D12 gate creates a negative control for
// actual completion rather than treating the record or bind as a receipt.
void ReturnInteropMotion(Fixture& fixture, const Image& destination, const std::vector<Half2>& motion) {
  auto& context = fixture.context;
  const auto loader = GetModuleHandleW(L"vulkan-1.dll");
  const interop::Device native{
      .instance = context.instance, .physical = context.physical, .device = context.device,
      .instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr")),
      .device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr"),
      .game_queue = context.queue, .queue_family = context.queue_family};
  Check(native.instance_proc != nullptr && native.device_proc != nullptr, "interop native entry points");
  interop::InteropDevice interop_device(native);  // selects exact Vulkan adapter LUID
  const auto dx = interop_device.dx12.Get();

  const D3D12_HEAP_PROPERTIES local_heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC texture_desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = MV_W, .Height = MV_H, .DepthOrArraySize = 1, .MipLevels = 1,
      .Format = DXGI_FORMAT_R16G16_FLOAT, .SampleDesc = {1, 0}};
  ComPtr<ID3D12Resource> texture;
  Hr(dx->CreateCommittedResource(&local_heap, D3D12_HEAP_FLAG_NONE, &texture_desc, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(&texture)), "DX12 RG16F motion texture");
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint64_t bytes = 0;
  dx->GetCopyableFootprints(&texture_desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
  Check(footprint.Footprint.RowPitch >= MV_W * sizeof(Half2) && bytes != UINT64_MAX, "real copy footprint");

  const D3D12_HEAP_PROPERTIES upload_heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
  const D3D12_RESOURCE_DESC upload_desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = bytes, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  ComPtr<ID3D12Resource> upload;
  Hr(dx->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &upload_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr, IID_PPV_ARGS(&upload)), "DX12 staging for test motion");
  void* mapping = nullptr;
  const D3D12_RANGE no_read{0, 0};
  Hr(upload->Map(0, &no_read, &mapping), "DX12 producer input map");
  for (uint32_t y = 0; y < MV_H; ++y) {
    std::memcpy(static_cast<std::byte*>(mapping) + footprint.Offset + y * footprint.Footprint.RowPitch,
        motion.data() + y * MV_W, MV_W * sizeof(Half2));
  }
  upload->Unmap(0, nullptr);

  interop::SharedBuffer shared(&interop_device, bytes);
  interop::SharedFence ready(&interop_device);  // same import type as Estimator guides-ready
  ComPtr<ID3D12Fence> producer_gate;
  Hr(dx->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer_gate)), "DX12 test gate");
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  Hr(dx->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "DX12 DIRECT queue");
  Hr(dx->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "DX12 DIRECT allocator");
  Hr(dx->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
      "DX12 DIRECT list");
  const D3D12_TEXTURE_COPY_LOCATION dx_texture{.pResource = texture.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  const D3D12_TEXTURE_COPY_LOCATION dx_upload{.pResource = upload.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
  const D3D12_TEXTURE_COPY_LOCATION dx_shared{.pResource = shared.dx12.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
  list->CopyTextureRegion(&dx_texture, 0, 0, 0, &dx_upload, nullptr);
  const D3D12_RESOURCE_BARRIER readable{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {.pResource = texture.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
          .StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
  list->ResourceBarrier(1, &readable);
  shared.Transition(list.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyTextureRegion(&dx_shared, 0, 0, 0, &dx_texture, nullptr);
  shared.Transition(list.Get(), D3D12_RESOURCE_STATE_COMMON);
  Hr(list->Close(), "DX12 producer record");

#define VK(name) context.DeviceProc<PFN_##name>(#name)
  const auto vk = fixture.NewRecording();
  fixture.InitialTransfer(vk, destination);
  VkBufferMemoryBarrier external{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
      .dstQueueFamilyIndex = context.queue_family, .buffer = shared.buffer, .size = shared.bytes};
  VK(vkCmdPipelineBarrier)(vk, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      0, 0, nullptr, 1, &external, 0, nullptr);
  const VkBufferImageCopy vk_copy{.bufferOffset = 0,
      .bufferRowLength = footprint.Footprint.RowPitch / static_cast<uint32_t>(sizeof(Half2)),
      .bufferImageHeight = MV_H, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {MV_W, MV_H, 1}};
  VK(vkCmdCopyBufferToImage)(vk, shared.buffer, destination.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &vk_copy);
  external.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  external.dstAccessMask = 0;
  external.srcQueueFamilyIndex = context.queue_family;
  external.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
  VK(vkCmdPipelineBarrier)(vk, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      0, 0, nullptr, 1, &external, 0, nullptr);
  fixture.FinishTransfer(vk, destination, true);
  Require(VK(vkEndCommandBuffer)(vk), "Vulkan cross-API return record");
  Require(VK(vkResetFences)(context.device, 1, &fixture.fence), "Vulkan cross-API return fence reset");

  constexpr uint64_t proof = 1;
  const VkD3D12FenceSubmitInfoKHR fence_values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
      .waitSemaphoreValuesCount = 1, .pWaitSemaphoreValues = &proof};
  constexpr VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &fence_values,
      .waitSemaphoreCount = 1, .pWaitSemaphores = &ready.semaphore, .pWaitDstStageMask = &wait_stage,
      .commandBufferCount = 1, .pCommandBuffers = &vk};

  Hr(queue->Wait(producer_gate.Get(), proof), "arm DX12 producer gate");
  ID3D12CommandList* d3d_lists[]{list.Get()};
  queue->ExecuteCommandLists(1, d3d_lists);
  const HRESULT signaled = queue->Signal(ready.dx12.Get(), proof);
  VkResult posted = VK_ERROR_INITIALIZATION_FAILED;
  VkResult before_gate = VK_SUCCESS;
  if (SUCCEEDED(signaled)) {
    posted = VK(vkQueueSubmit)(context.queue, 1, &submit, fixture.fence);
    if (posted == VK_SUCCESS) before_gate = VK(vkGetFenceStatus)(context.device, fixture.fence);
  }
  const uint64_t producer_before_gate = ready.dx12->GetCompletedValue();
  const HRESULT released = producer_gate->Signal(proof);
  Hr(released, "open DX12 producer gate");
  Hr(signaled, "queued DX12 proof");
  Require(posted, "Vulkan accepted dependency on imported D3D12 fence");
  Require(VK(vkWaitForFences)(context.device, 1, &fixture.fence, VK_TRUE, 10'000'000'000ULL),
      "Vulkan completed external shared-buffer return");
  ++fixture.submissions;
#undef VK
  Check(before_gate == VK_NOT_READY && producer_before_gate == 0u && ready.dx12->GetCompletedValue() == proof,
      "recording/submit cannot masquerade as completed D3D12→Vulkan motion return");
  std::cout << "REAL interop D3D12 same-LUID RG16F texture → imported D3D12 shared buffer, rowPitch="
            << footprint.Footprint.RowPitch << " → Vulkan RG16F; VkFence not-ready with closed gate, both complete on release\n";
}

look::Constants FrameConstants(uint32_t write, uint32_t read, bool motion_and_history, bool use_matching_jitter,
                              bool confidence = false, bool hdr = false) {
  const auto constants = look::MakeConstants(look::Settings{}, {.nr_width = WIDTH, .nr_height = HEIGHT,
      .full_width = hdr ? WIDTH * 2 : WIDTH, .full_height = hdr ? HEIGHT * 2 : HEIGHT,
      .reference_linear = hdr, .transport = hdr, .estimated_confidence = confidence});
  const look::AccumulationDispatch accumulation{
      .mode = (motion_and_history ? look::AccumulationMode::OPTICAL_FLOW : look::AccumulationMode::OFF),
      .read_version = read, .write_version = write, .weight = HISTORY_WEIGHT, .reference_white = 1.f,
      .motion_scale = {1.f, 1.f}, .motion_base = {MV_X, MV_Y}, .motion_grid = {WIDTH, HEIGHT},
      .motion_sample_bias = {use_matching_jitter ? .6f : 0.f, 0.f}};
  return look::MakeComposeConstants(constants, accumulation);
}
}  // namespace
int main() {
  try {
    Fixture fixture;
    fixture.Initialize();
    constexpr auto SAMPLED = VK_IMAGE_USAGE_SAMPLED_BIT;
    constexpr auto STORAGE = VK_IMAGE_USAGE_STORAGE_BIT;
    const auto sampled_color = [&] {
      return fixture.CreateImage(VK_FORMAT_R32G32B32A32_SFLOAT, WIDTH, HEIGHT, SAMPLED);
    };
    const auto create_half = [&] {
      return Half{.payload = fixture.CreateImage(VK_FORMAT_R32G32B32A32_UINT, WIDTH, HEIGHT, STORAGE),
                  .tags = fixture.CreateImage(VK_FORMAT_R32_UINT, TAG_W, TAG_H, STORAGE)};
    };

    const auto reference_a = sampled_color();
    const auto proxy_b = sampled_color();
    const auto proxy_neighbour_cut = sampled_color();
    const auto neural_a = sampled_color();
    const auto neural_b = sampled_color();
    const auto neural_c = sampled_color();
    const auto hdr_reference = fixture.CreateImage(VK_FORMAT_R32G32B32A32_SFLOAT, WIDTH * 2, HEIGHT * 2, SAMPLED);
    const auto returned_motion = fixture.CreateImage(VK_FORMAT_R16G16_SFLOAT, MV_W, MV_H, SAMPLED);
    const auto neutral_motion = fixture.CreateImage(VK_FORMAT_R16G16_SFLOAT, MV_W, MV_H, SAMPLED);
    const auto confidence = fixture.CreateImage(VK_FORMAT_R32_SFLOAT, WIDTH, HEIGHT, SAMPLED);
    const auto reveal = fixture.CreateImage(VK_FORMAT_R32_SFLOAT, WIDTH, HEIGHT, SAMPLED);
    const auto mask = fixture.CreateImage(VK_FORMAT_R8G8B8A8_UNORM, WIDTH, HEIGHT, SAMPLED);
    const auto color = fixture.CreateImage(VK_FORMAT_R16G16B16A16_SFLOAT, WIDTH, HEIGHT, STORAGE);
    const auto band = fixture.CreateImage(VK_FORMAT_R32G32B32A32_SFLOAT, 1, 1, STORAGE);
    const auto band_ranges = fixture.CreateImage(VK_FORMAT_R32G32_SFLOAT, 1, 1, STORAGE);
    const Half half_a = create_half();
    const Half half_b = create_half();

    std::vector<Half2> moves(MV_W * MV_H, Half2{XMConvertFloatToHalf(70.f), XMConvertFloatToHalf(-70.f)});
    const auto dx = [](uint32_t texture_x) { return ((texture_x & 1u) == 0u ? -1 : 0); };
    std::vector<Float4> base(PIXEL_COUNT), proxy(PIXEL_COUNT), a(PIXEL_COUNT), b(PIXEL_COUNT), c(PIXEL_COUNT);
    std::vector<Float4> scene_hr(WIDTH * 2u * HEIGHT * 2u);
    for (uint32_t x = 0; x < WIDTH * 2u; ++x) {
      const float v = ((x & 1u) != 0u ? 1.5f : -.5f);
      for (uint32_t y = 0; y < HEIGHT * 2u; ++y) scene_hr[y * WIDTH * 2u + x] = {v, v, v, 1.f};
    }
    for (uint32_t y = 0; y < HEIGHT; ++y) {
      for (uint32_t x = 0; x < WIDTH; ++x) {
        const size_t i = y * WIDTH + x;
        const float q = .26f + .08f * static_cast<float>((x * 3u + y * 2u) % 7u);
        base[i] = {q, q, q, 1.f};
        const float n = Encode(Decode(q) + OLD_EDIT);
        a[i] = {n, n, n, 1.f};
        moves[(y + MV_Y) * MV_W + x + MV_X] = {XMConvertFloatToHalf(static_cast<float>(dx(x))), XMConvertFloatToHalf(0.f)};
      }
    }
    for (uint32_t y = 0; y < HEIGHT; ++y) {
      for (uint32_t x = 0; x < WIDTH; ++x) {
        const size_t i = y * WIDTH + x;
        const int32_t old_x = std::max(0, static_cast<int32_t>(x) + dx(x + 1u));
        proxy[i] = base[y * WIDTH + old_x];
        const float expected_b = Encode(Decode(proxy[i][0]) + NEW_EDIT);
        const float expected_c = Encode(Decode(proxy[i][0]) + REPLACEMENT_EDIT);
        b[i] = {expected_b, expected_b, expected_b, 1.f};
        c[i] = {expected_c, expected_c, expected_c, 1.f};
      }
    }
    auto cut = proxy;
    cut[CENTER - WIDTH - 1] = {.99f, .96f, .98f, 1.f};
    const std::vector<float> valid_confidence(PIXEL_COUNT, 1.f);
    auto reveal_confidence = valid_confidence;
    reveal_confidence[CENTER] = -.5f;
    std::vector<uint32_t> mask_values(PIXEL_COUNT, 0xffffffffu);
    mask_values[CENTER] &= ~0xffu;

    const auto init = fixture.NewRecording();
    fixture.Upload(init, reference_a, base);
    fixture.Upload(init, proxy_b, proxy);
    fixture.Upload(init, proxy_neighbour_cut, cut);
    fixture.Upload(init, neural_a, a);
    fixture.Upload(init, neural_b, b);
    fixture.Upload(init, neural_c, c);
    fixture.Upload(init, hdr_reference, scene_hr);
    fixture.Upload(init, neutral_motion, std::vector<Half2>(MV_W * MV_H));
    fixture.Upload(init, confidence, valid_confidence);
    fixture.Upload(init, reveal, reveal_confidence);
    fixture.Upload(init, mask, mask_values);
    for (const auto& image : {color, band, band_ranges, half_a.payload, half_a.tags, half_b.payload, half_b.tags}) {
      fixture.ClearHistory(init, image);
    }
    fixture.Submit(init);
    Check(fixture.Read<Word4>(half_a.payload) == std::vector<Word4>(PIXEL_COUNT)
          && fixture.Read<uint32_t>(half_a.tags) == std::vector<uint32_t>(TAG_W * TAG_H), "one-time physical initialization");

    const Sample frame_a{.proxy = &reference_a, .neural = &neural_a, .motion = &neutral_motion,
        .confidence = &confidence, .mask = &mask};
    const Sample frame_b{.proxy = &proxy_b, .neural = &neural_b, .motion = &returned_motion,
        .confidence = &confidence, .mask = &mask};
    auto observe = [&](const Sample& input, const Half& write, const Half& read, const look::Constants& constants) {
      auto cmd = fixture.NewRecording();
      fixture.RecordCompose(cmd, input, color, band, band_ranges, write, read, constants);
      fixture.Submit(cmd);
      return cmd;
    };
    const auto center_color = [&] { return XMConvertHalfToFloat(fixture.Read<Half4>(color)[CENTER][0]); };

    const VkCommandBuffer old_recording = observe(frame_a, half_a, half_b, FrameConstants(1, 0, true, true));
    const auto first_pixels = fixture.Read<Word4>(half_a.payload);
    const auto first_tags = fixture.Read<uint32_t>(half_a.tags);
    Check(first_tags == std::vector<uint32_t>(TAG_W * TAG_H, 1u), "positive: all six physical tiles are revision one");
    Check((first_pixels[CENTER][2] & 0xc0000000u) == 0xc0000000u, "seed records valid guide and edit flags");
    Equal(XMConvertHalfToFloat(static_cast<uint16_t>(first_pixels[CENTER][0])), OLD_EDIT, .00007f, "seed packed signed-amplitude lane");

    const float q = b[CENTER][0];
    const float smoothed = Encode(Decode(proxy[CENTER][0]) + HISTORY_WEIGHT * OLD_EDIT + (1.f - HISTORY_WEIGHT) * NEW_EDIT);

    auto no_motion = frame_b;
    no_motion.motion = &neutral_motion;
    observe(no_motion, half_b, half_a, FrameConstants(0, 0, false, false));
    const auto no_motion_pixels = fixture.Read<Half4>(color);
    Equal(XMConvertHalfToFloat(no_motion_pixels[CENTER][0]), q, .0006f, "no imported motion: current-only");
    Check(fixture.Read<uint32_t>(half_b.tags) == std::vector<uint32_t>(TAG_W * TAG_H),
          "absent motion must not advance a GPU stamp even when a neutral view is bound");
    ReturnInteropMotion(fixture, returned_motion, moves);
    observe(frame_b, half_b, half_a, FrameConstants(2, 1, true, true));
    const auto received = fixture.Read<Half4>(color);
    const float same = XMConvertHalfToFloat(received[CENTER][0]);
    const size_t moved_pixel = CENTER + 1u;
    Equal(XMConvertHalfToFloat(received[moved_pixel][0]),
        Encode(Decode(proxy[moved_pixel][0]) + HISTORY_WEIGHT * OLD_EDIT + (1.f - HISTORY_WEIGHT) * NEW_EDIT), .0007f,
        "nonzero imported vector actually follows the previous pixel");
    Equal(same, smoothed, .0007f, "native RG16F returned motion subrect + shader jitter");
    Equal(std::abs(same - q), std::abs(smoothed - q), .0007f, "positive differs from the unfiltered output");
    Check(fixture.Read<uint32_t>(half_b.tags) == std::vector<uint32_t>(TAG_W * TAG_H, 2u), "next half receives revision two");

    observe(frame_b, half_b, half_a, FrameConstants(3, 1, true, false));
    Equal(center_color(), q, .0006f, "wrong jitter protects current color");
    observe(frame_b, half_b, half_a, FrameConstants(4, 999, true, true));
    Check(fixture.Read<Half4>(color) == no_motion_pixels, "stale stamp and absent motion produce identical RGBA16F pixels");
    auto new_neighbour = frame_b;
    new_neighbour.proxy = &proxy_neighbour_cut;
    observe(new_neighbour, half_b, half_a, FrameConstants(5, 1, true, true));
    Equal(center_color(), q, .0006f, "newly revealed neighboring patch rejects history");

    auto formerly_visible = frame_b;
    formerly_visible.confidence = &reveal;
    observe(formerly_visible, half_b, half_a, FrameConstants(6, 1, true, true, true));
    const float linear = Decode(proxy[CENTER][0]);
    const float trimmed = Encode(linear * std::pow((linear + NEW_EDIT) / linear, .7f));
    Equal(center_color(), trimmed, .0007f, "negative imported visibility retains only current trim");

    // Use the same readiness flags as the positive. A zero view still cannot
    // point to the matching prior pixel at the nonzero-motion test coordinate.
    observe(no_motion, half_b, half_a, FrameConstants(7, 1, true, true));
    const auto false_ready = fixture.Read<Half4>(color);
    Check(false_ready[moved_pixel] == no_motion_pixels[moved_pixel] && received[moved_pixel] != false_ready[moved_pixel],
          "a falsely-ready neutral texture cannot reproduce imported displacement");

    auto hdr = frame_b;
    hdr.reference = &hdr_reference;
    observe(hdr, half_b, half_a, FrameConstants(8, 0, true, true, false, true));
    const auto hdr_color = fixture.Read<Half4>(color);
    const auto hdr_payload = fixture.Read<Word4>(half_b.payload);
    Equal(XMConvertHalfToFloat(hdr_color[CENTER][3]), std::log2(.75f), .0005f,
          "mixed-sign HDR transport G_low uses each tap clamped before averaging");
    const float guide = (static_cast<float>(hdr_payload[CENTER][2] & 1023u) * (2.f / 1023.f)) - 1.f;
    Equal(guide, 1.f / 3.f, .002f, "HDR matching guide separately retains signed mean in fixed reference-white scale");

    auto masked = FrameConstants(9, 1, true, true);
    masked.flags |= look::kFlagActualMask;
    observe(frame_b, half_b, half_a, masked);
    const auto mask_payload = fixture.Read<Word4>(half_b.payload);
    Check(mask_payload[CENTER][3] == mask_values[CENTER] && (mask_payload[CENTER][2] & 0xc0000000u) == 0x40000000u,
          "GPU history retains actual RGBA8 mask but clears edit where R bypasses");
    Equal(center_color(), q, .0006f, "hard mask bypass retains current color");

    auto newer = frame_b;
    newer.neural = &neural_c;
    observe(newer, half_a, half_b, FrameConstants(10, 0, true, true));
    const auto updated = fixture.Read<Word4>(half_a.payload);
    const auto updated_stamps = fixture.Read<uint32_t>(half_a.tags);
    Check(updated != first_pixels && updated_stamps == std::vector<uint32_t>(TAG_W * TAG_H, 10u), "true A->C physical update");
    fixture.Submit(old_recording, false);  // Same executable A, no begin/reset, with old revision one.
    const auto replay = fixture.Read<Word4>(half_a.payload);
    const auto replay_stamps = fixture.Read<uint32_t>(half_a.tags);
    Check(replay == updated && replay_stamps == updated_stamps, "native A->C->A replay corrupted newer stamped physical history");

    // The Vulkan endpoint's inputs are zero-origin exact-format crops; the
    // application's output view can be larger and have a nonzero SR subrect.
    constexpr uint32_t OUT_X = 3u, OUT_Y = 2u;
    constexpr uint32_t OUT_WIDTH = WIDTH + OUT_X + 1u, OUT_HEIGHT = HEIGHT + OUT_Y + 1u;
    const auto clean = fixture.CreateImage(VK_FORMAT_R8G8B8A8_UNORM, WIDTH, HEIGHT, SAMPLED);
    const auto raw = fixture.CreateImage(VK_FORMAT_R8G8B8A8_UNORM, WIDTH, HEIGHT, SAMPLED);
    const auto target = fixture.CreateImage(VK_FORMAT_R8G8B8A8_UNORM, OUT_WIDTH, OUT_HEIGHT, STORAGE);
    const Half chain_a = create_half(), chain_b = create_half();
    const std::vector<uint32_t> clean_words(PIXEL_COUNT, 0x879e7b60u);
    std::vector<uint32_t> raw_words(PIXEL_COUNT, 0xcd886e71u);
    raw_words[CENTER] = clean_words[CENTER];  // The two layer edits cancel exactly in the completed color.
    const auto prepare_end = fixture.NewRecording();
    fixture.Upload(prepare_end, clean, clean_words);
    fixture.Upload(prepare_end, raw, raw_words);
    for (const auto& image : {target, chain_a.payload, chain_a.tags, chain_b.payload, chain_b.tags}) {
      fixture.ClearHistory(prepare_end, image);
    }
    fixture.Submit(prepare_end);
    auto endpoint_constants = FrameConstants(1, 0, true, false);
    endpoint_constants.strength = endpoint_constants.brighten = 0.f;
    endpoint_constants.darken = std::bit_cast<float>(OUT_X);
    endpoint_constants.max_brighten = std::bit_cast<float>(OUT_Y);
    endpoint_constants.mid_radius = 0u;
    endpoint_constants.halo_bright = static_cast<float>(look::ChainOutputRange::UNORM);
    const Sample chain_frame{.proxy = &clean, .neural = &raw, .motion = &neutral_motion,
        .confidence = &confidence, .mask = &mask, .reference = &clean};
    const auto write_end = fixture.NewRecording();
    fixture.RecordCompose(write_end, chain_frame, target, band, band_ranges, chain_a, chain_b, endpoint_constants, true);
    fixture.Submit(write_end);
    const auto endpoint_words = fixture.Read<uint32_t>(target);
    for (uint32_t y = 0; y < OUT_HEIGHT; ++y) {
      for (uint32_t x = 0; x < OUT_WIDTH; ++x) {
        const bool in_rect = x >= OUT_X && x < OUT_X + WIDTH && y >= OUT_Y && y < OUT_Y + HEIGHT;
        Check(endpoint_words[y * OUT_WIDTH + x] == (in_rect ? raw_words[(y - OUT_Y) * WIDTH + x - OUT_X] : 0u),
            "Vulkan end-of-chain cold Ordinary keeps all quantized Raw RGBA and writes only the target subrect");
      }
    }
    const auto endpoint_payload = fixture.Read<Word4>(chain_a.payload);
    Check((endpoint_payload[CENTER][2] & 0xc0000000u) == 0x40000000u
          && (endpoint_payload[CENTER + 1][2] & 0xc0000000u) == 0xc0000000u
          && fixture.Read<uint32_t>(chain_a.tags) == std::vector<uint32_t>(TAG_W * TAG_H, 1u),
        "Vulkan chain exit uses the one physical history; an exact SDR cancellation clears only its edit");
    std::cout << "PASS vulkan chain exit exact RGBA8, output subrect, SDR cancellation evidence=NATIVE_GPU\n";

    std::cout << "PASS vulkan look accumulation evidence=NATIVE_GPU: " << fixture.submissions
              << " fence-proved Vulkan submissions; " << updated.size() * 4 + updated_stamps.size()
              << " uint32 words unchanged after genuine old command-buffer replay; " << PIXEL_COUNT
              << " RGBA16F pixels equal for stale/absent motion\n";
    std::cout << "history bytes (RGBA32_UINT payload + R32_UINT stamps, 35x18) logical="
              << 2u * (PIXEL_COUNT * sizeof(Word4) + TAG_W * TAG_H * sizeof(uint32_t))
              << " VkMemoryRequirements="
              << half_a.payload.allocated + half_a.tags.allocated + half_b.payload.allocated + half_b.tags.allocated
              << " (fixture allocations, not production residency)\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL native Look Compose: " << e.what() << '\n';
    return 1;
  }
}
