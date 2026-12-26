/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstring>

namespace renodx::addons::dlss5::bridge::wgl {

// Legacy GDI chooses a default before an OpenGL context exists. Match the
// driver's entire selected descriptor, including depth, stencil and layers.
// The caller's explicit swap hint and all single/stereo requests take priority.
template <typename Query>
int PreferredPixelFormat(int original, const PIXELFORMATDESCRIPTOR* request, Query&& describe) noexcept {
  constexpr DWORD REQUIRED = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  constexpr DWORD MODE = PFD_SWAP_EXCHANGE | PFD_SWAP_COPY;
  constexpr DWORD MASK = REQUIRED | PFD_DRAW_TO_BITMAP | PFD_STEREO | PFD_SWAP_LAYER_BUFFERS;
  if (original <= 0 || !request || (request->dwFlags & (MASK | MODE)) != REQUIRED ||
      request->iLayerType != PFD_MAIN_PLANE || request->bReserved != 0) return original;
  PIXELFORMATDESCRIPTOR selected{};
  const int count = describe(original, &selected);
  if (count < original || (selected.dwFlags & (MASK | MODE)) != (REQUIRED | PFD_SWAP_EXCHANGE) ||
      selected.bReserved || selected.iPixelType != PFD_TYPE_RGBA) return original;
  selected.dwFlags = (selected.dwFlags & ~MODE) | PFD_SWAP_COPY;
  for (int format = 1; format <= count; ++format) {
    PIXELFORMATDESCRIPTOR candidate{};
    if (describe(format, &candidate) && std::memcmp(&candidate, &selected, sizeof(selected)) == 0)
      return format;
  }
  return original;
}

inline bool UnformattedWindow(HDC dc) noexcept {
  DWORD owner = 0;
  const HWND window = dc ? WindowFromDC(dc) : nullptr;
  return window && GetWindowThreadProcessId(window, &owner) && owner == GetCurrentProcessId()
      && GetPixelFormat(dc) == 0;
}

// Preserve attributes supplied by the application. Do not silently change
// sorting or filter a list that the game wants to enumerate itself.
template <typename Choose>
bool ChooseCopy(const int* attributes, const FLOAT* floating, UINT maximum, int* formats, UINT* count,
                Choose&& choose, bool window_dc = false) noexcept {
  constexpr int DRAW_TO_WINDOW = 0x2001;
  constexpr int DRAW_TO_BITMAP = 0x2002;
  constexpr int DRAW_TO_PBUFFER = 0x202D;
  constexpr int SWAP_METHOD = 0x2007;
  constexpr int DOUBLE_BUFFER = 0x2011;
  constexpr int STEREO = 0x2012;
  constexpr int SWAP_COPY = 0x2029;
  if (!attributes || (floating && floating[0] != 0) || maximum != 1 || !formats || !count) return false;
  bool window = false, buffered = false;
  int preferred[129]{};
  size_t i = 0;
  for (; i + 3 <= sizeof(preferred) / sizeof(*preferred) && attributes[i]; i += 2) {
    const auto key = attributes[i], value = attributes[i + 1];
    if (key == SWAP_METHOD || (key == STEREO && value)) return false;
    if (((key == DRAW_TO_BITMAP || key == DRAW_TO_PBUFFER) && value) || (key == DRAW_TO_WINDOW && !value))
      return false;
    if (key == DRAW_TO_WINDOW) window = true;
    if (key == DOUBLE_BUFFER) buffered = value != 0;
    preferred[i] = key;
    preferred[i + 1] = value;
  }
  if (!buffered || i + 3 > sizeof(preferred) / sizeof(*preferred)) return false;
  if (!window) {
    // Some engines omit DRAW_TO_WINDOW on the final DC after tearing down
    // their dummy context. Require an owned, not-yet-formatted window.
    if (!window_dc || i + 5 > sizeof(preferred) / sizeof(*preferred)) return false;
    preferred[i++] = DRAW_TO_WINDOW;
    preferred[i++] = TRUE;
  }
  preferred[i] = SWAP_METHOD;
  preferred[i + 1] = SWAP_COPY;
  int format = 0;
  UINT matches = 0;
  if (!choose(preferred, &format, &matches) || !matches || format <= 0) return false;
  *formats = format;
  *count = matches;
  return true;
}

// One native WGL invocation can be handed off by its own present callback.
// A second context, recursive swap or a later frame cannot consume the grant.
class SwapScope {
  inline static thread_local SwapScope* current_ = nullptr;
  SwapScope* previous_ = current_;
  const void* chain_ = nullptr;
  const void* context_ = nullptr;
  HDC dc_ = nullptr;
  bool delegated_ = false;

 public:
  SwapScope(const void* chain, const void* context, HDC dc) noexcept
      : chain_(chain), context_(context), dc_(dc) {
    current_ = this;
  }
  ~SwapScope() { current_ = previous_; }
  SwapScope(const SwapScope&) = delete;
  SwapScope& operator=(const SwapScope&) = delete;

  static bool Delegate(const void* chain, HDC dc) noexcept {
    auto* scope = current_;
    if (!scope || scope->previous_ || scope->delegated_ || !scope->context_ ||
        !chain || !dc || chain != scope->chain_ || dc != scope->dc_) return false;
    scope->delegated_ = true;
    return true;
  }

  bool Complete(const void* context) noexcept {
    const bool result = current_ == this && delegated_ && context_ == context;
    delegated_ = false;
    return result;
  }
};
}  // namespace renodx::addons::dlss5::bridge::wgl
