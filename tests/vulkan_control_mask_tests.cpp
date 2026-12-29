#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#define DEBUG_LEVEL_0
#define NR_NEXUS_TEST_SCENE_INPUTS
#include <windows.h>
#include <vulkan/vulkan.h>
#include <dlssnr.hpp>
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
#include <DirectXPackedVector.h>
#include <sr/ffx_dx12.hpp>
#include <sr/runtime_identity.hpp>
#include <sr/xess_vk.hpp>
#include <temporal/native_dlaa_vulkan.hpp>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "vulkan_test_device.hpp"
#define NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY
#include "adaptive_ui_cases.hpp"
#undef NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY

extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void*, uint32_t) {
  return true;
}
extern "C" __declspec(dllexport) void ReShadeUnregisterAddon(void*) {}
extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char*) {}

namespace addon = renodx::addons::dlss5::internal;
namespace capability = renodx::addons::dlss5::capability;
namespace stage_plan = renodx::addons::dlss5::stage_plan;
namespace scene = renodx::addons::dlss5::scene_feed;
namespace vk_test = nr::test::vk;

namespace {
std::vector<std::pair<std::string, std::string>> spatial_config_writes;
}

// Supply the configuration export used by the real Setting::Commit; this
// standalone executable is the fixture's only ReShade module.
extern "C" __declspec(dllexport) void ReShadeSetConfigValue(
    void*, reshade::api::effect_runtime*, const char* section, const char* key, const char* value) {
  if (section != nullptr && key != nullptr && value != nullptr && std::string_view(section) == addon::kConfigSection
      && std::string_view(key).starts_with("NRFoveated")) {
    spatial_config_writes.emplace_back(key, value);
  }
}

namespace {
struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkDeviceSize size = 0;
};

Buffer CreateHostBuffer(vk_test::VulkanContext& context, VkDeviceSize size,
                        VkBufferUsageFlags usage) {
  VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = size;
  info.usage = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  Buffer result{.size = size};
  vk_test::Require(context.DeviceProc<PFN_vkCreateBuffer>("vkCreateBuffer")(
                       context.device, &info, nullptr, &result.buffer), "vkCreateBuffer");
  VkMemoryRequirements requirements{};
  context.DeviceProc<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(
      context.device, result.buffer, &requirements);
  VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = context.MemoryType(
      requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  vk_test::Require(context.DeviceProc<PFN_vkAllocateMemory>("vkAllocateMemory")(
                       context.device, &allocation, nullptr, &result.memory), "vkAllocateMemory(buffer)");
  vk_test::Require(context.DeviceProc<PFN_vkBindBufferMemory>("vkBindBufferMemory")(
                       context.device, result.buffer, result.memory, 0), "vkBindBufferMemory");
  return result;
}

void DestroyBuffer(vk_test::VulkanContext& context, Buffer* buffer) {
  if (buffer->buffer != VK_NULL_HANDLE) {
    context.DeviceProc<PFN_vkDestroyBuffer>("vkDestroyBuffer")(context.device, buffer->buffer, nullptr);
    buffer->buffer = VK_NULL_HANDLE;
  }
  if (buffer->memory != VK_NULL_HANDLE) {
    context.DeviceProc<PFN_vkFreeMemory>("vkFreeMemory")(context.device, buffer->memory, nullptr);
    buffer->memory = VK_NULL_HANDLE;
  }
}

void Begin(vk_test::VulkanContext& context, VkCommandBufferUsageFlags usage = 0) {
  if (addon::vk::real_reset_command_buffer == nullptr) {
    addon::vk::real_reset_command_buffer =
        context.DeviceProc<PFN_vkResetCommandBuffer>("vkResetCommandBuffer");
  }
  if (addon::vk::real_begin_command_buffer == nullptr) {
    addon::vk::real_begin_command_buffer =
        context.DeviceProc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer");
  }
  vk_test::Require(
      addon::vk::HookedResetCommandBuffer(context.command_buffer, 0),
      "vkResetCommandBuffer");
  VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  info.flags = usage;
  vk_test::Require(
      addon::vk::HookedBeginCommandBuffer(context.command_buffer, &info),
      "vkBeginCommandBuffer");
}

void SubmitRecordedAndWait(vk_test::VulkanContext& context, bool report_submission = false);

void SubmitAndWait(vk_test::VulkanContext& context) {
  vk_test::Require(context.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(
                       context.command_buffer), "vkEndCommandBuffer");
  SubmitRecordedAndWait(context);
}

void SubmitRecordedAndWait(vk_test::VulkanContext& context, bool report_submission) {
  VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence = VK_NULL_HANDLE;
  vk_test::Require(context.DeviceProc<PFN_vkCreateFence>("vkCreateFence")(
                       context.device, &fence_info, nullptr, &fence), "vkCreateFence");
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &context.command_buffer;
  const VkResult submitted = context.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit")(
      context.queue, 1, &submit, fence);
  if (submitted == VK_SUCCESS) {
    if (report_submission) {
      addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
    }
    vk_test::Require(context.DeviceProc<PFN_vkWaitForFences>("vkWaitForFences")(
                         context.device, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
  }
  context.DeviceProc<PFN_vkDestroyFence>("vkDestroyFence")(context.device, fence, nullptr);
  vk_test::Require(submitted, "vkQueueSubmit");
}

NVSDK_NGX_Resource_VK MakeImageResource(VkImage image, VkImageView view, uint32_t width,
                                        uint32_t height, VkFormat format, bool read_write) {
  NVSDK_NGX_Resource_VK result{};
  result.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW;
  result.ReadWrite = read_write;
  result.Resource.ImageViewInfo = {view, image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                                   format, width, height};
  return result;
}

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

#if defined(NR_NEXUS_TEST_NATIVE_NGX)
addon::vk::EvaluateFn native_real_evaluate = nullptr;
NVSDK_NGX_Resource_VK native_observed_mask{};
bool native_observed_mask_bound = false;
uint32_t native_evaluate_count = 0;
NVSDK_NGX_Result native_observed_result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;

NVSDK_NGX_Result NVSDK_CONV ObserveNativeEvaluate(
    VkCommandBuffer command_buffer, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback callback) {
  Check(addon::get_module_filename_iat == nullptr,
        "public SDK Evaluate does not install the caller identity IAT bridge");
  void* value = nullptr;
  ++native_evaluate_count;
  native_observed_mask_bound = false;
  if (parameters != nullptr
      && NVSDK_NGX_SUCCEED(const_cast<NVSDK_NGX_Parameter*>(parameters)->Get(
          "DLSSNR.ControlMask", &value)) && value != nullptr) {
    // ProcessNr owns this descriptor on its stack and unbinds it after Evaluate.
    native_observed_mask = *static_cast<NVSDK_NGX_Resource_VK*>(value);
    native_observed_mask_bound = true;
  }
  native_observed_result = native_real_evaluate(command_buffer, handle, parameters, callback);
  Check(addon::get_module_filename_iat == nullptr,
        "public SDK Evaluate leaves the caller identity IAT untouched");
  return native_observed_result;
}

Buffer UploadImage(vk_test::VulkanContext& context, vk_test::CommandList& command_list,
                   reshade::api::resource image, VkImage native_image,
                   const void* data, VkDeviceSize size, uint32_t width, uint32_t height) {
  Buffer upload = CreateHostBuffer(context, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  void* mapped = nullptr;
  vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                       context.device, upload.memory, 0, upload.size, 0, &mapped), "map upload");
  std::memcpy(mapped, data, static_cast<size_t>(size));
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, upload.memory);
  const reshade::api::resource resources[] = {image};
  const reshade::api::resource_usage before[] = {reshade::api::resource_usage::undefined};
  const reshade::api::resource_usage copy_dest[] = {reshade::api::resource_usage::copy_dest};
  command_list.barrier(1, resources, before, copy_dest);
  const VkBufferImageCopy region{0, 0, 0,
      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, 0, 0, 0, {width, height, 1}};
  context.DeviceProc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(
      context.command_buffer, upload.buffer, native_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      1, &region);
  const reshade::api::resource_usage shader_resource[] = {
      reshade::api::resource_usage::shader_resource};
  command_list.barrier(1, resources, copy_dest, shader_resource);
  return upload;
}

struct NativeUniformMeasurement {
  PFN_vkCmdWriteTimestamp write_timestamp = nullptr;
  VkQueryPool query = VK_NULL_HANDLE;
  capability::Size grid;
  bool evaluated = false;
};

NativeUniformMeasurement* native_uniform_measurement = nullptr;

// Mark the real SDK callback boundary on the same physical command buffer
// as the production encoder and resolver.
NVSDK_NGX_Result NVSDK_CONV MeasureNativeUniformEvaluate(
    VkCommandBuffer command_buffer, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback callback) {
  auto& measurement = *native_uniform_measurement;
  Check(!measurement.evaluated, "exactly one Feature 18 Evaluate per measured frame");
  const auto size = capability::Size{addon::GetUInt(parameters, "DLSSNR.InputWidth"),
                                      addon::GetUInt(parameters, "DLSSNR.InputHeight")};
  const auto output = capability::Size{addon::GetUInt(parameters, "DLSSNR.OutputWidth"),
                                        addon::GetUInt(parameters, "DLSSNR.OutputHeight")};
  Check(size == measurement.grid && output == size, "real NGX receives the requested model grid");
  measurement.write_timestamp(command_buffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, measurement.query, 1);
  const auto result = native_real_evaluate(command_buffer, handle, parameters, callback);
  measurement.write_timestamp(command_buffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, measurement.query, 2);
  Check(NVSDK_NGX_SUCCEED(result), "real measured Feature 18 Evaluate succeeds");
  measurement.evaluated = true;
  return result;
}

void RunNativeNgx(const wchar_t* project_id_path, float uniform_scale = 0.f) {
  const bool cost = uniform_scale > 0.f;
  vk_test::VulkanContext context;
  vk_test::Device device(&context);
  vk_test::CommandList command_list(&context, &device);
  reshade::api::resource color{};
  reshade::api::resource output{};
  reshade::api::resource depth{};
  reshade::api::resource motion{};
  reshade::api::resource_view color_view{};
  reshade::api::resource_view output_view{};
  reshade::api::resource_view depth_view{};
  reshade::api::resource_view motion_view{};
  std::vector<Buffer> uploads;
  Buffer mask_readback{};
  VkQueryPool timestamp_query = VK_NULL_HANDLE;
  bool public_sdk_initialized = false;
  bool cleanup_done = false;
  const auto cleanup = [&] {
    if (cleanup_done) return;
    cleanup_done = true;
    if (addon::vk::runtime.device == context.device) {
      std::lock_guard lock(addon::runtime_mutex);
      addon::vk::ShutdownNr(context.device);
      public_sdk_initialized = false;
    }
    if (public_sdk_initialized) {
      NVSDK_NGX_VULKAN_Shutdown1(context.device);
      public_sdk_initialized = false;
    }
    if (addon::vk::game_api_device.load(std::memory_order_relaxed) == &device) {
      std::lock_guard lock(addon::runtime_mutex);
      addon::vk::OnDestroyGameDevice();
    }
    addon::vk::OnDestroyDeviceContext(&device);
    for (Buffer& buffer : uploads) DestroyBuffer(context, &buffer);
    DestroyBuffer(context, &mask_readback);
    if (timestamp_query != VK_NULL_HANDLE) {
      context.DeviceProc<PFN_vkDestroyQueryPool>("vkDestroyQueryPool")(context.device, timestamp_query, nullptr);
    }
    device.destroy_resource_view(motion_view);
    device.destroy_resource_view(depth_view);
    device.destroy_resource_view(output_view);
    device.destroy_resource_view(color_view);
    device.destroy_resource(motion);
    device.destroy_resource(depth);
    device.destroy_resource(output);
    device.destroy_resource(color);
  };

  try {
    Check(addon::get_module_filename_iat == nullptr,
          "public SDK test starts without a caller identity IAT bridge");
    addon::addon_module = GetModuleHandleW(nullptr);
    addon::hooks_enabled = false;
    Begin(context);
    addon::vk::OnResetCommandList(&command_list);
    addon::vk::game_instance.store(context.instance, std::memory_order_relaxed);
    addon::vk::game_physical_device.store(context.physical, std::memory_order_relaxed);
    addon::vk::game_init_device.store(context.device, std::memory_order_relaxed);
    {
      std::lock_guard lock(addon::vk::context_mutex);
      addon::vk::device_contexts[context.device] = {context.instance, context.physical};
    }
    {
      std::lock_guard lock(addon::vk::context_mutex);
      addon::vk::api_devices[context.device] = &device;
    }
    addon::hooks_enabled = true;
    addon::enabled = true;
    addon::control_mask_enabled = !cost;
    addon::control_mask_mode = addon::kControlMaskDepthFar;
    addon::control_mask_depth_near = 0.7f;
    addon::control_mask_depth_far = 0.9f;
    addon::control_mask_blend_mode = 0;
    addon::control_mask_red = 0.75f;
    addon::control_mask_green = 0.25f;
    addon::control_mask_blue = 0.5f;
    addon::control_mask_motion_enabled = false;
    addon::control_mask_motion_start = 2.f;
    addon::control_mask_motion_end = 14.f;
    addon::motion_scale_x_multiplier = 1.f;
    addon::motion_scale_y_multiplier = 1.f;
    addon::stack_passes = 1;
    addon::hook_point = addon::kHookUpscaled;
    addon::nr_follow_input_res = false;
    addon::nr_resolution_scale = cost ? uniform_scale : 1.f;
    addon::preset = cost ? 2u : 1u;
    addon::intensity = 1.f;
    addon::transfer_strength = 1.f;
    addon::color_strength = 1.f;
    addon::look_mode = false;
    addon::look_accumulation_mode = 0;
    addon::PrimeNgxLoaderSymbols(nullptr);
    const auto& provider = addon::NgxLoaderView();
    Check(provider.nr_ready && !provider.nr_failed
              && provider.nr_requirements.file_version == "310.9.16.0",
          "read-only loader metadata identifies the selected 310.9.16.0 Runtime");
    Check(addon::get_module_filename_iat == nullptr,
          "priming Runtime metadata does not install a caller identity bridge");
    std::ifstream project_id_file(project_id_path);
    std::string project_id;
    Check(project_id_file.is_open() && std::getline(project_id_file, project_id)
              && project_id.size() == 36,
          "read the existing isolated NGX ProjectID");
    const std::wstring runtime_directory = addon::AddonDirectory().wstring();
    renodx::addons::dlss5::sr::RuntimePaths runtime_paths(addon::AddonDirectory());
    NVSDK_NGX_FeatureCommonInfo common_info{};
    common_info.PathListInfo = runtime_paths.Info();
    const HMODULE loader = GetModuleHandleW(L"vulkan-1.dll");
    const auto get_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        GetProcAddress(loader, "vkGetInstanceProcAddr"));
    const auto get_device_proc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        GetProcAddress(loader, "vkGetDeviceProcAddr"));
    Check(get_instance_proc != nullptr && get_device_proc != nullptr,
          "public Vulkan SDK Init receives the existing loader proc addresses");
    const auto init_result = NVSDK_NGX_VULKAN_Init_with_ProjectID(
        project_id.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM, "NR-Nexus-ControlMask-Vulkan-offline-1",
        runtime_directory.c_str(), context.instance, context.physical, context.device,
        get_instance_proc, get_device_proc, &common_info);
    std::cout << "PUBLIC_SDK Vulkan Init_with_ProjectID result=0x" << std::hex
              << static_cast<uint32_t>(init_result) << std::dec << std::endl;
    public_sdk_initialized = NVSDK_NGX_SUCCEED(init_result);
    Check(public_sdk_initialized, "public Vulkan SDK/Core ProjectID Init succeeds");
    Check(addon::get_module_filename_iat == nullptr,
          "public Vulkan SDK Init leaves the caller identity IAT untouched");
    // Adopt the SDK-initialized device so EnsureRuntime takes its existing-device
    // fast path. Create/Evaluate/Release/Shutdown remain public SDK/Core calls.
    addon::vk::runtime = {
        .create = &NVSDK_NGX_VULKAN_CreateFeature1,
        .evaluate = &NVSDK_NGX_VULKAN_EvaluateFeature,
        .release = &NVSDK_NGX_VULKAN_ReleaseFeature,
        .shutdown = &NVSDK_NGX_VULKAN_Shutdown1,
        .device = context.device,
    };
    addon::direct_runtime_requirements = provider.nr_requirements;
    addon::direct_runtime_sha256 = provider.nr_sha256;

    const uint32_t width = cost ? 3840u : 960u;
    const uint32_t height = cost ? 2160u : 540u;
    constexpr uint32_t depth_base_x = 4;
    constexpr uint32_t depth_base_y = 6;
    const uint32_t depth_width = width + depth_base_x;
    const uint32_t depth_height = height + depth_base_y;
    constexpr uint32_t motion_base_x = 2;
    constexpr uint32_t motion_base_y = 4;
    const uint32_t motion_width = width + motion_base_x;
    const uint32_t motion_height = height + motion_base_y;
    const auto usages = reshade::api::resource_usage::shader_resource
        | reshade::api::resource_usage::unordered_access
        | reshade::api::resource_usage::copy_dest
        | reshade::api::resource_usage::copy_source;
    Check(device.create_resource({width, height, 1, 1, reshade::api::format::r16g16b16a16_float, 1,
                                  reshade::api::memory_heap::gpu_only, usages},
                                 nullptr, reshade::api::resource_usage::undefined, &color),
          "native color image");
    Check(device.create_resource({width, height, 1, 1, reshade::api::format::r16g16b16a16_float, 1,
                                  reshade::api::memory_heap::gpu_only, usages},
                                 nullptr, reshade::api::resource_usage::undefined, &output),
          "native output image");
    Check(device.create_resource({depth_width, depth_height, 1, 1, reshade::api::format::r32_float, 1,
                                  reshade::api::memory_heap::gpu_only, usages},
                                 nullptr, reshade::api::resource_usage::undefined, &depth),
          "native depth image");
    Check(device.create_resource({motion_width, motion_height, 1, 1, reshade::api::format::r16g16_float, 1,
                                  reshade::api::memory_heap::gpu_only, usages},
                                 nullptr, reshade::api::resource_usage::undefined, &motion),
          "native motion image");
    Check(device.create_resource_view(color, reshade::api::resource_usage::undefined,
                                     reshade::api::resource_view_desc(reshade::api::format::r16g16b16a16_float),
                                     &color_view), "native color view");
    Check(device.create_resource_view(output, reshade::api::resource_usage::undefined,
                                     reshade::api::resource_view_desc(reshade::api::format::r16g16b16a16_float),
                                     &output_view), "native output view");
    Check(device.create_resource_view(depth, reshade::api::resource_usage::undefined,
                                     reshade::api::resource_view_desc(reshade::api::format::r32_float),
                                     &depth_view), "native depth view");
    Check(device.create_resource_view(motion, reshade::api::resource_usage::undefined,
                                     reshade::api::resource_view_desc(reshade::api::format::r16g16_float),
                                     &motion_view), "native motion view");

    std::vector<uint16_t> color_data(width * height * 4, 0x3c00);
    if (cost) {
      using DirectX::PackedVector::XMConvertFloatToHalf;
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const size_t index = (static_cast<size_t>(y) * width + x) * 4;
          const float checker = ((x / 29 + y / 37) & 1u) != 0 ? .6f : .15f;
          color_data[index] = XMConvertFloatToHalf(checker + .5f * x / width);
          color_data[index + 1] = XMConvertFloatToHalf(.15f + .7f * y / height);
          color_data[index + 2] = XMConvertFloatToHalf(checker * .6f);
        }
      }
    }
    std::vector<uint16_t> output_data(width * height * 4, 0);
    std::vector<float> depth_data(depth_width * depth_height);
    for (uint32_t y = 0; y < depth_height; ++y) {
      const uint32_t relative_y = y >= depth_base_y ? y - depth_base_y : UINT32_MAX;
      const float value = relative_y < 32 ? 0.5f : (relative_y < 56 ? 0.8f : 1.0f);
      for (uint32_t x = 0; x < depth_width; ++x) depth_data[y * depth_width + x] = value;
    }
    std::vector<uint16_t> motion_data(motion_width * motion_height * 2, 0);
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t index = ((y + motion_base_y) * motion_width + x + motion_base_x) * 2;
        // FP16 (4, 0) and (0, 32), scaled by (-2, 0.5), are 8 and 16 pixels/frame.
        motion_data[index] = (x < width / 2 ? 0x4400 : 0);
        motion_data[index + 1] = (x < width / 2 ? 0 : 0x5000);
      }
    }
    Begin(context);
    addon::hooks_enabled = false;
    addon::vk::OnResetCommandList(&command_list);
    addon::hooks_enabled = true;
    uploads.push_back(UploadImage(context, command_list, color,
                                  vk_test::NativeHandle<VkImage>(color.handle), color_data.data(),
                                  color_data.size() * sizeof(uint16_t), width, height));
    uploads.push_back(UploadImage(context, command_list, output,
                                  vk_test::NativeHandle<VkImage>(output.handle), output_data.data(),
                                  output_data.size() * sizeof(uint16_t), width, height));
    uploads.push_back(UploadImage(context, command_list, depth,
                                  vk_test::NativeHandle<VkImage>(depth.handle), depth_data.data(),
                                  depth_data.size() * sizeof(float), depth_width, depth_height));
    uploads.push_back(UploadImage(context, command_list, motion,
                                  vk_test::NativeHandle<VkImage>(motion.handle), motion_data.data(),
                                  motion_data.size() * sizeof(uint16_t), motion_width, motion_height));

    const auto color_vk = addon::vk::ImageResource(color_view, color, width, height, false,
                                                   VK_FORMAT_R16G16B16A16_SFLOAT);
    const auto output_vk = addon::vk::ImageResource(output_view, output, width, height, true,
                                                    VK_FORMAT_R16G16B16A16_SFLOAT);
    const auto depth_vk = addon::vk::ImageResource(depth_view, depth, depth_width, depth_height, false,
                                                   VK_FORMAT_R32_SFLOAT);
    const auto motion_vk = addon::vk::ImageResource(motion_view, motion, motion_width, motion_height, false,
                                                    VK_FORMAT_R16G16_SFLOAT);
    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    addon::SetNrCreateParameters(&parameters, width, height, width, height, 0, false, 1);
    parameters.Set(NVSDK_NGX_Parameter_Color, const_cast<NVSDK_NGX_Resource_VK*>(&color_vk));
    parameters.Set(NVSDK_NGX_Parameter_Output, const_cast<NVSDK_NGX_Resource_VK*>(&output_vk));
    parameters.Set(NVSDK_NGX_Parameter_Depth, const_cast<NVSDK_NGX_Resource_VK*>(&depth_vk));
    parameters.Set(NVSDK_NGX_Parameter_MotionVectors, const_cast<NVSDK_NGX_Resource_VK*>(&motion_vk));
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, width);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, height);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, depth_base_x);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, depth_base_y);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, motion_base_x);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, motion_base_y);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, -2.f);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 0.5f);
    const auto* owner = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xC0A71003});
    addon::vk::Feature feature{};
    feature.id = addon::kFeatureDlss;
    feature.device = &device;
    addon::vk::features.emplace(owner, std::move(feature));

    const auto first = addon::vk::ProcessNr(context.command_buffer, owner, &parameters,
                                            addon::vk::UpscaledExecutionInput(false));
    std::cout << "PUBLIC_SDK production Feature18 Create result=0x" << std::hex
              << addon::last_result.load() << std::dec
              << " decline=" << static_cast<int>(first) << std::endl;
    Check(addon::get_module_filename_iat == nullptr,
          "production Vulkan Create bypasses the snippet identity bridge");
    Check(first == renodx::addons::dlss5::NrDeclineReason::kSlotWarmupMaturation,
          "production Vulkan Feature 18 create reaches warmup maturation");
    SubmitAndWait(context);

    if (cost) {
      VkPhysicalDeviceProperties properties{};
      context.InstanceProc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(context.physical, &properties);
      const auto queue_props = context.InstanceProc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
      uint32_t family_count = 0;
      queue_props(context.physical, &family_count, nullptr);
      std::vector<VkQueueFamilyProperties> families(family_count);
      queue_props(context.physical, &family_count, families.data());
      const auto bits = families.at(context.queue_family).timestampValidBits;
      Check(bits > 0 && properties.limits.timestampPeriod > 0.f, "physical queue provides GPU timestamps");
      const uint64_t timestamp_mask = bits == 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
      const VkQueryPoolCreateInfo pool{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
          .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 4};
      vk_test::Require(context.DeviceProc<PFN_vkCreateQueryPool>("vkCreateQueryPool")(
          context.device, &pool, nullptr, &timestamp_query), "create uniform GPU timestamp pool");
      NativeUniformMeasurement measurement{
          .write_timestamp = context.DeviceProc<PFN_vkCmdWriteTimestamp>("vkCmdWriteTimestamp"),
          .query = timestamp_query,
          .grid = {static_cast<uint32_t>(std::llround(width * double{uniform_scale})),
                   static_cast<uint32_t>(std::llround(height * double{uniform_scale}))}};
      const auto reset_query = context.DeviceProc<PFN_vkCmdResetQueryPool>("vkCmdResetQueryPool");
      const auto get_results = context.DeviceProc<PFN_vkGetQueryPoolResults>("vkGetQueryPoolResults");
      native_real_evaluate = addon::vk::runtime.evaluate;
      native_uniform_measurement = &measurement;
      constexpr uint32_t warmups = 6;
      constexpr uint32_t samples = 12;
      std::array<double, samples> total_ms{}, model_ms{};
      using reshade::api::resource_usage;
      const auto sampled = resource_usage::shader_resource;
      const auto copy_source = resource_usage::copy_source;
      const auto copy_target = resource_usage::copy_dest;
      const auto storage = resource_usage::unordered_access;
      std::cout << "NATIVE_GPU+NATIVE_NGX Vulkan uniform cost GPU=" << properties.deviceName
                << " driver=0x" << std::hex << properties.driverVersion << std::dec
                << " output=3840x2160 scene_linear_FP16 model_request=B scale=" << uniform_scale
                << " grid=" << measurement.grid.width << 'x' << measurement.grid.height
                << " timestamp_bits=" << bits << " period_ns=" << properties.limits.timestampPeriod << '\n';
      for (uint32_t frame = 0; frame < warmups + samples; ++frame) {
        Begin(context);
        addon::hooks_enabled = false;
        addon::vk::OnResetCommandList(&command_list);
        addon::hooks_enabled = true;
        command_list.barrier(1, &color, &sampled, &copy_source);
        command_list.barrier(1, &output, &sampled, &copy_target);
        command_list.copy_texture_region(color, 0, nullptr, output, 0, nullptr);
        command_list.barrier(1, &color, &copy_source, &sampled);
        command_list.barrier(1, &output, &copy_target, &storage);
        reset_query(context.command_buffer, timestamp_query, 0, 4);
        measurement.evaluated = false;
        addon::vk::runtime.evaluate = MeasureNativeUniformEvaluate;
        measurement.write_timestamp(context.command_buffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamp_query, 0);
        const auto result = addon::vk::ProcessNr(context.command_buffer, owner, &parameters,
                                                 addon::vk::UpscaledExecutionInput(false));
        measurement.write_timestamp(context.command_buffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamp_query, 3);
        addon::vk::runtime.evaluate = native_real_evaluate;
        Check(result == renodx::addons::dlss5::NrDeclineReason::kCount && measurement.evaluated,
              "measured frame completes the real production NR pipeline");
        const auto& feature_state = addon::vk::features.at(owner);
        Check(feature_state.slots[0].nr_preset == 2u
                  && feature_state.nr_grids[0] == measurement.grid,
              "real feature state uses model B and the requested physical grid");
        command_list.barrier(1, &output, &storage, &sampled);
        SubmitAndWait(context);
        std::array<uint64_t, 4> ticks{};
        vk_test::Require(get_results(context.device, timestamp_query, 0, 4, sizeof(ticks), ticks.data(),
            sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "read completed GPU timestamps");
        const auto delta = [&](size_t first, size_t last) {
          return ((ticks[last] - ticks[first]) & timestamp_mask) * double{properties.limits.timestampPeriod} / 1.0e6;
        };
        const double total = delta(0, 3);
        const double evaluate = delta(1, 2);
        Check(total > 0. && evaluate > 0. && evaluate <= total, "positive ordered completed GPU intervals");
        if (frame >= warmups) {
          total_ms[frame - warmups] = total;
          model_ms[frame - warmups] = evaluate;
          std::cout << "uniform_sample scale=" << uniform_scale << " index=" << frame - warmups
                    << " total_ms=" << total << " evaluate_ms=" << evaluate << '\n';
        }
      }
      native_uniform_measurement = nullptr;
      // Verify edited color at distant pixels of the original full output,
      // outside the measured GPU interval.
      constexpr std::array<VkOffset3D, 3> locations{{{31, 37, 0}, {1919, 1079, 0}, {3803, 2107, 0}}};
      mask_readback = CreateHostBuffer(context, locations.size() * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
      std::array<VkBufferImageCopy, locations.size()> regions{};
      for (size_t index = 0; index < locations.size(); ++index) {
        regions[index] = {.bufferOffset = index * 8,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageOffset = locations[index],
            .imageExtent = {1, 1, 1}};
      }
      Begin(context);
      addon::hooks_enabled = false;
      addon::vk::OnResetCommandList(&command_list);
      addon::hooks_enabled = true;
      command_list.barrier(1, &output, &sampled, &copy_source);
      context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
          vk_test::NativeHandle<VkImage>(output.handle), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, mask_readback.buffer,
          static_cast<uint32_t>(regions.size()), regions.data());
      command_list.barrier(1, &output, &copy_source, &sampled);
      SubmitAndWait(context);
      void* mapped = nullptr;
      vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
          context.device, mask_readback.memory, 0, mask_readback.size, 0, &mapped), "map full output color evidence");
      uint32_t changed = 0;
      const auto* pixels = static_cast<const uint16_t*>(mapped);
      for (size_t index = 0; index < locations.size(); ++index) {
        const size_t source = (static_cast<size_t>(locations[index].y) * width + locations[index].x) * 4;
        changed += std::memcmp(pixels + index * 4, color_data.data() + source, 3 * sizeof(uint16_t)) != 0;
      }
      context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, mask_readback.memory);
      Check(changed != 0, "actual full-size output receives neural edits");
      std::cout << "uniform full-output color readback changed=" << changed << '/' << locations.size() << '\n';
      std::sort(total_ms.begin(), total_ms.end());
      std::sort(model_ms.begin(), model_ms.end());
      const auto median = [](const auto& values) { return (values[samples / 2 - 1] + values[samples / 2]) * .5; };
      std::cout << "PASS NATIVE_GPU+NATIVE_NGX Vulkan uniform scale=" << uniform_scale
                << " model=" << measurement.grid.width << 'x' << measurement.grid.height
                << " full_output=3840x2160 n=" << samples
                << " total_median_ms=" << median(total_ms) << " total_min_ms=" << total_ms.front()
                << " total_max_ms=" << total_ms.back() << " evaluate_median_ms=" << median(model_ms)
                << " evaluate_min_ms=" << model_ms.front() << " evaluate_max_ms=" << model_ms.back() << '\n';
      cleanup();
      return;
    }
    mask_readback = CreateHostBuffer(context, width * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    std::vector<uint8_t> disabled_mask;
    native_evaluate_count = 0;
    for (uint32_t frame = 0; frame < 3; ++frame) {
      const bool motion_enabled = frame == 1;
      addon::control_mask_motion_enabled = motion_enabled;
      Begin(context);
      addon::hooks_enabled = false;
      addon::vk::OnResetCommandList(&command_list);
      addon::hooks_enabled = true;
      const reshade::api::resource_usage color_before[] = {reshade::api::resource_usage::shader_resource};
      const reshade::api::resource_usage color_copy[] = {reshade::api::resource_usage::copy_source};
      const reshade::api::resource_usage output_before[] = {reshade::api::resource_usage::shader_resource};
      const reshade::api::resource_usage output_copy[] = {reshade::api::resource_usage::copy_dest};
      const reshade::api::resource_usage output_write[] = {reshade::api::resource_usage::unordered_access};
      command_list.barrier(1, &color, color_before, color_copy);
      command_list.barrier(1, &output, output_before, output_copy);
      command_list.copy_texture_region(color, 0, nullptr, output, 0, nullptr);
      command_list.barrier(1, &color, color_copy, color_before);
      command_list.barrier(1, &output, output_copy, output_write);

      native_real_evaluate = addon::vk::runtime.evaluate;
      Check(native_real_evaluate != nullptr, "production Vulkan Runtime exposes Feature 18 Evaluate");
      native_observed_mask_bound = false;
      native_observed_result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
      addon::vk::runtime.evaluate = ObserveNativeEvaluate;
      const auto second = addon::vk::ProcessNr(context.command_buffer, owner, &parameters,
                                              addon::vk::UpscaledExecutionInput(false));
      addon::vk::runtime.evaluate = native_real_evaluate;
      std::cout << "PUBLIC_SDK production Feature18 Evaluate frame=" << frame
                << " result=0x" << std::hex << static_cast<uint32_t>(native_observed_result)
                << std::dec << " decline=" << static_cast<int>(second) << std::endl;
      Check(second == renodx::addons::dlss5::NrDeclineReason::kCount,
            "production Vulkan Feature 18 Evaluate completes with ControlMask enabled");
      Check(NVSDK_NGX_SUCCEED(native_observed_result),
            "real Vulkan Runtime Feature 18 Evaluate returns success");
      Check(native_evaluate_count == frame + 1,
            "each production Vulkan frame performs exactly one real Feature 18 Evaluate");
      const auto& workset = addon::vk::features.at(owner).worksets.front();
      Check(native_observed_mask_bound,
            "real Vulkan Runtime Evaluate receives a ControlMask resource");
      Check(native_observed_mask.Resource.ImageViewInfo.Image
                == vk_test::NativeHandle<VkImage>(workset.scratch[0].images[addon::vk::kControlMask].handle),
            "real Vulkan Runtime receives the generated production mask image");

      const reshade::api::resource mask_resource = workset.scratch[0].images[addon::vk::kControlMask];
      const reshade::api::resource_usage mask_before[] = {reshade::api::resource_usage::unordered_access};
      const reshade::api::resource_usage mask_copy[] = {reshade::api::resource_usage::copy_source};
      command_list.barrier(1, &mask_resource, mask_before, mask_copy);
      const VkBufferImageCopy mask_region{0, 0, 0,
          {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, 0, 0, 0, {width, height, 1}};
      context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
          context.command_buffer, vk_test::NativeHandle<VkImage>(mask_resource.handle),
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, mask_readback.buffer, 1, &mask_region);
      // Restore layouts so the completed recording can also be replayed as-is.
      command_list.barrier(1, &mask_resource, mask_copy, mask_before);
      command_list.barrier(1, &output, output_write, output_before);
      SubmitAndWait(context);
      void* mapped = nullptr;
      vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                           context.device, mask_readback.memory, 0, mask_readback.size, 0, &mapped),
                       "map native production mask");
      const auto* pixels = static_cast<const uint8_t*>(mapped);
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const size_t index = (y * width + x) * 4;
          // At 8 pixels/frame motion keep is 0.5; at 16 it is 0. Depth keep is 1/0.5/0.
          int expected_red = (y < 32 ? 191 : (y < 56 ? 96 : 0));
          if (motion_enabled) {
            expected_red = (x < width / 2 && y < 56 ? 96 : 0);
          }
          Check(std::abs(static_cast<int>(pixels[index]) - expected_red) <= 1,
                "native production motion/depth R uses parsed subrect/scales and strongest protection");
          Check(pixels[index + 1] == 64
                    && std::abs(static_cast<int>(pixels[index + 2]) - 128) <= 1
                    && pixels[index + 3] == 255,
                "native production motion attenuation preserves configured G/B and opaque A");
        }
      }
      if (frame == 0) {
        disabled_mask.assign(pixels, pixels + mask_readback.size);
      } else if (frame == 2) {
        Check(std::memcmp(disabled_mask.data(), pixels, disabled_mask.size()) == 0,
              "disabling motion attenuation exactly restores the depth/manual mask with unchanged nonzero motion");
      }
      context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, mask_readback.memory);
      if (frame == 0) {
        SubmitRecordedAndWait(context);
      }
      Check(!addon::vk::RecordedUseComplete(workset.use_id),
            "completed production Vulkan recording remains live while replayable");
      Begin(context);
      addon::vk::OnResetCommandList(&command_list);
      Check(addon::vk::RecordedUseComplete(workset.use_id),
            "production reset retires the replayed workset use");
      std::cout << "NATIVE_GPU+NATIVE_NGX motion frame=" << frame
                << " enabled=" << motion_enabled << " scale=(-2,0.5) subrect=(2,4,960,540)"
                   " R/G/B/A readback passed\n";
    }
    cleanup();
    Check(addon::get_module_filename_iat == nullptr,
          "public Vulkan SDK cleanup leaves the caller identity IAT untouched");
    std::cout << "PASS NATIVE_GPU+NATIVE_NGX: production Vulkan Feature 18 Create/Evaluate consumed"
                 " depth/motion ControlMask through OFF/ON/OFF, replayed the completed command buffer,"
                 " and completed reset/RGBA readback\n";
  } catch (...) {
    cleanup();
    throw;
  }
}

#include "sr_runtime_vk_cases.hpp"
#endif  // NR_NEXUS_TEST_NATIVE_NGX

void RunProductionMaskDispatchMock() {
  vk_test::VulkanContext context;
  vk_test::Device device(&context);
  vk_test::CommandList command_list(&context, &device);
  constexpr uint32_t width = 16;
  constexpr uint32_t height = 16;
  constexpr uint32_t depth_base_x = 3;
  constexpr uint32_t depth_base_y = 6;
  constexpr uint32_t depth_width = 8;
  constexpr uint32_t depth_height = 8;
  constexpr uint32_t estimated_depth_base_y = 1;
  constexpr uint32_t estimated_depth_height = 4;
  constexpr uint32_t plane_base_y = 14;
  constexpr uint32_t plane_height = 2;

  reshade::api::resource depth{};
  reshade::api::resource motion{};
  reshade::api::resource mask{};
  reshade::api::resource_view depth_view{};
  reshade::api::resource_view motion_view{};
  reshade::api::resource_view mask_view{};
  const auto usages = reshade::api::resource_usage::shader_resource
                      | reshade::api::resource_usage::unordered_access
                      | reshade::api::resource_usage::copy_dest
                      | reshade::api::resource_usage::copy_source;
  Check(device.create_resource({16, 16, 1, 1, reshade::api::format::r32_float, 1,
                                reshade::api::memory_heap::gpu_only, usages},
                               nullptr, reshade::api::resource_usage::undefined, &depth),
        "create depth image");
  Check(device.create_resource({width, height, 1, 1, reshade::api::format::r8g8b8a8_unorm, 1,
                                reshade::api::memory_heap::gpu_only, usages},
                               nullptr, reshade::api::resource_usage::undefined, &mask),
        "create RGBA8 mask image");
  Check(device.create_resource({16, 16, 1, 1, reshade::api::format::r32g32_float, 1,
                                reshade::api::memory_heap::gpu_only, usages},
                               nullptr, reshade::api::resource_usage::undefined, &motion),
        "create motion image");
  Check(device.create_resource_view(depth, reshade::api::resource_usage::undefined,
                                    reshade::api::resource_view_desc(reshade::api::format::r32_float),
                                    &depth_view),
        "create depth image view");
  Check(device.create_resource_view(motion, reshade::api::resource_usage::undefined,
                                    reshade::api::resource_view_desc(reshade::api::format::r32g32_float),
                                    &motion_view),
        "create motion image view");
  Check(device.create_resource_view(mask, reshade::api::resource_usage::undefined,
                                    reshade::api::resource_view_desc(reshade::api::format::r8g8b8a8_unorm),
                                    &mask_view),
        "create mask image view");
  Check(addon::vk::EnsureControlMaskPipeline(&device), "create production ControlMask pipeline");

  std::array<float, 16 * 16> depths{};
  for (uint32_t y = 0; y < depth_height; ++y) {
    for (uint32_t x = 0; x < depth_width; ++x) {
      depths[(depth_base_y + y) * 16 + depth_base_x + x] =
          x < 2 ? 0.5f : (x < 5 ? 0.8f : 1.0f);
    }
  }
  // Use a disjoint visible rect from the same backing texture as native depth.
  for (uint32_t y = 0; y < estimated_depth_height; ++y) {
    for (uint32_t x = 0; x < depth_width; ++x) {
      depths[(estimated_depth_base_y + y) * 16 + depth_base_x + x] = (x < depth_width / 2 ? 0.20f : 0.28f);
    }
  }
  for (uint32_t y = 0; y < plane_height; ++y) {
    std::fill_n(depths.begin() + (plane_base_y + y) * 16 + depth_base_x, depth_width, 0.5f);
  }
  Buffer upload = CreateHostBuffer(context, sizeof(depths), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  Buffer readback = CreateHostBuffer(context, width * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  void* mapped = nullptr;
  vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                       context.device, upload.memory, 0, upload.size, 0, &mapped),
                   "map depth upload");
  std::memcpy(mapped, depths.data(), sizeof(depths));
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, upload.memory);

  Begin(context);
  addon::vk::OnResetCommandList(&command_list);
  Check(addon::vk::command_lists.at(context.command_buffer).list == &command_list,
        "the host's first recording event maps the actual native command buffer");
  Check(renodx::addons::dlss5::detour_guard::Classify(addon::vk::recording_hook_records[0]) == renodx::addons::dlss5::detour_guard::Head::kOurs
            && renodx::addons::dlss5::detour_guard::Classify(addon::vk::recording_hook_records[1]) == renodx::addons::dlss5::detour_guard::Head::kOurs,
        "native Begin and Reset entries actually forward through the production observers");
  const reshade::api::resource depth_resource[] = {depth};
  const reshade::api::resource_usage depth_before[] = {reshade::api::resource_usage::undefined};
  const reshade::api::resource_usage depth_copy[] = {reshade::api::resource_usage::copy_dest};
  command_list.barrier(1, depth_resource, depth_before, depth_copy);
  const VkBufferImageCopy upload_region{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, 0, 0, 0, {16, 16, 1}};
  context.DeviceProc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(
      context.command_buffer, upload.buffer, vk_test::NativeHandle<VkImage>(depth.handle),
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload_region);
  const reshade::api::resource_usage depth_after[] = {reshade::api::resource_usage::shader_resource};
  command_list.barrier(1, depth_resource, depth_copy, depth_after);
  std::array<float, 16 * 16 * 2> vectors{};
  for (uint32_t y = 0; y < depth_height; ++y) {
    for (uint32_t x = 0; x < depth_width; ++x) {
      vectors[((depth_base_y + y) * 16 + depth_base_x + x) * 2] =
          (x == 0 ? 16.f : (x == 2 ? 9.f : (x == 3 ? std::numeric_limits<float>::quiet_NaN() : 0.f)));
    }
  }
  auto motion_upload = CreateHostBuffer(context, sizeof(vectors), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                       context.device, motion_upload.memory, 0, motion_upload.size, 0, &mapped),
                   "map motion upload");
  std::memcpy(mapped, vectors.data(), sizeof(vectors));
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, motion_upload.memory);
  const reshade::api::resource motion_resource[] = {motion};
  command_list.barrier(1, motion_resource, depth_before, depth_copy);
  context.DeviceProc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(
      context.command_buffer, motion_upload.buffer, vk_test::NativeHandle<VkImage>(motion.handle),
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload_region);
  command_list.barrier(1, motion_resource, depth_copy, depth_after);
  const reshade::api::resource mask_resource[] = {mask};
  const reshade::api::resource_usage mask_before[] = {reshade::api::resource_usage::undefined};
  const reshade::api::resource_usage mask_write[] = {reshade::api::resource_usage::unordered_access};
  command_list.barrier(1, mask_resource, mask_before, mask_write);

  const auto depth_vk = MakeImageResource(vk_test::NativeHandle<VkImage>(depth.handle),
                                          vk_test::NativeHandle<VkImageView>(depth_view.handle), 16, 16, VK_FORMAT_R32_SFLOAT, false);
  const addon::vk::ControlMaskConstants constants{
      width, height, addon::kControlMaskDepthFar, width / 2, height / 2,
      0.75f, 0.25f, 0.5f, depth_base_x, depth_base_y, depth_width, depth_height,
      0, 0.7f, 0.9f, 0};
  const auto motion_vk = MakeImageResource(vk_test::NativeHandle<VkImage>(motion.handle),
                                           vk_test::NativeHandle<VkImageView>(motion_view.handle), 16, 16, VK_FORMAT_R32G32_SFLOAT, false);
  addon::vk::RecordControlMaskDispatch(&command_list, &depth_vk, &motion_vk, depth_view, motion_view,
                                       mask_view, constants);
  const reshade::api::resource_usage mask_read[] = {reshade::api::resource_usage::shader_resource};
  command_list.barrier(1, mask_resource, mask_write, mask_read);
  const reshade::api::resource_usage mask_copy[] = {reshade::api::resource_usage::copy_source};
  command_list.barrier(1, mask_resource, mask_read, mask_copy);
  const VkBufferImageCopy read_region{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, 0, 0, 0, {width, height, 1}};
  context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
      context.command_buffer, vk_test::NativeHandle<VkImage>(mask.handle),
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &read_region);

  renodx::addons::dlss5::bridge::OwnedParameters parameters;
  addon::vk::SetControlMaskParameters(&parameters, nullptr, 0, 0, 0);
  auto mask_resource_vk = addon::vk::ImageResource(mask_view, mask, width, height, false,
                                                   VK_FORMAT_R8G8B8A8_UNORM);
  addon::vk::SetControlMaskParameters(&parameters, &mask_resource_vk, width, height, 3);
  void* bound = nullptr;
  Check(NVSDK_NGX_SUCCEED(parameters.Get("DLSSNR.ControlMask", &bound)) && bound == &mask_resource_vk,
        "production parameter block binds generated Vulkan image to Feature 18 Evaluate");
  Check(addon::GetUInt(&parameters, "DLSSNR.ControlMaskSubrectWidth") == width
            && addon::GetUInt(&parameters, "DLSSNR.ControlMaskSubrectHeight") == height
            && addon::GetUInt(&parameters, "DLSSNR.MaskBlendMode") == 3,
        "production parameter block carries full mask subrect and blend mode");

  constexpr uint64_t use_id = 0xC0A71001;
  addon::vk::TrackRecordedUse(&command_list, use_id);
  Check(!addon::vk::RecordedUseComplete(use_id), "recorded mask use remains live before GPU submission");
  SubmitAndWait(context);
  Check(!addon::vk::RecordedUseComplete(use_id),
        "completed Vulkan submission remains replayable until command-buffer reset");

  vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                       context.device, readback.memory, 0, readback.size, 0, &mapped),
                   "map mask readback");
  const auto* pixels = static_cast<const uint8_t*>(mapped);
  const auto channel = [&](uint32_t x, uint32_t y, uint32_t c) {
    return pixels[(y * width + x) * 4 + c];
  };
  Check(channel(0, 0, 0) >= 190 && channel(0, 0, 0) <= 192,
        "production Vulkan shader preserves configured near-depth red weight");
  Check(channel(6, 0, 0) > 90 && channel(6, 0, 0) < 100,
        "production Vulkan shader produces the soft depth-far transition");
  Check(channel(14, 0, 0) == 0, "production Vulkan shader fades far-depth red weight to zero");
  if (channel(6, 0, 1) != 64 || channel(6, 0, 2) < 127 || channel(6, 0, 2) > 128
      || channel(6, 0, 3) != 255) {
    throw std::runtime_error("production Vulkan mask G/B/A readback was "
                             + std::to_string(channel(6, 0, 1)) + "/" + std::to_string(channel(6, 0, 2))
                             + "/" + std::to_string(channel(6, 0, 3)));
  }
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, readback.memory);

  SubmitRecordedAndWait(context);
  Check(!addon::vk::RecordedUseComplete(use_id),
        "replayed production Vulkan mask use remains live until reset");
  Begin(context);
  addon::vk::OnResetCommandList(&command_list);
  Check(addon::vk::RecordedUseComplete(use_id),
        "production reset retirement releases completed mask use");
  Check(addon::vk::EnsureControlMaskPipeline(&device, true), "create production estimated-depth ControlMask pipeline");
  const auto read_mask_dispatch = [&](const addon::vk::ControlMaskConstants& values,
                                       reshade::api::resource depth_range = {},
                                       reshade::api::resource_view depth_range_view = {}) {
    const reshade::api::resource_usage previous_mask[] = {reshade::api::resource_usage::copy_source};
    command_list.barrier(1, mask_resource, previous_mask, mask_write);
    addon::vk::RecordControlMaskDispatch(&command_list, &depth_vk, &motion_vk,
                                         depth_view, motion_view, mask_view, values, depth_range, depth_range_view);
    command_list.barrier(1, mask_resource, mask_write, mask_copy);
    context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
        context.command_buffer, vk_test::NativeHandle<VkImage>(mask.handle),
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &read_region);
    SubmitAndWait(context);
    vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                         context.device, readback.memory, 0, readback.size, 0, &mapped),
                     "map mask dispatch readback");
    return static_cast<const uint8_t*>(mapped);
  };
  auto estimated_constants = constants;
  estimated_constants.depth_base_y = estimated_depth_base_y;
  estimated_constants.depth_height = estimated_depth_height;
  estimated_constants.depth_encoding = 2u;
  estimated_constants.depth_near = addon::ControlMaskDepthRangePosition(addon::kControlMaskDepthNearDefault);
  estimated_constants.depth_far = addon::ControlMaskDepthRangePosition(addon::kControlMaskDepthFarDefault);
  estimated_constants.depth_range_pass = 2u;
  estimated_constants.packed_depth_view = addon::ControlMaskDepthFrame{
      .view = {depth_base_x, estimated_depth_base_y, depth_width, estimated_depth_height}}.PackedView();

  enum class DepthArm { NONE, NATIVE, ESTIMATED_WITHOUT_PROFILE };
  std::array<uint8_t, width * height * 4> rgb_motion_output{};
  addon::vk::ControlMaskConstants rgb_motion_constants{};
  for (const auto arm : {DepthArm::NONE, DepthArm::NATIVE, DepthArm::ESTIMATED_WITHOUT_PROFILE}) {
    auto motion_constants = (arm == DepthArm::ESTIMATED_WITHOUT_PROFILE ? estimated_constants : constants);
    motion_constants.mode = (arm == DepthArm::NONE ? addon::kControlMaskRgb : addon::kControlMaskDepthFar);
    const bool combine_depth = arm == DepthArm::NATIVE;
    motion_constants.motion_enabled = 1;
    motion_constants.motion_base_x = depth_base_x;
    motion_constants.motion_base_y = depth_base_y;
    motion_constants.motion_width = depth_width;
    motion_constants.motion_height = depth_height;
    motion_constants.motion_scale_x = -1.f;
    motion_constants.motion_scale_y = 1.f;
    motion_constants.motion_start = 2.f;
    motion_constants.motion_end = 16.f;
    const auto* motion_pixels = read_mask_dispatch(motion_constants);
    Check(motion_pixels[0] == 0 && std::abs(static_cast<int>(motion_pixels[2 * 4]) - 191) <= 1
              && std::abs(static_cast<int>(motion_pixels[4 * 4]) - 96) <= 1
              && std::abs(static_cast<int>(motion_pixels[6 * 4]) - (combine_depth ? 96 : 191)) <= 1,
          "Vulkan motion subrect, negative scale, midpoint and invalid-vector fallback match the completed shader output");
    Check(motion_pixels[1] == 64 && std::abs(static_cast<int>(motion_pixels[2]) - 128) <= 1
              && motion_pixels[3] == 255 && (!combine_depth || motion_pixels[14 * 4] == 0),
          "Vulkan combines strongest R protection while preserving G/B/A");
    if (arm == DepthArm::NONE) {
      rgb_motion_constants = motion_constants;
      std::memcpy(rgb_motion_output.data(), motion_pixels, rgb_motion_output.size());
    } else if (arm == DepthArm::ESTIMATED_WITHOUT_PROFILE) {
      Check(std::memcmp(rgb_motion_output.data(), motion_pixels, rgb_motion_output.size()) == 0,
            "missing estimated-depth profile falls back to actual unmodified RGB and motion mask pixels");
    }
    context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, readback.memory);
    Begin(context);
    addon::vk::OnResetCommandList(&command_list);
  }

  reshade::api::resource depth_range{};
  reshade::api::resource_view depth_range_view{};
  Check(device.create_resource({2, 1, 1, 1, reshade::api::format::r32_float, 1,
                                 reshade::api::memory_heap::gpu_only, usages},
                                nullptr, reshade::api::resource_usage::undefined, &depth_range),
        "create real Vulkan estimated-depth range image");
  Check(device.create_resource_view(depth_range, reshade::api::resource_usage::undefined,
                                     reshade::api::resource_view_desc(reshade::api::format::r32_float),
                                     &depth_range_view),
        "create real Vulkan estimated-depth range view");
  command_list.barrier(1, &depth_range, mask_before, mask_write);
  const auto* estimated_pixels = read_mask_dispatch(estimated_constants, depth_range, depth_range_view);
  const uint32_t far_red = estimated_pixels[0];
  const uint32_t near_red = estimated_pixels[(width - 1) * 4];
  Check(far_red == 0 && near_red >= 190 && near_red <= 192,
        "same-source Vulkan profile dispatch keeps higher inverse depth and attenuates lower inverse depth");
  for (const uint32_t x : {0u, width - 1}) {
    Check(estimated_pixels[x * 4 + 1] == 64 && estimated_pixels[x * 4 + 2] >= 127
              && estimated_pixels[x * 4 + 2] <= 128 && estimated_pixels[x * 4 + 3] == 255,
          "Vulkan estimated-depth rule preserves G/B/A");
  }
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, readback.memory);
  std::cout << "VULKAN_ESTIMATED_DEPTH evidence=NATIVE_GPU+MOCK real_profile=1"
            << " near_red=" << near_red << " far_red=" << far_red << '\n';

  auto depth_motion_constants = rgb_motion_constants;
  depth_motion_constants.mode = addon::kControlMaskDepthFar;
  depth_motion_constants.depth_encoding = estimated_constants.depth_encoding;
  depth_motion_constants.depth_near = estimated_constants.depth_near;
  depth_motion_constants.depth_far = estimated_constants.depth_far;
  depth_motion_constants.depth_range_pass = 1u;
  auto plane_constants = depth_motion_constants;
  plane_constants.depth_base_y = plane_base_y;
  plane_constants.depth_height = plane_height;
  plane_constants.packed_depth_view = addon::ControlMaskDepthFrame{
      .view = {depth_base_x, plane_base_y, depth_width, plane_height}}.PackedView();
  Begin(context);
  addon::vk::OnResetCommandList(&command_list);
  const auto* plane_pixels = read_mask_dispatch(plane_constants, depth_range, depth_range_view);
  Check(std::memcmp(rgb_motion_output.data(), plane_pixels, rgb_motion_output.size()) == 0,
        "Vulkan GPU-selected flat depth preserves the complete RGB and motion mask");
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, readback.memory);

  depth_motion_constants.depth_base_y = estimated_depth_base_y;
  depth_motion_constants.depth_height = estimated_depth_height;
  depth_motion_constants.packed_depth_view = estimated_constants.packed_depth_view;
  Begin(context);
  addon::vk::OnResetCommandList(&command_list);
  const auto* recovered_pixels = read_mask_dispatch(depth_motion_constants, depth_range, depth_range_view);
  Check(recovered_pixels[6 * 4] == 0 && rgb_motion_output[6 * 4] > 0 && recovered_pixels[(width - 1) * 4] == 191,
        "Vulkan varied depth recovers its red attenuation after the flat frame");
  for (size_t offset = 0; offset < rgb_motion_output.size(); offset += 4) {
    Check(std::memcmp(rgb_motion_output.data() + offset + 1, recovered_pixels + offset + 1, 3) == 0,
          "Vulkan depth recovery preserves green, blue and alpha");
  }
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, readback.memory);
  std::cout << "PASS Vulkan bound plane preserves RGB and motion while depth falls back and recovers\n";

  constexpr uint64_t discarded_use = 0xC0A71002;
  Begin(context);
  addon::vk::OnResetCommandList(&command_list);
  addon::vk::TrackRecordedUse(&command_list, discarded_use);
  Check(!addon::vk::RecordedUseComplete(discarded_use), "unsubmitted recording retains its mask use");
  Begin(context);
  addon::vk::OnResetCommandList(&command_list);
  Check(addon::vk::RecordedUseComplete(discarded_use), "discarded recording retires mask use on reset");

  const auto* source =
      reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0xC0A71003});
  constexpr uint64_t retired_source_use = 0xC0A71004;
  {
    auto& feature = addon::vk::features[source];
    feature.device = &device;
    feature.id = addon::kFeatureDlss;
    feature.worksets.push_back({});
    feature.worksets.back().scratch[0].images[addon::vk::kControlMask] = mask;
    feature.worksets.back().scratch[0].views[addon::vk::kControlMask] = mask_view;
    feature.worksets.back().use_id = retired_source_use;
  }
  const reshade::api::resource_usage previous_mask[] = {
      reshade::api::resource_usage::copy_source};
  command_list.barrier(1, mask_resource, previous_mask, mask_write);
  addon::vk::TrackRecordedUse(&command_list, retired_source_use);
  addon::vk::RecordControlMaskDispatch(&command_list, &depth_vk, &motion_vk,
                                       depth_view, motion_view, mask_view,
                                       constants);
  command_list.barrier(1, mask_resource, mask_write, mask_copy);
  context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
      context.command_buffer, vk_test::NativeHandle<VkImage>(mask.handle),
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &read_region);
  addon::vk::slot_real[0].release = reinterpret_cast<void*>(
      +[](NVSDK_NGX_Handle*) { return NVSDK_NGX_Result_Success; });
  Check(addon::vk::HookedRelease<0>(const_cast<NVSDK_NGX_Handle*>(source)) == NVSDK_NGX_Result_Success && !addon::vk::features.contains(source) && addon::vk::released_features.size() == 1 && device.NativeImage(mask) != VK_NULL_HANDLE,
        "source Release keeps the actual replayable Vulkan mask image alive");
  SubmitAndWait(context);
  SubmitRecordedAndWait(context);
  vk_test::Require(
      context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
          context.device, readback.memory, 0, readback.size, 0, &mapped),
      "map retired source replay");
  const auto* retired_pixels = static_cast<const uint8_t*>(mapped);
  Check(retired_pixels[0] == 191 && retired_pixels[1] == 64 && std::abs(static_cast<int>(retired_pixels[2]) - 128) <= 1 && retired_pixels[3] == 255,
        "the released source's old executable recording still produces its "
        "actual shader pixels");
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device,
                                                         readback.memory);
  Check(addon::vk::released_features.size() == 1 && !addon::vk::RecordedUseComplete(retired_source_use),
        "completed replay is still executable and cannot free the retired "
        "source");
  vk_test::Require(context.DeviceProc<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(
                       context.command_buffer, 0),
                   "native entry vkResetCommandBuffer");
  VkCommandBufferBeginInfo next_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  vk_test::Require(context.DeviceProc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(
                       context.command_buffer, &next_info),
                   "native entry vkBeginCommandBuffer");
  Check(addon::vk::released_features.empty() && addon::vk::RecordedUseComplete(retired_source_use) && device.NativeImage(mask) == VK_NULL_HANDLE,
        "a successful real native reset retires the released source without "
        "another Evaluate or Present");
  mask = {};
  mask_view = {};
  std::cout << "VULKAN_SOURCE_REPLAY evidence=NATIVE_GPU+MOCK source_closed=1 "
               "completed_replay=retained"
               " rgba=actual native_entry=detoured native_reset=success retired=drained\n";

  DestroyBuffer(context, &upload);
  DestroyBuffer(context, &motion_upload);
  DestroyBuffer(context, &readback);
  device.destroy_resource_view(mask_view);
  device.destroy_resource_view(depth_view);
  device.destroy_resource_view(motion_view);
  device.destroy_resource(mask);
  device.destroy_resource(depth);
  device.destroy_resource(motion);
  device.destroy_resource_view(depth_range_view);
  device.destroy_resource(depth_range);
  addon::vk::DestroyControlMaskPipeline(&device, &addon::vk::estimated_control_mask_pipeline);
  addon::vk::DestroyControlMaskPipeline(&device, &addon::vk::native_control_mask_pipeline);
  std::cout << "PASS NATIVE_GPU+MOCK: production Vulkan ControlMask pipeline, native and estimated depth subrect,"
               " absent estimated profile fallback, Evaluate binding, submission replay, and reset/discard retirement\n";
}

struct RecoveryEvaluate {
  const NVSDK_NGX_Handle* handle;
  int reset;
  bool operator==(const RecoveryEvaluate&) const = default;
};

struct RecoveryMock {
  vk_test::VulkanContext* context;
  vk_test::CommandList* command_list;
  VkImage game_output;
  VkBuffer readback;
  VkDeviceSize marker_offset;
  std::array<uint64_t, 16> handle_tokens{};
  std::array<NVSDK_NGX_Parameter*, 16> create_parameters{};
  const char* borrowed_create_key = nullptr;
  size_t creates = 0;
  std::vector<NVSDK_NGX_Handle*> releases;
  std::vector<RecoveryEvaluate> evaluates;
  const NVSDK_NGX_Handle* fail_handle = nullptr;
  capability::Size last_grid;
  capability::Size output_grid;
  capability::Size mask_grid;
  NVSDK_NGX_ImageViewInfo_VK mask_image{};
  float present_test_red = -1.f;
  struct SpatialEvaluation {
    std::array<NVSDK_NGX_ImageViewInfo_VK, 4> images{};
    float scale_x = 0.f;
    float scale_y = 0.f;
    float jitter_x = 0.f;
    float jitter_y = 0.f;
    bool has_jitter = false;
  };
  SpatialEvaluation spatial;
  struct GridObservation {
    capability::Size input;
    capability::Size output;
    capability::Size mask;
    NVSDK_NGX_ImageViewInfo_VK mask_image;
    std::array<NVSDK_NGX_ImageViewInfo_VK, 4> images;
  };
  std::array<GridObservation, addon::kMaxNrPasses> grids{};
  bool observe_spatial = false;

  NVSDK_NGX_Handle* Handle(size_t index) {
    return reinterpret_cast<NVSDK_NGX_Handle*>(&handle_tokens.at(index));
  }
};

constexpr uint32_t kFaultMarker = 0xBAD00002;
RecoveryMock* recovery_mock = nullptr;

NVSDK_NGX_Result NVSDK_CONV CreateRecoveryFeature(
    VkDevice device, VkCommandBuffer command_buffer, NVSDK_NGX_Feature feature,
    NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** handle) {
  auto& mock = *recovery_mock;
  if (device != mock.context->device || command_buffer != mock.context->command_buffer
      || feature != addon::kFeatureDlssNr || parameters == nullptr || mock.creates == mock.handle_tokens.size()) {
    return NVSDK_NGX_Result_FAIL_InvalidParameter;
  }
  for (const char* key : {"DLSSNR.Color", "DLSSNR.Output", "DLSSNR.MVec", "DLSSNR.Depth"}) {
    void* borrowed = nullptr;
    parameters->Get(key, &borrowed);
    if (borrowed != nullptr) {
      mock.borrowed_create_key = key;
    }
  }
  mock.create_parameters[mock.creates] = parameters;
  *handle = mock.Handle(mock.creates++);
  return NVSDK_NGX_Result_Success;
}

NVSDK_NGX_Result NVSDK_CONV EvaluateRecoveryFeature(
    VkCommandBuffer command_buffer, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback) {
  auto& mock = *recovery_mock;
  void* output = nullptr;
  const_cast<NVSDK_NGX_Parameter*>(parameters)->Get("DLSSNR.Output", &output);
  const auto* neural = static_cast<const NVSDK_NGX_Resource_VK*>(output);
  if (command_buffer != mock.context->command_buffer || neural == nullptr || !neural->ReadWrite
      || neural->Resource.ImageViewInfo.Image == mock.game_output
      || std::find(mock.releases.begin(), mock.releases.end(), handle) != mock.releases.end()) {
    return NVSDK_NGX_Result_FAIL_InvalidParameter;
  }
  if (mock.observe_spatial) {
    constexpr std::array keys{"DLSSNR.Color", "DLSSNR.Output", "DLSSNR.MVec", "DLSSNR.Depth"};
    mock.spatial = {};
    for (size_t index = 0; index < keys.size(); ++index) {
      void* value = nullptr;
      const_cast<NVSDK_NGX_Parameter*>(parameters)->Get(keys[index], &value);
      const auto* resource = static_cast<const NVSDK_NGX_Resource_VK*>(value);
      if (resource == nullptr || resource->Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW) {
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
      }
      mock.spatial.images[index] = resource->Resource.ImageViewInfo;
    }
    if (!addon::GetFloatIfPresent(parameters, "DLSSNR.MVecScaleX", mock.spatial.scale_x)
        || !addon::GetFloatIfPresent(parameters, "DLSSNR.MVecScaleY", mock.spatial.scale_y)) {
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    }
    mock.spatial.has_jitter = addon::GetFloatIfPresent(parameters, "DLSSNR.JitterOffsetX", mock.spatial.jitter_x)
        && addon::GetFloatIfPresent(parameters, "DLSSNR.JitterOffsetY", mock.spatial.jitter_y);
  }
  mock.evaluates.push_back({handle, addon::GetInt(parameters, "DLSSNR.Reset", -1)});
  mock.last_grid = {.width = addon::GetUInt(parameters, "DLSSNR.InputWidth"),
                    .height = addon::GetUInt(parameters, "DLSSNR.InputHeight")};
  mock.output_grid = {.width = addon::GetUInt(parameters, "DLSSNR.OutputWidth"),
                      .height = addon::GetUInt(parameters, "DLSSNR.OutputHeight")};
  mock.mask_grid = {.width = addon::GetUInt(parameters, "DLSSNR.ControlMaskSubrectWidth"),
                    .height = addon::GetUInt(parameters, "DLSSNR.ControlMaskSubrectHeight")};
  void* mask = nullptr;
  const_cast<NVSDK_NGX_Parameter*>(parameters)->Get("DLSSNR.ControlMask", &mask);
  mock.mask_image = mask != nullptr ? static_cast<const NVSDK_NGX_Resource_VK*>(mask)->Resource.ImageViewInfo
                                    : NVSDK_NGX_ImageViewInfo_VK{};
  if (mock.observe_spatial) {
    mock.grids.at(mock.evaluates.size() - 1) = {
        .input = mock.last_grid, .output = mock.output_grid, .mask = mock.mask_grid,
        .mask_image = mock.mask_image, .images = mock.spatial.images};
  }
  using reshade::api::resource_usage;
  const reshade::api::resource image{vk_test::ApiHandle(neural->Resource.ImageViewInfo.Image)};
  const reshade::api::resource_view view{vk_test::ApiHandle(neural->Resource.ImageViewInfo.ImageView)};
  const auto storage = resource_usage::unordered_access;
  const auto copy_dest = resource_usage::copy_dest;
  const float red = (mock.present_test_red >= 0.f ? mock.present_test_red : (handle == mock.Handle(2) ? 0.875f : 0.625f));
  const float color[] = {red, 0.25f, 0.125f, 1.f};
  mock.command_list->barrier(1, &image, &storage, &copy_dest);
  mock.command_list->clear_unordered_access_view_float(view, color, 0, nullptr);
  mock.command_list->barrier(1, &image, &copy_dest, &storage);
  if (handle == mock.fail_handle) {
    mock.context->DeviceProc<PFN_vkCmdFillBuffer>("vkCmdFillBuffer")(
        command_buffer, mock.readback, mock.marker_offset, sizeof(kFaultMarker), kFaultMarker);
    return NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
  }
  return NVSDK_NGX_Result_Success;
}

NVSDK_NGX_Result NVSDK_CONV ReleaseRecoveryFeature(NVSDK_NGX_Handle* handle) {
  recovery_mock->releases.push_back(handle);
  return NVSDK_NGX_Result_Success;
}

struct PresentGuideFault {
  PFN_vkQueueSubmit next;
  VkQueue queue;
  VkCommandBuffer commands;
  VkFence fence;
  uint32_t hits = 0;
};

thread_local PresentGuideFault* guide_return_fault = nullptr;

VKAPI_ATTR VkResult VKAPI_CALL RejectGuideReturn(
    VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
  auto& fault = *guide_return_fault;
  if (queue == fault.queue && fence == fault.fence && count == 1 && submits[0].commandBufferCount == 1
      && submits[0].pCommandBuffers[0] == fault.commands) {
    ++fault.hits;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
  return fault.next(queue, count, submits, fence);
}

struct PresentImmediateQueue final : reshade::api::command_queue {
  vk_test::VulkanContext* context;
  vk_test::CommandList* list;
  mutable uint32_t flushes = 0;

  PresentImmediateQueue(vk_test::VulkanContext* context, vk_test::CommandList* list) : context(context), list(list) {}
  uint64_t get_native() const override { return vk_test::ApiHandle(context->queue); }
  void get_private_data(const uint8_t guid[16], uint64_t* data) const override { list->get_private_data(guid, data); }
  void set_private_data(const uint8_t guid[16], uint64_t data) override { list->set_private_data(guid, data); }
  reshade::api::device* get_device() override { return list->get_device(); }
  reshade::api::command_queue_type get_type() const override { return reshade::api::command_queue_type::graphics; }
  reshade::api::command_list* get_immediate_command_list() override { return list; }
  void wait_idle() const override {
    vk_test::Require(context->DeviceProc<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(context->queue), "Present owner retire");
  }
  void flush_immediate_command_list() const override {
    vk_test::Require(context->DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(context->command_buffer),
                     "end host Present commands");
    const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
        .pCommandBuffers = &context->command_buffer};
    vk_test::Require(addon::vk::HookedNativeSubmit<0>(context->queue, 1, &submit, VK_NULL_HANDLE),
                     "production native host Present submission");
    wait_idle();
    ++flushes;
  }
  void begin_debug_event(const char*, const float[4]) override {}
  void end_debug_event() override {}
  void insert_debug_marker(const char*, const float[4]) override {}
  bool wait(reshade::api::fence, uint64_t) override { return false; }
  bool signal(reshade::api::fence, uint64_t) override { return false; }
  uint64_t get_timestamp_frequency() const override { return 0; }
};

uint64_t RunPresentFxMarker(VkColorSpaceKHR space, bool bgr10 = false) {
  using namespace reshade::api;
  namespace backend = renodx::addons::dlss5::temporal_backend;
  const bool linear = space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
  const bool pq = space == VK_COLOR_SPACE_HDR10_ST2084_EXT;
  const auto native_format = (linear ? VK_FORMAT_R16G16B16A16_SFLOAT
      : bgr10 ? VK_FORMAT_A2R10G10B10_UNORM_PACK32
      : pq ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R8G8B8A8_UNORM);
  const auto target_format = addon::vk::PresentViewFormat(native_format);
  vk_test::VulkanContext context(true, {}, {.graphics = true});
  vk_test::Device device(&context);
  vk_test::CommandList list(&context, &device);
  PresentImmediateQueue queue(&context, &list);
  VkPhysicalDeviceProperties gpu{};
  context.InstanceProc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(context.physical, &gpu);
  std::cout << "Vulkan Present FX GPU=" << gpu.deviceName << " driver=0x" << std::hex << gpu.driverVersion << std::dec
            << " queue_family=" << context.queue_family << " format="
            << (linear ? "scRGB" : pq ? (bgr10 ? "HDR10 BGR10" : "HDR10") : bgr10 ? "SDR BT709 BGR10" : "RGBA8_UNORM")
            << " host=mock NGX=mock\n";
  struct Host final : OutputRuntimeFixture, swapchain {
    Host() : OutputRuntimeFixture(false) {}
    bool marker_enabled = true;
    effect_technique marker{37};
    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(this); }
    void get_private_data(const uint8_t[16], uint64_t*) const override {}
    void set_private_data(const uint8_t[16], uint64_t) override {}
    reshade::api::device* get_device() override { return bound_queue->get_device(); }
    void* get_hwnd() const override { return nullptr; }
    resource get_back_buffer(uint32_t index) override { return buffers.at(index); }
    uint32_t get_back_buffer_count() const override { return 1; }
    uint32_t get_current_back_buffer_index() const override { return 0; }
    bool check_color_space_support(color_space) const override { return true; }
    color_space declared = color_space::srgb;
    color_space get_color_space() const override { return declared; }
    bool get_effects_state() const override { return true; }
    effect_technique find_technique(const char* effect, const char* name) override {
      return effect && name && std::string_view(effect) == "NR Nexus.fx" && std::string_view(name) == "NRNexus_Present"
          ? marker : effect_technique{};
    }
    bool get_technique_state(effect_technique candidate) const override {
      return candidate.handle == marker.handle && marker_enabled;
    }
  } host;
  host.bound_queue = &queue;
  host.declared = (linear ? color_space::scrgb : pq ? color_space::hdr10_pq : color_space::srgb);
  constexpr VkExtent2D extent{32, 24};
  const auto sampled = resource_usage::shader_resource;
  const auto clear = resource_usage::copy_dest;
  const auto attachment = resource_usage::render_target;
  const auto copy = resource_usage::copy_source;
  auto& image = host.buffers[0];
  resource_view rtv{};
  Check(device.create_resource({extent.width, extent.height, 1, 1, target_format, 1,
            memory_heap::gpu_only, attachment | copy | clear | sampled}, nullptr, resource_usage::undefined, &image)
            && device.create_resource_view(image, attachment, resource_view_desc(target_format), &rtv),
        "create Vulkan marker target");
  auto wsi = std::make_shared<addon::vk::NativeWsiDevice>();
  wsi->dispatch.submit = context.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit");
  addon::vk::native_wsi_queues.emplace(context.queue, wsi);
  RecoveryMock mock{.context = &context, .command_list = &list, .game_output = device.NativeImage(image)};
  recovery_mock = &mock;
  auto owner = std::make_shared<addon::vk::PresentWindow>();
  owner->device = {.instance = context.instance, .physical = context.physical, .device = context.device,
      .instance_proc = context.InstanceProc<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"),
      .device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr"),
      .game_queue = context.queue, .queue_family = context.queue_family};
  owner->identity = {context.device, vk_test::NativeHandle<VkSwapchainKHR>(host.get_native()), 1};
  owner->module = std::make_shared<backend::client::Module>();
  // A proxy can return its offscreen image to shader-read without a display.
  owner->proxy = &host;
  owner->sdk.destroy = +[](void*) noexcept {};
  owner->extent = extent;
  owner->format = native_format;
  owner->color_space = space;
  owner->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  owner->nr_capable = true;
  // Exercise FG intake on the proxy without initializing a real generator.
  owner->estimator_unavailable = true;
  auto& slot = owner->images.emplace_back();
  slot.image = mock.game_output;
  const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  vk_test::Require(context.DeviceProc<PFN_vkCreateSemaphore>("vkCreateSemaphore")(
      context.device, &semaphore, nullptr, &slot.delivered), "create WSI delivery semaphore");
  addon::hooks_enabled = false;
  addon::enabled = true;
  addon::stack_passes = 2;
  addon::hook_point = addon::kHookPresent;
  addon::nr_follow_input_res = false;
  addon::nr_resolution_scale = .75f;
  mock.observe_spatial = true;
  addon::present_guides = 1u;  // The legacy value cannot reject a color-only frame.
  addon::temporal_guide_estimation_enabled = true;
  addon::control_mask_enabled = false;
  addon::look_mode = false;
  addon::vk::extension_state = 1;
  addon::vk::runtime = {.create = CreateRecoveryFeature, .evaluate = EvaluateRecoveryFeature,
      .release = ReleaseRecoveryFeature, .shutdown = [](VkDevice) { return NVSDK_NGX_Result_Success; },
      .device = context.device};
  addon::live_effect_runtimes.push_back(&host);
  addon::effect_runtime_generations.emplace(&host, 1);

  float scene[]{.10f, .30f, .55f, 1.f};
  if (linear || pq) {
    addon::source_encoding = 0;
    addon::linear_unit_nits = 0.f;
    addon::codec_mode = 2;
    addon::present_white_nits = 200.f;
    addon::hdr_brightness_protection = 1.f;
    mock.present_test_red = .25f;
    std::fill_n(scene, 3, linear ? .5f : 429.f / 1023.f);  // 40 nits.
  }
  const size_t pixel_bytes = (linear ? 8 : 4);
  auto pixel = CreateHostBuffer(context, 2 * pixel_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  void* rgba = nullptr;
  vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
      context.device, pixel.memory, 0, pixel.size, 0, &rgba), "map Vulkan marker sample");
  enum class Mode {
    DEFAULT, MARKER, STALE_IMPORT, UNSUBMITTED_IMPORT, ACQUIRE_CHANGED, RUNTIME_REPLACED, DISABLED_DURING_RELOAD
  };
  const auto render = [&](Mode mode, bool request_fg = false) {
    const bool marker = mode != Mode::DEFAULT;
    const bool stale = mode == Mode::ACQUIRE_CHANGED || mode == Mode::RUNTIME_REPLACED;
    addon::independent_fg_enabled = request_fg;
    host.marker_enabled = marker;
    mock.evaluates.clear();
    const auto before = queue.flushes;
    const auto prior = (slot.acquire_id == 0 ? resource_usage::undefined : sampled);
    addon::vk::HostPresentScope scope{.queue = context.queue};
    scope.targets.push_back({.owner = owner, .acquire = ++slot.acquire_id});
    auto& frame = scope.targets.front().frame;
    addon::vk::host_present_scope = &scope;
    Begin(context);
    addon::vk::OnResetCommandList(&list);
    list.barrier(1, &image, &prior, &clear);
    list.clear_unordered_access_view_float(rtv, scene, 0, nullptr);
    list.barrier(1, &image, &clear, &sampled);
    addon::vk::OnPresentBeforeEffects(&queue, &host, nullptr, nullptr, 0, nullptr);
    Check(frame.fg_requested == request_fg, "proxy observed the selected FG request");
    Check(frame.source.color == slot.image && frame.pending_nr.has_value() == marker,
          "only an enabled marker defers the current acquired image");
    if (marker) {
      Check(queue.flushes == before && mock.evaluates.empty(), "no NR before the marker");
      if (mode == Mode::STALE_IMPORT || mode == Mode::UNSUBMITTED_IMPORT) {
        // Offer valid image handles but no matching submission. The marker
        // must still edit the acquired color without reporting native reads.
        Check(owner->neutral_motion && owner->plane_depth, "warmup created the private Vulkan constants");
        auto& stale_import = frame.guides;
        stale_import.native_motion = true;
        stale_import.native_depth = true;
        stale_import.depth.source = backend::vulkan::DepthSource::NATIVE;
        stale_import.motion_source = backend::MotionSourceDx12::NATIVE;
        stale_import.guides_submitted = mode == Mode::STALE_IMPORT;
        stale_import.guides = {.motion = device.NativeImage(owner->neutral_motion->image),
            .motion_view = vk_test::NativeHandle<VkImageView>(owner->neutral_motion->view.handle),
            .depth = device.NativeImage(owner->plane_depth->image),
            .depth_view = vk_test::NativeHandle<VkImageView>(owner->plane_depth->view.handle),
            .extent = extent, .motion_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .depth_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .source_epoch = frame.source.source_epoch,
            .source_sequence = frame.source.source_sequence - (mode == Mode::STALE_IMPORT ? 1u : 0u),
            .motion_ready = true, .depth_ready = true};
      }
      list.barrier(1, &image, &sampled, &attachment);
      const auto previous = host.marker;
      ++host.marker.handle;
      host.marker_enabled = mode != Mode::DISABLED_DURING_RELOAD;
      addon::vk::OnPresentBeginEffects(&host, &list, rtv, {});
      if (host.marker_enabled) {
        addon::vk::OnPresentTechnique(&host, previous, &list, rtv, {});
        addon::vk::OnPresentTechnique(&host, host.marker, &list, {1}, {});
        Check(queue.flushes == before && frame.pending_nr.has_value(), "old technique and unrelated RTV leave marker intact");
      } else {
        Check(queue.flushes == before + 1, "disabled marker after reload falls back before the first effect");
      }
      if (mode == Mode::ACQUIRE_CHANGED) {
        ++slot.acquire_id;
      } else if (mode == Mode::RUNTIME_REPLACED) {
        ++addon::effect_runtime_generations.at(&host);
      }
    }
    addon::vk::OnPresentTechnique(&host, host.marker, &list, rtv, {});
    addon::vk::OnPresentTechnique(&host, host.marker, &list, rtv, {});
    addon::vk::host_present_scope = nullptr;
    Check(queue.flushes == before + (stale ? 0 : 1) && frame.nr_edited == !mock.evaluates.empty(),
          "one submission per matching acquisition and no deferred write during warmup or after acquire change");
    Check(frame.source.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, "FG retains its original source layout");
    Check(owner->native_motion_read == 0 && owner->native_depth_read == 0 && owner->nr_guide_mask == 0,
          "stale and unsubmitted imports never count as current native reads");
    if (!stale) {
      Begin(context);
    }
    const auto current = (marker ? attachment : sampled);
    list.barrier(1, &image, &current, &copy);
    const VkBufferImageCopy first{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {1, 1, 1}};
    auto last = first;
    last.bufferOffset = pixel_bytes;
    last.imageOffset = {static_cast<int32_t>(extent.width - 1), static_cast<int32_t>(extent.height - 1), 0};
    const VkBufferImageCopy regions[]{first, last};
    context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
        slot.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, pixel.buffer, 2, regions);
    list.barrier(1, &image, &copy, &sampled);
    SubmitAndWait(context);
    uint64_t sample = 0;
    std::memcpy(&sample, rgba, pixel_bytes);
    Check(std::memcmp(rgba, static_cast<const uint8_t*>(rgba) + pixel_bytes, pixel_bytes) == 0,
          "Vulkan marker uniform edit covers both corners of the full output");
    if (!mock.evaluates.empty()) {
      const capability::Size expected{24, 18};
      Check(mock.last_grid == expected && mock.output_grid == expected,
            "Vulkan Present evaluates 75 percent input and output grids");
      for (size_t index = 0; index < 2; ++index) {
        const auto& model_image = mock.spatial.images[index];
        const auto desc = device.get_resource_desc({vk_test::ApiHandle(model_image.Image)});
        Check(model_image.Width == expected.width && model_image.Height == expected.height
                  && desc.texture.width == expected.width && desc.texture.height == expected.height,
              "Vulkan Present proxy and neural images use the actual reduced grid");
      }
      const auto desc = device.get_resource_desc(image);
      Check(desc.texture.width == extent.width && desc.texture.height == extent.height,
            "Vulkan Present retains the original full output image size");
    }
    return std::pair{mock.evaluates.size(), sample};
  };
  const auto original = render(Mode::MARKER);
  Check(original.first == 0, "first Vulkan model creation leaves the marker target unchanged");
  auto mature = render(Mode::MARKER);
  for (uint32_t i = 0; i < 3 && mature.first != 2; ++i) {
    mature = render(Mode::MARKER);
  }
  Check(mature.first == 2 && mature.second != original.second, "two Present passes write actual marker pixels");
  if (space == VK_COLOR_SPACE_BT709_NONLINEAR_EXT) {
    Check(addon::vk::features.at(owner->nr_key).worksets.front().hdr_mode == 0,
          "ten-bit BT.709 video codes remain SDR through Present NR");
  }
  Check(render(Mode::STALE_IMPORT) == mature, "a previous frame's import preserves the color-only result");
  Check(render(Mode::UNSUBMITTED_IMPORT) == mature, "an unsubmitted current import preserves the color-only result");
  Check(render(Mode::ACQUIRE_CHANGED) == original, "acquisition change cancels the deferred write");
  Check(render(Mode::RUNTIME_REPLACED) == original, "runtime replacement cancels the deferred write");
  Check(render(Mode::DISABLED_DURING_RELOAD) == mature, "reload fallback returns the same corrected pixel");
  Check(render(Mode::DEFAULT) == mature, "disabled marker restores default pre-effects NR");
  Check(render(Mode::MARKER, true) == mature && render(Mode::DEFAULT, true) == mature,
        "FG request preserves the marker and default NR results");
  if (linear || pq) {
    // A stale acquisition gives the unprocessed packed pixel through the same
    // clear and copy. Use the declared color space, with no manual linear unit.
    const auto& units = addon::vk::features.at(owner->nr_key).worksets.front().units;
    Check(units.absolute && units.unit_nits == (linear ? 80.f : 10000.f)
              && addon::V6EncodingConstant(units) == (linear ? 1u : 4u),
          "Present Auto forwards the declared scRGB unit or HDR10 primaries to the real codec");
    std::fill_n(scene, 3, linear ? 5.f : 668.f / 1023.f);  // Approximately 400 nits.
    const auto highlight = render(Mode::ACQUIRE_CHANGED);
    const auto kept = render(Mode::DEFAULT);
    addon::hdr_brightness_protection = 0.f;
    const auto edited = render(Mode::MARKER, true);
    addon::hdr_brightness_protection = 1.f;
    Check(highlight.first == 0 && kept.first == 2 && kept.second == highlight.second
              && edited.first == 2 && edited.second != kept.second && render(Mode::MARKER, true) == kept,
          "Vulkan Present protects the full HDR highlight with both passes active and permits edits at zero protection");
    std::cout << "Vulkan Present HDR Auto " << (linear ? "scRGB" : "HDR10") << " passes=2 source=" << std::hex
              << highlight.second << " protected=" << kept.second << " off=" << edited.second << std::dec << '\n';
  }
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, pixel.memory);
  DestroyBuffer(context, &pixel);
  addon::effect_runtime_generations.erase(&host);
  addon::live_effect_runtimes.clear();
  addon::vk::ForgetCommandList(&list);
  addon::vk::native_wsi_queues.erase(context.queue);
  owner.reset();
  {
    renodx::addons::dlss5::RuntimeLock lock(addon::runtime_mutex);
    addon::vk::ShutdownNr(context.device);
    addon::vk::OnDestroyGameDevice();
  }
  recovery_mock = nullptr;
  device.destroy_resource_view(rtv);
  device.destroy_resource(image);
  std::cout << "PASS Vulkan Present FX evidence=NATIVE_GPU+MOCK marker=2 default=2 stale=0 duplicate=0 fg_request=off,on"
            << " scene_rgba=" << std::hex << original.second << " corrected_rgba=" << mature.second << std::dec << '\n';
  return mature.second;
}

void CheckAttachmentOutputIsolation(const addon::vk::PresentWindow& window) {
  namespace owner = addon::vk;
  using renodx::addons::dlss5::temporal_backend::vulkan::Window;

  owner::PresentSlot slot;
  slot.acquire_id = 11;
  auto sr = std::make_shared<owner::PresentNativeRecording>();
  sr->acquire = slot.acquire_id;
  sr->intermediate = true;
  sr->sr_success = true;
  sr->proof = std::make_shared<owner::GuideSubmitProof>();
  slot.native_guides.push_back(sr);
  owner::PresentWindow display;
  display.device = window.device;
  display.module = std::make_shared<renodx::addons::dlss5::temporal_backend::client::Module>();
  display.dlaa_color = true;
  display.dlaa_queue_flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
  Check(!owner::AttachmentDepthConsumers(display, slot, {.sr = true}).Any(),
        "a device requiring restart has no Present SR depth demand");
  display.dlaa_device = renodx::addons::dlss5::temporal::vulkan::DlaaDeviceAvailability::READY;
  display.dlaa_color = false;
  Check(!owner::AttachmentDepthConsumers(display, slot, {.sr = true}).Any(),
        "an unsupported output cannot consume an SR depth copy");
  display.dlaa_color = true;
  Check(owner::AttachmentDepthConsumers(display, slot, {.sr = true}).sr,
        "an unsubmitted game SR cannot stop attachment demand");
  sr->proof->latest.store(1);
  bool exact = false;
  Check(owner::HasSubmittedSr(slot) && !owner::SubmittedPresentGuides(slot, exact).depth.buffer
            && !owner::AttachmentDepthConsumers(display, slot, {.sr = true}).Any(),
        "a real submitted game SR vetoes SR-only attachment demand even without a depth snapshot");
  Check(owner::AttachmentDepthConsumers(window, slot, {.nr = true, .sr = true}).nr,
        "the same successful SDK output does not remove the independent NR depth reader");
  sr->acquire = slot.acquire_id - 1;
  Check(owner::AttachmentDepthConsumers(display, slot, {.sr = true}).sr,
        "the preceding acquisition cannot veto the current Present SR reader");

  {
    const auto commands = vk_test::NativeHandle<VkCommandBuffer>(0xA011u);
    const auto other = vk_test::NativeHandle<VkQueue>(0xA012u);
    const auto queue = window.device.game_queue;
    auto binding = std::make_shared<owner::PresentWindow>();
    binding->device = window.device;
    owner::PresentSlot* reserved = nullptr;
    auto* copy = owner::TrackSrWrite({binding, &slot}, nullptr, commands, VK_NULL_HANDLE, false, &reserved);
    Check(copy && reserved == &slot, "reserved an attachment copy for the current acquisition");
    copy->acquire = slot.acquire_id;
    copy->discovery_generation = scene::Generation();
    copy->guides.depth.buffer = vk_test::NativeHandle<VkBuffer>(0xA013u);
    owner::guide_submissions.Submitted(queue, commands);
    Check(owner::SubmittedPresentGuides(slot, exact).depth.buffer, "the intended queue submitted the attachment");
    owner::guide_submissions.Submitted(other, commands);
    Check(!owner::SubmittedPresentGuides(slot, exact).depth.buffer, "a later write by another queue replaces the snapshot");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(copy->proof->dev_foreign_attachment.load(), "the observer distinguishes a foreign submission from no submit");
#endif
    owner::guide_submissions.Submitted(queue, commands);
    Check(owner::SubmittedPresentGuides(slot, exact).depth.buffer, "a fresh expected-queue write owns the buffer again");
    owner::guide_submissions.Retire(commands);
  }

  for (const bool same_size : {false, true}) {
    const auto device = window.device.device;
    const Window a{device, vk_test::NativeHandle<VkSwapchainKHR>(0x910001u), 0xAC1001u};
    const Window b{device, vk_test::NativeHandle<VkSwapchainKHR>(0x910002u), 0xAC1002u};
    constexpr VkExtent2D a_size{1920, 1080};
    const VkExtent2D b_size = (same_size ? a_size : VkExtent2D{1920, 1200});
    const auto key_a = std::pair{device, a.generation};
    const auto key_b = std::pair{device, b.generation};
    const owner::AttachmentDepthUse use{.key = 42, .extent = b_size, .draws = 130, .clear = 0.f};
    auto accepted = std::make_shared<owner::GuideSubmitProof>();
    accepted->latest.store(2);
    owner::ArmAttachmentDepthFrame(a, a_size, true, true);
    owner::AdvanceAttachmentDepthFrame(b, b_size, 1, true, false);
    {
      std::scoped_lock lock(owner::attachment_depth_mutex);
      Check(owner::attachment_depth_windows.at(key_a).census.Covers(a_size)
                && owner::attachment_depth_windows.at(key_b).census.Covers(b_size),
            "same-device Present alternation preserves both registered extents");
      owner::attachment_depth_windows.at(key_b).pending.push_back({use, accepted, 2});
    }
    owner::AdvanceAttachmentDepthFrame(a, a_size, 2, true, true);
    {
      std::scoped_lock lock(owner::attachment_depth_mutex);
      Check(!owner::attachment_depth_windows.at(key_a).census.Ready()
                && owner::attachment_depth_windows.at(key_b).pending.size() == 1,
            "accepted SDK D on A keeps B's current submitted attachment work");
    }
    owner::AdvanceAttachmentDepthFrame(b, b_size, 2, true, false);
    {
      std::scoped_lock lock(owner::attachment_depth_mutex);
      auto& state = owner::attachment_depth_windows.at(key_b);
      const auto chosen = state.census.End(use);
      Check(state.pending.empty() && chosen.wanted && chosen.reversed.value_or(false),
            "B learns its real attachment while A is fed by the SDK");
      const owner::AttachmentDepthUse future{.key = 43, .extent = b_size, .draws = 400, .clear = 1.f};
      state.pending.push_back({future, accepted, 4});
    }
    owner::AdvanceAttachmentDepthFrame(b, b_size, 3, true, false);
    owner::AdvanceAttachmentDepthFrame(a, a_size, 3, false, false);
    {
      std::scoped_lock lock(owner::attachment_depth_mutex);
      const auto& state = owner::attachment_depth_windows.at(key_b);
      Check(!owner::attachment_depth_windows.contains(key_a) && state.pending.size() == 1 && state.pending[0].acquire == 4,
            "retiring A's demand and completing B's prior acquisition preserve B's later work");
    }
    owner::AdvanceAttachmentDepthFrame(a, a_size, 4, true, false);
    {
      std::scoped_lock lock(owner::attachment_depth_mutex);
      Check(owner::attachment_depth_windows.at(key_a).census.Ready(),
            "ending a no-consumer SDK veto starts observation without a new SDK-depth holdoff");
    }
    owner::ForgetAttachmentDepthWindow(a);
    owner::ForgetAttachmentDepthWindow(b);
  }
}

// The offscreen harness dispatches the production observers explicitly. The
// entry points behind them, the render pass, all draws and submission are native.
struct ClassicAttachmentPass {
  vk_test::VulkanContext& context;
  VkExtent2D extent;
  VkImageView view = VK_NULL_HANDLE;
  VkRenderPass pass = VK_NULL_HANDLE, load_pass = VK_NULL_HANDLE;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  VkShaderModule module = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  PFN_vkCmdBeginRenderPass begin_pass = nullptr;
  PFN_vkCmdEndRenderPass end_pass = nullptr;
  bool wired = false;

  ClassicAttachmentPass(vk_test::VulkanContext& gpu, VkExtent2D size) : context(gpu), extent(size) {}
  ClassicAttachmentPass(const ClassicAttachmentPass&) = delete;
  ClassicAttachmentPass& operator=(const ClassicAttachmentPass&) = delete;

  void Create(const std::shared_ptr<addon::vk::NativeWsiDevice>& owner, VkImage image,
              VkFormat format, VkImageSubresourceRange range) {
    const auto device = context.device;
    const auto properties = context.InstanceProc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
    uint32_t count = 0;
    properties(context.physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    properties(context.physical, &count, families.data());
    constexpr float priority = 1.f;
    const VkDeviceQueueCreateInfo queue{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = context.queue_family, .queueCount = 1, .pQueuePriorities = &priority};
    renodx::addons::dlss5::temporal::vulkan::DeviceCreation creation(
        VkDeviceCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue});
    addon::vk::VulkanOutput{}.Reserve(creation, families);
    Check(creation.game_family == context.queue_family && creation.queues.front().queueCount == 1
              && creation.acquire_index == UINT32_MAX && creation.present_index == UINT32_MAX,
          "an ordinary Vulkan output reserves neither private queue");
    {
      std::unique_lock lock(addon::vk::native_wsi_mutex);
      Check(addon::vk::native_wsi_hooks.empty() && addon::vk::native_wsi_devices.emplace(device, owner).second,
            "isolated Vulkan callback dispatch");
      wired = true;
      owner->dispatch.device = device;
      owner->dispatch.game_queue = context.queue;
      owner->dispatch.device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
      owner->dispatch.queue_family = creation.game_family;
      owner->dispatch.acquire_index = creation.acquire_index;
      owner->other.clear();
      // Use the production installation path and real driver functions.
      // Only the detour is replaced by explicit invocation of its callback.
      addon::vk::InstallNativeRenderPassEntries(*owner, [&](const char* name, void* original, bool* observed) -> void* {
        if (!original) return nullptr;
        auto entry = std::make_unique<addon::vk::NativeWsiHook>();
        entry->name = name;
        entry->original = original;
        entry->callback = addon::vk::NativeWsiCallback(name, 0, std::make_index_sequence<addon::vk::MAX_NATIVE_WSI_IMPLEMENTATIONS>{});
        Check(entry->callback != nullptr, name);
        if (entry->name == "vkCmdBeginRenderPass") begin_pass = reinterpret_cast<PFN_vkCmdBeginRenderPass>(entry->callback);
        if (entry->name == "vkCmdEndRenderPass") end_pass = reinterpret_cast<PFN_vkCmdEndRenderPass>(entry->callback);
        addon::vk::native_wsi_hooks.push_back(std::move(entry));
        *observed = true;
        return original;
      });
      constexpr const char* classic[] = {
          "vkCreateRenderPass", "vkCreateRenderPass2", "vkCreateRenderPass2KHR", "vkDestroyRenderPass",
          "vkCreateFramebuffer", "vkDestroyFramebuffer", "vkCreateImageView", "vkDestroyImageView",
          "vkCmdBeginRenderPass", "vkCmdBeginRenderPass2", "vkCmdBeginRenderPass2KHR",
          "vkCmdEndRenderPass", "vkCmdEndRenderPass2", "vkCmdEndRenderPass2KHR"};
      for (const auto* name : classic) {
        Check(owner->other.contains(name), name);
      }
      size_t expected = std::size(classic);
      addon::vk::InstallSceneEntries(device, [&](const char* name, bool) {
        Check(owner->other.contains(name), name);
        ++expected;
        return false;  // Inspect the registry without opening a second camera observer.
      });
      Check(begin_pass && end_pass && owner->other.size() == expected && !owner->native_depth_layout_observed
                && !owner->other.contains("vkCmdPipelineBarrier"),
            "ordinary WSI installs classic passes without the replacement layout hooks");
    }
    constexpr auto target = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkImageViewCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = range};
    vk_test::Require(addon::vk::HookedNativeCreateImageView<0>(device, &info, nullptr, &view), "depth target view");
    VkAttachmentDescription depth{.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = target};
    const VkAttachmentReference reference{0, target};
    const VkSubpassDescription subpass{.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .pDepthStencilAttachment = &reference};
    const VkRenderPassCreateInfo render{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &depth, .subpassCount = 1, .pSubpasses = &subpass};
    vk_test::Require(addon::vk::HookedNativeCreateRenderPass<0>(device, &render, nullptr, &pass), "classic depth pass");
    if (format == VK_FORMAT_D24_UNORM_S8_UINT) {
      depth.initialLayout = target;
      depth.loadOp = depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      vk_test::Require(addon::vk::HookedNativeCreateRenderPass<0>(device, &render, nullptr, &load_pass), "load cleared depth");
    }
    const VkFramebufferCreateInfo frame{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass,
        .attachmentCount = 1, .pAttachments = &view, .width = extent.width, .height = extent.height, .layers = 1};
    vk_test::Require(addon::vk::HookedNativeCreateFramebuffer<0>(device, &frame, nullptr, &framebuffer), "depth framebuffer");

    const auto& words = addon::vk::DlaaVertexShader;
    const VkShaderModuleCreateInfo shader{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(words), .pCode = words.data()};
    vk_test::Require(context.DeviceProc<PFN_vkCreateShaderModule>("vkCreateShaderModule")(
        device, &shader, nullptr, &module), "fullscreen vertex shader");
    const VkPipelineLayoutCreateInfo empty{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    vk_test::Require(context.DeviceProc<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout")(
        device, &empty, nullptr, &layout), "depth pipeline layout");
    const VkPipelineShaderStageCreateInfo stage{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = module, .pName = "main"};
    const VkPipelineVertexInputStateCreateInfo vertices{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo assembly{.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    // The shader emits z=0. Map that to a value distinct from both the clear and the direct-copy fixture.
    const VkViewport viewport{0.f, 0.f, float(extent.width), float(extent.height), .25f, 1.f};
    const VkRect2D area{.extent = extent};
    const VkPipelineViewportStateCreateInfo screen{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &area};
    const VkPipelineRasterizationStateCreateInfo raster{.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.f};
    const VkPipelineMultisampleStateCreateInfo samples{.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineDepthStencilStateCreateInfo test{.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL};
    const VkPipelineColorBlendStateCreateInfo blend{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkGraphicsPipelineCreateInfo graphics{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 1, .pStages = &stage, .pVertexInputState = &vertices, .pInputAssemblyState = &assembly,
        .pViewportState = &screen, .pRasterizationState = &raster, .pMultisampleState = &samples,
        .pDepthStencilState = &test, .pColorBlendState = &blend, .layout = layout, .renderPass = pass};
    vk_test::Require(context.DeviceProc<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines")(
        device, VK_NULL_HANDLE, 1, &graphics, nullptr, &pipeline), "depth-only graphics pipeline");
  }

  void Draw(vk_test::CommandList& list, uint32_t stencil, bool learn, bool split) const {
    // Learn the target with no usable direction. On the next frame only
    // the CLEAR pass establishes the direction for the LOAD pass.
    const VkClearValue clear{.depthStencil = {learn ? .5f : 0.f, stencil}};
    VkRenderPassBeginInfo begin{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass,
        .framebuffer = framebuffer, .renderArea = {.extent = extent}, .clearValueCount = 1, .pClearValues = &clear};
    const auto commands = context.command_buffer;
    begin_pass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
    if (split) {
      end_pass(commands);
      constexpr auto tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      const VkMemoryBarrier ready{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
      context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(commands, tests, tests, 0,
          1, &ready, 0, nullptr, 0, nullptr);
      begin.renderPass = load_pass;
      begin_pass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
    }
    context.DeviceProc<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const auto draw = context.DeviceProc<PFN_vkCmdDraw>("vkCmdDraw");
    for (uint32_t i = 0; i < ::scene_feed::live_policy::kMinSceneDraws; ++i) {
      Check(!addon::vk::ObserveAttachmentDraw(&list, 3, 1, 0, 0), "observation leaves the application draw intact");
      draw(commands, 3, 1, 0, 0);
    }
    end_pass(commands);
  }

  ~ClassicAttachmentPass() {
    if (!wired) return;
    const auto device = context.device;
    if (pipeline) context.DeviceProc<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device, pipeline, nullptr);
    if (layout) context.DeviceProc<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout")(device, layout, nullptr);
    if (module) context.DeviceProc<PFN_vkDestroyShaderModule>("vkDestroyShaderModule")(device, module, nullptr);
    if (framebuffer) addon::vk::HookedNativeDestroyFramebuffer<0>(device, framebuffer, nullptr);
    if (load_pass) addon::vk::HookedNativeDestroyRenderPass<0>(device, load_pass, nullptr);
    if (pass) addon::vk::HookedNativeDestroyRenderPass<0>(device, pass, nullptr);
    if (view) addon::vk::HookedNativeDestroyImageView<0>(device, view, nullptr);
    addon::vk::camera_vk::Close(device);
    std::unique_lock lock(addon::vk::native_wsi_mutex);
    addon::vk::native_wsi_devices.erase(device);
    addon::vk::native_wsi_hooks.clear();
  }
};

void RunPresentGuideReturnFailure(const wchar_t* module_path) {
  using namespace reshade::api;
  using namespace renodx::addons::dlss5;
  namespace backend = temporal_backend;
  namespace vk = backend::vulkan;
  using ModuleHandle = std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>;
  const ModuleHandle module(LoadLibraryExW(module_path, nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32), FreeLibrary);
  Check(module != nullptr, "load fixed production Vulkan guide producer");
  const auto symbol = [&](const char* name) { return GetProcAddress(module.get(), name); };
  const vk::EstimatorApi api{
      .create = reinterpret_cast<backend::CreateDx12Fn>(symbol("NexusTemporalCreateDx12")),
      .record = reinterpret_cast<backend::RecordDx12Fn>(symbol("NexusTemporalRecordDx12")),
      .commit = reinterpret_cast<backend::CommitDx12Fn>(symbol("NexusTemporalCommitDx12")),
      .destroy = reinterpret_cast<backend::DestroyDx12Fn>(symbol("NexusTemporalDestroyDx12")),
      .record_motion_source = reinterpret_cast<backend::RecordWithMotionSourceDx12Fn>(
          symbol("NexusTemporalRecordWithMotionSourceDx12")),
      .record_shared_guides = reinterpret_cast<backend::RecordSharedGuidesDx12Fn>(
          symbol("NexusTemporalRecordResolvedGuidesDx12")),
      .create_native_guides = reinterpret_cast<backend::CreateDx12Fn>(symbol("NexusTemporalCreateNativeGuidesDx12")),
      .record_native_guides = reinterpret_cast<backend::RecordWithMotionSourceDx12Fn>(
          symbol("NexusTemporalRecordNativeGuidesDx12"))};
  vk_test::VulkanContext context(true, {}, {.graphics = true});
  vk_test::Device device(&context);
  vk_test::CommandList list(&context, &device);
  PresentImmediateQueue queue(&context, &list);
  constexpr VkExtent2D extent{32, 24};  // 32 RG32F texels match the 256-byte D3D12 plane pitch.
  constexpr size_t color_bytes = extent.width * extent.height * 4;
  using Texture = addon::vk::PresentTexture;
  Texture source_color(&device, extent, format::r8g8b8a8_unorm, true);
  Texture imported_motion(&device, extent, format::r16g16_float, false);
  Texture imported_depth(&device, extent, format::r16_float, false);
  Texture game_motion(&device, extent, format::r32g32_float, false);
  Texture game_depth(&device, extent, format::r32_float, false);
  constexpr VkExtent2D sheet{extent.width + 4, extent.height + 8};
  Texture intermediate(&device, sheet, format::r8g8b8a8_unorm, true);
  Buffer output = CreateHostBuffer(context, color_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  auto map = context.DeviceProc<PFN_vkMapMemory>("vkMapMemory");
  void* output_bytes_cpu = nullptr;
  vk_test::Require(map(context.device, output.memory, 0, output.size, 0, &output_bytes_cpu), "map final color");

  auto owner = std::make_shared<addon::vk::NativeWsiDevice>();
  owner->dispatch.submit = context.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit");
  addon::vk::native_wsi_queues.emplace(context.queue, owner);
  RecoveryMock mock{.context = &context, .command_list = &list, .game_output = device.NativeImage(source_color.image)};
  recovery_mock = &mock;
  auto active = std::make_shared<addon::vk::PresentWindow>();
  auto& window = *active;
  window.identity = {context.device, vk_test::NativeHandle<VkSwapchainKHR>(uintptr_t{0xF18005}), 1};
  window.nr_capable = true;
  auto& acquired = window.images.emplace_back();
  acquired.image = mock.game_output;
  window.device = {.instance = context.instance, .physical = context.physical, .device = context.device,
      .instance_proc = context.InstanceProc<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"),
      .device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr"),
      .game_queue = context.queue, .queue_family = context.queue_family};
  // No WSI surface is needed: the owned offscreen image has the same shader-readable
  // layout as a proxy color. The proxy identifier is never passed to a real SDK.
  window.proxy = &window;
  window.sdk.destroy = +[](void*) noexcept {};
  window.extent = extent;
  window.format = VK_FORMAT_R8G8B8A8_UNORM;
  window.targets = {.motion = device.NativeImage(imported_motion.image),
      .motion_view = vk_test::NativeHandle<VkImageView>(imported_motion.view.handle),
      .depth = device.NativeImage(imported_depth.image),
      .depth_view = vk_test::NativeHandle<VkImageView>(imported_depth.view.handle), .extent = extent};
  const auto assets = std::filesystem::path(module_path).parent_path();
  window.estimator = std::make_unique<vk::Estimator>(window.device, api, context.queue, extent, window.format,
      backend::Shader{__temporal_guides.data(), __temporal_guides.size()}, assets.c_str(),
      nullptr, nullptr, backend::AmdAnalysisSettings{}, backend::AnalysisExtent{}, false);
  addon::hooks_enabled = false;
  addon::enabled = true;
  addon::stack_passes = 1;
  addon::nr_follow_input_res = false;
  addon::nr_resolution_scale = 1.f;
  addon::control_mask_enabled = false;
  addon::look_mode = true;
  addon::look_accumulation_mode = 1;
  addon::vk::extension_state = 1;
  addon::vk::runtime = {.create = CreateRecoveryFeature, .evaluate = EvaluateRecoveryFeature,
      .release = ReleaseRecoveryFeature, .shutdown = [](VkDevice) { return NVSDK_NGX_Result_Success; },
      .device = context.device};
  const stage_plan::Plan plan = stage_plan::Build({.pass_count = 1, .hook_point = addon::kHookPresent});
  addon::hook_point = addon::kHookPresent;
  addon::temporal_vulkan_present_ready = true;
  sr::enabled = false;
  renodx::addons::dlss5::scene_feed::SetEnabled(false);
  auto game_output = addon::vk::ImageResource(intermediate.view, intermediate.image, sheet.width, sheet.height, true, window.format);
  auto game_mv = addon::vk::ImageResource(game_motion.view, game_motion.image, extent.width, extent.height, false, VK_FORMAT_R32G32_SFLOAT);
  auto game_z = addon::vk::ImageResource(game_depth.view, game_depth.image, extent.width, extent.height, false, VK_FORMAT_R32_SFLOAT);
  bridge::OwnedParameters parameters;
  game_mv.Resource.ImageViewInfo.SubresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
  game_z.Resource.ImageViewInfo.SubresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
  parameters.Set(NVSDK_NGX_Parameter_Output, &game_output);
  parameters.Set(NVSDK_NGX_Parameter_MotionVectors, &game_mv);
  parameters.Set(NVSDK_NGX_Parameter_Depth, &game_z);
  // Keep the creation dimensions off the evaluation map. Both game fields
  // use padded 32x24 textures, with a 24x18 MV grid starting at (1, 2).
  constexpr VkExtent2D render{24, 18};
  bridge::OwnedParameters creation;
  creation.Set(NVSDK_NGX_Parameter_Width, render.width);
  creation.Set(NVSDK_NGX_Parameter_Height, render.height);
  creation.Set(NVSDK_NGX_Parameter_OutWidth, extent.width);
  creation.Set(NVSDK_NGX_Parameter_OutHeight, extent.height);
  creation.Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 1);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 2u);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, 4u);
  creation.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, static_cast<int>(NVSDK_NGX_DLSS_Feature_Flags_MVLowRes));
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, 1u);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, 2u);
  NVSDK_NGX_Handle* feature = nullptr;
  Check(addon::vk::CreateBody(addon::vk::kCreate1, context.device, context.command_buffer,
            addon::kFeatureDlss, &creation, &feature, [&] {
              feature = reinterpret_cast<NVSDK_NGX_Handle*>(&context);
              return NVSDK_NGX_Result_Success;
            }) == NVSDK_NGX_Result_Success, "register the game SR producer");
  const auto& contract = addon::vk::features.at(feature).ngx;
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 5u);
  Check(!addon::vk::GameSrOutputExtent(game_output.Resource.ImageViewInfo, &parameters, contract).width,
        "an out-of-bounds SDK region cannot own the output");
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 2u);
  const auto begin = [&] {
    Begin(context);
    addon::vk::guide_submissions.Retire(context.command_buffer);
    addon::vk::OnResetCommandList(&list);
  };
  const auto clear = resource_usage::copy_dest;
  const auto sampled = resource_usage::shader_resource;
  const auto copy = resource_usage::copy_source;
  constexpr float original[4]{.551f, .222f, .101f, .76f};
  uint64_t frame_id = 0;

  // Prepare a game depth view in a different recording from the SR call.
  resource sdk_depth{};
  resource_view sdk_view{};
  Check(device.create_resource({extent.width, extent.height, 1, 1, format::d24_unorm_s8_uint, 1,
            memory_heap::gpu_only, resource_usage::depth_stencil | sampled | clear | copy},
            nullptr, resource_usage::undefined, &sdk_depth)
            && device.create_resource_view(sdk_depth, sampled, resource_view_desc(format::d24_unorm_s8_uint, 0, 1, 0, 1), &sdk_view),
        "create the game D24S8 sampled depth view");
  auto sdk_z = addon::vk::ImageResource(sdk_view, sdk_depth, extent.width, extent.height, false, VK_FORMAT_D24_UNORM_S8_UINT);
  auto& sdk_image = sdk_z.Resource.ImageViewInfo;
  sdk_image.SubresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
  constexpr VkImageSubresourceRange joint{VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
  const auto barrier = context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
  begin();
  VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = sdk_image.Image, .subresourceRange = joint};
  barrier(context.command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          0, 0, nullptr, 0, nullptr, 1, &transition);
  constexpr VkClearDepthStencilValue depth_value{.25f, 7};
  context.DeviceProc<PFN_vkCmdClearDepthStencilImage>("vkCmdClearDepthStencilImage")(
      context.command_buffer, sdk_image.Image, transition.newLayout, &depth_value, 1, &joint);
  transition.oldLayout = transition.newLayout;
  transition.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  transition.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  barrier(context.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
          0, 0, nullptr, 0, nullptr, 1, &transition);
  SubmitAndWait(context);
  bool use_sdk_depth = false;
  resource read_only_depth{};
  resource_view read_only_view{};
  Check(device.create_resource({extent.width, extent.height, 1, 1, format::r32_float, 1,
            memory_heap::gpu_only, sampled | clear}, nullptr, resource_usage::undefined, &read_only_depth)
            && device.create_resource_view(read_only_depth, sampled, resource_view_desc(format::r32_float), &read_only_view),
        "create a sampled SR depth image without transfer-source usage");
  auto sampled_z = addon::vk::ImageResource(read_only_view, read_only_depth, extent.width, extent.height, false, VK_FORMAT_R32_SFLOAT);
  namespace scene = renodx::addons::dlss5::scene_feed;
  resource attachment{};
  // Model the producer's selected end-of-pass event. The D24S8 image,
  // transitions, copy, submission and import are real; no game pass is inferred.
  const auto record_attachment = [&] {
    const auto image = device.NativeImage(attachment);
    VkImageMemoryBarrier attachment_transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image, .subresourceRange = joint};
    barrier(context.command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &attachment_transition);
    const VkClearDepthStencilValue value{.375f, 7};
    context.DeviceProc<PFN_vkCmdClearDepthStencilImage>("vkCmdClearDepthStencilImage")(
        context.command_buffer, image, attachment_transition.newLayout, &value, 1, &joint);
    attachment_transition.oldLayout = attachment_transition.newLayout;
    attachment_transition.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachment_transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    attachment_transition.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    barrier(context.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &attachment_transition);
    return addon::vk::RecordAttachmentDepth(context.command_buffer, image, VK_FORMAT_D24_UNORM_S8_UINT,
        joint, attachment_transition.newLayout, {.extent = extent}, true, 1);
  };
  // The R16 import leaves room in the RGBA staging buffer for the original S8 plane.
  constexpr VkDeviceSize stencil_offset = extent.width * extent.height * sizeof(uint16_t);
  const auto readback = [&](resource image, VkImage packed = VK_NULL_HANDLE) {
    begin();
    list.barrier(1, &image, &sampled, &copy);
    const VkBufferImageCopy region{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {extent.width, extent.height, 1}};
    context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
        device.NativeImage(image), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, output.buffer, 1, &region);
    list.barrier(1, &image, &copy, &sampled);
    if (packed) {
      // Start in the game's joint final layout after the production snapshot.
      // Use both aspects for barriers even when the framebuffer view named only depth.
      VkImageMemoryBarrier read{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = packed, .subresourceRange = joint};
      barrier(context.command_buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              0, 0, nullptr, 0, nullptr, 1, &read);
      const VkBufferImageCopy stencil{.bufferOffset = stencil_offset,
          .imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1}, .imageExtent = region.imageExtent};
      context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
          packed, read.newLayout, output.buffer, 1, &stencil);
      std::swap(read.oldLayout, read.newLayout);
      std::swap(read.srcAccessMask, read.dstAccessMask);
      barrier(context.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
              0, 0, nullptr, 0, nullptr, 1, &read);
    }
    const VkMemoryBarrier host{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(context.command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
    SubmitAndWait(context);
  };
  // Simulate successful WSI delivery after the offscreen color write.
  // Use the accepted guide source and the real output's demand, as at Present.
  const auto advance = [&](const vk::NativeGuides& guides) {
    const bool wanted = scene::Enabled()
        && addon::vk::AttachmentDepthConsumers(window, acquired, addon::vk::RequestedAttachmentDepth()).Any();
    addon::vk::AdvanceAttachmentDepthFrame(window.identity, extent, acquired.acquire_id, wanted,
        guides.depth.buffer && guides.depth_source == scene::Source::GAME);
  };
  const auto sample_current = [&](float neural_red, bool fail_return, bool with_attachment = false) {
    ++frame_id;
    mock.present_test_red = neural_red;
    begin();
    const auto prior = (frame_id == 1 ? resource_usage::undefined : sampled);
    ++acquired.acquire_id;
    constexpr float stationary[] = {0.f, 0.f, 0.f, 0.f};
    constexpr float depth[] = {.25f, 0.f, 0.f, 0.f};
    const bool read_only = frame_id == 2;
    parameters.Set(NVSDK_NGX_Parameter_Depth, use_sdk_depth ? &sdk_z : read_only ? &sampled_z : &game_z);
    for (const auto [image, view] : {std::pair{game_motion.image, game_motion.view},
                                    read_only ? std::pair{read_only_depth, read_only_view}
                                              : std::pair{game_depth.image, game_depth.view}}) {
      const auto initial = image.handle == read_only_depth.handle ? resource_usage::undefined : prior;
      list.barrier(1, &image, &initial, &clear);
      list.clear_unordered_access_view_float(view, image.handle == game_motion.image.handle ? stationary : depth, 0, nullptr);
      list.barrier(1, &image, &clear, &sampled);
      const VkImageMemoryBarrier guide_transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = device.NativeImage(image), .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
      addon::vk::ObserveImageBarriers(context.command_buffer, 1, &guide_transition);
    }
    if (frame_id == 2) {
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 0u);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 0u);
    }
    const auto idle = std::make_shared<addon::vk::PresentWindow>();
    idle->identity = {context.device, vk_test::NativeHandle<VkSwapchainKHR>(uintptr_t{0xF18006}), 2};
    idle->device = window.device;
    idle->extent = window.extent;
    idle->nr_capable = true;
    idle->images.emplace_back().image = vk_test::NativeHandle<VkImage>(uintptr_t{0xF18016});
    addon::vk::present_windows.windows.emplace(window.identity.native, active);
    const bool fg_only = with_attachment && !addon::enabled.load();
    if (frame_id == 2 || fg_only) addon::vk::present_windows.windows.emplace(idle->identity.native, idle);
    if (fg_only) {
      const auto demand = addon::vk::RequestedAttachmentDepth();
      Check(demand.fg && !demand.nr && !demand.sr && window.Output().fg && !window.Output().dxgi,
            "only the native FSR FG proxy requests guides");
      auto& sibling = idle->images.front();
      sibling.acquire_id = 1;
      const auto color = device.NativeImage(intermediate.image);
      Check(!addon::vk::FindSrTarget(context.device, color, extent, demand, false, false).owner
                && !addon::vk::FindSrTarget(context.device, VK_NULL_HANDLE, {}, demand, false, false).owner,
            "two acquired windows cannot attribute a private SR output or a depth attachment");
      const auto direct = addon::vk::FindSrTarget(context.device, acquired.image, extent, demand, false, false);
      Check(direct.owner == active && direct.slot == &acquired && direct.copy_guides,
            "the exact swapchain image still identifies the native FG reader");
      sibling.presented_acquire = sibling.acquire_id;
    }
    const bool recorded = !with_attachment || record_attachment();
    const auto game_pass = [&] {
      const auto storage = resource_usage::unordered_access;
      const auto state = frame_id == 1 ? resource_usage::undefined : storage;
      list.barrier(1, &intermediate.image, &state, &clear);
      list.clear_unordered_access_view_float(intermediate.view, original, 0, nullptr);
      list.barrier(1, &intermediate.image, &clear, &storage);
      return NVSDK_NGX_Result_Success;
    };
    if (use_sdk_depth) {
      // Two game SR calls update one padded output. The second starts
      // without any local binding or layout events for its D24S8 view.
      parameters.Set(NVSDK_NGX_Parameter_Depth, static_cast<void*>(nullptr));
      Check(addon::vk::EvaluateBody(context.command_buffer, feature, &parameters, 0, game_pass) == NVSDK_NGX_Result_Success,
            "first pass supplies motion");
      vk_test::Require(context.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(context.command_buffer),
                       "end motion-only recording");
      SubmitRecordedAndWait(context, true);
      addon::vk::ForgetCommandList(&list);
      begin();
      Check(!static_cast<command_list&>(list).get_private_data<addon::vk::ComputeShadow>(),
            "the second command list has no tracked input barriers");
      parameters.Set(NVSDK_NGX_Parameter_Depth, &sdk_z);
      parameters.Set(NVSDK_NGX_Parameter_MotionVectors, static_cast<void*>(nullptr));
    }
    const auto result = addon::vk::EvaluateBody(context.command_buffer, feature, &parameters, 0, game_pass);
    parameters.Set(NVSDK_NGX_Parameter_MotionVectors, &game_mv);
    if (frame_id == 2 || fg_only) addon::vk::present_windows.windows.erase(idle->identity.native);
    addon::vk::present_windows.windows.erase(window.identity.native);
    Check(recorded, "record attachment before the SDK supplies its own depth");
    Check(result == NVSDK_NGX_Result_Success && addon::vk::HasSubmittedSr(acquired) == use_sdk_depth,
          "only an earlier submitted SR can own this output before queue acceptance");
    if (use_sdk_depth) {
      bool exact = false;
      const auto first = addon::vk::SubmittedPresentGuides(acquired, exact);
      Check(!exact && first.HasMotion() && !first.depth.buffer, "the second depth copy is still private");
    }
    // The game composites independently. No copy links its intermediate to the WSI image.
    list.barrier(1, &source_color.image, &prior, &clear);
    list.clear_unordered_access_view_float(source_color.view, original, 0, nullptr);
    list.barrier(1, &source_color.image, &clear, &sampled);
    vk_test::Require(context.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(context.command_buffer),
                     "end game SR recording");
    SubmitRecordedAndWait(context, true);
    bool exact = false;
    auto native = addon::vk::SubmittedPresentGuides(acquired, exact);
    const auto upstream = addon::vk::SubmittedGameSr(acquired);
    if (with_attachment) {
      vk::NativeGuides discovered{};
      addon::vk::FillAttachmentDepth(acquired, discovered);
      Check(discovered.depth.buffer && discovered.depth_source == scene::Source::DISCOVERED,
            "the submitted D24S8 attachment is independently available to this reader");
      Check(native.depth_source == scene::Source::GAME && native.depth.format == DXGI_FORMAT_R32_FLOAT,
            "submitted SDK depth takes precedence over the same-frame discovered D24S8");
    }
    Check(!exact && addon::vk::HasSubmittedSr(acquired) && native.HasMotion() && native.depth.buffer,
          "accepted passes for one game SR output supply both fields without a final copy");
    Check(native.motion.extent.width == render.width && native.motion.extent.height == render.height
              && native.depth.extent.width == render.width && native.depth.extent.height == render.height
              && upstream && !upstream->size.Valid(),
          "missing and zero subrects use the feature grid without reporting a measured viewport");
    if (use_sdk_depth) {
      Check(native.depth_source == scene::Source::GAME && upstream->output_x == 2 && upstream->output_y == 4,
            "two submissions identify the same active area of the game SDK output");
      const auto motion = std::ranges::find_if(acquired.native_guides, [&](const auto& record) {
        return record->acquire == acquired.acquire_id && record->guides.HasMotion();
      });
      Check(motion != acquired.native_guides.end(), "motion snapshot outlives its command recording");
      ++(*motion)->game_sr.output_x;
      const auto competing = addon::vk::SubmittedPresentGuides(acquired, exact);
      --(*motion)->game_sr.output_x;
      Check(!competing.HasMotion() && !competing.depth.buffer, "different atlas regions cannot pool game fields");
      const auto* shadow = addon::vk::Shadow(&list);
      Check(!window.mfg && shadow && !shadow->image_states.contains(sdk_depth.handle)
                && shadow->native_depth_pass.ended.image != sdk_image.Image
                && native.depth.buffer && native.depth.format == DXGI_FORMAT_R32_FLOAT,
            "ordinary Present sampled the SDK D24S8 view without a transfer layout in this recording");
      begin();
      addon::vk::ComputeShadow blocked{};
      addon::vk::PresentNativeRecording scratch{.api = &device};
      const auto snapshot = addon::vk::SnapshotGuidePlanes(&window, scratch, &list, &blocked, context.command_buffer,
          mock.game_output, barrier, context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer"));
      for (const auto& conflict : {addon::vk::ComputeShadow::ImageState{VK_IMAGE_LAYOUT_UNDEFINED, joint.aspectMask},
                                   addon::vk::ComputeShadow::ImageState{VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, joint.aspectMask, true}}) {
        blocked.image_states[sdk_depth.handle] = conflict;
        Check(!snapshot(&sdk_image, 1, 0, 0, render.width, render.height).buffer,
              "explicit discard and queue ownership transfer veto SDK sampling");
      }
      size_t sample_count = 0;
      const auto read_sample = [&](VkBuffer buffer) {
        const VkBufferMemoryBarrier readable{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = buffer, .size = sizeof(float)};
        barrier(context.command_buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 1, &readable, 0, nullptr);
        const VkBufferCopy one_sample{.dstOffset = sample_count * sizeof(float), .size = sizeof(float)};
        context.DeviceProc<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer")(
            context.command_buffer, buffer, output.buffer, 1, &one_sample);
        ++sample_count;
      };
      read_sample(native.depth.buffer);
      blocked.image_states[sdk_depth.handle] = {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT};
      Check(!snapshot(&sdk_image, 1, 0, 0, render.width, render.height, VK_IMAGE_LAYOUT_GENERAL).buffer,
            "conflicting SDK layout cannot authorize a D24S8 read");
      // NGX has no explicit layout. An original SDK can declare the same read-only layout.
      for (const auto layout : {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}) {
        const auto plane = snapshot(&sdk_image, 1, 0, 0, render.width, render.height, layout);
        Check(plane.buffer && plane.format == DXGI_FORMAT_R32_FLOAT,
              "a depth-only layout permits sampling a D24S8 copy source without transitioning stencil");
        read_sample(plane.buffer);
      }
      // FFX can supply only the image. A sampled motion target need not be
      // a transfer source, and its incoming GENERAL layout belongs to FFX.
      resource velocity{};
      resource_view velocity_view{};
      const auto writable = resource_usage::unordered_access;
      Check(device.create_resource({extent.width, extent.height, 1, 1, format::r32g32_float, 1,
                memory_heap::gpu_only, sampled | clear | writable}, nullptr, resource_usage::undefined, &velocity)
                && device.create_resource_view(velocity, sampled, resource_view_desc(format::r32g32_float), &velocity_view),
            "create sampled game motion without transfer source usage");
      const auto initial = resource_usage::undefined;
      const float expected_motion[]{.375f, -.625f, 0.f, 0.f};
      list.barrier(1, &velocity, &initial, &clear);
      list.clear_unordered_access_view_float(velocity_view, expected_motion, 0, nullptr);
      list.barrier(1, &velocity, &clear, &writable);
      auto motion_resource = addon::vk::ImageResource(velocity_view, velocity, extent.width, extent.height, false, VK_FORMAT_R32G32_SFLOAT);
      auto& mv = motion_resource.Resource.ImageViewInfo;
      mv.ImageView = VK_NULL_HANDLE;
      const auto sampled_motion = snapshot(&mv, 0, 1, 1, render.width, render.height, VK_IMAGE_LAYOUT_GENERAL);
      Check(sampled_motion.buffer && sampled_motion.format == DXGI_FORMAT_R32G32_FLOAT && scratch.owned_views[0].handle,
            "the same SDK recording owns the image-only motion view");
      const VkBufferMemoryBarrier readable_motion{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .buffer = sampled_motion.buffer, .size = sizeof(float) * 2};
      barrier(context.command_buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              0, 0, nullptr, 1, &readable_motion, 0, nullptr);
      const VkBufferCopy motion_sample{.dstOffset = sample_count * sizeof(float), .size = sizeof(float) * 2};
      context.DeviceProc<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer")(
          context.command_buffer, sampled_motion.buffer, output.buffer, 1, &motion_sample);
      list.barrier(1, &velocity, &writable, &sampled);
      const VkMemoryBarrier host{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
      barrier(context.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              0, 1, &host, 0, nullptr, 0, nullptr);
      SubmitAndWait(context);
      for (size_t i = 0; i < sample_count; ++i) {
        Check(std::abs(static_cast<const float*>(output_bytes_cpu)[i] - depth_value.depth) < 1e-5f,
              "GPU snapshot contains the SDK depth sample");
      }
      Check(std::memcmp(static_cast<const float*>(output_bytes_cpu) + sample_count, expected_motion, sizeof(float) * 2) == 0,
            "GPU snapshot retains signed XY from sampled SDK motion");
      scratch.ReleaseViews();
      device.destroy_resource_view(velocity_view);
      device.destroy_resource(velocity);
    }
    const auto identity = vk_test::ApiHandle(mock.game_output);
    window.timeline.Observe({.output = {identity, vk_test::ApiHandle(context.device), 0, 1},
        .source = {.kind = addon::present_frame_policy::SourceKind::APPLICATION, .source = identity,
            .generation = 1, .sequence = frame_id, .output_epoch = 1},
        .time = {.ticks = static_cast<int64_t>(frame_id * 16'666'667), .clock = identity},
        .region = {0, 0, extent.width, extent.height}});
    const auto selected = native.Select(window.timeline.pair.current,
        {.nr = !fg_only, .fg = fg_only, .allow_estimation = true}, exact);
    Check(selected.native_motion && selected.native_depth && !selected.estimate_motion,
          "the Present reader keeps both game fields from a private SR output");
    const vk::Source source{.queue = context.queue, .color = mock.game_output,
        .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .extent = extent, .format = window.format,
        .source_epoch = 1, .source_sequence = frame_id, .reset = frame_id == 1};
    const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    const auto& slot = window.estimator->slots[frame_id % backend::RING_SIZE];
    PresentGuideFault fault{window.estimator->submit, context.queue, slot.guide_commands, slot.guides_complete};
    if (fail_return) {
      guide_return_fault = &fault;
      window.estimator->submit = RejectGuideReturn;
    }
    const auto receipt = window.estimator->Record(source, window.targets, present, true, &native,
        nullptr, nullptr, {}, nullptr, backend::AmdFlowRefinement::STANDARD, std::nullopt, true, false);
    window.estimator->submit = fault.next;
    guide_return_fault = nullptr;
    std::cout << "return frame=" << frame_id << " source=" << receipt.source_submitted
              << " D3D12_signal=" << receipt.completion_value << " native=" << receipt.native_motion
              << " motion_ready=" << receipt.dx12.motion_ready << " imported=" << receipt.guides_submitted << '\n';
    Check(receipt.source_submitted && receipt.completion_value != 0
              && (frame_id == 1 || (receipt.native_motion && receipt.dx12.motion_ready)),
          "current D3D12 native motion completed recording before guide return");
    if (fail_return) {
      auto* const producer_fence = window.estimator->guides_ready->dx12.Get();
      Check(SUCCEEDED(producer_fence->SetEventOnCompletion(receipt.completion_value, window.estimator->event))
                && WaitForSingleObject(window.estimator->event, 5000) == WAIT_OBJECT_0
                && producer_fence->GetCompletedValue() >= receipt.completion_value,
            "D3D12 guide producer really completed, despite the Vulkan rejection");
      Check(fault.hits == 1 && !receipt.guides_submitted && !receipt.guides.motion_ready
                && receipt.guides.motion == VK_NULL_HANDLE && receipt.guides.source_sequence == 0,
            "single real return submission failure exports no readable Vulkan guide");
      Check(window.estimator->fence_status(context.device, slot.guides_complete) == VK_NOT_READY,
            "failed guide return never signaled the Vulkan slot fence");
    } else {
      Check(receipt.guides_submitted && (frame_id == 1 || receipt.guides.motion_ready) && receipt.guides.source_sequence == frame_id,
            "success publishes exact Vulkan motion provenance");
      window.targets = receipt.guides;
    }

    if (fg_only) {
      Check(receipt.native_motion && receipt.native_depth && receipt.dx12.motion_ready && receipt.dx12.depth_ready,
            "the native FG reader receives the private NGX pair without NR or Present SR");
      readback(source_color.image);
      const auto* first = static_cast<const uint8_t*>(output_bytes_cpu);
      return std::pair{look::Status::NONE, std::vector<uint8_t>(first, first + color_bytes)};
    }
    begin();
    std::shared_ptr<look::ColorDelivery> delivery;
    const bool written = addon::vk::RecordPresentNr(&window, &queue, source, receipt, plan, false, false, &delivery);
    auto status = look::Status::NONE;
    if (delivery != nullptr) {
      status = delivery->statuses[0];
      // The shim uses the real queue hook/acceptance and completed image,
      // while no real swapchain consumer exists in this offscreen test.
      delivery->Resolve(written);
    }
    std::cout << "Present wrote=" << written << " history=" << static_cast<int>(status) << '\n';
    auto& pass = addon::vk::features.at(window.nr_key).look_history[0].state;
    pass.Poll();
    if (fail_return) {
      Check(written && status == look::Status::MISSING && !pass.pending.has_value()
                && pass.accepted_motion == look::AccumulationMotion::NONE,
            "failed import preserves the current-color delivery without advancing motion history");
    }
    if (!written) return std::pair{status, std::vector<uint8_t>{}};
    if (with_attachment) advance(native);
    readback(source_color.image);
    const auto* first = static_cast<const uint8_t*>(output_bytes_cpu);
    return std::pair{status, std::vector<uint8_t>(first, first + color_bytes)};
  };
  bool ready = false;
  for (uint32_t i = 0; i < 6 && !ready; ++i) {
    const auto& [status, pixels] = sample_current(.604f, false);
    ready = status == look::Status::NATIVE && !pixels.empty();
  }
  Check(ready, "real returned Vulkan guide reads already-accepted history");
  addon::present_guides = 2u;
  mock.evaluates.clear();
  mock.observe_spatial = true;
  use_sdk_depth = true;
  const auto [positive_status, positive_pixels] = sample_current(.581f, false);
  use_sdk_depth = false;
  mock.observe_spatial = false;
  Check(mock.evaluates.size() == 1 && window.nr_guide_mask == 12u
            && window.native_motion_read && window.native_depth_read
            && mock.spatial.images[2].Image == device.NativeImage(imported_motion.image)
            && mock.spatial.images[3].Image == device.NativeImage(imported_depth.image),
        "Feature 18 received both game fields returned by the native-only adapter");
  Check(positive_status == look::Status::NATIVE && !positive_pixels.empty(),
        "legacy NRPresentGuides=2 cannot disable real motion or reset history");
  addon::present_guides = 1u;
  const auto [failure_status, failed_pixels] = sample_current(.581f, true);
  addon::look_accumulation_mode = 0;
  const auto [off_status, current_only_pixels] = sample_current(.581f, false);
  Check(off_status == look::Status::NONE && failed_pixels == current_only_pixels && failed_pixels.size() == color_bytes,
        "failed Vulkan guide return is bit-exact current NR color versus accumulation Off");
  // Mock Feature 18 starts from a different red/alpha, so a game-original fallthrough cannot pass.
  Check(failed_pixels[0] != static_cast<uint8_t>(original[0] * 255.f + .5f) && !mock.evaluates.empty(),
        "fallback contains current NR correction rather than game original");
  std::cout << "PASS Vulkan Present guide-return failure evidence=NATIVE_GPU: one exact guide submit rejected;"
            << " D3D12 ready, Vulkan fence unsignaled, no Look candidate, " << color_bytes / 4
            << " bit-identical current NR RGBA pixels; positive history=1\n";
  queue.wait_idle();

  Check(device.create_resource({extent.width, extent.height, 1, 1, format::d24_unorm_s8_uint, 1,
            memory_heap::gpu_only, resource_usage::depth_stencil | clear | copy},
            nullptr, resource_usage::undefined, &attachment), "allocate real transferable D24S8 attachment");
  scene::SetEnabled(true);
  CheckAttachmentOutputIsolation(window);
  mock.evaluates.clear();
  const auto saved_engine = addon::independent_fg_startup_engine.exchange(
      static_cast<uint32_t>(renodx::addons::dlss5::ui::independent_fg_panel::Engine::AMD_FSR));
  const auto saved_fg = addon::independent_fg_enabled.exchange(true);
  addon::enabled = false;
  Check(!sample_current(.581f, false, true).second.empty() && mock.evaluates.empty(),
        "native FSR FG accepts the private game SR inputs and discovered depth without an NR evaluation");
  addon::enabled = true;
  addon::independent_fg_enabled = saved_fg;
  addon::independent_fg_startup_engine = saved_engine;
  Check(!sample_current(.581f, false, true).second.empty(), "delivered SDK guides start the discovery holdoff");
  Check(api.record_motion_source && api.record_shared_guides && window.estimator->SetAnalysisSettings({}),
        "enable AMD motion on the same native-only estimator and WSI owner");
  sr::enabled = true;
  sr::requested_mode = 6;
  mock.observe_spatial = true;
  const auto output_id = addon::vk::SceneOutput(window.identity);
  std::optional<ClassicAttachmentPass> renderer(std::in_place, context, extent);
  renderer->Create(owner, device.NativeImage(attachment), VK_FORMAT_D24_UNORM_S8_UINT, joint);
  enum class Attachment { ACTIVE, DISABLED, REOPENED, UNOBSERVED, LEARN, DRAWN, OBSERVER_OFF };
  const auto sample_attachment = [&](Attachment state, DXGI_FORMAT expected_format = DXGI_FORMAT_R24G8_TYPELESS) {
    const bool observing = state == Attachment::LEARN || state == Attachment::DRAWN;
    const bool draw_pass = observing || state == Attachment::UNOBSERVED || state == Attachment::OBSERVER_OFF;
    const bool discovered = state == Attachment::ACTIVE || state == Attachment::DRAWN;
    scene::SetEnabled(state != Attachment::DISABLED && state != Attachment::OBSERVER_OFF);
    ++frame_id;
    ++acquired.acquire_id;
    begin();
    bool exact = false;
    Check(!addon::vk::SubmittedPresentGuides(acquired, exact).depth.buffer,
          "a new acquisition cannot reuse the prior depth");
    addon::vk::present_windows.windows.emplace(window.identity.native, active);
    const bool check_stencil = state == Attachment::DRAWN && expected_format == DXGI_FORMAT_R24G8_TYPELESS;
    const uint32_t stencil = check_stencil ? static_cast<uint8_t>(frame_id) : 7u;
    if (draw_pass) {
      renderer->Draw(list, stencil, state == Attachment::LEARN, check_stencil);
    } else {
      Check(record_attachment() == scene::Enabled(), "the discovery switch controls attachment recording");
    }
    addon::vk::present_windows.windows.erase(window.identity.native);
    const auto* shadow = draw_pass ? addon::vk::Shadow(&list) : nullptr;
    if (draw_pass) {
      std::cout << "attachment frame=" << frame_id << " observing=" << observing
                << " draws=" << (shadow ? shadow->attachment_depth_draws : 0)
                << " recorded=" << (shadow && shadow->attachment_depth_recording) << '\n';
      Check(shadow && shadow->attachment_depth_draws == (observing ? ::scene_feed::live_policy::kMinSceneDraws : 0u)
                && bool(shadow->attachment_depth_recording) == observing
                && (!observing || !shadow->attachment_depth_recording->latest.load()),
            "only enabled non-SDK observation records draws and waits for this queue");
#if defined(NR_NEXUS_DEV_CONTROL)
      if (observing) {
        const auto& hit = owner->dev_attachment_sites.samples[2];
        Check(hit.configuration.load() == addon::configuration_generation.load()
                  && hit.value.step == addon::vk::DevAttachmentSite::COPYABLE
                  && hit.value.depth.store == VK_ATTACHMENT_STORE_OP_STORE && hit.value.layout_ok && hit.value.copy_src,
              "DEV reports the exact registered pass, view layout and real transfer usage");
      }
#endif
    }
    Check(!addon::vk::SubmittedPresentGuides(acquired, exact).depth.buffer,
          "an unsubmitted attachment cannot supply depth");
    list.barrier(1, &source_color.image, &sampled, &clear);
    list.clear_unordered_access_view_float(source_color.view, original, 0, nullptr);
    list.barrier(1, &source_color.image, &clear, &sampled);
    queue.flush_immediate_command_list();
    if (observing) {
      Check(shadow->attachment_depth_recording->latest.load() != 0, "native submission accepts the observed depth pass");
    }
    if (check_stencil) {
      const auto saved = addon::vk::SubmittedPresentGuides(acquired, exact);
      Check(saved.depth.buffer && saved.depth.reversed_known && saved.depth_inverted,
            "the prior clear identifies a reversed LOAD pass");
      begin();
      queue.flush_immediate_command_list();
      Check(addon::vk::SubmittedPresentGuides(acquired, exact).depth.buffer == saved.depth.buffer,
            "an unrelated later submission cannot revoke the private depth snapshot");
    }
    if (state == Attachment::REOPENED) {
      Check(addon::vk::SubmittedPresentGuides(acquired, exact).depth.buffer, "attachment submitted before toggle");
      scene::SetEnabled(false);
      Check(!addon::vk::SubmittedPresentGuides(acquired, exact).depth.buffer, "disable withdraws in-flight discovery");
      scene::SetEnabled(true);
    }
    auto native = addon::vk::SubmittedPresentGuides(acquired, exact);
    Check(!exact && !native.HasMotion() && !addon::vk::HasSubmittedSr(acquired)
              && !addon::vk::SubmittedGameSr(acquired) && !addon::vk::PresentDlaaBlock(window, acquired),
          "depth alone never claims motion, an SDK write or an upstream veto of Present SR");
    Check((native.depth.buffer != VK_NULL_HANDLE) == discovered
              && (!discovered || (native.depth_source == scene::Source::DISCOVERED
                                   && native.depth.format == expected_format && native.depth_inverted)),
          "only an enabled current-generation attachment supplies depth");
    const auto identity = vk_test::ApiHandle(mock.game_output);
    window.timeline.Observe({.output = output_id,
        .source = {.kind = addon::present_frame_policy::SourceKind::APPLICATION, .source = identity,
            .generation = 2, .sequence = frame_id, .output_epoch = 2},
        .time = {.ticks = static_cast<int64_t>(frame_id * 16'666'667), .clock = identity},
        .region = {0, 0, extent.width, extent.height}});
    const auto& base = window.timeline.pair.current;
    const auto selection = native.Select(base, {.nr = true, .sr = true, .allow_estimation = true, .sr_at_present = true}, exact);
    Check(selection.estimate_motion && !selection.native_motion && selection.native_depth == discovered
              && (!discovered || selection.evidence.depth_source == scene::Source::DISCOVERED),
          "Present NR and SR retain current depth while requesting one estimated motion field");
    const vk::Source source{.window = window.identity, .queue = context.queue, .color = mock.game_output,
        .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .extent = extent, .format = window.format,
        .source_epoch = 2, .source_sequence = frame_id, .visible = {.extent = extent}};
    scene::Observe(base, source.source_epoch, selection, addon::SteadyNowNs());
    const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    const auto receipt = window.estimator->Record(source, window.targets, present, true, &native,
        nullptr, nullptr, {}, nullptr, backend::AmdFlowRefinement::STANDARD, backend::DepthPolicy::FIXED_PLANE);
    const auto expected = discovered ? scene::Source::DISCOVERED : scene::Source::PLANE;
    Check(receipt.source_submitted && receipt.completion_value && receipt.guides_submitted
              && receipt.guides.depth_ready && receipt.guides.depth == device.NativeImage(imported_depth.image)
              && receipt.guides.source_epoch == source.source_epoch && receipt.guides.source_sequence == frame_id
              && receipt.native_depth == discovered && addon::vk::SceneDepth(receipt.depth) == expected,
          "the imported guide and its depth origin belong to this application frame");
    window.targets = receipt.guides;
    readback(imported_depth.image, check_stencil ? device.NativeImage(attachment) : VK_NULL_HANDLE);
    if (check_stencil) {
      const auto* values = static_cast<const uint8_t*>(output_bytes_cpu) + stencil_offset;
      Check(std::all_of(values, values + extent.width * extent.height, [=](uint8_t value) { return value == stencil; }),
            "the D24S8 snapshot preserved the game's stencil plane in the joint final layout");
    }
    const auto* samples = static_cast<const uint16_t*>(output_bytes_cpu);
    const uint16_t expected_bits = state == Attachment::DRAWN ? 0x3400u : (discovered ? 0x3600u : 0x3800u);
    Check(std::all_of(samples, samples + extent.width * extent.height,
                      [=](uint16_t value) { return value == expected_bits; }),
          "R16 import reads back 0.25 from drawing, 0.375 from direct D24S8 or 0.5 from the fallback plane");
    if (!receipt.guides.motion_ready) return false;
    if (check_stencil) {
      const addon::vk::VulkanOutput route{.dxgi = true, .fg = true, .video = true};
      const auto readers = addon::vk::AttachmentDepthConsumers(window, acquired, {.nr = true, .sr = true, .fg = true}, route);
      const addon::vk::VulkanMfg::Frame bridge{source, receipt, 16.f, false};
      const auto* shared = bridge.GenerationGuides();
      Check(readers.nr && readers.fg && !readers.sr && !source.media_identified
                && shared && shared->depth == receipt.dx12.depth && shared->depth
                && bridge.DepthBinding() == backend::client::DepthBindingDx12::NATIVE,
            "a VSR bridge can share the application's drawn D24S8 with its active NR and FG readers");
      auto cropped = source;
      cropped.visible = {.offset = {1, 1}, .extent = {extent.width - 2, extent.height - 2}};
      addon::vk::VulkanMfg::Frame fsr{cropped, receipt, 16.f, false};
      backend::WindowFrameDx12 output{.complete_base = receipt.dx12.source_color};
      Check(fsr.PrepareFsr(output) && output.motion == receipt.dx12.motion && output.depth == receipt.dx12.depth
                && fsr.fg_depth == vk::DepthSource::NATIVE,
            "FSR reuses the same full-raster normalized D24S8 and AMD motion for a visible subrect");
    }
    const auto sr_inputs = scene::Select(scene::Consumer::SR, scene::MotionSource(receipt.motion_source),
                                         addon::vk::SceneDepth(receipt.depth));
    Check(!receipt.native_motion && sr_inputs.usable && sr_inputs.motion == scene::Source::AMD && sr_inputs.depth == expected,
          "the imported AMD field and selected depth are eligible together at Present SR");
    begin();
    mock.evaluates.clear();
    std::shared_ptr<look::ColorDelivery> delivery;
    const bool written = addon::vk::RecordPresentNr(&window, &queue, source, receipt, plan, false, false, &delivery);
    if (delivery) delivery->Resolve(written);
    const auto nr = scene::Read(output_id).consumers[static_cast<size_t>(scene::Consumer::NR)];
    const auto& evaluated = addon::vk::features.at(window.nr_key);
    Check(written && mock.evaluates.size() == 1 && window.nr_guide_mask == (discovered ? 9u : 3u)
              && evaluated.nr_motion == scene::Source::AMD && evaluated.nr_depth == expected
              && mock.spatial.images[2].Image == device.NativeImage(imported_motion.image)
              && mock.spatial.images[3].Image == receipt.guides.depth && nr.sequence == frame_id
              && nr.motion == scene::Source::AMD && nr.depth == expected,
          "actual NR submission binds both imports and reports the selected depth source");
    advance(native);
    return true;
  };
  // Only the first acquisition follows SDK depth. Check its holdoff before
  // warming up AMD, since an accepted attachment-only frame ends the holdoff.
  bool flow_ready = false;
  for (uint32_t i = 0; i <= 12 && !flow_ready; ++i) {
    flow_ready = sample_attachment(i == 0 ? Attachment::UNOBSERVED : Attachment::ACTIVE);
  }
  Check(flow_ready && sample_attachment(Attachment::ACTIVE), "AMD motion and discovered D24S8 follow the SDK holdoff");
  Check(sample_attachment(Attachment::DISABLED) && sample_attachment(Attachment::REOPENED)
            && sample_attachment(Attachment::ACTIVE),
        "AMD motion survives discovery off, stale generation rejection and depth recovery");
  const auto check_drawn_depth = [&](DXGI_FORMAT expected) {
    Check(sample_attachment(Attachment::LEARN) && sample_attachment(Attachment::DRAWN, expected)
              && sample_attachment(Attachment::OBSERVER_OFF),
          "first delivered pass trains selection, next supplies drawn depth, disable stops observing");
    queue.wait_idle();
    renderer.reset();
    device.destroy_resource(attachment);
  };
  check_drawn_depth(DXGI_FORMAT_R24G8_TYPELESS);
  std::cout << "PASS Vulkan classic D24S8 evidence=NATIVE_GPU draws=" << ::scene_feed::live_policy::kMinSceneDraws
            << " clear=0 written=0.25 SDK-holdoff/off=plane, explicit callbacks and simulated WSI delivery\n";
  const auto check_depth_view = [&](format storage, DXGI_FORMAT expected) {
    Check(device.create_resource({extent.width, extent.height, 1, 1, storage, 1,
              memory_heap::gpu_only, resource_usage::depth_stencil | clear | copy},
              nullptr, resource_usage::undefined, &attachment), "allocate transferable depth for a depth-only view");
    renderer.emplace(context, extent);
    renderer->Create(owner, device.NativeImage(attachment), vk_test::ToVkFormat(storage),
                     {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1});
    Check(sample_attachment(Attachment::UNOBSERVED), "first delivered frame restarts discovery after disable");
    check_drawn_depth(expected);
  };
  check_depth_view(format::d24_unorm_s8_uint, DXGI_FORMAT_R24G8_TYPELESS);
  std::cout << "PASS Vulkan classic D24S8 depth-only view evidence=NATIVE_GPU joint layout, drawn=0.25, stencil preserved\n";
  check_depth_view(format::d16_unorm, DXGI_FORMAT_R16_UNORM);
  check_depth_view(format::d32_float, DXGI_FORMAT_R32_FLOAT);
  std::cout << "PASS Vulkan classic D16/D32 evidence=NATIVE_GPU clear=0 drawn=0.25 R16 readback, simulated WSI delivery\n";
  scene::Forget(output_id);
  std::cout << "PASS Vulkan attachment D24S8 evidence=NATIVE_GPU+MOCK AMD motion, R16 readback, NR binding,"
               " Present SR selection, SDK priority and off/reopen fallback\n";
  context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, output.memory);
  DestroyBuffer(context, &output);
  device.destroy_resource_view(sdk_view);
  device.destroy_resource(sdk_depth);
  device.destroy_resource_view(read_only_view);
  device.destroy_resource(read_only_depth);
  addon::vk::ForgetCommandList(&list);
  addon::vk::native_wsi_queues.erase(context.queue);
}

void RunEvaluateRecovery(bool hdr_zero_prefix, bool foveated = false, bool foveated_monitor = false, bool mixed = false,
                         bool render_stage = false) {
  using namespace reshade::api;
  using renodx::addons::dlss5::NrDeclineReason;
  using renodx::addons::dlss5::RuntimeLock;
  vk_test::VulkanContext context;
  vk_test::Device device(&context);
  vk_test::CommandList command_list(&context, &device);
  vk_test::CommandList discard_list(&context, &device);
  const VkCommandBuffer submit_buffer = context.command_buffer;
  VkCommandBuffer discard_buffer = VK_NULL_HANDLE;
  VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  allocation.commandPool = context.command_pool;
  allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  allocation.commandBufferCount = 1;
  vk_test::Require(context.DeviceProc<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(
                       context.device, &allocation, &discard_buffer), "allocate discard command buffer");
  constexpr uint32_t width = 16;
  constexpr uint32_t height = 16;
  const std::array<uint8_t, 4> sdr_color{64, 128, 192, static_cast<uint8_t>(foveated ? 173 : 255)};
  constexpr std::array<uint16_t, 4> hdr_color{0x3400, 0x3800, 0x3a00, 0x3c00};
  const size_t pixel_size = (hdr_zero_prefix ? sizeof(hdr_color) : sizeof(sdr_color));
  const size_t output_size = width * height * pixel_size;
  const auto undefined = resource_usage::undefined;
  const auto storage = resource_usage::unordered_access;
  const auto sampled = resource_usage::shader_resource;
  const auto copy_dest = resource_usage::copy_dest;
  const auto copy_source = resource_usage::copy_source;
  VkPhysicalDeviceProperties gpu{};
  context.InstanceProc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(context.physical, &gpu);
  std::cout << "Vulkan Evaluate recovery GPU=" << gpu.deviceName << " api="
            << VK_API_VERSION_MAJOR(gpu.apiVersion) << '.' << VK_API_VERSION_MINOR(gpu.apiVersion)
            << '.' << VK_API_VERSION_PATCH(gpu.apiVersion) << " driver=0x" << std::hex
            << gpu.driverVersion << std::dec << " queue_family=" << context.queue_family
            << " output=16x16 " << (hdr_zero_prefix ? "RGBA16_FLOAT" : "RGBA8_UNORM")
            << " depth=R32F motion=RG32F NGX=mock\n";

  struct Image {
    resource image;
    resource_view view;
    NVSDK_NGX_Resource_VK ngx;
  };
  const auto make_image = [&](format pixel_format, VkFormat vk_format, bool output) {
    Image image{};
    Check(device.create_resource(
              {width, height, 1, 1, pixel_format, 1, memory_heap::gpu_only,
               storage | sampled | copy_source | copy_dest},
              nullptr, undefined, &image.image), "create Vulkan recovery image");
    Check(device.create_resource_view(image.image, undefined, resource_view_desc(pixel_format), &image.view),
          "create Vulkan recovery image view");
    image.ngx = addon::vk::ImageResource(image.view, image.image, width, height, output, vk_format);
    return image;
  };
  auto output = (hdr_zero_prefix
      ? make_image(format::r16g16b16a16_float, VK_FORMAT_R16G16B16A16_SFLOAT, true)
      : make_image(format::r8g8b8a8_unorm, VK_FORMAT_R8G8B8A8_UNORM, true));
  auto depth = make_image(format::r32_float, VK_FORMAT_R32_SFLOAT, false);
  auto motion = make_image(format::r32g32_float, VK_FORMAT_R32G32_SFLOAT, false);
  Buffer readback = CreateHostBuffer(context, output_size + sizeof(kFaultMarker), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  void* mapped = nullptr;
  vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                       context.device, readback.memory, 0, readback.size, 0, &mapped), "map recovery readback");
  auto* pixels = static_cast<uint8_t*>(mapped);
  auto* marker = reinterpret_cast<uint32_t*>(pixels + output_size);
  RecoveryMock mock{.context = &context, .command_list = &command_list,
                    .game_output = output.ngx.Resource.ImageViewInfo.Image,
                    .readback = readback.buffer, .marker_offset = output_size};
  recovery_mock = &mock;
  mock.observe_spatial = foveated;

  addon::hooks_enabled = false;
  addon::enabled = true;
  addon::stack_passes = (foveated ? 1 : hdr_zero_prefix ? 2 : 3);
  addon::nr_follow_input_res = false;
  addon::nr_resolution_scale = (hdr_zero_prefix ? .75f : 1.f);
  addon::chained_temporal_history = true;
  addon::workset_free_policy = 0;
  addon::control_mask_enabled = false;
  addon::look_mode = false;
  addon::look_accumulation_mode = 0;
  addon::vk::extension_state = 1;
  addon::vk::runtime = {
      .create = CreateRecoveryFeature, .evaluate = EvaluateRecoveryFeature,
      .release = ReleaseRecoveryFeature, .shutdown = [](VkDevice) { return NVSDK_NGX_Result_Success; },
      .device = context.device};
  renodx::addons::dlss5::bridge::OwnedParameters parameters;
  const auto source_feature = (hdr_zero_prefix || foveated || mixed || render_stage ? addon::kFeatureDlss : addon::kFeatureDlssd);
  constexpr uint32_t render_x = 2, render_y = 3, render_w = 12, render_h = 10;
  if (render_stage) {
    parameters.Set(NVSDK_NGX_Parameter_Width, render_w);
    parameters.Set(NVSDK_NGX_Parameter_Height, render_h);
  }
  if (foveated) {
    addon::hook_point = addon::kHookUpscaled;
    addon::nr_follow_input_res = true;
    addon::look_upsample = renodx::addons::dlss5::look::kUpsampleClassic;
    addon::edit_reuse_enabled = false;
    addon::color_strength = 1.f;
    addon::motion_scale_x_multiplier = 1.f;
    addon::motion_scale_y_multiplier = 1.f;
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
                   static_cast<int>(NVSDK_NGX_DLSS_Feature_Flags_MVJittered));
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, 0.5f);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 0.75f);
    parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, 0.25f);
    parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, -0.125f);
  }
  if (hdr_zero_prefix) {
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, NVSDK_NGX_DLSS_Feature_Flags_IsHDR);
    addon::transfer_strength = 0.f;
    addon::color_strength = 0.f;
    addon::pass_transfer_strength[0] = 1.f;
    addon::pass_color_strength[0] = 1.f;
    addon::display_pedestal = 1;
  }
  NVSDK_NGX_Handle* owner = nullptr;
  const auto create_game_feature = [&] {
    return addon::vk::CreateBody(addon::vk::kCreate1, context.device, context.command_buffer,
        source_feature, &parameters, &owner, [&] {
          owner = reinterpret_cast<NVSDK_NGX_Handle*>(&context);
          return NVSDK_NGX_Result_Success;
        });
  };
  Check(create_game_feature() == NVSDK_NGX_Result_Success, "register the game source through the Vulkan create body");
  auto& feature = addon::vk::features.at(owner);
  const auto read_configuration = [&] {
    RuntimeLock lock(addon::runtime_mutex);
    return addon::vk::ReadConfigurationFactsLocked();
  };
  addon::vk::slot_real[0].evaluate = reinterpret_cast<void*>(+[](
      VkCommandBuffer, const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter*, PFN_NVSDK_NGX_ProgressCallback) {
    return NVSDK_NGX_Result_Success;
  });
  addon::vk::slot_real[0].release = reinterpret_cast<void*>(+[](NVSDK_NGX_Handle*) {
    return NVSDK_NGX_Result_Success;
  });
  parameters.Set(NVSDK_NGX_Parameter_Output, &output.ngx);
  parameters.Set(NVSDK_NGX_Parameter_Depth, &depth.ngx);
  parameters.Set(NVSDK_NGX_Parameter_MotionVectors, &motion.ngx);
  parameters.Set(NVSDK_NGX_Parameter_Reset, 0);

  const auto begin_frame = [&](bool one_time = false) {
    if (foveated) {
      addon::vk::OnResetCommandList(&command_list);
      Begin(context, one_time ? VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT : 0);
    } else {
      Begin(context);
      addon::vk::OnResetCommandList(&command_list);
    }
  };
  const auto cleanup = [&] {
    context.command_buffer = discard_buffer;
    Begin(context);
    addon::vk::ForgetCommandList(&discard_list);
    context.command_buffer = submit_buffer;
    begin_frame();
    addon::vk::ForgetCommandList(&command_list);
    if (foveated) {
      if (const auto registered_owner = addon::vk::NativeWsiDeviceFor(context.device)) {
        addon::vk::ReleaseNativeWsiDevice(context.device, registered_owner);
      }
    }
    {
      RuntimeLock lock(addon::runtime_mutex);
      addon::vk::ShutdownNr(context.device);
      addon::vk::OnDestroyGameDevice();
    }
    recovery_mock = nullptr;
    context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, readback.memory);
    DestroyBuffer(context, &readback);
    for (const auto* image : {&output, &depth, &motion}) {
      device.destroy_resource_view(image->view);
      device.destroy_resource(image->image);
    }
  };

  const void* const expected_pixel = (hdr_zero_prefix ? static_cast<const void*>(hdr_color.data()) : sdr_color.data());
  float game_clear[] = {
      (hdr_zero_prefix ? 0.25f : sdr_color[0] / 255.f),
      (hdr_zero_prefix ? 0.5f : sdr_color[1] / 255.f),
      (hdr_zero_prefix ? 0.75f : sdr_color[2] / 255.f), sdr_color[3] / 255.f};
  const auto unchanged_output = [&] {
    for (size_t offset = 0; offset < output_size; offset += pixel_size) {
      if (std::memcmp(pixels + offset, expected_pixel, pixel_size) != 0) return false;
    }
    return true;
  };
  const auto record_frame = [&](vk_test::CommandList* list, const NVSDK_NGX_Handle* failed, bool wrapped = false,
                                const capability::Input* frozen_input = nullptr) {
    mock.evaluates.clear();
    mock.fail_handle = failed;
    mock.command_list = list;
    *marker = 0;
    list->barrier(1, &output.image, &storage, &copy_dest);
    list->clear_unordered_access_view_float(output.view, game_clear, 0, nullptr);
    list->barrier(1, &output.image, &copy_dest, &storage);
    auto result = NrDeclineReason::kCount;
    if (wrapped) {
      Check(addon::vk::HookedEvaluate<0>(context.command_buffer, owner, &parameters, nullptr) == NVSDK_NGX_Result_Success,
            "production Vulkan wrapper returns the original SR result");
    } else {
      auto input = (frozen_input != nullptr ? *frozen_input
          : addon::vk::UpscaledExecutionInput(source_feature == addon::kFeatureDlssd));
      result = addon::vk::ProcessNr(context.command_buffer, owner, &parameters, std::move(input));
    }
    list->barrier(1, &output.image, &storage, &copy_source);
    const VkBufferImageCopy copy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {width, height, 1}};
    context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
        context.command_buffer, mock.game_output, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        readback.buffer, 1, &copy);
    list->barrier(1, &output.image, &copy_source, &storage);
    const VkMemoryBarrier host_read{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(
        context.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &host_read, 0, nullptr, 0, nullptr);
    return result;
  };
  const auto submitted_frame = [&](const NVSDK_NGX_Handle* failed = nullptr, bool wrapped = false,
                                   const capability::Input* frozen_input = nullptr) {
    begin_frame();
    const auto result = record_frame(&command_list, failed, wrapped, frozen_input);
    SubmitAndWait(context);
    return result;
  };
  const auto expect_evaluates = [&](std::initializer_list<RecoveryEvaluate> expected, const char* message) {
    Check(std::equal(mock.evaluates.begin(), mock.evaluates.end(), expected.begin(), expected.end()), message);
  };

  try {
    begin_frame();
    command_list.barrier(1, &output.image, &undefined, &storage);
    const float guide_clear[] = {0.f, 0.f, 0.f, 0.f};
    for (const auto* guide : {&depth, &motion}) {
      command_list.barrier(1, &guide->image, &undefined, &copy_dest);
      command_list.clear_unordered_access_view_float(guide->view, guide_clear, 0, nullptr);
      command_list.barrier(1, &guide->image, &copy_dest, &sampled);
    }
    SubmitAndWait(context);

    if (render_stage) {
      addon::stack_passes = 1;
      addon::hook_point = addon::kHookRender;
      addon::nr_resolution_scale = .75f;
      addon::nr_follow_input_res = false;
      addon::direct_runtime_requirements.file_version = "310.9.16.0";
      addon::direct_runtime_requirements.dual_models = true;
      addon::preset = 1u;
      addon::intensity = .5f;
      addon::transfer_strength = 1.f;
      addon::color_strength = 1.f;
      mock.observe_spatial = true;

      auto color = make_image(format::r8g8b8a8_unorm, VK_FORMAT_R8G8B8A8_UNORM, false);
      parameters.Set(NVSDK_NGX_Parameter_Color, &color.ngx);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, render_x);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, render_y);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, render_w);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, render_h);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, 1u);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, 2u);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, 1u);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, 2u);
      parameters.Set(NVSDK_NGX_Parameter_OutWidth, width);
      parameters.Set(NVSDK_NGX_Parameter_OutHeight, height);
      Buffer full_colors = CreateHostBuffer(context, 2 * output_size + 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
      void* color_pixels = nullptr;
      vk_test::Require(context.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
          context.device, full_colors.memory, 0, full_colors.size, 0, &color_pixels), "map render stage color evidence");
      const auto install_window = [&](uintptr_t id, VkImage image, VkExtent2D extent) {
        auto window = std::make_shared<addon::vk::PresentWindow>();
        window->device.device = context.device;
        window->device.game_queue = context.queue;
        window->device.device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
        window->identity = {context.device, vk_test::NativeHandle<VkSwapchainKHR>(id), 1};
        window->extent = extent;
        window->nr_capable = true;
        auto& acquired = window->images.emplace_back();
        acquired.image = image;
        acquired.acquire_id = 1;
        addon::vk::present_windows.windows.emplace(window->identity.native, window);
        return window;
      };
      // Only WSI ownership and acquisition are synthetic. The SR callback,
      // queue, recording retirement and guide snapshots use the regular path.
      auto primary = install_window(0xF19001, mock.game_output, {width, height});
      const auto sibling = install_window(0xF19002, vk_test::NativeHandle<VkImage>(uintptr_t{0xF19012}), {width, height});
      const auto small_window = install_window(0xF19003, vk_test::NativeHandle<VkImage>(uintptr_t{0xF19013}), {width / 2, height});
      const bool prior_lite = addon::lite_automatic_requested.exchange(true);
      const bool prior_ready = addon::temporal_vulkan_present_ready.exchange(true);
      const auto destroy_color = [&] {
        addon::lite_automatic_requested = prior_lite;
        addon::temporal_vulkan_present_ready = prior_ready;
        for (const auto& window : {primary, sibling, small_window}) {
          addon::vk::present_windows.windows.erase(window->identity.native);
        }
        context.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(context.device, full_colors.memory);
        DestroyBuffer(context, &full_colors);
        device.destroy_resource_view(color.view);
        device.destroy_resource(color.image);
      };
      try {
        begin_frame();
        command_list.barrier(1, &color.image, &undefined, &copy_dest);
        command_list.clear_unordered_access_view_float(color.view, game_clear, 0, nullptr);
        command_list.barrier(1, &color.image, &copy_dest, &sampled);
        SubmitAndWait(context);
        const auto copy_color = [&](const NVSDK_NGX_Resource_VK& source, VkDeviceSize offset) {
          const resource image{vk_test::ApiHandle(source.Resource.ImageViewInfo.Image)};
          command_list.barrier(1, &image, &sampled, &copy_source);
          const VkBufferImageCopy copy{.bufferOffset = offset,
              .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {width, height, 1}};
          context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
              context.command_buffer, source.Resource.ImageViewInfo.Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              full_colors.buffer, 1, &copy);
          command_list.barrier(1, &image, &copy_source, &sampled);
        };
        const auto* original_color = static_cast<const uint8_t*>(color_pixels);
        const auto* observed_color = original_color + output_size;
        const auto verify_color = [&](bool edited) {
          uint32_t changed = 0;
          for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
              const size_t offset = (y * width + x) * pixel_size;
              Check(std::memcmp(original_color + offset, expected_pixel, pixel_size) == 0,
                    "original render color sheet is immutable");
              const bool visible = x >= render_x && x < render_x + render_w
                                  && y >= render_y && y < render_y + render_h;
              const bool differs = std::memcmp(original_color + offset, observed_color + offset, pixel_size) != 0;
              Check(edited && visible || !differs, "render edits cannot change outside the original visible subrect");
              changed += differs;
            }
          }
          Check(edited ? changed != 0 : changed == 0, "native SR consumes the correct edited or original color sheet");
        };
        void* game_motion = &motion.ngx;
        void* game_depth = &depth.ngx;
        std::span<const VkImageMemoryBarrier> observed_barriers;
        const auto check_lite = [](const auto& window, bool fallback) {
          auto& acquired = window->images.front();
          Check(addon::vk::TakeLitePresentVk(*window, acquired) == fallback,
                "Lite fallback reflects a delivered Render group on this acquisition only");
          Check(!addon::vk::TakeLitePresentVk(*window, acquired), "no second Lite attempt for one acquisition");
          acquired.presented_acquire = acquired.acquire_id;
          ++acquired.acquire_id;
        };
        std::optional<bool> before_submit;
        const auto frame = [&](bool expect_replacement, const NVSDK_NGX_Handle* failed = nullptr,
                               bool fail_native = false, bool expect_post = false,
                               bool zero_motion = false, std::optional<uint16_t> fixed_depth = std::nullopt) {
          begin_frame();
          if (addon::LiteAutomatic() && !expect_replacement) {
            for (const auto* guide : {&motion, &depth}) {
              command_list.barrier(1, &guide->image, &sampled, &copy_dest);
              command_list.barrier(1, &guide->image, &copy_dest, &sampled);
              const VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                  .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                  .image = guide->ngx.Resource.ImageViewInfo.Image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
              addon::vk::ObserveImageBarriers(context.command_buffer, 1, &transition);
            }
          }
          if (!observed_barriers.empty()) {
            addon::vk::ObserveImageBarriers(context.command_buffer,
                static_cast<uint32_t>(observed_barriers.size()), observed_barriers.data());
          }
          mock.evaluates.clear();
          mock.fail_handle = failed;
          parameters.Set(NVSDK_NGX_Parameter_MotionVectors, game_motion);
          parameters.Set(NVSDK_NGX_Parameter_Depth, game_depth);
          uint32_t calls = 0;
          size_t pre_calls = 0;
          const auto result = addon::vk::EvaluateBody(context.command_buffer, owner, &parameters, 0, [&] {
            ++calls;
            void* bound = nullptr;
            parameters.Get(NVSDK_NGX_Parameter_Color, &bound);
            const auto* delivered = static_cast<const NVSDK_NGX_Resource_VK*>(bound);
            Check(delivered != nullptr && (delivered != &color.ngx) == expect_replacement,
                  "real native SR entry receives exactly the expected original or private Render color");
            Check(delivered->ReadWrite == color.ngx.ReadWrite
                      && delivered->Resource.ImageViewInfo.Width == width && delivered->Resource.ImageViewInfo.Height == height
                      && delivered->Resource.ImageViewInfo.Format == color.ngx.Resource.ImageViewInfo.Format
                      && (delivered->Resource.ImageViewInfo.Image != color.ngx.Resource.ImageViewInfo.Image) == expect_replacement,
                  "native SR receives the original sheet geometry and a distinct edited image only when ready");
            void* depth_ptr = nullptr;
            void* motion_ptr = nullptr;
            parameters.Get(NVSDK_NGX_Parameter_Depth, &depth_ptr);
            parameters.Get(NVSDK_NGX_Parameter_MotionVectors, &motion_ptr);
            Check(depth_ptr == game_depth && motion_ptr == game_motion
                      && addon::GetUInt(&parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X) == render_x
                      && addon::GetUInt(&parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y) == render_y,
                  "native SR original motion/depth and sheet offsets are unchanged");
            pre_calls = mock.evaluates.size();
            if (expect_replacement) {
              Check(pre_calls == 1 && mock.last_grid == capability::Size{9, 8} && mock.output_grid == mock.last_grid,
                    "pre-SR evaluates the independent model grid");
            }
            copy_color(*delivered, output_size);
            // The test native-SR stand-in produces a full output on the
            // application's real command buffer; no synthetic NR receipt.
            command_list.barrier(1, &output.image, &storage, &copy_dest);
            command_list.clear_unordered_access_view_float(output.view, game_clear, 0, nullptr);
            command_list.barrier(1, &output.image, &copy_dest, &storage);
            return fail_native ? NVSDK_NGX_Result_FAIL_InvalidParameter : NVSDK_NGX_Result_Success;
          });
          void* restored = nullptr;
          parameters.Get(NVSDK_NGX_Parameter_Color, &restored);
          Check(calls == 1 && restored == &color.ngx
                    && result == (fail_native ? NVSDK_NGX_Result_FAIL_InvalidParameter : NVSDK_NGX_Result_Success),
                "native operation and return code preserved; original Color parameter restored");
          copy_color(color.ngx, 0);
          if (expect_replacement) {
            for (size_t index = 0; index < mock.evaluates.size(); ++index) {
              const auto& guides = mock.grids[index].images;
              Check((guides[2].Image != motion.ngx.Resource.ImageViewInfo.Image) == zero_motion
                        && (guides[3].Image != depth.ngx.Resource.ImageViewInfo.Image) == fixed_depth.has_value(),
                    "before and after SR independently bind only the selected NR fields");
              const auto* block = (index == 0 ? feature.render.get() : &feature)->slots[0].parameters;
              const auto w = (index == 0 ? render_w : width);
              const auto h = (index == 0 ? render_h : height);
              Check(addon::GetUInt(block, "DLSSNR.MVecSubrectBaseX") == (zero_motion ? 0u : 1u)
                        && addon::GetUInt(block, "DLSSNR.DepthSubrectBaseY") == (fixed_depth ? 0u : 2u)
                        && guides[2].Width == (zero_motion ? w : width) && guides[3].Height == (fixed_depth ? h : height),
                    "private constants never inherit game sheet offsets or dimensions");
            }
            const auto sample_guide = [&](size_t field, VkDeviceSize offset) {
              const auto image = mock.grids[0].images[field].Image;
              const resource handle{vk_test::ApiHandle(image)};
              command_list.barrier(1, &handle, &sampled, &copy_source);
              const VkBufferImageCopy region{.bufferOffset = 2 * output_size + offset,
                  .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {1, 1, 1}};
              context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
                  context.command_buffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, full_colors.buffer, 1, &region);
              command_list.barrier(1, &handle, &copy_source, &sampled);
            };
            if (zero_motion) {
              sample_guide(2, 0);
            }
            if (fixed_depth) {
              sample_guide(3, 4);
            }
          }
          const VkMemoryBarrier host_read{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
          context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(
              context.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              0, 1, &host_read, 0, nullptr, 0, nullptr);
          if (before_submit.has_value()) {
            addon::vk::guide_submissions.Submitted(VK_NULL_HANDLE, context.command_buffer);
            check_lite(primary, *before_submit);
            before_submit.reset();
          }
          SubmitAndWait(context);
          if (addon::LiteAutomatic()) addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
          verify_color(expect_replacement);
          const auto* constants = original_color + 2 * output_size;
          const uint32_t zero = 0;
          Check(!zero_motion || std::memcmp(constants, &zero, sizeof(zero)) == 0, "zero-motion RG16 GPU readback");
          Check(!fixed_depth || std::memcmp(constants + 4, &*fixed_depth, sizeof(uint16_t)) == 0,
                "missing depth binds a half-depth R16 plane");
          if (expect_post) {
            Check(mock.evaluates.size() == pre_calls + 1 && mock.last_grid == capability::Size{8, 8},
                  "after-SR group evaluates after actual native callback using its own model grid");
          } else {
            Check(mock.evaluates.size() == pre_calls, "no after-SR group recorded on an incomplete prefix");
          }
        };

        // The real SR and queue have already consumed the private color.
        // Switch placement only for the WSI call that presents that image.
        const auto present_without_lite = [&](bool disable_nr) {
          const auto enabled = addon::enabled.exchange(!disable_nr);
          const auto automatic = addon::lite_automatic_requested.exchange(disable_nr);
          auto& slot = primary->images.front();
          const auto prior_attempt = slot.lite_acquire;
          const uint32_t index = 0;
          const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1,
              .pSwapchains = &primary->identity.native, .pImageIndices = &index};
          const auto proc = primary->device.device_proc;
          primary->device.device_proc = +[](VkDevice, const char* name) -> PFN_vkVoidFunction {
            if (std::string_view(name) != "vkQueuePresentKHR") return nullptr;
            return reinterpret_cast<PFN_vkVoidFunction>(
                +[](VkQueue, const VkPresentInfoKHR*) -> VkResult { return VK_SUCCESS; });
          };
          const auto result = addon::vk::PresentTemporalFrame(primary.get(), context.queue, nullptr, present);
          primary->device.device_proc = proc;
          addon::enabled = enabled;
          addon::lite_automatic_requested = automatic;
          Check(result == VK_SUCCESS && slot.presented_acquire == slot.acquire_id && slot.lite_acquire == prior_attempt,
                "manual Before SR or NR Off closes the acquisition without taking the Lite fallback");
          ++slot.acquire_id;
          check_lite(primary, true);
          SubmitRecordedAndWait(context, true);
          check_lite(primary, false);
        };

        Check(addon::LiteAutomatic(), "automatic Lite single Render pass");
        frame(false);   // Feature creation is not a completed pre-SR group.
        bool exact_view = false;
        const auto warmup = addon::vk::SubmittedPresentGuides(primary->images.front(), exact_view);
        Check(exact_view && warmup.HasMotion() && warmup.depth.buffer != VK_NULL_HANDLE,
              "successful game SR retains native M/D for the warm-up fallback");
        check_lite(primary, true);
        before_submit = true;  // A recording and a foreign queue are not delivery.
        frame(true);
        check_lite(primary, false);
        check_lite(sibling, true);
        check_lite(small_window, true);
        Check(feature.render != nullptr && feature.render->slots[0].handle != nullptr,
              "Render slot lives independently of native SR feature slots");
        SubmitRecordedAndWait(context, true);
        before_submit = false;  // The replay survives command retirement and re-recording.
        frame(true);
        check_lite(primary, false);
        frame(true, nullptr, true);
        check_lite(primary, true);
        Check(feature.render->slots[0].pending_reset,
              "native SR failure withdraws the old pre-SR temporal history");
        frame(true);
        present_without_lite(false);

        addon::vk::present_windows.windows.erase(primary->identity.native);
        primary = install_window(0xF19004, vk_test::NativeHandle<VkImage>(uintptr_t{0xF19014}), {width, height});
        auto& idle = sibling->images.front();
        idle.presented_acquire = idle.acquire_id;
        auto& next_image = primary->images.emplace_back();
        next_image.image = vk_test::NativeHandle<VkImage>(uintptr_t{0xF19015});
        frame(true);  // Private SR output with one matching acquired image.
        next_image.acquire_id = primary->images.front().acquire_id + 1;
        Check(addon::vk::TakeLitePresentVk(*primary, next_image)
                  && !addon::vk::TakeLitePresentVk(*primary, next_image),
              "presenting a later acquisition first cannot consume the first image's Before SR work");
        next_image.presented_acquire = next_image.acquire_id;
        check_lite(primary, false);
        frame(true);
        present_without_lite(true);
        check_lite(small_window, true);
        ++idle.acquire_id;
        check_lite(sibling, true);
        Check(!addon::vk::FindSrTarget(context.device, mock.game_output, {width, height},
                                       {.nr = true}, false, false, true).owner,
              "two matching acquisitions cannot confer ownership of a private output");
        addon::stack_passes = 2;
        Check(!addon::LiteAutomatic(), "a mixed chain cannot inherit Lite fallback");
        addon::pass_stage[0] = 2u;  // Render then Upscaled.
        addon::pass_resolution_mode[0] = 2u;
        addon::pass_resolution_scale[0] = .5f;
        // A mature Render prefix lets the separate After SR model warm up,
        // but only a subsequent native callback may record the suffix.
        frame(true);
        frame(true, nullptr, false, true);
        {
          auto mv = motion.ngx;
          auto z = depth.ngx;
          auto& mv_range = mv.Resource.ImageViewInfo.SubresourceRange;
          auto& depth_range = z.Resource.ImageViewInfo.SubresourceRange;
          mv_range.levelCount = VK_REMAINING_MIP_LEVELS;
          depth_range.layerCount = VK_REMAINING_ARRAY_LAYERS;
          game_motion = &mv;
          game_depth = &z;
          frame(true, nullptr, false, true);
          // A remaining range starting beyond the allocation never denotes a single view.
          mv_range.baseMipLevel = 1;
          frame(true, nullptr, false, true, true);
          mv_range.baseMipLevel = 0;
          depth_range.baseArrayLayer = 1;
          frame(true, nullptr, false, true, false, 0x3800u);
          game_motion = &motion.ngx;
          game_depth = &depth.ngx;
        }
        // The creation extent remains 12x10 even when depth is missing
        // or padded to 16x16. The actual motion region starts at (1,2).
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 0u);
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 0u);
        frame(true, nullptr, false, true);
        game_depth = nullptr;
        frame(true, nullptr, false, true, false, 0x3800u);
        for (const auto* stage : {feature.render.get(), &feature}) {
          auto* block = stage->slots[0].parameters;
          Check(addon::GetUInt(block, "DLSSNR.MVecSubrectWidth") == render_w
                    && addon::GetUInt(block, "DLSSNR.MVecSubrectHeight") == render_h,
                "both NR readers preserve the native render area without borrowing depth or output size");
        }
        game_depth = &depth.ngx;
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, render_w);
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, render_h);
        game_motion = &depth.ngx;
        frame(true, nullptr, false, true, true);  // A scalar view is not motion, but remains valid depth.
        game_motion = &motion.ngx;
        {
          // Supply observer metadata only. The real images remain in their
          // original sampled layout throughout this mock ownership check.
          VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
          barrier.image = motion.ngx.Resource.ImageViewInfo.Image;
          barrier.subresourceRange = motion.ngx.Resource.ImageViewInfo.SubresourceRange;
          barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          std::array barriers{barrier, barrier};
          observed_barriers = std::span{barriers}.last(1);
          frame(true, nullptr, false, true);  // Memory dependency, no layout evidence.
          barriers[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
          barriers[0].srcQueueFamilyIndex = 0;
          barriers[0].dstQueueFamilyIndex = 1;
          observed_barriers = barriers;
          frame(true, nullptr, false, true, true);  // The dependency never cancels an ownership transfer.
          observed_barriers = {};
        }
        for (uint32_t legacy : {0u, 1u, 2u}) {
          addon::present_guides = legacy;
          frame(true, nullptr, false, true);
          game_motion = nullptr;
          frame(true, nullptr, false, true, true);
          game_depth = nullptr;
          frame(true, nullptr, false, true, true, 0x3800u);  // half(0.5)
          game_motion = &motion.ngx;
          frame(true, nullptr, false, true, false, 0x3800u);
          game_depth = &depth.ngx;
        }
        addon::temporal_guide_estimation_enabled = true;
        addon::scene_motion_comparison = 1;
        frame(true, nullptr, false, true, true);  // No later Present flow is available inline.
        addon::temporal_guide_estimation_enabled = false;
        frame(true, nullptr, false, true);
        addon::scene_motion_comparison = 0;
        addon::present_guides = 0u;
        frame(false, feature.render->slots[0].handle);
        // The failed evaluation retired the Render handle. During its
        // backoff, Lite can still read the next successful game SR.
        addon::stack_passes = 1;
        idle.presented_acquire = idle.acquire_id;
        ++primary->images.front().acquire_id;
        frame(false);
        const auto after_failure = addon::vk::SubmittedPresentGuides(primary->images.front(), exact_view);
        Check(!exact_view && after_failure.HasMotion() && after_failure.depth.buffer,
              "Lite fallback retains both fields on the sole acquired intermediate after Render failure");
        check_lite(primary, true);
        destroy_color();
      } catch (...) {
        destroy_color();
        throw;
      }
      cleanup();
      std::cout << "PASS NATIVE_GPU+MOCK Vulkan Render actual native callback color replacement and restore;"
                   " sheet subrect/unchanged original, 9x8 independent guide grid, warmup/failure;"
                   " Render->AfterSR 8x8 actual second group; independent M/D GPU readback for all legacy values\n";
      return;
    }

    if (mixed) {
      // Use the same physical image for the real SR color and the simulated
      // acquired Present slot. No WSI surface is required in this fixture.
      addon::stack_passes = 2;
      addon::hook_point = addon::kHookUpscaled;
      addon::pass_stage[0] = 3u;
      addon::nr_resolution_scale = .75f;
      addon::pass_resolution_mode[0] = 2u;
      addon::pass_resolution_scale[0] = .5f;
      addon::direct_runtime_requirements.file_version = "310.9.16.0";
      addon::direct_runtime_requirements.dual_models = true;
      addon::preset = 1u;
      addon::pass_preset[0] = 2u;
      addon::intensity = .35f;
      addon::pass_intensity[0] = .85f;
      addon::transfer_strength = 1.f;
      addon::color_strength = 1.f;
      addon::pass_transfer_strength[0] = 1.f;
      addon::pass_color_strength[0] = 1.f;
      mock.observe_spatial = true;

      const auto plan = stage_plan::Build({.pass_count = 2, .hook_point = 0, .stages = {3u, 0u, 0u}},
          {.present_available = true, .mixed_vulkan = true});
      Check(plan.valid && plan.mixed && plan.At(stage_plan::Stage::UPSCALED).count == 1
                && plan.At(stage_plan::Stage::PRESENT).begin == 1,
            "Vulkan mixed stage plan preserves logical pass order");
      capability::Input prefix{
          .api = capability::Api::VULKAN, .backend = capability::Backend::NATIVE,
          .plan = plan, .main_resolution = {.follow_input = false, .scale = .75f},
          .mode = capability::GeometryMode::EXECUTION};
      prefix.resolutions[0] = {.mode = 2u, .scale = .5f};
      auto suffix = prefix;
      suffix.vulkan_present_route = true;
      const auto configuration = addon::configuration_generation.load();
      const auto* tail_key = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF180002});
      auto& tail_source = addon::vk::features[tail_key];
      tail_source.id = addon::kFeatureDlss;
      tail_source.device = &device;
      addon::vk::PresentSlot slot;
      slot.image = mock.game_output;
      slot.acquire_id = 1;

      const auto group = [&](const NVSDK_NGX_Handle* source, const capability::Input& input,
                             bool clear, addon::vk::NrGroupReceipt* receipt, uint64_t expected_configuration) {
        mock.evaluates.clear();
        mock.present_test_red = input.vulkan_present_route ? .8f : .3f;
        if (clear) {
          command_list.barrier(1, &output.image, &storage, &copy_dest);
          command_list.clear_unordered_access_view_float(output.view, game_clear, 0, nullptr);
          command_list.barrier(1, &output.image, &copy_dest, &storage);
        }
        return addon::vk::ProcessNr(context.command_buffer, source, &parameters, input, &command_list,
            {.width = width, .height = height, .depth = addon::vk::PresentGuideEvidence::Depth::NATIVE,
             .inputs = {.usable = true, .motion = scene::Source::GAME, .depth = scene::Source::GAME}},
            nullptr, receipt, expected_configuration);
      };
      const auto read_pixels = [&] {
        command_list.barrier(1, &output.image, &storage, &copy_source);
        const VkBufferImageCopy region{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                       .imageExtent = {width, height, 1}};
        context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
            context.command_buffer, mock.game_output, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
        command_list.barrier(1, &output.image, &copy_source, &storage);
      };
      // Warm the real prefix slot; the first frame only creates the model.
      begin_frame();
      ++feature.ngx.sr_sequence;
      addon::vk::NrGroupReceipt receipt;
      Check(group(owner, prefix, true, &receipt, configuration) == NrDeclineReason::kSlotWarmupMaturation
                && receipt.completed_passes == 0,
            "warmup does not publish a completed mixed prefix");
      SubmitAndWait(context);

      begin_frame();
      ++feature.ngx.sr_sequence;
      Check(group(owner, prefix, true, &receipt, configuration) == NrDeclineReason::kCount
                && receipt.completed_passes == 1 && receipt.configuration == configuration
                && receipt.source_generation == feature.ngx.source_generation
                && receipt.source_sequence == feature.ngx.sr_sequence
                && mock.evaluates.size() == 1 && mock.last_grid == capability::Size{12, 12}
                && feature.slots[0].nr_preset == 1u
                && std::abs(feature.slots[0].model_intensity_sent - .35f) < .001f,
            "actual After SR prefix evaluates logical Pass 1 settings and returns its completed receipt");
      read_pixels();
      auto record = std::make_unique<addon::vk::PresentNativeRecording>();
      record->api = &device;
      record->acquire = slot.acquire_id;
      record->prefix_color = slot.image;
      record->mixed_configuration = configuration;
      record->sr_success = true;
      record->mixed_prefix = receipt;
      record->proof = std::make_shared<addon::vk::GuideSubmitProof>();
      record->proof->expected = context.queue;
      addon::vk::guide_submissions.Register(context.command_buffer, record->proof);
      const auto* original_record = record.get();
      slot.native_guides.emplace_back(std::move(record));
      bool exact_view = true;
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1, &exact_view) == nullptr && !exact_view,
            "complete CPU recording without submission does not authorize the suffix");
      addon::vk::guide_submissions.Submitted(VK_NULL_HANDLE, context.command_buffer);
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1) == nullptr,
            "a different physical queue cannot publish the prefix");
      SubmitAndWait(context);
      addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
      Check(!unchanged_output() && addon::vk::SubmittedMixedPrefix(slot, configuration, 1, &exact_view) == original_record
                && exact_view,
            "actual accepted queue submit publishes the full edited prefix for this acquisition");
      const std::vector<uint8_t> prefix_pixels(pixels, pixels + output_size);

      slot.acquire_id = 2;
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1) == nullptr, "different acquisition rejects prefix");
      slot.acquire_id = 1;
      auto& current = *slot.native_guides.front();
      current.intermediate = true;
      current.sr_success = false;
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1) == nullptr, "unsuccessful offscreen source rejects prefix");
      current.sr_success = true;
      current.intermediate = false;
      current.prefix_color = VK_NULL_HANDLE;
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1) == nullptr, "different color rejects prefix");
      current.prefix_color = slot.image;
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration + 1, 1) == nullptr
                && addon::vk::SubmittedMixedPrefix(slot, configuration, 2) == nullptr,
            "configuration or completed pass count mismatch rejects prefix");
      slot.presented_acquire = slot.acquire_id;
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1) == nullptr, "consumed acquisition rejects prefix");
      slot.presented_acquire = 0;

      // The simulated Present owner consumes exactly this submitted prefix.
      // Warm its independent model and then execute the logical Pass 2 on the
      // same full image, without reinitializing the color.
      begin_frame();
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1) != nullptr
                && group(tail_key, suffix, false, nullptr, configuration) == NrDeclineReason::kSlotWarmupMaturation,
            "proved prefix authorizes only Present model maturation");
      SubmitAndWait(context);
      begin_frame();
      Check(group(tail_key, suffix, false, nullptr, configuration + 1) == NrDeclineReason::kStagePlanUnavailable
                && mock.evaluates.empty(),
            "stale configuration cannot record the Present suffix");
      read_pixels();
      SubmitAndWait(context);
      Check(std::memcmp(pixels, prefix_pixels.data(), output_size) == 0,
            "invalid suffix leaves the previously edited prefix untouched");

      begin_frame();
      const auto tail_result = group(tail_key, suffix, false, nullptr, configuration);
      std::cout << "mixed suffix decline=" << static_cast<int>(tail_result)
                << " evaluates=" << mock.evaluates.size()
                << " grid=" << mock.last_grid.width << 'x' << mock.last_grid.height
                << " preset=" << tail_source.slots[0].nr_preset
                << " intensity=" << tail_source.slots[0].model_intensity_sent << '\n';
      Check(addon::vk::SubmittedMixedPrefix(slot, configuration, 1) != nullptr
                && tail_result == NrDeclineReason::kCount
                && mock.evaluates.size() == 1 && mock.last_grid == capability::Size{8, 8}
                && tail_source.slots[0].nr_preset == 2u
                && std::abs(tail_source.slots[0].model_intensity_sent - .85f) < .001f,
            "actual Present suffix evaluates logical Pass 2 grid, preset and intensity");
      read_pixels();
      SubmitAndWait(context);
      Check(std::memcmp(pixels, prefix_pixels.data(), output_size) != 0
                && std::memcmp(pixels, pixels + output_size - pixel_size, pixel_size) == 0,
            "suffix edits the existing prefix and writes the entire full-resolution image");
      // Exercise the real post-record transfer observer with actual Vulkan
      // images and commands. Only the WSI identity/acquisition is simulated.
      auto target = make_image(format::r8g8b8a8_unorm, VK_FORMAT_R8G8B8A8_UNORM, true);
      auto other = make_image(format::r8g8b8a8_unorm, VK_FORMAT_R8G8B8A8_UNORM, true);
      auto competing_color = make_image(format::r8g8b8a8_unorm, VK_FORMAT_R8G8B8A8_UNORM, true);
      auto window = std::make_shared<addon::vk::PresentWindow>();
      window->device.device = context.device;
      window->device.game_queue = context.queue;
      window->device.device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
      window->identity = {context.device, vk_test::NativeHandle<VkSwapchainKHR>(uintptr_t{0xF18003}), 5};
      window->extent = {width, height};
      auto& transferred = window->images.emplace_back();
      transferred.image = target.ngx.Resource.ImageViewInfo.Image;
      transferred.acquire_id = 42;
      addon::vk::present_windows.windows.emplace(window->identity.native, window);
      addon::vk::ArmMixedColorObservation(context.device, configuration);
      namespace sr = renodx::addons::dlss5::sr;
      const auto other_chain = vk_test::NativeHandle<VkSwapchainKHR>(uintptr_t{0xF18004});
      const auto previous_sr = sr::ReadSettings();
      const auto previous_mode = sr::requested_mode.load();
      const auto previous_scene = scene::Enabled();
      const auto release_transfer_resources = [&] {
        sr::requested_mode = previous_mode;
        sr::preset = previous_sr.preset;
        sr::enabled = previous_sr.enabled;
        scene::SetEnabled(previous_scene);
        addon::vk::mixed_color_configuration.store(UINT64_MAX);
        addon::vk::present_windows.windows.erase(other_chain);
        addon::vk::present_windows.windows.erase(window->identity.native);
        window.reset();
        for (const auto* image : {&target, &other, &competing_color}) {
          device.destroy_resource_view(image->view);
          device.destroy_resource(image->image);
        }
      };

      try {
        begin_frame();
        command_list.barrier(1, &target.image, &undefined, &copy_dest);
        command_list.clear_unordered_access_view_float(target.view, game_clear, 0, nullptr);
        command_list.barrier(1, &target.image, &copy_dest, &storage);
        command_list.barrier(1, &other.image, &undefined, &copy_dest);
        const float other_color[]{.9f, .1f, .7f, 1.f};
        command_list.clear_unordered_access_view_float(other.view, other_color, 0, nullptr);
        command_list.barrier(1, &other.image, &copy_dest, &storage);
        command_list.barrier(1, &competing_color.image, &undefined, &storage);
        // Game SR supplies both fields while its first NR prefix is still
        // unavailable. The later completed prefix writes that same output.
        for (const auto* guide : {&motion, &depth}) {
          command_list.barrier(1, &guide->image, &sampled, &copy_dest);
          command_list.clear_unordered_access_view_float(guide->view, guide_clear, 0, nullptr);
          command_list.barrier(1, &guide->image, &copy_dest, &sampled);
          const VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
              .image = guide->ngx.Resource.ImageViewInfo.Image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
          addon::vk::ObserveImageBarriers(context.command_buffer, 1, &transition);
        }
        const auto was_ready = addon::temporal_vulkan_present_ready.exchange(true);
        const auto was_capable = std::exchange(window->nr_capable, true);
        ++feature.ngx.sr_sequence;
        // The transfer reads the SDK image directly and does not require
        // an application view handle.
        const auto game_view = std::exchange(motion.ngx.Resource.ImageViewInfo.ImageView, VK_NULL_HANDLE);
        const auto early_fields = addon::vk::RecordNativePresentGuides(context.command_buffer, &parameters,
            feature.ngx, feature.create_flags, nullptr, configuration);
        motion.ngx.Resource.ImageViewInfo.ImageView = game_view;
        window->nr_capable = was_capable;
        addon::temporal_vulkan_present_ready = was_ready;
        Check(early_fields == 3 && !addon::vk::SubmittedMixedPrefix(transferred, configuration, 1),
              "early native fields do not authorize a mixed suffix by themselves");
        ++feature.ngx.sr_sequence;
        Check(group(owner, prefix, true, &receipt, configuration) == NrDeclineReason::kCount
                  && receipt.completed_passes == 1, "record actual offscreen mixed prefix");
        read_pixels();
        auto color_record = std::make_unique<addon::vk::PresentNativeRecording>();
        color_record->api = &device;
        color_record->acquire = transferred.acquire_id;
        color_record->intermediate = true;
        color_record->prefix_color = mock.game_output;
        color_record->prefix_color_live = std::make_shared<std::atomic_bool>(true);
        color_record->mixed_configuration = configuration;
        color_record->sr_success = true;
        color_record->mixed_prefix = receipt;
        color_record->proof = std::make_shared<addon::vk::GuideSubmitProof>();
        color_record->proof->expected = context.queue;
        addon::vk::guide_submissions.Register(context.command_buffer, color_record->proof);
        auto* offscreen_prefix = color_record.get();
        transferred.native_guides.push_back(std::move(color_record));
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        const std::vector<uint8_t> offscreen_pixels(pixels, pixels + output_size);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1, &exact_view) == offscreen_prefix
                  && !exact_view,
              "unique submitted offscreen source associates native SR with this acquisition despite game post-processing");
        const auto saved_guides = addon::vk::SubmittedOutputGuides(transferred, *offscreen_prefix);
        Check(saved_guides.HasMotion() && saved_guides.depth.buffer,
              "the completed mixed prefix can consume both earlier native SDK fields");
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration + 1, 1) == nullptr
                  && addon::vk::SubmittedMixedPrefix(transferred, configuration, 2) == nullptr,
              "offscreen source rejects wrong configuration or incomplete prefix");
        ++transferred.acquire_id;
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
              "offscreen source rejects wrong acquisition");
        --transferred.acquire_id;

        // Distinct game-output image; its known input represents game
        // post-processing rather than a direct transfer from the prefix.
        const auto original_output = mock.game_output;
        parameters.Set(NVSDK_NGX_Parameter_Output, &target.ngx);
        mock.game_output = transferred.image;
        begin_frame();
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == offscreen_prefix
                  && group(tail_key, suffix, false, nullptr, configuration) == NrDeclineReason::kCount
                  && mock.evaluates.size() == 1 && mock.last_grid == capability::Size{8, 8},
              "associated offscreen source authorizes the actual suffix on distinct final image");
        command_list.barrier(1, &target.image, &storage, &copy_source);
        const VkBufferImageCopy postprocess_readback{
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {width, height, 1}};
        context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
            transferred.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &postprocess_readback);
        command_list.barrier(1, &target.image, &copy_source, &storage);
        SubmitAndWait(context);
        Check(!unchanged_output(), "suffix edits the distinct final image on the physical GPU");
        parameters.Set(NVSDK_NGX_Parameter_Output, &output.ngx);
        mock.game_output = original_output;

        const auto competing_source = [&](bool success, bool completed, VkQueue expected) {
          auto attempt = std::make_unique<addon::vk::PresentNativeRecording>();
          attempt->api = &device;
          attempt->acquire = transferred.acquire_id;
          attempt->intermediate = true;
          attempt->mixed_configuration = configuration;
          attempt->sr_success = success;
          if (completed) {
            attempt->mixed_prefix = receipt;
            ++attempt->mixed_prefix->source_sequence;
          }
          command_list.barrier(1, &competing_color.image, &storage, &copy_dest);
          command_list.clear_unordered_access_view_float(competing_color.view, other_color, 0, nullptr);
          command_list.barrier(1, &competing_color.image, &copy_dest, &storage);
          attempt->prefix_color = competing_color.ngx.Resource.ImageViewInfo.Image;
          attempt->prefix_color_live = std::make_shared<std::atomic_bool>(true);
          attempt->proof = std::make_shared<addon::vk::GuideSubmitProof>();
          attempt->proof->expected = expected;
          addon::vk::guide_submissions.Register(context.command_buffer, attempt->proof);
          transferred.native_guides.push_back(std::move(attempt));
        };
        begin_frame();
        competing_source(true, true, VK_NULL_HANDLE);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == offscreen_prefix,
              "unsubmitted competing recording does not hide the accepted source");
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == offscreen_prefix,
              "competing recording submitted on the wrong queue does not hide the accepted source");
        transferred.native_guides.pop_back();
        for (const bool success : {true, false}) {
          begin_frame();
          competing_source(success, false, context.queue);
          SubmitAndWait(context);
          addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
          Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
                "submitted incomplete or failed competing SR source makes association ambiguous");
          transferred.native_guides.pop_back();
        }
        begin_frame();
        competing_source(true, true, context.queue);

        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
              "two completed SR sources require exact color delivery evidence");

        const auto copy_color = [&](const Image& source, vk_test::CommandList& list) {
          list.barrier(1, &source.image, &storage, &copy_source);
          list.barrier(1, &target.image, &storage, &copy_dest);
          const VkImageCopy region{.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                  .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                  .extent = {width, height, 1}};
          const auto native_source = source.ngx.Resource.ImageViewInfo.Image;
          context.DeviceProc<PFN_vkCmdCopyImage>("vkCmdCopyImage")(context.command_buffer,
              native_source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, transferred.image,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
          addon::vk::ObserveMixedCopyRegions(context.command_buffer, native_source, transferred.image, 1, &region);
          list.barrier(1, &source.image, &copy_source, &storage);
          list.barrier(1, &target.image, &copy_dest, &storage);
        };
        begin_frame();
        copy_color(output, command_list);
        Check(transferred.mixed_transfers.size() == 1
                  && transferred.mixed_transfers.back().prefixes.size() == 1
                  && addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
              "real recorded whole-color copy is not a submitted proof");
        const VkBufferImageCopy region{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                       .imageExtent = {width, height, 1}};
        command_list.barrier(1, &target.image, &storage, &copy_source);
        context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(context.command_buffer,
            transferred.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
        command_list.barrier(1, &target.image, &copy_source, &storage);
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1, &exact_view) == offscreen_prefix
                  && exact_view
                  && std::memcmp(pixels, offscreen_pixels.data(), output_size) == 0,
              "actual full-color GPU copy and queue receipt deliver the exact offscreen prefix");

        begin_frame();
        copy_color(other, command_list);
        Check(transferred.mixed_transfers.back().prefixes.empty(),
              "whole copy from unrelated color does not inherit the prefix");
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
              "later unrelated submitted full-color copy supersedes earlier prefix delivery");
        auto competing = std::move(transferred.native_guides.back());
        transferred.native_guides.pop_back();
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
              "later unrelated whole-color overwrite rejects even a unique source");
        transferred.native_guides.push_back(std::move(competing));

        begin_frame();
        offscreen_prefix->proof = std::make_shared<addon::vk::GuideSubmitProof>();
        offscreen_prefix->proof->expected = context.queue;
        copy_color(output, command_list);
        ++feature.ngx.sr_sequence;
        Check(group(owner, prefix, true, &receipt, configuration) == NrDeclineReason::kCount,
              "actual newer prefix is intentionally recorded after the copy");
        offscreen_prefix->mixed_prefix = receipt;
        addon::vk::guide_submissions.Register(context.command_buffer, offscreen_prefix->proof);
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
              "submitted transfer before its proposed prefix is rejected");

        // A new acquisition has no observed SR prefix yet. Record an unrelated
        // full swapchain overwrite in one primary buffer before recording the
        // genuine producer in another, but submit them in reverse order.
        ++transferred.acquire_id;
        transferred.native_guides.clear();
        transferred.mixed_transfers.clear();
        context.command_buffer = discard_buffer;
        Begin(context);
        addon::vk::OnResetCommandList(&discard_list);
        copy_color(other, discard_list);
        Check(transferred.native_guides.empty() && transferred.mixed_transfers.size() == 1
                  && transferred.mixed_transfers.back().prefixes.empty(),
              "whole swapchain overwrite recorded before any SR producer has its own receipt");
        vk_test::Require(context.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(discard_buffer),
                         "end separately recorded overwrite");
        context.command_buffer = submit_buffer;
        begin_frame();
        ++feature.ngx.sr_sequence;
        Check(group(owner, prefix, true, &receipt, configuration) == NrDeclineReason::kCount
                  && receipt.completed_passes == 1, "real unique NR prefix in second primary buffer");
        auto later_record = std::make_unique<addon::vk::PresentNativeRecording>();
        later_record->api = &device;
        later_record->acquire = transferred.acquire_id;
        later_record->intermediate = true;
        later_record->mixed_configuration = configuration;
        later_record->sr_success = true;
        later_record->mixed_prefix = receipt;
        later_record->prefix_color = mock.game_output;
        later_record->prefix_color_live = std::make_shared<std::atomic_bool>(true);
        later_record->proof = std::make_shared<addon::vk::GuideSubmitProof>();
        later_record->proof->expected = context.queue;
        addon::vk::guide_submissions.Register(context.command_buffer, later_record->proof);
        const auto* unique = later_record.get();
        transferred.native_guides.push_back(std::move(later_record));
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == unique,
              "unsubmitted overwrite does not invalidate an actually submitted unique prefix");
        context.command_buffer = discard_buffer;
        SubmitRecordedAndWait(context, true);
        Check(addon::vk::SubmittedMixedPrefix(transferred, configuration, 1) == nullptr,
              "early-recorded but later-submitted unrelated whole overwrite rejects unique prefix");
        context.command_buffer = submit_buffer;

        // No NR, guide copies or scene discovery. The successful SDK write
        // still owns SR, but only on its submitted acquisition.
        addon::enabled = false;
        scene::SetEnabled(false);
        sr::enabled = true;
        sr::preset = 11;
        window->dlaa_color = true;
        ++transferred.acquire_id;
        const auto settings = sr::ReadSettings();
        addon::vk::NativeDlaaWindow session(window->device, window->usage, window->dlaa_queue_flags, settings);
        Check(!session.NeedsReplacement({}, {}, settings), "unchanged Vulkan SR preset reuses the window");
        sr::preset = 12;
        Check(session.NeedsReplacement({}, {}, sr::ReadSettings()), "changed SR preset replaces the DLAA feature");
        const uint32_t index = 0;
        const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1,
            .pSwapchains = &window->identity.native, .pImageIndices = &index};
        const auto blocked = [&](std::string_view reason) {
          const auto result = addon::vk::PrepareTemporalFrame(window.get(), context.queue, nullptr, present);
          return result.dlaa && !result.dlaa->submitted_rgb && result.dlaa->status.reason
              && result.dlaa->status.reason == reason;
        };
        const auto present_receipt = [&](VkResult status) {
          auto delivered = present;
          delivered.pResults = &status;
          const auto proc = window->device.device_proc;
          window->device.device_proc = +[](VkDevice, const char* name) -> PFN_vkVoidFunction {
            if (std::string_view(name) != "vkQueuePresentKHR") return nullptr;
            return reinterpret_cast<PFN_vkVoidFunction>(
                +[](VkQueue, const VkPresentInfoKHR*) -> VkResult { return VK_SUCCESS; });
          };
          const auto result = addon::vk::PresentTemporalFrame(window.get(), context.queue, nullptr, delivered);
          window->device.device_proc = proc;
          Check(result == VK_SUCCESS, "simulated WSI preserved its batch result");
          return addon::vk::ReadPresentOutputReceipt(context.device, transferred.image).dlaa;
        };
        sr::requested_mode = 3;  // Quality needs real render input.
        Check(blocked("vulkan_sr_render_input_required"), "the NR work scale cannot supply a game render grid");
        sr::requested_mode = 6;
        Check(!addon::vk::PresentDlaaBlock(*window, transferred) && addon::EffectiveNativeDlaaEnabled(),
              "the unified 1:1 mode remains eligible with scene discovery off");
        parameters.Set(NVSDK_NGX_Parameter_Depth, static_cast<void*>(nullptr));
        parameters.Set(NVSDK_NGX_Parameter_MotionVectors, static_cast<void*>(nullptr));
        parameters.Set(NVSDK_NGX_Parameter_Output, &target.ngx);
        begin_frame();
        Check(addon::vk::EvaluateBody(context.command_buffer, owner, &parameters, 0, [] {
          return NVSDK_NGX_Result_FAIL_InvalidParameter;
        }) == NVSDK_NGX_Result_FAIL_InvalidParameter, "failed game SR keeps the original SDK result");
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(!addon::vk::HasSubmittedSr(transferred), "a failed SDK call does not own the output");
        parameters.Set(NVSDK_NGX_Parameter_Color, &other.ngx);
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 12u);
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 12u);
        begin_frame();
        Check(addon::vk::EvaluateBody(context.command_buffer, owner, &parameters, 0, [&] {
          command_list.barrier(1, &target.image, &storage, &copy_dest);
          command_list.clear_unordered_access_view_float(target.view, game_clear, 0, nullptr);
          command_list.barrier(1, &target.image, &copy_dest, &storage);
          return NVSDK_NGX_Result_Success;
        }) == NVSDK_NGX_Result_Success, "the upstream game pass keeps its original result");
        addon::vk::guide_submissions.Submitted(VK_NULL_HANDLE, context.command_buffer);
        Check(!addon::vk::HasSubmittedSr(transferred), "an unaccepted recording cannot suppress Present SR");
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        addon::vk::PresentSlot unrelated{.image = other.ngx.Resource.ImageViewInfo.Image,
            .acquire_id = transferred.acquire_id};
        Check(blocked("vulkan_dlaa_upstream_sr") && !addon::vk::HasSubmittedSr(unrelated),
              "submitted game SR suppresses only the matching output without M/D");
        const auto active_sr = present_receipt(VK_SUCCESS);
        Check(active_sr.upstream_ns > 0 && !active_sr.accepted_ns && !active_sr.original_sdk
                  && active_sr.sr_token && active_sr.sr_token == addon::vk::features.at(owner).ngx.sr_binding.token
                  && active_sr.source == sr::Source::NATIVE && active_sr.size.render_width == 12
                  && active_sr.size.render_height == 12 && active_sr.size.output_width == width
                  && active_sr.size.output_height == height, "only the accepted SR viewport reports a game scale");
        ++transferred.acquire_id;
        Check(!addon::vk::HasSubmittedSr(transferred), "a later acquisition cannot borrow the SDK write");
        const auto sdk_frame = [&](uint32_t render_height, VkResult status) {
          parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, width);
          parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, render_height);
          begin_frame();
          Check(addon::vk::EvaluateBody(context.command_buffer, owner, &parameters, 0, [] {
            return NVSDK_NGX_Result_Success;
          }) == NVSDK_NGX_Result_Success, "recorded SDK write");
          SubmitAndWait(context);
          addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
          const auto receipt = present_receipt(status);
          ++transferred.acquire_id;
          return receipt;
        };
        sr::requested_mode = 3;
        const auto partial = sdk_frame(0u, VK_SUCCESS);
        Check(partial.upstream_ns && !partial.size.Valid() && !partial.sr_token, "a missing viewport axis never borrows the allocation");
        Check(!sdk_frame(height - 1, VK_SUCCESS).size.NativeSize(), "one equal axis is not DLAA");
        Check(sdk_frame(height, VK_SUCCESS).size.NativeSize(), "a successful explicit 1:1 viewport is measurable");
        const auto dropped = sdk_frame(height, VK_ERROR_OUT_OF_DATE_KHR);
        Check(!dropped.upstream_ns && !dropped.size.Valid(), "rejected WSI output cannot retain a previous scale");
        sr::requested_mode = 6;
        auto second = std::make_shared<addon::vk::PresentWindow>();
        second->device = window->device;
        second->extent = window->extent;
        second->dlaa_color = true;
        second->images.emplace_back(std::move(unrelated));
        addon::vk::present_windows.windows.emplace(other_chain, second);
        sr::FrameVk fallback{.source = sr::Source::FFX, .command_buffer = context.command_buffer, .device = context.device,
            .output = {.image = mock.game_output, .range = output.ngx.Resource.ImageViewInfo.SubresourceRange,
                       .width = width, .height = height},
            .output_width = width, .output_height = height};
        begin_frame();
        sr::ObserveUpstreamVk(fallback);
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(!addon::vk::HasSubmittedSr(transferred) && !addon::vk::HasSubmittedSr(second->images.front()),
              "a same-size SDK intermediate cannot choose between two outputs");
        second->images.front().presented_acquire = second->images.front().acquire_id;
        begin_frame();
        fallback.output.x = 1;
        sr::ObserveUpstreamVk(fallback);
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(!addon::vk::HasSubmittedSr(transferred), "partial SDK output does not own a whole presentation");
        begin_frame();
        fallback.output.x = 0;
        fallback.output.view = other.ngx.Resource.ImageViewInfo.ImageView;
        sr::ObserveUpstreamVk(fallback);
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(!addon::vk::HasSubmittedSr(transferred), "the SDK output view must belong to the reported image");
        begin_frame();
        fallback.output.view = output.ngx.Resource.ImageViewInfo.ImageView;
        fallback.render_width = 8;
        fallback.render_height = 8;
        command_list.barrier(1, &output.image, &storage, &copy_dest);
        command_list.clear_unordered_access_view_float(output.view, game_clear, 0, nullptr);
        command_list.barrier(1, &output.image, &copy_dest, &storage);
        sr::ObserveUpstreamVk(fallback);
        Check(!addon::vk::HasSubmittedSr(transferred), "original SDK success still requires queue acceptance");
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(blocked("vulkan_dlaa_upstream_sr") && !addon::vk::HasSubmittedSr(second->images.front()),
              "an idle sibling cannot hide an accepted original SDK write from Present SR");
        addon::vk::present_windows.windows.erase(other_chain);
        const auto original_sr = present_receipt(VK_SUCCESS);
        Check(original_sr.upstream_ns && original_sr.original_sdk && !original_sr.sr_token && original_sr.source == sr::Source::FFX
                  && original_sr.size.render_width == 8 && original_sr.size.render_height == 8
                  && original_sr.size.output_width == width && original_sr.size.output_height == height,
              "original SDK output retains its own confirmed extent");

        // Turn on SR after the upstream queue submission, before presenting
        // the same acquired image. No guide reader or scanner is running.
        window->module = std::make_shared<renodx::addons::dlss5::temporal_backend::client::Module>();
        window->dlaa_device = renodx::addons::dlss5::temporal::vulkan::DlaaDeviceAvailability::READY;
        window->dlaa_queue_flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        // Both outputs acquired an image. Only one can hot-enable SR, but
        // that capability says nothing about who owns an SDK intermediate.
        ++transferred.acquire_id;
        ++second->images.front().acquire_id;
        addon::vk::present_windows.windows.emplace(other_chain, second);
        sr::enabled = false;
        begin_frame();
        sr::ObserveUpstreamVk(fallback);
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        sr::enabled = true;
        Check(!addon::vk::PresentDlaaBlock(*window, transferred) && !addon::vk::SubmittedGameSr(transferred)
                  && !addon::vk::HasSubmittedSr(second->images.front()), "hot enable cannot claim an ambiguous SDK write");
        addon::vk::present_windows.windows.erase(other_chain);
        for (const auto source : {sr::Source::NATIVE, sr::Source::FFX, sr::Source::XESS}) {
          ++transferred.acquire_id;
          Check(!addon::vk::PresentDlaaBlock(*window, transferred), "new acquisition releases the previous SR writer");
          sr::enabled = false;
          begin_frame();
          const auto& written = (source == sr::Source::NATIVE ? target : output);
          command_list.barrier(1, &written.image, &storage, &copy_dest);
          command_list.clear_unordered_access_view_float(written.view, game_clear, 0, nullptr);
          command_list.barrier(1, &written.image, &copy_dest, &storage);
          if (source == sr::Source::NATIVE) {
            Check(addon::vk::EvaluateBody(context.command_buffer, owner, &parameters, 0, [] {
              return NVSDK_NGX_Result_Success;
            }) == NVSDK_NGX_Result_Success, "NGX pass-through with SR off");
          } else {
            auto upstream = fallback;
            upstream.source = source;
            sr::ObserveUpstreamVk(upstream);
          }
          SubmitAndWait(context);
          addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
          sr::enabled = true;
          bool exact = false;
          const auto guides = addon::vk::SubmittedPresentGuides(transferred, exact);
          const auto game = addon::vk::SubmittedGameSr(transferred);
          Check(blocked("vulkan_dlaa_upstream_sr") && game && game->source == source && !guides.HasMotion()
                    && !guides.depth.buffer, "hot enable must not duplicate the game's SR or copy M/D");
          Check(present_receipt(VK_SUCCESS).upstream_ns, "hot enable retains the accepted game SR receipt");
        }
        window->module.reset();
        sr::enabled = false;
        ++transferred.acquire_id;
        begin_frame();
        sr::ObserveUpstreamVk(fallback);
        SubmitAndWait(context);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        Check(!addon::vk::HasSubmittedSr(transferred), "an inactive output without Present SR needs no reader");
        // Original FFX uses a real transfer and queue. Only the SDK return and WSI slot are simulated.
        const auto previous_hook = addon::hook_point.exchange(addon::kHookPresent);
        const bool previous_ready = addon::temporal_vulkan_present_ready.exchange(true);
        const bool previous_nr = std::exchange(window->nr_capable, true);
        addon::enabled = true;
        sr::enabled = false;
        scene::SetEnabled(false);
        fallback.context = uintptr_t{1};
        game_inputs::abi::ffx::DispatchUpscale raw{};
        raw.commandList = context.command_buffer;
        raw.depth.resource = depth.ngx.Resource.ImageViewInfo.Image;
        raw.depth.description.format = 28;
        raw.motionVectors.resource = motion.ngx.Resource.ImageViewInfo.Image;
        raw.motionVectors.description.format = 6;
        for (auto* resource : {&raw.depth, &raw.motionVectors}) {
          resource->description.width = width;
          resource->description.height = height;
          resource->state = game_inputs::abi::ffx::kStateComputeRead;
        }
        raw.renderSize = {8, 8};
        const auto sampled_image = [](const auto& source) {
          const auto& plane = source.ngx.Resource.ImageViewInfo;
          return sr::ResourceVk{.image = plane.Image, .format = plane.Format, .range = plane.SubresourceRange,
              .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .width = plane.Width, .height = plane.Height};
        };
        fallback.depth = sampled_image(depth);
        fallback.motion = sampled_image(motion);
        fallback.depth_inverted = true;
        fallback.mv_scale_x = -2.f;
        fallback.mv_scale_y = 4.f;
        fallback.jitter_x = .25f;
        fallback.jitter_y = -.125f;
        raw.motionVectorScale = {-2.f, 4.f};
        raw.jitterOffset = {.25f, -.125f};
        game_inputs::CallVk inputs;
        Check(!game_inputs::ReadFfxVk(raw, {true, game_inputs::abi::ffx::kDepthInverted, width, height}, inputs),
              "upstream FFX decoder recognizes the SDK images and declared motion units");
        const auto prepare = [&](const auto& call) {
          // Run the host callback, keeping real detour installation disabled on reset.
          const auto hooks = addon::hooks_enabled.exchange(true);
          auto finish = sr::original_inputs_vk.wanted() ? sr::original_inputs_vk.prepare(fallback, call)
                                                        : sr::provider_activity::FinishVk{};
          addon::hooks_enabled = hooks;
          return finish;
        };
        enum class FieldCase { PAIR, RESET, NO_SCALE, NO_MOTION, NO_DEPTH, BAD_JITTER, NOT_JITTERED, FG_ONLY, TWO_OUTPUTS };
        struct SdkCase { bool success, intermediate, xess = false; FieldCase fields = FieldCase::PAIR; };
        addon::vk::PresentTexture padded(&device, {width + 8, height + 8}, format::r8g8b8a8_unorm, true);
        const auto prior_lite = addon::lite_automatic_requested.load();
        const auto prior_passes = addon::stack_passes.load();
        const auto prior_scale = addon::nr_resolution_scale.load();
        const auto prior_follow = addon::nr_follow_input_res.load();
        for (const auto [success, intermediate, xess, fields] : {SdkCase{false, false}, SdkCase{true, false},
            SdkCase{true, false, false, FieldCase::FG_ONLY}, SdkCase{true, true, false, FieldCase::FG_ONLY},
            SdkCase{false, true}, SdkCase{true, true}, SdkCase{true, true, false, FieldCase::RESET},
            SdkCase{true, true, false, FieldCase::NO_SCALE},
            SdkCase{true, true, false, FieldCase::NO_MOTION}, SdkCase{true, true, false, FieldCase::NO_DEPTH},
            SdkCase{true, true, false, FieldCase::BAD_JITTER}, SdkCase{true, true, false, FieldCase::NOT_JITTERED},
            SdkCase{true, true, false, FieldCase::TWO_OUTPUTS}, SdkCase{true, true, true}}) {
          auto& sdk_output = intermediate ? output : target;
          if (xess) {
            const auto view = [](const sr::ResourceVk& sdk) {
              return game_inputs::abi::xess::VkView{vk_test::ApiHandle(sdk.view), vk_test::ApiHandle(sdk.image),
                  VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, static_cast<int32_t>(sdk.format), sdk.width, sdk.height};
            };
            fallback.source = sr::Source::XESS;
            fallback.depth.view = depth.ngx.Resource.ImageViewInfo.ImageView;
            fallback.motion.view = motion.ngx.Resource.ImageViewInfo.ImageView;
            const game_inputs::abi::xess::VkExecuteParams request{.velocity = view(fallback.motion), .depth = view(fallback.depth),
                .jitterOffsetX = fallback.jitter_x, .jitterOffsetY = fallback.jitter_y, .inputWidth = 8, .inputHeight = 8};
            Check(!game_inputs::ReadXessVk(request, {true, game_inputs::abi::xess::kInvertedDepth, width, height,
                      fallback.mv_scale_x, fallback.mv_scale_y}, inputs), "decode the game's XeSS views");
            inputs.command = context.command_buffer;
          }
          const auto& destination = xess ? padded.image : sdk_output.image;
          const auto& view = xess ? padded.view : sdk_output.view;
          fallback.output.image = device.NativeImage(destination);
          fallback.output.view = vk_test::NativeHandle<VkImageView>(view.handle);
          if (xess) {
            fallback.output.width = width + 8;
            fallback.output.height = height + 8;
            fallback.output.x = 3;
            fallback.output.y = 4;
            fallback.motion.x = 2;
            fallback.depth.y = 1;
            addon::lite_automatic_requested = true;
            addon::hook_point = addon::kHookRender;
            addon::stack_passes = 1;
            addon::nr_follow_input_res = false;
            addon::nr_resolution_scale = renodx::addons::dlss5::profiles::kLiteResolutionScale;
            Check(addon::LiteAutomatic(), "Lite can receive an original SDK's fields at Present");
          }
          ++transferred.acquire_id;
          begin_frame();
          const bool transfer_motion = fields == FieldCase::NO_DEPTH;
          fallback.motion.layout = transfer_motion ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
          auto request = transfer_motion ? sr::provider_activity::IndependentInputsVk(fallback, inputs.runtime) : inputs;
          const bool fg_only = fields == FieldCase::FG_ONLY;
          const bool two_outputs = fields == FieldCase::TWO_OUTPUTS;
          if (two_outputs) {
            second->module = std::make_shared<renodx::addons::dlss5::temporal_backend::client::Module>();
            second->dlaa_device = window->dlaa_device;
            second->dlaa_queue_flags = window->dlaa_queue_flags;
            addon::vk::present_windows.windows.emplace(other_chain, second);
            const auto nr = addon::vk::FindSrTarget(context.device, fallback.output.image, {width, height}, {.nr = true}, true, false);
            Check(nr.owner == window && nr.copy_guides, "a hot-capable sibling cannot displace the only NGX guide reader");
          }
          if (fg_only) {
            auto general = raw;
            general.depth.state = game_inputs::abi::ffx::kStateUnorderedAccess;
            Check(!game_inputs::ReadFfxVk(general, {true, game_inputs::abi::ffx::kDepthInverted, width, height}, request)
                      && request.depth.layout == VK_IMAGE_LAYOUT_GENERAL,
                  "FFX exposes incoming GENERAL depth separately from read-only motion");
            fallback.depth.layout = VK_IMAGE_LAYOUT_GENERAL;
          }
          if (success && !intermediate && fields == FieldCase::PAIR) {
            auto* shadow = addon::vk::Shadow(&command_list);
            using State = addon::vk::ComputeShadow::ImageState;
            for (const auto conflict : {State{VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_ASPECT_COLOR_BIT},
                                         State{VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT},
                                         State{VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, true}}) {
              shadow->image_states[depth.image.handle] = shadow->image_states[motion.image.handle] = conflict;
              Check(!prepare(request), "discard, mismatched layout and ownership transfer override the SDK");
            }
            shadow->image_states.erase(depth.image.handle);
            shadow->image_states.erase(motion.image.handle);
          }
          for (const auto* guide : {&depth, &motion}) {
            command_list.barrier(1, &guide->image, &sampled, &copy_dest);
            const float values[] = {.25f, -.5f, 0.f, 0.f};
            command_list.clear_unordered_access_view_float(guide->view, values, 0, nullptr);
            const auto ready = transfer_motion && guide == &motion ? copy_source : sampled;
            command_list.barrier(1, &guide->image, &copy_dest, &ready);
            const VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .newLayout = ready == copy_source ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = guide->ngx.Resource.ImageViewInfo.Image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            addon::vk::ObserveImageBarriers(context.command_buffer, 1, &transition);
          }
          if (fg_only || xess) {
            if (fg_only) command_list.barrier(1, &depth.image, &sampled, &storage);
            SubmitAndWait(context);
            if (xess) addon::vk::ForgetCommandList(&command_list);
            begin_frame();
            const auto* shadow = static_cast<reshade::api::command_list&>(command_list).get_private_data<addon::vk::ComputeShadow>();
            Check(xess ? !shadow : shadow && !shadow->image_states.contains(depth.image.handle)
                                       && !shadow->image_states.contains(motion.image.handle),
                  "inputs prepared earlier can be the first SDK use of a fresh command list");
          }
          auto alias = inputs;
          alias.depth.image = alias.motion.image = vk_test::ApiHandle(fallback.output.image);
          Check(!prepare(alias), "the destination cannot supply either input");
          if (fields == FieldCase::RESET) {
            request.reset = true;
            request.jitterX = request.jitterY = 0.f;
          }
          if (fields == FieldCase::NO_SCALE) request.motionScaleX = 0.f;
          if (fields == FieldCase::NO_MOTION) {
            request.motion = {};
            request.motionWidth = request.motionHeight = 0;
          }
          if (transfer_motion) {
            request.depth = request.motion;
            const auto declared = std::exchange(fallback.motion.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            request.motion.layout = fallback.motion.layout;
            Check(!prepare(request), "the observed transfer source must match the SDK layout");
            request.motion.layout = fallback.motion.layout = declared;
          }
          if (fields == FieldCase::BAD_JITTER || fields == FieldCase::NOT_JITTERED) {
            request.jitterX = std::numeric_limits<float>::quiet_NaN();
            request.jitteredMotion = fields == FieldCase::BAD_JITTER;
          }
          const auto saved_engine = addon::independent_fg_startup_engine.load();
          const auto saved_model = addon::dlss_mfg_startup.load();
          const auto saved_fg = addon::independent_fg_enabled.load();
          if (fg_only) {
            namespace panel = renodx::addons::dlss5::ui::independent_fg_panel;
            addon::enabled = false;
            addon::temporal_vulkan_present_ready = window->nr_capable = false;
            addon::independent_fg_enabled = true;
            addon::independent_fg_startup_engine = addon::kDlssMfgEngine;
            addon::dlss_mfg_startup.store({.model = 1});
            Check(!prepare(request), "a requested XeSS-FG writer cannot collect fields on an unattached output");
            // Simulate the installed WSI proxy alone. No generator or display is needed.
            window->sdk.destroy = +[](void*) noexcept {};
            window->proxy = window.get();
            for (const auto model : {panel::kDlssMfgVfgModel, panel::kDlssMfgFrayxelModel}) {
              addon::dlss_mfg_startup.store({.model = model});
              Check(!prepare(request), "a color-only writer cannot reserve original SDK inputs");
            }
            addon::dlss_mfg_startup.store({.model = 1});
            if (intermediate) {
              addon::independent_fg_startup_engine = static_cast<uint32_t>(panel::Engine::AMD_FSR);
              Check(window->Output().fg && !window->Output().dxgi && addon::vk::VulkanFgGuidesRequested(),
                    "a native FSR FG proxy is the sole reader of the original SDK intermediate");
            }
          }
          const bool mixed_request = success && intermediate && !xess && fields == FieldCase::PAIR;
          if (mixed_request) {
            // Exercise the real FFX reader with NR as the only consumer.
            addon::hook_point = addon::kHookUpscaled;
            addon::pass_stage[0] = 0u;
            Check(!addon::vk::PresentNrRequested() && !prepare(request), "an Upscaled-only plan has no Present reader");
            addon::pass_stage[0] = 1u;
            Check(!addon::vk::PresentNrRequested() && !prepare(request), "a backwards plan does not request an SDK copy");
            addon::pass_stage[0] = 3u;
            addon::temporal_vulkan_present_ready = false;
            Check(addon::vk::PresentNrRequested() && !prepare(request),
                  "the host arms mixed Present before a window can accept SDK fields");
            addon::temporal_vulkan_present_ready = true;
          }
          auto finish = prepare(request);
          Check(bool(finish), "reserve one SDK copy on the active acquisition");
          const auto at = std::ranges::find_if(transferred.native_guides, [&](const auto& record) {
            return record->game_sr.original_sdk && record->prefix_color == fallback.output.image && !record->acquire
                && !record->proof->recording_ended.load();
          });
          Check(at != transferred.native_guides.end(), "SDK reservation belongs to the active recording");
          const auto record = *at;
          Check(!record->SubmittedGuides().HasMotion() && !record->SubmittedGuides().depth.buffer, "pre-call copies stay private");
          if (success) {
            const auto initial = xess ? undefined : storage;
            command_list.barrier(1, &destination, &initial, &copy_dest);
            command_list.clear_unordered_access_view_float(view, game_clear, 0, nullptr);
            command_list.barrier(1, &destination, &copy_dest, &storage);
          }
          finish(success);
          if (xess) {
            // A second game pass updates the same region without providing
            // additional M/D. Its activity still suppresses duplicate SR.
            auto repeated = fallback;
            repeated.motion = {};
            repeated.depth = {};
            command_list.barrier(1, &destination, &storage, &copy_dest);
            command_list.clear_unordered_access_view_float(view, game_clear, 0, nullptr);
            command_list.barrier(1, &destination, &copy_dest, &storage);
            sr::enabled = true;
            sr::ObserveUpstreamVk(repeated);
            sr::enabled = false;
            Check(std::ranges::count(transferred.native_guides, transferred.acquire_id,
                      &addon::vk::PresentNativeRecording::acquire) == 2,
                  "both writes to a single XeSS output were registered");
          }
          if (transfer_motion) {
            // The game can immediately reuse its source in its declared layout.
            const VkBufferImageCopy region{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                           .imageExtent = {1, 1, 1}};
            context.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
                context.command_buffer, fallback.motion.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
            command_list.barrier(1, &motion.image, &copy_source, &sampled);
          }
          if (fg_only || xess || two_outputs) {
            const auto& pair = record->guides;
            Check(pair.motion.buffer && pair.depth.buffer, "both declared layouts produced real copies");
            const VkMemoryBarrier visible{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
            context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(context.command_buffer,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &visible, 0, nullptr, 0, nullptr);
            const auto copy = context.DeviceProc<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer");
            const VkBufferCopy mv{0, 0, sizeof(float) * 2}, z{0, sizeof(float) * 2, sizeof(float)};
            copy(context.command_buffer, pair.motion.buffer, readback.buffer, 1, &mv);
            copy(context.command_buffer, pair.depth.buffer, readback.buffer, 1, &z);
          }
          Check(!record->SubmittedGuides().HasMotion() && !record->SubmittedGuides().depth.buffer,
                "SDK return alone is not queue acceptance");
          vk_test::Require(context.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(context.command_buffer),
                           "end original SDK copy");
          SubmitRecordedAndWait(context, true);
          if (fg_only || xess || two_outputs) {
            const float expected[] = {.25f, -.5f, .25f};
            Check(std::memcmp(pixels, expected, sizeof(expected)) == 0,
                  "SDK-only layouts preserve actual motion and depth across recordings");
          }
          if (transfer_motion) {
            const float expected[] = {.25f, -.5f};
            Check(std::memcmp(pixels, expected, sizeof(expected)) == 0, "original transfer source retains its motion vector");
          }
          bool exact = false;
          const auto guides = addon::vk::SubmittedPresentGuides(transferred, exact);
          if (fields == FieldCase::RESET) {
            Check(guides.game_reset && guides.HasMotion() && guides.depth.buffer
                      && guides.jitter_declared && guides.jitter_known && !guides.jitter_u && !guides.jitter_v,
                  "an SDK reset preserves this frame's motion, depth and declared zero phase");
          }
          const bool has_motion = success && fields != FieldCase::NO_SCALE && fields != FieldCase::NO_MOTION
              && fields != FieldCase::BAD_JITTER;
          const bool has_depth = success && fields != FieldCase::NO_DEPTH;
          Check(exact == (success && !intermediate) && addon::vk::HasSubmittedSr(transferred) == (success && !two_outputs)
                    && guides.HasMotion() == has_motion && (guides.depth.buffer != VK_NULL_HANDLE) == has_depth,
                "a valid SDK field survives an unavailable or unusable sibling");
          if (two_outputs) {
            Check(!addon::vk::SubmittedGameSr(transferred) && !addon::vk::HasSubmittedSr(second->images.front()),
                  "a single M/D reader does not establish SDK color ownership");
            addon::vk::present_windows.windows.erase(other_chain);
          }
          if (mixed_request) {
            Check(!exact && guides.HasMotion() && guides.depth.buffer
                      && !addon::vk::SubmittedMixedPrefix(transferred, configuration, 1),
                  "a Present suffix requests game fields without fabricating its NR predecessor");
            // Model two NR prefix receipts after the real FFX snapshot.
            // Keep this association check independent of the later GPU replay.
            auto mixed_slot = transferred;
            auto submitted = record->proof->latest.load();
            const auto append_prefix = [&] {
              auto simulated = std::make_shared<addon::vk::PresentNativeRecording>();
              simulated->acquire = mixed_slot.acquire_id;
              simulated->intermediate = true;
              simulated->prefix_color = record->prefix_color;
              simulated->mixed_configuration = configuration;
              simulated->sr_success = true;
              simulated->mixed_prefix = addon::vk::NrGroupReceipt{configuration, 1, ++submitted, 1};
              simulated->proof = std::make_shared<addon::vk::GuideSubmitProof>();
              simulated->proof->latest = submitted;
              mixed_slot.native_guides.push_back(simulated);
              return simulated;
            };
            const auto first = append_prefix();
            const auto second = append_prefix();
            std::swap(mixed_slot.native_guides.back(), mixed_slot.native_guides[mixed_slot.native_guides.size() - 2]);
            const auto* chosen = addon::vk::SubmittedMixedPrefix(mixed_slot, configuration, 1);
            Check(chosen == second.get(), "the latest complete write to a single region owns its suffix");
            const auto saved_inputs = addon::vk::SubmittedOutputGuides(mixed_slot, *chosen);
            Check(saved_inputs.motion.buffer == guides.motion.buffer && saved_inputs.depth.buffer == guides.depth.buffer,
                  "the mixed suffix reuses the original SDK snapshot on the same output");
            first->guides = guides;
            first->guides.motion = {};
            first->guides.jitter_u = .125f;
            second->guides = guides;
            second->guides.jitter_known = false;
            second->guides.motion_jittered = false;
            const auto phase = addon::vk::SubmittedOutputGuides(mixed_slot, *chosen);
            Check(phase.HasMotion() && phase.jitter_known && phase.jitter_u == .125f,
                  "a depth-only sibling supplies the missing phase of an unjittered motion writer");
            first->game_sr.output_y = 1;
            Check(!addon::vk::SubmittedMixedPrefix(mixed_slot, configuration, 1), "two atlas regions still compete");
            first->game_sr.output_y = 0;
            second->mixed_prefix.reset();
            Check(!addon::vk::SubmittedMixedPrefix(mixed_slot, configuration, 1),
                  "an incomplete later writer does not inherit the earlier NR receipt");
            addon::hook_point = addon::kHookPresent;
          }
          if (success) {
            Check((!has_depth || guides.depth_inverted)
                      && (!has_motion || (guides.motion_to_uv_x == -.25f && guides.motion_to_uv_y == .5f))
                      && guides.jitter_declared && guides.jitter_known == std::isfinite(request.jitterX)
                      && (!guides.jitter_known || (guides.jitter_u == request.jitterX / request.renderWidth
                          && guides.jitter_v == request.jitterY / request.renderHeight)),
                  "upstream motion units, jitter availability and depth direction survive transfer");
            if (fg_only) {
              auto selected = guides;
              const auto key = addon::vk::SceneOutput(window->identity);
              const auto plan = selected.Select({.output = key,
                  .source = {.kind = addon::present_frame_policy::SourceKind::APPLICATION, .source = key.swapchain,
                      .generation = key.generation, .sequence = transferred.acquire_id, .output_epoch = key.generation},
                  .region = {0, 0, width, height}}, {.fg = true, .allow_estimation = true}, exact);
              Check(plan.native_motion && plan.native_depth && !plan.estimate_motion && !plan.nr_usable
                        && selected.HasMotion() && selected.depth.buffer,
                    "without NR the active FG reader can select the original FFX pair after queue acceptance");
              window->proxy = nullptr;
              window->sdk.destroy = nullptr;
              addon::dlss_mfg_startup.store(saved_model);
              addon::independent_fg_startup_engine = saved_engine;
              addon::independent_fg_enabled = saved_fg;
              addon::temporal_vulkan_present_ready = window->nr_capable = true;
              addon::enabled = true;
            }
            if (xess) Check(addon::vk::TakeLitePresentVk(*window, transferred),
                            "the padded original XeSS output has no pre-SR NR delivery to veto Lite");
            SubmitRecordedAndWait(context, true);
            const auto replay = addon::vk::SubmittedPresentGuides(transferred, exact);
            Check(!replay.HasMotion() && !replay.depth.buffer,
                  "a real command-buffer replay revokes original SDK guides");
            if (fg_only) {
              begin_frame();
              command_list.barrier(1, &depth.image, &storage, &sampled);
              SubmitAndWait(context);
              fallback.depth.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            if (xess) {
              // The same padded output also owns SR when no guide can be copied.
              ++transferred.acquire_id;
              begin_frame();
              command_list.barrier(1, &destination, &storage, &copy_dest);
              command_list.clear_unordered_access_view_float(view, game_clear, 0, nullptr);
              command_list.barrier(1, &destination, &copy_dest, &storage);
              auto no_guides = fallback;
              no_guides.motion = {};
              no_guides.depth = {};
              no_guides.OriginalPhase(true, 0.f, 0.f);
              sr::enabled = true;
              sr::ObserveUpstreamVk(no_guides);
              Check(!addon::vk::HasSubmittedSr(transferred), "the padded SDK write still awaits its queue");
              SubmitAndWait(context);
              addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
              const auto accepted = addon::vk::SubmittedGameSr(transferred);
              const auto phase_only = addon::vk::SubmittedPresentGuides(transferred, exact);
              Check(phase_only.game_reset && phase_only.jitter_declared && phase_only.jitter_known
                        && !phase_only.jitter_u && !phase_only.jitter_v && !phase_only.HasMotion() && !phase_only.depth.buffer,
                    "an output-only XeSS submission preserves the reset and the declared zero phase");
              Check(blocked("vulkan_dlaa_upstream_sr") && accepted && accepted->original_sdk
                        && accepted->size.output_width == width && accepted->size.output_height == height,
                    "a full XeSS region excludes a second SR even without any guide reader");
              sr::enabled = false;
            }
          }
        }
        addon::lite_automatic_requested = prior_lite;
        addon::stack_passes = prior_passes;
        addon::nr_resolution_scale = prior_scale;
        addon::nr_follow_input_res = prior_follow;
        // A native depth must not silence an independently missing M. Use
        // the same real RG32F image and queue as the original SDK cases.
        scene::SetEnabled(true);
        addon::hook_point = addon::kHookPresent;
        ++transferred.acquire_id;
        addon::vk::AdvanceAttachmentDepthFrame(window->identity, window->extent, transferred.acquire_id, true, true, true);
        const auto& mv = motion.ngx.Resource.ImageViewInfo;
        const auto velocity = addon::vk::AttachmentDepthUse{.key = reinterpret_cast<uint64_t>(mv.Image),
            .extent = window->extent, .draws = ::scene_feed::live_policy::kMinSceneDraws};
        begin_frame();
        Check(addon::vk::RecordAttachmentDepth(context.command_buffer, mv.Image, mv.Format, mv.SubresourceRange,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, {{0, 0}, window->extent}, std::nullopt, 0, &velocity),
              "an SDK depth does not block the independent motion copy");
        const auto* raw_motion = transferred.attachment_depth.back().get();
        auto secondary = make_image(format::r32g32_float, VK_FORMAT_R32G32_SFLOAT, false);
        command_list.barrier(1, &secondary.image, &undefined, &copy_dest);
        const float second_xy[4]{-.5f, .25f, 0, 0};
        command_list.clear_unordered_access_view_float(secondary.view, second_xy, 0, nullptr);
        command_list.barrier(1, &secondary.image, &copy_dest, &sampled);
        const auto& other_mv = secondary.ngx.Resource.ImageViewInfo;
        auto runner = velocity;
        runner.key = reinterpret_cast<uint64_t>(other_mv.Image);
        --runner.draws;
        Check(addon::vk::RecordAttachmentDepth(context.command_buffer, other_mv.Image, other_mv.Format,
                  other_mv.SubresourceRange, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, {{0, 0}, window->extent},
                  std::nullopt, 0, &runner), "record a second velocity from the same acquisition");
        const auto* raw_alternate = transferred.attachment_depth.back().get();
        Check(raw_motion->guides.candidate.buffer && !raw_motion->guides.HasMotion(),
              "raw channels stay private until the GPU verifies the encoding");
        const VkMemoryBarrier available{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
        context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(context.command_buffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &available, 0, nullptr, 0, nullptr);
        const VkBufferCopy channels{0, 0, sizeof(float) * 2};
        context.DeviceProc<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer")(context.command_buffer,
            raw_motion->guides.candidate.buffer, readback.buffer, 1, &channels);
        const VkBufferCopy other_channels{0, sizeof(float) * 2, sizeof(float) * 2};
        context.DeviceProc<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer")(context.command_buffer,
            raw_alternate->guides.candidate.buffer, readback.buffer, 1, &other_channels);
        SubmitAndWait(context);
        device.destroy_resource_view(secondary.view);
        device.destroy_resource(secondary.image);
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        const float xy[] = {.25f, -.5f};
        addon::vk::vulkan_backend::NativeGuides mixed_fields;
        mixed_fields.depth.buffer = readback.buffer;
        addon::vk::FillAttachmentDepth(transferred, mixed_fields);
        Check(mixed_fields.depth.buffer == readback.buffer && mixed_fields.candidate.buffer
                  && mixed_fields.candidate_key && !mixed_fields.HasMotion() && std::memcmp(pixels, xy, sizeof(xy)) == 0,
              "the SDK D and submitted raw M keep independent storage and source identity");
        Check(mixed_fields.other_candidate.buffer == raw_alternate->guides.candidate.buffer
                  && mixed_fields.other_candidate_key != mixed_fields.candidate_key
                  && std::memcmp(pixels + sizeof(xy), second_xy, sizeof(xy)) == 0,
              "both velocity images stay attached to this acquired color without overriding SDK depth");
        {
          using Verdict = ::scene_feed::live_policy::AuditState;
          std::scoped_lock lock(addon::vk::attachment_depth_mutex);
          auto& state = addon::vk::attachment_depth_windows.at({window->identity.device, window->identity.generation});
          const auto rank = [&](VkFormat format) { return state.Priority(velocity.key, addon::vk::VelocityRankVk(format)); };
          state.MotionJudged(mixed_fields.candidate_key, Verdict::eRejected);
          Check(rank(mv.Format) && rank(mv.Format) < addon::vk::VelocityRankVk(VK_FORMAT_R16G16B16A16_SNORM),
                "a rejected high-rank candidate yields to an untested attachment without losing its retry");
          state.MotionJudged(mixed_fields.candidate_key, Verdict::eProven);
          state.MotionJudged(mixed_fields.other_candidate_key, Verdict::eRejected);
          Check(rank(mv.Format) > addon::vk::VelocityRankVk(VK_FORMAT_R16G16_SFLOAT),
                "a verified motion image stays ahead of higher format ranks");
        }
        scene::SetEnabled(false);
        addon::vk::vulkan_backend::NativeGuides withdrawn;
        addon::vk::FillAttachmentDepth(transferred, withdrawn);
        Check(!withdrawn.candidate.buffer && !withdrawn.other_candidate.buffer,
              "disabling discovery withdraws both submitted candidates");
        addon::vk::ForgetAttachmentDepthWindow(window->identity);
        addon::enabled = false;
        window->nr_capable = previous_nr;
        addon::temporal_vulkan_present_ready = previous_ready;
        addon::hook_point = previous_hook;
        release_transfer_resources();
      } catch (...) {
        release_transfer_resources();
        throw;
      }

      cleanup();
      std::cout << "PASS NATIVE_GPU+MOCK Vulkan mixed AfterSR->Present groups 12x12 + 8x8, actual output 16x16;"
                   " same-color/acquire/config/queue receipt, unique submitted source after post-processing,"
                   " competing/incomplete/failed sources, whole-copy ordering, reverse-recorded overwrite and logical-pass settings;"
                   " unified SR preset and SDK ownership with scene discovery off; simulated WSI slot\n";
      return;
    }

    if (foveated) {
      auto queue_owner = std::make_shared<addon::vk::NativeWsiDevice>();
      queue_owner->dispatch.submit = context.DeviceProc<PFN_vkQueueSubmit>("vkQueueSubmit");
      const auto get_families = context.InstanceProc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
          "vkGetPhysicalDeviceQueueFamilyProperties");
      uint32_t family_count = 0;
      get_families(context.physical, &family_count, nullptr);
      std::vector<VkQueueFamilyProperties> families(family_count);
      get_families(context.physical, &family_count, families.data());
      queue_owner->dispatch.instance = context.instance;
      queue_owner->dispatch.physical = context.physical;
      queue_owner->dispatch.device = context.device;
      queue_owner->dispatch.instance_proc = context.InstanceProc<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
      queue_owner->dispatch.device_proc = context.InstanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
      queue_owner->dispatch.game_queue = context.queue;
      queue_owner->dispatch.queue_family = context.queue_family;
      const std::array queues{VkDeviceQueueCreateInfo{
          .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = context.queue_family,
          .queueCount = 1}};
      queue_owner->borrowed_primary.Capture(families, queues);
      queue_owner->borrowed_primary.ObservePool(context.command_pool, {.queueFamilyIndex = context.queue_family});
      queue_owner->borrowed_primary.ObserveAllocation(
          {.commandPool = context.command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY}, std::array{submit_buffer});
      queue_owner->borrowed_primary.ObserveQueue(context.queue_family, 0, 0, context.queue);
      addon::vk::native_wsi_devices.emplace(context.device, queue_owner);
      addon::vk::native_wsi_queues.emplace(context.queue, queue_owner);
      Check(addon::vk::BorrowedPrimaryQueue(context.device, submit_buffer) == context.queue, "own actual Vulkan fixture queue");

      addon::vk::real_barrier = context.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
      const auto frame = [&](bool spatial, bool one_time, float jitter_x, bool observe = false) {
        addon::nr_foveated_enabled = spatial;
        parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, jitter_x);
        begin_frame(one_time);
        // Observe genuine layout transitions; a same-layout barrier cannot prove image aspects.
        std::array<VkImageMemoryBarrier, 2> barriers{};
        size_t barrier_index = 0;
        for (const auto* guide : {&depth, &motion}) {
          barriers[barrier_index++] = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
              .srcAccessMask = VK_ACCESS_SHADER_READ_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
              .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              .newLayout = VK_IMAGE_LAYOUT_GENERAL,
              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
              .image = guide->ngx.Resource.ImageViewInfo.Image,
              .subresourceRange = guide->ngx.Resource.ImageViewInfo.SubresourceRange};
        }
        addon::vk::HookedBarrier(context.command_buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers.data());
        for (auto& barrier : barriers) std::swap(barrier.oldLayout, barrier.newLayout);
        addon::vk::HookedBarrier(context.command_buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers.data());
        record_frame(&command_list, nullptr, true);
        auto& timing = addon::vk::spatial_monitor;
        if (observe) {
          Check(timing.recording != nullptr && timing.pending.valid && timing.recording->latest.load() == 0,
                "Vulkan F11 fixture recorded a sample before submitting");
          timing.Poll(addon::SteadyNowNs());
          Check(!timing.completed.valid, "recording alone did not publish Vulkan F11");
        }
        SubmitAndWait(context);
        // The fixture owns the actual queue and reports only a proven submission.
        addon::vk::guide_submissions.Submitted(context.queue, context.command_buffer);
        if (observe) {
          Check(timing.recording->latest.load() != 0 && !timing.recording->recording_ended.load(),
                "Vulkan F11 fixture accepted a real submit but did not retire the recording");
          timing.Poll(addon::SteadyNowNs());
          Check(!timing.completed.valid, "accepted and GPU-finished submit cannot publish before Vulkan recording retirement");
          vk_test::Require(addon::vk::HookedResetCommandBuffer(context.command_buffer, 0),
                           "retire measured Vulkan F11 recording");
          Check(timing.recording->recording_ended.load(), "actual native Vulkan reset retired the measured recording");
          timing.Poll(addon::SteadyNowNs());
          Check(timing.recording == nullptr && timing.completed.valid && !timing.pending.valid,
                "Vulkan F11 published its completed recording exactly once");
        }
      };
      namespace spatial_layout = renodx::addons::dlss5::foveated_nr;
      spatial_config_writes.clear();
      addon::kSetFoveatedCenterX.Commit(32.f);
      addon::kSetFoveatedCenterY.Commit(62.f);
      addon::kSetFoveatedTransitionWidth.Commit(8.f);
      addon::kSetFoveatedOuterDensity.Commit(145.f);
      const spatial_layout::LayoutSettings expected{.center_x = 32u, .center_y = 62u, .transition = 8u, .outer_density = 145u};
      const auto compact = addon::FoveatedWorkSize({width, height}, spatial_layout::MakeCenterAxes(expected));
      const std::vector<std::pair<std::string, std::string>> writes{
          {"NRFoveatedCenterX", "32"}, {"NRFoveatedCenterY", "62"},
          {"NRFoveatedTransitionWidth", "8"}, {"NRFoveatedOuterDensity", "145"}};
      Check(addon::ReadFoveatedLayout() == expected && compact.width == 13u && compact.height == 13u
                && spatial_config_writes == writes,
            "the production Vulkan probe uses and persists the offset, transition and peripheral density");
      const auto verify = [&](bool spatial, int reset) {
        Check(mock.evaluates.size() == 1 && mock.evaluates[0].reset == reset, "Vulkan model evaluated with expected reset");
        const auto& recorded = mock.spatial;
        const auto expected_width = (spatial ? compact.width : width);
        const auto expected_height = (spatial ? compact.height : height);
        Check(mock.last_grid.width == expected_width && mock.last_grid.height == expected_height,
              "Vulkan model received expected physical grid");
        for (const auto& image : recorded.images) {
          const auto desc = device.get_resource_desc({vk_test::ApiHandle(image.Image)});
          Check(image.ImageView != VK_NULL_HANDLE && image.Width == expected_width && image.Height == expected_height
                    && desc.texture.width == image.Width && desc.texture.height == image.Height,
                "Vulkan proxy/neural/M/D native views and backing images match the model grid");
        }
        Check(recorded.images[0].Format == VK_FORMAT_R16G16B16A16_SFLOAT
                  && recorded.images[1].Format == VK_FORMAT_R16G16B16A16_SFLOAT
                  && recorded.images[3].Format == VK_FORMAT_R32_SFLOAT
                  && recorded.images[2].Format == (spatial ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R32G32_SFLOAT),
              "Vulkan model received the expected actual Color/Output/M/D formats");
        Check((recorded.images[2].Image == motion.ngx.Resource.ImageViewInfo.Image) != spatial
                  && (recorded.images[3].Image == depth.ngx.Resource.ImageViewInfo.Image) != spatial,
              "Vulkan compact guide bindings are physically distinct from native inputs");
        Check(recorded.scale_x == (spatial ? 1.f : 0.5f) && recorded.scale_y == (spatial ? 1.f : 0.75f),
              "Vulkan compact motion uses model pixels while ordinary preserves original scale");
        if (spatial) {
          Check(recorded.has_jitter && recorded.jitter_x == 0.f && recorded.jitter_y == 0.f,
                "Vulkan compact jitter is absorbed into the guides");
        }
        for (size_t offset = 0; offset < output_size; offset += pixel_size) {
          Check(pixels[offset + 3] == sdr_color[3] && pixels[offset] != sdr_color[0],
                "Vulkan final output contains an actual edit and retains game alpha at every pixel");
        }
      };
      frame(false, true, 0.25f);
      Check(mock.evaluates.empty() && unchanged_output(), "ordinary Vulkan create does not edit the warmup frame");
      frame(false, true, -0.25f);
      verify(false, 1);
      frame(true, true, 0.25f);
      Check(mock.evaluates.empty() && unchanged_output(), "compact Vulkan create does not edit the warmup frame");
      if (foveated_monitor) {
        addon::monitor_requested = true;
        frame(true, true, -0.25f, true);
        verify(true, 1);
        const auto& completed = addon::vk::spatial_monitor.completed;
        const auto& pass = completed.passes[0];
        const auto expected_layout = renodx::addons::dlss5::gpu_timers::SpatialLayout::CENTER;
        Check(pass.spatial.layout == expected_layout && pass.spatial.global_width == width
                  && pass.spatial.global_height == height && pass.width == mock.last_grid.width
                  && pass.height == mock.last_grid.height
                  && completed.identity.source_generation == feature.ngx.source_generation
                  && completed.measured_ns >= completed.recorded_ns,
              "Vulkan F11 exposes the completed compact model grid, unchanged global cap and actual source");
        const bool timestamps = families.at(context.queue_family).timestampValidBits != 0;
        if (timestamps) {
          Check(completed.samples == 1 && completed.total_us > 0 && completed.eval_us <= completed.total_us
                    && completed.eval_us == pass.eval_us && completed.total_us == pass.total_us,
                "Vulkan F11 delivers real Evaluate and Total measurements on a timestamp-capable queue");
        } else {
          Check(completed.samples == 0 && completed.total_us == 0 && completed.eval_us == 0,
                "Vulkan F11 retains completion without timings on a timestamp-incapable queue");
        }
        std::cout << "Vulkan F11: cap=" << width << 'x' << height << " model=" << pass.width << 'x' << pass.height
                  << " timestamp_bits=" << families.at(context.queue_family).timestampValidBits
                  << " eval_us=" << completed.eval_us << " total_us=" << completed.total_us << '\n';
        cleanup();
        std::cout << "PASS NATIVE_GPU+MOCK: Vulkan F11 spatial receipt submit=pending reset=confirmed physical-model=yes\n";
        return;
      }
      frame(true, true, -0.25f);
      verify(true, 1);
      frame(true, true, 0.25f);
      verify(true, 0);
      frame(true, false, -0.25f);
      Check(mock.evaluates.empty() && unchanged_output(), "replayable recording falls back to ordinary Vulkan create");
      frame(true, false, 0.25f);
      verify(false, 1);
      cleanup();
      std::cout << "PASS NATIVE_GPU+MOCK: Vulkan After SR Foveated compact-guides=yes alpha-exact=yes steady=yes replay=uniform\n";
      return;
    }

    auto* const first = mock.Handle(0);
    auto* const failed = mock.Handle(1);
    auto* const third = mock.Handle(2);
    Check(submitted_frame() == NrDeclineReason::kSlotWarmupMaturation, "first Vulkan slot has a warmup frame");
    if (hdr_zero_prefix) {
      const auto original_is_sampled = [&] {
        return feature.worksets.front().scratch[0].state[addon::vk::kWork0] == sampled;
      };
      Check(submitted_frame() == NrDeclineReason::kCount && mock.evaluates.empty(),
            "HDR zero-strength prefix copies while the second pass matures");
      Check(original_is_sampled(), "HDR reference returns to a sampled layout before pedestal reduce and commit");
      const auto mature = submitted_frame();
      std::cout << "HDR mature: decline=" << static_cast<int>(mature) << " evaluates=" << mock.evaluates.size()
                << " unchanged=" << unchanged_output() << '\n';
      Check(mature == NrDeclineReason::kCount, "HDR matures after its zero-strength prefix");
      expect_evaluates({{failed, 1}}, "only the HDR second pass evaluates");
      Check(submitted_frame(failed) == NrDeclineReason::kFailureBackoff && *marker == kFaultMarker && unchanged_output(),
            "failed HDR frame preserves the original FP16 pixels even after the copied prefix");
      Check(submitted_frame() == NrDeclineReason::kCount && mock.evaluates.empty() && original_is_sampled(),
            "HDR recovery prefix restores its sampled layout during the rebuild frame");
      Check(submitted_frame() == NrDeclineReason::kCount && !unchanged_output(), "HDR recovery resumes edited output");
      expect_evaluates({{third, 1}}, "the rebuilt HDR second pass receives Reset");

      const auto pq = addon::vk::FrameSourceUnits(2, VK_COLOR_SPACE_HDR10_ST2084_EXT);
      const auto scrgb = addon::vk::FrameSourceUnits(1, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
      Check(addon::V6EncodingConstant(pq) == 4u && pq.absolute && pq.unit_nits == 10000.f
                && addon::V6EncodingConstant(scrgb) == 1u && scrgb.absolute && scrgb.unit_nits == 80.f
                && !addon::vk::FrameSourceUnits(1, VK_COLOR_SPACE_MAX_ENUM_KHR).absolute,
            "only a declared Vulkan HDR swapchain supplies absolute PQ primaries or scRGB units");
      addon::linear_unit_nits = 125.f;
      Check(addon::vk::FrameSourceUnits(1, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT).unit_nits == 125.f,
            "an explicit linear source unit overrides the swapchain default");
      addon::source_encoding = 1u;
      Check(addon::V6EncodingConstant(addon::vk::FrameSourceUnits(2, VK_COLOR_SPACE_HDR10_ST2084_EXT)) == 3u,
            "a manual source encoding takes precedence over Vulkan Auto");
      addon::source_encoding = 0u;

      // Reuse the two mature handles. Auto on absolute scRGB selects the divisor codec.
      // Both model calls now stamp the same dark edit, independent of the game clear.
      addon::codec_mode = 2u;
      addon::linear_unit_nits = 80.f;
      addon::diffuse_white_nits = 200.f;
      mock.present_test_red = .25f;
      game_clear[3] = .5f;
      const auto measure = [&](float nits, float protection, bool both = true) {
        using DirectX::PackedVector::XMConvertHalfToFloat;
        addon::transfer_strength = both ? 1.f : 0.f;
        addon::color_strength = both ? 1.f : 0.f;
        std::fill_n(game_clear, 3, nits / 80.f);
        addon::hdr_brightness_protection = protection;
        Check(submitted_frame() == NrDeclineReason::kCount && original_is_sampled()
                  && mock.evaluates.size() == (both ? 2u : 1u) && mock.evaluates.back().handle == third
                  && (!both || mock.evaluates.front().handle == first),
            "Vulkan HDR executes exactly the enabled edits and keeps the original sampled");
        std::array<uint16_t, 4> rgba{};
        std::memcpy(rgba.data(), pixels, sizeof(rgba));
        for (size_t offset = pixel_size; offset < output_size; offset += pixel_size) {
          Check(std::memcmp(pixels + offset, rgba.data(), pixel_size) == 0, "uniform Vulkan HDR writeback");
        }
        Check(XMConvertHalfToFloat(rgba[3]) == .5f, "Vulkan HDR brightness preserves source alpha");
        return std::pair{rgba, 80.f * (.212639f * XMConvertHalfToFloat(rgba[0]) + .715169f * XMConvertHalfToFloat(rgba[1])
                                      + .072192f * XMConvertHalfToFloat(rgba[2]))};
      };
      const auto legacy_mid = measure(40.f, 0.f);
      const auto legacy_white = measure(200.f, 0.f);
      const auto protected_mid = measure(40.f, 1.f);
      const auto protected_white = measure(200.f, 1.f);
      const auto one_mid = measure(40.f, 0.f, false);
      const auto protected_one_mid = measure(40.f, 1.f, false);
      std::cout << "Vulkan HDR brightness scRGB single_mid_nits=" << one_mid.second << " passes=2 input_nits=40,200 off_nits="
                << legacy_mid.second << ',' << legacy_white.second << " on_nits=" << protected_mid.second << ',' << protected_white.second << '\n';
      Check(legacy_mid.second > 0.f && legacy_mid.second < 20.f && legacy_white.second > 0.f && legacy_white.second < 100.f,
          "unprotected Vulkan edits darken both source levels");
      Check(one_mid.first == protected_one_mid.first && legacy_mid.first == protected_mid.first && one_mid.first != legacy_mid.first,
          "Vulkan delivers the exact unprotected one- and two-pass midtone pixels with distinct cumulative edits");
      Check(std::abs(protected_white.second - 200.f) < 1.f, "Vulkan preserves paper white after two edits");
      cleanup();
      Check(addon::stage_source_api.load() == capability::Api::UNKNOWN && !addon::stage_source_rr.load(),
            "Vulkan shutdown and device destruction retract the current Vulkan source observation");
      std::cout << "PASS NATIVE_GPU+MOCK: HDR prefix layout, failure pixels and Reset after retry\n";
      return;
    }
    for (size_t passes = 1; passes <= 3; ++passes) {
      Check(submitted_frame() == NrDeclineReason::kCount && mock.evaluates.size() == passes,
            "Vulkan warms up all three passes one slot at a time");
    }
    Check(submitted_frame() == NrDeclineReason::kCount && mock.creates == 3 && !unchanged_output(),
          "mature three-pass Vulkan chain delivers an edited game image");
    expect_evaluates({{first, 0}, {failed, 0}, {third, 0}}, "mature Vulkan passes use their own history");
    const std::vector<uint8_t> normal_output(pixels, pixels + output_size);
    std::cout << "warmup: three mature slots, Reset=0/0/0, edited output read back\n";

    const auto failed_use = feature.nr_use[1];
    // This recording uses the same middle handle with already initialized scratch.
    context.command_buffer = discard_buffer;
    Begin(context);
    addon::vk::OnResetCommandList(&discard_list);
    Check(record_frame(&discard_list, nullptr) == NrDeclineReason::kCount, "record discard on fully warmed stack");
    expect_evaluates({{first, 0}, {failed, 0}, {third, 0}}, "discard recording references the same three handles");
    context.DeviceProc<PFN_vkCmdFillBuffer>("vkCmdFillBuffer")(
        discard_buffer, readback.buffer, output_size, sizeof(kFaultMarker), 0xD15CA4D);
    vk_test::Require(context.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(discard_buffer),
                     "end unsubmitted discard recording");
    context.command_buffer = submit_buffer;

    const auto successful = addon::successful_evaluations.load();
    const auto passes_before_failure = addon::vk::nr_passes.load();
    Check(submitted_frame(failed) == NrDeclineReason::kFailureBackoff, "middle Evaluate returns failure");
    expect_evaluates({{first, 0}, {failed, 0}}, "failure records only the successful prefix and middle attempt");
    Check(addon::vk::nr_passes.load() == passes_before_failure + 1
              && addon::successful_evaluations.load() == successful && *marker == kFaultMarker && unchanged_output(),
          "failed middle GPU work completed and the game output stayed byte-identical");
    Check(!addon::vk::RecordedUseComplete(failed_use), "fenced failed slot still has a replayable recording");
    {
      RuntimeLock lock(addon::runtime_mutex);
      addon::vk::DrainRetiredFeature(&feature);
    }
    Check(mock.releases.empty(), "GPU completion alone does not release the failed handle");
    *marker = 0;
    SubmitRecordedAndWait(context);
    Check(*marker == kFaultMarker && unchanged_output() && !addon::vk::RecordedUseComplete(failed_use),
          "same recording replays failed GPU work and still preserves the game output");
    std::cout << "submitted and replayed: marker=0x" << std::hex << *marker << std::dec
              << " original output unchanged, no release\n";

    const bool middle_retired = feature.slots[1].failed && feature.slots[1].failed_ns > 0
        && feature.slots[1].handle == nullptr && feature.retired_nr.size() == 1
        && feature.retired_nr.front().handle == failed && feature.retired_nr.front().use_id == failed_use;
    const bool recovery_history = feature.slots[0].handle == first && !feature.slots[0].failed
        && !feature.slots[0].pending_reset && feature.slots[2].handle == third && !feature.slots[2].failed
        && feature.slots[2].pending_reset && (feature.slots[2].pending_reset_reasons & addon::kResetRecovery) != 0;
    std::cout << "failure state: middle_latched=" << feature.slots[1].failed
              << " middle_detached=" << (feature.slots[1].handle == nullptr)
              << " retired_handles=" << feature.retired_nr.size()
              << " suffix_pending_reset=" << feature.slots[2].pending_reset << '\n';

    *marker = 0;
    begin_frame();
    Check(!addon::vk::RecordedUseComplete(failed_use),
          "the separate unsubmitted recording still retains the same middle handle");
    const auto first_retry = record_frame(&command_list, nullptr);
    SubmitAndWait(context);
    Check(mock.releases.empty(), "retry cannot release the middle handle still referenced by the discard recording");
    begin_frame();
    context.command_buffer = discard_buffer;
    Begin(context);
    addon::vk::OnResetCommandList(&discard_list);
    context.command_buffer = submit_buffer;
    Check(*marker == 0 && addon::vk::RecordedUseComplete(failed_use) && mock.releases.empty(),
          "discard retires the last recording reference without executing its GPU work");
    std::cout << "discarded: same handle, unsubmitted marker stayed 0, recording references retired\n";

    Check(middle_retired,
          "middle Evaluate failure latches backoff and retires its handle against the recording");
    Check(recovery_history,
          "successful prefix keeps history and skipped suffix keeps its handle with recovery Reset pending");

    Check(first_retry == NrDeclineReason::kCount, "mature prefix delivers during first retry creation");
    expect_evaluates({{first, 0}}, "new middle slot matures without evaluating the suffix");
    auto* const retry = mock.Handle(3);
    Check(mock.creates == 4 && feature.slots[1].handle == retry, "only the failed slot is rebuilt on the first retry");
    if (mock.borrowed_create_key != nullptr) {
      throw std::runtime_error(std::string("Feature 18 Create receives stale ") + mock.borrowed_create_key);
    }
    Check(mock.create_parameters[3] != mock.create_parameters[1],
          "retry allocates a clean parameter block while the failed feature's block is still referenced");

    Check(submitted_frame(retry) == NrDeclineReason::kFailureBackoff && mock.releases == std::vector{failed}
              && *marker == kFaultMarker && unchanged_output(),
          "consecutive middle failure completes GPU work and preserves the game output");
    expect_evaluates({{first, 0}, {retry, 1}}, "fresh middle slot receives Reset on its first Evaluate");
    Check(submitted_frame() == NrDeclineReason::kCount && mock.creates == 4
              && mock.releases == std::vector{failed, retry} && feature.slots[1].failed,
          "consecutive failure backs off instead of recreating immediately");
    expect_evaluates({{first, 0}}, "only the mature prefix runs during backoff");
    Check(!unchanged_output(), "backoff frame delivers the mature prefix");
    const std::vector<uint8_t> prefix_output(pixels, pixels + output_size);

    // Advance the failed slot's clock without sleeping through its retry interval.
    feature.slots[1].failed_ns -= addon::kFeatureRetryMaxNs;
    Check(submitted_frame() == NrDeclineReason::kCount && mock.creates == 5,
          "expired backoff recreates the middle slot");
    Check(mock.borrowed_create_key == nullptr, "all Feature 18 creates use fresh parameters");
    expect_evaluates({{first, 0}}, "expired-backoff creation still waits for maturation");
    auto* const recovered = mock.Handle(4);
    const auto resumed = submitted_frame();
    const bool matches_mature = std::memcmp(pixels, normal_output.data(), output_size) == 0;
    const bool matches_prefix = std::memcmp(pixels, prefix_output.data(), output_size) == 0;
    std::cout << "resumed: decline=" << static_cast<int>(resumed) << " releases=" << mock.releases.size()
              << " evaluates=" << mock.evaluates.size() << " matches_mature=" << matches_mature
              << " matches_prefix=" << matches_prefix << " first_r=" << static_cast<unsigned>(pixels[0])
              << " mature_r=" << static_cast<unsigned>(normal_output[0])
              << " prefix_r=" << static_cast<unsigned>(prefix_output[0]) << '\n';
    Check(resumed == NrDeclineReason::kCount && mock.releases == std::vector{failed, retry}
              && matches_mature && !matches_prefix,
          "recovered Vulkan stack delivers the full three-pass image");
    expect_evaluates({{first, 0}, {recovered, 1}, {third, 1}},
                     "recovered suffix sends Reset to the runtime without resetting the prefix");
    Check(submitted_frame() == NrDeclineReason::kCount, "recovered Vulkan stack stays active");
    expect_evaluates({{first, 0}, {recovered, 0}, {third, 0}}, "recovery Reset is consumed once");
    std::cout << "recovery: prefix-only cooldown, middle-only rebuild with clean parameters, Reset=0/1/1 then 0/0/0,"
                 " full edited output restored\n";

    addon::stack_passes = 2;
    addon::hook_point = addon::kHookRender;
    addon::pass_stage[0] = 2u;
    const auto rr_plan = addon::vk::UpscaledExecutionInput(true).plan;
    Check(rr_plan.valid && rr_plan.reason == stage_plan::Reason::RR_AFTER
              && rr_plan.requested[0] == stage_plan::Stage::RENDER && rr_plan.At(stage_plan::Stage::RENDER).count == 0
              && rr_plan.At(stage_plan::Stage::UPSCALED).count == 2,
          "RR preserves the Before SR request and maps both forward passes to After SR");
    for (unsigned frame = 0; frame < 3; ++frame) {
      submitted_frame(nullptr, true);
    }
    const auto rr_recorded = read_configuration();
    Check(rr_recorded.group.stage == stage_plan::Stage::UPSCALED && rr_recorded.recorded_passes == 2
              && feature.render == nullptr && mock.evaluates.size() == 2 && !unchanged_output(),
          "a real RR callback records the mapped pair without a Before SR color replacement");

    addon::hook_point = addon::kHookUpscaled;
    addon::pass_stage[0] = 1u;
    addon::stage_source_api = capability::Api::DX12;
    addon::stage_source_rr = false;
    auto& mixed_declines = renodx::addons::dlss5::nr_decline_counts[static_cast<size_t>(NrDeclineReason::kStagePlanUnavailable)];
    const auto before_mixed = mixed_declines.load();
    submitted_frame(nullptr, true);
    auto observed = read_configuration();
    Check(addon::CurrentExecutionApi() == capability::Api::VULKAN && addon::stage_source_rr.load()
              && observed.source == owner && observed.ray_reconstruction,
          "a rejected mixed request still replaces a stale D3D12 source with the current Vulkan source");
    Check(mixed_declines.load() == before_mixed + 1 && observed.recorded_passes == 0
              && observed.geometry.reference_width == 0 && mock.evaluates.empty() && unchanged_output(),
          "a backward Vulkan request declines once without NR recording or writeback");
    addon::pass_stage[0] = 0u;
    addon::pass_resolution_mode[1] = 2u;
    addon::hook_point = addon::kHookPresent;
    addon::nr_resolution_scale = .67f;
    const auto frozen = addon::vk::UpscaledExecutionInput(true);
    addon::stack_passes = 3;
    mock.observe_spatial = true;
    addon::control_mask_enabled = true;
    addon::direct_runtime_requirements.file_version = "310.9.16.0";
    for (unsigned frame = 0; frame < 4; ++frame) {
      submitted_frame(nullptr, false, &frozen);
    }
    Check(mock.evaluates.size() == 2 && read_configuration().group.count == 2,
          "an in-flight Vulkan recording uses the frozen group after live Pass settings change");
    addon::stack_passes = 2;
    addon::stage_source_api = capability::Api::DX12;
    addon::stage_source_rr = false;
    submitted_frame(nullptr, true);
    observed = read_configuration();
    Check(observed.source == owner && observed.source_generation == feature.ngx.source_generation
              && observed.source_generation != 0 && observed.ray_reconstruction
              && observed.runtime == capability::Runtime::AVAILABLE,
          "Vulkan configuration facts identify the current RR source and initialized runtime");
    Check(addon::CurrentExecutionApi() == capability::Api::VULKAN && addon::stage_source_rr.load(),
          "the actual Vulkan RR source replaces a prior D3D12 source observation");
    Check(observed.group.stage == stage_plan::Stage::UPSCALED && observed.group.begin == 0
              && observed.group.count == 2 && observed.recorded_passes == 2
              && observed.geometry.reference_width == width && observed.geometry.reference_height == height
              && mock.evaluates.size() == 2 && mock.last_grid == capability::Size{11, 11}
              && mock.output_grid == mock.last_grid
              && addon::hook_point.load() == addon::kHookPresent && addon::nr_resolution_scale.load() == .67f,
          "saved Present and 67 percent use the inherited reduced two-pass grid without rewriting intent");
    for (size_t index = 0; index < mock.spatial.images.size(); ++index) {
      const auto& view = mock.spatial.images[index];
      const auto desc = device.get_resource_desc({vk_test::ApiHandle(view.Image)});
      const auto size = index < 2 ? 11u : width;
      Check(view.Width == size && view.Height == size && desc.texture.width == size && desc.texture.height == size,
            "Vulkan After SR proxy and output use reduced dimensions, native guides retain their actual grid");
    }
    Check(mock.mask_image.Image != VK_NULL_HANDLE && mock.mask_image.ImageView != VK_NULL_HANDLE,
          "Vulkan After SR binds the requested ControlMask");
    const auto mask_desc = device.get_resource_desc({vk_test::ApiHandle(mock.mask_image.Image)});
    Check(mock.mask_grid == mock.last_grid && mock.mask_image.Width == 11 && mock.mask_image.Height == 11
              && mask_desc.texture.width == 11 && mask_desc.texture.height == 11,
          "Vulkan After SR ControlMask uses reduced model dimensions in both NGX parameters and backing image");
    Check(!unchanged_output() && std::memcmp(pixels, pixels + output_size - pixel_size, pixel_size) == 0,
          "Vulkan After SR uniform edit covers the full source rectangle");
    addon::pass_resolution_mode[0] = 2u;
    addon::pass_resolution_scale[0] = .75f;
    for (uint32_t frame = 0; frame < 4; ++frame) {
      submitted_frame(nullptr, true);
    }
    observed = read_configuration();
    Check(mock.evaluates.size() == 2 && observed.recorded_passes == 2
              && observed.geometry.reference_width == width && observed.geometry.reference_height == height,
          "independent Vulkan passes execute both models and retain the full reference");
    const std::array expected_sizes{capability::Size{11, 11}, capability::Size{12, 12}};
    for (size_t pass = 0; pass < expected_sizes.size(); ++pass) {
      const auto& expected = expected_sizes[pass];
      const auto& grid = mock.grids[pass];
      Check(grid.input == expected && grid.output == expected && grid.mask == expected,
            "each independent Vulkan pass uses its own NGX input/output and ControlMask dimensions");
      for (size_t index = 0; index < grid.images.size(); ++index) {
        const auto& view = grid.images[index];
        const auto size = index < 2 ? expected : capability::Size{width, height};
        Check(view.Image != VK_NULL_HANDLE, "independent Vulkan pass binds a real image");
        const auto desc = device.get_resource_desc({vk_test::ApiHandle(view.Image)});
        Check(view.Width == size.width && view.Height == size.height
                  && desc.texture.width == size.width && desc.texture.height == size.height,
              "independent Vulkan pass binds matching model backing images and unchanged native guides");
      }
      Check(grid.mask_image.Image != VK_NULL_HANDLE, "independent Vulkan pass binds ControlMask");
      const auto desc = device.get_resource_desc({vk_test::ApiHandle(grid.mask_image.Image)});
      Check(grid.mask_image.Width == expected.width && grid.mask_image.Height == expected.height
                && desc.texture.width == expected.width && desc.texture.height == expected.height,
            "independent Vulkan ControlMask is allocated at each pass grid");
    }
    Check(mock.grids[0].images[0].Image != mock.grids[1].images[0].Image
              && mock.grids[0].images[1].Image != mock.grids[1].images[1].Image
              && mock.grids[0].mask_image.Image != mock.grids[1].mask_image.Image
              && !unchanged_output() && std::memcmp(pixels, pixels + output_size - pixel_size, pixel_size) == 0,
          "independent passes use distinct model scratch and write the full output");
    addon::control_mask_enabled = false;
    addon::pass_resolution_mode[0] = 1u;
    submitted_frame(nullptr, true);
    Check(mock.evaluates.empty() && unchanged_output() && read_configuration().recorded_passes == 0,
          "active independent Follow Input rejects the unsupported Vulkan request");
    addon::pass_resolution_mode[0] = 0u;
    addon::nr_follow_input_res = true;
    parameters.Set(NVSDK_NGX_Parameter_OutWidth, 12u);
    parameters.Set(NVSDK_NGX_Parameter_OutHeight, 10u);
    for (unsigned frame = 0; frame < 3; ++frame) {
      submitted_frame(nullptr, true);
    }
    observed = read_configuration();
    Check(observed.geometry.reference_width == 12 && observed.geometry.reference_height == 10
              && observed.recorded_passes == 2 && mock.last_grid == capability::Size{12, 10}
              && addon::nr_follow_input_res.load(),
          "saved Follow Input keeps its value and records the new full output rectangle");
    const auto old_generation = observed.source_generation;
    begin_frame();
    Check(addon::vk::HookedRelease<0>(owner) == NVSDK_NGX_Result_Success, "release the observed Vulkan source");
    observed = read_configuration();
    Check(observed.source == nullptr && observed.source_generation == 0 && observed.recorded_passes == 0
              && observed.geometry.reference_width == 0 && observed.runtime == capability::Runtime::AVAILABLE,
          "release withdraws source facts while the device runtime stays initialized");
    Check(addon::stage_source_api.load() == capability::Api::UNKNOWN && !addon::stage_source_rr.load(),
          "releasing the current Vulkan source retracts its shared API and RR observation");
    parameters.Set(NVSDK_NGX_Parameter_OutWidth, 0u);
    parameters.Set(NVSDK_NGX_Parameter_OutHeight, 0u);
    Check(create_game_feature() == NVSDK_NGX_Result_Success, "reuse the released Vulkan handle in a new source lifetime");
    {
      RuntimeLock lock(addon::runtime_mutex);
      addon::vk::runtime.device = nullptr;
      addon::vk::runtime.failed = true;
    }
    submitted_frame(nullptr, true);
    observed = read_configuration();
    Check(observed.source == owner && observed.source_generation > old_generation && observed.recorded_passes == 0
              && observed.runtime == capability::Runtime::UNAVAILABLE && mock.evaluates.empty(),
          "a reused handle has a fresh source generation and a latched Vulkan Init failure stays visible");

    const auto* foreign_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(&mock);
    const auto observe_foreign_rr = [&] {
      RuntimeLock lock(addon::runtime_mutex);
      auto& foreign = addon::create_contracts[foreign_handle];
      foreign.source_type_confirmed = true;
      foreign.source_generation = 1;
      addon::created_feature_ids[foreign_handle] = addon::kFeatureDlssd;
      addon::ObserveSourcePlan(foreign_handle, stage_plan::Build({}));
    };
    observe_foreign_rr();
    Check(addon::CurrentExecutionApi() == capability::Api::DX12 && addon::stage_source_rr.load(),
          "a confirmed foreign D3D12 source supersedes the Vulkan observation");
    begin_frame();
    Check(addon::vk::HookedRelease<0>(owner) == NVSDK_NGX_Result_Success, "release Vulkan after D3D12 took over");
    Check(read_configuration().source == nullptr && addon::CurrentExecutionApi() == capability::Api::DX12
              && addon::stage_source_rr.load(),
          "Vulkan release removes only Vulkan facts after another backend takes over");
    Check(create_game_feature() == NVSDK_NGX_Result_Success, "register a new Vulkan source on the same device");
    submitted_frame(nullptr, true);
    Check(read_configuration().source == owner && addon::CurrentExecutionApi() == capability::Api::VULKAN,
          "the newer Vulkan producer replaces the foreign observation again");
    observe_foreign_rr();
  } catch (...) {
    cleanup();
    throw;
  }
  cleanup();
  const auto destroyed = read_configuration();
  Check(destroyed.runtime == capability::Runtime::UNKNOWN && destroyed.source == nullptr
            && destroyed.recorded_passes == 0 && destroyed.geometry.reference_width == 0,
        "device destruction withdraws the source, initialization and geometry observations");
  Check(addon::CurrentExecutionApi() == capability::Api::DX12 && addon::stage_source_rr.load(),
        "Vulkan device destruction preserves the foreign D3D12 API and RR observation");
  std::cout << "PASS NATIVE_GPU+MOCK: Vulkan wrapper configuration facts and inherited Upscaled grid\n";
  std::cout << "PASS NATIVE_GPU+MOCK: Vulkan Evaluate failure recovery and unsubmitted discard\n";
}
void CheckBorrowedVulkanQueueContract() {
  using renodx::addons::dlss5::temporal::vulkan::BorrowedPrimaryQueues;
  const std::array families{VkQueueFamilyProperties{.queueFlags = VK_QUEUE_COMPUTE_BIT, .queueCount = 2}};
  const auto queue = vk_test::NativeHandle<VkQueue>(0x7101);
  const auto other_queue = vk_test::NativeHandle<VkQueue>(0x7102);
  const auto pool = vk_test::NativeHandle<VkCommandPool>(0x7103);
  const std::array commands{vk_test::NativeHandle<VkCommandBuffer>(0x7104)};
  const std::array secondary{vk_test::NativeHandle<VkCommandBuffer>(0x7105)};
  const VkCommandPoolCreateInfo pool_info{.queueFamilyIndex = 0};
  VkCommandBufferAllocateInfo allocation{.commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY};
  {
    BorrowedPrimaryQueues partial;
    partial.ObservePool(pool, pool_info);
    allocation.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    partial.ObserveAllocation(allocation, secondary);
    bool classified = true;
    partial.Queue(secondary[0], &classified);
    Check(!classified, "partial allocation hooks cannot prove secondary handle lifetime");
  }
  for (const uint32_t count : {1u, 2u}) {
    BorrowedPrimaryQueues queues;
    const std::array effective_declaration{VkDeviceQueueCreateInfo{.queueFamilyIndex = 0, .queueCount = count}};
    queues.Capture(families, effective_declaration);
    queues.ObservePool(pool, pool_info);
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    queues.ObserveAllocation(allocation, commands);
    allocation.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    queues.ObserveAllocation(allocation, secondary);
    queues.ObserveQueue(0, 1, 0, other_queue);
    Check(queues.Queue(commands[0]) == VK_NULL_HANDLE, "first visible queue was mistaken for the only queue");
    queues.ObserveQueue(0, 0, 0, queue);
    bool is_secondary = false;
    Check(queues.Queue(secondary[0], &is_secondary) == VK_NULL_HANDLE && is_secondary,
          "a known secondary must remain distinct from an ambiguous primary");
    Check(queues.Queue(commands[0], &is_secondary) == (count == 1 ? queue : VK_NULL_HANDLE) && !is_secondary,
          "the actual device queue census was ignored");
    queues.ResetPool(pool, [](VkCommandBuffer) {});
    queues.Queue(secondary[0], &is_secondary);
    Check(is_secondary, "reset changed a secondary allocation's level");
    queues.Free(pool, secondary, [](VkCommandBuffer) {});
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    queues.ObserveAllocation(allocation, secondary);
    Check(queues.Queue(secondary[0], &is_secondary) == (count == 1 ? queue : VK_NULL_HANDLE) && !is_secondary,
          "stale secondary classification survived free and primary handle reuse");
    if (count != 1) continue;
    addon::vk::GuideSubmissions submissions;
    auto receipt = std::make_shared<addon::vk::GuideSubmitProof>();
    receipt->expected = queues.Queue(commands[0]);
    submissions.Register(commands[0], receipt);
    submissions.Submitted(other_queue, commands[0]);
    Check(receipt->latest.load() == 0, "wrong physical queue published a Vulkan recording");
    submissions.Submitted(queue, commands[0]);
    Check(receipt->latest.load() != 0, "same physical queue did not publish");
    queues.ResetPool(pool, [&](VkCommandBuffer buffer) { submissions.Retire(buffer); });
    Check(receipt->recording_ended.load() && queues.Queue(commands[0]) == queue,
          "pool reset must end the recording, not free the command buffer");
    queues.DestroyPool(pool, [&](VkCommandBuffer buffer) { submissions.Retire(buffer); });
    Check(queues.Queue(commands[0]) == VK_NULL_HANDLE, "destroyed pool remained a Vulkan queue witness");
  }
}

void CheckSrVulkanDepthLayouts() {
  namespace sr = renodx::addons::dlss5::sr;
  using sr::vk_runtime::Images;
  const auto depth = vk_test::NativeHandle<VkImage>(0x7401);
  const auto address = reinterpret_cast<uint64_t>(depth);
  constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
  constexpr VkImageAspectFlags joint = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  constexpr auto sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  for (const auto format : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
    const auto view = vk_test::NativeHandle<VkImageView>(0x7402);
    const auto device = vk_test::NativeHandle<VkDevice>(0x7403);
    sr::vk_runtime::Recording recording;
    recording.device = device;
    Images images{.recording = recording};
    sr::ResourceVk input{.image = depth, .view = view, .format = format, .range = range, .layout = sampled};
    auto selected = view;
    Check(images.SelectDepthView(input, format, selected) && selected == view,
          "a declared depth-only view was lost without a native observation");
    input.range.aspectMask = joint;
    Check(images.SelectDepthView(input, format, selected) && !selected,
          "a combined view must be narrowed before shader sampling");
    input.range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    selected = view;
    Check(!images.SelectDepthView(input, format, selected), "unproven depth view accepted as a color alias");
    auto& views = addon::vk::native_depth_pass.views;
    const auto key = std::pair{device, view};
    for (const auto declared : {VkImageAspectFlags{VK_IMAGE_ASPECT_COLOR_BIT}, range.aspectMask, joint}) {
      input.range.aspectMask = declared;
      selected = view;
      views[key] = {depth, format, range};
      Check(images.SelectDepthView(input, format, selected) && selected == view,
            "native depth-only view did not establish the sampling plane");
      views.at(key).range.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      Check(!images.SelectDepthView(input, format, selected), "stencil-only native view accepted as depth");
      views.at(key).range.aspectMask = joint;
      Check(images.SelectDepthView(input, format, selected) && !selected,
            "native combined view was forwarded without narrowing it to depth");
    }
    selected = view;
    input.range = range;
    views.at(key).image = vk_test::NativeHandle<VkImage>(0x7404);
    Check(!images.SelectDepthView(input, format, selected), "native view on another image accepted as declared depth");
    views.erase(key);
    input.range.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    Check(!images.SelectDepthView(input, format, selected), "stencil-only input accepted as depth");
  }
  const auto barrier = +[](VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
                           uint32_t memory_count, const VkMemoryBarrier* memory, uint32_t, const VkBufferMemoryBarrier*,
                           uint32_t image_count, const VkImageMemoryBarrier* images) {
    Check((memory_count == 1 && memory && !image_count)
              || (!memory_count && image_count == 1 && images[0].subresourceRange.aspectMask == joint),
          "unexpected depth synchronization or partial layout transition");
  };
  for (const auto format : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
    addon::vk::ComputeShadow shadow{};
    sr::vk_runtime::Recording recording;
    sr::ResourceVk input{.image = depth, .format = format, .range = range, .layout = VK_IMAGE_LAYOUT_GENERAL};
    Images transitions{.recording = recording, .shadow = &shadow, .barrier = barrier};
    Check(!transitions.PrepareBarrier(input, format, range, sampled, false),
          "a single depth view cannot establish the stencil layout");
    shadow.image_states[address] = {input.layout, VK_IMAGE_ASPECT_DEPTH_BIT};
    Check(!transitions.PrepareBarrier(input, format, range, sampled, false),
          "depth-only layout promoted to a joint barrier");
    shadow.image_states[address] = {input.layout, joint, true};
    Check(!transitions.PrepareBarrier(input, format, range, sampled, false), "queue transfer accepted as local state");
    if (format == VK_FORMAT_D24_UNORM_S8_UINT) {
      shadow.image_states.clear();
      shadow.native_depth_pass.ended = {depth, {input.layout, joint}};
    } else {
      shadow.image_states[address] = {input.layout, joint};
    }
    Check(transitions.PrepareBarrier(input, format, range, sampled, false), "proven joint layout rejected");
    transitions.Transition();
    Check(shadow.image_states.at(address).layout == sampled, "inline readers missed the temporary layout");
    transitions.Transition();
    Check(shadow.image_states.at(address).layout == input.layout && shadow.image_states.at(address).aspects == joint,
          "combined layout not restored after SR");

    shadow.native_depth_pass.Reset();
    shadow.image_states.clear();
    input.layout = sampled;
    Images unchanged{.recording = recording, .shadow = &shadow, .barrier = barrier};
    Check(unchanged.PrepareBarrier(input, format, range, sampled, false), "already readable depth was rejected");
    unchanged.Transition();
    Check(unchanged.depth_access.srcAccessMask == VK_ACCESS_SHADER_READ_BIT && shadow.image_states.empty(),
          "memory synchronization invented a stencil layout for a downstream guide");
    unchanged.Transition();
    Check(unchanged.depth_access.dstAccessMask == VK_ACCESS_SHADER_READ_BIT && shadow.image_states.empty(),
          "depth memory dependency did not reverse without changing layout evidence");
  }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    addon::addon_module = GetModuleHandleW(nullptr);
    CheckBorrowedVulkanQueueContract();
    CheckSrVulkanDepthLayouts();
    if (argc == 2 && std::wstring(argv[1]) == L"--evaluate-recovery") {
      RunEvaluateRecovery(false);
    } else if (argc == 2 && std::wstring(argv[1]) == L"--evaluate-recovery-hdr") {
      RunEvaluateRecovery(true);
    } else if (argc == 2 && std::wstring_view(argv[1]) == L"--foveated-upscaled") {
      RunEvaluateRecovery(false, true);
    } else if (argc == 2 && std::wstring_view(argv[1]) == L"--foveated-upscaled-monitor") {
      RunEvaluateRecovery(false, true, true);
    } else if (argc == 2 && std::wstring_view(argv[1]) == L"--render-stage") {
      RunEvaluateRecovery(false, false, false, false, true);
    } else if (argc == 2 && std::wstring_view(argv[1]) == L"--mixed-present") {
      RunEvaluateRecovery(false, false, false, true);
    } else if (argc == 2 && std::wstring_view(argv[1]) == L"--present-fx") {
      RunPresentFxMarker(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
      RunPresentFxMarker(VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
      const auto rgb = RunPresentFxMarker(VK_COLOR_SPACE_HDR10_ST2084_EXT);
      const auto bgr = RunPresentFxMarker(VK_COLOR_SPACE_HDR10_ST2084_EXT, true);
      Check(bgr == ((rgb & 0xc00ffc00u) | ((rgb & 1023u) << 20) | ((rgb >> 20) & 1023u)),
            "HDR10 Present NR returns matching color codes in both Vulkan channel orders");
      RunPresentFxMarker(VK_COLOR_SPACE_BT709_NONLINEAR_EXT, true);
    } else if (argc == 3 && std::wstring_view(argv[1]) == L"--present-guide-return-failure") {
      RunPresentGuideReturnFailure(argv[2]);
    } else if (argc > 1 && (std::wstring_view(argv[1]) == L"--sr-runtime-vk"
                            || std::wstring_view(argv[1]) == L"--sr-provider-vk"
                            || std::wstring_view(argv[1]) == L"--sr-xess-provider-vk")) {
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
      Check(argc == 3, "Vulkan SR requires an existing ProjectIDPath argument");
      const std::wstring_view name(argv[1]);
      using sr_test_vk::Case;
      sr_test_vk::Run(argv[2], name == L"--sr-provider-vk" ? Case::AMD :
          name == L"--sr-xess-provider-vk" ? Case::INTEL : Case::RUNTIME);
#else
      throw std::runtime_error("Vulkan SR requires NR_NEXUS_TEST_NATIVE_NGX and the public NGX SDK library");
#endif
    } else if (argc > 1 && std::wstring_view(argv[1]).starts_with(L"--native-ngx-uniform-")) {
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
      Check(argc == 3, "uniform cost requires an existing ProjectIDPath argument");
      const std::wstring_view mode(argv[1]);
      Check(mode == L"--native-ngx-uniform-100" || mode == L"--native-ngx-uniform-75"
                || mode == L"--native-ngx-uniform-67", "unsupported uniform cost scale");
      RunNativeNgx(argv[2], mode.ends_with(L"100") ? 1.f : mode.ends_with(L"75") ? .75f : .67f);
#else
      throw std::runtime_error("uniform cost requires the public NGX SDK library");
#endif
    } else if (argc > 1 && std::wstring(argv[1]) == L"--native-ngx") {
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
      Check(argc == 3, "--native-ngx requires an existing ProjectIDPath argument");
      RunNativeNgx(argv[2]);
#else
      throw std::runtime_error("--native-ngx requires NR_NEXUS_TEST_NATIVE_NGX and the public NGX SDK library");
#endif
    } else if (argc > 1 && std::wstring(argv[1]) == L"--native-ngx-evaluate-only") {
      throw std::runtime_error("legacy snippet probe removed; use --native-ngx <ProjectIDPath> for public SDK validation");
    } else {
      RunProductionMaskDispatchMock();
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL Vulkan ControlMask: " << error.what() << '\n';
    return 1;
  }
}
