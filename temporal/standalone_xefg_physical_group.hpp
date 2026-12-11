/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {

// The physical writer records accepted phases for one frozen source. An SDK
// count can identify a retained range but is never a physical acceptance.
class PhysicalGroup {
 public:
  static constexpr uint32_t MAX_PICTURES = 8;
  struct Time {
    int64_t returned = 0, entered = 0;
    PacingOwner owner = PacingOwner::UNCONFIRMED;
  };
  struct Snapshot {
    std::array<Time, MAX_PICTURES> phases;
    uint32_t mask = 0;
  };

  PhysicalGroup(uint64_t epoch, uint64_t sequence, uint64_t color, uint32_t present_id,
                uint32_t multiplier) noexcept
      : epoch(epoch), sequence(sequence), color(color), present_id(present_id), multiplier(multiplier) {}

  // All calls belong to the single physical writer, possibly transferred to
  // the host for the final B. Index zero is B; it closes the accepted range.
  void Accepted(uint32_t phase, int64_t returned, PacingOwner owner = PacingOwner::UNCONFIRMED,
                int64_t entered = 0) noexcept {
    if (phase >= multiplier || phase >= MAX_PICTURES || returned <= 0) return;
    const auto previous = mask_.load(std::memory_order_relaxed);
    const auto bit = 1u << phase;
    if ((previous & (1u | bit)) != 0) return;
    phases_[phase] = {.returned = returned, .entered = entered, .owner = owner};
    mask_.store(previous | bit, std::memory_order_release);
  }

  Snapshot Read() const noexcept {
    Snapshot result{.mask = mask_.load(std::memory_order_acquire)};
    for (uint32_t phase = 0; phase < MAX_PICTURES; ++phase) {
      if ((result.mask & (1u << phase)) != 0) result.phases[phase] = phases_[phase];
    }
    return result;
  }

  const uint64_t epoch, sequence, color;
  const uint32_t present_id, multiplier;
  std::atomic_bool base_accepted{false};  // Existing retained-B writer receipt.

 private:
  std::array<Time, MAX_PICTURES> phases_{};
  std::atomic_uint32_t mask_{0};
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
