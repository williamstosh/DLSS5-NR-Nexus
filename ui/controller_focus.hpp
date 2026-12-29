/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#if __has_include(<deps/imgui/imgui.h>)
#include <deps/imgui/imgui.h>
#else
#include <imgui.h>
#endif

namespace renodx::addons::dlss5::ui::controller {
inline bool gamepad_mode = false;
inline float right_stick_y = 0.f;

// Only while a controller is the effective input device, track native
// focusable controls to retain logical focus during host and width changes.
struct FocusCandidate {
  size_t key;
  ImGuiID id;
  ImDrawList* window;
  ImVec2 lo, hi;
  bool visible;
};
struct FocusState {
  int page = -1;
  bool first_visible = true;
  std::optional<size_t> selected, requested;
  std::string_view setting;
  std::vector<FocusCandidate> candidates;
  ImDrawList* scrolling = nullptr;
  float delta = 0.f;
};
inline FocusState focus;

struct SettingScope {
  std::string_view previous;
  explicit SettingScope(std::string_view key) : previous(focus.setting) { focus.setting = key; }
  ~SettingScope() { focus.setting = previous; }
};

inline void BeginFocus(int page, bool transfer) {
  if (!gamepad_mode) return;
  if (focus.page != page) {
    focus.selected.reset();
    focus.requested.reset();
    focus.page = page;
    focus.first_visible = true;
  } else if (transfer) {
    focus.requested = focus.selected;
    focus.first_visible = !focus.selected.has_value();
  }
  focus.candidates.clear();
  focus.scrolling = nullptr;
  focus.delta = 0.f;
}

// A compatibility ImGuiIO can expose a context pointer whose private
// fields have a different layout. Use the negotiated public functions.
inline void Track(std::string_view local, unsigned index = 0, bool enabled = true) {
  if (!gamepad_mode || !enabled) return;
  const auto id = ImGui::GetItemID();
  if (!id) return;
  const auto hash = std::hash<std::string_view>{};
  size_t key = hash(focus.setting) ^ (hash(local) + 0x9e3779b9u + (hash(focus.setting) << 6));
  key ^= index + 0x9e3779b9u + (key << 6);
  const bool visible = ImGui::IsItemVisible();
  focus.candidates.push_back({key, id, ImGui::GetWindowDrawList(),
                             ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), visible});
  if (focus.first_visible && visible) {
    focus.first_visible = false;
    focus.requested = key;
  }
  if (ImGui::IsItemFocused()) {
    focus.selected = key;
    if (focus.requested == key) focus.requested.reset();
  }
  if (focus.requested == key && visible) {
    ImGui::SetKeyboardFocusHere(-1);
  }
}

inline void Scroll() {
  if (!gamepad_mode || std::abs(right_stick_y) < .01f) return;
  const float current = ImGui::GetScrollY();
  const float desired = std::clamp(current - right_stick_y * ImGui::GetFontSize() * 26.f
      * ImGui::GetIO().DeltaTime, 0.f, ImGui::GetScrollMaxY());
  if (desired == current) return;
  focus.scrolling = ImGui::GetWindowDrawList();
  focus.delta = desired - current;
  ImGui::SetScrollY(desired);
}

inline void FinishScroll() {
  if (!gamepad_mode) return;
  if (!focus.scrolling) {
    if (focus.requested && std::ranges::none_of(focus.candidates, [](const FocusCandidate& candidate) {
          return candidate.visible && candidate.key == focus.requested;
        })) {
      // A conditional control can disappear between page/host/locale
      // changes. Find a real visible replacement, rather than trapping A
      // on an obsolete request identity.
      const auto next = std::ranges::find_if(focus.candidates, [](const FocusCandidate& candidate) {
        return candidate.visible;
      });
      focus.requested = next == focus.candidates.end() ? std::optional<size_t>{} : std::optional{next->key};
      focus.first_visible = next == focus.candidates.end();
    }
    return;
  }
  const auto visible = [&](const FocusCandidate& candidate) {
    // The child can be clipped by its parent, padding and scrollbars. Query
    // the negotiated host's actual clip instead of comparing to its outer
    // window rectangle. Two interior points test the entire vertical span.
    const float x = (candidate.lo.x + candidate.hi.x) * .5f;
    const ImVec2 top(x, candidate.lo.y - focus.delta + .5f);
    const ImVec2 bottom(x, candidate.hi.y - focus.delta - .5f);
    return ImGui::IsRectVisible(top, top) && ImGui::IsRectVisible(bottom, bottom);
  };
  const auto active = std::ranges::find_if(focus.candidates, [&](const auto& candidate) {
    return candidate.key == focus.selected;
  });
  if (active != focus.candidates.end()
      && (active->window != focus.scrolling || visible(*active))) return;
  // Choose the item nearest the entering viewport edge without changing the
  // setting selected by a prior A press.
  const FocusCandidate* best = nullptr;
  for (const auto& candidate : focus.candidates) {
    if (candidate.window != focus.scrolling || !visible(candidate)) continue;
    if (!best || (focus.delta > 0.f ? candidate.lo.y < best->lo.y
                                     : candidate.hi.y > best->hi.y)) best = &candidate;
  }
  if (best) focus.requested = best->key;
}

}  // namespace renodx::addons::dlss5::ui::controller
