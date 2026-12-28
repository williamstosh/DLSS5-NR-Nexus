/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Projection and material hooks adapt MFG Unlocker live_d3d11.cpp and
// live_policy.h. Copyright (c) 2026 Michael Robles, MIT.
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <d3d10_1.h>
#include <wrl/client.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <utility>

#include "../temporal/scene_engine_runtime.hpp"
#include "../temporal/scene_render_policy.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/census_policy.h"
#include "depth_source_dx10.hpp"
#include "gl_api.hpp"
#include "protocol.hpp"
#include "scene_legacy_draw.hpp"
#include "scene_legacy_controls_gl.hpp"

namespace renodx::addons::dlss5::bridge::legacy {
namespace raster {
namespace live = ::scene_feed::live_policy;
namespace mip = ::scene_feed::mip_bias;
namespace render = scene_feed::render;
using Microsoft::WRL::ComPtr;

// A successful Carrier presentation can adjust sampling of the next real
// game frame. The engine's initial size request is independent of this.
inline render::Request Request(ScreenRequest output, uint32_t width, uint32_t height,
                               scene_feed::engine::Family family, const scene_feed::engine::ScreenState& applied,
                               bool own_target, bool game_jitter, bool game_taa, bool game_upscaler) noexcept {
  using Family = scene_feed::engine::Family;
  if (applied.family != Family::eNone) family = applied.family;
  const bool unreal = family == Family::eUnreal || family == Family::eUnreal4 || family == Family::eUnreal5;
  return {.delivered = output.Delivered(), .game_jitter = game_jitter || applied.jitter,
          .game_taa = game_taa, .game_upscaler = game_upscaler, .unreal = unreal || applied.bias,
          .allow_jitter = own_target && family != Family::eDunia && family != Family::eCreation && family != Family::eRespawn,
          .render_width = width, .render_height = height, .output_width = output.width, .output_height = output.height};
}

// A single offset can describe the sampled raster only if every affected
// draw used it. Mixed coverage does not discard the game's own measurements.
inline void PublishPhase(Frame& frame, std::array<float, 2> phase, bool moved, bool mixed) noexcept {
  frame.jitter_mixed |= mixed;
  if (moved && !frame.jitter_mixed && !frame.jitter_known) {
    frame.jitter = phase;
    frame.jitter_known = frame.raster_shifted = true;
  }
}

// Several views can share the same depth allocation. Use the actual
// region observed by the scene graph, including the original game origin.
inline bool Target(const Image& image, const Draw& draw) noexcept {
  if (!draw.depth || !image || draw.viewport.x != image.x || draw.viewport.y != image.y
      || draw.viewport.width != image.width || draw.viewport.height != image.height) return false;
  return image.key ? draw.depth.id == image.key
      : draw.depth.resource.handle == image.handle && draw.depth.subresource == image.subresource;
}

// D3D9 and D3D10 viewports have integer origins. In the actual projection,
// add the NDC displacement times clip.w before the perspective divide.
// The upstream reader supplies the layout, including transposed matrices.
inline void Move(float* matrix, bool columns, float u, float v) noexcept {
  for (UINT i = 0; i < 4; ++i) {
    const auto x = columns ? i * 4 : i;
    const auto step = columns ? 1u : 4u;
    const auto w = matrix[x + step * 3];
    matrix[x] += 2.f * u * w;
    matrix[x + step] -= 2.f * v * w;
  }
}

inline bool Offset(std::span<float> data, const camera_vs::Observer::Layout& layout,
                   uint32_t width, uint32_t height, const render::Plan& plan) noexcept {
  const auto camera = live::SceneCameraAt(data.data(), static_cast<uint32_t>(data.size()),
                                          layout.offset, layout.columns, width, height, layout.form);
  if (!camera.found) return false;
  // Respect game offsets immediately, including the first sample before
  // CameraOffsets has gathered a complete sequence. A packed float product
  // can differ from a centred projection by rounding of the row dot product.
  const float error = std::numeric_limits<float>::epsilon() * (std::max)(width, height)
      * (std::max)(1.f, static_cast<float>((std::max)(camera.focalX, camera.focalY)));
  if (std::abs(camera.jitterX) > error || std::abs(camera.jitterY) > error) return false;
  const auto at = layout.offset + (layout.form == live::CameraForm::eViewProjection ? 16u : 0u);
  Move(data.data() + at, layout.columns, plan.x / width, plan.y / height);
  return true;
}

struct Camera10 {
  ComPtr<ID3D10Buffer> adjusted;
  uint64_t id = 0, revision = 0;
  UINT size = 0;
  bool prepared = false;
  using Upload = std::array<float, ::scene_feed::ConstantCopies::kMostFloats>;
  std::unique_ptr<Upload> upload;

  void Begin() noexcept { revision = 0; }

  // Only complete CPU uploads can be substituted. A D3D10 constant buffer
  // cannot be partially updated. Never read it back or modify it in place.
  bool Bind(const Draw& draw, const render::Plan& plan, ID3D10Device* device,
            ComPtr<ID3D10Buffer>& original, UINT& slot) noexcept {
    camera_vs::Observer::Layout layout;
    if (!upload) upload.reset(new (std::nothrow) Upload);
    if (!upload) return false;
    auto& data = *upload;
    UINT count = 0;
    bool matched = false, refresh = false;
    depth10::ReadCamera(draw.list, [&](const camera_vs::Observer& observer) {
      layout = observer.Learned();
      const auto write = observer.BoundRevision(layout.slot);
      if (!write) return;
      const auto resource = observer.BoundResource(layout.slot);
      if (!resource.handle) return;
      matched = true;
      if (id == resource.handle && revision == write) return;
      id = resource.handle;
      revision = write;
      prepared = false;
      const auto values = observer.Bound(layout.slot);
      if (values.empty() || values.size() > data.size()) return;
      count = static_cast<UINT>(values.size());
      std::memcpy(data.data(), values.data(), values.size_bytes());
      refresh = true;
    });
    if (!matched || (!refresh && !prepared)) return false;
    slot = layout.slot;
    device->VSGetConstantBuffers(slot, 1, original.GetAddressOf());
    if (!original || reinterpret_cast<uintptr_t>(original.Get()) != id) return false;
    if (refresh) {
      D3D10_BUFFER_DESC desc{};
      original->GetDesc(&desc);
      if (desc.ByteWidth != count * sizeof(float) || !Offset(std::span(data).first(count), layout,
              static_cast<UINT>(draw.viewport.width), static_cast<UINT>(draw.viewport.height), plan)) return false;
      if (!adjusted || desc.ByteWidth != size) {
        size = desc.ByteWidth;
        const D3D10_BUFFER_DESC target{size, D3D10_USAGE_DEFAULT, D3D10_BIND_CONSTANT_BUFFER, 0, 0};
        if (FAILED(device->CreateBuffer(&target, nullptr, adjusted.ReleaseAndGetAddressOf()))) return false;
      }
      device->UpdateSubresource(adjusted.Get(), 0, nullptr, data.data(), 0, 0);
      prepared = true;
    }
    device->VSSetConstantBuffers(slot, 1, adjusted.GetAddressOf());
    return true;
  }
};

struct Samplers10 {
  struct Pair {
    ComPtr<ID3D10SamplerState> game, adjusted;
    int32_t bias = 0;

    void Read(ID3D10Device* device, ID3D10SamplerState* source, int32_t centi) noexcept {
      if (game.Get() == source && centi == bias) return;
      game = source;
      adjusted.Reset();
      bias = centi;
      if (!source) return;
      D3D10_SAMPLER_DESC desc{};
      source->GetDesc(&desc);
      if (mip::Classify({uint32_t(desc.Filter), uint32_t(desc.AddressU), uint32_t(desc.AddressV),
                         uint32_t(desc.AddressW), 0, desc.MipLODBias, desc.MinLOD, desc.MaxLOD}) != mip::Verdict::eBias) return;
      desc.MipLODBias = mip::Biased(desc.MipLODBias, centi);
      if (FAILED(device->CreateSamplerState(&desc, &adjusted))) adjusted.Reset();
    }
  };
  std::array<Pair, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT> cache{};
  std::array<ID3D10SamplerState*, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT> originals{}, replacements{};
  UINT first = 0, count = 0;

  bool Bind(ID3D10Device* device, int32_t bias) noexcept {
    if (!bias) return false;
    device->PSGetSamplers(0, UINT(cache.size()), originals.data());
    first = UINT(cache.size());
    count = 0;
    for (UINT i = 0; i < cache.size(); ++i) {
      auto& pair = cache[i];
      pair.Read(device, originals[i], bias);
      if (originals[i]) originals[i]->Release();
      replacements[i] = pair.adjusted ? pair.adjusted.Get() : pair.game.Get();
      if (pair.adjusted) {
        first = (std::min)(first, i);
        count = i + 1 - first;
      }
    }
    if (count) device->PSSetSamplers(first, count, replacements.data() + first);
    return count != 0;
  }
  void Restore(ID3D10Device* device) const noexcept {
    device->PSSetSamplers(first, count, originals.data() + first);
  }
};

inline void Replay(const Draw& draw) noexcept {
  if (draw.indexed) draw.list->draw_indexed(draw.vertices, draw.instances, draw.first, draw.base_vertex, draw.first_instance);
  else draw.list->draw(draw.vertices, draw.instances, draw.first, draw.first_instance);
}

struct D3D9 {
  D3DMATRIX projection{};
  std::array<DWORD, 16> original{};
  uint32_t changed = 0;

  bool Shift(IDirect3DDevice9* device, const Draw& draw, const render::Plan& plan) noexcept {
    ComPtr<IDirect3DVertexShader9> shader;
    DWORD fvf = 0;
    if (FAILED(device->GetVertexShader(&shader)) || shader || FAILED(device->GetFVF(&fvf))
        || (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW || !fvf
        || FAILED(device->GetTransform(D3DTS_PROJECTION, &projection))) return false;
    // A programmable vertex shader does not read D3DTS_PROJECTION. For
    // fixed-function draws only move the centred perspective camera.
    if (!projection._34 || projection._44 || projection._31 || projection._32) return false;
    auto shifted = projection;
    shifted._31 += 2.f * plan.x * shifted._34 / draw.viewport.width;
    shifted._32 -= 2.f * plan.y * shifted._34 / draw.viewport.height;
    return SUCCEEDED(device->SetTransform(D3DTS_PROJECTION, &shifted));
  }

  bool Bind(IDirect3DDevice9* device, const Draw& draw, int32_t bias) noexcept {
    if (!bias) return false;
    for (const auto& read : draw.materials) {
      const auto i = read.slot;
      if (i >= original.size() || (changed & (1u << i))) continue;
      DWORD minify, mag, levels, u, v, w;
      if (FAILED(device->GetSamplerState(i, D3DSAMP_MINFILTER, &minify))
          || (minify != D3DTEXF_LINEAR && minify != D3DTEXF_ANISOTROPIC)
          || FAILED(device->GetSamplerState(i, D3DSAMP_MIPFILTER, &levels)) || levels == D3DTEXF_NONE
          || FAILED(device->GetSamplerState(i, D3DSAMP_MAGFILTER, &mag))
          || FAILED(device->GetSamplerState(i, D3DSAMP_ADDRESSU, &u))
          || FAILED(device->GetSamplerState(i, D3DSAMP_ADDRESSV, &v))
          || FAILED(device->GetSamplerState(i, D3DSAMP_ADDRESSW, &w))
          || FAILED(device->GetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, &original[i]))) continue;
      const auto filter = uint32_t(D3D10_FILTER_MIN_LINEAR_MAG_MIP_POINT)
          | (mag == D3DTEXF_LINEAR ? 4u : 0u) | (levels == D3DTEXF_LINEAR ? 1u : 0u);
      const auto before = std::bit_cast<float>(original[i]);
      if (mip::Classify({filter, u, v, w, 0, before, 0.f, D3D10_FLOAT32_MAX}) != mip::Verdict::eBias) continue;
      const auto after = std::bit_cast<DWORD>(mip::Biased(before, bias));
      if (SUCCEEDED(device->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, after))) changed |= 1u << i;
    }
    return changed != 0;
  }

  void Restore(IDirect3DDevice9* device, bool shifted) const noexcept {
    for (uint32_t left = changed; left; left &= left - 1) {
      const auto i = std::countr_zero(left);
      device->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, original[i]);
    }
    if (shifted) device->SetTransform(D3DTS_PROJECTION, &projection);
  }
};

// A GL multi-draw is reported as several ordinary draw events. Consuming
// even one of those events cancels the entire batch in ReShade. Keep the
// original call and scope the indexed viewport to the scene instead.
struct GlViewport {
  HGLRC context = nullptr;
  void(APIENTRY* get)(GLenum, GLuint, GLfloat*) = nullptr;
  void(APIENTRY* set)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat) = nullptr;
  using Rect = std::array<float, 4>;
  Rect game{}, moved{};
  bool active = false;

  bool Bind(const Draw& draw, const render::Plan& plan, std::array<float, 2>& phase) noexcept {
    const auto current = wglGetCurrentContext();
    if (!current) return false;
    if (context != current) {
      if (active) return false;
      context = current;
      get = gl::Proc<decltype(get)>("glGetFloati_v");
      set = gl::Proc<decltype(set)>("glViewportIndexedf");
    }
    if (!get || !set) return false;
    Rect view{};
    get(GL_VIEWPORT, 0, view.data());
    if (!active || view != moved) {
      active = false;
      if (view[0] != draw.viewport.x || view[2] != draw.viewport.width || view[3] != draw.viewport.height
          || (draw.depth && float(draw.depth.height) - view[1] - view[3] != draw.viewport.y)) return false;
      game = view;
      // The GL bridge vertically flips its source blit. Positive screen Y
      // moves down the transmitted texture and up the GL viewport index.
      set(0, game[0] + plan.x, game[1] - plan.y, game[2], game[3]);
      get(GL_VIEWPORT, 0, moved.data());
      active = moved != game;
    }
    if (!active) return false;
    phase = {(moved[0] - game[0]) / game[2], (game[1] - moved[1]) / game[3]};
    return true;
  }

  void Restore() noexcept {
    if (!active || context != wglGetCurrentContext()) return;
    const ScopedIgnore ignore;
    Rect view{};
    get(GL_VIEWPORT, 0, view.data());
    // A game which has since changed the viewport already restored its
    // own choice. Never put the older rectangle back over it.
    if (view == moved) set(0, game[0], game[1], game[2], game[3]);
    active = false;
  }
};

}  // namespace raster

class Controls {
  scene_feed::render::Planner planner_;
  scene_feed::render::Plan plan_;
  uint64_t generation_ = 0;
  Image target_;
  raster::Camera10 camera_;
  raster::Samplers10 samplers_;
  raster::GlViewport gl_;
  raster::GlMaterials materials_;
  std::array<float, 2> phase_{};
  bool moved_ = false, missed_ = false, mixed_ = false;

  void Applied(std::array<float, 2> phase) noexcept {
    if (moved_ && phase_ != phase) mixed_ = true;
    phase_ = phase;
    moved_ = true;
  }

 public:
  void Reset() noexcept {
    gl_.Restore();
    materials_.Restore(true);
    camera_ = {};
    samplers_ = {};
    target_ = {};
    plan_ = {};
    planner_ = {};
    generation_ = 0;
    moved_ = missed_ = mixed_ = false;
  }

  // The host does not offer compute or indirect work for replay. End
  // a preceding GL scope here so that work sees the game's own state.
  void Before(const Draw& draw) noexcept {
    if (draw.compute || !draw.direct || !draw.vertices || !draw.instances) {
      gl_.Restore();
      materials_.Restore(false);
    }
  }

  // Complete before the source publishes or defers the color slot. The
  // optical phase belongs to this raster, not the Carrier's return turn.
  void Finish(Frame& frame) noexcept {
    gl_.Restore();
    materials_.Restore(false);
    mixed_ |= moved_ && missed_;
    raster::PublishPhase(frame, phase_, moved_, mixed_);
    moved_ = missed_ = false;
    plan_ = {};
  }

  void Next(const Session* page, HWND window, const Frame& frame, bool game_taa,
            bool game_upscaler = false, scene_feed::engine::Family family = scene_feed::engine::Family::eNone) noexcept {
    const auto screen = page ? page->RequestedScreen() : ScreenRequest{};
    if (!screen.Delivered()) {
      Reset();
      return;
    }
    if (generation_ != page->route.generation) Reset();
    generation_ = page->route.generation;
    target_ = frame.depth;
    const auto enabled = scene_feed::engine::Applied(window);
    const auto request = raster::Request(screen, page->route.width, page->route.height, family, enabled,
        bool(target_), frame.jitter_declared || (frame.jitter_known && !frame.raster_shifted), game_taa, game_upscaler);
    plan_ = planner_.Next(request, std::exchange(mixed_, false));
    camera_.Begin();
  }

  bool Edit(const Draw& draw) noexcept {
    if (draw.compute || !draw.list || !draw.vertices || !draw.instances || (!plan_.jitter && !plan_.bias)) return false;
    const auto backend = draw.list->get_device()->get_api();
    const bool shift = plan_.jitter && raster::Target(target_, draw)
        && (!::scene_feed::census_policy::FullscreenDraw(draw.vertices, draw.instances) || draw.depth_write);
    const ScopedIgnore ignore;
    if (backend == api::device_api::opengl) {
      if (plan_.bias) materials_.Bind(draw, plan_.bias);
      std::array<float, 2> phase;
      if (shift && gl_.Bind(draw, plan_, phase)) Applied(phase);
      else {
        missed_ |= shift;
        gl_.Restore();
      }
      return false;
    }
    if (!draw.direct) {
      missed_ |= shift;
      return false;
    }
    const auto native = static_cast<uintptr_t>(draw.list->get_native());
    bool moved = false;
    if (backend == api::device_api::d3d10) {
      auto* device = reinterpret_cast<ID3D10Device*>(native);
      raster::ComPtr<ID3D10Buffer> original;
      UINT slot = 0;
      moved = shift && camera_.Bind(draw, plan_, device, original, slot);
      missed_ |= shift && !moved;
      const bool biased = samplers_.Bind(device, plan_.bias);
      if (!moved && !biased) return false;
      raster::Replay(draw);
      if (biased) samplers_.Restore(device);
      if (moved) device->VSSetConstantBuffers(slot, 1, original.GetAddressOf());
    } else if (backend == api::device_api::d3d9) {
      // Draw*UP reports first=base=0 and does not expose the client arrays
      // needed to replay it. Leave ambiguous draws entirely with the game.
      if (!draw.first && !draw.base_vertex) {
        missed_ |= shift;
        return false;
      }
      auto* device = reinterpret_cast<IDirect3DDevice9*>(native);
      raster::D3D9 state;
      moved = shift && state.Shift(device, draw, plan_);
      missed_ |= shift && !moved;
      const bool biased = state.Bind(device, draw, plan_.bias);
      if (!moved && !biased) return false;
      raster::Replay(draw);
      state.Restore(device, moved);
    } else {
      return false;
    }
    if (moved) Applied({plan_.x / draw.viewport.width, plan_.y / draw.viewport.height});
    return true;
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy
