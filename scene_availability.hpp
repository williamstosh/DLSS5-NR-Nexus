/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::scene_feed {

enum class Availability : uint8_t { UNKNOWN, INSUFFICIENT, ABSENT, PARTIAL, VALID, LOST };

constexpr const char* Name(Availability availability) {
  switch (availability) {
    case Availability::INSUFFICIENT: return "insufficient";
    case Availability::ABSENT: return "absent";
    case Availability::PARTIAL: return "partial";
    case Availability::VALID: return "valid";
    case Availability::LOST: return "lost";
    default: return "unknown";
  }
}

}  // namespace renodx::addons::dlss5::scene_feed
