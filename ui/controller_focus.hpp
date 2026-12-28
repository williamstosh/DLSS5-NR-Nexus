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

#if __has_include(<deps/imgui/imgui_internal.h>)
#include <deps/imgui/imgui_internal.h>
#else
#include <imgui_internal.h>
#endif

namespace renodx::addons::dlss5::ui::controller {
inline bool gamepad_mode = false;
inline float right_stick_y = 0.f;

// Only while a controller is the effective input device, track native
// focusable controls to retain logical focus during host and width changes.
struct FocusCandidate {
  size_t key;
  ImGuiID id;
  ImGuiWindow* window;
  ImRect bounds;
};
struct FocusState {
  int page = -1;
  std::optional<size_t> selected, requested;
  std::string_view setting;
  std::vector<FocusCandidate> candidates;
  ImGuiWindow* scrolling = nullptr;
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
  } else if (transfer && focus.selected) {
    focus.requested = focus.selected;
  }
  focus.candidates.clear();
  focus.scrolling = nullptr;
  focus.delta = 0.f;
}

inline void Track(std::string_view local, unsigned index = 0) {
  if (!gamepad_mode) return;
  auto* context = ImGui::GetIO().Ctx;
  if (!context || !context->CurrentWindow) return;
  const auto& item = context->LastItemData;
  if (!item.ID || (item.ItemFlags & (ImGuiItemFlags_Disabled | ImGuiItemFlags_NoNav))) return;
  // Keep the setting identity independent of the ImGui window and locale.
  const auto hash = std::hash<std::string_view>{};
  size_t key = hash(focus.setting) ^ (hash(local) + 0x9e3779b9u + (hash(focus.setting) << 6));
  key ^= index + 0x9e3779b9u + (key << 6);
  focus.candidates.push_back({key, item.ID, context->CurrentWindow, item.NavRect});
  if (ImGui::IsItemFocused()) {
    focus.selected = key;
    if (focus.requested == key) focus.requested.reset();
  }
  if (focus.requested == key && ImGui::IsItemVisible()) ImGui::SetKeyboardFocusHere(-1);
}

inline void Scroll() {
  if (!gamepad_mode || std::abs(right_stick_y) < .01f) return;
  const float current = ImGui::GetScrollY();
  const float desired = std::clamp(current - right_stick_y * ImGui::GetFontSize() * 26.f
      * ImGui::GetIO().DeltaTime, 0.f, ImGui::GetScrollMaxY());
  if (desired == current) return;
  focus.scrolling = ImGui::GetIO().Ctx->CurrentWindow;
  focus.delta = desired - current;
  ImGui::SetScrollY(desired);
}

inline void FinishScroll() {
  if (!focus.scrolling || !gamepad_mode) return;
  auto* context = ImGui::GetIO().Ctx;
  const auto clip = focus.scrolling->InnerClipRect;
  const auto visible = [&](const FocusCandidate& c) {
    return c.bounds.Min.y - focus.delta >= clip.Min.y && c.bounds.Max.y - focus.delta <= clip.Max.y;
  };
  const auto active = std::ranges::find_if(focus.candidates, [&](const auto& c) { return c.id == context->NavId; });
  if (active != focus.candidates.end() && visible(*active)) return;
  if (active == focus.candidates.end() && context->NavWindow == focus.scrolling) {
    const auto rect = context->NavWindow->NavRectRel[context->NavLayer];
    if (rect.Min.y + context->NavWindow->Pos.y - focus.delta >= clip.Min.y
        && rect.Max.y + context->NavWindow->Pos.y - focus.delta <= clip.Max.y) return;
  }
  // Choose the item nearest the entering viewport edge without changing the
  // setting selected by a prior A press.
  const FocusCandidate* best = nullptr;
  for (const auto& candidate : focus.candidates) {
    if (candidate.window != focus.scrolling || !visible(candidate)) continue;
    if (!best || (focus.delta > 0.f ? candidate.bounds.Min.y < best->bounds.Min.y
                                     : candidate.bounds.Max.y > best->bounds.Max.y)) best = &candidate;
  }
  if (best) focus.requested = best->key;
}

}  // namespace renodx::addons::dlss5::ui::controller
