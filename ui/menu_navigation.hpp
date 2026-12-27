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
enum class Page : uint8_t { QUALITY = 0, MULTIPASS = 1, DIAGNOSTICS = 2, GENERAL = 3, FRAME_GENERATION = 4 };
inline constexpr std::array kPageOrder{Page::QUALITY, Page::MULTIPASS, Page::FRAME_GENERATION, Page::DIAGNOSTICS, Page::GENERAL};
inline constexpr const char* kPageNames[]{"Quality", "Multi-Pass", "Frame generation", "Diagnostics", "General"};

constexpr int PagePosition(Page page) {
  for (size_t index = 0; index < kPageOrder.size(); ++index) {
    if (kPageOrder[index] == page) return static_cast<int>(index);
  }
  return 0;
}

constexpr Page PageAt(int index) {
  return (index >= 0 && index < static_cast<int>(kPageOrder.size()) ? kPageOrder[index] : Page::QUALITY);
}

constexpr std::optional<int> ResetTarget(Page page) {
  switch (page) {
    case Page::QUALITY: return 0;
    case Page::MULTIPASS: return 1;
    case Page::GENERAL: return 2;
    case Page::FRAME_GENERATION: return 4;
    case Page::DIAGNOSTICS: return {};
  }
  return {};
}

}  // namespace renodx::addons::dlss5::ui::menu_navigation
