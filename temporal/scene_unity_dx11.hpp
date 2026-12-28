/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live_d3d11.cpp (LastColourTarget, CloseStats)
// and live_bridge.cpp (Chain::SceneEvent), Copyright (c) 2026 Michael Robles.
// See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <array>
#include <cmath>
#include <memory>

#include "scene_depth_dx11.hpp"
#include "../sr/scene_unity_ui_dx11.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"

namespace renodx::addons::dlss5::scene_feed::dx11 {

class MotionAudit;

struct UnityRequest {
  uintptr_t owner = 0;
  bool motion = false, layer = false;
  uint32_t draw_width = 0, draw_height = 0;
  bool urp = false, scene_sr = false;

  bool Scale() const noexcept { return draw_width && draw_height; }
};

namespace discovery {

// MFG Unlocker live_d3d11.cpp, UrpBlit and PlainPixelTarget.
// URP may draw the upsample into a native camera target, add native UI, then
// blit that target to the swap chain. Learn this one extra hop from actual
// presents. Never retain a game object, or trust a recycled COM address.
struct UrpBlit {
  struct Draw {
    uintptr_t target = 0, shader = 0;
    UINT slot = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool operator==(const Draw&) const = default;
  };
  Draw candidate{}, learned{};
  uintptr_t screen = 0, linked = 0;
  unsigned repeats = 0;
  bool ambiguous = false, attempted = false, presented = false;

  void Begin(Draw draw) noexcept {
    if (candidate.target || !draw.target || !draw.shader) ambiguous = true;
    candidate = draw;
  }
  bool Trusted() const noexcept {
    return !ambiguous && screen && repeats >= 2 && candidate.target && candidate == learned;
  }
  void Write(uintptr_t dst, uintptr_t source = 0) noexcept {
    if (!candidate.target || !dst) return;
    if (dst == candidate.target) ambiguous = true;
    if (dst == screen) linked = source == candidate.target ? dst : 0;
  }
  bool Finish(uintptr_t back) noexcept {
    const bool visible = !ambiguous && back && linked == back && candidate.target && back != candidate.target;
    repeats = !visible ? 0 : candidate == learned ? (std::min)(2u, repeats + 1) : 1;
    learned = visible ? candidate : Draw{};
    screen = back;
    presented = true;
    return !attempted || visible;
  }
  void Next() noexcept {
    if (!presented) { *this = {}; return; }
    candidate = {};
    linked = 0;
    ambiguous = attempted = presented = false;
  }
};

inline bool PlainScaleTarget(ID3D11DeviceContext* context, uint32_t width, uint32_t height, bool urp) noexcept {
  D3D11_VIEWPORT view{};
  UINT count = 1;
  context->RSGetViewports(&count, &view);
  if (count != 1 || view.TopLeftX != 0 || view.TopLeftY != 0 || view.Width != float(width) || view.Height != float(height))
    return false;
  ComPtr<ID3D11RasterizerState> raster;
  context->RSGetState(&raster);
  if (raster) {
    D3D11_RASTERIZER_DESC desc{};
    raster->GetDesc(&desc);
    if (desc.FillMode != D3D11_FILL_SOLID) return false;
    if (desc.ScissorEnable) {
      D3D11_RECT rect{};
      UINT n = 1;
      context->RSGetScissorRects(&n, &rect);
      if (n != 1 || (urp
          ? rect.left > 0 || rect.top > 0 || rect.right < LONG(width) || rect.bottom < LONG(height)
          : rect.left || rect.top || rect.right != LONG(width) || rect.bottom != LONG(height)))
        return false;
    }
  }
  ComPtr<ID3D11BlendState> blend;
  UINT mask = 0;
  context->OMGetBlendState(&blend, nullptr, &mask);
  if (!(mask & 1u)) return false;
  if (blend) {
    D3D11_BLEND_DESC desc{};
    blend->GetDesc(&desc);
    const auto& rt = desc.RenderTarget[0];
    if (desc.AlphaToCoverageEnable) return false;
    if (!urp) {
      if (rt.BlendEnable || rt.RenderTargetWriteMask != D3D11_COLOR_WRITE_ENABLE_ALL) return false;
    } else {
      // URP can express an opaque blit as Blend One Zero or ColorMask RGB.
      // The original draw still runs and retains its own alpha write mask.
      if ((rt.RenderTargetWriteMask & 7u) != 7u) return false;
      if (rt.BlendEnable) {
        if (rt.SrcBlend != D3D11_BLEND_ONE || rt.DestBlend != D3D11_BLEND_ZERO || rt.BlendOp != D3D11_BLEND_OP_ADD)
          return false;
        if ((rt.RenderTargetWriteMask & D3D11_COLOR_WRITE_ENABLE_ALPHA) && (rt.SrcBlendAlpha != D3D11_BLEND_ONE
          || rt.DestBlendAlpha != D3D11_BLEND_ZERO || rt.BlendOpAlpha != D3D11_BLEND_OP_ADD)) return false;
      }
      ComPtr<ID3D11BlendState1> extended;
      if (SUCCEEDED(blend.As(&extended))) {
        D3D11_BLEND_DESC1 full{};
        extended->GetDesc1(&full);
        if (full.RenderTarget[0].LogicOpEnable) return false;
      }
    }
  }
  ComPtr<ID3D11DepthStencilView> depth;
  context->OMGetRenderTargets(0, nullptr, &depth);
  if (depth) {
    ComPtr<ID3D11DepthStencilState> state;
    context->OMGetDepthStencilState(&state, nullptr);
    if (!state) return false;
    D3D11_DEPTH_STENCIL_DESC desc{};
    state->GetDesc(&desc);
    if (desc.StencilEnable || (desc.DepthEnable && (desc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO
      || desc.DepthFunc != D3D11_COMPARISON_ALWAYS))) return false;
  }
  // The game draw is replayed with its original UAV and stream output
  // bindings. TemporalPicture::Prepare checks predication before dispatch.
  return true;
}

struct SceneCopy {
  Surface source;
  ComPtr<ID3D11Texture2D> image;
  ComPtr<ID3D11ShaderResourceView> view;
  ComPtr<ID3D11RenderTargetView> target;

  bool Save(ID3D11DeviceContext* context, const Surface& surface, ID3D11Texture2D* texture, bool render = false) noexcept {
    if (!texture || surface.samples != 1) return false;
    if (!view || (render && !target) || source.width != surface.width || source.height != surface.height
        || source.storage != surface.storage || source.format != surface.format) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      D3D11_TEXTURE2D_DESC desc{.Width = surface.width, .Height = surface.height, .MipLevels = 1, .ArraySize = 1,
                               .Format = surface.storage, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
      D3D11_SHADER_RESOURCE_VIEW_DESC srv{.Format = surface.format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
      srv.Texture2D.MipLevels = 1;
      view.Reset();
      target.Reset();
      if (render) {
        desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
      }
      if (FAILED(device->CreateTexture2D(&desc, nullptr, image.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateShaderResourceView(image.Get(), &srv, &view))) return false;
      if (render) {
        const D3D11_RENDER_TARGET_VIEW_DESC rtv{.Format = surface.format, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
        if (FAILED(device->CreateRenderTargetView(image.Get(), &rtv, &target))) return false;
      }
    }
    CopyWhole(context, image.Get(), texture, surface.subresource);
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
  UrpBlit path;
  uint64_t scale_depth = 0;
  uint32_t scale_pass = 0, camera_event = 0;
  Written last;
  std::array<Written, ::scene_feed::graph::kFrontier> vectors{};
  uint32_t count = 0;
  ::scene_feed::live_policy::DepthPicker picker;
  SceneCopy color, velocity, after_scale;
  sr::scene_dx11::UnityOverlay overlay;
  bool scaled_layer = false;
  uintptr_t redirected = 0;
  size_t redirected_at = 0;
  std::shared_ptr<MotionAudit> audit;
  size_t at = 0;
  uintptr_t output = 0;
  bool seen = false, saved = false, paired = false, visible = false, turned = false;

  void ReleaseTargets() noexcept {
    last = {};
    while (count) vectors[--count] = {};
  }

  void Begin(UnityRequest next, uintptr_t screen = 0) noexcept {
    if (!next.Scale() || next.draw_width != request.draw_width || next.draw_height != request.draw_height
        || next.urp != request.urp || screen != path.screen) path = {};
    else path.Next();
    path.screen = screen;
    scale_depth = 0;
    scale_pass = camera_event = 0;
    ReleaseTargets();
    if (next.scene_sr) overlay.Close();
    else overlay = {};
    request = next;
    output = redirected = 0;
    seen = saved = paired = visible = turned = scaled_layer = false;
    if (!request.scene_sr || !request.layer) after_scale = {};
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
    if (!request.layer && !request.scene_sr && !velocity_key) return;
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

  // MFG Unlocker Chain::SceneEvent. The camera has already drawn its
  // picture. This is a write-back opportunity, never a synthetic draw.
  bool CameraPass(Pass& pass, Resources& resources) noexcept {
    if (!saved || !request.scene_sr || !resources.outputs[0]) return false;
    const auto& picture = color.source;
    camera_event = pass.index;
    pass.inputs[0] = pass.outputs[0] = picture;
    pass.colors = pass.input_count = pass.output_count = 1;
    resources.camera_view = color.view;
    resources.inputs[0] = color.image;
    pass.graph = {.color = 0, .output = 0, .width = picture.width, .height = picture.height, .camera_event = true};
    if (picture.width != pass.frame.width || picture.height != pass.frame.height) {
      pass.graph.stretch = Stretch::RESAMPLE;
    }
    return true;
  }

  // OpenRedirect / RedirectReads: borrow the game's own final blit so
  // Unity still applies its UV orientation, transfer and alpha. Never
  // replace a later write into a recycled camera target with an old copy.
  void Redirect(ID3D11DeviceContext* context, Pass& pass, Resources& resources,
                const ::scene_feed::graph::Trace& trace) noexcept {
    if (!camera_event || !pass.draw.count || pass.output_count != 1) return;
    const auto& target = pass.outputs[0];
    if (target.width != pass.frame.width || target.height != pass.frame.height || target.subresource || target.samples != 1
        || (color.source.width == pass.frame.width && color.source.height == pass.frame.height)) return;
    for (uint32_t i = 0; i < pass.input_count; ++i) {
      const auto& read = pass.inputs[i];
      if (read.id != output || read.subresource || read.mip) continue;
      for (size_t j = at; j < trace.Size(); ++j) {
        const auto& step = trace.At(j);
        if (overlay.touched && step.kind == ::scene_feed::graph::Kind::Geometry) continue;
        for (uint32_t k = 0; k < step.writes; ++k) if (step.write[k] == output) return;
      }
      if (!PlainScaleTarget(context, pass.frame.width, pass.frame.height, true)) return;
      if (overlay.clean && read.format == color.source.format) resources.camera_view = overlay.clean;
      if (overlay.touched) {
        resources.camera_overlay = overlay.Read(context, read.format);
        if (!resources.camera_overlay) return;
        // Apply Unity's exact transfer to a separate HUD-less target.
        // Preserve alpha when the stretch uses ColorMask RGB.
        ComPtr<ID3D11RenderTargetView> game;
        ComPtr<ID3D11DepthStencilView> depth;
        if (request.layer && overlay.SingleTarget(context, game, depth)
            && after_scale.Save(context, target, resources.outputs[0].Get(), true)) {
          resources.camera_layer = after_scale.target;
        }
      }
      pass.graph.camera_redirect = true;
      pass.graph.stretch_input = i;
      pass.graph.stretch = Stretch::RESAMPLE;
      return;
    }
  }

  // ScaleBinding in MFG Unlocker live_d3d11.cpp. Reuse the reflected
  // SRVs and current-frame writes already collected for the scene graph.
  template <class Writes>
  void ScaleDraw(ID3D11DeviceContext* context, Pass& pass, const Resources& resources, Writes& writes,
                 size_t position, DepthSource& depth, bool temporal) noexcept {
    const auto vertices = pass.draw.count;
    if (!path.screen || (vertices != 3 && vertices != 4 && vertices != 6) || pass.output_count != 1) return;
    const auto& target = pass.outputs[0];
    if (!target.id || target.slot || target.subresource || target.samples != 1
        || target.width != pass.frame.width || target.height != pass.frame.height) return;
    const bool trace = request.urp && path.candidate.target;
    const auto region = depth.ScaleRegion();
    const bool scaled = !seen && !temporal && pass.graph.stretch_input == UINT32_MAX
        && !region.x && !region.y && region.width == request.draw_width && region.height == request.draw_height
        && region.width < target.width && region.height < target.height
        && std::abs(double(region.width) * target.height / target.width - region.height) <= 1.5;
    if (!scaled && !trace) return;
    uint32_t picture = UINT32_MAX, native_reads = 0;
    uintptr_t native_source = 0;
    bool ambiguous = false;
    for (uint32_t i = 0; i < pass.input_count; ++i) {
      const auto& input = pass.inputs[i];
      if (input.kind != Kind::COLOR || input.mip || !input.id || !resources.inputs[i]) continue;
      if (trace && input.width == target.width && input.height == target.height) {
        ++native_reads;
        native_source = input.id;
      }
      if (!scaled || input.width != region.width || input.height != region.height) continue;
      const auto* use = writes.Find(input.id);
      if (!use || use->id != input.id || !use->order) continue;
      D3D11_TEXTURE2D_DESC desc{};
      resources.inputs[i]->GetDesc(&desc);
      if (!(desc.BindFlags & D3D11_BIND_RENDER_TARGET)) continue;
      if (picture != UINT32_MAX) ambiguous = true;
      picture = i;
    }
    if ((!trace && picture == UINT32_MAX) || !PlainScaleTarget(context, target.width, target.height, request.urp)) return;
    if (trace) path.Write(target.id, native_reads == 1 && picture == UINT32_MAX ? native_source : 0);
    if (ambiguous || picture == UINT32_MAX) return;
    const auto& input = pass.inputs[picture];
    if (target.id != path.screen) {
      if (!request.urp) return;
      path.Begin({target.id, pass.shader.generation, input.slot, input.format});
      if (!path.Trusted()) return;
      path.attempted = true;
    }
    scale_depth = depth.AtTemporalPass(context, 0);
    if (!scale_depth) return;
    // The shader's actual input, not its destination, holds this camera.
    // Only a velocity audit needs the private pair beyond this callback.
    last = {input, resources.inputs[picture]};
    Capture(context, pass.frame, writes, position);
    if (!seen) return;
    depth.EndCamera(context);
    ReleaseTargets();
    output = target.id;
    scale_pass = pass.index;
    auto& role = pass.graph;
    role = {};
    role.color = role.stretch_input = picture;
    role.stretch = Stretch::RESAMPLE;
    role.output = 0;
    role.width = input.width;
    role.height = input.height;
    role.scale_draw = true;
  }


  // A copy can keep the captured image alive after its producer has
  // been recycled. A later replacement of the whole output loses it.
  void Finish(const ::scene_feed::graph::Trace& trace, uintptr_t displayed) noexcept {
    ReleaseTargets();
    overlay.Close();
    const bool linked = !request.Scale() || path.Finish(displayed);
    if (!seen || !displayed || !linked) return;
    namespace graph = ::scene_feed::graph;
    graph::Outputs follows;
    // A game's stretch can target an intermediate followed by a copy.
    // Follow the actual replacement, independent of the previous buffer.
    follows.textures[follows.count++] = redirected ? redirected : output;
    for (size_t i = redirected ? redirected_at : at; i < trace.Size() && follows.count; ++i) {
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
