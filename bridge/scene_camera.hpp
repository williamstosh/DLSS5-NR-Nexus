/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstddef>
#include <type_traits>

namespace renodx::addons::dlss5::bridge {

// A fixed-function Direct3D draw supplies the two row-vector matrices.
struct SceneCamera {
  std::array<float, 16> view{}, projection{};
};

// The transferable value is absolute, so skipped source frames do not
// change the motion reference. Rows multiply a column vector, without
// raster jitter. Z is in the original DSV's space, not the shared SRV's.
struct SceneProjection {
  std::array<double, 16> world_to_clip{};

  // Fixed-function D3D9 specifies View and Projection explicitly. Convert
  // the row-vector transform into the layout used by CameraClipToPrevClip.
  static SceneProjection From(const SceneCamera& camera) noexcept {
    SceneProjection result;
    for (size_t row = 0; row < 4; ++row) {
      for (size_t column = 0; column < 4; ++column) {
        for (size_t k = 0; k < 4; ++k) {
          result.world_to_clip[row * 4 + column] +=
              static_cast<double>(camera.view[column * 4 + k]) * camera.projection[k * 4 + row];
        }
      }
    }
    return result;
  }

  explicit operator bool() const noexcept {
    return world_to_clip[12] != 0. || world_to_clip[13] != 0. || world_to_clip[14] != 0. || world_to_clip[15] != 0.;
  }
};
static_assert(sizeof(SceneProjection) == 128 && std::is_trivially_copyable_v<SceneProjection>);

}  // namespace renodx::addons::dlss5::bridge
