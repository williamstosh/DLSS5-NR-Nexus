/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace renodx::addons::dlss5::ui::menu_navigation {

// Page identifiers are independent of display order and legacy profile reset targets.
enum class Page : uint8_t { OVERVIEW = 0, NEURAL_RENDERING = 1, DIAGNOSTICS = 2, GENERAL = 3, FRAME_GENERATION = 4, UPSCALING = 5 };
inline constexpr std::array kPageOrder{Page::OVERVIEW, Page::NEURAL_RENDERING, Page::UPSCALING, Page::FRAME_GENERATION, Page::GENERAL, Page::DIAGNOSTICS};
inline constexpr const char* kPageNames[]{"Overview", "Neural Rendering", "Upscaling", "Frame Gen", "General", "Diagnostics"};

constexpr int PagePosition(Page page) {
  for (size_t index = 0; index < kPageOrder.size(); ++index) {
    if (kPageOrder[index] == page) return static_cast<int>(index);
  }
  return 0;
}

constexpr Page PageAt(int index) {
  return (index >= 0 && index < static_cast<int>(kPageOrder.size()) ? kPageOrder[index] : Page::OVERVIEW);
}

// Keep historic transaction IDs 0-4 for imported/legacy callers; new page
// resets never edit saved slots or unrelated pages.
inline constexpr int kResetUpscaling = 5;
inline constexpr int kResetGeneral = 6;
inline constexpr int kResetNr = 7;
inline constexpr int kResetFrameGen = 8;
constexpr bool IsPageReset(int target) {
  return target >= kResetUpscaling && target <= kResetFrameGen;
}
constexpr std::optional<int> ResetTarget(Page page) {
  switch (page) {
    case Page::OVERVIEW: return {};
    case Page::NEURAL_RENDERING: return kResetNr;
    case Page::GENERAL: return kResetGeneral;
    case Page::UPSCALING: return kResetUpscaling;
    case Page::FRAME_GENERATION: return kResetFrameGen;
    case Page::DIAGNOSTICS: return {};
  }
  return {};
}

}  // namespace renodx::addons::dlss5::ui::menu_navigation
