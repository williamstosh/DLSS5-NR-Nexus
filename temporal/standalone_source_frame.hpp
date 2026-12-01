/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend {

// Observed before the first applicable edit. A matching guide history alone
// cannot establish which application submission produced the closed base.
struct StandaloneSourceFrame {
  uintptr_t frontend = 0, application_color = 0;
  uint64_t buffer_generation = 0, application_attempt = 0;
  uint64_t source_epoch = 0, source_sequence = 0;
  bool complete_scene = false;

  bool Matches(uintptr_t chain, uintptr_t color, uint64_t generation, uint64_t attempt,
               uint64_t epoch, uint64_t sequence) const {
    return complete_scene && chain != 0 && color != 0 && generation != 0 && attempt != 0
           && epoch != 0 && sequence != 0 && frontend == chain && application_color == color
           && buffer_generation == generation && application_attempt == attempt
           && source_epoch == epoch && source_sequence == sequence;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend
