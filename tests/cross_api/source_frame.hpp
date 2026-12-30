/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace nr::test::source {

inline void Check(bool ok, const char* operation) {
  if (!ok) throw std::runtime_error(operation);
}

inline void CheckHr(HRESULT hr, const char* operation) {
  if (FAILED(hr)) {
    char value[16]{};
    std::snprintf(value, sizeof(value), "0x%08lX", static_cast<unsigned long>(hr));
    throw std::runtime_error(std::string(operation) + " " + value);
  }
}

struct Size {
  uint32_t width;
  uint32_t height;
};

// Full-range 8-bit sRGB (BT.709 primaries, D65), BGRA or RGBA byte order,
// opaque alpha. The source codes are already encoded, with no normalization.
class Pattern {
 public:
  explicit Pattern(bool rgba = false) : rgba_(rgba) {
    tile_.resize(TILE * TILE);
    for (uint32_t y = 0; y < TILE; ++y) {
      for (uint32_t x = 0; x < TILE; ++x) {
        const uint32_t fine = ((x ^ y) & 4U) * 3U;
        const uint32_t block = (((x / 64U) ^ (y / 64U)) & 1U) * 48U;
        const uint32_t red = 24U + ((x ^ (y / 3U)) & 127U) + block + fine;
        const uint32_t green = 32U + ((x / 4U + y / 2U) & 127U) + block;
        const uint32_t blue = 64U + ((x + y) & 127U) + fine;
        tile_[y * TILE + x] = Pack(0xff000000U | (red << 16) | (green << 8) | blue);
      }
    }
  }

  struct Box {
    uint32_t left, top, right, bottom;
  };

  static Box Foreground(Size size, uint32_t pan, bool camera = false) {
    const uint32_t span = size.width / 6U;
    uint32_t travel = size.width - span - 64U;
    if (camera) travel -= travel % 3U;  // Turn on an exact pixel of the distant texture.
    const uint32_t phase = pan * 3U % (travel * 2U);
    const uint32_t start = 32U + std::min(phase, travel * 2U - phase);
    return {start, size.height / 3U, start + span, size.height * 2U / 3U};
  }

  void Draw(void* data, uint32_t pitch, Size size, uint32_t frame, bool still, bool camera = false) const {
    Check(data && size.width >= 264 && size.height >= 64 && pitch / 4U >= size.width && pitch % 4U == 0,
          "invalid source dimensions or row pitch");
    const uint32_t pan = (still ? 0 : frame);
    const auto box = Foreground(size, pan, camera);
    const auto scroll = camera ? TILE - ((box.left - 32U) / 3U) % TILE : pan;
    const auto shadow = Pack(0xffde8438U);
    const auto highlight = Pack(0xffffcc66U);
    for (uint32_t y = 0; y < size.height; ++y) {
      auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data) + static_cast<size_t>(y) * pitch);
      const auto* source = tile_.data() + y % TILE * TILE;
      uint32_t x = 0;
      while (x < size.width) {
        const uint32_t offset = (x + scroll) % TILE;
        const uint32_t count = std::min(size.width - x, TILE - offset);
        std::memcpy(row + x, source + offset, count * sizeof(uint32_t));
        x += count;
      }
      if (y >= box.top && y < box.bottom) {
        for (uint32_t i = 0; i < box.right - box.left; ++i) {
          row[box.left + i] = ((((i / 11U) ^ (y / 11U)) & 1U) ? shadow : highlight);
        }
      }
      if (y < 32U || y >= size.height - 32U) {
        std::fill_n(row, 32, Pack(y < 32U ? 0xffff0000U : 0xff0000ffU));
        std::fill_n(row + size.width - 32U, 32, Pack(y < 32U ? 0xff00ff00U : 0xffffff00U));
      }
      if (camera && y >= size.height - 20U && y < size.height - 12U) {
        // The bottom-center stamp witness in visible_probe.cpp is a screen-space marker.
        const uint32_t left = (size.width - 192U) / 2U;
        for (uint32_t i = left; i < left + 192U; ++i) row[i] = source[(i + pan) % TILE];
      }
      if (y >= 8U && y < 24U) {
        // 24-bit frame index, least significant bit on the left.
        for (uint32_t bit = 0; bit < 24; ++bit) {
          std::fill_n(row + 40U + 8U * bit, 8, ((frame >> bit) & 1U ? 0xffffffffU : 0xff000000U));
        }
      }
    }
  }

 private:
  uint32_t Pack(uint32_t bgra) const {
    if (!rgba_) return bgra;
    return (bgra & 0xff00ff00U) | ((bgra >> 16) & 255U) | ((bgra & 255U) << 16);
  }

  static constexpr uint32_t TILE = 512;
  bool rgba_;
  std::vector<uint32_t> tile_;
};

enum class Vsync { DEFAULT, ON, OFF };

struct Renderer {
  explicit Renderer(Vsync sync) : vsync(sync) {}
  const Vsync vsync;
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  LUID luid{};
  virtual ~Renderer() = default;
  uint32_t Interval() const { return vsync == Vsync::ON ? 1U : 0U; }
  // Report the API parameters and any available queries. The desktop and
  // driver can still impose a separate limit on physical scan-out.
  void PrintSync() const {
    const auto* request = vsync == Vsync::DEFAULT ? "default" : (vsync == Vsync::ON ? "on" : "off");
    std::printf(",\"vsync_requested\":\"%s\"", request);
    PrintPresentMode();
  }
  virtual void PrintPresentMode() const {
    std::printf(",\"dxgi_sync_interval\":%u,\"dxgi_present_flags\":0", Interval());
  }
  virtual void Resize(Size size) = 0;
  virtual void Draw(const Pattern& pattern, uint32_t frame, bool still) = 0;
  virtual HRESULT Present() = 0;
};

}  // namespace nr::test::source
