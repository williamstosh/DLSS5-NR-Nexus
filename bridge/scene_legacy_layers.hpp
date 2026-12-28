/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <d3d10_1.h>
#include <wrl/client.h>

#include <cstdint>

#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h"
#include "gl_api.hpp"
#include "scene_legacy_draw.hpp"
#include "scene_legacy_snapshot.hpp"

namespace renodx::addons::dlss5::bridge::legacy {
namespace layer_capture {
namespace layers = ::scene_feed::layers;

// Match the live D3D11 probe. Stencil and alpha-only masks leave RGB intact.
struct Writes {
  layers::Draw kind = layers::Draw::Unknown;
  bool colourless = false;
};

inline Writes Classify(uint32_t mask, bool blend, bool alpha) noexcept {
  if (!(mask & 7u)) return {.colourless = true};
  if ((mask & 7u) != 7u) return {};
  if (!blend) return {layers::Draw::Opaque};
  return {alpha ? layers::Draw::Alpha : layers::Draw::Unknown};
}

inline Writes Bound(const Draw& draw) noexcept {
  return Classify(draw.color_mask, draw.blend, draw.op == api::blend_op::add
      && draw.dst == api::blend_factor::one_minus_source_alpha
      && (draw.src == api::blend_factor::one || draw.src == api::blend_factor::source_alpha));
}

// The first bound state may predate a newly requested layer observation.
inline Writes Read9(IDirect3DDevice9* device) noexcept {
  DWORD mask = 0, blend = 0, src = 0, dst = 0, op = 0;
  if (FAILED(device->GetRenderState(D3DRS_COLORWRITEENABLE, &mask))
      || FAILED(device->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend))) return {};
  if (blend && (FAILED(device->GetRenderState(D3DRS_SRCBLEND, &src))
                || FAILED(device->GetRenderState(D3DRS_DESTBLEND, &dst))
                || FAILED(device->GetRenderState(D3DRS_BLENDOP, &op)))) return {};
  return Classify(mask, blend != 0, op == D3DBLENDOP_ADD && dst == D3DBLEND_INVSRCALPHA
      && (src == D3DBLEND_SRCALPHA || src == D3DBLEND_ONE));
}

inline Writes Read10(ID3D10Device* device) noexcept {
  Microsoft::WRL::ComPtr<ID3D10BlendState> state;
  UINT samples = 0;
  device->OMGetBlendState(&state, nullptr, &samples);
  if (!samples) return {.colourless = true};
  if (!state) return {layers::Draw::Opaque};
  D3D10_BLEND_DESC desc{};
  state->GetDesc(&desc);
  if (desc.AlphaToCoverageEnable) return {};
  return Classify(desc.RenderTargetWriteMask[0], desc.BlendEnable[0] != FALSE,
                  desc.BlendOp == D3D10_BLEND_OP_ADD && desc.DestBlend == D3D10_BLEND_INV_SRC_ALPHA
                      && (desc.SrcBlend == D3D10_BLEND_SRC_ALPHA || desc.SrcBlend == D3D10_BLEND_ONE));
}

inline Writes ReadGl() noexcept {
  GLboolean mask[4]{};
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  const uint32_t rgb = mask[0] | (uint32_t{mask[1]} << 1) | (uint32_t{mask[2]} << 2);
  if (!glIsEnabled(GL_BLEND)) return Classify(rgb, false, false);
  GLint src = 0, dst = 0, op = 0;
  glGetIntegerv(0x80C9 /* GL_BLEND_SRC_RGB */, &src);
  glGetIntegerv(0x80C8 /* GL_BLEND_DST_RGB */, &dst);
  glGetIntegerv(0x8009 /* GL_BLEND_EQUATION_RGB */, &op);
  return Classify(rgb, true, op == 0x8006 /* GL_FUNC_ADD */ && dst == GL_ONE_MINUS_SRC_ALPHA
      && (src == GL_SRC_ALPHA || src == GL_ONE));
}

inline Writes Inspect(const Draw& draw, api::device_api type, uintptr_t native) noexcept {
  if (draw.mask_known && !(draw.color_mask & 7u)) return {.colourless = true};
  if (draw.mask_known && draw.blend_known && (!draw.blend || draw.factors_known)) return Bound(draw);
  switch (type) {
    case api::device_api::d3d9: return Read9(reinterpret_cast<IDirect3DDevice9*>(native));
    case api::device_api::d3d10: return Read10(reinterpret_cast<ID3D10Device*>(native));
    case api::device_api::opengl: return ReadGl();
    default: return {};
  }
}

inline api::viewport Viewport(api::device_api type, uintptr_t native) noexcept {
  if (type == api::device_api::d3d9) {
    D3DVIEWPORT9 v{};
    if (SUCCEEDED(reinterpret_cast<IDirect3DDevice9*>(native)->GetViewport(&v))) {
      return {float(v.X), float(v.Y), float(v.Width), float(v.Height)};
    }
  } else if (type == api::device_api::d3d10) {
    UINT count = 1;
    D3D10_VIEWPORT v{};
    reinterpret_cast<ID3D10Device*>(native)->RSGetViewports(&count, &v);
    if (count == 1) return {float(v.TopLeftX), float(v.TopLeftY), float(v.Width), float(v.Height)};
  } else if (type == api::device_api::opengl) {
    GLint v[4]{};
    glGetIntegerv(GL_VIEWPORT, v);
    return {float(v[0]), float(v[1]), float(v[2]), float(v[3])};
  }
  return {};
}

// Check the full ReShade handle before mapping this one output to the
// upstream pointer-sized token. GL handles are 64 bits even in x86 games.
class Interval {
 public:
  void Open(api::resource displayed, uint32_t width, uint32_t height) noexcept {
    output_ = displayed;
    width_ = width;
    height_ = height;
    sequence_.Clear();
    image_ = {};
  }
  bool Matches(api::resource resource) const noexcept {
    return output_.handle && resource.handle == output_.handle;
  }
  void Clear(const Surface& dst) noexcept {
    if (Matches(dst.resource)) sequence_.Clear();
  }
  void Transfer(const Surface& dst, bool full) noexcept {
    if (!Matches(dst.resource)) return;
    if (full) sequence_.Scene(Token());
    else sequence_.Clear();
  }
  const Surface* Target(const Draw& draw) const noexcept {
    if (draw.compute || !output_.handle) return nullptr;
    for (const auto& color : draw.colors) {
      if (!color.slot && Matches(color.resource)) return &color;
    }
    return nullptr;
  }

  template <typename Save>
  void Observe(const Draw& draw, Writes writes, const api::viewport& viewport, Save&& save) noexcept {
    if (writes.colourless) return;
    if (writes.kind == layers::Draw::Opaque) {
      const ViewportRect view{viewport.x, viewport.y, viewport.width, viewport.height};
      if (!layers::Full(view, width_, height_)) {
        sequence_.Clear();
        return;
      }
    }
    if (sequence_.Observe(Token(), writes.kind, draw.vertices, draw.instances) == layers::Step::Save) {
      image_ = save();
      sequence_.saved = static_cast<bool>(image_);
    }
  }
  Image Take(api::resource displayed, bool* nothing_over = nullptr) noexcept {
    if (nothing_over) *nothing_over = Matches(displayed) && sequence_.target == Token() && sequence_.scene && !sequence_.draws;
    const bool complete = Matches(displayed) && sequence_.Complete(Token());
    sequence_.Clear();
    output_ = {};
    return complete ? image_ : Image{};
  }

 private:
  struct ViewportRect {
    float TopLeftX, TopLeftY, Width, Height;
  };
  uintptr_t Token() const noexcept { return reinterpret_cast<uintptr_t>(this); }
  api::resource output_{};
  uint32_t width_ = 0, height_ = 0;
  layers::Sequence sequence_;
  Image image_;
};

inline DXGI_FORMAT Storage9(D3DFORMAT format) noexcept {
  switch (format) {
    case D3DFMT_A8R8G8B8: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case D3DFMT_X8R8G8B8: return DXGI_FORMAT_B8G8R8X8_UNORM;
    case D3DFMT_A8B8G8R8:
    case D3DFMT_X8B8G8R8: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case D3DFMT_A2B10G10R10: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case D3DFMT_A16B16G16R16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case D3DFMT_R5G6B5: return DXGI_FORMAT_B5G6R5_UNORM;
    case D3DFMT_A1R5G5B5:
    case D3DFMT_X1R5G5B5: return DXGI_FORMAT_B5G5R5A1_UNORM;
    // No DXGI equivalent for A2R10G10B10. The D3D9 relay still consumes
    // the original typed surface in the same way as the final back buffer.
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

inline DXGI_FORMAT StorageGl(api::format format) noexcept {
  // The WGL pixel descriptor describes channel order in the default
  // buffer. The GL blit writes RGBA components into a private GL texture.
  switch (format) {
    case api::format::b8g8r8a8_unorm:
    case api::format::b8g8r8x8_unorm:
    case api::format::r8g8b8a8_unorm:
    case api::format::r8g8b8x8_unorm:
    case api::format::b8g8r8a8_unorm_srgb:
    case api::format::b8g8r8x8_unorm_srgb:
    case api::format::r8g8b8a8_unorm_srgb:
    case api::format::r8g8b8x8_unorm_srgb: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case api::format::r10g10b10a2_unorm: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case api::format::r16g16b16a16_float: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

class SnapshotGl {
 public:
  void Reset() noexcept {
    if (texture_.handle && wglGetCurrentContext() == owner_) device_->destroy_resource(texture_);
    *this = {};
  }

  Image Save(api::device* device, api::command_list* list, const Surface& source) noexcept {
    const auto format = StorageGl(source.format);
    const auto current = wglGetCurrentContext();
    if (!current || !list || format == DXGI_FORMAT_UNKNOWN) return {};
    if (texture_.handle && (device != device_ || current != owner_ || image_.format != format
        || image_.width != source.width || image_.height != source.height)) Reset();
    if (!texture_.handle) {
      const api::resource_desc desc(api::resource_type::texture_2d, source.width, source.height, 1, 1,
                                    static_cast<api::format>(format), 1, api::memory_heap::gpu_only,
                                    api::resource_usage::render_target | api::resource_usage::copy_dest
                                        | api::resource_usage::copy_source);
      if (!device->create_resource(desc, nullptr, api::resource_usage::copy_dest, &texture_)) return {};
      owner_ = current;
      device_ = device;
      image_ = {.handle = texture_.handle, .width = source.width, .height = source.height, .format = format};
      bind_ = gl::Proc<decltype(bind_)>("glBindFramebuffer");
      enable_ = gl::Proc<decltype(enable_)>("glEnablei");
      disable_ = gl::Proc<decltype(disable_)>("glDisablei");
      GLboolean back = GL_FALSE;
      glGetBooleanv(GL_DOUBLEBUFFER, &back);
      selector_ = back ? GL_BACK : GL_FRONT;
    }

    // ReShade flips default framebuffer -> texture into DXGI row order
    // and restores both FBOs, but leaves the default READ_BUFFER changed.
    GLint read = 0, previous = GL_NONE;
    glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &read);
    if (read && !bind_) return {};
    if (read) bind_(gl::READ_FRAMEBUFFER, 0);
    glGetIntegerv(GL_READ_BUFFER, &previous);
    const api::resource input{(source.resource.handle & ~uint64_t{UINT32_MAX}) | selector_};
    // Keep nonzero indexed scissors intact across the host's global toggle.
    const bool scissor = enable_ && disable_ && glIsEnabled(GL_SCISSOR_TEST);
    const bool discard = glIsEnabled(gl::RASTERIZER_DISCARD) != GL_FALSE;
    if (scissor) disable_(GL_SCISSOR_TEST, 0);
    if (discard) glDisable(gl::RASTERIZER_DISCARD);
    list->copy_texture_region(input, 0, nullptr, texture_, 0, nullptr);
    if (discard) glEnable(gl::RASTERIZER_DISCARD);
    if (scissor) enable_(GL_SCISSOR_TEST, 0);
    if (static_cast<GLenum>(previous) != selector_) glReadBuffer(static_cast<GLenum>(previous));
    if (read) bind_(gl::READ_FRAMEBUFFER, static_cast<GLuint>(read));
    image_.key = source.id;
    return image_;
  }

 private:
  HGLRC owner_ = nullptr;
  api::device* device_ = nullptr;
  api::resource texture_{};
  Image image_;
  decltype(gl::Api::bind_framebuffer) bind_ = nullptr;
  decltype(gl::Api::enable_indexed) enable_ = nullptr;
  decltype(gl::Api::disable_indexed) disable_ = nullptr;
  GLenum selector_ = GL_BACK;
};
}  // namespace layer_capture

class Layers {
 public:
  Layers() = default;
  Layers(const Layers&) = delete;
  Layers& operator=(const Layers&) = delete;
  ~Layers() { Reset(); }

  void Open(api::device* device, api::resource displayed, uint32_t width, uint32_t height, bool wanted) noexcept {
    if (!wanted || !device || !displayed.handle) {
      Reset();
      return;
    }
    if (device != device_) {
      Reset();
      device_ = device;
      type_ = device->get_api();
      native_ = static_cast<uintptr_t>(device->get_native());
    }
    interval_.Open(displayed, width, height);
  }

  void OnDraw(const Draw& draw) noexcept {
    const auto* target = interval_.Target(draw);
    if (!target) return;
    const auto writes = layer_capture::Inspect(draw, type_, native_);
    auto viewport = draw.viewport;
    if (writes.kind == layer_capture::layers::Draw::Opaque && (!viewport.width || !viewport.height)) {
      viewport = layer_capture::Viewport(type_, native_);
    }
    interval_.Observe(draw, writes, viewport, [&] { return Save(draw.list, *target); });
  }

  void Clear(const Surface& dst) noexcept { interval_.Clear(dst); }
  void Transfer(const Surface& dst, const Surface&, bool full) noexcept { interval_.Transfer(dst, full); }
  void Destroy(api::resource resource) noexcept {
    if (interval_.Matches(resource)) Reset();
  }

  // The relay borrows the image through this Present. No back buffer
  // reference or GPU readback is needed between uses of the snapshot.
  Image Take(api::resource displayed, bool* nothing_over = nullptr) noexcept {
    return interval_.Take(displayed, nothing_over);
  }

  void Reset() noexcept {
    interval_ = {};
    if (!device_) return;
    const ScopedIgnore ignore;
    dx9_.Reset();
    dx10_.Reset();
    gl_.Reset();
    device_ = nullptr;
    native_ = 0;
  }

 private:
  Image Save(api::command_list* list, const Surface& target) noexcept {
    const ScopedIgnore ignore;
    Image image{.key = target.id, .width = target.width, .height = target.height};
    switch (type_) {
      case api::device_api::d3d9:
        if (!dx9_.Save(reinterpret_cast<IDirect3DDevice9*>(native_), target)) return {};
        image.handle = reinterpret_cast<uintptr_t>(dx9_.Get());
        image.format = layer_capture::Storage9(dx9_.Format());
        return image;
      case api::device_api::d3d10:
        if (!dx10_.Save(reinterpret_cast<ID3D10Device*>(native_), target, true)) return {};
        image.handle = reinterpret_cast<uintptr_t>(dx10_.Get());
        image.format = dx10_.Format();
        return image;
      case api::device_api::opengl: return gl_.Save(device_, list, target);
      default: return {};
    }
  }

  api::device* device_ = nullptr;
  api::device_api type_{};
  uintptr_t native_ = 0;
  layer_capture::Interval interval_;
  Snapshot9 dx9_;
  Snapshot10 dx10_;
  layer_capture::SnapshotGl gl_;
};
}  // namespace renodx::addons::dlss5::bridge::legacy
