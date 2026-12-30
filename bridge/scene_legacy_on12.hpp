/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d9.h>
#include <d3d9on12.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <memory>
#include <type_traits>
#include <utility>

#include "protocol.hpp"
#include "scene_legacy_dx9.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

// Resolve MSAA vectors in their own format. The layer alone follows the
// output color conversion. All D3D9 work precedes the first checkout.
class Resolve9On12 {
  using Surface = Microsoft::WRL::ComPtr<IDirect3DSurface9>;
  Surface motion_, alternate_, layer_;

  static void Prepare(IDirect3DDevice9* device, Image& image, Surface& cached,
                      D3DFORMAT color = D3DFMT_UNKNOWN, UINT width = 0, UINT height = 0) noexcept {
    const auto source = Surface9(image);
    D3DSURFACE_DESC desc{};
    if (!source || FAILED(source->GetDesc(&desc)) || image.x >= desc.Width || image.y >= desc.Height) {
      image = {};
      cached.Reset();
      return;
    }
    if (!image.width) image.width = desc.Width - image.x;
    if (!image.height) image.height = desc.Height - image.y;
    const bool layer = color != D3DFMT_UNKNOWN;
    if (!layer) {
      image.format = MotionFormat9(desc.Format);
      width = image.width;
      height = image.height;
      color = desc.Format;
    }
    if (image.width > desc.Width - image.x || image.height > desc.Height - image.y
        || (!layer && !MotionFormat(image.format))) {
      image = {};
      return;
    }
    if (desc.MultiSampleType == D3DMULTISAMPLE_NONE && desc.Format == color
        && width == image.width && height == image.height) {
      cached.Reset();
      return;
    }
    D3DSURFACE_DESC previous{};
    if (cached && (FAILED(cached->GetDesc(&previous)) || previous.Width != width || previous.Height != height
                   || previous.Format != color)) cached.Reset();
    const RECT area{static_cast<LONG>(image.x), static_cast<LONG>(image.y),
                    static_cast<LONG>(image.x + image.width), static_cast<LONG>(image.y + image.height)};
    const bool full = image.width == desc.Width && image.height == desc.Height;
    if ((!cached && FAILED(device->CreateRenderTarget(width, height, color, D3DMULTISAMPLE_NONE,
                                                        0, FALSE, &cached, nullptr)))
        || FAILED(device->StretchRect(source.Get(), full ? nullptr : &area, cached.Get(), nullptr, D3DTEXF_NONE))) {
      image = {};
      return;
    }
    image = {.handle = reinterpret_cast<uintptr_t>(cached.Get()), .key = image.key,
             .width = width, .height = height, .format = image.format};
  }

 public:
  Frame PrepareFrame(const auto& sink, IDirect3DDevice9* device, D3DFORMAT color, UINT width, UINT height,
                     const Frame& fields) noexcept {
    if constexpr (requires { sink.RequestedScene(); }) {
      if (sink.RequestedScene()) {
        auto frame = fields;
        if (!sink.RequestedMotion()) frame.motion = frame.alternate_motion = {};
        if (SameRegion(frame.motion, frame.alternate_motion)) frame.alternate_motion = {};
        if (SameRegion(frame.depth, frame.alternate_depth)) frame.alternate_depth = {};
        if (!sink.RequestedHudless()) frame.before_ui = {};
        Prepare(device, frame.motion, motion_);
        Prepare(device, frame.alternate_motion, alternate_);
        Prepare(device, frame.before_ui, layer_, color, width, height);
        return frame;
      }
    }
    *this = {};
    return {};
  }
};

// The frame owns all borrowed resources until the direct queue has
// submitted the color and every guide. One completion value returns them
// together, including when submission is rejected or throws.
class Checkout9On12 {
  struct Borrow {
    IDirect3DResource9* source = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
  };
  std::array<Borrow, 6> borrowed_{};  // color, two M, two D, one layer
  size_t count_ = 0;
  IDirect3DDevice9On12* interop_;
  ID3D12CommandQueue* queue_;
  ID3D12Fence* returned_;
  UINT64& serial_;
  HRESULT& error_;

  ID3D12Resource* Get(const Image& image) noexcept {
    if (!image) return nullptr;
    auto* source = reinterpret_cast<IDirect3DResource9*>(static_cast<uintptr_t>(image.handle));
    for (size_t i = 0; i < count_; ++i) {
      if (borrowed_[i].source == source) return borrowed_[i].resource.Get();
    }
    auto& lease = borrowed_[count_];
    if (FAILED(interop_->UnwrapUnderlyingResource(source, queue_, IID_PPV_ARGS(&lease.resource)))) return nullptr;
    lease.source = source;
    ++count_;
    return lease.resource.Get();
  }

 public:
  Checkout9On12(IDirect3DDevice9On12* interop, ID3D12CommandQueue* queue, ID3D12Fence* returned,
                UINT64& serial, HRESULT& error) noexcept
      : interop_(interop), queue_(queue), returned_(returned), serial_(serial), error_(error) {}
  Checkout9On12(const Checkout9On12&) = delete;
  Checkout9On12& operator=(const Checkout9On12&) = delete;

  HRESULT Open(IDirect3DSurface9* source) noexcept {
    auto& color = borrowed_[0];
    const auto hr = interop_->UnwrapUnderlyingResource(source, queue_, IID_PPV_ARGS(&color.resource));
    if (SUCCEEDED(hr)) {
      color.source = source;
      count_ = 1;
    }
    return hr;
  }

  ~Checkout9On12() {
    if (!count_) return;
    const auto signal = queue_->Signal(returned_, ++serial_);
    error_ = signal;
    while (count_) {
      auto& lease = borrowed_[--count_];
      const auto hr = interop_->ReturnUnderlyingResource(lease.source, SUCCEEDED(signal) ? 1u : 0u, &serial_, &returned_);
      if (SUCCEEDED(error_) && FAILED(hr)) error_ = hr;
    }
  }

  bool Submit(auto& sink, int64_t qpc, Frame& fields, const depth9::Converter& converter) {
    auto* color = borrowed_[0].resource.Get();
    constexpr auto STATE = D3D12_RESOURCE_STATE_COMMON;
    if constexpr (requires { sink.Facts(fields, sink.CurrentSequence()); }) {
      return sink.Submit12(queue_, color, STATE, qpc,
          [&](auto& channel, auto& planes, auto& vectors, ID3D12Device* device, ID3D12GraphicsCommandList* list,
              UINT index, DepthDemand demand, MotionCandidate& motion, SceneFrame& scene, auto& layers,
              uint64_t& before_ui, auto& other_planes, auto& other_vectors, auto& other,
              SceneLayout* layout) noexcept -> DepthFrame {
            auto& writer = channel.depth12;
            if (writer) writer->Release(index, demand == DepthDemand::NONE);
            if (!sink.RequestedScene()) return {};
            const auto sequence = sink.CurrentSequence();
            const auto reference = fields.reference ? fields.reference : sequence - 1;
            if (demand == DepthDemand::NONE) fields.depth = fields.alternate_depth = {};
            if (!sink.RequestedMotion()) fields.motion = fields.alternate_motion = {};
            if (!sink.RequestedHudless()) fields.before_ui = {};
            const bool copy = fields.motion || fields.depth || fields.alternate_motion || fields.alternate_depth
                           || fields.before_ui;
            if (!writer && copy) {
              try {
                using Writer = typename std::remove_reference_t<decltype(writer)>::element_type;
                writer = std::make_shared<Writer>();
              } catch (...) {
                // Camera and measured phase still belong to this frame.
              }
            }
            const auto record_motion = [&](const Image& image, bool secondary) -> MotionCandidate {
              const auto plane = MotionFormatIndex(image.format);
              if (!writer || plane == MOTION_FORMATS.size()) return {};
              auto* src = Get(image);
              if (!src) return {};
              return writer->RecordMotion(channel, secondary ? other_vectors[plane] : vectors[plane], device,
                  list, index, src, STATE, image.format, image.width, image.height, image.key, reference,
                  {.x = image.x, .y = image.y, .subresource = image.subresource, .secondary = secondary});
            };
            const auto record_depth = [&](const Image& image, bool secondary) -> DepthFrame {
              auto* src = writer ? Get(image) : nullptr;
              if (!src) return {};
              const bool saved = converter.IsSnapshot9(reinterpret_cast<IDirect3DSurface9*>(static_cast<uintptr_t>(image.handle)));
              // CaptureBeforeClear9 writes R16F or R32F into its own color
              // target. Disambiguate R16_TYPELESS without changing raw DSV Z.
              const auto view = saved && src->GetDesc().Format == DXGI_FORMAT_R16_TYPELESS
                  ? DXGI_FORMAT_R16_FLOAT : image.format;
              auto depth = writer->Record(channel, secondary ? other_planes : planes, device, list, index,
                  demand, src, image.key, image.reversed, {.state = STATE, .x = image.x, .y = image.y,
                  .width = image.width, .height = image.height, .subresource = image.subresource,
                  .secondary = secondary, .normalized = saved, .view = view});
              if (depth.texture) {
                depth.camera = fields.camera;
                depth.before_clear = saved;
              }
              return depth;
            };
            motion = record_motion(fields.motion, false);
            if (!motion.texture) {
              fields.motion = std::exchange(fields.alternate_motion, {});
              fields.motion_layout = std::exchange(fields.alternate_motion_layout, 0);
              motion = record_motion(fields.motion, false);
            } else if (channel.extra) {
              other.motion = record_motion(fields.alternate_motion, true);
            }
            if (!other.motion.texture) fields.alternate_motion = {};
            auto depth = record_depth(fields.depth, false);
            if (!depth.texture) {
              fields.depth = std::exchange(fields.alternate_depth, {});
              depth = record_depth(fields.depth, false);
            } else if (channel.extra) {
              other.depth = record_depth(fields.alternate_depth, true);
            }
            if (!other.depth.texture) fields.alternate_depth = {};
            if (depth.texture) {
              scene.has_depth = 1;
              scene.width = fields.depth.width;
              scene.height = fields.depth.height;
            } else {
              fields.depth = {};
              depth.camera = fields.camera;
            }
            if (writer && fields.before_ui) {
              const auto& image = fields.before_ui;
              if (auto* src = Get(image)) {
                before_ui = writer->RecordHudless(channel, layers, device, list, index, src, STATE,
                    {.x = image.x, .y = image.y, .subresource = image.subresource});
              }
            }
            sink.ApplyPhase(fields, channel.session->route, scene);
            other.facts = sink.Facts(fields, sequence);
            layout->motion_layout = fields.motion_layout;
            layout->other_motion_layout = fields.alternate_motion_layout;
            return depth;
          });
    } else {
      return sink.Submit12(queue_, color, STATE, qpc);
    }
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy
