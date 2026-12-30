/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "game_xefg_recording_dx12.hpp"
#include "standalone_xefg_dx12.hpp"
#include "../ui/layer_view_owned_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::dlss_mfg {

namespace recording = standalone_xefg::game_recording;
namespace sdk = standalone_xefg;
namespace sl_output = standalone_xefg::streamline;
using Microsoft::WRL::ComPtr;

// One context per output geometry, shared by the slots that still reference
// its GPU work. A rate change only changes the active span on the next pair.
struct XeFgModel {
  std::shared_ptr<sdk::Runtime> runtime;
  sdk::tensor::Adapter tensor;
  recording::Recorder recorder;
  sdk::tensor::NativeInterface native_interface = nullptr;
  ComPtr<ID3D12Device> device;
  std::array<ComPtr<ID3D12Resource>, sdk::compatibility::MAX_INTERPOLATIONS> generated;
  bool failed = false;

  // The private Intel context creates native CPU descriptor handles. A
  // ReShade command list would decode them as virtual heap offsets on UAV
  // clears. Borrow its native list only for the matching SDK recording.
  ID3D12GraphicsCommandList* RecordingList(ID3D12GraphicsCommandList* list) const noexcept {
    return native_interface && list ? static_cast<ID3D12GraphicsCommandList*>(native_interface(list)) : list;
  }

  static uint32_t Capacity(const sdk::Runtime& runtime) noexcept {
    return runtime.image_state == sdk::compatibility::State::ENABLED ? runtime.compatibility_capacity : 1u;
  }

  static std::shared_ptr<XeFgModel> Create(ID3D12Device* device, const std::shared_ptr<sdk::Runtime>& runtime,
                                         sdk::tensor::NativeInterface native, const recording::Configuration& config) {
    auto model = std::shared_ptr<XeFgModel>(new XeFgModel{}, [](XeFgModel* value) {
      // An Intel context whose destruction failed still owns its DLL and device.
      if (value->recorder.Destroy()) delete value;
    });
    model->runtime = runtime;
    model->native_interface = native;
    if (native) device = static_cast<ID3D12Device*>(native(device));
    if (!device) return {};
    model->device = device;
    const auto setup = [&](ID3D12Device* target) {
      return model->recorder.Setup(runtime->frame_generation, runtime->image_state, runtime->compatibility_capacity,
                                   target, config);
    };
    if (!runtime->tensor_fatbin.empty() && model->tensor.InitializeDevice(device, runtime->tensor_fatbin, native)) {
      if (setup(model->tensor.Device())) return model;
      if (!model->recorder.Destroy()) return {};
      model->tensor.Reset();
    }
    return setup(device) ? model : nullptr;
  }
};

// The presenter owns these snapshots, not the NGX worker. The previous
// frame remains pinned through the current pair's last consuming list.
struct GuideSlot : sdk::GuideSlot {
  ui::layer_view::OwnedGuideCapture layer_view;
  std::array<ComPtr<ID3D12Resource>, 5> snapshots;
  recording::Source source;
  sdk::FrameHistory history;
  std::shared_ptr<XeFgModel> model;
  GuideSlot* previous = nullptr;
  uint32_t requested = 0;
  uint32_t next_index = 1;
  uint64_t tensor_launches = 0;

  bool Snapshot(ID3D12Device* device, const sdk::Frame& frame, const sdk::Resource& depth,
                const sdk::Resource& motion, GuideSlot* accepted) noexcept {
    previous = nullptr;
    requested = 0;
    next_index = 1;
    tensor_launches = 0;
    source = {};
    history = {.epoch = frame.source_epoch, .sequence = frame.source_sequence, .nr_edited = frame.nr_edited,
               .camera_domain = frame.camera_domain, .shared_depth_policy = frame.shared_depth_policy};
    const auto base = sdk::Extent(frame.base);
    if (!base.x || !base.y) return false;
    const std::array resources{&frame.base, &depth, &motion, &frame.ui, &frame.hudless};
    const std::array images{&source.color, &source.depth, &source.motion, &source.ui, &source.hudless};
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    for (size_t i = 0; i < resources.size(); ++i) {
      const auto& input = *resources[i];
      if (!input.texture && i >= 3) continue;
      const auto extent = sdk::Extent(input);
      if (!extent.x || !extent.y || (i >= 3 && (extent.x != base.x || extent.y != base.y))) return false;
      history.regions[i] = {input.offset.x, input.offset.y, extent.x, extent.y};
      auto& image = *images[i];
      image = {input.texture, input.offset.x, input.offset.y, extent.x, extent.y};
      // The calibrated depth and dilated motion already live in this slot.
      if ((i == 1 && input.texture != frame.depth.texture) || (i == 2 && input.texture != frame.motion.texture)) {
        if (input.state != read) return false;
        continue;
      }
      auto desc = input.texture->GetDesc();
      // The Intel colour planes use a compact output grid. Motion vectors
      // keep their original grid and pixel units even on a cropped view.
      const bool crop = (i == 0 || i >= 3) && (desc.Width != extent.x || desc.Height != extent.y);
      if (crop) {
        desc.Width = extent.x;
        desc.Height = extent.y;
        desc.MipLevels = 1;
        image.x = image.y = 0;
      }
      auto& target = snapshots[i];
      const auto allocated = (target ? target->GetDesc() : D3D12_RESOURCE_DESC{});
      if (desc.Width != allocated.Width || desc.Height != allocated.Height || desc.Format != allocated.Format
          || desc.MipLevels != allocated.MipLevels) {
        constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Alignment = 0;
        target.Reset();
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, read,
                                                    nullptr, IID_PPV_ARGS(&target)))) return false;
      }
      sdk::Transition(commands.Get(), input.texture, input.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      sdk::Transition(commands.Get(), target.Get(), read, D3D12_RESOURCE_STATE_COPY_DEST);
      if (crop) {
        const D3D12_BOX box{input.offset.x, input.offset.y, 0, input.offset.x + extent.x, input.offset.y + extent.y, 1};
        const D3D12_TEXTURE_COPY_LOCATION from{.pResource = input.texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                               .SubresourceIndex = 0};
        const D3D12_TEXTURE_COPY_LOCATION to{.pResource = target.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                             .SubresourceIndex = 0};
        commands->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
      } else {
        commands->CopyResource(target.Get(), input.texture);
      }
      sdk::Transition(commands.Get(), target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
      sdk::Transition(commands.Get(), input.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, input.state);
      image.resource = target.Get();
    }
    std::ranges::copy(frame.constants.viewMatrix, source.view.begin());
    std::ranges::copy(frame.constants.projectionMatrix, source.projection.begin());
    source.resolution = {static_cast<float>(base.x), static_cast<float>(base.y)};
    source.jitter = {frame.constants.jitterOffsetX, frame.constants.jitterOffsetY};
    source.motion_scale = {frame.constants.motionVectorScaleX, frame.constants.motionVectorScaleY};
    source.render_ms = frame.constants.frameRenderTime;
    if (accepted && accepted != this && frame.constants.resetHistory == 0 && accepted->model == model
        && history.Follows(accepted->history)) {
      previous = accepted;
    }
    return true;
  }

  static sl_output::PhaseOutput Acquire(void* context, const sl_output::PhaseRequest& request) noexcept {
    auto& slot = *static_cast<GuideSlot*>(context);
    if (request.reset || !slot.previous || !slot.model || slot.model->failed || !request.list || !request.output
        || request.index != slot.next_index || request.index > request.count
        || (slot.requested && request.count != slot.requested)) return {};
    auto& model = *slot.model;
    const auto& config = model.recorder.Format();
    const auto desc = request.output->GetDesc();
    const auto& [x, y, width, height] = slot.history.regions[0];
    const bool regional = desc.Width != width || desc.Height != height;
    if (!model.recorder.Ready() || request.count > config.interpolations
        || width != config.width || height != config.height || uint64_t(x) + width > desc.Width
        || uint64_t(y) + height > desc.Height || (regional && !request.base)
        || fg_ui_composition::FormatFamily(desc.Format) != fg_ui_composition::FormatFamily(config.format)) return {};
    slot.requested = request.count;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    std::array<ID3D12Resource*, sdk::compatibility::MAX_INTERPOLATIONS> images{};
    if (!regional && request.count == 1 && desc.Format == config.format
        && (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
      images[0] = request.output;
    } else {
      // Intel captures the entire destination array at the first phase. The
      // subsequent NGX destinations aren't available yet and cannot alias.
      for (uint32_t i = 0; i < request.count; ++i) {
        auto& image = model.generated[i];
        if (!image) {
          constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
          const D3D12_RESOURCE_DESC target{
              .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = config.width, .Height = config.height,
              .DepthOrArraySize = 1, .MipLevels = 1, .Format = config.format, .SampleDesc = {1, 0},
              .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
          if (FAILED(model.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &target, uav, nullptr,
                                                           IID_PPV_ARGS(&image)))) return {};
        }
        images[i] = image.Get();
      }
    }
    const auto& current = slot.source;
    const auto mode = (current.hudless.resource
        ? (current.ui.resource ? XEFG_SWAPCHAIN_UI_MODE_HUDLESS_UITEXTURE : XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_HUDLESS)
        : (current.ui.resource ? XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_UITEXTURE : XEFG_SWAPCHAIN_UI_MODE_NONE));
    const auto index = request.index - 1;
    auto* recording = model.RecordingList(request.list);
    if (!recording) return {};
    if (!model.tensor.RecordOnBorrowedList(recording, [&](ID3D12GraphicsCommandList* list) noexcept {
          return model.recorder.Record(list, slot.previous->source, current, std::span(images.data(), request.count),
                                       index, mode);
        }, &slot.tensor_launches)) {
      model.failed = true;
      return {};
    }
    ++slot.next_index;
    if (regional) {
      // Streamline owns the full presentation raster. Preserve the current B
      // outside the game's active region, including letterbox and pillarbox.
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      constexpr auto src = D3D12_RESOURCE_STATE_COPY_SOURCE;
      constexpr auto dst = D3D12_RESOURCE_STATE_COPY_DEST;
      sdk::Transition(request.list, request.base, read, src);
      sdk::Transition(request.list, request.output, uav, dst);
      request.list->CopyResource(request.output, request.base);
      sdk::Transition(request.list, request.base, src, read);
      sdk::Transition(request.list, images[index], uav, src);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = images[index], .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                             .SubresourceIndex = 0};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = request.output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                           .SubresourceIndex = 0};
      request.list->CopyTextureRegion(&to, x, y, 0, &from, nullptr);
      sdk::Transition(request.list, images[index], src, uav);
      sdk::Transition(request.list, request.output, dst, uav);
      return {.image = request.output, .state = uav};
    }
    return {.image = images[index], .state = uav};
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dlss_mfg
