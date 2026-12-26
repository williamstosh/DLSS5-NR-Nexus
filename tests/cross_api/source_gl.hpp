/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <gl/GL.h>

#include <cstdint>
#include <vector>

#include "source_depth.hpp"
#include "source_frame.hpp"

namespace nr::test::source {

class Gl final : public Renderer {
 public:
  Gl(HWND window, Vsync sync, DepthSchedule depth = {}) : Renderer(sync), window_(window), depth_schedule_(depth) {
    dc_ = GetDC(window_);
    Check(dc_ != nullptr, "GetDC");
    try {
      const PIXELFORMATDESCRIPTOR desc{.nSize = sizeof(PIXELFORMATDESCRIPTOR), .nVersion = 1,
          .dwFlags = PFD_DOUBLEBUFFER | PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL,
          .iPixelType = PFD_TYPE_RGBA, .cColorBits = 32, .cAlphaBits = 8, .cDepthBits = static_cast<BYTE>(depth.enabled ? 24 : 0),
          .cStencilBits = static_cast<BYTE>(depth.enabled ? 8 : 0)};
      const int format = ChoosePixelFormat(dc_, &desc);
      Check(format != 0 && SetPixelFormat(dc_, format, &desc), "OpenGL pixel format");
      context_ = wglCreateContext(dc_);
      Check(context_ && wglMakeCurrent(dc_, context_), "wglMakeCurrent");
      GLint viewport[4]{};
      glGetIntegerv(GL_VIEWPORT, viewport);
      if (viewport[2] > 0 && viewport[3] > 0) {
        initial_drawable_ = {static_cast<uint32_t>(viewport[2]), static_cast<uint32_t>(viewport[3])};
      }
      const auto extension = [](const char* name) {
        const auto address = wglGetProcAddress(name);
        const auto value = reinterpret_cast<uintptr_t>(address);
        return value > 3 && value != UINTPTR_MAX ? address : nullptr;
      };
      const auto interval = reinterpret_cast<BOOL(WINAPI*)(int)>(extension("wglSwapIntervalEXT"));
      if (interval) set_result_ = interval(static_cast<int>(Interval())) ? "true" : "false";
      get_interval_ = reinterpret_cast<decltype(get_interval_)>(extension("wglGetSwapIntervalEXT"));
      glDisable(GL_DITHER);
      glDrawBuffer(GL_BACK);
      glReadBuffer(GL_BACK);
      glPixelZoom(1.0f, -1.0f);
      if (depth_schedule_.enabled) {
        PIXELFORMATDESCRIPTOR actual{};
        Check(DescribePixelFormat(dc_, format, sizeof(actual), &actual) && actual.cDepthBits == 24
                  && actual.cStencilBits == 8,
              "OpenGL D24S8 depth fixture");
      }
    } catch (...) {
      Close();
      throw;
    }
  }

  ~Gl() override { Close(); }

  void Resize(Size size) override {
    Bind();
    glViewport(0, 0, size.width, size.height);
    size_ = size;
    if (depth_schedule_.enabled) ++depth_.generation;
    pixels_.resize(size.width * size.height);
    verify_ = true;
  }

  void Draw(const Pattern& pattern, uint32_t frame, bool still) override {
    Bind();
    pattern.Draw(pixels_.data(), size_.width * 4U, size_, frame, still);
    glRasterPos2i(-1, 1);
    glDrawPixels(size_.width, size_.height, GL_BGRA_EXT, GL_UNSIGNED_BYTE, pixels_.data());
    if (verify_) {
      // One startup read per size checks the Win32 drawable's inversion and BGRA mapping.
      uint32_t sample = 0;
      glReadPixels(8, 8, 1, 1, GL_BGRA_EXT, GL_UNSIGNED_BYTE, &sample);
      Check(sample == 0xff0000ffU, "GL bottom-left pixel");
      glReadPixels(8, size_.height - 8, 1, 1, GL_BGRA_EXT, GL_UNSIGNED_BYTE, &sample);
      Check(sample == 0xffff0000U, "GL top-left pixel");
      verify_ = false;
    }
    Check(glGetError() == GL_NO_ERROR, "glDrawPixels");
    if (depth_schedule_.enabled) {
      // Keep the foreground exactly aligned with the source-color pattern.
      // The depth-only pass is ordinary compatibility GL rendering, not a
      // pre-filled texture or an injected guide.
      depth_.bound = depth_schedule_.DrawAt(frame);
      depth_.performed = depth_schedule_.ActionAt(frame);
      glClearDepth(depth_schedule_.reversed ? 0.0 : 1.0);
      glDepthMask(GL_TRUE);
      glClear(GL_DEPTH_BUFFER_BIT);
      if (depth_.bound) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(depth_schedule_.reversed ? GL_GREATER : GL_LESS);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        const auto z = [](double depth) { return static_cast<float>(2 * depth - 1); };
        const auto box = DepthScene::Bounds(size_, Pattern::Foreground(size_, still ? 0 : frame));
        const float near_z = z(depth_schedule_.NearDepth()), far_z = z(depth_schedule_.FarDepth());
        glBegin(GL_TRIANGLE_STRIP);
        glVertex3f(box[0], box[1], near_z);
        glVertex3f(box[0], box[3], near_z);
        glVertex3f(box[2], box[1], near_z);
        glVertex3f(box[2], box[3], near_z);
        glEnd();
        glBegin(GL_TRIANGLE_STRIP);
        glVertex3f(-1, 1, far_z);
        glVertex3f(-1, -1, far_z);
        glVertex3f(1, 1, far_z);
        glVertex3f(1, -1, far_z);
        glEnd();
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_DEPTH_TEST);
      }
      if (depth_schedule_.clear_before_present && depth_.bound) {
        LARGE_INTEGER stamp{};
        QueryPerformanceCounter(&stamp);
        depth_.clear_qpc = stamp.QuadPart;
        glClear(GL_DEPTH_BUFFER_BIT);
        QueryPerformanceCounter(&stamp);
        depth_.clear_return_qpc = stamp.QuadPart;
      }
      Check(glGetError() == GL_NO_ERROR, "GL depth scene");
    }
  }

  const DepthScene& Depth() const { return depth_; }
  Size InitialDrawable() const { return initial_drawable_; }

  HRESULT Present() override { return (SwapBuffers(dc_) ? S_OK : E_FAIL); }

  void PrintPresentMode() const override {
    std::printf(",\"wgl_interval\":%u,\"wgl_set_succeeded\":%s,\"wgl_reported_interval\":", Interval(), set_result_);
    if (get_interval_ && wglGetCurrentContext() == context_) {
      std::printf("%d", get_interval_());
    } else {
      std::printf("null");
    }
  }

 private:
  void Bind() {
    if (wglGetCurrentContext() != context_) {
      Check(wglMakeCurrent(dc_, context_), "switch OpenGL context");
    }
  }

  void Close() {
    if (context_ != nullptr) {
      if (wglGetCurrentContext() == context_) wglMakeCurrent(nullptr, nullptr);
      wglDeleteContext(context_);
    }
    ReleaseDC(window_, dc_);
  }

  HWND window_;
  HDC dc_ = nullptr;
  HGLRC context_ = nullptr;
  const char* set_result_ = "null";
  int(WINAPI* get_interval_)() = nullptr;
  Size size_{}, initial_drawable_{};
  bool verify_ = false;
  std::vector<uint32_t> pixels_;
  DepthSchedule depth_schedule_;
  DepthScene depth_;
};

}  // namespace nr::test::source
