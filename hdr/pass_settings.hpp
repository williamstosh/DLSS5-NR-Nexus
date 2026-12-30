/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::hdr {

struct PassSettings {
  uint32_t mode = 0;
  uint32_t output = 1;
  uint32_t flags = 0;
  uint32_t reserved = 0;
  float peak_nits = 1000.f;
  float paper_white_nits = 203.f;
  float highlight_strength = 1.f;
  float saturation = 1.f;
  float contrast = 1.f;
  float hud_protection = 0.f;
  float hans_strength = 1.f;
  float reserved1 = 0.f;
};
static_assert(sizeof(PassSettings) == 12 * sizeof(uint32_t));

}  // namespace renodx::addons::dlss5::hdr
