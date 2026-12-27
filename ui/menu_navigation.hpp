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

constexpr std::optional<int> ResetTarget(Page page) {
  switch (page) {
    case Page::OVERVIEW: return {};
    case Page::NEURAL_RENDERING: return 1;
    case Page::GENERAL: return 2;
    case Page::UPSCALING: return 5;
    case Page::FRAME_GENERATION: return 4;
    case Page::DIAGNOSTICS: return {};
  }
  return {};
}

}  // namespace renodx::addons::dlss5::ui::menu_navigation
