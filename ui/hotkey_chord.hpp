/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>

namespace renodx::addons::dlss5::ui::hotkey {

// Keep unmodified bindings identical to the historical Windows VK stored in the INI.
inline constexpr std::uint32_t kCtrl = 0x100, kShift = 0x200, kAlt = 0x400;
inline constexpr std::uint32_t kMods = kCtrl | kShift | kAlt;
inline constexpr std::uint32_t kSuper = 0x800;  // Observed to suppress shortcuts; not a bindable modifier.

constexpr std::uint32_t Base(std::uint32_t binding) { return binding & 0xff; }
constexpr std::uint32_t Modifiers(std::uint32_t binding) { return binding & ~0xffu; }
constexpr std::uint32_t ModifierBit(std::uint32_t vk) {
  switch (vk) {
    case 0x10: case 0xa0: case 0xa1: return kShift;
    case 0x11: case 0xa2: case 0xa3: return kCtrl;
    case 0x12: case 0xa4: case 0xa5: return kAlt;
    case 0x5b: case 0x5c: return kSuper;
    default: return 0;
  }
}
constexpr bool Valid(std::uint32_t binding) {
  const auto vk = Base(binding);
  return vk >= 0x08 && vk <= 0xfe && ModifierBit(vk) == 0 && (Modifiers(binding) & ~kMods) == 0;
}
// Old releases allowed a left/right (or generic) modifier as a complete VK binding.
constexpr bool ValidBinding(std::uint32_t binding) { return Valid(binding) || ModifierBit(binding) != 0; }

constexpr std::uint32_t Chord(std::uint32_t vk, std::uint32_t modifiers) {
  return vk == Base(vk) && (modifiers & ~kMods) == 0 && Valid(vk | modifiers) ? vk | modifiers : 0;
}

// An old generic modifier binding receives either physical side; left and right alone remain distinct.
constexpr bool BindingsOverlap(std::uint32_t a, std::uint32_t b) {
  if (a == 0 || b == 0) return false;
  if (a == b) return true;
  const bool generic = (a >= 0x10 && a <= 0x12) || (b >= 0x10 && b <= 0x12);
  return generic && ModifierBit(a) != 0 && ModifierBit(a) == ModifierBit(b);
}

// ReShade stores its own KeyOverlay as VK,Ctrl,Shift,Alt; SDK string arrays can be NUL-separated.
inline std::uint32_t HostBinding(std::string_view list, std::uint32_t fallback) {
  while (!list.empty() && list.back() == '\0') list.remove_suffix(1);
  std::uint32_t parts[4]{};
  std::size_t count = 0;
  while (!list.empty() && count < 4) {
    const auto [next, ec] = std::from_chars(list.data(), list.data() + list.size(), parts[count++]);
    if (ec != std::errc{}) return fallback;
    list.remove_prefix(static_cast<std::size_t>(next - list.data()));
    if (!list.empty()) {
      if (list.front() != ',' && list.front() != '\0') return fallback;
      list.remove_prefix(1);
    }
  }
  if (!list.empty() || count == 0 || parts[1] > 1 || parts[2] > 1 || parts[3] > 1) return fallback;
  if (parts[0] == 0) return 0;
  if (ModifierBit(parts[0]) && !parts[1] && !parts[2] && !parts[3]) return parts[0];
  const auto binding = Chord(parts[0], parts[1] * kCtrl | parts[2] * kShift | parts[3] * kAlt);
  return binding != 0 ? binding : fallback;
}

// Side bits 0..7 are left/right Shift, Ctrl, Alt and Win. The three extra bits
// represent generic modifiers from input sources that supply no side identity.
inline constexpr std::uint32_t kCaptureModifiers[] = {0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0x5b, 0x5c, 0x10, 0x11, 0x12};

struct ModifierCapture {
  std::uint32_t target = 0, previous = 0, pending = 0;
  bool mixed = false;

  std::uint32_t Poll(std::uint32_t action, std::uint32_t down, bool other) {
    if (action != target) {
      target = action;
      previous = down;
      pending = 0;
      mixed = down != 0;  // A key held before recording started is not a new tap.
      return 0;
    }
    if (down && (other || (down & (down - 1)) != 0 || (previous && down != previous))) mixed = true;
    if (!previous && down && !mixed) pending = down;
    previous = down;
    if (down != 0) return 0;
    const auto released = !other && !mixed ? pending : 0;
    pending = 0;
    mixed = false;
    for (std::size_t i = 0; i < sizeof(kCaptureModifiers) / sizeof(kCaptureModifiers[0]); ++i)
      if (released == (1u << i)) return kCaptureModifiers[i];
    return 0;
  }
};

struct Edge {
  std::uint32_t binding = 0;
  bool enabled = false;
  bool held = true;
  bool input_context = false;
  bool awaiting_context_release = false;

  bool pending_modifier_tap = false;

  void SuppressUntilRelease() {
    awaiting_context_release = true;
    pending_modifier_tap = false;
  }

  bool Poll(std::uint32_t key, bool base_down, std::uint32_t modifiers, bool on, bool permitted, bool overlay,
            bool other_down = false) {
    const bool changed = key != binding || on != enabled;
    binding = key;
    enabled = on;
    const bool pressed = base_down && !held;
    held = base_down;
    if (input_context != overlay || !permitted) {
      input_context = overlay;
      SuppressUntilRelease();
      return false;
    }
    if (awaiting_context_release) {
      if (!base_down) awaiting_context_release = false;
      return false;
    }
    if (changed || !enabled) {
      pending_modifier_tap = false;
      return false;
    }
    if (const auto own_mod = ModifierBit(key); own_mod != 0) {
      // A legacy modifier-only shortcut wins only on release of an uninterrupted solo tap.
      if (other_down || (modifiers & ~own_mod) != 0) pending_modifier_tap = false;
      else if (pressed) pending_modifier_tap = true;
      if (base_down) return false;
      const bool fire = pending_modifier_tap;
      pending_modifier_tap = false;
      return fire;
    }
    // Modifier changes while a base is held are never new presses (including Ctrl+F6 -> F6).
    return pressed && Valid(binding) && Modifiers(binding) == modifiers;
  }
};

}  // namespace renodx::addons::dlss5::ui::hotkey
