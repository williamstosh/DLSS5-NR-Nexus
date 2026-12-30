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

struct Sample {
  bool connected = false;
  DWORD index = 0;
  uint32_t buttons = 0;
  float lx = 0.f, ly = 0.f, rx = 0.f, ry = 0.f;
  float lt = 0.f, rt = 0.f;
};

// XInput exposes analog triggers separately from the 16-bit digital buttons.
inline constexpr uint32_t kLeftTrigger = 0x10000u;
inline constexpr uint32_t kRightTrigger = 0x20000u;
// Public GameInput v4 named controls. Keep the complete binding mask
// within 24 bits because the existing settings API stores an exact float.
inline constexpr uint32_t kPaddleLeft1 = 0x40000u;
inline constexpr uint32_t kPaddleLeft2 = 0x80000u;
inline constexpr uint32_t kPaddleRight1 = 0x100000u;
inline constexpr uint32_t kPaddleRight2 = 0x200000u;
inline constexpr uint32_t kSystemGuide = 0x400000u;
inline constexpr uint32_t kSystemShare = 0x800000u;
// XInput has no public C button. Use an otherwise unassigned WORD slot for
// this named GameInput control, explicitly excluded from ordinary XInput reads.
inline constexpr uint32_t kGamepadC = 0x0800u;
inline constexpr uint32_t kLastButton = kSystemShare;
inline constexpr uint32_t kExtendedButtons = kPaddleLeft1|kPaddleLeft2|kPaddleRight1|kPaddleRight2|kSystemGuide|kSystemShare|kGamepadC;
inline constexpr uint32_t kButtons = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN
    | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK
    | XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB | XINPUT_GAMEPAD_LEFT_SHOULDER
    | XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y
    | kLeftTrigger | kRightTrigger | kPaddleLeft1 | kPaddleLeft2 | kPaddleRight1 | kPaddleRight2 | kSystemGuide | kSystemShare | kGamepadC;
static_assert(kButtons < (1u << 24));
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

constexpr bool IsPlayStationStyle(uint32_t style) { return style == 2 || style == 5; }
constexpr bool IsNintendoStyle(uint32_t style) { return style == 3 || style == 4 || style == 6; }
inline std::string_view ButtonName(uint32_t bit, uint32_t style) {
  switch (bit) {
    case XINPUT_GAMEPAD_A: return IsPlayStationStyle(style) ? "Cross" : IsNintendoStyle(style) ? "B" : "A";
    case XINPUT_GAMEPAD_B: return IsPlayStationStyle(style) ? "Circle" : IsNintendoStyle(style) ? "A" : "B";
    case XINPUT_GAMEPAD_X: return IsPlayStationStyle(style) ? "Square" : IsNintendoStyle(style) ? "Y" : "X";
    case XINPUT_GAMEPAD_Y: return IsPlayStationStyle(style) ? "Triangle" : IsNintendoStyle(style) ? "X" : "Y";
    case XINPUT_GAMEPAD_LEFT_SHOULDER: return IsPlayStationStyle(style) ? "L1" : IsNintendoStyle(style) ? "L" : "LB";
    case XINPUT_GAMEPAD_RIGHT_SHOULDER: return IsPlayStationStyle(style) ? "R1" : IsNintendoStyle(style) ? "R" : "RB";
    case kLeftTrigger: return IsPlayStationStyle(style) ? "L2" : IsNintendoStyle(style) ? "ZL" : "LT";
    case kRightTrigger: return IsPlayStationStyle(style) ? "R2" : IsNintendoStyle(style) ? "ZR" : "RT";
    case XINPUT_GAMEPAD_LEFT_THUMB: return IsPlayStationStyle(style) ? "L3" : IsNintendoStyle(style) ? "L" : "LS";
    case XINPUT_GAMEPAD_RIGHT_THUMB: return IsPlayStationStyle(style) ? "R3" : IsNintendoStyle(style) ? "R" : "RS";
    case XINPUT_GAMEPAD_START: return IsPlayStationStyle(style) ? "Options" : IsNintendoStyle(style) ? "+" : "Menu";
    case XINPUT_GAMEPAD_BACK: return style == 5 ? "Share" : style == 2 ? "Create" : IsNintendoStyle(style) ? "-" : "View";
    case kPaddleLeft1: return style == 6 ? "GL" : "PL1";
    case kPaddleLeft2: return "PL2";
    case kPaddleRight1: return style == 6 ? "GR" : "PR1";
    case kPaddleRight2: return "PR2";
    case kSystemGuide: return IsPlayStationStyle(style) ? "PS" : IsNintendoStyle(style) ? "Home" : "Guide";
    case kSystemShare: return IsPlayStationStyle(style) ? "Share" : IsNintendoStyle(style) ? "Capture" : "Share";
    case kGamepadC: return "C";
    case XINPUT_GAMEPAD_DPAD_UP: return "D ↑";
    case XINPUT_GAMEPAD_DPAD_DOWN: return "D ↓";
    case XINPUT_GAMEPAD_DPAD_LEFT: return "D ←";
    case XINPUT_GAMEPAD_DPAD_RIGHT: return "D →";
    default: return "";
  }
}
inline std::string ChordName(uint32_t buttons, uint32_t style) {
  std::string output;
  for (uint32_t bit = 1; bit <= kLastButton; bit <<= 1) {
    if (!(buttons & bit)) continue;
    if (!output.empty()) output += " + ";
    output += ButtonName(bit, style);
  }
  return output;
}

}  // namespace renodx::addons::dlss5::ui::controller
