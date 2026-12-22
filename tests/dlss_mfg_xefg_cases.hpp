/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <exception>
#include <memory>

#include <temporal/dlss_mfg_xefg.hpp>

#include "d3d12_test_gpu.hpp"

namespace dlss_mfg_xefg_cases {

template <typename Check>
void Run(const Check& check, bool hardware) {
  namespace mfg = renodx::addons::dlss5::temporal_backend::dlss_mfg;
  try {
    d3d12_test::Gpu gpu(hardware);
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
