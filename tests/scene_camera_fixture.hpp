/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "../temporal/scene_inputs_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11::camera_test {

inline constexpr uint32_t WIDTH = 640, HEIGHT = 360;
inline constexpr float FOCAL = float(HEIGHT) / WIDTH;
inline constexpr std::array<float, 8> DX{0.f, -.25f, .25f, -.375f, .125f, -.125f, .375f, -.4375f};
inline constexpr std::array<float, 8> DY{-.1875f, .1875f, -.375f, -.0625f, .25f, -.25f, .0625f, .375f};

// The projection is infinite reverse-Z. Raster offsets repeat while the
// camera translates along both x and z.
inline void WriteProjection(Resources& resources, uint32_t n, bool columns = false, float angle = 0.f, int phase = 0) {
  const std::array<float, 4> phase_values{DX[n % 8], -DY[n % 8]};
  std::memcpy(resources.globals.data(), phase_values.data(), sizeof(phase_values));
  const uint32_t sample = (n + phase) % 8;
  const float x = 2 * DX[sample] / WIDTH, y = -2 * DY[sample] / HEIGHT;
  const float tx = 1.f + float(n) / 32, tz = 0.5f + float(n) / 64;
  const float c = std::cos(angle), s = std::sin(angle);
  std::array<float, 16> vp{
      FOCAL * c + x * s, 0, -FOCAL * s + x * c, -FOCAL * tx - x * tz,
      y * s, 1, y * c, -y * tz,
      0, 0, 0, .125f,
      s, 0, c, -tz};
  if (columns) {
    for (uint32_t i = 0; i < 4; ++i) {
      for (uint32_t j = i + 1; j < 4; ++j) std::swap(vp[4 * i + j], vp[4 * j + i]);
    }
  }
  std::memcpy(resources.view.data(), vp.data(), sizeof(vp));
}

}  // namespace renodx::addons::dlss5::scene_feed::dx11::camera_test
