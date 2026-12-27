/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend {

enum class DepthPolicy : uint32_t {
  FIXED_PLANE = 0,
  EVERY_FRAME = 1,
  INTERMITTENT = 2,
};

}  // namespace renodx::addons::dlss5::temporal_backend
