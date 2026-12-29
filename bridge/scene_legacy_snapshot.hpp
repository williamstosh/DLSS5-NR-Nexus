/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d10_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "gl_api.hpp"
#include "scene_legacy_draw.hpp"
#include "scene_legacy_dx9.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

// These copies stay on the source device. Only the normal Present relay
// exports them, in the same slot and order as the original color.
class Snapshot9 {
  Microsoft::WRL::ComPtr<IDirect3DSurface9> image_;
  Microsoft::WRL::ComPtr<IDirect3DTexture9> texture_;
  D3DSURFACE_DESC shape_{};
  IDirect3DDevice9* owner_ = nullptr;

 public:
  IDirect3DSurface9* Get() const noexcept { return image_.Get(); }
  D3DFORMAT Format() const noexcept { return shape_.Format; }
  void Reset() noexcept {
    image_.Reset();
    texture_.Reset();
    owner_ = nullptr;
  }

  bool Save(IDirect3DDevice9* device, const Surface& source, bool readable = false) noexcept {
    const auto surface = Surface9(ToImage(source));
    D3DSURFACE_DESC desc{};
    if (!device || !surface || FAILED(surface->GetDesc(&desc))) return false;
    // INTZ already has a depth shader and a pre-clear slot in depth9::Converter.
    // StretchRect does not accept a depth texture as a color render target.
    if (desc.Usage & D3DUSAGE_DEPTHSTENCIL) return false;
    const ScopedIgnore ignore;
    if (!image_ || owner_ != device || shape_.Width != desc.Width || shape_.Height != desc.Height
        || shape_.Format != desc.Format) {
      Reset();
      // A private display draw needs a sampler as well as the normal
      // relay surface. A copy-only source can still use a plain surface.
      if (readable && SUCCEEDED(device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET,
                                                     desc.Format, D3DPOOL_DEFAULT, &texture_, nullptr))) {
        if (FAILED(texture_->GetSurfaceLevel(0, &image_))) return false;
      } else if (FAILED(device->CreateRenderTarget(desc.Width, desc.Height, desc.Format,
                                                  D3DMULTISAMPLE_NONE, 0, FALSE, &image_, nullptr))) {
        return false;
      }
      owner_ = device;
      shape_ = desc;
    }
    return SUCCEEDED(device->StretchRect(surface.Get(), nullptr, image_.Get(), nullptr, D3DTEXF_NONE));
  }
};

// The same whole-subresource copy and predicate restoration as the DX11
// scene depth reader, with D3D10's device interface and explicit sample quality.
class Snapshot10 {
  Microsoft::WRL::ComPtr<ID3D10Texture2D> image_;
  D3D10_TEXTURE2D_DESC shape_{};
  ID3D10Device* owner_ = nullptr;

 public:
  ID3D10Texture2D* Get() const noexcept { return image_.Get(); }
  DXGI_FORMAT Format() const noexcept { return shape_.Format; }
  void Reset() noexcept {
    image_.Reset();
    owner_ = nullptr;
  }

  bool Save(ID3D10Device* device, const Surface& source, bool resolve = false) noexcept {
    if (!device || !source) return false;
    auto* texture = reinterpret_cast<ID3D10Texture2D*>(static_cast<uintptr_t>(source.resource.handle));
    D3D10_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (source.subresource >= desc.MipLevels * desc.ArraySize) return false;
    const auto mip = source.subresource % desc.MipLevels;
    auto format = desc.Format;
    const bool depth = (desc.BindFlags & D3D10_BIND_DEPTH_STENCIL) != 0;
    if (depth) format = ::scene_feed::live_policy::DepthCopyFormat(desc.Format);
    // Only the color reader asks for a resolve. A DSV keeps all samples.
    const bool resolving = resolve && !depth && desc.SampleDesc.Count > 1;
    if (resolving) {
      const auto typed = source.format == api::format::unknown ? static_cast<api::format>(desc.Format) : source.format;
      format = Dxgi(api::format_to_default_typed(typed));
    }
    if (format == DXGI_FORMAT_UNKNOWN) return false;
    const auto sample = resolving ? DXGI_SAMPLE_DESC{1, 0} : desc.SampleDesc;
    const UINT width = (std::max)(1u, desc.Width >> mip), height = (std::max)(1u, desc.Height >> mip);
    const ScopedIgnore ignore;
    if (!image_ || owner_ != device || shape_.Width != width || shape_.Height != height
        || shape_.Format != format || shape_.SampleDesc.Count != sample.Count || shape_.SampleDesc.Quality != sample.Quality) {
      Reset();
      shape_ = {.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1, .Format = format,
                .SampleDesc = sample, .BindFlags = D3D10_BIND_SHADER_RESOURCE};
      if (FAILED(device->CreateTexture2D(&shape_, nullptr, &image_))) return false;
      owner_ = device;
    }
    Microsoft::WRL::ComPtr<ID3D10Predicate> predicate;
    BOOL expected = FALSE;
    device->GetPredication(&predicate, &expected);
    if (predicate) device->SetPredication(nullptr, FALSE);
    if (resolving) {
      device->ResolveSubresource(image_.Get(), 0, texture, source.subresource, format);
    } else if (desc.MipLevels == 1 && desc.ArraySize == 1) {
      device->CopyResource(image_.Get(), texture);
    } else {
      device->CopySubresourceRegion(image_.Get(), 0, 0, 0, 0, texture, source.subresource, nullptr);
    }
    if (predicate) device->SetPredication(predicate.Get(), expected);
    return true;
  }
};

namespace snapshot {

// A window depth attachment cannot be read by CopyImageSubData. The host
// blit for a default framebuffer selects a color read buffer and flips Y.
// Keep native depth rows, just as for a surviving renderbuffer or texture.
class DefaultDepth {
  gl::Api api_;
  GLuint framebuffer_ = 0;

 public:
  void Reset(bool current) noexcept {
    if (framebuffer_ && current) api_.delete_framebuffers(1, &framebuffer_);
    framebuffer_ = 0;
  }

  bool Save(api::resource output, GLint width, GLint height) noexcept {
    if (!framebuffer_) {
      api_.read_dc = gl::Proc<decltype(api_.read_dc)>("wglGetCurrentReadDCARB");
      api_.gen_framebuffers = gl::Proc<decltype(api_.gen_framebuffers)>("glGenFramebuffers");
      api_.delete_framebuffers = gl::Proc<decltype(api_.delete_framebuffers)>("glDeleteFramebuffers");
      api_.bind_framebuffer = gl::Proc<decltype(api_.bind_framebuffer)>("glBindFramebuffer");
      api_.attach_texture = gl::Proc<decltype(api_.attach_texture)>("glFramebufferTexture2D");
      api_.check_framebuffer = gl::Proc<decltype(api_.check_framebuffer)>("glCheckFramebufferStatus");
      api_.blit = gl::Proc<decltype(api_.blit)>("glBlitFramebuffer");
      api_.enable_indexed = gl::Proc<decltype(api_.enable_indexed)>("glEnablei");
      api_.disable_indexed = gl::Proc<decltype(api_.disable_indexed)>("glDisablei");
      if (!api_.gen_framebuffers || !api_.delete_framebuffers || !api_.bind_framebuffer || !api_.attach_texture
          || !api_.check_framebuffer || !api_.blit || !api_.enable_indexed || !api_.disable_indexed) return false;
      api_.gen_framebuffers(1, &framebuffer_);
      if (!framebuffer_) return false;
    }
    if (api_.read_dc && api_.read_dc() != wglGetCurrentDC()) return false;
    GLint read = 0, draw = 0;
    glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &draw);
    api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, framebuffer_);
    api_.attach_texture(gl::DRAW_FRAMEBUFFER, 0x8D00 /* GL_DEPTH_ATTACHMENT */,
                        static_cast<GLenum>(output.handle >> 40), static_cast<GLuint>(output.handle), 0);
    glDrawBuffer(GL_NONE);
    const bool complete = api_.check_framebuffer(gl::DRAW_FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE;
    if (complete) {
      if (read) api_.bind_framebuffer(gl::READ_FRAMEBUFFER, 0);
      const bool scissor = glIsEnabled(GL_SCISSOR_TEST) != 0;
      const bool discard = glIsEnabled(gl::RASTERIZER_DISCARD) != 0;
      if (scissor) api_.disable_indexed(GL_SCISSOR_TEST, 0);
      if (discard) glDisable(gl::RASTERIZER_DISCARD);
      api_.blit(0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
      if (discard) glEnable(gl::RASTERIZER_DISCARD);
      if (scissor) api_.enable_indexed(GL_SCISSOR_TEST, 0);
      if (read) api_.bind_framebuffer(gl::READ_FRAMEBUFFER, read);
    }
    api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, draw);
    return complete;
  }
};

class Storage {
  Snapshot9 dx9_;
  Snapshot10 dx10_;
  api::device* gl_ = nullptr;
  HGLRC context_ = nullptr;
  DefaultDepth window_;
  api::resource image_{};
  api::resource_desc shape_{};
  Microsoft::WRL::ComPtr<IUnknown> borrowed_;

  bool SaveGl(api::command_list* list, const Surface& source) noexcept {
    auto* device = list->get_device();
    const auto current = wglGetCurrentContext();
    if (!current) return false;
    const auto desc = device->get_resource_desc(source.resource);
    if (!desc.texture.levels) return false;
    const auto mip = source.subresource % desc.texture.levels;
    const UINT width = (std::max)(1u, desc.texture.width >> mip), height = (std::max)(1u, desc.texture.height >> mip);
    const auto format = desc.texture.format;
    const ScopedIgnore ignore;
    if (gl_ != device || context_ != current || !image_.handle || shape_.texture.width != width || shape_.texture.height != height
        || shape_.texture.format != format || shape_.texture.samples != desc.texture.samples) {
      ReleaseGl();
      shape_ = {width, height, 1, 1, format, desc.texture.samples, api::memory_heap::gpu_only,
                api::resource_usage::copy_source | api::resource_usage::copy_dest | api::resource_usage::shader_resource};
      if (!device->create_resource(shape_, nullptr, api::resource_usage::copy_dest, &image_)) return false;
      gl_ = device;
      context_ = current;
    }
    if (source.resource.handle >> 40 == 0x8218 /* GL_FRAMEBUFFER_DEFAULT */) {
      return window_.Save(image_, static_cast<GLint>(width), static_cast<GLint>(height));
    }
    // Equal sample counts and extents use the host's CopyImageSubData
    // path, retaining native GL row order and the original storage type.
    list->copy_texture_region(source.resource, source.subresource, nullptr, image_, 0, nullptr);
    return true;
  }

  void ReleaseGl() noexcept {
    const bool current = context_ && context_ == wglGetCurrentContext();
    window_.Reset(current);
    if (current && image_.handle) gl_->destroy_resource(image_);
    image_ = {};
    context_ = nullptr;
    gl_ = nullptr;
  }

 public:
  Storage() = default;
  Storage(const Storage&) = delete;
  Storage& operator=(const Storage&) = delete;
  ~Storage() {
    borrowed_.Reset();
    const ScopedIgnore ignore;
    ReleaseGl();
    dx9_.Reset();
    dx10_.Reset();
  }

  void Borrow(api::command_list* list, const Surface& source) noexcept {
    // D3D destruction notifications can be too late to copy a resource.
    // Holding its COM reference protects a borrowed plane, not its contents.
    const auto api_id = list->get_device()->get_api();
    if (api_id == api::device_api::d3d9 || api_id == api::device_api::d3d10) {
      borrowed_ = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(source.resource.handle));
    }
  }

  void Release() noexcept { borrowed_.Reset(); }

  Surface Save(api::command_list* list, Surface source, bool destroying) noexcept {
    auto* device = list->get_device();
    const auto api_id = device->get_api();
    if (api_id == api::device_api::opengl) {
      if (!SaveGl(list, source)) return {};
      source.resource = image_;
    } else if (destroying) {
      return {};
    } else if (api_id == api::device_api::d3d10) {
      auto* native = reinterpret_cast<ID3D10Device*>(static_cast<uintptr_t>(device->get_native()));
      if (!dx10_.Save(native, source)) return {};
      source.resource = {reinterpret_cast<uintptr_t>(dx10_.Get())};
    } else if (api_id == api::device_api::d3d9) {
      auto* native = reinterpret_cast<IDirect3DDevice9*>(static_cast<uintptr_t>(device->get_native()));
      if (!dx9_.Save(native, source)) return {};
      source.resource = {reinterpret_cast<uintptr_t>(dx9_.Get())};
      source.samples = 1;
    } else {
      return {};
    }
    source.view = {};
    source.subresource = 0;
    return source;
  }
};

// One entry represents all reads of one version of a subresource. An
// intervening write starts a new version even when the allocation survives.
template <class Store>
class Collection {
  struct Entry {
    Store storage;
    Surface source, saved;
    std::optional<bool> reversed;
    uint32_t first = 0, last = 0;
    bool overwritten = false, boundary_only = false;
  };

  std::vector<std::unique_ptr<Entry>> slots_;
  size_t count_ = 0;
  api::command_list* list_ = nullptr;
  Demand demand_;

  void Watch(const Surface& source, uint32_t order, bool boundary, std::optional<bool> reversed = {}) noexcept {
    if (!source || !source.id) return;
    Entry* reusable = nullptr;
    for (size_t i = 0; i < count_; ++i) {
      auto& entry = *slots_[i];
      if (source.id != entry.source.id) continue;
      if (!entry.overwritten) {
        entry.last = order;
        entry.boundary_only &= boundary;
        if (reversed) entry.reversed = reversed;
        return;
      }
      // Only actual reads can select a previous version by pass order.
      // A second write-only segment can reuse the picker's scratch plane.
      if (boundary && entry.boundary_only) reusable = &entry;
    }
    if (!reusable && count_ == slots_.size()) {
      try {
        slots_.push_back(std::make_unique<Entry>());
      } catch (const std::bad_alloc&) {
        return;  // The borrow from the game is still usable until a write.
      }
    }
    auto& entry = reusable ? *reusable : *slots_[count_++];
    entry.boundary_only = boundary;
    entry.source = source;
    entry.saved = {};
    entry.reversed = reversed;
    entry.first = entry.last = order;
    entry.overwritten = false;
    entry.storage.Borrow(list_, source);
  }

  void BeforeWrite(uint64_t id, uint64_t destroyed = 0) noexcept {
    for (size_t i = 0; i < count_; ++i) {
      auto& entry = *slots_[i];
      if (entry.overwritten || (destroyed ? entry.source.resource.handle != destroyed : entry.source.id != id)) continue;
      entry.overwritten = true;
      entry.saved = entry.storage.Save(list_, entry.source, destroyed != 0);
    }
  }

  void Restore(Surface& surface, uint32_t order, std::optional<bool>* reversed = nullptr) const noexcept {
    if (!surface.id) return;
    const Entry* match = nullptr;
    for (size_t i = count_; i; --i) {
      const auto& entry = *slots_[i - 1];
      if (surface.id != entry.source.id) continue;
      // An independent picker can return an allocation without a temporal
      // read order. Restore only its latest version, never a stale success
      // after a later save failed. A matching pass identifies its own read.
      if (!order && !surface && (!match || entry.last > match->last)) match = &entry;
      if (order >= entry.first && order <= entry.last) {
        match = &entry;
        break;
      }
    }
    if (!match || !match->overwritten) return;
    if (!match->saved) {
      surface.resource = {};
      surface.view = {};
      return;
    }
    // A later draw on the same allocation can have a different viewport.
    // Both probes and primary picks need the mapping from the saved read.
    surface = match->source;
    surface.resource = match->saved.resource;
    surface.view = {};
    surface.subresource = 0;
    surface.samples = match->saved.samples;
    if (reversed && match->reversed) *reversed = match->reversed;
  }

 public:
  ~Collection() { Reset(); }

  void Open(api::command_list* list, Demand demand) noexcept {
    if (list != list_ || (!demand.motion && !demand.depth)) Reset();
    const auto old_count = std::exchange(count_, 0);
    for (size_t i = 0; i < old_count; ++i) slots_[i]->storage.Release();
    if (old_count < slots_.size()) slots_.resize(old_count);
    list_ = list;
    demand_ = demand;
  }

  void Reset() noexcept {
    list_ = nullptr;
    count_ = 0;
    demand_ = {};
    slots_.clear();
  }

  void Temporal(const legacy::Draw& draw, const Pass& pass) noexcept {
    if (!list_ || draw.list != list_) return;
    const bool boundary = !draw.direct && !draw.vertices && !draw.compute;
    if (demand_.motion && (pass.motion_stable || pass.stable)) {
      Watch(pass.motion, pass.motion_order ? pass.motion_order : pass.order, boundary);
    }
    if (demand_.depth && (pass.depth_stable || pass.stable)) {
      Watch(pass.depth, pass.depth_order ? pass.depth_order : pass.order, boundary, pass.reversed);
    }
    if (demand_.motion) Watch(pass.alternate_motion.image, pass.alternate_motion.order, boundary);
    if (demand_.depth) {
      Watch(pass.alternate_depth.image, pass.alternate_depth.order, boundary, pass.alternate_depth.reversed);
    }
  }

  void Draw(const legacy::Draw& draw) noexcept {
    if (!count_ || draw.list != list_) return;
    for (const auto& color : draw.colors) {
      // color_mask describes RT0. The binding adapter has already
      // filtered independently disabled targets from the other slots.
      if (color.slot || draw.compute || !draw.mask_known || draw.color_mask) BeforeWrite(color.id);
    }
    if (draw.depth_write) BeforeWrite(draw.depth.id);
  }

  void Clear(const Surface& target) noexcept { BeforeWrite(target.id); }
  void Transfer(const Surface& target) noexcept { BeforeWrite(target.id); }
  void Destroy(api::resource resource) noexcept { BeforeWrite(0, resource.handle); }

  void Close(Pass& pass) noexcept {
    // Only a temporal pass has a shared read order. Independently picked
    // fields may have been sampled by two different passes.
    const auto common = pass.temporal ? pass.order : 0;
    const auto recover = [&](Surface& image, uint32_t& order, bool& linked, bool& stable,
                             Probe& alternate, std::optional<bool>* reversed = nullptr) {
      Restore(image, order ? order : common, reversed);
      Restore(alternate.image, alternate.order, &alternate.reversed);
      if (!image && alternate.image) {
        image = alternate.image;
        order = alternate.order;
        if (reversed) *reversed = alternate.reversed;
        // Keep the surviving field for calibration without claiming it
        // won the output walk or inherited its peer's stable identity.
        linked = stable = false;
        alternate = {};
      }
    };
    if (demand_.motion) {
      recover(pass.motion, pass.motion_order, pass.linked_motion, pass.motion_stable, pass.alternate_motion);
    }
    if (demand_.depth) {
      recover(pass.depth, pass.depth_order, pass.linked_depth, pass.depth_stable, pass.alternate_depth, &pass.reversed);
    }
  }
};

}  // namespace snapshot

using Snapshots = snapshot::Collection<snapshot::Storage>;

}  // namespace renodx::addons::dlss5::bridge::legacy
