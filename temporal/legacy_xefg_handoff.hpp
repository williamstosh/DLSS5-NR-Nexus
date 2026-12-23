/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::legacy_xefg {

// These observations describe a single factory invocation, never the lifetime of another window.
enum class Creation : uint8_t { NO_RESOURCES, RETIRED, OUTSTANDING };
enum class Delivery : uint8_t { NONE, BASE_ONLY, INTERPOLATED, UNKNOWN };

struct Identity {
  uintptr_t window = 0;
  uint64_t generation = 0;
  uint64_t request = 0;
  constexpr explicit operator bool() const noexcept { return window && generation && request; }
  constexpr bool operator==(const Identity&) const = default;
};

struct Retirement {
  Creation resources = Creation::OUTSTANDING;
  Delivery delivery = Delivery::UNKNOWN;
  bool competing_output = true;
};

// Only constructed for the historical B=1/Streamline request. No explicit B=3 or B=2
// request acquires fallback rights. A failed Present never replays the application frame.
class Attempt {
 public:
  explicit constexpr Attempt(Identity id) noexcept : id_(id) {}
  constexpr bool Confirm(Identity current, Delivery delivery) noexcept {
    if (!Matches(current) || resolved_ || delivery != Delivery::INTERPOLATED) return false;
    resolved_ = true;
    return true;
  }
  constexpr bool TakeFallback(Identity current, Retirement receipt) noexcept {
    if (!Matches(current) || resolved_ || receipt.resources == Creation::OUTSTANDING
        || receipt.delivery != Delivery::NONE || receipt.competing_output) return false;
    resolved_ = true;
    return true;
  }
 private:
  constexpr bool Matches(Identity current) const noexcept { return static_cast<bool>(id_) && id_ == current; }
  Identity id_;
  bool resolved_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::legacy_xefg
