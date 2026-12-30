/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include <atomic>
#include <cstdint>

#include "render_size.hpp"

namespace renodx::addons::dlss5::sr {

// The standalone FSR2 and FidelityFX APIs can coexist in one game. Both
// address streams by (Source::FFX, context), including after address reuse.
inline std::atomic_uintptr_t next_ffx_lifetime{1};

// Resources are borrowed for this call. The caller expects each incoming
// state back and reads the specified rectangle of output after the call.
struct ResourceDx12 {
  ID3D12Resource* resource = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uint32_t x = 0;
  uint32_t y = 0;
};

struct FrameDx12 {
  Source source = Source::NATIVE;
  uintptr_t context = 0;
  ID3D12GraphicsCommandList* command_list = nullptr;
  ResourceDx12 color;
  ResourceDx12 motion;
  ResourceDx12 depth;
  ResourceDx12 exposure;
  ResourceDx12 bias;
  ResourceDx12 output;
  uint32_t render_width = 0;
  uint32_t render_height = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  // Jitter in render pixels. Signed motion multipliers convert the game's
  // vectors to current-to-previous pixel offsets on the motion grid.
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float mv_scale_x = 1.f;
  float mv_scale_y = 1.f;
  float pre_exposure = 1.f;
  float exposure_scale = 1.f;
  float frame_time_ms = 0.f;
  GameMode game_mode = GameMode::UNKNOWN;
  bool hdr = false;
  bool auto_exposure = false;
  bool motion_low_res = true;
  bool motion_jittered = false;
  bool depth_inverted = false;
  bool dynamic_resolution = false;
  bool reset = false;
  uint64_t size_owner = 0;
  // An embedded pass has a typed view even if its backing image is typeless.
  DXGI_FORMAT motion_view = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT output_view = DXGI_FORMAT_UNKNOWN;
  bool scene_taa = false;
};

// In-place SDK providers may run the original only on BYPASS. The embedded
// pass uses a private result, leaving its destination unchanged on FAILED.
enum class DispatchResult : uint8_t { BYPASS, SUCCESS, FAILED };
using DispatchFn = DispatchResult (*)(const FrameDx12&) noexcept;
using RetireFn = void (*)(Source, uintptr_t) noexcept;
using EnabledFn = bool (*)() noexcept;

}  // namespace renodx::addons::dlss5::sr
