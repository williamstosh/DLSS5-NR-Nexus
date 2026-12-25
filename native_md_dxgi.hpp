/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <dxgiformat.h>

namespace renodx::addons::dlss5::native_md_dxgi {

constexpr bool MotionFormat(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_R16G16_FLOAT || format == DXGI_FORMAT_R32G32_FLOAT
      || format == DXGI_FORMAT_R16G16_SNORM;
}

constexpr bool DepthFormat(DXGI_FORMAT format) noexcept {
  switch (format) {
    case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_R32G8X24_TYPELESS:
      return true;
    default: return false;
  }
}

}  // namespace renodx::addons::dlss5::native_md_dxgi
