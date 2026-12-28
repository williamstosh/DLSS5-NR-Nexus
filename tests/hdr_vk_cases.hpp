/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "d3d12_test_gpu.hpp"

namespace hdr_vk_cases {

inline void Run(const VkDeviceCreateInfo& info, std::array<VkQueueFamilyProperties, 1> families) {
  namespace backend = renodx::addons::dlss5::temporal_backend;
  namespace device = renodx::addons::dlss5::temporal::vulkan;
  namespace hdr = renodx::addons::dlss5::hdr;
  namespace runtime = renodx::addons::dlss5::internal;
  namespace sr = renodx::addons::dlss5::sr;
  namespace video = renodx::addons::dlss5::sr::video;
  using Engine = renodx::addons::dlss5::ui::independent_fg_panel::Engine;
  using Queues = device::PresentationQueues;
  using d3d12_test::Check;

  const auto mode = video::mode.exchange(static_cast<uint32_t>(video::Mode::OFF));
  const auto fg = runtime::independent_fg_enabled.exchange(0);
  const auto estimation = runtime::temporal_guide_estimation_enabled.exchange(true);
  const auto engine = runtime::independent_fg_startup_engine.exchange(runtime::kDlssMfgEngine);
  const auto previous = hdr::backend.exchange(0);
  Check(runtime::vk::RequestedVulkanOutput().Queues() == Queues::NONE, "Vulkan SDR retains native WSI without a filter");
  for (auto selection : {hdr::Backend::RENOFX, hdr::Backend::HANS, hdr::Backend::TRUEHDR}) {
    hdr::backend = static_cast<uint32_t>(selection);
    const auto direct = runtime::vk::RequestedVulkanOutput();
    Check(direct.hdr && direct.dxgi && !direct.video && !direct.fg && !direct.mfg
              && direct.Queues() == Queues::ACQUIRE && !runtime::vk::VulkanFgGuidesRequested(),
          "Vulkan HDR alone selects one bridge without temporal guides");
  }
  runtime::independent_fg_enabled = 1;
  const auto sr_enabled = sr::enabled.exchange(true);
  video::mode = static_cast<uint32_t>(video::Mode::FIT);
  const auto combined = runtime::vk::RequestedVulkanOutput();
  Check(combined.hdr && combined.video && combined.mfg && !combined.FsrBridge() && combined.Queues() == Queues::ACQUIRE,
        "Vulkan HDR, MFG and VSR share one DXGI owner");
  Check(runtime::vk::NeedsSuperSamplingDevice() && !runtime::PresentSrRequested(),
        "VSR keeps its own output while the game can still use unified Vulkan SR");
  sr::enabled = false;
  Check(runtime::vk::RequestedVulkanOutput().video && !runtime::vk::NeedsSuperSamplingDevice(),
        "disabling game SR does not turn off VSR");
  sr::enabled = sr_enabled;
  runtime::independent_fg_startup_engine = static_cast<uint32_t>(Engine::AMD_FSR);
  const auto fsr = runtime::vk::RequestedVulkanOutput();
  Check(fsr.hdr && fsr.video && fsr.FsrBridge() && fsr.Queues() == Queues::PRESENT_AND_ACQUIRE,
        "Vulkan FSR can fall back to its native SDK if the HDR upgrade fails");
  runtime::vk::PresentWindow window;
  // The simulated window owns no Vulkan semaphore or native device.
  window.device.device_proc = +[](VkDevice, const char*) -> PFN_vkVoidFunction { return nullptr; };
  runtime::vk::PresentSlot slot{.acquire_id = 1};
  window.module = std::make_shared<backend::client::Module>();
  window.dlaa_device = device::DlaaDeviceAvailability::READY;
  window.dlaa_color = true;
  window.dlaa_queue_flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
  for (const auto route : {combined, fsr}) {
    const auto readers = runtime::vk::AttachmentDepthConsumers(window, slot, {.nr = true, .sr = true, .fg = true}, route);
    Check(readers.nr && readers.fg && !readers.sr,
          "the VSR frontend owns SR while NR and guided FG can still consume application depth");
  }
  const auto vsr = runtime::vk::VulkanOutput{.dxgi = true, .video = true};
  Check(runtime::vk::AttachmentDepthConsumers(window, slot, {.nr = true}, vsr).nr
            && !runtime::vk::AttachmentDepthConsumers(window, slot, {.sr = true, .fg = true}, vsr).Any(),
        "a VSR route alone cannot arm an unavailable generator or a second Present SR");
  device::DeviceCreation scarce(info);
  fsr.Reserve(scarce, families);
  Check(scarce.acquire_index == 1 && scarce.present_index == UINT32_MAX, "Vulkan FSR bridge needs one spare queue");
  families[0].queueCount = 3;
  device::DeviceCreation both(info);
  fsr.Reserve(both, families);
  Check(both.acquire_index == 2 && both.present_index == 1 && info.pQueueCreateInfos[0].queueCount == 1,
        "Vulkan HDR keeps the SDK fallback queues separate from the application");
  hdr::backend = previous;
  video::mode = mode;
  runtime::independent_fg_enabled = fg;
  runtime::temporal_guide_estimation_enabled = estimation;
  runtime::independent_fg_startup_engine = engine;

  d3d12_test::Gpu gpu;
  const auto motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT);
  const auto depth = gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT);
  const auto color = gpu.Texture(16, 16, DXGI_FORMAT_R16G16B16A16_FLOAT);
  backend::vulkan::Source source{.extent = {8, 8}, .source_epoch = 9, .source_sequence = 4};
  backend::vulkan::EstimateReceipt guides{.dx12 = {.source_generation = 9, .source_sequence = 4,
      .width = 8, .height = 8}, .completion_value = 3};
  guides.dx12.motion = motion.Get();
  guides.dx12.depth = depth.Get();
  guides.dx12.motion_ready = guides.dx12.depth_ready = true;
  guides.depth.source = backend::vulkan::DepthSource::NATIVE;
  guides.raster_jitter_uv = std::array{.25f / 8.f, -.375f / 8.f};
  runtime::vk::VulkanMfg::Frame frame{source, guides, 16.f, false};
  backend::WindowFrameDx12 output{.color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, .complete_base = color.Get()};
  Check(frame.PrepareFsr(output) && output.motion == motion.Get() && output.depth == depth.Get()
            && output.motion_scale_x == 8.f && output.motion_scale_y == 8.f && output.complete_base == color.Get()
            && output.color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
            && output.jitter_x == .25f && output.jitter_y == -.375f
            && frame.fg_depth == backend::vulkan::DepthSource::NATIVE,
        "FSR uses source-resolution guides and phase while preserving the physical HDR base");
  Check(!output.media.identified, "the cross-API frontend does not identify game color as media");
  source.media_identified = true;
  Check(frame.PrepareFsr(output) && output.media.identified, "the actual source owns media identification");
  source.media_identified = false;
  source.visible = {.offset = {1, 1}, .extent = {6, 6}};
  guides.raster_jitter_uv.reset();
  Check(frame.PrepareFsr(output) && output.depth == depth.Get() && output.motion == motion.Get()
            && output.jitter_x == 0.f && output.jitter_y == 0.f
            && frame.fg_depth == backend::vulkan::DepthSource::NATIVE,
        "an interior view retains normalized full-raster depth and motion without stale jitter");
  const auto partial = gpu.Texture(6, 6, DXGI_FORMAT_R16_FLOAT);
  guides.dx12.depth = partial.Get();
  Check(frame.PrepareFsr(output) && !output.depth && output.motion == motion.Get()
            && frame.fg_depth == backend::vulkan::DepthSource::FIXED_PLANE,
        "an unmapped partial depth texture cannot replace full-raster depth or discard motion");
  guides.dx12.depth = depth.Get();
  guides.depth.source = backend::vulkan::DepthSource::FIXED_PLANE;
  Check(frame.PrepareFsr(output) && !output.depth && output.motion == motion.Get()
            && frame.fg_depth == backend::vulkan::DepthSource::FIXED_PLANE,
        "a cropped synthetic plane still needs full-raster fallback depth");
  source.visible.extent.width = 8;
  Check(!frame.PrepareFsr(output), "Vulkan HDR rejects out-of-range FSR views");
  source.visible = {};
  ++source.source_sequence;
  Check(!frame.PrepareFsr(output), "Vulkan HDR never reuses guides from a different application source");
  std::cout << "VULKAN_HDR_ROUTES evidence=MOCK independent=3 mfg=1 fsr=1 scarce_queue=1 "
               "guide_resources=WARP scaled_color=1 partial_depth=1 stale_source=rejected\n";
}

}  // namespace hdr_vk_cases
