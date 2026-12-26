/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <GL/gl.h>

#include <bit>
#include <cstdint>

namespace renodx::addons::dlss5::bridge::gl {
inline constexpr GLenum READ_FRAMEBUFFER = 0x8CA8;
inline constexpr GLenum DRAW_FRAMEBUFFER = 0x8CA9;
inline constexpr GLenum READ_FRAMEBUFFER_BINDING = 0x8CAA;
inline constexpr GLenum DRAW_FRAMEBUFFER_BINDING = 0x8CA6;
inline constexpr GLenum COLOR_ATTACHMENT = 0x8CE0;
inline constexpr GLenum FRAMEBUFFER_COMPLETE = 0x8CD5;
inline constexpr GLenum FRAMEBUFFER_SRGB = 0x8DB9;
inline constexpr GLenum RASTERIZER_DISCARD = 0x8C89;
inline constexpr GLenum DEVICE_LUID = 0x9599;
inline constexpr GLenum DEVICE_NODE_MASK = 0x959A;
inline constexpr GLenum DEDICATED_MEMORY_OBJECT = 0x9581;
inline constexpr GLenum D3D12_RESOURCE = 0x958A;
inline constexpr GLenum D3D11_IMAGE = 0x958B;
inline constexpr GLenum D3D12_FENCE = 0x9594;
inline constexpr GLenum FENCE_VALUE = 0x9595;
inline constexpr GLenum LAYOUT_GENERAL = 0x958D;

template <class Function>
inline Function Proc(const char* name) {
  const auto address = wglGetProcAddress(name);
  const auto value = reinterpret_cast<uintptr_t>(address);
  if (value <= 3 || value == UINTPTR_MAX) return nullptr;
  return std::bit_cast<Function>(address);
}

struct Api {
  HDC(WINAPI* read_dc)() = nullptr;
  int(WINAPI* swap_interval)() = nullptr;
  void(APIENTRY* gen_framebuffers)(GLsizei, GLuint*) = nullptr;
  void(APIENTRY* delete_framebuffers)(GLsizei, const GLuint*) = nullptr;
  void(APIENTRY* bind_framebuffer)(GLenum, GLuint) = nullptr;
  void(APIENTRY* attach_texture)(GLenum, GLenum, GLenum, GLuint, GLint) = nullptr;
  GLenum(APIENTRY* check_framebuffer)(GLenum) = nullptr;
  void(APIENTRY* blit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) = nullptr;
  void(APIENTRY* enable_indexed)(GLenum, GLuint) = nullptr;
  void(APIENTRY* disable_indexed)(GLenum, GLuint) = nullptr;
  void(APIENTRY* create_memory)(GLsizei, GLuint*) = nullptr;
  void(APIENTRY* delete_memory)(GLsizei, const GLuint*) = nullptr;
  void(APIENTRY* memory_parameter)(GLuint, GLenum, const GLint*) = nullptr;
  void(APIENTRY* import_memory)(GLuint, uint64_t, GLenum, void*) = nullptr;
  void(APIENTRY* storage)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, uint64_t) = nullptr;
  void(APIENTRY* gen_semaphores)(GLsizei, GLuint*) = nullptr;
  void(APIENTRY* delete_semaphores)(GLsizei, const GLuint*) = nullptr;
  void(APIENTRY* import_semaphore)(GLuint, GLenum, void*) = nullptr;
  void(APIENTRY* semaphore_parameter)(GLuint, GLenum, const uint64_t*) = nullptr;
  void(APIENTRY* get_semaphore_parameter)(GLuint, GLenum, uint64_t*) = nullptr;
  void(APIENTRY* signal)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*) = nullptr;
  GLboolean(APIENTRY* acquire_key)(GLuint, uint64_t, GLuint) = nullptr;
  GLboolean(APIENTRY* release_key)(GLuint, uint64_t) = nullptr;
  HANDLE(WINAPI* open_dx)(void*) = nullptr;
  BOOL(WINAPI* close_dx)(HANDLE) = nullptr;
  HANDLE(WINAPI* register_object)(HANDLE, void*, GLuint, GLenum, GLenum) = nullptr;
  BOOL(WINAPI* unregister_object)(HANDLE, HANDLE) = nullptr;
  BOOL(WINAPI* lock)(HANDLE, GLint, HANDLE*) = nullptr;
  BOOL(WINAPI* unlock)(HANDLE, GLint, HANDLE*) = nullptr;
};
}  // namespace renodx::addons::dlss5::bridge::gl
