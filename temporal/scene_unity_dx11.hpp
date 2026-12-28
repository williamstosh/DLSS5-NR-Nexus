/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live_d3d11.cpp (LastColourTarget, CloseStats)
// and live_bridge.cpp (Chain::SceneEvent), Copyright (c) 2026 Michael Robles.
// See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <array>
#include <cmath>
#include <memory>

#include "scene_depth_dx11.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"

namespace renodx::addons::dlss5::scene_feed::dx11 {

class MotionAudit;

struct UnityRequest {
  uintptr_t owner = 0;
  bool motion = false, layer = false;
};

namespace discovery {

struct SceneCopy {
  Surface source;
  ComPtr<ID3D11Texture2D> image;
  ComPtr<ID3D11ShaderResourceView> view;

  bool Save(ID3D11DeviceContext* context, const Surface& surface, ID3D11Texture2D* texture) noexcept {
    if (!texture || surface.mip || surface.subresource || surface.samples != 1) return false;
    if (!view || source.width != surface.width || source.height != surface.height
        || source.storage != surface.storage || source.format != surface.format) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      D3D11_TEXTURE2D_DESC desc{.Width = surface.width, .Height = surface.height, .MipLevels = 1, .ArraySize = 1,
                               .Format = surface.storage, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
      D3D11_SHADER_RESOURCE_VIEW_DESC srv{.Format = surface.format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
      srv.Texture2D.MipLevels = 1;
      view.Reset();
      if (FAILED(device->CreateTexture2D(&desc, nullptr, image.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateShaderResourceView(image.Get(), &srv, &view))) return false;
    }
    CopyWhole(context, image.Get(), texture, 0);
    source = surface;
    return true;
  }
};

// CameraEvent.AfterEverything is a marker on Unity's render thread, not
// a texture argument. Borrow only RTVs that the observed draws wrote and
// keep private copies past the marker. Never retain the chain at Present.
struct UnitySceneSource {
  struct Written {
    Surface surface;
    ComPtr<ID3D11Texture2D> texture;
  };

  UnityRequest request;
  Written last;
  std::array<Written, ::scene_feed::graph::kFrontier> vectors{};
  uint32_t count = 0;
  ::scene_feed::live_policy::DepthPicker picker;
  SceneCopy color, velocity;
  std::shared_ptr<MotionAudit> audit;
  size_t at = 0;
  uintptr_t output = 0;
  bool seen = false, saved = false, paired = false, visible = false, turned = false;

  void ReleaseTargets() noexcept {
    last = {};
    while (count) vectors[--count] = {};
  }

  void Begin(UnityRequest next) noexcept {
    ReleaseTargets();
    request = next;
    output = 0;
    seen = saved = paired = visible = turned = false;
    if (!next.motion) {
      velocity = {};
      picker = {};
      audit.reset();
    }
  }

  void Target(const Surface& surface, const ComPtr<ID3D11Texture2D>& texture) noexcept {
    if (seen || !texture) return;
    if (surface.slot == 0) last = {surface, texture};
    if (!request.motion || !surface.id || surface.subresource || surface.samples != 1
        || !::scene_feed::live_policy::VelocityRank(surface.format)) return;
    for (uint32_t i = 0; i < count; ++i) {
      if (vectors[i].surface.id == surface.id) {
        vectors[i].surface = surface;
        return;
      }
    }
    if (count < vectors.size()) vectors[count++] = {surface, texture};
  }

  template <class Writes>
  void Capture(ID3D11DeviceContext* context, const Frame& frame, Writes& writes, size_t position) noexcept {
    namespace policy = ::scene_feed::live_policy;
    const auto& target = last.surface;
    if (seen || !last.texture || !target.id || target.kind != Kind::COLOR || target.samples != 1 || target.subresource
        || target.width > frame.width || target.height > frame.height
        || std::abs(double(target.width) * frame.height / frame.width - target.height) > 1.5) return;
    seen = true;
    at = position;
    output = target.id;
    std::array<policy::DepthUse, ::scene_feed::graph::kFrontier> uses;
    uint32_t used = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const auto& surface = vectors[i].surface;
      const auto* use = writes.Find(surface.id);
      if (!use || !use->draws || !use->rank || use->depth || use->id != surface.id || surface.id == output) continue;
      uses[used++] = {surface.id, (use->rank << 24) | (std::min)(use->draws, 0x00ffffffu)};
    }
    const auto velocity_key = picker.Update(uses.data(), used);
    if (!request.layer && !velocity_key) return;
    saved = color.Save(context, target, last.texture.Get());
    if (!saved || !velocity_key) return;
    for (uint32_t i = 0; i < count; ++i) {
      const auto& candidate = vectors[i];
      if (candidate.surface.id != velocity_key) continue;
      for (uint32_t j = 0; j < used; ++j) {
        if (uses[j].key == velocity_key) paired = velocity.Save(context, candidate.surface, candidate.texture.Get());
      }
      break;
    }
  }

  // A copy can keep the captured image alive after its producer has
  // been recycled. A later replacement of the whole output loses it.
  void Finish(const ::scene_feed::graph::Trace& trace, uintptr_t displayed) noexcept {
    ReleaseTargets();
    if (!seen || !displayed) return;
    namespace graph = ::scene_feed::graph;
    graph::Outputs follows;
    follows.textures[follows.count++] = output;
    for (size_t i = at; i < trace.Size() && follows.count; ++i) {
      const auto& step = trace.At(i);
      bool stretch = false;
      if (step.kind == graph::Kind::Pixel && !step.preserves && step.writes == 1 && step.write[0] == displayed) {
        for (uint32_t r = 0; r < step.reads; ++r) stretch |= follows.Has(step.read[r]);
      }
      follows.Follow(step, stretch);
    }
    visible = follows.Has(displayed);
    turned = output != displayed;
  }
};

}  // namespace discovery
}  // namespace renodx::addons::dlss5::scene_feed::dx11
