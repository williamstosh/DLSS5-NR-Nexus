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

#include <array>
#include <cstdint>
#include <optional>

#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h"
#include "gl_api.hpp"
#include "scene_legacy_draw.hpp"
#include "scene_legacy_layer_replay.hpp"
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

// OutputFinished follows only pictures actually read by a display pass.
// The observer's allocation/subresource ids survive views and never
// truncate a GL target/name pair to the size of an x86 pointer.
class Interval {
 public:
  void Open(api::resource displayed, uint32_t width, uint32_t height) noexcept {
    output_ = displayed;
    width_ = width;
    height_ = height;
    ClearOutput();
    for (auto& one : tracked_) one.state.Clear();
    saved_ = {};
  }
  bool Matches(api::resource resource) const noexcept {
    return output_.handle && resource.handle == output_.handle;
  }
  void Clear(const Surface& dst) noexcept {
    if (Matches(dst.resource)) {
      ClearOutput();
    } else if (auto* one = Find(dst)) {
      one->Clear();
      one->drawn = true;
    }
  }
  void Destroy(api::resource resource) noexcept {
    for (auto& one : tracked_) {
      if (one.resource.handle == resource.handle) one = {};
    }
  }
  template <class Copy>
  void Transfer(const Surface& dst, const Surface& src, bool full, Copy&& copy) noexcept {
    if (!full) return Clear(dst);
    if (!Matches(dst.resource)) {
      if (auto* one = Find(dst)) one->Draw(true);
      return;
    }
    ClearOutput();
    sequence_.Scene(Token());
    if (Finished(src)) {
      image_ = copy(saved_);
      if (image_ && db::Ready()) {
        rule_ = {.layout = db::Layout({src.Layout(), static_cast<uint32_t>(src.format), static_cast<uint32_t>(dst.format),
                                       src.subresource, dst.subresource, src.samples}),
                 .format = static_cast<uint32_t>(image_.format), .method = rules::Method::COPY};
      }
    }
  }
  const Surface* Target(const Draw& draw) noexcept {
    if (!output_.handle) return nullptr;
    const Surface* target = nullptr;
    for (const auto& color : draw.colors) {
      if (draw.compute || color.slot) {
        Clear(color);
      } else if (Matches(color.resource) || Find(color)) {
        target = &color;
      }
    }
    return target;
  }

  template <typename Save, typename Replay>
  void Observe(const Draw& draw, const Surface& target, Writes writes, const api::viewport& viewport,
               Save&& save, Replay&& replay) noexcept {
    if (writes.colourless || !draw.vertices || !draw.instances) return;
    const ViewportRect view{viewport.x, viewport.y, viewport.width, viewport.height};
    const bool opaque = writes.kind == layers::Draw::Opaque;
    const bool shaped = draw.instances == 1 && (draw.vertices == 3 || draw.vertices == 4 || draw.vertices == 6);
    if (auto* one = Find(target)) {
      bool scene = false;
      if (opaque && shaped && layers::Full(view, target.width, target.height)) {
        const auto picture = PictureRead(draw, width_, height_);
        if (picture.several) return Clear(target);
        scene = picture.source && picture.source->id != target.id;
      }
      if (one->Draw(scene) != layers::Step::Save) return;
      // One capture per first overlay, shared by the learned pictures.
      // A newer copy invalidates only users of that same scratch image.
      if (image_.handle == saved_.handle) image_ = {};
      for (auto& other : tracked_) other.state.saved = false;
      saved_ = save();
      one->saved = static_cast<bool>(saved_);
      return;
    }
    if (opaque && !layers::Full(view, width_, height_)) return ClearOutput();
    const auto step = sequence_.Observe(Token(), writes.kind, draw.vertices, draw.instances);
    if (step == layers::Step::Cancel && opaque) {
      if (!sequence_.scene) return ClearOutput();
      const auto picture = PictureRead(draw, width_, height_);
      if (!picture.source && !picture.several) return;
      image_ = {};
      layered_ = picture.several;
      if (picture.source && Finished(*picture.source)) {
        image_ = replay(picture, saved_);
        if (image_ && picture.binding.layout) {
          rule_ = {.layout = db::Layout({picture.binding.layout, picture.binding.index, static_cast<uint32_t>(target.format)}),
                   .format = static_cast<uint32_t>(image_.format), .method = rules::Method::REDRAW, .picture = picture.binding};
        }
      }
    } else if (step == layers::Step::Save && !layered_) {
      image_ = save();
      sequence_.saved = static_cast<bool>(image_);
      if (image_ && db::Ready()) {
        rule_ = {.layout = db::Layout({target.Layout(), static_cast<uint32_t>(target.format), target.samples,
                                       draw.color_mask, draw.indexed, static_cast<uint32_t>(writes.kind)}),
                 .format = static_cast<uint32_t>(image_.format), .method = rules::Method::DIRECT};
      }
    }
  }
  Image Take(api::resource displayed, bool* nothing_over = nullptr, scene_feed::layer_rule::Sample* rule = nullptr) noexcept {
    if (nothing_over) {
      *nothing_over = Matches(displayed) && sequence_.target == Token() && sequence_.scene && !sequence_.draws && !layered_;
    }
    const bool complete = Matches(displayed) && (layered_ || sequence_.Complete(Token()));
    sequence_.Clear();
    output_ = {};
    if (rule) *rule = complete && image_ ? rule_ : rules::Sample{};
    return complete ? image_ : Image{};
  }

 private:
  struct ViewportRect {
    float TopLeftX, TopLeftY, Width, Height;
  };
  struct Tracked {
    api::resource resource{};
    uint64_t id = 0;
    layers::Offscreen state;
  };
  void ClearOutput() noexcept {
    sequence_.Clear();
    image_ = {};
    rule_ = {};
    layered_ = false;
  }
  layers::Offscreen* Find(const Surface& surface) noexcept {
    if (!surface.id) return nullptr;
    for (auto& one : tracked_) {
      if (one.id == surface.id && one.resource.handle == surface.resource.handle) return &one.state;
    }
    return nullptr;
  }
  bool Finished(const Surface& src) noexcept {
    if (!src || !src.id || Matches(src.resource)) return false;
    if (const auto* one = Find(src)) {
      layered_ = !one->Whole();
      return one->Kept();
    }
    tracked_[next_++ % tracked_.size()] = {.resource = src.resource, .id = src.id};
    return false;
  }
  uintptr_t Token() const noexcept { return reinterpret_cast<uintptr_t>(this); }
  api::resource output_{};
  uint32_t width_ = 0, height_ = 0;
  layers::Sequence sequence_;
  std::array<Tracked, 4> tracked_{};
  uint32_t next_ = 0;
  bool layered_ = false;
  Image image_, saved_;
  rules::Sample rule_;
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
    interval_.Observe(draw, *target, writes, viewport, [&] {
      const ScopedIgnore ignore;
      const bool offscreen = !interval_.Matches(target->resource);
      if (offscreen && !replay_) replay_.emplace();
      Image image{.key = target->id, .width = target->width, .height = target->height};
      switch (type_) {
        case api::device_api::d3d9: {
          auto& copy = (offscreen ? replay_->picture9 : dx9_);
          if (!copy.Save(reinterpret_cast<IDirect3DDevice9*>(native_), *target, offscreen)) return Image{};
          image.handle = reinterpret_cast<uintptr_t>(copy.Get());
          image.format = layer_capture::Storage9(copy.Format());
          break;
        }
        case api::device_api::d3d10: {
          auto& copy = (offscreen ? replay_->picture10 : dx10_);
          auto* previous = copy.Get();
          if (!copy.Save(reinterpret_cast<ID3D10Device*>(native_), *target, true)) return Image{};
          if (offscreen && previous != copy.Get()) replay_->srv.Reset();
          image.handle = reinterpret_cast<uintptr_t>(copy.Get());
          image.format = copy.Format();
          break;
        }
        case api::device_api::opengl:
          if (!offscreen) return gl_.Save(device_, draw.list, *target);
          if (!draw.list) return Image{};
          image = ToImage(replay_->picture_gl.Save(draw.list, *target, false));
          image.bottom_up = true;
          break;
        default: return Image{};
      }
      return image;
    }, [&](const layer_capture::Picture& picture, const Image& saved) {
      return replay_->Render(device_, draw, *target, picture, saved);
    });
  }

  void Clear(const Surface& dst) noexcept { interval_.Clear(dst); }
  void Transfer(const Surface& dst, const Surface& src, bool full,
                api::filter_mode filter = api::filter_mode::min_mag_mip_point) noexcept {
    interval_.Transfer(dst, src, full, [&](const Image& saved) {
      const bool scaled = saved.width != dst.width || saved.height != dst.height;
      const bool linear = filter == api::filter_mode::min_mag_mip_linear;
      if (type_ == api::device_api::opengl) {
        if (layer_capture::ClippedGl(dst) || glIsEnabled(gl::RASTERIZER_DISCARD)) return Image{};
        if (!scaled && !glIsEnabled(gl::FRAMEBUFFER_SRGB)) return saved;
        const ScopedIgnore ignore;
        auto& output = replay_->Display();
        return output.Write(dst, saved.key, [&] {
          if (!output.commands.blit) return false;
          return output.reader.Read(output.commands, saved, gl::COLOR_ATTACHMENT, [&] {
            output.commands.blit(0, 0, saved.width, saved.height, 0, 0, dst.width, dst.height, GL_COLOR_BUFFER_BIT,
                                 linear ? GL_LINEAR : GL_NEAREST);
          });
        });
      }
      if (!scaled) return saved;
      if (type_ != api::device_api::d3d9) return Image{};
      const ScopedIgnore ignore;
      auto* d = reinterpret_cast<IDirect3DDevice9*>(native_);
      const auto target = Surface9(ToImage(dst));
      if (!target || !replay_->Destination9(d, target.Get(), dst)
          || FAILED(d->StretchRect(replay_->picture9.Get(), nullptr, replay_->output9.Get(), nullptr,
                                   linear ? D3DTEXF_LINEAR : D3DTEXF_POINT))) return Image{};
      auto result = replay_->result;
      result.key = saved.key;
      return result;
    });
  }
  void Destroy(api::resource resource) noexcept {
    if (interval_.Matches(resource)) {
      Reset();
    } else {
      interval_.Destroy(resource);
    }
  }

  // The relay borrows the image through this Present. No back buffer
  // reference or GPU readback is needed between uses of the snapshot.
  Image Take(api::resource displayed, bool* nothing_over = nullptr, scene_feed::layer_rule::Sample* rule = nullptr) noexcept {
    return interval_.Take(displayed, nothing_over, rule);
  }

  void Reset() noexcept {
    interval_ = {};
    if (!device_) return;
    const ScopedIgnore ignore;
    dx9_.Reset();
    dx10_.Reset();
    gl_.Reset();
    replay_.reset();
    device_ = nullptr;
    native_ = 0;
  }

 private:
  api::device* device_ = nullptr;
  api::device_api type_{};
  uintptr_t native_ = 0;
  layer_capture::Interval interval_;
  Snapshot9 dx9_;
  Snapshot10 dx10_;
  layer_capture::SnapshotGl gl_;
  std::optional<layer_capture::Replay> replay_;
};
}  // namespace renodx::addons::dlss5::bridge::legacy
