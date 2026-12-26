/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <GL/gl.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <string_view>
#include <utility>

#include "capture.hpp"

namespace renodx::addons::dlss5::bridge {

namespace gl {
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
}  // namespace gl

// The owning swap chain calls Reset with its context current before WGL destroys it.
// No GL names, extension pointers or interop locks are valid in an unrelated context.
class GlSource {
 public:
  enum class Policy { AUTOMATIC, DX11_RELAY, KEYED_RELAY };
  enum class Route { NONE, EXTERNAL_D3D12, NV_D3D11, KEYED_D3D11 };

  GlSource() = default;
  explicit GlSource(Policy policy) : policy_(policy) {}
  GlSource(const GlSource&) = delete;
  GlSource& operator=(const GlSource&) = delete;
  ~GlSource() { Reset(); }

  Route GetRoute() const { return route_; }
  uint64_t ReleaseDisagreements() const { return release_disagreements_; }
  DWORD PixelFlags() const { return pixel_flags_; }
  int SwapInterval() const { return api_.swap_interval ? api_.swap_interval() : 1; }

  void Reset() {
    if (!context_) return;
    if (wglGetCurrentContext() == context_) {
      ReleaseTargets();
      if (interop_device_) {
        api_.close_dx(interop_device_);
      }
    }
    targets_ = {};
    interop_device_ = nullptr;
    immediate_.Reset();
    device11_.Reset();
    device12_.Reset();
    adapter_.Reset();
    context_ = nullptr;
    api_ = {};
    pixel_flags_ = 0;
    route_ = Route::NONE;
    width_ = height_ = 0;
    generation_ = 0;
    retired_qpc_ = 0;
    release_disagreements_ = 0;
  }

  template <class Sink>
  bool Present(uint32_t width, uint32_t height, Sink* sink) {
    const auto context = wglGetCurrentContext();
    const auto dc = wglGetCurrentDC();
    if (sink == nullptr || !context || !dc || (context_ && context_ != context)
        || width == 0 || height == 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) return false;
    if (!context_) {
      context_ = context;
      const auto version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
      if (version == nullptr || version[0] < '2' || version[0] > '9' || version[1] != '.') return false;
      const auto get_string = gl::Proc<const GLubyte*(APIENTRY*)(GLenum, GLuint)>("glGetStringi");
      const auto has_token = [](const char* names, std::string_view token) {
        if (names == nullptr) return false;
        std::string_view list(names);
        while (!list.empty()) {
          const auto end = list.find(' ');
          if (list.substr(0, end) == token) return true;
          if (end == list.npos) break;
          list.remove_prefix(end + 1);
        }
        return false;
      };
      const auto has_extension = [&](std::string_view name) {
        if (version[0] < '3') {
          return has_token(reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS)), name);
        }
        if (!get_string) return false;
        GLint count = 0;
        glGetIntegerv(0x821D /* GL_NUM_EXTENSIONS */, &count);
        for (GLint i = 0; i < count; ++i) {
          const auto entry = reinterpret_cast<const char*>(get_string(GL_EXTENSIONS, i));
          if (entry && entry == name) return true;
        }
        return false;
      };
      if (version[0] < '3' && !has_extension("GL_ARB_framebuffer_object")) return false;
      srgb_ = version[0] >= '3' || has_extension("GL_ARB_framebuffer_sRGB") || has_extension("GL_EXT_framebuffer_sRGB");
      rasterizer_discard_ = version[0] >= '3' || has_extension("GL_EXT_transform_feedback")
                         || has_extension("GL_NV_transform_feedback");
      if (version[0] > '4' || (version[0] == '4' && version[2] >= '1') || has_extension("GL_ARB_viewport_array")) {
        api_.enable_indexed = gl::Proc<decltype(api_.enable_indexed)>("glEnablei");
        api_.disable_indexed = gl::Proc<decltype(api_.disable_indexed)>("glDisablei");
        if (!api_.enable_indexed || !api_.disable_indexed) return false;
      }
      api_.gen_framebuffers = gl::Proc<decltype(api_.gen_framebuffers)>("glGenFramebuffers");
      api_.delete_framebuffers = gl::Proc<decltype(api_.delete_framebuffers)>("glDeleteFramebuffers");
      api_.bind_framebuffer = gl::Proc<decltype(api_.bind_framebuffer)>("glBindFramebuffer");
      api_.attach_texture = gl::Proc<decltype(api_.attach_texture)>("glFramebufferTexture2D");
      api_.check_framebuffer = gl::Proc<decltype(api_.check_framebuffer)>("glCheckFramebufferStatus");
      api_.blit = gl::Proc<decltype(api_.blit)>("glBlitFramebuffer");
      if (!api_.gen_framebuffers || !api_.delete_framebuffers || !api_.bind_framebuffer || !api_.attach_texture
          || !api_.check_framebuffer || !api_.blit) return false;

      PIXELFORMATDESCRIPTOR pixel{};
      if (!DescribePixelFormat(dc, GetPixelFormat(dc), sizeof(pixel), &pixel)
          || (pixel.dwFlags & PFD_STEREO) != 0 || pixel.iPixelType != PFD_TYPE_RGBA) return false;
      read_buffer_ = ((pixel.dwFlags & PFD_DOUBLEBUFFER) != 0 ? GL_BACK : GL_FRONT);
      pixel_flags_ = pixel.dwFlags;
      if (pixel.cRedBits == 8 && pixel.cGreenBits == 8 && pixel.cBlueBits == 8) {
        format_ = DXGI_FORMAT_R8G8B8A8_UNORM;
        internal_format_ = GL_RGBA8;
      } else if (pixel.cRedBits == 10 && pixel.cGreenBits == 10 && pixel.cBlueBits == 10) {
        format_ = DXGI_FORMAT_R10G10B10A2_UNORM;
        internal_format_ = GL_RGB10_A2;
      } else if (pixel.cRedBits == 16 && pixel.cGreenBits == 16 && pixel.cBlueBits == 16) {
        const auto get_pixel = gl::Proc<BOOL(WINAPI*)(HDC, int, int, UINT, const int*, int*)>("wglGetPixelFormatAttribivARB");
        const int attribute = 0x2013;  // WGL_PIXEL_TYPE_ARB
        int type = 0;
        if (!get_pixel || !get_pixel(dc, GetPixelFormat(dc), 0, 1, &attribute, &type)
            || type != 0x21A0 /* WGL_TYPE_RGBA_FLOAT_ARB */) return false;
        format_ = DXGI_FORMAT_R16G16B16A16_FLOAT;
        internal_format_ = 0x881A;  // GL_RGBA16F
      } else {
        return false;
      }

      Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
      if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
      const bool memory = has_extension("GL_EXT_memory_object_win32") && has_extension("GL_EXT_memory_object");
      const bool semaphore = has_extension("GL_EXT_semaphore_win32") && has_extension("GL_EXT_semaphore");
      if (memory || semaphore) {
        const auto get_bytes = gl::Proc<void(APIENTRY*)(GLenum, GLubyte*)>("glGetUnsignedBytevEXT");
        if (!get_bytes) return false;
        LUID luid{};
        get_bytes(gl::DEVICE_LUID, reinterpret_cast<GLubyte*>(&luid));
        GLint nodes = 0;
        glGetIntegerv(gl::DEVICE_NODE_MASK, &nodes);
        if (nodes != 1 || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter_)))) return false;
      }
      if (memory) {
        api_.create_memory = gl::Proc<decltype(api_.create_memory)>("glCreateMemoryObjectsEXT");
        api_.delete_memory = gl::Proc<decltype(api_.delete_memory)>("glDeleteMemoryObjectsEXT");
        api_.memory_parameter = gl::Proc<decltype(api_.memory_parameter)>("glMemoryObjectParameterivEXT");
        api_.import_memory = gl::Proc<decltype(api_.import_memory)>("glImportMemoryWin32HandleEXT");
        api_.storage = gl::Proc<decltype(api_.storage)>("glTexStorageMem2DEXT");
      }
      const bool import = api_.create_memory && api_.delete_memory && api_.memory_parameter && api_.import_memory && api_.storage;
      if (import && has_extension("GL_EXT_win32_keyed_mutex")) {
        api_.acquire_key = gl::Proc<decltype(api_.acquire_key)>("glAcquireKeyedMutexWin32EXT");
        api_.release_key = gl::Proc<decltype(api_.release_key)>("glReleaseKeyedMutexWin32EXT");
      }
      if (policy_ == Policy::AUTOMATIC && import && semaphore) {
        api_.gen_semaphores = gl::Proc<decltype(api_.gen_semaphores)>("glGenSemaphoresEXT");
        api_.delete_semaphores = gl::Proc<decltype(api_.delete_semaphores)>("glDeleteSemaphoresEXT");
        api_.import_semaphore = gl::Proc<decltype(api_.import_semaphore)>("glImportSemaphoreWin32HandleEXT");
        api_.semaphore_parameter = gl::Proc<decltype(api_.semaphore_parameter)>("glSemaphoreParameterui64vEXT");
        api_.get_semaphore_parameter = gl::Proc<decltype(api_.get_semaphore_parameter)>("glGetSemaphoreParameterui64vEXT");
        api_.signal = gl::Proc<decltype(api_.signal)>("glSignalSemaphoreEXT");
        if (api_.gen_semaphores && api_.delete_semaphores && api_.import_semaphore && api_.semaphore_parameter
            && api_.get_semaphore_parameter && api_.signal
            && SUCCEEDED(D3D12CreateDevice(adapter_.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device12_)))) {
          route_ = Route::EXTERNAL_D3D12;
        }
      }
      const auto extensions = gl::Proc<const char*(WINAPI*)(HDC)>("wglGetExtensionsStringARB");
      if (extensions && has_token(extensions(dc), "WGL_EXT_swap_control")) {
        api_.swap_interval = gl::Proc<decltype(api_.swap_interval)>("wglGetSwapIntervalEXT");
      }
      if (extensions && has_token(extensions(dc), "WGL_ARB_make_current_read")) {
        api_.read_dc = gl::Proc<decltype(api_.read_dc)>("wglGetCurrentReadDCARB");
      }
      if (extensions && has_token(extensions(dc), "WGL_NV_DX_interop2")) {
        api_.open_dx = gl::Proc<decltype(api_.open_dx)>("wglDXOpenDeviceNV");
        api_.close_dx = gl::Proc<decltype(api_.close_dx)>("wglDXCloseDeviceNV");
        api_.register_object = gl::Proc<decltype(api_.register_object)>("wglDXRegisterObjectNV");
        api_.unregister_object = gl::Proc<decltype(api_.unregister_object)>("wglDXUnregisterObjectNV");
        api_.lock = gl::Proc<decltype(api_.lock)>("wglDXLockObjectsNV");
        api_.unlock = gl::Proc<decltype(api_.unlock)>("wglDXUnlockObjectsNV");
      }
    }
    if (api_.read_dc && api_.read_dc() != dc) return false;
    if (width_ != width || height_ != height) {
      ReleaseTargets();
      width_ = width;
      height_ = height;
    }
    const auto import_texture = [&](Target* target, GLenum type, HANDLE handle) {
      const GLint dedicated = GL_TRUE;
      api_.create_memory(1, &target->memory);
      if (!target->memory) return false;
      api_.memory_parameter(target->memory, gl::DEDICATED_MEMORY_OBJECT, &dedicated);
      // Win32 retains caller ownership. Resource imports ignore the byte
      // count, and older drivers specifically require zero.
      api_.import_memory(target->memory, 0, type, handle);
      GLint binding = 0;
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
      glGenTextures(1, &target->texture);
      if (!target->texture) return false;
      glBindTexture(GL_TEXTURE_2D, target->texture);
      api_.storage(GL_TEXTURE_2D, 1, internal_format_, width, height, target->memory, 0);
      GLint actual = 0;
      glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &actual);
      glBindTexture(GL_TEXTURE_2D, binding);
      return actual == static_cast<GLint>(width);
    };

    // Use the default framebuffer regardless of the game's current read FBO. The
    // read selector belongs to that framebuffer, not to the global binding.
    const auto blit = [&](Target* target) {
      GLint draw = 0;
      glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &draw);
      if (target->framebuffer == 0) {
        api_.gen_framebuffers(1, &target->framebuffer);
        if (target->framebuffer == 0) return false;
        api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, target->framebuffer);
        api_.attach_texture(gl::DRAW_FRAMEBUFFER, gl::COLOR_ATTACHMENT, GL_TEXTURE_2D, target->texture, 0);
        if (api_.check_framebuffer(gl::DRAW_FRAMEBUFFER) != gl::FRAMEBUFFER_COMPLETE) {
          api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, draw);
          return false;
        }
      } else {
        api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, target->framebuffer);
      }
      GLint read = 0;
      glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &read);
      if (read != 0) {
        api_.bind_framebuffer(gl::READ_FRAMEBUFFER, 0);
      }
      GLint selector = 0;
      glGetIntegerv(GL_READ_BUFFER, &selector);
      if (static_cast<GLenum>(selector) != read_buffer_) {
        glReadBuffer(read_buffer_);
      }
      const bool scissor = glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE;
      const bool srgb = srgb_ && glIsEnabled(gl::FRAMEBUFFER_SRGB) == GL_TRUE;
      const bool discard = rasterizer_discard_ && glIsEnabled(gl::RASTERIZER_DISCARD) == GL_TRUE;
      if (scissor) {
        if (api_.disable_indexed) {
          api_.disable_indexed(GL_SCISSOR_TEST, 0);
        } else {
          glDisable(GL_SCISSOR_TEST);
        }
      }
      if (srgb) {
        glDisable(gl::FRAMEBUFFER_SRGB);
      }
      // A game can leave discard enabled after transform feedback. Some
      // drivers then silently skip the framebuffer blit, leaving stale color.
      if (discard) glDisable(gl::RASTERIZER_DISCARD);
      // Preserve the original code values; reverse the rows exactly once for DXGI.
      api_.blit(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      if (discard) glEnable(gl::RASTERIZER_DISCARD);
      if (srgb) {
        glEnable(gl::FRAMEBUFFER_SRGB);
      }
      if (scissor) {
        if (api_.enable_indexed) {
          api_.enable_indexed(GL_SCISSOR_TEST, 0);
        } else {
          glEnable(GL_SCISSOR_TEST);
        }
      }
      if (static_cast<GLenum>(selector) != read_buffer_) {
        glReadBuffer(selector);
      }
      if (read != 0) {
        api_.bind_framebuffer(gl::READ_FRAMEBUFFER, read);
      }
      api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, draw);
      return true;
    };

    if (route_ == Route::EXTERNAL_D3D12) {
      CaptureSlot slot{};
      if (!sink->Acquire12(device12_.Get(), width, height, format_, &slot)) return false;
      if (slot.index >= targets_.size() || !slot.texture_handle || !slot.ready_handle || !slot.value) {
        sink->Cancel12(slot);
        return false;
      }
      if (generation_ != slot.generation) {
        ReleaseTargets();
        generation_ = slot.generation;
      }
      auto& target = targets_[slot.index];
      if (!target.texture) {
        api_.gen_semaphores(1, &target.semaphore);
        uint64_t actual = 0;
        if (target.semaphore && import_texture(&target, gl::D3D12_RESOURCE, slot.texture_handle)) {
          api_.import_semaphore(target.semaphore, gl::D3D12_FENCE, slot.ready_handle);
          api_.semaphore_parameter(target.semaphore, gl::FENCE_VALUE, &slot.value);
          api_.get_semaphore_parameter(target.semaphore, gl::FENCE_VALUE, &actual);
        }
        target.failed = actual != slot.value;
      } else {
        api_.semaphore_parameter(target.semaphore, gl::FENCE_VALUE, &slot.value);
      }
      if (!target.failed && blit(&target)) {
        api_.signal(target.semaphore, 0, nullptr, 1, &target.texture, &gl::LAYOUT_GENERAL);
        glFlush();
        return sink->Publish12(slot);
      }
      sink->Cancel12(slot);
      ReleaseTargets();
      device12_.Reset();
      route_ = Route::NONE;
    }

    if constexpr (requires { sink->Submit11(immediate_.Get(), static_cast<ID3D11Texture2D*>(nullptr)); }) {
      if (route_ == Route::NONE) {
        const bool nv = policy_ != Policy::KEYED_RELAY && api_.open_dx && api_.close_dx && api_.register_object
                        && api_.unregister_object && api_.lock && api_.unlock;
        const bool keyed = policy_ != Policy::DX11_RELAY && api_.acquire_key && api_.release_key;
        if (!keyed && !nv) return false;
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        if (!adapter_ && FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
        // Older WGL contexts may not expose an LUID. DX interop must actually
        // open the adapter; do not route through the desktop's default device.
        for (UINT index = 0; ; ++index) {
          auto adapter = adapter_;
          if (!adapter && FAILED(factory->EnumAdapters1(index, &adapter))) break;
          DXGI_ADAPTER_DESC1 desc{};
          if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
              && SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                  D3D11_SDK_VERSION, &device11_, nullptr, &immediate_))) {
            if (keyed) {
              route_ = Route::KEYED_D3D11;
              break;
            }
            interop_device_ = api_.open_dx(device11_.Get());
            if (interop_device_) {
              route_ = Route::NV_D3D11;
              break;
            }
          }
          if (adapter_) break;
        }
        if (route_ == Route::NONE) {
          api_.open_dx = nullptr;
          api_.acquire_key = nullptr;
          return false;
        }
      }
      const bool keyed = route_ == Route::KEYED_D3D11;
      for (auto& target : targets_) {
        if (target.failed || target.pending_qpc) continue;
        if (target.copy_fence) {
          const auto completed = target.copy_fence->GetCompletedValue();
          if (completed == UINT64_MAX) {
            Reset();
            return false;
          }
          if (completed < target.copy_value) continue;
          target.copy_fence.Reset();
        } else if (target.copy_done) {
          const auto result = immediate_->GetData(target.copy_done.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
          if (result == S_FALSE) continue;
          if (FAILED(result)) {
            Reset();
            return false;
          }
        }
        if (!target.color) {
          const D3D11_TEXTURE2D_DESC desc{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
              .Format = format_, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
              .MiscFlags = (keyed ? D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : 0u)};
          if (FAILED(device11_->CreateTexture2D(&desc, nullptr, &target.color))) {
            target.failed = true;
            return false;
          }
          if (keyed) {
            Microsoft::WRL::ComPtr<IDXGIResource1> resource;
            HANDLE handle = nullptr;
            if (FAILED(target.color.As(&resource)) || FAILED(target.color.As(&target.mutex))
                || FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                    nullptr, &handle))) {
              target.failed = true;
              break;
            }
            target.failed = !import_texture(&target, gl::D3D11_IMAGE, handle);
            CloseHandle(handle);
            if (target.failed) break;
          } else {
            glGenTextures(1, &target.texture);
            target.object = api_.register_object(interop_device_, target.color.Get(), target.texture, GL_TEXTURE_2D,
                2 /* WGL_ACCESS_WRITE_DISCARD_NV */);
            if (!target.object) {
              target.failed = true;
              return false;
            }
          }
        }
        if (keyed) {
          if (!api_.acquire_key(target.memory, 0, 0)) continue;
          LARGE_INTEGER timestamp{};
          QueryPerformanceCounter(&timestamp);
          const bool copied = blit(&target);
          target.released = api_.release_key(target.memory, static_cast<uint64_t>(timestamp.QuadPart)) == GL_TRUE;
          if (!copied) {
            target.failed = true;
            break;
          }
          glFlush();
          target.pending_qpc = timestamp.QuadPart;
          break;
        }
        if (!api_.lock(interop_device_, 1, &target.object)) return false;
        const bool copied = blit(&target);
        if (!api_.unlock(interop_device_, 1, &target.object) || !copied) {
          target.failed = true;
          return false;
        }
        if (!sink->Submit11(immediate_.Get(), target.color.Get())) return false;
        if constexpr (requires { sink->LastSignal11(target.copy_fence.GetAddressOf(), &target.copy_value); }) {
          if (sink->LastSignal11(target.copy_fence.GetAddressOf(), &target.copy_value) && target.copy_fence) return true;
          target.copy_fence.Reset();
        }
        const D3D11_QUERY_DESC query{.Query = D3D11_QUERY_EVENT};
        if (!target.copy_done && FAILED(device11_->CreateQuery(&query, &target.copy_done))) {
          target.failed = true;
          return true;  // Already submitted. Retire this target if its reuse cannot be proven.
        }
        immediate_->End(target.copy_done.Get());
        immediate_->Flush();
        return true;
      }
      // Timed-out reads keep their original frame identity. Never wait for GL
      // or send an older frame after a newer capture has already been retired.
      struct ReadLease {
        Target* target = nullptr;
        ~ReadLease() {
          if (!target) return;
          target->pending_qpc = 0;
          target->failed = target->mutex->ReleaseSync(0) != S_OK;
        }
      } latest;
      for (auto& target : targets_) {
        if (!target.pending_qpc) continue;
        // Some 32-bit GL drivers return FALSE even after D3D11 can acquire the
        // exact key. A fresh nonzero key prevents a previous release from
        // satisfying this transfer. Only S_OK grants the read lease.
        const auto result = target.mutex->AcquireSync(static_cast<uint64_t>(target.pending_qpc), 0);
        if (result == WAIT_TIMEOUT && target.released) continue;
        if (result != S_OK) {
          target.failed = true;
          target.pending_qpc = 0;
          continue;
        }
        if (!target.released) {
          ++release_disagreements_;
        }
        ReadLease acquired{&target};
        if (target.pending_qpc > retired_qpc_) {
          std::swap(latest.target, acquired.target);
          retired_qpc_ = target.pending_qpc;
        }
      }
      if (!latest.target) {
        if (keyed && policy_ == Policy::AUTOMATIC
            && std::all_of(targets_.begin(), targets_.end(), [](const auto& target) { return target.failed; })) {
          ReleaseTargets();
          immediate_.Reset();
          device11_.Reset();
          api_.acquire_key = nullptr;
          route_ = Route::NONE;
        }
        return false;
      }
      return sink->Submit11(immediate_.Get(), latest.target->color.Get(), latest.target->pending_qpc);
    } else {
      return false;
    }
  }

 private:
  struct Target {
    GLuint framebuffer = 0;
    GLuint texture = 0;
    GLuint memory = 0;
    GLuint semaphore = 0;
    HANDLE object = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    int64_t pending_qpc = 0;
    bool released = false;
    Microsoft::WRL::ComPtr<ID3D11Fence> copy_fence;
    uint64_t copy_value = 0;
    Microsoft::WRL::ComPtr<ID3D11Query> copy_done;
    bool failed = false;
  };

  void ReleaseTargets() {
    for (auto& target : targets_) {
      if (target.framebuffer) {
        api_.delete_framebuffers(1, &target.framebuffer);
      }
      if (target.object) {
        api_.unregister_object(interop_device_, target.object);
      }
      if (target.texture) {
        glDeleteTextures(1, &target.texture);
      }
      if (target.memory) {
        api_.delete_memory(1, &target.memory);
      }
      if (target.semaphore) {
        api_.delete_semaphores(1, &target.semaphore);
      }
      target = {};
    }
  }

  Policy policy_ = Policy::AUTOMATIC;
  HGLRC context_ = nullptr;
  gl::Api api_;
  Route route_ = Route::NONE;
  bool srgb_ = false;
  bool rasterizer_discard_ = false;
  GLenum read_buffer_ = GL_BACK;
  DWORD pixel_flags_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  GLenum internal_format_ = GL_RGBA8;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint64_t generation_ = 0;
  int64_t retired_qpc_ = 0;
  uint64_t release_disagreements_ = 0;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter_;
  Microsoft::WRL::ComPtr<ID3D12Device> device12_;
  Microsoft::WRL::ComPtr<ID3D11Device> device11_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate_;
  HANDLE interop_device_ = nullptr;
  std::array<Target, SLOT_COUNT> targets_{};
};

}  // namespace renodx::addons::dlss5::bridge
