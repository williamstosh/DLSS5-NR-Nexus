/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>
#include <Xinput.h>

#include <array>
#include <bit>
#include <cstddef>
#include <optional>
#include <cstdint>
#include <string>
#include <string_view>

namespace renodx::addons::dlss5::ui::controller {

// XInput exposes analog triggers separately from the 16-bit digital buttons.
inline constexpr uint32_t kLeftTrigger = 0x10000u;
inline constexpr uint32_t kRightTrigger = 0x20000u;
inline constexpr uint32_t kButtons = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN
    | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK
    | XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB | XINPUT_GAMEPAD_LEFT_SHOULDER
    | XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y
    | kLeftTrigger | kRightTrigger;
inline constexpr uint32_t kDefaultChord = 0x30u;
static_assert(kDefaultChord == (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK));
constexpr bool ValidChord(uint32_t buttons) {
  return buttons == 0 || ((buttons & ~kButtons) == 0 && std::popcount(buttons) >= 2);
}

inline constexpr size_t kShortcutCount = 8;
inline constexpr size_t kMenuShortcut = 7;
enum class ShortcutAction : size_t { NR, SCREENSHOT, OFFICIAL, CUSTOM, MONITOR, MONITOR_MODE, FG, MENU };
using ShortcutBindings = std::array<uint32_t, kShortcutCount>;
inline constexpr std::optional<size_t> ConflictingShortcut(const ShortcutBindings& bindings, uint32_t candidate, size_t action) {
  if (candidate == 0) return std::nullopt;
  for (size_t i = 0; i < bindings.size(); ++i) {
    if (i != action && bindings[i] == candidate) return i;
  }
  return std::nullopt;
}

inline bool ShortcutOwns(const ShortcutBindings& bindings, size_t index) {
  const auto chord = bindings[index];
  if (!chord || !ValidChord(chord)) return false;
  if (index != kMenuShortcut && chord == bindings[kMenuShortcut]) return false;
  for (size_t i = 0; i < index && index != kMenuShortcut; ++i) if (bindings[i] == chord) return false;
  return true;
}

inline uint32_t MatchingShortcutButtons(uint32_t physical, const ShortcutBindings& bindings) {
  uint32_t result = 0;
  for (const auto chord : bindings) {
    if (chord && ValidChord(chord) && (physical & chord) == chord) result |= chord;
  }
  return result;
}

inline std::string_view ButtonName(uint32_t bit, uint32_t style) {
  switch (bit) {
    case XINPUT_GAMEPAD_A: return style == 2 ? "Cross" : style >= 3 ? "B" : "A";
    case XINPUT_GAMEPAD_B: return style == 2 ? "Circle" : style >= 3 ? "A" : "B";
    case XINPUT_GAMEPAD_X: return style == 2 ? "Square" : style >= 3 ? "Y" : "X";
    case XINPUT_GAMEPAD_Y: return style == 2 ? "Triangle" : style >= 3 ? "X" : "Y";
    case XINPUT_GAMEPAD_LEFT_SHOULDER: return style == 2 ? "L1" : style >= 3 ? "L" : "LB";
    case XINPUT_GAMEPAD_RIGHT_SHOULDER: return style == 2 ? "R1" : style >= 3 ? "R" : "RB";
    case kLeftTrigger: return style == 2 ? "L2" : style >= 3 ? "ZL" : "LT";
    case kRightTrigger: return style == 2 ? "R2" : style >= 3 ? "ZR" : "RT";
    case XINPUT_GAMEPAD_LEFT_THUMB: return style == 2 ? "L3" : style >= 3 ? "L" : "LS";
    case XINPUT_GAMEPAD_RIGHT_THUMB: return style == 2 ? "R3" : style >= 3 ? "R" : "RS";
    case XINPUT_GAMEPAD_START: return style == 2 ? "Options" : style >= 3 ? "+" : "Menu";
    case XINPUT_GAMEPAD_BACK: return style == 2 ? "Share / Create" : style >= 3 ? "-" : "View";
    case XINPUT_GAMEPAD_DPAD_UP: return "D ↑";
    case XINPUT_GAMEPAD_DPAD_DOWN: return "D ↓";
    case XINPUT_GAMEPAD_DPAD_LEFT: return "D ←";
    case XINPUT_GAMEPAD_DPAD_RIGHT: return "D →";
    default: return "";
  }
}
inline std::string ChordName(uint32_t buttons, uint32_t style) {
  std::string output;
  for (uint32_t bit = 1; bit <= kRightTrigger; bit <<= 1) {
    if (!(buttons & bit)) continue;
    if (!output.empty()) output += " + ";
    output += ButtonName(bit, style);
  }
  return output;
}

}  // namespace renodx::addons::dlss5::ui::controller
