/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <GL/gl.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

#include "../temporal/scene_depth_direction.hpp"
#include "gl_api.hpp"
#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge::legacy::gl_scene {

inline bool ClipControl() noexcept {
  GLint major = 0, minor = 0;
  glGetIntegerv(0x821B /* GL_MAJOR_VERSION */, &major);
  glGetIntegerv(0x821C /* GL_MINOR_VERSION */, &minor);
  if (major > 4 || (major == 4 && minor >= 5)) return true;
  const auto extension = gl::Proc<const GLubyte*(APIENTRY*)(GLenum, GLuint)>("glGetStringi");
  if (!extension) return false;
  GLint count = 0;
  glGetIntegerv(0x821D /* GL_NUM_EXTENSIONS */, &count);
  for (GLint i = 0; i < count; ++i) {
    const auto* name = reinterpret_cast<const char*>(extension(GL_EXTENSIONS, i));
    if (name && !std::strcmp(name, "GL_ARB_clip_control")) return true;
  }
  return false;
}

// Called at the camera-bearing draw. Present may already use a different
// viewport, depth range and projection for the interface.
template <class Clip>
inline Clip ReadClip() noexcept {
  const auto current = wglGetCurrentContext();
  if (!current) return {};
  thread_local HGLRC context = nullptr;
  thread_local bool control = false;
  if (context != current) {
    control = ClipControl();
    context = current;
  }
  GLint origin = 0, mode = 0;
  if (control) {
    glGetIntegerv(0x935C /* GL_CLIP_ORIGIN */, &origin);
    glGetIntegerv(0x935D /* GL_CLIP_DEPTH_MODE */, &mode);
  }
  GLfloat range[2]{};
  glGetFloatv(GL_DEPTH_RANGE, range);
  return {.upper_left = origin == 0x8CA2, .zero_to_one = mode == 0x935F,
          .min_depth = range[0], .max_depth = range[1]};
}

constexpr GLenum InternalFormat(DXGI_FORMAT format) noexcept {
  switch (format) {
    case DXGI_FORMAT_R16G16_FLOAT: return 0x822F;          // GL_RG16F
    case DXGI_FORMAT_R32G32_FLOAT: return 0x8230;          // GL_RG32F
    case DXGI_FORMAT_R16G16_UNORM: return 0x822C;          // GL_RG16
    case DXGI_FORMAT_R16G16_SNORM: return 0x8F99;          // GL_RG16_SNORM
    case DXGI_FORMAT_R16G16B16A16_UNORM: return GL_RGBA16;
    case DXGI_FORMAT_R16G16B16A16_SNORM: return 0x8F9B;    // GL_RGBA16_SNORM
    case DXGI_FORMAT_R16_FLOAT: return 0x822D;             // GL_R16F
    case DXGI_FORMAT_R32_FLOAT: return 0x822E;             // GL_R32F
    default: return 0;
  }
}

inline constexpr GLenum RENDERBUFFER = 0x8D41, TEXTURE_2D_MS = 0x9100;

constexpr GLenum Target(const Image& image) noexcept {
  return static_cast<GLenum>(image.handle >> 40);
}

constexpr GLint Bottom(const Image& image) noexcept {
  const auto rows = image.y + image.height;
  return image.storage_height > rows ? static_cast<GLint>(image.storage_height - rows) : 0;
}

constexpr bool Attachable(const Image& image) noexcept {
  if (!image.width || !image.height || !static_cast<GLuint>(image.handle)) return false;
  switch (Target(image)) {
    case GL_TEXTURE_2D: return image.samples <= 1;
    case TEXTURE_2D_MS:
    case RENDERBUFFER: return !image.subresource;
    default: return false;
  }
}

constexpr bool RawReversed(const Image& depth) noexcept {
  return scene_depth::RawInverted(depth.reversed_known ? std::optional{depth.reversed} : std::nullopt);
}

// A read FBO belongs to this HGLRC. Never leave a borrowed game object
// attached after capture, even on an incomplete framebuffer.
class Reader {
 public:
  void Release(const gl::Api& api) noexcept {
    if (framebuffer_) api.delete_framebuffers(1, &framebuffer_);
    *this = {};
  }

  template <class Copy>
  bool Read(const gl::Api& api, const Image& image, GLenum point, Copy copy) noexcept {
    if (!Attachable(image)) return false;
    const auto target = Target(image);
    const auto object = static_cast<GLuint>(image.handle);
    if (target == RENDERBUFFER) {
      if (!attach_) attach_ = gl::Proc<decltype(attach_)>("glFramebufferRenderbuffer");
      if (!is_buffer_) is_buffer_ = gl::Proc<decltype(is_buffer_)>("glIsRenderbuffer");
      if (!attach_ || !is_buffer_ || !is_buffer_(object)) return false;
    } else if (!glIsTexture(object)) {
      return false;
    }
    if (!framebuffer_) api.gen_framebuffers(1, &framebuffer_);
    if (!framebuffer_) return false;
    GLint previous = 0;
    glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &previous);
    api.bind_framebuffer(gl::READ_FRAMEBUFFER, framebuffer_);
    if (target == RENDERBUFFER) {
      attach_(gl::READ_FRAMEBUFFER, point, target, object);
    } else {
      api.attach_texture(gl::READ_FRAMEBUFFER, point, target, object, static_cast<GLint>(image.subresource));
    }
    glReadBuffer(point == gl::COLOR_ATTACHMENT ? point : GL_NONE);
    const bool complete = api.check_framebuffer(gl::READ_FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE;
    if (complete) copy();
    api.attach_texture(gl::READ_FRAMEBUFFER, point, GL_TEXTURE_2D, 0, 0);
    api.bind_framebuffer(gl::READ_FRAMEBUFFER, previous);
    return complete;
  }

 private:
  GLuint framebuffer_ = 0;
  void(APIENTRY* attach_)(GLenum, GLenum, GLenum, GLuint) = nullptr;
  GLboolean(APIENTRY* is_buffer_)(GLuint) = nullptr;
};

}  // namespace renodx::addons::dlss5::bridge::legacy::gl_scene
