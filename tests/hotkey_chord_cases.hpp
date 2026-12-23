/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>

#include "ui/hotkey_chord.hpp"

template <typename Check>
void RunHotkeyChordCases(const Check& check) {
  namespace keys = renodx::addons::dlss5::ui::hotkey;
  constexpr unsigned key = 'K';
  constexpr unsigned ctrl_shift = keys::kCtrl | keys::kShift;
  constexpr unsigned all = ctrl_shift | keys::kAlt;
  const std::array<unsigned, 4> bindings = {key, keys::Chord(key, keys::kCtrl),
                                            keys::Chord(key, ctrl_shift), keys::Chord(key, all)};
  check(keys::Base(bindings[3]) == key && keys::Modifiers(bindings[3]) == all
            && keys::Valid(bindings[3]) && keys::Modifiers(key) == 0 && !keys::Valid(0),
        "old single keys and multi-modifier bindings share one encoding");
  constexpr char host_keys[] = "75\0" "1\0" "1\0" "0";
  check(keys::HostBinding("75,1,1,0", 0) == bindings[2]
            && keys::HostBinding({host_keys, sizeof(host_keys) - 1}, 0) == bindings[2]
            && keys::HostBinding("75", 0) == key && keys::HostBinding("0,0,0,0", 36) == 0,
        "host overlay VK and modifier flags load from both INI and ReShade API representations");
  for (const unsigned vk : {0x10u, 0x11u, 0x12u, 0xa0u, 0xa1u, 0xa2u, 0xa3u, 0xa4u, 0xa5u, 0x5bu, 0x5cu}) {
    check(keys::ValidBinding(vk) && !keys::ValidBinding(vk | keys::kShift),
          "standalone modifier keys are valid bindings but cannot also be a decorated primary key");
  }
  for (const unsigned generic : {0x10u, 0x11u, 0x12u}) {
    const unsigned left = 0xa0u + (generic - 0x10u) * 2;
    check(keys::BindingsOverlap(generic, left) && keys::BindingsOverlap(left + 1, generic)
              && !keys::BindingsOverlap(left, left + 1) && !keys::BindingsOverlap(generic, bindings[1]),
          "either side overlaps a generic modifier; two specific sides and a chord stay distinct");
  }
  check(!keys::BindingsOverlap(0, 0) && !keys::BindingsOverlap(bindings[0], bindings[1])
            && keys::BindingsOverlap(bindings[2], bindings[2]),
        "unbound actions never collide; complete chords match exactly");
  for (bool overlay : {false, true}) {
    keys::Edge legacy;
    const auto ctrl = [&](bool held, bool other, bool permitted = true) {
      return legacy.Poll(0xa2u, held, held ? keys::kCtrl : 0u, true, permitted, overlay, other);
    };
    ctrl(false, false);
    ctrl(false, false);
    check(!ctrl(true, false) && ctrl(false, false), "a legacy Ctrl action fires once on clean release");
    check(!ctrl(true, false) && !ctrl(true, true) && !ctrl(true, false) && !ctrl(false, false),
          "using Ctrl with another key suppresses the legacy Ctrl action on release");
    check(!ctrl(true, false) && !ctrl(true, false, false) && !ctrl(false, false),
          "a legacy modifier held across focus loss cannot replay its tap");
    std::array<keys::Edge, 4> edges{};
    const auto poll = [&](bool down, unsigned mods, bool permitted = true) {
      unsigned result = 0;
      for (size_t index = 0; index < edges.size(); ++index) {
        if (edges[index].Poll(bindings[index], down, mods, true, permitted, overlay)) result |= 1u << index;
      }
      return result;
    };
    poll(false, 0);
    poll(false, 0);
    check(poll(true, keys::kCtrl) == 2 && poll(true, ctrl_shift) == 0 && poll(true, 0) == 0,
          "modifier changes on a held base key do not create another action");
    poll(false, all);
    check(poll(true, all) == 8 && poll(true, all) == 0,
          "only the exact three-modifier binding fires once");
    poll(false, keys::kShift);
    check(poll(true, keys::kShift) == 0 && poll(true, 0) == 0, "an extra modifier suppresses a single key");
    poll(false, 0);
    check(poll(true, 0) == 1, "a fresh unmodified key still works");
    poll(false, ctrl_shift);
    check(poll(true, ctrl_shift, false) == 0 && poll(true, ctrl_shift) == 0,
          "a blocked edge is consumed instead of being replayed after capture");
    poll(false, ctrl_shift);
    check(poll(true, ctrl_shift) == 4, "a fresh two-modifier chord rearms");
  }
}
