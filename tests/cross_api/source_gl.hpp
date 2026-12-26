/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <gl/GL.h>

#include <cstdint>
#include <vector>

#include "source_frame.hpp"

namespace nr::test::source {

class Gl final : public Renderer {
 public:
  Gl(HWND window, Vsync sync) : Renderer(sync), window_(window) {
    dc_ = GetDC(window_);
    Check(dc_ != nullptr, "GetDC");
    try {
      const PIXELFORMATDESCRIPTOR desc{.nSize = sizeof(PIXELFORMATDESCRIPTOR), .nVersion = 1,
          .dwFlags = PFD_DOUBLEBUFFER | PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL,
          .iPixelType = PFD_TYPE_RGBA, .cColorBits = 32, .cAlphaBits = 8};
      const int format = ChoosePixelFormat(dc_, &desc);
      Check(format != 0 && SetPixelFormat(dc_, format, &desc), "OpenGL pixel format");
      context_ = wglCreateContext(dc_);
      Check(context_ && wglMakeCurrent(dc_, context_), "wglMakeCurrent");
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
  }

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
  Size size_{};
  bool verify_ = false;
  std::vector<uint32_t> pixels_;
};

}  // namespace nr::test::source
