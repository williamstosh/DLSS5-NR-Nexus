/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <dxgiformat.h>

#include <array>
#include <cstdint>

#include "../temporal/scene_layer_rule.hpp"
#include "scene_camera.hpp"

struct ID3D11Texture2D;

namespace renodx::addons::dlss5::bridge::legacy {

// Borrowed only while the source API owns the current picture. The
// resource and view handles are ReShade handles, never shared handles.
struct Image {
  uint64_t handle = 0, key = 0;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t subresource = 0, samples = 1;
  uint64_t view = 0;
  bool reversed = false, reversed_known = false;
  uint32_t x = 0, y = 0, storage_height = 0;
  bool bottom_up = false;  // Source row order, before transport.
  explicit operator bool() const noexcept { return handle != 0; }
};

inline bool SameRegion(const Image& a, const Image& b) noexcept {
  return a && a.handle == b.handle && a.subresource == b.subresource
      && a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

struct Frame {
  Image motion, depth, before_ui;
  SceneProjection camera;
  std::array<float, 2> jitter{};  // UV in the active source view
  bool jitter_known = false, raster_shifted = false;
  bool linked_depth = false;
  uint32_t width = 0, height = 0;
  uint64_t reference = 0;
  bool nothing_over = false;
  Image alternate_motion, alternate_depth;
  bool alternate_linked_depth = false;
  bool jitter_declared = false, jitter_mixed = false, reset = false;
  uint64_t motion_layout = 0, alternate_motion_layout = 0;
  scene_feed::layer_rule::Sample layer_rule;
};

// CPU metadata travels with the same slot as the source color. The
// matching API relay owns the textures until the existing completion point.
struct Relay11 {
  Frame fields;
  ID3D11Texture2D* motion = nullptr;
  ID3D11Texture2D* before_ui = nullptr;
  ID3D11Texture2D* depth = nullptr;
  uint64_t generation = 0, sequence = 0;
  bool normalized_depth = false;
  ID3D11Texture2D* alternate_motion = nullptr;
  ID3D11Texture2D* alternate_depth = nullptr;
  bool alternate_normalized_depth = false;
};

}  // namespace renodx::addons::dlss5::bridge::legacy
