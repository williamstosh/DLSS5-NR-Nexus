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
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>

#include "capture.hpp"
#include "depth_gl.hpp"
#include "gl_api.hpp"

namespace renodx::addons::dlss5::bridge {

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
  bool DepthSupported() const noexcept { return depth_.Supported(); }
#if defined(NR_NEXUS_DEV_CONTROL)
  enum class DepthResult { NONE, MISSING_SOURCE, MISSING_PLANE, CONVERSION_FAILED, PAIRED };
  DepthResult LastDepthResult() const noexcept { return depth_result_; }
#endif
  uint64_t ReleaseDisagreements() const { return release_disagreements_; }
  DWORD PixelFlags() const { return pixel_flags_; }
  int SwapInterval() const { return api_.swap_interval ? api_.swap_interval() : 1; }

  void Reset() {
    if (!context_) return;
    if (wglGetCurrentContext() == context_) {
      ReleaseTargets();
      depth_.Reset(api_);
      if (interop_device_) {
        api_.close_dx(interop_device_);
      }
    }
    targets_ = {};
    depth_ = {};
    reader_ = {};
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

  template <class Sink, class BeginCapture = std::nullptr_t>
  bool Present(uint32_t width, uint32_t height, Sink* sink, const depth_gl::Source& source = {},
               UINT depth_mode = 0, BeginCapture begin = nullptr, const legacy::Frame& fields = {}) {
    namespace scene = legacy::gl_scene;
#if defined(NR_NEXUS_DEV_CONTROL)
    depth_result_ = DepthResult::NONE;
#endif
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
      if (version[0] > '4' || (version[0] == '4' && version[2] >= '3')) {
        const bool core45 = version[0] > '4' || version[2] >= '5';
        depth_.Configure(core45 || has_extension("GL_ARB_clip_control"),
                         core45 || has_extension("GL_ARB_direct_state_access"),
                         has_extension("GL_ARB_compatibility"));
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
    const auto start = [&]([[maybe_unused]] int64_t qpc) {
      if constexpr (std::is_invocable_v<BeginCapture&, Route, bool, int64_t>) begin(route_, depth_.Supported(), qpc);
      else if constexpr (!std::is_same_v<BeginCapture, std::nullptr_t>) begin(route_, depth_.Supported());
    };
    const auto requested_depth = [&] {
      if constexpr (requires { sink->RequestedDepth(); }) {
        const auto demand = static_cast<UINT>(sink->RequestedDepth());
        return !demand ? 0u : demand == 2 || depth_mode == 2 ? 2u : 1u;
      } else {
        return depth_mode;
      }
    };
    const auto import_texture = [&](Plane* target, GLenum type, HANDLE handle, GLenum internal) {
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
      api_.storage(GL_TEXTURE_2D, 1, internal, width, height, target->memory, 0);
      GLint actual = 0;
      glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &actual);
      glBindTexture(GL_TEXTURE_2D, binding);
      return actual == static_cast<GLint>(width);
    };

    const auto bind_output = [&](Plane* target) {
      if (!target->framebuffer) {
        api_.gen_framebuffers(1, &target->framebuffer);
        if (target->framebuffer == 0) return false;
        api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, target->framebuffer);
        api_.attach_texture(gl::DRAW_FRAMEBUFFER, gl::COLOR_ATTACHMENT, GL_TEXTURE_2D, target->texture, 0);
        if (api_.check_framebuffer(gl::DRAW_FRAMEBUFFER) != gl::FRAMEBUFFER_COMPLETE) {
          api_.delete_framebuffers(1, &target->framebuffer);
          target->framebuffer = 0;
          return false;
        }
      } else {
        api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, target->framebuffer);
      }
      return true;
    };

    // A game's read selector belongs to its framebuffer. Auxiliary planes
    // use a private read FBO and never change the game's selector.
    const auto blit = [&](Plane* target, const legacy::Image* field = nullptr, bool hudless = false) {
      GLint draw = 0;
      glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &draw);
      if (!bind_output(target)) {
        api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, draw);
        return false;
      }
      GLint read = 0, selector = 0;
      if (!field) {
        glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &read);
        if (read != 0) api_.bind_framebuffer(gl::READ_FRAMEBUFFER, 0);
        glGetIntegerv(GL_READ_BUFFER, &selector);
        if (static_cast<GLenum>(selector) != read_buffer_) glReadBuffer(read_buffer_);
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
      bool copied = true;
      if (field) {
        copied = reader_.Read(api_, *field, gl::COLOR_ATTACHMENT, [&] {
          const auto x = static_cast<GLint>(field->x);
          const bool flip = !hudless || field->bottom_up;
          const auto y = flip ? scene::Bottom(*field) : static_cast<GLint>(field->y);
          const auto w = static_cast<GLint>(field->width);
          const auto h = static_cast<GLint>(field->height);
          // ReShade flips the window snapshot. Offscreen copies and
          // private display draws still have the game's native row order.
          api_.blit(x, y, x + w, y + h, 0, flip ? h : 0, w, flip ? 0 : h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        });
      } else {
        api_.blit(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      }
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
      if (!field) {
        if (static_cast<GLenum>(selector) != read_buffer_) glReadBuffer(selector);
        if (read != 0) api_.bind_framebuffer(gl::READ_FRAMEBUFFER, read);
      }
      api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, draw);
      return copied;
    };

    const auto usable_motion = [&](const legacy::Image& image) {
      return scene::Attachable(image) && image.width <= width && image.height <= height && scene::InternalFormat(image.format);
    };
    const bool motion = usable_motion(fields.motion);
    const bool other_motion = usable_motion(fields.alternate_motion)
        && !(motion && legacy::SameRegion(fields.motion, fields.alternate_motion));
    const bool hudless = scene::Attachable(fields.before_ui) && fields.before_ui.width == width && fields.before_ui.height == height;
    const bool native = depth_gl::Matches(source, context, dc, width, height);
    const auto same_binding = [&](const legacy::Image& image) {
      return native && source.object && source.object == static_cast<GLuint>(image.handle)
          && ((source.kind == depth_gl::Kind::RENDERBUFFER_D24S8) == (scene::Target(image) == scene::RENDERBUFFER));
    };
    const bool observed = scene::Attachable(fields.depth);
    const bool other_depth = scene::Attachable(fields.alternate_depth)
        && !(observed && legacy::SameRegion(fields.depth, fields.alternate_depth));
    // A captured attachment already scheduled for the second plane only
    // contributes its direction/identity there. Do not copy it twice.
    const bool primary_capture = native && !(other_depth && same_binding(fields.alternate_depth));
    const bool primary_depth = observed || primary_capture;
    const auto metadata = [&] {
      auto sent = fields;
      sent.motion = sent.before_ui = sent.depth = {};
      sent.alternate_motion = sent.alternate_depth = {};
      sent.linked_depth = sent.alternate_linked_depth = false;
      return sent;
    };
    const auto copied_image = [&](legacy::Image image, uint64_t handle, DXGI_FORMAT format, bool before_ui) {
      image.handle = handle;
      image.format = format;
      image.view = image.subresource = 0;
      image.samples = 1;
      image.x = image.y = 0;
      image.storage_height = height;
      image.bottom_up = !before_ui;
      return image;
    };
    const auto convert = [&](legacy::Frame& sent, bool alternate, DXGI_FORMAT format, auto write) -> GLuint {
      const auto& image = alternate ? fields.alternate_depth : fields.depth;
      const bool linked = alternate ? fields.alternate_linked_depth : fields.linked_depth;
      const bool same = (alternate || observed) && same_binding(image);
      const auto record = [&](const depth_gl::Source& input, const legacy::Image& region) {
        const auto texture = write(input, region);
        if (texture) {
          auto& output = alternate ? sent.alternate_depth : sent.depth;
          output = {.handle = (uint64_t{GL_TEXTURE_2D} << 40) | texture, .key = input.generation,
                    .width = width, .height = height, .format = format, .reversed = input.reversed,
                    .reversed_known = !region || same || region.reversed_known, .storage_height = height, .bottom_up = true};
          (alternate ? sent.alternate_linked_depth : sent.linked_depth) = region && linked;
        }
        return texture;
      };
      // Keep the original attachment if the graph has no output link.
      // A failed preferred conversion can still use the other binding.
      const bool use_capture = !alternate && primary_capture && !same;
      if (use_capture && !linked) {
        if (const auto texture = record(source, {})) return texture;
      }
      if (alternate || observed) {
        const depth_gl::Source input{.context = context, .dc = dc, .width = width, .height = height,
                                    .generation = same ? source.generation : image.key,
                                    .reversed = same && !image.reversed_known ? source.reversed : scene::RawReversed(image)};
        if (const auto texture = record(input, image)) return texture;
      }
      return use_capture && linked ? record(source, {}) : 0u;
    };

    if (route_ == Route::EXTERNAL_D3D12) {
      start(0);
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
        if (target.semaphore && import_texture(&target, gl::D3D12_RESOURCE, slot.texture_handle, internal_format_)) {
          api_.import_semaphore(target.semaphore, gl::D3D12_FENCE, slot.ready_handle);
          api_.semaphore_parameter(target.semaphore, gl::FENCE_VALUE, &slot.value);
          api_.get_semaphore_parameter(target.semaphore, gl::FENCE_VALUE, &actual);
        }
        target.failed = actual != slot.value;
      } else {
        api_.semaphore_parameter(target.semaphore, gl::FENCE_VALUE, &slot.value);
      }
      if (!target.failed && blit(&target)) {
        constexpr bool depth_capable = requires {
          sink->Depth12(slot, depth_mode);
          sink->Publish12(slot, source.generation, source.reversed);
        };
        [[maybe_unused]] auto sent = metadata();
        std::array<GLuint, PLANE_COUNT + 1> textures{target.texture};
        std::array<GLenum, PLANE_COUNT + 1> layouts{};
        layouts.fill(gl::LAYOUT_GENERAL);
        GLuint count = 1;
        if constexpr (depth_capable) {
          const auto mode = requested_depth();
#if defined(NR_NEXUS_DEV_CONTROL)
          if (mode) depth_result_ = DepthResult::MISSING_SOURCE;
#endif
          if (mode && depth_.Supported() && (primary_depth || other_depth)) {
            const auto transfer = [&](bool alternate, auto acquire) {
              const auto record = [&](const auto& plane) {
                return convert(sent, alternate, plane.format, [&](const depth_gl::Source& input, const legacy::Image& image) {
                  return depth_.Record(api_, input, slot, plane.texture_handle, plane.format, plane.generation, image, alternate);
                });
              };
              const auto plane = acquire(mode);
              auto texture = record(plane);
              if (!texture && plane.format == DXGI_FORMAT_R16_FLOAT && depth_.ImportFailed()) texture = record(acquire(2u));
              if (texture) textures[count++] = texture;
#if defined(NR_NEXUS_DEV_CONTROL)
              if (texture) depth_result_ = DepthResult::PAIRED;
              else if (!sent.depth) depth_result_ = plane.texture_handle ? DepthResult::CONVERSION_FAILED : DepthResult::MISSING_PLANE;
#endif
            };
            if (primary_depth) transfer(false, [&](UINT precision) { return sink->Depth12(slot, precision); });
            if constexpr (requires { sink->Depth12(slot, mode, true); }) {
              if (other_depth) transfer(true, [&](UINT precision) { return sink->Depth12(slot, precision, true); });
            }
          }
          if (!sent.depth && !sent.alternate_depth) depth_.OnColorOnly(api_);
        }
        constexpr bool legacy_sink = requires {
          sink->Motion12(slot, fields.motion.format);
          sink->Hudless12(slot);
          sink->PublishLegacy12(slot, sent.depth.key, sent.depth.reversed, sent);
        };
        if constexpr (legacy_sink) {
          const auto write = [&](Plane& plane, const auto& external, GLenum internal,
                                 const legacy::Image& image, bool before_ui) -> legacy::Image {
            if (!external.texture_handle || !internal) return {};
            if (plane.handle != external.texture_handle || plane.generation != external.generation || plane.format != external.format) {
              ReleasePlane(plane);
              plane.handle = external.texture_handle;
              plane.format = external.format;
              plane.generation = external.generation;
              plane.failed = !import_texture(&plane, gl::D3D12_RESOURCE, plane.handle, internal);
            }
            if (plane.failed || !blit(&plane, &image, before_ui)) return {};
            textures[count++] = plane.texture;
            return copied_image(image, (uint64_t{GL_TEXTURE_2D} << 40) | plane.texture, plane.format, before_ui);
          };
          if (motion) sent.motion = write(target.planes[MOTION], sink->Motion12(slot, fields.motion.format),
                                          scene::InternalFormat(fields.motion.format), fields.motion, false);
          if constexpr (requires { sink->Motion12(slot, fields.alternate_motion.format, true); }) {
            if (other_motion) {
              const auto& image = fields.alternate_motion;
              sent.alternate_motion = write(target.planes[OTHER_MOTION], sink->Motion12(slot, image.format, true),
                                            scene::InternalFormat(image.format), image, false);
            }
          }
          if (hudless) sent.before_ui = write(target.planes[HUDLESS], sink->Hudless12(slot), internal_format_, fields.before_ui, true);
        }
        // A signal is irrevocable. Publish this exact batch once, even when the
        // receiver disconnects. Never retry an uncertain signal as color-only.
        api_.signal(target.semaphore, 0, nullptr, count, textures.data(), layouts.data());
        glFlush();
        if constexpr (legacy_sink) {
          return sink->PublishLegacy12(slot, sent.depth.key, sent.depth.reversed, sent);
        }
        if constexpr (depth_capable) {
          if (sent.depth) return sink->Publish12(slot, sent.depth.key, sent.depth.reversed);
        }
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
      LARGE_INTEGER stamp{};
      if (keyed) QueryPerformanceCounter(&stamp);
      start(stamp.QuadPart);
      constexpr bool relay_capable = requires(Target& capture) {
        sink->SubmitLegacy11(immediate_.Get(), capture.color.Get(), stamp.QuadPart, capture.relay);
        sink->GetSceneTicket(stamp.QuadPart);
        sink->RequestedMotion();
        sink->RequestedHudless();
      };
      const auto submit = [&](Target& capture) {
        if constexpr (relay_capable) {
          return sink->SubmitLegacy11(immediate_.Get(), capture.color.Get(), capture.pending_qpc, capture.relay);
        } else {
          return sink->Submit11(immediate_.Get(), capture.color.Get(), capture.pending_qpc);
        }
      };
      const auto prepare = [&](Plane& plane, DXGI_FORMAT format, GLenum internal) {
        if (plane.format == format) return !plane.failed && plane.texture != 0;
        ReleasePlane(plane);
        plane.format = format;
        plane.failed = true;
        const D3D11_TEXTURE2D_DESC desc{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
            .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
            .MiscFlags = (keyed ? D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : 0u)};
        if (FAILED(device11_->CreateTexture2D(&desc, nullptr, &plane.color))) return false;
        if (keyed) {
          Microsoft::WRL::ComPtr<IDXGIResource1> resource;
          HANDLE handle = nullptr;
          if (FAILED(plane.color.As(&resource)) || FAILED(plane.color.As(&plane.mutex))
              || FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                  nullptr, &handle))) return false;
          plane.failed = !import_texture(&plane, gl::D3D11_IMAGE, handle, internal);
          CloseHandle(handle);
        } else {
          glGenTextures(1, &plane.texture);
          if (plane.texture) plane.object = api_.register_object(interop_device_, plane.color.Get(), plane.texture,
                                                                GL_TEXTURE_2D, 2 /* WGL_ACCESS_WRITE_DISCARD_NV */);
          plane.failed = !plane.object;
        }
        return !plane.failed;
      };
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
        if (!prepare(target, format_, internal_format_)) break;
        if (keyed && !api_.acquire_key(target.memory, 0, 0)) continue;
        std::array<HANDLE, PLANE_COUNT + 1> objects{target.object};
        GLint count = 1;
        std::array<bool, PLANE_COUNT> writing{};
        if constexpr (relay_capable) {
          target.relay = {.fields = metadata()};
          if (keyed) {
            const auto ticket = sink->GetSceneTicket(stamp.QuadPart);
            target.relay.generation = ticket.generation;
            target.relay.sequence = ticket.sequence;
          }
          const auto open = [&](size_t field, DXGI_FORMAT format, GLenum internal) {
            auto& plane = target.planes[field];
            if (!internal || !prepare(plane, format, internal)) return false;
            if (keyed) {
              if (!api_.acquire_key(plane.memory, 0, 0)) return false;
            } else {
              objects[count++] = plane.object;
            }
            writing[field] = true;
            return true;
          };
          if ((motion || other_motion) && sink->RequestedMotion()) {
            const auto open_motion = [&](size_t field, DXGI_FORMAT format) {
              auto& plane = target.planes[field];
              // Some D3D11 devices expose RG32F for local rendering only.
              // Convert with the same blit when that shared allocation failed.
              if (format == DXGI_FORMAT_R32G32_FLOAT && plane.substitute) {
                open(field, DXGI_FORMAT_R16G16_FLOAT, scene::InternalFormat(DXGI_FORMAT_R16G16_FLOAT));
              } else if (!open(field, format, scene::InternalFormat(format)) && plane.failed
                         && format == DXGI_FORMAT_R32G32_FLOAT) {
                open(field, DXGI_FORMAT_R16G16_FLOAT, scene::InternalFormat(DXGI_FORMAT_R16G16_FLOAT));
                plane.substitute = true;
              }
            };
            if (motion) open_motion(MOTION, fields.motion.format);
            if (other_motion) open_motion(OTHER_MOTION, fields.alternate_motion.format);
          }
          if (hudless && sink->RequestedHudless()) open(HUDLESS, format_, internal_format_);
          if (const auto mode = requested_depth(); mode && depth_.Supported()) {
            const auto open_depth = [&](size_t field) {
              auto& plane = target.planes[field];
              const auto format = mode == 2 || plane.substitute ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16_FLOAT;
              if (!open(field, format, scene::InternalFormat(format)) && format == DXGI_FORMAT_R16_FLOAT && plane.failed) {
                open(field, DXGI_FORMAT_R32_FLOAT, scene::InternalFormat(DXGI_FORMAT_R32_FLOAT));
                plane.substitute = true;
              }
            };
            if (primary_depth) open_depth(DEPTH);
            if (other_depth) open_depth(OTHER_DEPTH);
          }
        }
        if (!keyed && !api_.lock(interop_device_, count, objects.data())) {
          // WGL_NV_DX_interop guarantees no object was locked on failure.
          // Keep the original color route and any individually usable plane.
          if (count == 1 || !api_.lock(interop_device_, 1, objects.data())) return false;
          count = 1;
          for (size_t i = 0; i < writing.size(); ++i) {
            if (!writing[i]) continue;
            auto& plane = target.planes[i];
            writing[i] = api_.lock(interop_device_, 1, &plane.object) != FALSE;
            if (writing[i]) objects[count++] = plane.object;
          }
        }
        const bool copied = blit(&target);
        if constexpr (relay_capable) {
          auto& relay = target.relay;
          auto& sent = relay.fields;
          const auto copy_image = [&](size_t field, const legacy::Image& image, legacy::Image& output, ID3D11Texture2D*& texture) {
            auto& plane = target.planes[field];
            if (!copied || !writing[field] || !blit(&plane, &image, field == HUDLESS)) return;
            texture = plane.color.Get();
            output = copied_image(image, reinterpret_cast<uintptr_t>(texture), plane.format, field == HUDLESS);
          };
          copy_image(MOTION, fields.motion, sent.motion, relay.motion);
          copy_image(OTHER_MOTION, fields.alternate_motion, sent.alternate_motion, relay.alternate_motion);
          copy_image(HUDLESS, fields.before_ui, sent.before_ui, relay.before_ui);
          const auto copy_depth = [&](size_t field, legacy::Image& image, ID3D11Texture2D*& texture, bool& normalized) {
            if (!copied || !writing[field]) return;
            auto& plane = target.planes[field];
            GLint draw = 0;
            glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &draw);
            const bool bound = bind_output(&plane);
            api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, draw);
            if (bound && convert(sent, field == OTHER_DEPTH, plane.format, [&](const depth_gl::Source& input, const legacy::Image& region) {
                  return depth_.Record11(api_, input, region, plane.framebuffer, field == OTHER_DEPTH) ? plane.texture : 0u;
                })) {
              texture = plane.color.Get();
              image.handle = reinterpret_cast<uintptr_t>(texture);
              normalized = true;
            }
          };
          copy_depth(DEPTH, sent.depth, relay.depth, relay.normalized_depth);
          copy_depth(OTHER_DEPTH, sent.alternate_depth, relay.alternate_depth, relay.alternate_normalized_depth);
          if (!relay.depth && !relay.alternate_depth) depth_.OnColorOnly(api_);
#if defined(NR_NEXUS_DEV_CONTROL)
          if (requested_depth()) depth_result_ = relay.depth || relay.alternate_depth ? DepthResult::PAIRED
              : !primary_depth && !other_depth ? DepthResult::MISSING_SOURCE
              : writing[DEPTH] || writing[OTHER_DEPTH] ? DepthResult::CONVERSION_FAILED : DepthResult::MISSING_PLANE;
#endif
        }
        if (keyed) {
          for (size_t i = 0; i < writing.size(); ++i) {
            if (!writing[i]) continue;
            auto& plane = target.planes[i];
            plane.pending_qpc = stamp.QuadPart;
            plane.released = api_.release_key(plane.memory, static_cast<uint64_t>(stamp.QuadPart)) == GL_TRUE;
          }
          target.released = api_.release_key(target.memory, static_cast<uint64_t>(stamp.QuadPart)) == GL_TRUE;
          if (!copied) {
            target.failed = true;
            break;
          }
          glFlush();
          target.pending_qpc = stamp.QuadPart;
          break;
        }
        if (!api_.unlock(interop_device_, count, objects.data()) || !copied) {
          target.failed = true;
          return false;
        }
        if (!submit(target)) return false;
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
          for (auto& plane : target->planes) {
            if (!plane.pending_qpc) continue;
            plane.pending_qpc = 0;
            if (plane.mutex->ReleaseSync(0) != S_OK) plane.failed = true;
          }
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
        // Release of auxiliary keys precedes the color key. Only grant a
        // field for the exact same timestamp, never wait on the producer.
        for (size_t i = 0; i < target.planes.size(); ++i) {
          auto& plane = target.planes[i];
          if (!plane.pending_qpc) continue;
          if (plane.pending_qpc == target.pending_qpc
              && plane.mutex->AcquireSync(static_cast<uint64_t>(plane.pending_qpc), 0) == S_OK) {
            if (!plane.released) ++release_disagreements_;
            continue;
          }
          ReleasePlane(plane);
          auto& relay = target.relay;
          if (i == MOTION) {
            relay.motion = nullptr;
            relay.fields.motion = {};
          } else if (i == OTHER_MOTION) {
            relay.alternate_motion = nullptr;
            relay.fields.alternate_motion = {};
          } else if (i == OTHER_DEPTH) {
            relay.alternate_depth = nullptr;
            relay.fields.alternate_depth = {};
            relay.fields.alternate_linked_depth = false;
            relay.alternate_normalized_depth = false;
          } else if (i == HUDLESS) {
            relay.before_ui = nullptr;
            relay.fields.before_ui = {};
          } else {
            relay.depth = nullptr;
            relay.fields.depth = {};
            relay.fields.linked_depth = false;
            relay.normalized_depth = false;
          }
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
      return submit(*latest.target);
    } else {
      return false;
    }
  }

 private:
  static constexpr size_t MOTION = 0, HUDLESS = 1, DEPTH = 2, OTHER_MOTION = 3, OTHER_DEPTH = 4, PLANE_COUNT = 5;

  struct Plane {
    GLuint framebuffer = 0;
    GLuint texture = 0;
    GLuint memory = 0;
    HANDLE handle = nullptr;
    uint64_t generation = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    HANDLE object = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    int64_t pending_qpc = 0;
    bool released = false, failed = false, substitute = false;
  };

  struct Target : Plane {
    GLuint semaphore = 0;
    std::array<Plane, PLANE_COUNT> planes{};
    legacy::Relay11 relay;
    Microsoft::WRL::ComPtr<ID3D11Fence> copy_fence;
    uint64_t copy_value = 0;
    Microsoft::WRL::ComPtr<ID3D11Query> copy_done;
  };

  void ReleasePlane(Plane& plane) {
    if (plane.framebuffer) api_.delete_framebuffers(1, &plane.framebuffer);
    if (plane.object) api_.unregister_object(interop_device_, plane.object);
    if (plane.texture) glDeleteTextures(1, &plane.texture);
    if (plane.memory) api_.delete_memory(1, &plane.memory);
    plane = {};
  }

  void ReleaseTargets() {
    reader_.Release(api_);
    depth_.ReleaseImages(api_);
    for (auto& target : targets_) {
      ReleasePlane(target);
      for (auto& plane : target.planes) ReleasePlane(plane);
      if (target.semaphore) {
        api_.delete_semaphores(1, &target.semaphore);
      }
      target = {};
    }
  }

  Policy policy_ = Policy::AUTOMATIC;
  HGLRC context_ = nullptr;
  gl::Api api_;
  legacy::gl_scene::Reader reader_;
  depth_gl::Converter depth_;
#if defined(NR_NEXUS_DEV_CONTROL)
  DepthResult depth_result_ = DepthResult::NONE;
#endif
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
