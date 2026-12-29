/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Gamepad mapping adapted from ReShade (Copyright 2014 Patrick Mours).
 * Gamepad event mapping follows ReShade's Windows XInput backend (BSD-3-Clause).
 * Copyright (c) 2014-2025 Omar Cornut (Dear ImGui).
 * Real hosts use their own native Dear ImGui event queue.
 */
#pragma once

#include <windows.h>
#include <Xinput.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "controller_focus.hpp"
#include "../detour_guard.hpp"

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
inline std::atomic_uint32_t menu_chord{kDefaultChord};
inline std::atomic_uint32_t icon_style{0};

constexpr bool ValidChord(uint32_t buttons) {
  return buttons == 0 || ((buttons & ~kButtons) == 0 && std::popcount(buttons) >= 2);
}

struct Sample {
  bool connected = false;
  DWORD index = 0;
  uint32_t buttons = 0;
  float lx = 0.f, ly = 0.f, rx = 0.f, ry = 0.f;
  float lt = 0.f, rt = 0.f;
};

inline Sample FromState(DWORD index, const XINPUT_STATE& state) {
  const auto axis = [](SHORT value, int deadzone) {
    if (std::abs(static_cast<int>(value)) <= deadzone) return 0.f;
    return static_cast<float>(value) / (value < 0 ? 32768.f : 32767.f);
  };
  const auto trigger = [](BYTE value) {
    return value > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? value / 255.f : 0.f;
  };
  const auto& pad = state.Gamepad;
  return {.connected = true, .index = index, .buttons = pad.wButtons & kButtons,
          .lx = axis(pad.sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE),
          .ly = axis(pad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE),
          .rx = axis(pad.sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE),
          .ry = axis(pad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE),
          .lt = trigger(pad.bLeftTrigger), .rt = trigger(pad.bRightTrigger)};
}

struct Edges {
  uint32_t pressed = 0;
  bool toggle = false;
  bool used = false;
};

struct InputState {
  Sample last;
  uint32_t chord = kDefaultChord;
  bool chord_held = true;

  Sample ChordSample(Sample sample) const {
    const auto held = (last.connected && sample.connected && sample.index == last.index ? last.buttons : 0u);
    // A trigger is a deliberate chord press at half travel; keep it down
    // until 40% to avoid repeated toggles near the press point.
    const auto pressed = [&](float value, uint32_t bit) { return value >= ((held & bit) ? .40f : .50f); };
    sample.buttons &= ~(kLeftTrigger | kRightTrigger);
    if (sample.connected && pressed(sample.lt, kLeftTrigger)) {
      sample.buttons |= kLeftTrigger;
    }
    if (sample.connected && pressed(sample.rt, kRightTrigger)) {
      sample.buttons |= kRightTrigger;
    }
    return sample;
  }

  Edges Update(const Sample& sample, uint32_t binding) {
    const bool same_device = last.connected && sample.connected && sample.index == last.index;
    const bool matching = sample.connected && binding != 0 && (sample.buttons & binding) == binding;
    Edges result{
        .pressed = (same_device ? sample.buttons & ~last.buttons : 0u),
        .toggle = same_device && binding == chord && matching && !chord_held,
        .used = same_device && ((sample.buttons & ~last.buttons) != 0
            || std::abs(sample.lx - last.lx) > .15f || std::abs(sample.ly - last.ly) > .15f
            || std::abs(sample.rx - last.rx) > .15f || std::abs(sample.ry - last.ry) > .15f
            || std::abs(sample.lt - last.lt) > .15f || std::abs(sample.rt - last.rt) > .15f)};
    if (matching) result.pressed &= ~binding;
    chord_held = matching;
    chord = binding;
    last = sample;
    return result;
  }
};

// Process-local input arbitration: the game sees a connected, neutral pad
// while Nexus has control. ReShade and Nexus themselves receive the physical
// state. Never change the system controller or the game's bindings.
namespace xinput {
using StateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using KeyFn = DWORD(WINAPI*)(DWORD, DWORD, PXINPUT_KEYSTROKE);
inline constexpr std::array modules{L"xinput1_4.dll", L"xinput1_3.dll", L"xinput1_2.dll",
                                   L"xinput1_1.dll", L"xinput9_1_0.dll", L"xinputuap.dll"};
inline std::atomic_int captured_slot{-1};
// The native ReShade backend polls logical slot zero. Only that host call
// is mapped to the active Nexus controller; game and add-on reads stay native.
inline std::atomic_int native_nav_slot{-1};
inline std::atomic_uint32_t native_nav_block_buttons{0};
// A consumed host transfer or close belongs to its original press until the
// physical controller releases it. Keep this separate from menu-wide capture
// so the game can immediately regain every other button and axis after close.
inline std::atomic_uint32_t held_handoff{0};
inline constexpr unsigned kHandoffSlotShift = std::bit_width(kButtons);
inline void PublishHandoff(DWORD slot, uint32_t buttons) {
  held_handoff.store(buttons ? ((slot + 1u) << kHandoffSlotShift) | buttons : 0u, std::memory_order_release);
}
inline uint32_t HandoffButtons(uint32_t state, DWORD slot) {
  return (state >> kHandoffSlotShift) == slot + 1u ? state & kButtons : 0u;
}
inline void SuppressButtons(XINPUT_GAMEPAD* pad, uint32_t buttons) {
  pad->wButtons &= static_cast<WORD>(~buttons);
  if (buttons & kLeftTrigger) {
    pad->bLeftTrigger = 0;
  }
  if (buttons & kRightTrigger) {
    pad->bRightTrigger = 0;
  }
}
inline std::array<std::atomic_uint32_t, XUSER_MAX_COUNT> capture_epochs{};
inline HMODULE reader_module = nullptr;
inline bool attempted_reader = false;
inline StateFn read_state = nullptr;
inline HMODULE addon_module = nullptr, host_module = nullptr;
inline uint64_t next_refresh = 0;

struct Target {
  void* real = nullptr;
  void* address = nullptr;
  detour_guard::Record record;
};
inline std::array<Target, modules.size() * 3> targets;
inline thread_local bool forwarding = false;

inline void SetCapturedSlot(int slot) {
  const int previous = captured_slot.exchange(slot, std::memory_order_acq_rel);
  if (previous == slot) return;
  // Preserve the game-visible XInput packet sequence across neutralization
  // and restoration. A stationary controller can keep the same real packet
  // number; games may legally cache its state until that packet changes.
  if (previous >= 0) capture_epochs[previous].fetch_add(1u, std::memory_order_release);
  if (slot >= 0) capture_epochs[slot].fetch_add(1u, std::memory_order_release);
}

inline HMODULE CallerModule(const void* address) noexcept {
  static thread_local const void* previous = nullptr;
  static thread_local HMODULE caller = nullptr;
  if (previous != address) {
    caller = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(address), &caller);
    previous = address;
  }
  return caller;
}

template <size_t I>
DWORD WINAPI ReadState(DWORD index, XINPUT_STATE* state) {
  const bool nested = forwarding;
  const auto nav_slot = native_nav_slot.load(std::memory_order_acquire);
  const auto handoff = held_handoff.load(std::memory_order_acquire);
  HMODULE caller = nullptr;
  if (!nested && (nav_slot >= 0 || handoff != 0
      || (index < XUSER_MAX_COUNT && capture_epochs[index].load(std::memory_order_acquire) != 0))) {
    caller = CallerModule(_ReturnAddress());
  }
  const bool host_navigation = !nested && host_module != nullptr && caller == host_module && index == 0 && nav_slot >= 0;
  const DWORD physical_index = (host_navigation ? static_cast<DWORD>(nav_slot) : index);
  forwarding = true;
  const auto result = reinterpret_cast<StateFn>(targets[I].real)(physical_index, state);
  forwarding = nested;
  if (!nested && result == ERROR_SUCCESS && state != nullptr && index < XUSER_MAX_COUNT) {
    if (host_navigation) {
      SuppressButtons(&state->Gamepad, native_nav_block_buttons.load(std::memory_order_acquire)
          | HandoffButtons(handoff, physical_index));
      state->Gamepad.bLeftTrigger = 0;
      state->Gamepad.bRightTrigger = 0;
    } else {
      const auto epoch = capture_epochs[index].load(std::memory_order_acquire);
      if (epoch != 0 && caller != addon_module && caller != host_module) {
        // Preserve game-visible packet changes across capture transitions.
        state->dwPacketNumber += epoch;
        if (epoch & 1u) {
          state->Gamepad = {};
        }
      }
      if (caller != addon_module) {
        SuppressButtons(&state->Gamepad, HandoffButtons(handoff, index));
      }
    }
  }
  return result;
}

template <size_t I>
DWORD WINAPI ReadKey(DWORD index, DWORD reserved, PXINPUT_KEYSTROKE key) {
  const bool nested = forwarding;
  forwarding = true;
  const auto result = reinterpret_cast<KeyFn>(targets[I].real)(index, reserved, key);
  forwarding = nested;
  if (!nested && result == ERROR_SUCCESS && key != nullptr && key->UserIndex < XUSER_MAX_COUNT) {
    const auto handoff = HandoffButtons(held_handoff.load(std::memory_order_acquire), key->UserIndex);
    uint32_t button = 0;
    switch (key->VirtualKey) {
      case VK_PAD_A: button = XINPUT_GAMEPAD_A; break;
      case VK_PAD_B: button = XINPUT_GAMEPAD_B; break;
      case VK_PAD_X: button = XINPUT_GAMEPAD_X; break;
      case VK_PAD_Y: button = XINPUT_GAMEPAD_Y; break;
      case VK_PAD_DPAD_UP: button = XINPUT_GAMEPAD_DPAD_UP; break;
      case VK_PAD_DPAD_DOWN: button = XINPUT_GAMEPAD_DPAD_DOWN; break;
      case VK_PAD_DPAD_LEFT: button = XINPUT_GAMEPAD_DPAD_LEFT; break;
      case VK_PAD_DPAD_RIGHT: button = XINPUT_GAMEPAD_DPAD_RIGHT; break;
      case VK_PAD_START: button = XINPUT_GAMEPAD_START; break;
      case VK_PAD_BACK: button = XINPUT_GAMEPAD_BACK; break;
      case VK_PAD_LTHUMB_PRESS: button = XINPUT_GAMEPAD_LEFT_THUMB; break;
      case VK_PAD_RTHUMB_PRESS: button = XINPUT_GAMEPAD_RIGHT_THUMB; break;
      case VK_PAD_LSHOULDER: button = XINPUT_GAMEPAD_LEFT_SHOULDER; break;
      case VK_PAD_RSHOULDER: button = XINPUT_GAMEPAD_RIGHT_SHOULDER; break;
      case VK_PAD_LTRIGGER: button = kLeftTrigger; break;
      case VK_PAD_RTRIGGER: button = kRightTrigger; break;
      default: break;
    }
    const bool handoff_key = (handoff & button) != 0;
    const bool captured = (capture_epochs[key->UserIndex].load(std::memory_order_acquire) & 1u) != 0;
    if (captured || handoff_key) {
      const auto caller = CallerModule(_ReturnAddress());
      if (caller != addon_module && (handoff_key || caller != host_module)) {
        *key = {};
        return ERROR_EMPTY;
      }
    }
  }
  return result;
}

template <size_t... I>
auto Replacements(std::index_sequence<I...>) {
  return std::array<void*, sizeof...(I)>{
      (I % 3 == 2 ? reinterpret_cast<void*>(&ReadKey<I>) : reinterpret_cast<void*>(&ReadState<I>))...};
}
inline auto replacements = Replacements(std::make_index_sequence<targets.size()>{});

inline Sample Read(HMODULE addon, HMODULE host, DWORD preferred) {
  addon_module = addon;
  host_module = host;
  if (!attempted_reader) {
    attempted_reader = true;
    reader_module = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!reader_module) reader_module = LoadLibraryExW(L"xinput9_1_0.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (reader_module) read_state = reinterpret_cast<StateFn>(GetProcAddress(reader_module, "XInputGetState"));
  }
  if (!read_state) return {};
  for (DWORD offset = 0; offset < XUSER_MAX_COUNT; ++offset) {
    const DWORD slot = (preferred + offset) % XUSER_MAX_COUNT;
    XINPUT_STATE state{};
    if (read_state(slot, &state) == ERROR_SUCCESS) return FromState(slot, state);
  }
  return {};
}

inline void Capture(std::optional<DWORD> index, uint64_t now) {
  if (!index || *index >= XUSER_MAX_COUNT) {
    SetCapturedSlot(-1);
    next_refresh = 0;
    return;
  }
  if (now >= next_refresh) {
    next_refresh = now + 1000;
    for (size_t module = 0; module < modules.size(); ++module) {
      const auto image = GetModuleHandleW(modules[module]);
      if (!image) continue;
      const std::array exports{GetProcAddress(image, "XInputGetState"),
          GetProcAddress(image, MAKEINTRESOURCEA(100)), GetProcAddress(image, "XInputGetKeystroke")};
      for (size_t slot = 0; slot < exports.size(); ++slot) {
        const auto address = reinterpret_cast<void*>(exports[slot]);
        if (!address) continue;
        const size_t index = module * 3 + slot;
        auto& target = targets[index];
        if (target.real) continue;
        // One forwarded export may be shared by several DLLs.
        if (std::ranges::any_of(targets, [&](const Target& t) { return t.address == address && t.real; })) continue;
        target.real = address;
        const detour_guard::Hook hook{.name = "Nexus controller input", .real = &target.real,
            .detour = replacements[index], .record = &target.record};
        size_t failed = 0;
        // AttachAll clears the trampoline on failure or transaction contention.
        // Only remember the installed address after commit so the next refresh can retry.
        if (detour_guard::AttachAll(std::span(&hook, 1), &failed) == 1u) {
          target.address = address;
        }
      }
    }
  }
  SetCapturedSlot(static_cast<int>(*index));
}

template <class OnRemoval>
void Shutdown(bool terminating, OnRemoval on_removal) {
  native_nav_slot = -1;
  native_nav_block_buttons = 0;
  held_handoff = 0;
  SetCapturedSlot(-1);
  if (terminating) return;
  for (size_t index = 0; index < targets.size(); ++index) {
    auto& target = targets[index];
    if (target.real) on_removal(detour_guard::Detach({.name = "Nexus controller input", .real = &target.real,
        .detour = replacements[index], .record = &target.record}));
    target = {};
  }
  for (auto& epoch : capture_epochs) epoch.store(0u, std::memory_order_relaxed);
  if (reader_module) FreeLibrary(reader_module);
  reader_module = nullptr;
  attempted_reader = false;
  read_state = nullptr;
  next_refresh = 0;
}

inline bool Captured() {
  return captured_slot.load(std::memory_order_acquire) >= 0 &&
      std::ranges::any_of(targets, [](const Target& target) { return target.real != nullptr; });
}
}  // namespace xinput

#if defined(NR_NEXUS_TEST_DIRECT_IMGUI)
// This fixture owns and directly links the ImGui context. Production uses
// ReShade's own input backend rather than accessing a compatibility IO's Ctx.
inline void QueueNavigation(ImGuiIO& io, const Sample& sample, bool accept, bool back) {
  constexpr std::array mapping{
      std::pair{ImGuiKey_GamepadDpadUp, XINPUT_GAMEPAD_DPAD_UP},
      std::pair{ImGuiKey_GamepadDpadDown, XINPUT_GAMEPAD_DPAD_DOWN},
      std::pair{ImGuiKey_GamepadDpadLeft, XINPUT_GAMEPAD_DPAD_LEFT},
      std::pair{ImGuiKey_GamepadDpadRight, XINPUT_GAMEPAD_DPAD_RIGHT},
      std::pair{ImGuiKey_GamepadFaceDown, XINPUT_GAMEPAD_A},
      std::pair{ImGuiKey_GamepadFaceRight, XINPUT_GAMEPAD_B}};
  for (auto [key, buttons] : mapping) {
    const bool enabled = (key != ImGuiKey_GamepadFaceDown || accept) && (key != ImGuiKey_GamepadFaceRight || back);
    io.AddKeyAnalogEvent(key, enabled && (sample.buttons & buttons), enabled && (sample.buttons & buttons) ? 1.f : 0.f);
  }
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, -sample.lx > 0.f, (std::max)(0.f, -sample.lx));
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, sample.lx > 0.f, (std::max)(0.f, sample.lx));
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, sample.ly > 0.f, (std::max)(0.f, sample.ly));
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, -sample.ly > 0.f, (std::max)(0.f, -sample.ly));
}

#endif

struct MenuInput {
  InputState input;
  uint64_t next_poll = 0;
  bool owns_nav = false;
  bool old_nav = false, old_gamepad = false;
  ImGuiIO* io = nullptr;
  bool binding_capture = false, capture_released = false;
  uint32_t captured = 0;
  std::optional<uint32_t> binding_ready;
  uint32_t handoff_buttons = 0;
  uint32_t mouse_x = 0, mouse_y = 0;
  bool mouse_sampled = false;

  bool ObserveHandoff(const Sample& sample) {
    const auto previous = handoff_buttons;
    if (!input.last.connected || !sample.connected || input.last.index != sample.index) {
      handoff_buttons = 0;
    } else {
      handoff_buttons &= sample.buttons;
    }
    return previous != handoff_buttons;
  }

  void ConsumeHandoff(uint32_t buttons) {
    // ReShade delivers its current native A before our own sample callback.
    // The native activation or our own closing edge is the proof of the press.
    if (input.last.connected) {
      handoff_buttons |= buttons;
    }
  }

  void PublishHandoff() const {
    xinput::PublishHandoff(input.last.index, handoff_buttons);
  }

  void ActivateNavigation(ImGuiIO& current) {
#if defined(NR_NEXUS_TEST_DIRECT_IMGUI)
    if (!owns_nav || io != &current) {
      io = &current;
      old_nav = (current.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) != 0;
      old_gamepad = (current.BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
      owns_nav = true;
    }
    current.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    current.BackendFlags |= ImGuiBackendFlags_HasGamepad;
#endif
    owns_nav = true;
  }

  void ReleaseNavigation(ImGuiIO& current) {
    if (!owns_nav) return;
#if defined(NR_NEXUS_TEST_DIRECT_IMGUI)
    if (io == &current) {
      QueueNavigation(current, {}, false, false);
      if (!old_nav) current.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
      if (!old_gamepad) current.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    }
#endif
    owns_nav = false;
    io = nullptr;
  }

  void RecordBinding(const Sample& sample) {
    if (!binding_capture) return;
    if (!sample.connected) {
      capture_released = false;
      captured = 0;
      return;
    }
    if (!capture_released) {
      capture_released = sample.buttons == 0;
      return;
    }
    if (sample.buttons == 0) {
      if (ValidChord(captured) && captured != 0) {
        binding_ready = captured;
        binding_capture = false;
      } else if (captured == XINPUT_GAMEPAD_B) {
        binding_capture = false;
      }
      captured = 0;
    } else {
      captured |= sample.buttons;
    }
  }
};
inline MenuInput state;

inline std::string_view ButtonName(uint32_t bit, uint32_t style) {
  switch (bit) {
    case XINPUT_GAMEPAD_A: return style == 2 ? "Cross" : style == 3 ? "B" : "A";
    case XINPUT_GAMEPAD_B: return style == 2 ? "Circle" : style == 3 ? "A" : "B";
    case XINPUT_GAMEPAD_X: return style == 2 ? "Square" : style == 3 ? "Y" : "X";
    case XINPUT_GAMEPAD_Y: return style == 2 ? "Triangle" : style == 3 ? "X" : "Y";
    case XINPUT_GAMEPAD_LEFT_SHOULDER: return style == 2 ? "L1" : style == 3 ? "L" : "LB";
    case XINPUT_GAMEPAD_RIGHT_SHOULDER: return style == 2 ? "R1" : style == 3 ? "R" : "RB";
    case kLeftTrigger: return style == 2 ? "L2" : style == 3 ? "ZL" : "LT";
    case kRightTrigger: return style == 2 ? "R2" : style == 3 ? "ZR" : "RT";
    case XINPUT_GAMEPAD_LEFT_THUMB: return "L3";
    case XINPUT_GAMEPAD_RIGHT_THUMB: return "R3";
    case XINPUT_GAMEPAD_START: return style == 2 ? "Options" : style == 3 ? "+" : "Menu";
    case XINPUT_GAMEPAD_BACK: return style == 2 ? "Share" : style == 3 ? "-" : "View";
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

