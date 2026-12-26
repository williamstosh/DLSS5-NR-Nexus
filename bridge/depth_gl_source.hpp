/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <GL/gl.h>

#include <cstdint>

namespace renodx::addons::dlss5::bridge::depth_gl {

enum class Kind { NONE, DEFAULT_D24S8, RENDERBUFFER_D24S8, TEXTURE_2D_D24S8 };

// A sealed, single-sample device-Z image, valid for this Present only.
// Never store a game GL name in the shared mailbox or retain it for another frame.
struct Source {
  Kind kind = Kind::NONE;
  HGLRC context = nullptr;
  HDC dc = nullptr;
  GLuint framebuffer = 0, object = 0;
  uint32_t width = 0, height = 0;
  uint64_t generation = 0;
  bool reversed = false;
};

}  // namespace renodx::addons::dlss5::bridge::depth_gl
