/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <include/reshade.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "sr/provider_resolution.hpp"
#include "sr/xess_dx12.hpp"
#include "sr/xess_vk.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
namespace sdk = sr::xess::internal;
namespace adapter = sr::xess::vk;

// Independent wire fixture. All handles are opaque tokens. Only the
// installed adapter, not a Vulkan driver or a real XeSS runtime, runs.
struct Config {
  VkExtent2D output;
  uint32_t quality, flags, creation, visible;
  VkDeviceMemory buffers;
  VkDeviceSize buffer_offset;
  VkDeviceMemory textures;
  VkDeviceSize texture_offset;
  VkPipelineCache cache;
};
struct View {
  VkImageView view;
  VkImage image;
  VkImageSubresourceRange range;
  VkFormat format;
  VkExtent2D size;
};
struct Input {
  View color, velocity, depth, exposure, mask, output;
  float jitter_x, jitter_y, exposure_scale;
  uint32_t reset;
  VkExtent2D render;
  VkOffset2D color_base, velocity_base, depth_base, mask_base, reserved, output_base;
};
static_assert(sizeof(Config) == 64 && sizeof(View) == 48 && sizeof(Input) == 360 && offsetof(Input, reset) == 300);
struct Handle {
  Config config;
  int32_t init_result = 0, destroy_result = 0, scale_result = 0;
};

Handle* next = nullptr;
bool enabled = false;
int native = 0, replaced = 0, failed_count = 0, retired_count = 0, destroyed = 0, dx12_retired = 0, dx12_replaced = 0;
const Input* sent = nullptr;
bool untouched = false;
uint32_t last_reset = 0;
sr::FrameVk received;
sr::DispatchResult outcome = sr::DispatchResult::SUCCESS;

bool Enabled() noexcept { return enabled; }
void RetireVk(sr::Source source, uintptr_t key) noexcept {
  if (source == sr::Source::XESS && key == received.context) ++retired_count;
}
void RetireDx12(sr::Source source, uintptr_t key) noexcept {
  if (source == sr::Source::XESS && key != received.context) ++dx12_retired;
}
sr::DispatchResult Evaluate(const sr::FrameVk& frame) noexcept {
  received = frame;
  if (outcome == sr::DispatchResult::SUCCESS) ++replaced;
  if (outcome == sr::DispatchResult::FAILED) ++failed_count;
  return outcome;
}
sr::DispatchResult EvaluateDx12(const sr::FrameDx12&) noexcept {
  ++dx12_replaced;
  return sr::DispatchResult::SUCCESS;
}
}  // namespace

extern "C" {
__declspec(dllexport) __declspec(noinline) int32_t xessVKCreateContext(VkInstance, VkPhysicalDevice, VkDevice, Handle** handle) {
  *handle = next;
  return next ? 0 : -1;
}
__declspec(dllexport) __declspec(noinline) int32_t xessVKInit(Handle* handle, const Config* config) {
  if (handle->init_result >= 0) handle->config = *config;
  return handle->init_result;
}
__declspec(dllexport) __declspec(noinline) int32_t xessVKExecute(Handle*, VkCommandBuffer, const Input* frame) {
  ++native;
  untouched = frame == sent;
  last_reset = frame->reset;
  return 2;
}
__declspec(dllexport) __declspec(noinline) int32_t xessDestroyContext(Handle* handle) {
  ++destroyed;
  return handle->destroy_result;
}
__declspec(dllexport) int32_t xessGetJitterScale(Handle* handle, float* x, float* y) {
  *x = 0.5f;
  *y = -2.f;
  return handle->scale_result;
}
__declspec(dllexport) int32_t xessGetVelocityScale(Handle*, float* x, float* y) {
  *x = 1.25f;
  *y = -2.f;
  return 0;
}
__declspec(dllexport) int32_t xessGetExposureMultiplier(Handle*, float* scale) {
  *scale = 0.25f;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int32_t xessGetInputResolution(
    Handle* handle, const VkExtent2D* output, uint32_t mode, VkExtent2D* input) {
  if (!handle || !output || mode != 103 || !input) return -1;
  *input = {1129, 635};
  return 0;
}
__declspec(dllexport) __declspec(noinline) int32_t xessGetOptimalInputResolution(
    Handle*, const VkExtent2D*, uint32_t, VkExtent2D* nominal, VkExtent2D* minimum, VkExtent2D* maximum) {
  *nominal = {1129, 635};
  *minimum = {960, 540};
  *maximum = {1280, 720};
  return 0;
}
__declspec(dllexport) __declspec(noinline) int32_t xessD3D12Init(Handle* handle, const Config* config) {
  handle->config = *config;
  return 0;
}
__declspec(dllexport) int32_t xessD3D12GetInitParams(Handle* handle, Config* config) {
  *config = handle->config;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int32_t xessD3D12Execute(Handle* handle, ID3D12GraphicsCommandList*,
                                                                  const sdk::Execution*) {
  return handle->scale_result + 3;
}
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "XeSS Vulkan failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
  static sr::FrameVk upstream;
  static int observations = 0;
  sr::provider_activity::fallback<sr::FrameVk> = [](const sr::FrameVk& frame) noexcept {
    upstream = frame;
    ++observations;
  };
  const auto module = GetModuleHandleW(nullptr);
  const auto create = reinterpret_cast<decltype(&xessVKCreateContext)>(GetProcAddress(module, "xessVKCreateContext"));
  const auto init = reinterpret_cast<decltype(&xessVKInit)>(GetProcAddress(module, "xessVKInit"));
  const auto execute = reinterpret_cast<decltype(&xessVKExecute)>(GetProcAddress(module, "xessVKExecute"));
  const auto destroy = reinterpret_cast<decltype(&xessDestroyContext)>(GetProcAddress(module, "xessDestroyContext"));
  const auto dx12 = reinterpret_cast<decltype(&xessD3D12Execute)>(GetProcAddress(module, "xessD3D12Execute"));
  CHECK(create && init && execute && destroy && dx12);
  CHECK(adapter::Install(module, Evaluate, RetireVk, Enabled));
  CHECK(adapter::Install(module, Evaluate, RetireVk, Enabled));
  const auto instance = reinterpret_cast<VkInstance>(uintptr_t{101});
  const auto physical = reinterpret_cast<VkPhysicalDevice>(uintptr_t{102});
  const auto device = reinterpret_cast<VkDevice>(uintptr_t{103});
  const auto commands = reinterpret_cast<VkCommandBuffer>(uintptr_t{104});
  const auto view = [](uintptr_t id, VkFormat format, uint32_t width, uint32_t height) {
    return View{reinterpret_cast<VkImageView>(id + 20), reinterpret_cast<VkImage>(id),
                {static_cast<VkImageAspectFlags>(format == VK_FORMAT_D32_SFLOAT
                    ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1},
                format, {width, height}};
  };
  Input input{.color = view(1, VK_FORMAT_R16G16B16A16_SFLOAT, 1024, 576),
              .velocity = view(2, VK_FORMAT_R16G16_SFLOAT, 1936, 1096),
              .depth = view(3, VK_FORMAT_D32_SFLOAT, 1024, 576),
              .exposure = view(4, VK_FORMAT_R32_SFLOAT, 1, 1),
              .mask = view(5, VK_FORMAT_R8_UNORM, 1024, 576),
              .output = view(6, VK_FORMAT_R16G16B16A16_SFLOAT, 1936, 1096),
              .jitter_x = 0.25f, .jitter_y = -0.125f, .exposure_scale = 2.f, .render = {960, 540},
              .color_base = {1, 2}, .velocity_base = {3, 4}, .depth_base = {5, 6},
              .mask_base = {7, 8}, .output_base = {9, 10}};
  sent = &input;
  Handle game{}, other{};
  Handle* handle = nullptr;
  Config config{.output = {1920, 1080}, .quality = 103, .flags = 2 | 8 | 16 | 128};
  CHECK(create(instance, physical, device, &handle) == -1 && !handle);
  enabled = true;
  CHECK(execute(&game, commands, &input) == 2 && untouched && native == 1);
  next = &game;
  const auto get_input = reinterpret_cast<decltype(&xessGetInputResolution)>(
      GetProcAddress(module, "xessGetInputResolution"));
  CHECK(get_input && sr::provider_resolution::Install(module, sr::provider_resolution::Kind::XESS, Enabled));
  CHECK(create(instance, physical, device, &handle) == 0 && handle == &game);
  const auto owner = [&] { return sr::sizing::Begin(sr::Source::XESS, handle, module); };
  const auto ticket = owner();
  CHECK(ticket);
  sr::enabled = true;
  sr::unified_ratio = true;
  sr::global_ratio = 5000;
  VkExtent2D size{};
  CHECK(get_input(handle, &config.output, config.quality, &size) == 0);
  CHECK(size.width == input.render.width && size.height == input.render.height);
  CHECK(execute(handle, commands, &input) == 2 && native == 2);
  CHECK(observations == 0);
  enabled = false;
  static game_inputs::CallVk original{};
  static sr::FrameVk fields;
  static int before_native = 0;
  const sr::provider_activity::OriginalVk reader{
      []() noexcept { return true; },
      [](const sr::FrameVk& frame, const game_inputs::CallVk& call) noexcept {
        fields = frame;
        before_native = native;
        original = call;
        return sr::provider_activity::FinishVk{};  // no acquired slot, keep the output-only observer
      }};
  sr::provider_activity::original_vk = &reader;
  const auto saved = input;
  input.velocity_base = input.depth_base = {};
  CHECK(init(handle, &config) == 0 && execute(handle, commands, &input) == 2 && native == 3);
  CHECK(before_native == 2 && original.command == commands && original.jitteredMotion && original.inverted
        && original.motionScaleX == 600.f && original.motionScaleY == 540.f
        && original.jitterX == .125f && original.jitterY == .25f);
  game_inputs::abi::xess::VkExecuteParams external_descriptors{};
  static_assert(sizeof(external_descriptors) == sizeof(input));
  std::memcpy(&external_descriptors, &input, sizeof(input));
  game_inputs::CallVk unjittered;
  CHECK(!game_inputs::ReadXessVk(external_descriptors, {true, 1u << 5, 1920, 1080}, unjittered)
        && !unjittered.jitteredMotion);
  input = saved;
  enabled = true;
  CHECK(execute(handle, commands, &input) == 0 && replaced == 1 && native == 3 && received.reset);
  CHECK(before_native == 2);
  const auto queried = [&](sr::GameMode mode, bool applied) {
    if (mode >= sr::GameMode::COUNT) return false;
    std::lock_guard lock(sr::sizing::state.mutex);
    for (const auto& entry : sr::sizing::state.entries) {
      if (entry.id != ticket || !entry.Live() || entry.api != sr::Api::VULKAN) continue;
      const auto index = static_cast<size_t>(mode);
      const auto& query = entry.modes[index];
      return ((entry.application_queries & (1u << index)) != 0) == applied
          && query.original == sr::RenderExtent{1129, 635}
          && query.returned == (applied ? sr::RenderExtent{960, 540} : query.original);
    }
    return false;
  };
  CHECK(received.size_owner == ticket && queried(received.game_mode, true));
  CHECK(received.source == sr::Source::XESS && received.context == reinterpret_cast<uintptr_t>(&game)
        && received.command_buffer == commands && received.instance == instance && received.physical_device == physical
        && received.device == device && received.render_width == 960 && received.render_height == 540
        && received.output_width == 1920 && received.output_height == 1080
        && received.game_mode == sr::GameMode::QUALITY && received.dynamic_resolution);
  CHECK(received.motion_low_res && received.motion_jittered && received.hdr && received.depth_inverted
        && received.jitter_x == 0.125f && received.jitter_y == 0.25f && received.mv_scale_x == 600.f
        && received.mv_scale_y == 540.f && received.exposure_scale == 0.5f && !received.exposure.image);
  const auto matches = [](const sr::ResourceVk& resource, const View& image, VkOffset2D base, VkImageLayout layout) {
    return resource.image == image.image && resource.view == image.view && resource.format == image.format
        && resource.width == image.size.width && resource.height == image.size.height
        && resource.range.aspectMask == image.range.aspectMask && resource.range.layerCount == 1
        && resource.range.levelCount == 1 && resource.layout == layout
        && resource.x == uint32_t(base.x) && resource.y == uint32_t(base.y);
  };
  constexpr auto READ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  CHECK(matches(received.color, input.color, input.color_base, READ)
        && matches(received.motion, input.velocity, input.velocity_base, READ)
        && matches(received.depth, input.depth, input.depth_base, READ)
        && matches(received.bias, input.mask, input.mask_base, READ)
        && matches(received.output, input.output, input.output_base, VK_IMAGE_LAYOUT_GENERAL));
  CHECK(execute(handle, commands, &input) == 0 && replaced == 2 && !received.reset);
  input.output_base.x = -1;
  CHECK(execute(handle, commands, &input) == 2 && native == 4 && last_reset && !input.reset && !untouched && retired_count == 1);
  CHECK(observations == 1 && upstream.source == sr::Source::XESS && upstream.command_buffer == commands
        && upstream.jitter_declared && upstream.jitter_x == .125f && upstream.jitter_y == .25f
        && upstream.device == device && upstream.context == reinterpret_cast<uintptr_t>(&game)
        && upstream.output_width == 1920 && upstream.output_height == 1080
        && matches(upstream.output, input.output, {9, 10}, VK_IMAGE_LAYOUT_GENERAL));
  input.output_base.x = 9;
  input.depth.range.layerCount = 0;
  CHECK(execute(handle, commands, &input) == 2 && native == 5 && untouched && !last_reset);
  CHECK(!upstream.reset && upstream.jitter_declared);
  CHECK(before_native == 4 && !fields.depth.image && fields.motion.image == input.velocity.image
        && fields.motion.x == 3 && fields.motion.y == 4 && fields.output.x == 9 && fields.output.y == 10);
  input.depth.range.layerCount = 1;
  input.mask_base.y = 37;
  game.scale_result = -1;
  CHECK(execute(handle, commands, &input) == 2 && native == 6);
  CHECK(before_native == 5 && fields.depth.image == input.depth.image && fields.depth.x == 5 && fields.depth.y == 6
        && !std::isfinite(original.jitterX) && original.motionScaleX == 600.f && original.motionScaleY == 540.f);
  input.mask_base.y = 8;
  input.render = {1921, 540};
  CHECK(execute(handle, commands, &input) == 2 && native == 7);
  CHECK(observations == 4 && !upstream.render_width && !upstream.render_height
        && upstream.jitter_declared && !std::isfinite(upstream.jitter_x));
  input.render = {960, 540};
  game.scale_result = 0;
  CHECK(execute(handle, commands, &input) == 0 && replaced == 3 && received.reset);
  config.quality = 105;
  config.flags = 1 | 4 | 16 | 64;
  game.init_result = -5;
  CHECK(init(handle, &config) == -5 && execute(handle, commands, &input) == 0 && replaced == 4 && !received.reset);
  CHECK(received.game_mode == sr::GameMode::QUALITY);
  CHECK(owner() == ticket && queried(received.game_mode, true));
  game.init_result = 0;
  CHECK(init(handle, &config) == 0 && retired_count == 2);
  const auto depth = input.depth;
  input.depth = {};
  CHECK(execute(handle, commands, &input) == 2 && native == 8);
  CHECK(before_native == 7 && !original.depth.image && original.motion.image && original.displayMotion
        && original.motionScaleX == 1200.f && original.motionScaleY == 1080.f);
  sr::provider_activity::original_vk = nullptr;
  CHECK(observations == 5 && matches(upstream.output, input.output, input.output_base, VK_IMAGE_LAYOUT_GENERAL)
        && upstream.render_width == 960 && upstream.render_height == 540);
  input.depth = depth;
  CHECK(execute(handle, commands, &input) == 0 && replaced == 5 && received.reset);
  CHECK(received.game_mode == sr::GameMode::ULTRA_QUALITY_PLUS && received.render_width == 960);
  CHECK(received.size_owner == ticket && queried(received.game_mode, false));
  CHECK(!received.motion_low_res && !received.hdr && !received.bias.image && received.mv_scale_x == 1200.f
        && received.mv_scale_y == 1080.f && matches(received.exposure, input.exposure, {}, READ)
        && received.exposure_scale == 0.25f);
  outcome = sr::DispatchResult::FAILED;
  CHECK(execute(handle, commands, &input) == -1000 && failed_count == 1 && native == 8);
  CHECK(observations == 5);
  outcome = sr::DispatchResult::BYPASS;
  CHECK(execute(handle, commands, &input) == 2 && native == 9 && last_reset && !untouched);
  CHECK(execute(handle, commands, &input) == 2 && native == 10 && !last_reset && untouched && retired_count == 2);
  CHECK(observations == 7);
  sr::provider_activity::fallback<sr::FrameVk> = nullptr;
  game.destroy_result = -2;
  CHECK(destroy(handle) == -2 && retired_count == 2 && owner() == ticket);
  game.destroy_result = 0;
  CHECK(destroy(handle) == 0 && retired_count == 3 && destroyed == 2 && !owner());

  // Attach the DX12 adapter to the same DLL, reuse a Vulkan address, then
  // detach DX12. Each Destroy must reach the SDK once and only its owner.
  CHECK(sr::xess::Install(module, EvaluateDx12, RetireDx12, Enabled));
  CHECK(create(instance, physical, device, &handle) == 0);
  CHECK(owner() && owner() != ticket);
  config.quality = UINT32_MAX;
  config.flags = 256 | 4;
  outcome = sr::DispatchResult::SUCCESS;
  CHECK(init(handle, &config) == 0 && execute(handle, commands, &input) == 0 && replaced == 6);
  CHECK(received.game_mode == sr::GameMode::UNKNOWN);
  CHECK(received.reset && received.auto_exposure && !received.exposure.image && received.exposure_scale == 0.25f
        && received.mv_scale_x == 1.25f && received.mv_scale_y == -2.f);
  other.config = config;
  auto* resource = reinterpret_cast<ID3D12Resource*>(uintptr_t{4});
  const sdk::Execution data{.color = resource, .motion = resource, .depth = resource, .output = resource, .render = {960, 540}};
  CHECK(dx12(&other, reinterpret_cast<ID3D12GraphicsCommandList*>(uintptr_t{105}), &data) == 0 && dx12_replaced == 1);
  CHECK(destroy(&other) == 0 && destroyed == 3 && dx12_retired == 1 && retired_count == 3);
  sr::xess::Uninstall();
  adapter::Sweep();
  CHECK(destroy(handle) == 0 && destroyed == 4 && retired_count == 4 && dx12_retired == 1);
  sr::provider_resolution::Uninstall();
  adapter::Uninstall();
  std::printf("SR XeSS Vulkan PASS replaced=%d fallback=%d failed=%d retired=%d dx12=%d\n",
              replaced, native, failed_count, retired_count, dx12_retired);
}
