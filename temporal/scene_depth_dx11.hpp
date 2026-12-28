/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker v1.8.2 live_d3d11.cpp, State::CopyDepth,
// State::CloseStats and ComparesDepth. Copyright (c) 2026 Michael Robles (MIT).
#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <utility>

#include "scene_inputs_dx11.hpp"
#include "../bridge/scene_camera_vs.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::dx11::discovery {

struct DepthProjection {
  bridge::SceneProjection camera;
  bool reversed = true;  // Decoded temporal inputs already use near-one Z.
};

// A private copy of this application's depth plane. The native DSV and
// texture may be cleared or released before a consumer is ready.
struct DepthImage {
  ComPtr<ID3D11Texture2D> copy, normalized;
  ComPtr<ID3D11ShaderResourceView> plane;
  ComPtr<ID3D11UnorderedAccessView> output;
  ComPtr<ID3DDeviceContextState> state;
  ComPtr<ID3D11ComputeShader> decode;
  ComPtr<ID3D11Buffer> constants;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool reversed = false, decoded = false;
  bridge::SceneProjection camera;
#if defined(NR_NEXUS_DEV_CONTROL)
  bridge::camera_vs::Tally::Evidence camera_evidence;
#endif
};

namespace depth_policy = ::scene_feed::live_policy;

inline std::optional<bool> DepthWriteDirection(ID3D11DeviceContext* context) noexcept {
  ComPtr<ID3D11DepthStencilState> state;
  context->OMGetDepthStencilState(&state, nullptr);
  if (!state) return false;  // D3D11 default: LESS and all depth bits writable.
  D3D11_DEPTH_STENCIL_DESC desc{};
  state->GetDesc(&desc);
  const auto compare = desc.DepthFunc;
  if (!desc.DepthEnable || desc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ALL) return std::nullopt;
  if (compare == D3D11_COMPARISON_LESS || compare == D3D11_COMPARISON_LESS_EQUAL) return false;
  if (compare == D3D11_COMPARISON_GREATER || compare == D3D11_COMPARISON_GREATER_EQUAL) return true;
  return std::nullopt;
}

class DepthSource {
  depth_policy::DepthPicker picker_;
  depth_policy::DepthTurns turns_;
  depth_policy::SegmentCapture segments_{depth_policy::kMinSceneDraws};
  uint64_t expected_ = 0, selected_ = 0;
  ComPtr<ID3D11Texture2D> source_;
  Surface surface_;
  depth_policy::DepthDirection direction_;
  bool invalid_ = false, copied_ = false;

  // Copy exactly mip zero of a single-sample 2D DSV. As in CopyDepth,
  // make an unbound typeless copy and read only its depth plane.
  bool CopyDepth(ID3D11DeviceContext* context) noexcept {
    const auto format = depth_policy::DepthCopyFormat(surface_.format);
    if (!direction_.known || !source_ || invalid_ || format == DXGI_FORMAT_UNKNOWN
        || internal::SurfaceId(source_.Get()) != selected_) return false;
    ComPtr<ID3D11Predicate> predicate;
    BOOL expected = FALSE;
    context->GetPredication(&predicate, &expected);
    if (predicate) return false;
    if (!image.plane || image.width != surface_.width || image.height != surface_.height || image.format != format) {
      image = {};
      D3D11_TEXTURE2D_DESC desc{.Width = surface_.width, .Height = surface_.height, .MipLevels = 1, .ArraySize = 1,
                                .Format = format, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
      D3D11_SHADER_RESOURCE_VIEW_DESC view{.Format = depth_policy::DepthReadFormat(surface_.format),
                                            .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
      view.Texture2D.MipLevels = 1;
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &image.copy))
          || FAILED(device->CreateShaderResourceView(image.copy.Get(), &view, &image.plane))) return false;
      image.width = desc.Width;
      image.height = desc.Height;
      image.format = format;
    }
    context->CopySubresourceRegion(image.copy.Get(), 0, 0, 0, 0, source_.Get(), 0, nullptr);
    image.reversed = direction_.reversed;
    image.camera = vertex ? vertex->buffers.Pick(vertex->draws) : bridge::SceneProjection{};
#if defined(NR_NEXUS_DEV_CONTROL)
    // A clear ends the draw tally before Present can report it.
    image.camera_evidence = vertex ? vertex->draws.evidence : bridge::camera_vs::Tally::Evidence{};
    image.camera_evidence.armed = !!vertex;
    image.camera_evidence.selected = static_cast<bool>(image.camera);
#endif
    image.decoded = false;
    return true;
  }

 public:
  struct VertexCamera {
    bridge::camera_vs::Observer buffers;
    bridge::camera_vs::Tally draws;
    bool initial = true;

    // A VS can stay bound across Present and across a period without
    // demand. Snapshot bindings once, then follow descriptor updates.
    void ReadBindings(ID3D11DeviceContext* context) noexcept {
      namespace api = reshade::api;
      constexpr UINT slots = bridge::camera_vs::kSlots;
      ID3D11Buffer* bound[slots]{};
      UINT first[slots]{}, count[slots]{};
      ComPtr<ID3D11DeviceContext1> ranged;
      if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
        ranged->VSGetConstantBuffers1(0, slots, bound, first, count);
      } else {
        context->VSGetConstantBuffers(0, slots, bound);
      }
      api::buffer_range ranges[slots]{};
      for (UINT i = 0; i < slots; ++i) {
        ComPtr<ID3D11Buffer> buffer;
        buffer.Attach(bound[i]);
        if (!buffer) continue;
        const api::resource cb{reinterpret_cast<uintptr_t>(buffer.Get())};
        if (!buffers.Known(cb)) {
          D3D11_BUFFER_DESC desc{};
          buffer->GetDesc(&desc);
          buffers.Init(cb, {desc.ByteWidth, api::memory_heap::gpu_only, api::resource_usage::constant_buffer}, nullptr);
        }
        ranges[i] = {cb, uint64_t{first[i]} * 16, ranged ? uint64_t{count[i]} * 16 : UINT64_MAX};
      }
      buffers.Bind({.binding = 0, .count = slots, .type = api::descriptor_type::constant_buffer, .descriptors = ranges});
      initial = false;
    }
  };
  std::unique_ptr<VertexCamera> vertex;
  DepthImage image;
  ID3D11DeviceContext* owner = nullptr;
  bool enabled = false, following = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  struct Observation {
    uint32_t targets = 0, draws = 0;
    bool bound = false, picked = false, visible = false, invalid = false, copied = false, pre_clear = false;
    bridge::camera_vs::Tally::Evidence camera;
  } observation;
#endif

  void Begin(bool requested, bool need_camera = false) noexcept {
    if (!requested) {
      if (enabled) *this = {};
      return;
    }
    if (!need_camera) vertex.reset();
    else if (!vertex) vertex.reset(new (std::nothrow) VertexCamera{});
    else vertex->draws = {};
    enabled = true;
    following = false;
    owner = nullptr;
    selected_ = 0;
    source_.Reset();
    direction_ = {};
    copied_ = invalid_ = false;
  }

  // Geometry records can be coalesced. Sample the actual VS binding at
  // the draw, before another upload or descriptor change can replace it.
  void CameraDraw(ID3D11DeviceContext* context, const Surface& depth) noexcept {
    if (!vertex || depth.id != selected_ || !source_) return;
    if (vertex->initial) vertex->ReadBindings(context);
    vertex->buffers.Draw(vertex->draws, depth.width, depth.height);
  }

  bool NeedsResource() const noexcept { return enabled && !selected_; }

  // At most one game resource is held, only until this frame closes.
  // A prediction only controls which surface to copy. It never attests it.
  void Bind(const Surface& depth, ComPtr<ID3D11Texture2D> texture, const Frame& frame) noexcept {
    if (!enabled || selected_ || !depth.id || (expected_ && expected_ != depth.id) || !texture || depth.mip
        || !depth.depth_stencil || !depth_policy::DepthFormat(depth.format)
        || !depth_policy::SceneSized(depth.width, depth.height, frame.width, frame.height)) return;
    if (surface_.id != depth.id) segments_.Reset();
    selected_ = depth.id;
    surface_ = depth;
    source_ = std::move(texture);
  }

  void Draw(const Surface& depth, uint32_t draws, depth_policy::DepthDirection direction, bool full) noexcept {
    if (depth.id != selected_ || !source_) return;
    if (!full || !direction.known || (direction_.known && direction_.reversed != direction.reversed)) invalid_ = true;
    direction_ = direction;
    // A reused depth target may belong to a second view after its clear.
    // Only a newly selected segment could now attest the displayed value.
    copied_ = false;
    segments_.Draw(draws);
  }

  void Overwrite(ID3D11DeviceContext* context, uint64_t target, const float* clear) noexcept {
    if (target != selected_ || !source_) return;
    depth_policy::DepthDirection next;
    if (clear) next.Cleared(*clear);
    if (!next.known || (direction_.known && next.reversed != direction_.reversed)) invalid_ = true;
    if (segments_.EndSegment()) copied_ = CopyDepth(context);
    if (vertex) vertex->draws = {};
  }

  uint64_t Finish(ID3D11DeviceContext* context, const depth_policy::DepthUse* uses, size_t count,
                  uint64_t displayed_depth, bool incomplete, uint64_t isolated_depth = 0) noexcept {
    // CloseStats uses the graph as a preference for the depth picker. An
    // opaque post-process can hide the color path after a valid DSV copy.
    const bool predicted = turns_.Turns() && selected_ && picker_.Main();
    const auto turn = turns_.Update(uses, count, displayed_depth);
    const bool on_turn = predicted && turn;
    const auto main = on_turn ? picker_.Main() : picker_.Update(uses, count, displayed_depth);
    const auto direct = displayed_depth ? displayed_depth : isolated_depth;
    const auto picked = direct ? direct : (on_turn ? selected_ : main);
    const auto depth = direct || incomplete ? picked : 0;
    // The picker retains the last target through gaps. Only a live
    // alternative should keep the discovery window out of cooldown.
    following = depth && selected_ != depth && std::any_of(uses, uses + count, [depth](const auto& use) {
      return use.key == depth;
    });
    expected_ = turn ? turn : (direct ? direct : main);
    // The draw threshold ranks likely scene targets. A live, directly
    // identified depth can also come from one instanced geometry draw.
    bool capture = segments_.EndSegment(true);
    if (!capture && direct && selected_ == direct) {
      capture = std::any_of(uses, uses + count, [direct](const auto& use) {
        return use.key == direct && use.draws < depth_policy::kMinSceneDraws;
      });
    }
    if (capture) copied_ = selected_ && selected_ == depth && CopyDepth(context);
    segments_.EndFrame();
    source_.Reset();
    owner = context;
#if defined(NR_NEXUS_DEV_CONTROL)
    observation = {.targets = static_cast<uint32_t>(count), .bound = !!selected_, .picked = selected_ && selected_ == picked,
                   .visible = !!displayed_depth, .invalid = invalid_, .copied = copied_, .pre_clear = copied_ && !capture};
    if (copied_) observation.camera = image.camera_evidence;
    for (size_t i = 0; i < count; ++i) {
      if (uses[i].key == selected_) observation.draws = uses[i].draws;
    }
#endif
    return copied_ && !invalid_ && selected_ == depth ? selected_ : 0;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::discovery
