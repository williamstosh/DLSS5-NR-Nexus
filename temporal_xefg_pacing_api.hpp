/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {

// One source can supply a base plus up to five XeSS-FG interpolation phases.
inline constexpr uint32_t MAX_OUTPUT_INTERPOLATIONS = 5;

// The saved preference is distinct from the writer observed for a completed group.
enum class PacingMode : uint8_t { AUTO = 0, INTEL_SDK = 1, NEXUS_SOFTWARE = 3, STREAMLINE = 4 };
enum class PacingAdmission : uint8_t { NEXUS, INTEL_SDK, SDK_PREFERRED, UNSUPPORTED, STREAMLINE };

constexpr bool SupportsSoftwarePacedOutputCount(uint32_t outputs) noexcept {
  return outputs >= 3 && outputs <= MAX_OUTPUT_INTERPOLATIONS + 1;
}

constexpr bool RequestsNexusSoftwarePacing(PacingMode mode, uint32_t interpolations) noexcept {
  return mode == PacingMode::NEXUS_SOFTWARE && SupportsSoftwarePacedOutputCount(interpolations + 1);
}

constexpr bool AllowsNexusSoftwarePacing(PacingMode mode, uint32_t interpolations) noexcept {
  return (mode == PacingMode::AUTO || mode == PacingMode::NEXUS_SOFTWARE)
      && SupportsSoftwarePacedOutputCount(interpolations + 1);
}

constexpr PacingAdmission ResolvePacingAdmission(PacingMode mode, uint32_t interpolations) noexcept {
  if (interpolations <= 1 && mode != PacingMode::STREAMLINE) return PacingAdmission::NEXUS;
  switch (mode) {
    case PacingMode::STREAMLINE: return PacingAdmission::STREAMLINE;
    case PacingMode::AUTO: return PacingAdmission::SDK_PREFERRED;
    case PacingMode::INTEL_SDK: return PacingAdmission::INTEL_SDK;
    case PacingMode::NEXUS_SOFTWARE:
      return RequestsNexusSoftwarePacing(mode, interpolations) ? PacingAdmission::NEXUS : PacingAdmission::UNSUPPORTED;
  }
  return PacingAdmission::UNSUPPORTED;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
