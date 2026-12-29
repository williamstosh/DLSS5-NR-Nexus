/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <span>

#include <temporal/dlss_mfg_xefg.hpp>
#include <temporal/standalone_xefg_camera.hpp>
#include <embed/standalone_xefg_sdk_depth.h>

#include "d3d12_test_gpu.hpp"

namespace dlss_mfg_xefg_cases {

template <typename Check>
void Run(const Check& check, bool hardware) {
  namespace mfg = renodx::addons::dlss5::temporal_backend::dlss_mfg;
  try {
    d3d12_test::Gpu gpu(hardware);
    {
      namespace hdr = renodx::addons::dlss5::hdr;
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      auto linear = gpu.Texture(8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
      auto base = gpu.Texture(8, 8, DXGI_FORMAT_R10G10B10A2_UNORM);
      auto source = gpu.CreateTextureTransfer(linear.Get());
      std::array<std::array<uint16_t, 4>, 64> pixels{};
      // Neutral 80 and 640 nit patches in the game's absolute linear domain.
      for (size_t i = 0; i < pixels.size(); ++i) {
        pixels[i].fill(i % 2 ? 0x4800 : 0x3c00);
        pixels[i][3] = 0x3c00;
      }
      gpu.UploadTexture(linear.Get(), source, reinterpret_cast<const uint8_t*>(pixels.data()),
                        sizeof(pixels), 8 * sizeof(pixels[0]));
      gpu.Transition(linear.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
      hdr::PassDx12 pass;
      mfg::GuideSlot slot;
      slot.commands = gpu.list;
      mfg::sdk::Frame frame{.base = {base.Get()}, .hudless = {
          .texture = linear.Get(), .state = read, .offset = {1, 2}, .extent = {6, 4},
          .producer_fence = gpu.fence.Get(), .producer_value = 1,
          .color_transform = hdr::PassSettings{.mode = 6}}};
      const auto record = [&] {
        return mfg::sdk::RecordHudlessColor(gpu.device.Get(), gpu.queue.Get(), &pass, &slot, 0, &frame);
      };
      d3d12_test::Check(record() && frame.hudless.texture != linear.Get()
          && frame.hudless.texture->GetDesc().Format == base->GetDesc().Format
          && frame.hudless.state == D3D12_RESOURCE_STATE_COMMON && !frame.hudless.color_transform
          && frame.hudless.offset.x == 1 && frame.hudless.extent.y == 4
          && frame.hudless.producer_fence == gpu.fence.Get() && frame.hudless.producer_value == 1,
          "XeFG consumes a separate HDR10 H while retaining source ordering and crop");
      auto converted = gpu.CreateTextureTransfer(frame.hudless.texture);
      gpu.Transition(frame.hudless.texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(frame.hudless.texture, converted);
      gpu.Transition(frame.hudless.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Transition(linear.Get(), read, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(linear.Get(), source);
      gpu.Submit();
      const auto unchanged = gpu.ReadTexture(source);
      check(unchanged.size() == sizeof(pixels) && std::memcmp(unchanged.data(), pixels.data(), sizeof(pixels)) == 0,
            "XeFG color conversion leaves the original FP16 image unchanged");
      const auto pq = gpu.ReadTexture(converted);
      for (size_t i = 0; i < pixels.size(); ++i) {
        uint32_t pixel = 0;
        std::memcpy(&pixel, pq.data() + i * sizeof(pixel), sizeof(pixel));
        const int expected = i % 2 ? 719 : 497;
        for (UINT shift : {0u, 10u, 20u}) {
          d3d12_test::Check(std::abs(static_cast<int>((pixel >> shift) & 1023u) - expected) <= 1,
                            "XeFG HDR10 H preserves absolute luminance including super-white");
        }
      }
      frame.hudless = {.texture = base.Get()};
      check(record() && frame.hudless.texture == base.Get(), "a matching image needs no color conversion");
      frame.hudless = {.texture = linear.Get(), .color_transform = hdr::PassSettings{.mode = 3}};
      check(!record() && frame.hudless.texture == linear.Get(), "a neural B output cannot be substituted for H");
      auto sdr = gpu.Texture(8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST);
      auto upload = gpu.CreateTextureTransfer(sdr.Get());
      std::array<uint32_t, 64> white;
      white.fill(0xffffffffu);
      gpu.UploadTexture(sdr.Get(), upload, reinterpret_cast<const uint8_t*>(white.data()), sizeof(white), upload.row_bytes);
      gpu.Transition(sdr.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      const auto white_code = [&](uint32_t mode) {
        frame.hudless = {.texture = sdr.Get(), .color_transform = hdr::PassSettings{.mode = mode}};
        d3d12_test::Check(record() && frame.hudless.texture != sdr.Get(), "SDR H follows B's active tone mapper");
        gpu.Transition(frame.hudless.texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(frame.hudless.texture, converted);
        gpu.Transition(frame.hudless.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Submit();
        uint32_t pixel = 0;
        std::memcpy(&pixel, gpu.ReadTexture(converted).data(), sizeof(pixel));
        return pixel & 1023u;
      };
      const auto boost = white_code(1);
      const auto hans = white_code(2);
      check(boost >= 768 && boost <= 770 && hans > 595 && hans < boost,
            "RenoFX and HAnS replay the same white response on H as on B");
      std::cout << "PASS XeFG HUDless scRGB to PQ: absolute luminance, crop, fence and source preservation\n";
      std::cout << "PASS XeFG HUDless SDR to PQ: RenoFX=" << boost << " HAnS=" << hans << '\n';
    }
    {
      namespace camera = renodx::addons::dlss5::temporal_backend::standalone_xefg_camera;
      using camera::MotionDejitterCorrection;
      const auto correction = MotionDejitterCorrection({-0.25f, 0.25f}, {0.25f, -0.25f},
          {2.f, -2.f}, {4, 4}, {4, 4});
      d3d12_test::Check(correction == std::array{0.25f, 0.25f},
            "jitter delta uses signed declared raw-vector scale in both axes");
      d3d12_test::Check(MotionDejitterCorrection({0.25f, -0.25f}, {0.25f, -0.25f}, {2.f, 2.f},
                {4, 4}, {8, 8}) == std::array{-0.125f, 0.125f},
            "previous jitter is converted to the current guide grid");
      d3d12_test::Check(!MotionDejitterCorrection({0.f, 0.f}, {0.f, 0.f}, {0.f, 1.f}, {4, 4}, {4, 4}),
            "unavailable motion scale cannot supply a correction");
      camera::D3D12DeviceDepth processor;

      d3d12_test::Check(processor.Initialize(gpu.device.Get(), std::as_bytes(__standalone_xefg_sdk_depth)),
            "production motion correction PSO");
      for (const auto format : {DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32G32_FLOAT}) {
        constexpr UINT width = 5, height = 3;
        constexpr size_t texels = width * height;
        auto motion = gpu.Texture(width, height, format, D3D12_RESOURCE_STATE_COPY_DEST);
        auto source = gpu.CreateTextureTransfer(motion.Get());
        std::array<float, texels * 2> full{};
        std::array<uint16_t, texels * 2> half{};
        for (size_t i = 0; i < texels; ++i) {
          full[2 * i] = 0.5f;
          full[2 * i + 1] = -0.5f;
          half[2 * i] = 0x3800;
          half[2 * i + 1] = 0xB800;
        }
        const bool fp16 = format == DXGI_FORMAT_R16G16_FLOAT;
        if (fp16) {
          gpu.UploadTexture(motion.Get(), source, reinterpret_cast<const uint8_t*>(half.data()),
                            sizeof(half), width * 2 * sizeof(uint16_t));
        } else {
          gpu.UploadTexture(motion.Get(), source, reinterpret_cast<const uint8_t*>(full.data()),
                            sizeof(full), width * 2 * sizeof(float));
        }
        constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
        camera::D3D12DeviceDepth::Slot slot;
        auto* corrected = processor.RecordDejitter(gpu.list.Get(), {motion.Get(), format}, {1, 1, 3, 2},
                                                    *correction, &slot);
        d3d12_test::Check(corrected && corrected != motion.Get() && corrected->GetDesc().Format == format,
              "correction preserves source format in a separate owned surface");
        auto result = gpu.CreateTextureTransfer(corrected);
        gpu.Transition(corrected, read, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(corrected, result);
        gpu.Transition(motion.Get(), read, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(motion.Get(), source);
        gpu.Submit();
        const auto untouched = gpu.ReadTexture(source);
        d3d12_test::Check(untouched.size() == (fp16 ? sizeof(half) : sizeof(full))
                  && std::memcmp(untouched.data(), fp16 ? static_cast<const void*>(half.data())
                      : static_cast<const void*>(full.data()), untouched.size()) == 0,
              "application-owned motion snapshot is not modified");
        const auto corrected_bytes = gpu.ReadTexture(result);
        for (UINT y = 0; y < height; ++y) {
          for (UINT x = 0; x < width; ++x) {
            const bool active = x >= 1 && x < 4 && y >= 1;
            const size_t i = 2 * (y * width + x);
            if (fp16) {
              std::array<uint16_t, 2> actual{};
              std::memcpy(actual.data(), corrected_bytes.data() + i * sizeof(uint16_t), sizeof(actual));
              d3d12_test::Check(actual == (active ? std::array<uint16_t, 2>{0x3A00, 0xB400}
                                      : std::array<uint16_t, 2>{0x3800, 0xB800}),
                    "FP16 de-jitter changes only the active rectangle");
            } else {
              std::array<float, 2> actual{};
              std::memcpy(actual.data(), corrected_bytes.data() + i * sizeof(float), sizeof(actual));
              d3d12_test::Check(actual == (active ? std::array{0.75f, -0.25f} : std::array{0.5f, -0.5f}),
                    "FP32 de-jitter changes only the active rectangle");
            }
          }
        }
      }
      std::cout << "PASS native FG multi-frame motion de-jitter: signed units, dynamic guide grid, FP16/FP32 crop and original input\n";
    }
    mfg::XeFgModel model;
    check(model.RecordingList(gpu.list.Get()) == gpu.list.Get(), "borrowed commands stay native without a proxy");
    static thread_local ID3D12GraphicsCommandList* native = nullptr;
    native = gpu.list.Get();
    model.native_interface = +[](IUnknown*) noexcept -> IUnknown* { return native; };
    mfg::ComPtr<ID3D12CommandAllocator> allocator;
    mfg::ComPtr<ID3D12GraphicsCommandList> wrapped;
    d3d12_test::Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
                          && SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
                                                                   nullptr, IID_PPV_ARGS(&wrapped)))
                          && SUCCEEDED(wrapped->Close()), "second command list");
    check(model.RecordingList(wrapped.Get()) == gpu.list.Get() && !model.RecordingList(nullptr),
          "private XeFG uses the native list for native descriptor handles");
    native = nullptr;
    check(!model.RecordingList(wrapped.Get()), "unknown recording target never falls through to the proxy");
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const std::array original{
        gpu.Texture(8, 8, DXGI_FORMAT_R10G10B10A2_UNORM), gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT),
        gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT), gpu.Texture(), gpu.Texture(8, 8, DXGI_FORMAT_R10G10B10A2_UNORM)};
    mfg::sdk::Frame frame{
        .base = {original[0].Get()}, .motion = {original[2].Get()}, .depth = {original[1].Get()},
        .hudless = {original[4].Get()}, .ui = {original[3].Get()}, .source_epoch = 2, .source_sequence = 7};
    frame.constants.motionVectorScaleX = 8.0f;
    frame.constants.jitterOffsetY = -0.25f;
    frame.constants.viewMatrix[3] = 12.0f;
    frame.constants.projectionMatrix[2] = 4.0f;
    mfg::GuideSlot previous, current;
    previous.commands = current.commands = gpu.list;
    previous.model = current.model = std::make_shared<mfg::XeFgModel>();
    for (uint8_t i = 0; i < original.size(); ++i) gpu.Write(original[i].Get(), 31 + i);
    d3d12_test::Check(previous.Snapshot(gpu.device.Get(), frame, frame.depth, frame.motion, nullptr),
                      "XeFG seed snapshots");
    for (uint8_t i = 0; i < original.size(); ++i) gpu.Write(original[i].Get(), 81 + i);
    ++frame.source_sequence;
    const auto record = [&] {
      d3d12_test::Check(current.Snapshot(gpu.device.Get(), frame, frame.depth, frame.motion, &previous),
                        "XeFG current snapshots");
      return current.previous != nullptr;
    };
    check(record() && current.previous == &previous && current.source.motion_scale[0] == 8.0f
              && current.source.jitter[1] == -0.25f && current.source.view[3] == 12.0f
              && current.source.projection[2] == 4.0f, "XeFG pairs adjacent accepted sources with their own camera");
    check(!mfg::GuideSlot::Acquire(&current, {.list = gpu.list.Get(), .output = original[0].Get(),
                                             .count = 3, .index = 1, .reset = true}).image
              && current.next_index == 1 && current.requested == 0, "reset never dispatches an Intel phase");
    ++frame.source_epoch;
    check(!record(), "a new epoch cannot reuse the last accepted frame");
    --frame.source_epoch;
    ++frame.source_sequence;
    check(!record(), "a missing source cannot stretch the interpolation interval");
    --frame.source_sequence;
    frame.constants.resetHistory = 1;
    check(!record(), "camera reset seeds a new pair");
    frame.constants.resetHistory = 0;
    frame.nr_edited = true;
    check(!record(), "a change of NR ownership invalidates the pair");
    frame.nr_edited = false;
    frame.ui = {};
    check(!record() && !current.source.ui.resource, "a disappearing UI leaves no stale UI input");
    frame.ui.texture = original[3].Get();
    check(record(), "a valid source can pair again after rejected preparations");
    for (uint8_t i = 0; i < original.size(); ++i) {
      gpu.Write(original[i].Get(), 0);
      gpu.Transition(previous.snapshots[i].Get(), read, D3D12_RESOURCE_STATE_COMMON);
      gpu.Transition(current.snapshots[i].Get(), read, D3D12_RESOURCE_STATE_COMMON);
    }
    for (uint8_t i = 0; i < original.size(); ++i) {
      gpu.ExpectPixels(previous.snapshots[i].Get(), 31 + i);
      gpu.ExpectPixels(current.snapshots[i].Get(), 81 + i);
    }
    mfg::GuideSlot regional;
    regional.commands = gpu.list;
    for (auto* image : {&frame.base, &frame.ui, &frame.hudless, &frame.motion, &frame.depth}) {
      image->offset = {2, 1};
      image->extent = {4, 6};
    }
    const auto calibrated = gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT, read);
    const auto dilated = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, read);
    gpu.Write(frame.base.texture, 45);
    d3d12_test::Check(regional.Snapshot(gpu.device.Get(), frame, {calibrated.Get(), read, {2, 1}, {4, 6}},
                                        {dilated.Get(), read, {2, 1}, {4, 6}}, nullptr), "XeFG active region");
    check(regional.source.color.x == 0 && regional.source.color.y == 0 && regional.source.color.width == 4
              && regional.source.color.resource->GetDesc().Height == 6 && regional.source.ui.resource->GetDesc().Width == 4
              && regional.source.hudless.resource->GetDesc().Width == 4 && regional.history.regions[0][0] == 2
              && regional.history.regions[0][1] == 1, "XeFG compacts active colour while retaining the output origin");
    check(regional.source.depth.resource == calibrated.Get() && regional.source.motion.resource == dilated.Get()
              && regional.source.motion.x == 2 && regional.source.motion.y == 1
              && !regional.snapshots[1] && !regional.snapshots[2], "owned guides keep their grid without another copy");
    gpu.Transition(regional.source.color.resource, read, D3D12_RESOURCE_STATE_COMMON);
    gpu.ExpectPixels(regional.source.color.resource, 45);
    check(SUCCEEDED(gpu.device->GetDeviceRemovedReason()), "the XeFG caller can reuse all five original inputs");
  } catch (const std::exception& error) {
    check(false, error.what());
  }
}

}  // namespace dlss_mfg_xefg_cases
