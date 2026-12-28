/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include "../ui/layer_view_native.hpp"

#include <cassert>
#include <cstdio>

namespace lv = renodx::addons::dlss5::ui::layer_view;

int main() {
  lv::RendererDx11 dx11;
  lv::RendererDx12 dx12;
  assert(!dx11.Record(nullptr, {}, {}));
  assert(!dx12.Record(nullptr, {}, {}, 0));
  lv::Inputs metadata{.mode = lv::Mode::ALL, .depth = {{}, 8, 9, 32, 24},
        .motion = {{}, 3, 4, 16, 12}, .motion_to_uv_x = .25f, .motion_to_uv_y = -.125f,
        .depth_direction_known = true};
  // Native handles here are presence tokens only. Neither native resource
  // nor ReShade device methods are called by the pure metadata conversion.
  const lv::NativeBindingsDx11 eleven{.depth = reinterpret_cast<ID3D11ShaderResourceView*>(1),
                                     .motion = reinterpret_cast<ID3D11ShaderResourceView*>(2)};
  const lv::NativeBindingsDx12 twelve{.depth = {.resource = reinterpret_cast<ID3D12Resource*>(1)},
                                     .motion = {.resource = reinterpret_cast<ID3D12Resource*>(2)}};
  const auto a = lv::NativeConstants(metadata, eleven);
  const auto b = lv::NativeConstants(metadata, twelve);
  assert(a.flags == (lv::HAS_DEPTH | lv::REVERSED_KNOWN | lv::REVERSED | lv::HAS_MOTION));
  assert(a.flags == b.flags && a.depth_rect == b.depth_rect && a.motion_rect == b.motion_rect
         && a.motion_to_uv_y == b.motion_to_uv_y);
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int dev = 1;
#else
  constexpr int dev = 0;
#endif
  std::printf("PASS layer-view-native evidence=CPU dev=%d\n", dev);
}
