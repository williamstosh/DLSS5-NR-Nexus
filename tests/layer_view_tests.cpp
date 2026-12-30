/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include "../ui/layer_view.hpp"

#include <cassert>
#include <cstdio>
#include <cmath>
#include <limits>

namespace lv = renodx::addons::dlss5::ui::layer_view;

int main() {
  lv::Renderer renderer;
  assert(!renderer.Record(nullptr, {}, 0));
  lv::Inputs in{.mode = lv::Mode::ALL, .depth = {{1}, 5, 7, 1600, 900, true},
      .motion = {{2}, 12, 14, 800, 450}, .current = {{3}, 0, 0, 1920, 1080},
      .previous = {{4}, 11, 9, 1920, 1080, true}, .motion_to_uv_x = -1.f / 800.f,
      .motion_to_uv_y = 1.f / 450.f, .depth_direction_known = true, .depth_near_one = true,
      .history = true, .picture_encoding = lv::Encoding::SCRGB, .output_encoding = lv::Encoding::HDR10,
      .opacity = .5f, .target = {5}, .width = 961, .height = 541};
  const auto all = lv::MakeConstants(in);
  assert(all.depth_rect[0] == 5 && all.motion_rect[0] == 12);
  assert(all.depth_rect[2] == 1600 && all.motion_rect[2] == 800);
  assert(all.flags == (lv::HAS_DEPTH | lv::REVERSED_KNOWN | lv::REVERSED | lv::HAS_MOTION | lv::HISTORY
                      | lv::HAS_PICTURE | lv::FLIP_DEPTH | lv::FLIP_PREVIOUS));
  assert(all.motion_to_uv_x < 0 && all.motion_to_uv_y > 0 && all.width == 961 && all.height == 541);
  assert(all.picture_encoding == 1 && all.encoding == 2);
  in.mode = lv::Mode::MOTION;
  const auto motion = lv::MakeConstants(in);
  assert(motion.flags == lv::HAS_MOTION); // no scene color or depth capture required
  in.mode = lv::Mode::DEPTH;
  in.depth_direction_known = false;
  const auto unknown = lv::MakeConstants(in);
  assert(unknown.flags == (lv::HAS_DEPTH | lv::FLIP_DEPTH)); // show as stored, not guessed
  in.mode = lv::Mode::VECTOR_CHECK;
  in.history = false;
  const auto waiting = lv::MakeConstants(in);
  assert(!(waiting.flags & lv::HISTORY) && (waiting.flags & lv::HAS_MOTION));
  in.history = true;
  in.motion_to_uv_x = std::numeric_limits<float>::quiet_NaN();
  const auto missing = lv::MakeConstants(in);
  assert(!(missing.flags & (lv::HAS_MOTION | lv::HISTORY)) && (missing.flags & lv::HAS_PICTURE));
  in.mode = lv::Mode::OFF;
  assert(lv::MakeConstants(in).flags == 0);
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int dev = 1;
#else
  constexpr int dev = 0;
#endif
  std::printf("PASS layer-view evidence=CPU dev=%d\n", dev);
}
