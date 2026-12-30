/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// OpenGL binding adapter for MFG Unlocker's mip_bias_policy.h.
// Copyright (c) 2026 Michael Robles, MIT.
#pragma once

#include <utility>
#include <cstring>
#include <memory>
#include <new>

#include "../third_party/mfg-unlocker/source/native/scene_feed/mip_bias_policy.h"
#include "gl_api.hpp"
#include "scene_legacy_draw.hpp"

namespace renodx::addons::dlss5::bridge::legacy::raster {

class GlMaterials {
  static constexpr GLenum SAMPLER = 0x8919, ACTIVE = 0x84E0, UNIT = 0x84C0, UNITS = 0x8B4D;
  static constexpr GLenum WRAP_R = 0x8072, COMPARE = 0x884C, BIAS = 0x8501, MIN_LOD = 0x813A, MAX_LOD = 0x813B;
  static constexpr GLenum ANISOTROPY = 0x84FE, REDUCTION = 0x9366, WEIGHTED = 0x9367, DECODE = 0x8A48;
  static constexpr GLenum EXTENSIONS = 0x821D;

  struct Slot {
    GLuint game = 0, adjusted = 0;
    uint64_t texture = 0;
    bool used = false, listed = false;
  };
  std::unique_ptr<Slot[]> slots_;
  std::unique_ptr<GLuint[]> touched_;
  GLuint count_ = 0;
  HGLRC context_ = nullptr;
  GLint units_ = 0;
  bool anisotropy_ = false, reduction_ = false, decode_ = false;
  void(APIENTRY* active_)(GLenum) = nullptr;
  void(APIENTRY* indexed_)(GLenum, GLuint, GLint*) = nullptr;
  void(APIENTRY* gen_)(GLsizei, GLuint*) = nullptr;
  void(APIENTRY* remove_)(GLsizei, const GLuint*) = nullptr;
  void(APIENTRY* bind_)(GLuint, GLuint) = nullptr;
  GLboolean(APIENTRY* alive_)(GLuint) = nullptr;
  void(APIENTRY* read_)(GLuint, GLenum, GLfloat*) = nullptr;
  void(APIENTRY* write_)(GLuint, GLenum, const GLfloat*) = nullptr;

  bool Load() noexcept {
    const auto current = wglGetCurrentContext();
    if (!current) return false;
    if (current == context_) return static_cast<bool>(slots_);
    if (slots_) return false;
    context_ = current;
    active_ = gl::Proc<decltype(active_)>("glActiveTexture");
    indexed_ = gl::Proc<decltype(indexed_)>("glGetIntegeri_v");
    gen_ = gl::Proc<decltype(gen_)>("glGenSamplers");
    remove_ = gl::Proc<decltype(remove_)>("glDeleteSamplers");
    bind_ = gl::Proc<decltype(bind_)>("glBindSampler");
    alive_ = gl::Proc<decltype(alive_)>("glIsSampler");
    read_ = gl::Proc<decltype(read_)>("glGetSamplerParameterfv");
    write_ = gl::Proc<decltype(write_)>("glSamplerParameterfv");
    const auto string = gl::Proc<const GLubyte*(APIENTRY*)(GLenum, GLuint)>("glGetStringi");
    if (!active_ || !indexed_ || !gen_ || !remove_ || !bind_ || !alive_ || !read_ || !write_ || !string) return false;
    glGetIntegerv(UNITS, &units_);
    GLint count = 0;
    glGetIntegerv(EXTENSIONS, &count);
    anisotropy_ = reduction_ = decode_ = false;
    for (GLint i = 0; i < count; ++i) {
      const char* extension = reinterpret_cast<const char*>(string(GL_EXTENSIONS, i));
      if (!extension) continue;
      anisotropy_ |= !std::strcmp(extension, "GL_EXT_texture_filter_anisotropic")
          || !std::strcmp(extension, "GL_ARB_texture_filter_anisotropic");
      reduction_ |= !std::strcmp(extension, "GL_ARB_texture_filter_minmax")
          || !std::strcmp(extension, "GL_EXT_texture_filter_minmax");
      decode_ |= !std::strcmp(extension, "GL_EXT_texture_sRGB_decode");
    }
    if (units_ > 0) {
      touched_.reset(new (std::nothrow) GLuint[units_]);
      if (touched_) slots_.reset(new (std::nothrow) Slot[units_]);
    }
    return static_cast<bool>(slots_);
  }

  GLuint Binding(GLuint unit) const noexcept {
    GLint bound = 0;
    indexed_(SAMPLER, unit, &bound);
    return static_cast<GLuint>(bound);
  }

  void Release(GLuint unit, Slot& slot) const noexcept {
    if (slot.texture && Binding(unit) == slot.adjusted) {
      // The application may already have rebound or deleted its sampler.
      bind_(unit, slot.game && alive_(slot.game) ? slot.game : 0);
    }
    slot.texture = 0;
  }

  bool Prepare(Slot& slot, int32_t bias) const noexcept {
    namespace mip = ::scene_feed::mip_bias;
    const auto read = [&](GLenum key, float* value) {
      if (slot.game) read_(slot.game, key, value);
      else glGetTexParameterfv(GL_TEXTURE_2D, key, value);
    };
    const auto value = [&](GLenum key) {
      float result = 0.f;
      read(key, &result);
      return result;
    };
    const auto minify = value(GL_TEXTURE_MIN_FILTER);
    if ((minify != GL_LINEAR_MIPMAP_LINEAR && minify != GL_LINEAR_MIPMAP_NEAREST) || value(COMPARE) != GL_NONE
        || (reduction_ && value(REDUCTION) != WEIGHTED)) return false;
    const auto u = value(GL_TEXTURE_WRAP_S), v = value(GL_TEXTURE_WRAP_T), w = value(WRAP_R);
    const auto lod = value(BIAS), low = value(MIN_LOD), high = value(MAX_LOD);
    // Both mipmapped filters above minify linearly. Let the common
    // material policy decide repeat addressing and the LOD range.
    if (mip::Classify({uint32_t(api::filter_mode::min_mag_mip_linear), Address(u), Address(v), Address(w),
                       0, lod, low, high}) != mip::Verdict::eBias) return false;
    if (!slot.adjusted) gen_(1, &slot.adjusted);
    if (!slot.adjusted) return false;
    const auto set = [&](GLenum name, float parameter) { write_(slot.adjusted, name, &parameter); };
    set(GL_TEXTURE_MIN_FILTER, minify);
    set(GL_TEXTURE_MAG_FILTER, value(GL_TEXTURE_MAG_FILTER));
    set(GL_TEXTURE_WRAP_S, u);
    set(GL_TEXTURE_WRAP_T, v);
    set(WRAP_R, w);
    set(MIN_LOD, low);
    set(MAX_LOD, high);
    set(BIAS, mip::Biased(lod, bias));
    if (anisotropy_) set(ANISOTROPY, value(ANISOTROPY));
    if (decode_) set(DECODE, value(DECODE));
    if (Address(u) == 4 || Address(v) == 4) {
      float border[4]{};
      read(GL_TEXTURE_BORDER_COLOR, border);
      write_(slot.adjusted, GL_TEXTURE_BORDER_COLOR, border);
    }
    return true;
  }

 public:
  static uint32_t Address(float mode) noexcept {
    using Mode = api::texture_address_mode;
    if (mode == GL_REPEAT) return uint32_t(Mode::wrap);
    if (mode == 0x8370) return uint32_t(Mode::mirror);
    if (mode == 0x812F) return uint32_t(Mode::clamp);
    if (mode == 0x812D) return uint32_t(Mode::border);
    if (mode == 0x8743) return uint32_t(Mode::mirror_once);
    return 0;
  }

  // Override the binding, never the game's (possibly shared) texture or
  // sampler object. Do not replay draws, including GL multi-draw batches.
  void Bind(const Draw& draw, int32_t bias) noexcept {
    if (!bias || !Load()) return;
    GLint saved = 0;
    for (const auto& image : draw.materials) {
      if (!image || image.slot >= static_cast<uint32_t>(units_)) continue;
      const auto unit = image.slot;
      auto& slot = slots_[unit];
      const auto bound = Binding(unit);
      if (slot.texture && slot.adjusted == bound && slot.texture == image.view.handle) {
        slot.used = true;
        continue;
      }
      if (slot.texture) Release(unit, slot);
      slot.game = Binding(unit);
      // ReShade 6.9 multibind on pre-4.5 GL reports GL_TEXTURE
      // without a target. Check its 2D binding before adjusting it.
      if (!slot.game || image.view.handle >> 40 == GL_TEXTURE) {
        if (!saved) glGetIntegerv(ACTIVE, &saved);
        active_(UNIT + unit);
        GLint texture = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        if (!texture || static_cast<GLuint>(texture) != static_cast<GLuint>(image.view.handle)) continue;
      }
      if (!Prepare(slot, bias)) continue;
      if (!slot.listed) touched_[count_++] = unit;
      slot.listed = true;
      slot.texture = image.view.handle;
      slot.used = true;
      bind_(unit, slot.adjusted);
    }
    if (saved) active_(saved);
    GLuint remaining = 0;
    for (GLuint i = 0; i < count_; ++i) {
      const auto unit = touched_[i];
      auto& slot = slots_[unit];
      slot.listed = std::exchange(slot.used, false);
      if (slot.listed) touched_[remaining++] = unit;
      else if (slot.texture) Release(unit, slot);
    }
    count_ = remaining;
  }

  void Restore(bool retiring) noexcept {
    if (!slots_ || wglGetCurrentContext() != context_) return;
    const ScopedIgnore ignore;
    while (count_) {
      const auto unit = touched_[--count_];
      auto& slot = slots_[unit];
      if (slot.texture) Release(unit, slot);
      slot.listed = slot.used = false;
    }
    if (retiring) {
      for (GLint unit = 0; unit < units_; ++unit) {
        if (slots_[unit].adjusted) remove_(1, &slots_[unit].adjusted);
      }
      touched_.reset();
      slots_.reset();
      context_ = nullptr;
    }
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy::raster
