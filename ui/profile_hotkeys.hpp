/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "hotkey_chord.hpp"

namespace renodx::addons::dlss5::ui {
struct ProfileKeyEdge : hotkey::Edge {
  bool Poll(std::uint32_t key, bool on, bool down, bool permitted, bool overlay = false,
            std::uint32_t modifiers = 0, bool other_down = false) {
    return hotkey::Edge::Poll(key, down, modifiers, on, permitted, overlay, other_down);
  }
};

template <std::size_t Count = 4>
inline bool HotkeyConflict(const std::array<std::uint32_t, Count>& keys,
                           const std::array<bool, Count>& enabled, std::size_t action) {
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (i != action && enabled[i] && hotkey::BindingsOverlap(keys[i], keys[action])) return true;
  }
  return false;
}
}  // namespace renodx::addons::dlss5::ui
