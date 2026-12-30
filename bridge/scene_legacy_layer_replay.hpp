/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <d3d10.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include "../temporal/scene_layer_rule.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h"
#include "gl_api.hpp"
#include "scene_legacy_draw.hpp"
#include "scene_legacy_gl.hpp"
#include "scene_legacy_snapshot.hpp"

namespace renodx::addons::dlss5::bridge::legacy::layer_capture {
namespace layers = ::scene_feed::layers;
namespace rules = scene_feed::layer_rule;
namespace db = scene_feed::database;
using Microsoft::WRL::ComPtr;

struct Picture {
  const Surface* source = nullptr;
  std::array<uint32_t, 4> slots{};
  uint32_t count = 0;
  bool several = false;
  rules::Input binding;
};

inline bool ClippedGl(const Surface& target) noexcept {
  if (!glIsEnabled(GL_SCISSOR_TEST)) return false;
  GLint area[4]{};
  glGetIntegerv(GL_SCISSOR_BOX, area);
  return area[0] > 0 || area[1] > 0 || area[0] + area[2] < GLint(target.width)
      || area[1] + area[3] < GLint(target.height);
}

// PictureRead uses actual scene-graph reads. Several sampler views of
// the same allocation are one picture, but all must change for a replay.
inline Picture PictureRead(const Draw& draw, uint32_t width, uint32_t height) noexcept {
  std::array<layers::Read, 16> reads{};
  std::array<const Surface*, 16> inputs{};
  uint32_t count = 0;
  rules::Input binding;
  if (db::Ready()) binding.layout = db::Layout({draw.indexed, draw.vertices, draw.color_mask, draw.blend});
  for (const auto& read : draw.reads) {
    if (!read || !read.id || read.depth) continue;
    const auto format = Dxgi(api::format_to_default_typed(read.format));
    if (layers::Storage(format) == DXGI_FORMAT_UNKNOWN && format != DXGI_FORMAT_B8G8R8X8_UNORM
        && format != DXGI_FORMAT_B8G8R8X8_UNORM_SRGB && format != DXGI_FORMAT_R11G11B10_FLOAT
        && format != DXGI_FORMAT_R32G32B32A32_FLOAT && format != DXGI_FORMAT_R9G9B9E5_SHAREDEXP) continue;
    if (binding.layout) {
      binding.layout = db::Layout({binding.layout, read.Layout(), read.slot, static_cast<uint32_t>(format),
                                   read.subresource, read.samples, read.width == width, read.height == height,
                                   layers::LargePart(read.width, read.height, width, height),
                                   layers::LargePart(read.width, read.height, width, height, 75)});
    }
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
      found |= inputs[i]->id == read.id;
    }
    if (found) continue;
    if (count == reads.size()) return {.several = true};
    inputs[count] = &read;
    reads[count] = {count + 1, read.width, read.height, format};
    ++count;
  }
  if (binding.layout && count) {
    binding.format = static_cast<uint32_t>(reads[0].format);
    binding.layout = db::Layout({binding.layout, count});
  }
  const auto hint = rules::Preferred(binding, count, db::Field::LAYERS, db::Route::BRIDGE);
  const int selected = hint.direct ? static_cast<int>(hint.index) : layers::Picture(reads.data(), count, width, height);
  if (selected < 0) return {.several = selected == layers::kSeveralPictures};
  binding.index = static_cast<uint32_t>(selected);
  Picture picture{.source = inputs[selected], .binding = binding};
  for (const auto& read : draw.reads) {
    if (read.id != picture.source->id) continue;
    if (picture.count == picture.slots.size()) return {.several = true};
    picture.slots[picture.count++] = read.slot;
  }
  return picture;
}

// The draw FBO belongs to the producing WGL context. Texture snapshots
// stay in native GL row order until the existing external-plane blit.
struct GlDisplay {
  HGLRC owner = wglGetCurrentContext();
  GLuint framebuffer = 0, color = 0;
  GLenum storage = 0;
  Image image;
  gl_scene::Reader reader;
  gl::Api commands{
      .gen_framebuffers = gl::Proc<decltype(gl::Api::gen_framebuffers)>("glGenFramebuffers"),
      .delete_framebuffers = gl::Proc<decltype(gl::Api::delete_framebuffers)>("glDeleteFramebuffers"),
      .bind_framebuffer = gl::Proc<decltype(gl::Api::bind_framebuffer)>("glBindFramebuffer"),
      .attach_texture = gl::Proc<decltype(gl::Api::attach_texture)>("glFramebufferTexture2D"),
      .check_framebuffer = gl::Proc<decltype(gl::Api::check_framebuffer)>("glCheckFramebufferStatus"),
      .blit = gl::Proc<decltype(gl::Api::blit)>("glBlitFramebuffer")};
  void(APIENTRY* active)(GLenum) = gl::Proc<decltype(active)>("glActiveTexture");
  void(APIENTRY* allocate)(GLenum, GLsizei, GLenum, GLsizei, GLsizei) = gl::Proc<decltype(allocate)>("glTexStorage2D");
  void(APIENTRY* attachment)(GLenum, GLenum, GLenum, GLint*) =
      gl::Proc<decltype(attachment)>("glGetFramebufferAttachmentParameteriv");
  void(APIENTRY* query)(GLuint, GLenum, GLenum, GLint*) = gl::Proc<decltype(query)>("glGetProgramInterfaceiv");
  void(APIENTRY* uniforms)(GLuint, GLsizei, const GLuint*, GLenum, GLint*) =
      gl::Proc<decltype(uniforms)>("glGetActiveUniformsiv");

  template <class DrawColor>
  Image Write(const Surface& target, uint64_t key, DrawColor&& draw_color) noexcept {
    if (!owner || !commands.gen_framebuffers || !commands.delete_framebuffers || !commands.bind_framebuffer
        || !commands.attach_texture || !commands.check_framebuffer || !allocate || !attachment) return {};
    if (!framebuffer) commands.gen_framebuffers(1, &framebuffer);
    if (!framebuffer) return {};
    GLint previous = 0;
    glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &previous);
    const auto format = Dxgi(target.format);
    GLenum internal = GL_RGBA8;
    if (format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      internal = 0x881A;  // GL_RGBA16F
    } else if (format == DXGI_FORMAT_R10G10B10A2_UNORM) {
      internal = GL_RGB10_A2;
    } else if (glIsEnabled(gl::FRAMEBUFFER_SRGB)) {
      if (previous) commands.bind_framebuffer(gl::DRAW_FRAMEBUFFER, 0);
      GLint encoding = 0;
      GLboolean back = GL_FALSE;
      glGetBooleanv(GL_DOUBLEBUFFER, &back);
      attachment(gl::DRAW_FRAMEBUFFER, back ? GL_BACK_LEFT : GL_FRONT_LEFT,
                 0x8210 /* GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING */, &encoding);
      if (encoding == 0x8C40 /* GL_SRGB */) internal = 0x8C43;  // GL_SRGB8_ALPHA8
    }
    commands.bind_framebuffer(gl::DRAW_FRAMEBUFFER, framebuffer);
    if (!color || internal != storage || image.width != target.width || image.height != target.height) {
      GLint bound = 0;
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
      if (color) glDeleteTextures(1, &color);
      glGenTextures(1, &color);
      glBindTexture(GL_TEXTURE_2D, color);
      allocate(GL_TEXTURE_2D, 1, internal, target.width, target.height);
      glBindTexture(GL_TEXTURE_2D, bound);
      commands.attach_texture(gl::DRAW_FRAMEBUFFER, gl::COLOR_ATTACHMENT, GL_TEXTURE_2D, color, 0);
      glDrawBuffer(gl::COLOR_ATTACHMENT);
      storage = internal;
      image = {.handle = (uint64_t{GL_TEXTURE_2D} << 40) | color, .width = target.width,
               .height = target.height, .format = format, .bottom_up = true};
    }
    const bool written = commands.check_framebuffer(gl::DRAW_FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE && draw_color();
    commands.bind_framebuffer(gl::DRAW_FRAMEBUFFER, previous);
    image.key = key;
    return written ? image : Image{};
  }

  ~GlDisplay() {
    if (wglGetCurrentContext() != owner) return;
    reader.Release(commands);
    if (framebuffer) commands.delete_framebuffers(1, &framebuffer);
    if (color) glDeleteTextures(1, &color);
  }
};

// ReplayBegin/End: a fullscreen draw can change size, transfer function
// and channel order. Preserve its shader and constants, divert only its
// resources, then let the original event proceed with the game bindings.
struct Replay {
  Snapshot9 picture9;
  Snapshot10 picture10;
  snapshot::Storage picture_gl;
  std::optional<GlDisplay> display_gl;
  ComPtr<IDirect3DSurface9> output9;
  ComPtr<ID3D10Texture2D> output10;
  ComPtr<ID3D10RenderTargetView> rtv;
  ComPtr<ID3D10ShaderResourceView> srv;
  DXGI_FORMAT read_format = DXGI_FORMAT_UNKNOWN;
  Image result;

  GlDisplay& Display() noexcept {
    if (!display_gl || display_gl->owner != wglGetCurrentContext()) display_gl.emplace();
    return *display_gl;
  }

  bool Destination9(IDirect3DDevice9* d, IDirect3DSurface9* color, const Surface& target) noexcept {
    D3DSURFACE_DESC desc{}, previous{};
    if (FAILED(color->GetDesc(&desc))) return false;
    if (!output9 || FAILED(output9->GetDesc(&previous)) || previous.Format != desc.Format
        || previous.Width != desc.Width || previous.Height != desc.Height) {
      output9.Reset();
      if (FAILED(d->CreateRenderTarget(desc.Width, desc.Height, desc.Format, D3DMULTISAMPLE_NONE,
                                       0, FALSE, &output9, nullptr))) return false;
      result = {.handle = reinterpret_cast<uintptr_t>(output9.Get()), .width = target.width,
                .height = target.height, .format = Dxgi(target.format)};
    }
    return true;
  }

  Image Render(api::device* device, const Draw& draw, const Surface& target,
               const Picture& picture, const Image& saved) noexcept {
    if (!draw.list || !draw.direct || draw.colors.size() != 1 || !saved || !picture.source
        || picture.source->id != saved.key || !picture.count) return {};
    const ScopedIgnore ignore;
    const auto native = static_cast<uintptr_t>(device->get_native());
    const auto source = picture.source->resource.handle;
    if (device->get_api() == api::device_api::d3d10) {
      auto* d = reinterpret_cast<ID3D10Device*>(native);
      ComPtr<ID3D10ShaderResourceView> original[4], replacement[4];
      for (uint32_t i = 0; i < picture.count; ++i) {
        d->PSGetShaderResources(picture.slots[i], 1, &original[i]);
        if (!original[i]) return {};
        ComPtr<ID3D10Resource> bound;
        original[i]->GetResource(&bound);
        if (reinterpret_cast<uintptr_t>(bound.Get()) != source) return {};
        D3D10_SHADER_RESOURCE_VIEW_DESC view{};
        original[i]->GetDesc(&view);
        if (view.ViewDimension != D3D10_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MipLevels != 1
            || view.Texture2D.MostDetailedMip != picture.source->subresource) return {};
        if (!srv || read_format != view.Format) {
          srv.Reset();
          view.Texture2D.MostDetailedMip = 0;
          if (FAILED(d->CreateShaderResourceView(picture10.Get(), &view, &srv))) return {};
          read_format = view.Format;
        }
        replacement[i] = srv;
      }
      // Stream output and MRT would repeat observable game writes.
      ID3D10Buffer* streams[D3D10_SO_BUFFER_SLOT_COUNT]{};
      UINT offsets[D3D10_SO_BUFFER_SLOT_COUNT]{};
      d->SOGetTargets(D3D10_SO_BUFFER_SLOT_COUNT, streams, offsets);
      bool plain = true;
      for (auto* stream : streams) {
        if (!stream) continue;
        stream->Release();
        plain = false;
      }
      ID3D10RenderTargetView* views[D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
      ComPtr<ID3D10DepthStencilView> depth;
      d->OMGetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, views, &depth);
      ComPtr<ID3D10RenderTargetView> current;
      current.Attach(views[0]);
      for (size_t i = 1; i < std::size(views); ++i) {
        if (!views[i]) continue;
        views[i]->Release();
        plain = false;
      }
      if (!plain || !current) return {};
      // A predicated or clipped display draw can leave last frame's
      // private pixels in place. Do not wait for an occlusion query.
      ComPtr<ID3D10Predicate> predicate;
      BOOL expected = FALSE;
      d->GetPredication(&predicate, &expected);
      if (predicate) return {};
      ComPtr<ID3D10RasterizerState> rasterizer;
      d->RSGetState(&rasterizer);
      if (rasterizer) {
        D3D10_RASTERIZER_DESC state{};
        rasterizer->GetDesc(&state);
        if (state.ScissorEnable) {
          D3D10_RECT area{};
          UINT count = 1;
          d->RSGetScissorRects(&count, &area);
          if (!count || area.left > 0 || area.top > 0 || area.right < LONG(target.width)
              || area.bottom < LONG(target.height)) return {};
        }
      }
      ComPtr<ID3D10Resource> output;
      current->GetResource(&output);
      if (reinterpret_cast<uintptr_t>(output.Get()) != target.resource.handle) return {};
      D3D10_RENDER_TARGET_VIEW_DESC view{};
      current->GetDesc(&view);
      if (layers::Storage(view.Format) == DXGI_FORMAT_UNKNOWN) return {};
      if (!rtv || result.width != target.width || result.height != target.height || result.format != view.Format) {
        output10.Reset();
        rtv.Reset();
        const D3D10_TEXTURE2D_DESC desc{
            .Width = target.width, .Height = target.height, .MipLevels = 1, .ArraySize = 1, .Format = view.Format,
            .SampleDesc = {1, 0}, .BindFlags = D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE};
        if (FAILED(d->CreateTexture2D(&desc, nullptr, &output10))
            || FAILED(d->CreateRenderTargetView(output10.Get(), nullptr, &rtv))) return {};
        result = {.handle = reinterpret_cast<uintptr_t>(output10.Get()), .width = target.width,
                  .height = target.height, .format = view.Format};
      }
      d->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
      for (uint32_t i = 0; i < picture.count; ++i) {
        d->PSSetShaderResources(picture.slots[i], 1, replacement[i].GetAddressOf());
      }
      raster::Replay(draw);
      for (uint32_t i = 0; i < picture.count; ++i) {
        d->PSSetShaderResources(picture.slots[i], 1, original[i].GetAddressOf());
      }
      d->OMSetRenderTargets(1, current.GetAddressOf(), depth.Get());
    } else if (device->get_api() == api::device_api::d3d9) {
      // ReShade cannot distinguish Draw*UP's client data at first=base=0.
      if ((!draw.first && !draw.base_vertex) || draw.first_instance) return {};
      auto* d = reinterpret_cast<IDirect3DDevice9*>(native);
      ComPtr<IDirect3DTexture9> replacement;
      if (!picture9.Get() || FAILED(picture9.Get()->GetContainer(IID_PPV_ARGS(&replacement)))) return {};
      ComPtr<IDirect3DBaseTexture9> original[4];
      for (uint32_t i = 0; i < picture.count; ++i) {
        if (FAILED(d->GetTexture(picture.slots[i], &original[i])) || reinterpret_cast<uintptr_t>(original[i].Get()) != source
            || original[i]->GetLevelCount() != 1) return {};
      }
      ComPtr<IDirect3DSurface9> color, depth;
      D3DVIEWPORT9 viewport{};
      RECT scissor{};
      DWORD clipped = 0;
      if (FAILED(d->GetRenderTarget(0, &color)) || color.Get() != Surface9(ToImage(target)).Get()
          || FAILED(d->GetViewport(&viewport)) || FAILED(d->GetScissorRect(&scissor))
          || FAILED(d->GetRenderState(D3DRS_SCISSORTESTENABLE, &clipped))
          || (clipped && (scissor.left > 0 || scissor.top > 0 || scissor.right < LONG(target.width)
                          || scissor.bottom < LONG(target.height)))
          || !Destination9(d, color.Get(), target)) return {};
      const auto status = d->GetDepthStencilSurface(&depth);
      if (FAILED(status) && status != D3DERR_NOTFOUND) return {};
      if (depth && FAILED(d->SetDepthStencilSurface(nullptr))) return {};
      bool ok = SUCCEEDED(d->SetRenderTarget(0, output9.Get()));
      if (ok) {
        ok = SUCCEEDED(d->SetViewport(&viewport)) && SUCCEEDED(d->SetScissorRect(&scissor));
        uint32_t changed = 0;
        while (ok && changed < picture.count) {
          ok = SUCCEEDED(d->SetTexture(picture.slots[changed], replacement.Get()));
          if (ok) ++changed;
        }
        if (ok) raster::Replay(draw);
        for (uint32_t i = 0; i < changed; ++i) {
          ok &= SUCCEEDED(d->SetTexture(picture.slots[i], original[i].Get()));
        }
        ok &= SUCCEEDED(d->SetRenderTarget(0, color.Get()));
        ok &= SUCCEEDED(d->SetViewport(&viewport));
        ok &= SUCCEEDED(d->SetScissorRect(&scissor));
      }
      if (depth) ok &= SUCCEEDED(d->SetDepthStencilSurface(depth.Get()));
      if (!ok) return {};
    } else if (device->get_api() == api::device_api::opengl) {
      if (source >> 40 != GL_TEXTURE_2D || saved.handle >> 40 != GL_TEXTURE_2D || !wglGetCurrentContext()) return {};
      auto& display = Display();
      if (!display.active || !display.query || !display.uniforms) return {};
      GLint program = 0, draw_fbo = 0, indices = 0;
      glGetIntegerv(0x8B8D /* GL_CURRENT_PROGRAM */, &program);
      glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
      if (draw.indexed) glGetIntegerv(0x8895 /* GL_ELEMENT_ARRAY_BUFFER_BINDING */, &indices);
      GLboolean feedback = GL_FALSE;
      glGetBooleanv(0x8E24 /* GL_TRANSFORM_FEEDBACK_ACTIVE */, &feedback);
      if (!program || draw_fbo || feedback || (draw.indexed && !indices) || glIsEnabled(gl::RASTERIZER_DISCARD)
          || ClippedGl(target)) return {};
      // A GL shader may write outside its framebuffer. Query its active
      // interfaces only for a display draw with an actual saved picture.
      constexpr GLenum ACTIVE_RESOURCES = 0x92F5;
      GLint count = 0;
      for (GLenum group : {0x92C0u /* GL_ATOMIC_COUNTER_BUFFER */, 0x92E6u /* GL_SHADER_STORAGE_BLOCK */}) {
        display.query(program, group, ACTIVE_RESOURCES, &count);
        if (count) return {};
      }
      display.query(program, 0x92E1 /* GL_UNIFORM */, ACTIVE_RESOURCES, &count);
      for (GLint first = 0; first < count; first += 32) {
        GLuint ids[32]{};
        GLint types[32]{};
        const auto batch = (std::min)(32, count - first);
        for (GLint i = 0; i < batch; ++i) ids[i] = first + i;
        display.uniforms(program, batch, ids, 0x8A37 /* GL_UNIFORM_TYPE */, types);
        for (GLint i = 0; i < batch; ++i) {
          if (types[i] >= 0x904C && types[i] <= 0x906C) return {};  // Image uniforms
        }
      }
      return display.Write(target, saved.key, [&] {
        constexpr GLenum UNIT = 0x84C0;
        GLint active = 0;
        glGetIntegerv(0x84E0 /* GL_ACTIVE_TEXTURE */, &active);
        uint32_t changed = 0;
        while (changed < picture.count) {
          display.active(UNIT + picture.slots[changed]);
          GLint bound = 0;
          glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
          if (static_cast<GLuint>(bound) != static_cast<GLuint>(source)) break;
          // Sampler objects stay bound. If the texture itself owns the
          // filter and addressing, duplicate them only on the private copy.
          constexpr GLenum keys[]{GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T};
          GLint params[std::size(keys)]{}, swizzle[4]{};
          for (size_t i = 0; i < std::size(keys); ++i) glGetTexParameteriv(GL_TEXTURE_2D, keys[i], &params[i]);
          glGetTexParameteriv(GL_TEXTURE_2D, 0x8E46 /* GL_TEXTURE_SWIZZLE_RGBA */, swizzle);
          glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(saved.handle));
          for (size_t i = 0; i < std::size(keys); ++i) glTexParameteri(GL_TEXTURE_2D, keys[i], params[i]);
          glTexParameteriv(GL_TEXTURE_2D, 0x8E46, swizzle);
          ++changed;
        }
        if (changed == picture.count) raster::Replay(draw);
        for (uint32_t i = 0; i < changed; ++i) {
          display.active(UNIT + picture.slots[i]);
          glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(source));
        }
        display.active(active);
        return changed == picture.count;
      });
    } else {
      return {};
    }
    result.key = saved.key;
    return result;
  }
};
}  // namespace renodx::addons::dlss5::bridge::legacy::layer_capture
