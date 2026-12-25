/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::temporal_dxgi::native_sl_hdr {

inline constexpr bool SdrFormat(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM
      || format == DXGI_FORMAT_R10G10B10A2_UNORM;
}
inline constexpr bool SourceFormat(DXGI_FORMAT format) noexcept {
  return SdrFormat(format) || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}
inline constexpr temporal_backend::HdrTargetDx12 PhysicalTarget(DXGI_FORMAT source) noexcept {
  if (SdrFormat(source)) return {};
  if (source == DXGI_FORMAT_R16G16B16A16_FLOAT) {
    return {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709};
  }
  return {DXGI_FORMAT_UNKNOWN, DXGI_COLOR_SPACE_CUSTOM};
}
inline constexpr bool NativeSignal(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space) noexcept {
  return (format == DXGI_FORMAT_R10G10B10A2_UNORM && space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
      || (format == DXGI_FORMAT_R16G16B16A16_FLOAT && space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
}
inline constexpr bool Eligible(bool hdr_requested, bool actual_game_sl_owner, bool independent,
                               bool original_game_mfg_route, bool hwnd_factory, DXGI_FORMAT format,
                               UINT samples, bool single_node_direct, bool companion_supports) noexcept {
  return hdr_requested && actual_game_sl_owner && (!independent || original_game_mfg_route)
      && hwnd_factory && SdrFormat(format) && samples == 1 && single_node_direct && companion_supports;
}

}  // namespace renodx::addons::dlss5::temporal_dxgi::native_sl_hdr
