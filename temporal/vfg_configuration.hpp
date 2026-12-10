/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::vfg {

inline constexpr uint32_t MIN_MULTIPLIER = 2;
inline constexpr uint32_t MAX_MULTIPLIER = 8;
inline constexpr uint32_t DEFAULT_MULTIPLIER = MIN_MULTIPLIER;
inline constexpr uint32_t MAX_OUTPUT_SLOTS = MAX_MULTIPLIER - 1;

}  // namespace renodx::addons::dlss5::temporal_backend::vfg
