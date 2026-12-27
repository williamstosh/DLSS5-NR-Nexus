/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <d3d12sdklayers.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <vector>
#include "../scene_feed.hpp"
#include "../temporal/vk_estimator.hpp"
#include "vulkan_test_device.hpp"

namespace backend = renodx::addons::dlss5::temporal_backend;
namespace vk = backend::vulkan;
namespace scene = renodx::addons::dlss5::scene_feed;
namespace guides = renodx::addons::dlss5::temporal_guides;
using nr::test::vk::Require;

struct Image {
  nr::test::vk::VulkanContext& context;
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  Image(nr::test::vk::VulkanContext& owner, VkFormat format, VkExtent2D extent) : context(owner) {
    const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = format, .extent = {extent.width, extent.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    Require(context.DeviceProc<PFN_vkCreateImage>("vkCreateImage")(context.device, &info, nullptr, &image), "create image");
    VkMemoryRequirements requirements{};
    context.DeviceProc<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(context.device, image, &requirements);
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
        .memoryTypeIndex = context.MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    Require(context.DeviceProc<PFN_vkAllocateMemory>("vkAllocateMemory")(context.device, &allocation, nullptr, &memory), "allocate image");
    Require(context.DeviceProc<PFN_vkBindImageMemory>("vkBindImageMemory")(context.device, image, memory, 0), "bind image");
    const VkImageViewCreateInfo view_info{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    Require(context.DeviceProc<PFN_vkCreateImageView>("vkCreateImageView")(context.device, &view_info, nullptr, &view), "create image view");
  }
  ~Image() {
    context.DeviceProc<PFN_vkDestroyImageView>("vkDestroyImageView")(context.device, view, nullptr);
    context.DeviceProc<PFN_vkDestroyImage>("vkDestroyImage")(context.device, image, nullptr);
    context.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory")(context.device, memory, nullptr);
  }
};

struct Buffer {
  nr::test::vk::VulkanContext& context;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* mapped = nullptr;
  Buffer(nr::test::vk::VulkanContext& owner, VkDeviceSize size) : context(owner) {
    const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    Require(context.DeviceProc<PFN_vkCreateBuffer>("vkCreateBuffer")(context.device, &info, nullptr, &buffer), "create buffer");
    VkMemoryRequirements requirements{};
    context.DeviceProc<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(context.device, buffer, &requirements);
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
        .memoryTypeIndex = context.MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    Require(context.DeviceProc<PFN_vkAllocateMemory>("vkAllocateMemory")(context.device, &allocation, nullptr, &memory), "allocate buffer");
    Require(context.DeviceProc<PFN_vkBindBufferMemory>("vkBindBufferMemory")(context.device, buffer, memory, 0), "bind buffer");
    Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(context.device, memory, 0, size, 0, &mapped), "map buffer");
  }
  ~Buffer() {
    context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, memory);
    context.DeviceProc<PFN_vkDestroyBuffer>("vkDestroyBuffer")(context.device, buffer, nullptr);
    context.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory")(context.device, memory, nullptr);
  }
};

// Delay the DX12 reader until after the production guide fence. Retirement must
// include this read even when no subsequent frame will call Record.
std::vector<uint16_t> ReadGenerationMotion(vk::Estimator& estimator, const backend::OutputDx12& input) {
  const auto& slot = estimator.slots[input.source_sequence % backend::RING_SIZE];
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = estimator.motion_bytes,
      .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  Microsoft::WRL::ComPtr<ID3D12Resource> readback;
  Microsoft::WRL::ComPtr<ID3D12Fence> gate;
  auto* commands = slot.commands.Get();
  if (FAILED(estimator.device.dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))
      || FAILED(estimator.device.dx12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))
      || FAILED(slot.allocator->Reset()) || FAILED(commands->Reset(slot.allocator.Get(), nullptr))) {
    throw std::runtime_error("cannot create the delayed DX12 FG reader");
  }
  D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {.pResource = input.motion, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
  commands->ResourceBarrier(1, &barrier);
  const D3D12_TEXTURE_COPY_LOCATION src{.pResource = input.motion, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
      .PlacedFootprint = estimator.motion_footprint};
  commands->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  commands->ResourceBarrier(1, &barrier);
  if (FAILED(commands->Close()) || FAILED(estimator.queue->Wait(gate.Get(), 1))) {
    throw std::runtime_error("failed to hold the delayed DX12 FG reader");
  }
  ID3D12CommandList* lists[]{commands};
  estimator.queue->ExecuteCommandLists(1, lists);
  const auto previous = estimator.next_value;
  const bool deferred = !estimator.CollectDlaaMotionOff() && estimator.retired_dlaa.native
      && estimator.retired_dlaa.value > previous;
  if (FAILED(gate->Signal(1)) || !deferred
      || FAILED(estimator.guides_ready->dx12->SetEventOnCompletion(estimator.next_value, estimator.event))
      || WaitForSingleObject(estimator.event, 10000) != WAIT_OBJECT_0 || !estimator.CollectDlaaMotionOff()
      || estimator.retired_dlaa.native != nullptr) {
    throw std::runtime_error("split motion must outlive its delayed DX12 reader and then retire without another Record");
  }
  std::vector<uint16_t> pixels(size_t{input.width} * input.height * 2);
  void* mapped = nullptr;
  if (FAILED(readback->Map(0, nullptr, &mapped))) throw std::runtime_error("DX12 motion readback failed");
  for (uint32_t y = 0; y < input.height; ++y) {
    std::memcpy(pixels.data() + size_t{y} * input.width * 2,
        static_cast<const std::byte*>(mapped) + y * estimator.motion_footprint.Footprint.RowPitch, input.width * 4);
  }
  readback->Unmap(0, nullptr);
  return pixels;
}

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc < 3) throw std::runtime_error("module and shader arguments required");
    Microsoft::WRL::ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    const auto module = LoadLibraryW(argv[1]);
    if (module == nullptr) throw std::runtime_error("production temporal module load failed");
    const vk::EstimatorApi api{
        .create = reinterpret_cast<backend::CreateDx12Fn>(GetProcAddress(module, "NexusTemporalCreateDx12")),
        .record = reinterpret_cast<backend::RecordDx12Fn>(GetProcAddress(module, "NexusTemporalRecordDx12")),
        .commit = reinterpret_cast<backend::CommitDx12Fn>(GetProcAddress(module, "NexusTemporalCommitDx12")),
        .destroy = reinterpret_cast<backend::DestroyDx12Fn>(GetProcAddress(module, "NexusTemporalDestroyDx12")),
        .record_motion_source = reinterpret_cast<backend::RecordWithMotionSourceDx12Fn>(
            GetProcAddress(module, "NexusTemporalRecordWithMotionSourceDx12")),
        .record_shared_guides = reinterpret_cast<backend::RecordSharedGuidesDx12Fn>(GetProcAddress(module, "NexusTemporalRecordResolvedGuidesDx12")),
        .create_native_guides = reinterpret_cast<backend::CreateDx12Fn>(GetProcAddress(module, "NexusTemporalCreateNativeGuidesDx12")),
        .record_native_guides = reinterpret_cast<backend::RecordWithMotionSourceDx12Fn>(GetProcAddress(module, "NexusTemporalRecordNativeGuidesDx12"))};
    std::ifstream stream(argv[2], std::ios::binary);
    const std::vector<char> shader((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (shader.empty()) throw std::runtime_error("production shader missing");
    nr::test::vk::VulkanContext context;
    const VkExtent2D extent{256, 128};
    Image color(context, VK_FORMAT_R8G8B8A8_UNORM, extent);
    Image motion(context, VK_FORMAT_R16G16_SFLOAT, extent);
    Image depth(context, VK_FORMAT_R16_SFLOAT, extent);
    Buffer upload(context, extent.width * extent.height * 4);
    Buffer readback(context, extent.width * extent.height * 4);
    const bool retire_motion = argc > 4 && std::wstring_view(argv[4]) == L"dual-motion-retire";
    const bool retire_primary = argc > 4 && std::wstring_view(argv[4]) == L"primary-retire";
    const bool dual_motion = retire_motion || (argc > 4 && std::wstring_view(argv[4]) == L"dual-motion");
    const bool compare_native = dual_motion || (argc > 4 && std::wstring_view(argv[4]) == L"mixed-native");
    const bool split_fg = argc > 4 && std::wstring_view(argv[4]) == L"scene-feed-split";
    const bool scene_feed = split_fg || (argc > 4 && std::wstring_view(argv[4]) == L"scene-feed");
    std::unique_ptr<Image> estimated;
    std::unique_ptr<Buffer> estimated_readback;
    if (dual_motion) {
      if (api.record_motion_source == nullptr) throw std::runtime_error("actual motion provenance API missing");
      estimated = std::make_unique<Image>(context, VK_FORMAT_R16G16_SFLOAT, extent);
      estimated_readback = std::make_unique<Buffer>(context, extent.width * extent.height * 4);
    }
    std::unique_ptr<Buffer> source_motion, source_depth;
    if (compare_native || scene_feed) {
      source_motion = std::make_unique<Buffer>(context, uint64_t{extent.width} * extent.height * 8);
      source_depth = std::make_unique<Buffer>(context, uint64_t{extent.width} * extent.height * 4);
      auto* vectors = static_cast<float*>(source_motion->mapped);
      auto* z = static_cast<float*>(source_depth->mapped);
      for (size_t i = 0; i < size_t{extent.width} * extent.height; ++i) {
        vectors[i * 2] = 4.f;
        vectors[i * 2 + 1] = -2.f;
        z[i] = 0.25f;
      }
    }
    const vk::Device native{.instance = context.instance, .physical = context.physical, .device = context.device,
        .instance_proc = context.InstanceProc<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"),
        .device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr"), .queue_family = context.queue_family};
    {
      vk::Estimator estimator(native, api, context.queue, extent, VK_FORMAT_R8G8B8A8_UNORM,
          backend::Shader{shader.data(), shader.size()}, argc > 3 ? argv[3] : nullptr, nullptr, nullptr, {}, {}, !scene_feed);
      vk::Guides targets{.motion = motion.image, .motion_view = motion.view, .depth = depth.image, .depth_view = depth.view, .extent = extent};
      const auto begin = context.DeviceProc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer");
      const auto end = context.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer");
      const auto barrier = context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
      const auto submit = context.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit");
      const auto idle = context.DeviceProc<PFN_vkQueueWaitIdle>("vkQueueWaitIdle");
      const VkCommandBufferBeginInfo start{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
      VkImageLayout color_layout = VK_IMAGE_LAYOUT_UNDEFINED;
      bool depth_ready = false;
      bool estimated_motion_native_depth = false, native_motion_fixed_plane = false;
      vk::Guides dlaa_target;
      if (dual_motion) {
        dlaa_target.motion = estimated->image;
        dlaa_target.motion_view = estimated->view;
      }
      const auto acquire_test_motion = [](void* cookie, vk::Guides* output) noexcept {
        *output = *static_cast<const vk::Guides*>(cookie);
      };
      uint32_t distinct_frames = 0;
      const uint32_t frames = ((retire_motion || retire_primary) ? 24u : scene_feed ? 60u : argc > 3 ? 120u : 18u);
      void* warm_context = nullptr;
      void* split_context = nullptr;
      std::vector<uint16_t> fg_motion;
      uint64_t epoch = 1;
      Microsoft::WRL::ComPtr<ID3D12Fence> retire_gate;
      const auto release_gate = [](ID3D12Fence* fence) { fence->Signal(1); };
      for (uint32_t frame = 1; frame <= frames; ++frame) {
        auto* pixels = static_cast<uint32_t*>(upload.mapped);
        for (uint32_t y = 0; y < extent.height; ++y) for (uint32_t x = 0; x < extent.width; ++x) {
          uint32_t hash = (((x + extent.width * 8 - frame * 8) % extent.width) / 8) * 374761393u + (y / 8) * 668265263u;
          hash = (hash ^ (hash >> 13)) * 1274126177u;
          pixels[y * extent.width + x] = (hash & 0x00FFFFFFu) | 0xFF000000u;
        }
        Require(context.DeviceProc<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(context.command_buffer, 0), "reset upload");
        Require(begin(context.command_buffer, &start), "begin upload");
        VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = color_layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = color.image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        barrier(context.command_buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &transition);
        const VkBufferImageCopy copy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {extent.width, extent.height, 1}};
        context.DeviceProc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(context.command_buffer, upload.buffer, color.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; transition.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier(context.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &transition);
        Require(end(context.command_buffer), "end upload");
        const VkSubmitInfo upload_submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &context.command_buffer};
        Require(submit(context.queue, 1, &upload_submit, VK_NULL_HANDLE), "submit upload");
        color_layout = VK_IMAGE_LAYOUT_GENERAL;
        const VkPresentInfoKHR pending{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        vk::NativeGuides fields;
        if (scene_feed || retire_motion || (compare_native && frame > 12 && frame <= 24)) {
          fields.depth = {.buffer = source_depth->buffer, .format = DXGI_FORMAT_R32_FLOAT, .extent = extent,
              .row_bytes = extent.width * 4, .pixel_bytes = 4};
        }
        if (scene_feed || retire_motion || (compare_native && frame > 24)) {
          fields.motion = {.buffer = source_motion->buffer, .format = DXGI_FORMAT_R32G32_FLOAT, .extent = extent,
              .row_bytes = extent.width * 8, .pixel_bytes = 8};
          fields.motion_to_uv_x = 1.f / extent.width;
          fields.motion_to_uv_y = 1.f / extent.height;
        }
        bool estimate = true;
        bool upgraded = false;
        const bool require_native = split_fg && frame > 40;
        bool independent_fg = false;
        if (scene_feed) {
          const bool force_flow = (frame > 12 && frame <= 30) || frame > 40;
          fields.jitter_known = true;
          const guides::Frame current{.output = {.swapchain = 1, .device = 2, .generation = 3},
              .source = {.kind = guides::frame_policy::SourceKind::APPLICATION, .source = 1, .generation = 3, .sequence = frame},
              .time = {.ticks = frame}, .region = {.width = extent.width, .height = extent.height}};
          const auto plan = fields.Select(current, {.nr = true,
              .nr_policy = (require_native ? guides::Policy::REQUIRE_NATIVE : guides::Policy::ALLOW_ESTIMATED),
              .fg = true, .allow_estimation = true,
              .prefer_estimated_motion = force_flow}, true);
          independent_fg = plan.native_motion && plan.forced_flow;
          if (!plan.reliable_pair || plan.native_motion != (require_native || !force_flow)
              || independent_fg != require_native || plan.estimate_motion != force_flow
              || !plan.native_depth || fields.HasMotion() != plan.native_motion || fields.depth.buffer != source_depth->buffer) {
            throw std::runtime_error("motion override changed unrelated native fields");
          }
          estimate = plan.estimate_motion;
          upgraded = estimate && estimator.SetAnalysisSettings({});
          if (upgraded) {
            ++epoch;
            warm_context = estimator.context;
          }
          if (upgraded != (frame == 13) || estimator.context_can_estimate != (frame > 12)
              || (warm_context != nullptr && estimator.context != warm_context)) {
            throw std::runtime_error("native-only to optical flow transition lost or recreated the warm context");
          }
        }
        const vk::Source source{.queue = context.queue, .color = color.image, .color_view = color.view, .layout = color_layout,
            .extent = extent, .format = VK_FORMAT_R8G8B8A8_UNORM, .source_epoch = epoch, .source_sequence = frame,
            .reset = frame == 1 || upgraded};
        std::unique_ptr<ID3D12Fence, decltype(release_gate)> held_gate(nullptr, release_gate);
        const bool retirement_frame = (retire_motion || retire_primary) && frame == frames;
        if (retirement_frame) {
          if (FAILED(estimator.device.dx12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&retire_gate)))
              || FAILED(estimator.queue->Wait(retire_gate.Get(), 1))) {
            throw std::runtime_error("cannot hold the actual retiring guide transfer in flight");
          }
          held_gate.reset(retire_gate.Get());
        }
        const bool direct_only = argc == 3 && frame == 1;
        if (independent_fg) {
          estimator.CollectDlaaMotionOff(true);
          estimator.api.create = (frame == 41 ? +[](const backend::CreateDx12*, void**) noexcept {
            return backend::Result::FAILED;
          } : api.create);
        }
        const auto result = estimator.Record(source, direct_only ? vk::Guides{} : targets, pending, !direct_only,
            (compare_native || scene_feed) ? &fields : nullptr, nullptr, &dlaa_target, {}, dual_motion ? +acquire_test_motion : nullptr,
            backend::AmdFlowRefinement::STANDARD, backend::DepthPolicy::FIXED_PLANE, true, estimate, independent_fg);
        if (scene_feed) {
          const auto expected = (estimate && !require_native ? backend::MotionSourceDx12::AMD_ESTIMATED : backend::MotionSourceDx12::NATIVE);
          if (!result.native_depth || !result.guides.depth_ready || result.depth.source != vk::DepthSource::NATIVE
              || (result.guides.motion_ready && result.motion_source != expected)
              || ((frame == 12 || frame == 30 || frame == 40 || frame == frames) && !result.guides.motion_ready)) {
            throw std::runtime_error("Vulkan scene feed returned the wrong same-frame motion or depth");
          }
          if (independent_fg) {
            const auto& fg = result.GenerationInput();
            if (!result.native_motion || !result.split_fg || estimator.dlaa_motion_buffer || result.dlaa.guides.motion
                || (!fg.motion_ready && result.GenerationSource() != backend::MotionSourceDx12::UNAVAILABLE)
                || (frame == 41 && (fg.motion_ready || estimator.dlaa_context))
                || (split_context && estimator.dlaa_context != split_context)) {
              throw std::runtime_error("independent FG overtook required motion or allocated an unused Vulkan target");
            }
            split_context = estimator.dlaa_context;
            if (fg.motion_ready) {
              if (result.GenerationSource() != backend::MotionSourceDx12::AMD_ESTIMATED
                  || !fg.motion || fg.motion == result.dx12.motion || fg.depth != result.dx12.depth || !fg.depth_ready
                  || fg.source_color != result.dx12.source_color || fg.source_generation != epoch || fg.source_sequence != frame) {
                throw std::runtime_error("independent FG must pair estimated motion with this frame's game depth and color");
              }
              ++distinct_frames;
            } else if (frame == frames) {
              throw std::runtime_error("independent FG never recovered from a failed estimator creation");
            }
          }
        }
        if (direct_only) {
          if (!result.source_submitted || !result.completion_value || result.guides_submitted
              || estimator.motion_buffer || estimator.depth_buffer) {
            throw std::runtime_error("DXGI-only estimate must not allocate or submit Vulkan guide transfers");
          }
          const auto& slot = estimator.slots[frame % backend::RING_SIZE];
          Require(context.DeviceProc<PFN_vkWaitForFences>("vkWaitForFences")(context.device, 1, &slot.source_complete,
              VK_TRUE, 10'000'000'000ull), "DXGI-only source export");
          continue;
        }
        if (dual_motion && result.dlaa.guides.motion == estimated->image) {
          const auto& same_frame = result.dlaa.guides;
          if (!result.native_motion || result.motion_source != backend::MotionSourceDx12::NATIVE
              || result.dlaa.source != backend::MotionSourceDx12::AMD_ESTIMATED
              || same_frame.source_epoch != source.source_epoch || same_frame.source_sequence != source.source_sequence
              || same_frame.depth != result.guides.depth || same_frame.motion == result.guides.motion) {
            throw std::runtime_error("real native NR input and independent DLAA motion/depth are not same-frame distinct receipts");
          }
          dlaa_target.motion_layout = same_frame.motion_layout;
          if (same_frame.depth_ready) ++distinct_frames;
        } else if (dual_motion && frame == frames) {
          throw std::runtime_error("final current dual-motion receipt missing");
        }
        if (compare_native && frame > 12 && frame <= 24) {
          if (result.native_depth && (result.depth.source != vk::DepthSource::NATIVE || result.depth.RelativePolicy())) {
            throw std::runtime_error("normalized Vulkan native depth must bypass relative device-depth conversion");
          }
          estimated_motion_native_depth |= result.guides.motion_ready && !result.native_motion && result.native_depth;
        }
        if (compare_native && frame > 24) {
          if (result.guides.depth_ready && result.depth.RelativePolicy() != backend::DepthPolicy::FIXED_PLANE) {
            throw std::runtime_error("Vulkan missing depth lost its fixed-plane policy");
          }
          native_motion_fixed_plane |= result.native_motion && result.guides.depth_ready && !result.native_depth;
        }
        if (!result.source_submitted || !result.guides_submitted) throw std::runtime_error("Vulkan estimator did not submit actual guide copy");
        const auto& slot = estimator.slots[frame % backend::RING_SIZE];
        if (retirement_frame && retire_motion) {
          auto* const primary = estimator.context;
          if (!slot.dlaa_motion_imported || estimator.CollectDlaaMotionOff() || estimator.dlaa_context != nullptr
              || estimator.retired_dlaa.native == nullptr || estimator.dlaa_motion_buffer == nullptr) {
            throw std::runtime_error("DLAA Off must defer freeing its in-flight Vulkan transfer");
          }
          held_gate.reset();
          Require(context.DeviceProc<PFN_vkWaitForFences>("vkWaitForFences")(context.device, 1, &slot.guides_complete,
              VK_TRUE, 10'000'000'000ull), "retiring guide completion");
          if (!estimator.CollectDlaaMotionOff() || estimator.retired_dlaa.native != nullptr
              || estimator.dlaa_motion_buffer != nullptr || estimator.context != primary) {
            throw std::runtime_error("DLAA Off must free only its completed motion resources without another Record");
          }
          std::puts("PASS Vulkan DLAA Off retains in-flight split import and releases it without another estimate");
        }
        if (retirement_frame && retire_primary) {
          if (estimator.TransfersComplete()) throw std::runtime_error("primary transfers still in flight");
          held_gate.reset();
        }
        Require(context.DeviceProc<PFN_vkWaitForFences>("vkWaitForFences")(context.device, 1, &slot.guides_complete, VK_TRUE, 10'000'000'000ull), "guide completion");
        if (independent_fg && frame == frames) fg_motion = ReadGenerationMotion(estimator, result.GenerationInput());
        if (argc == 3 && frame == 2) {
          std::puts("PASS DXGI-only estimate followed by on-demand Vulkan guide import");
        }
        if (retirement_frame && retire_primary && !estimator.TransfersComplete()) {
          throw std::runtime_error("completed primary transfers must permit DLAA-only retirement");
        }
        if (!retire_motion && !scene_feed && frame <= 6 && result.guides.motion_ready) throw std::runtime_error("warm source incorrectly marked ready");
        if (frame == frames && !result.guides.motion_ready) throw std::runtime_error("actual OF never became ready");
        targets = result.guides;
        depth_ready |= result.guides.depth_ready;
        if (argc > 3) Sleep(16);
      }
      Require(context.DeviceProc<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(context.command_buffer, 0), "reset readback");
      Require(begin(context.command_buffer, &start), "begin readback");
      const VkImageMemoryBarrier readable{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_SHADER_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
          .oldLayout = targets.motion_layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = motion.image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
      barrier(context.command_buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &readable);
      const VkBufferImageCopy copy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {extent.width, extent.height, 1}};
      context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer, motion.image,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &copy);
      if (scene_feed) {
        // The last guide fence also retired the source upload on this queue.
        auto read_depth = readable;
        read_depth.image = depth.image;
        read_depth.oldLayout = targets.depth_layout;
        barrier(context.command_buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &read_depth);
        context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
            depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, upload.buffer, 1, &copy);
      }
      if (dual_motion) {
        auto read_estimate = readable;
        read_estimate.image = estimated->image;
        read_estimate.oldLayout = dlaa_target.motion_layout;
        barrier(context.command_buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &read_estimate);
        context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
            estimated->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, estimated_readback->buffer, 1, &copy);
      }
      Require(end(context.command_buffer), "end readback");
      const VkSubmitInfo readback_submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &context.command_buffer};
      Require(submit(context.queue, 1, &readback_submit, VK_NULL_HANDLE), "submit readback"); Require(idle(context.queue), "finish readback");
      const auto from_half = [](uint16_t value) {
        const uint32_t sign = value >> 15, exponent = (value >> 10) & 31, fraction = value & 1023;
        const float magnitude = exponent == 0 ? std::ldexp(static_cast<float>(fraction), -24)
            : std::ldexp(1.f + static_cast<float>(fraction) / 1024.f, static_cast<int>(exponent) - 15);
        return sign ? -magnitude : magnitude;
      };
      std::vector<float> values;
      const auto* motion_pixels = static_cast<const uint16_t*>(readback.mapped);
      for (uint32_t y = 24; y + 24 < extent.height; ++y) for (uint32_t x = 40; x + 40 < extent.width; ++x) {
        values.push_back(from_half(motion_pixels[(y * extent.width + x) * 2]) * extent.width);
      }
      std::ranges::sort(values); const float median = values[values.size() / 2];
      std::printf("Vulkan_AMD_OF_frames=%u normalized_motion_median_pixels=%.6f depth_ready=%d\n", frames, median, depth_ready);
      const float expected = (compare_native || split_fg ? 4.f : -8.f);
      if (std::abs(median - expected) > 1.f) throw std::runtime_error("Vulkan selected motion direction or scale mismatch");
      if (scene_feed) {
        const auto* depth_pixels = static_cast<const uint16_t*>(upload.mapped);
        for (size_t i = 0; i < size_t{extent.width} * extent.height; ++i) {
          if (from_half(depth_pixels[i]) != .75f) throw std::runtime_error("native depth replaced by a plane");
        }
        std::printf("PASS Vulkan native-only -> forced AMD motion -> native pair -> %s, native depth=0.75 pixels=%u\n",
            split_fg ? "required NR and forced AMD FG" : "forced AMD", extent.width * extent.height);
      }
      if (dual_motion || split_fg) {
        values.clear();
        const auto* pixels = split_fg ? fg_motion.data() : static_cast<const uint16_t*>(estimated_readback->mapped);
        for (uint32_t y = 24; y + 24 < extent.height; ++y) {
          for (uint32_t x = 40; x + 40 < extent.width; ++x) {
            values.push_back(from_half(pixels[(y * extent.width + x) * 2]) * extent.width);
          }
        }
        std::ranges::sort(values);
        const float estimated_median = values[values.size() / 2];
        std::printf("same_frame_distinct=%u native_pixels=%.6f %s_estimated_pixels=%.6f\n",
            distinct_frames, median, split_fg ? "fg" : "dlaa", estimated_median);
        if (distinct_frames == 0 || std::abs(estimated_median - (-8.f)) > 1.f) {
          throw std::runtime_error("estimated motion must differ from retained native vectors");
        }
      }
      if (compare_native && !retire_motion) {
        std::printf("Vulkan_estimated_motion_native_depth=%d native_motion_fixed_plane=%d\n",
            estimated_motion_native_depth, native_motion_fixed_plane);
        if (!estimated_motion_native_depth || !native_motion_fixed_plane) {
          throw std::runtime_error("a native guide or its independent fallback was not consumed");
        }
      }
      if (argc > 3 && !depth_ready) throw std::runtime_error("fixed-depth guide was not generated");
      Microsoft::WRL::ComPtr<ID3D12InfoQueue> messages;
      uint32_t errors = 0;
      if (SUCCEEDED(estimator.device.dx12.As(&messages))) for (uint64_t i = 0; i < messages->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
        SIZE_T size = 0; messages->GetMessage(i, nullptr, &size); std::vector<char> storage(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data()); messages->GetMessage(i, message, &size);
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) { std::printf("D3D12: %s\n", message->pDescription); ++errors; }
      }
      std::printf("D3D12_debug_errors=%u\n", errors);
      if (errors) throw std::runtime_error("D3D12 validation errors");
    }
    std::puts("PASS NATIVE_GPU Vulkan source to actual AMD OF/depth to Vulkan guides. Actual NR/window FG not tested here.");
    FreeLibrary(module); return 0;
  } catch (const std::exception& error) { std::fprintf(stderr, "FAIL: %s\n", error.what()); return 1; }
}
