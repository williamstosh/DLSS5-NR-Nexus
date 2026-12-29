/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include "menu_navigation.hpp"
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
inline bool tooltip_navigation_input = false;

// Tooltips follow visible nav focus, independently of native activation.
// A held direction, scrolling or active editor restarts the dwell clock.
struct FocusTooltipDwell {
  const ImGuiContext* context = nullptr;
  ImGuiID id = 0;
  int frame = -1;
  double started = 0.;
  bool Update(const ImGuiContext* current, ImGuiID item, int now_frame, double time, bool moving) {
    if (!item || moving || context != current || id != item
        || now_frame < frame || now_frame > frame + 1) {
      context = current;
      id = item;
      started = time;
    }
    frame = now_frame;
    return item && !moving && time - started >= .6;
  }
};
inline thread_local FocusTooltipDwell tooltip_dwell;
inline bool FocusTooltipReady() {
  if (!ImGui::IsItemFocused()) return false;
  const auto& io = ImGui::GetIO();
  if (!io.NavVisible || !ImGui::IsItemVisible()) return false;
  // The host can supply native navigation before its addon overlay draws;
  // the addon sample itself is dispatched after drawing its menu.
  const bool moving = tooltip_navigation_input || ImGui::IsItemActive()
      || ImGui::IsKeyDown(ImGuiKey_GamepadDpadUp) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown)
      || ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadRight)
      || ImGui::IsKeyDown(ImGuiKey_GamepadLStickUp) || ImGui::IsKeyDown(ImGuiKey_GamepadLStickDown)
      || ImGui::IsKeyDown(ImGuiKey_GamepadLStickLeft) || ImGui::IsKeyDown(ImGuiKey_GamepadLStickRight)
      || ImGui::IsKeyDown(ImGuiKey_GamepadL1) || ImGui::IsKeyDown(ImGuiKey_GamepadR1);
  // The ReShade add-on interface exposes the owning context through IO.
  return tooltip_dwell.Update(io.Ctx, ImGui::GetItemID(),
                              ImGui::GetFrameCount(), ImGui::GetTime(), moving);
}

// Cosmetic feedback only. Native focus and activation are never delayed.
inline constexpr double kInteractionMotionSeconds = .120;
inline float InteractionProgress(double elapsed) {
  const float t = static_cast<float>(std::clamp(elapsed / kInteractionMotionSeconds, 0., 1.));
  return t * t * (3.f - 2.f * t);
}
struct FocusFeedback {
  ImGuiID id = 0;
  double started = 0.;
  int frame = -1;
  bool animating = false;
};
inline thread_local FocusFeedback focus_feedback;
inline thread_local bool focus_motion_allowed = true;
inline void ResetFocusFeedback() { focus_feedback = {}; }
inline void SetFocusMotionAllowed(bool allowed) {
  if (focus_motion_allowed == allowed) return;
  focus_motion_allowed = allowed;
  if (!allowed) ResetFocusFeedback();
}
inline float FocusFeedbackOpacity(ImGuiID id, int frame, double time) {
  if (!focus_motion_allowed || !id) return 0.f;
  auto& feedback = focus_feedback;
  if (feedback.id != id || frame < feedback.frame || frame > feedback.frame + 1) {
    feedback = {.id = id, .started = time, .frame = frame, .animating = true};
  }
  feedback.frame = frame;
  if (!feedback.animating) return 0.f;
  if (const auto elapsed = time - feedback.started; elapsed >= kInteractionMotionSeconds) {
    feedback.animating = false;
    return 0.f;
  }
  return 1.f - InteractionProgress(time - feedback.started);
}

// Only while a controller is the effective input device, track native
// focusable controls to retain logical focus during host and width changes.
struct FocusCandidate {
  size_t key;
  ImGuiID id;
  ImDrawList* window;
  ImVec2 lo, hi;
  bool visible;
};
struct FocusIdentity {
  size_t key;
  ImGuiID id;
  size_t occurrence;
};
struct FocusState {
  int page = -1;
  bool first_visible = true;
  bool adjustable = false;
  bool active = false;
  std::optional<FocusIdentity> selected, requested;
  // The existing fold scope separates NR Passes; page focus follows it.
  std::array<std::optional<FocusIdentity>, menu_navigation::kPageOrder.size()*8> remembered{};
  std::string_view setting;
  std::vector<FocusCandidate> candidates;
  ImDrawList* scrolling = nullptr;
  float delta = 0.f;
};
inline FocusState focus;

// Different controls may deliberately reuse the same local name under
// different ImGui ID scopes. The real native ID is authoritative in a host;
// the semantic occurrence is only needed when transferring to another host.
inline FocusIdentity IdentityFor(const FocusCandidate& target) {
  size_t occurrence = 0;
  for (const auto& candidate : focus.candidates) {
    if (&candidate == &target) break;
    if (candidate.key == target.key) ++occurrence;
  }
  return {target.key, target.id, occurrence};
}

struct SettingScope {
  std::string_view previous;
  explicit SettingScope(std::string_view key) : previous(focus.setting) { focus.setting = key; }
  ~SettingScope() { focus.setting = previous; }
};

inline void BeginFocus(int page, bool transfer) {
  if (!gamepad_mode) {
    focus.active=false;
    focus.requested.reset();
    focus.scrolling=nullptr;
    focus.delta=0.f;
    return;
  }
  if (focus.page != page || transfer || !focus.active) {
    if(focus.page!=page){
      focus.selected=(page>=0&&static_cast<size_t>(page)<focus.remembered.size())
          ?focus.remembered[page]:std::optional<FocusIdentity>{};
      focus.page=page;
    }
    focus.requested=focus.selected;
    focus.first_visible=!focus.selected.has_value();
    focus.adjustable=false;
  }
  focus.active=true;
  focus.candidates.clear();
  focus.scrolling = nullptr;
  focus.delta = 0.f;
}

// A compatibility ImGuiIO can expose a context pointer whose private
// fields have a different layout. Use the negotiated public functions.
inline void Track(std::string_view local, unsigned index = 0, bool enabled = true, bool adjustable = false,
                  bool first_default = true) {
  if (!gamepad_mode || !enabled) return;
  const auto id = ImGui::GetItemID();
  if (!id) return;
  const auto hash = std::hash<std::string_view>{};
  size_t key = hash(focus.setting) ^ (hash(local) + 0x9e3779b9u + (hash(focus.setting) << 6));
  key ^= index + 0x9e3779b9u + (key << 6);
  const bool visible = ImGui::IsItemVisible();
  focus.candidates.push_back({key, id, ImGui::GetWindowDrawList(),
                             ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), visible});
  const auto& candidate = focus.candidates.back();
  if (focus.first_visible && visible && first_default) {
    focus.first_visible = false;
    focus.requested = IdentityFor(candidate);
  }
  const bool requested = focus.requested && focus.requested->id == id;
  if (ImGui::IsItemFocused() && (!focus.requested || requested)) {
    focus.selected = IdentityFor(candidate);
    focus.adjustable = adjustable;
    if(focus.page>=0&&static_cast<size_t>(focus.page)<focus.remembered.size())
      focus.remembered[focus.page]=focus.selected;
    if (requested) focus.requested.reset();
    if (visible) {
      // The native high-contrast focus ring is always immediate. A short
      // peripheral tick confirms the new focus without moving the cursor.
      const float flash = FocusFeedbackOpacity(id, ImGui::GetFrameCount(), ImGui::GetTime());
      if (flash > 0.f) {
        auto ink = ImGui::GetStyleColorVec4(ImGuiCol_NavCursor);
        ink.w *= flash * .45f;
        const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRect(ImVec2(lo.x - 1.f, lo.y - 1.f),
            ImVec2(hi.x + 1.f, hi.y + 1.f), ImGui::GetColorU32(ink),
            ImGui::GetStyle().FrameRounding, ImDrawFlags_None, 1.f);
      }
    }
  }
  // Both public focus APIs center an appearing window when their internal
  // clipping test fails, even if the item's vertical span is already visible.
  // Wait for the first steady frame, where native focus keeps the visible edge.
  if (focus.requested && focus.requested->id == id && visible && !ImGui::IsWindowAppearing()) {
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
    if (focus.requested) {
      auto previous = std::ranges::find_if(focus.candidates, [](const FocusCandidate& candidate) {
        return candidate.id == focus.requested->id;
      });
      if (previous != focus.candidates.end() && previous->visible) return;
      if (previous == focus.candidates.end()) {
        // Host/window ID changed: resolve exactly one matching semantic
        // occurrence, instead of issuing focus requests for every alias.
        size_t occurrence = 0;
        for (auto it = focus.candidates.begin(); it != focus.candidates.end(); ++it) {
          if (it->key != focus.requested->key) continue;
          if (occurrence++ != focus.requested->occurrence) continue;
          previous = it;
          if (it->visible) {
            focus.requested = IdentityFor(*it);
            return;
          }
          break;
        }
      }
      // A conditional control can disappear or leave the viewport. Keep
      // navigation on the nearest actual visible control.
      const FocusCandidate* next=nullptr;
      for(const auto& candidate:focus.candidates)if(candidate.visible){
        if(!next||(previous!=focus.candidates.end()
            &&std::abs(candidate.lo.y-previous->lo.y)<std::abs(next->lo.y-previous->lo.y)))next=&candidate;
      }
      focus.requested=next?std::optional{IdentityFor(*next)}:std::optional<FocusIdentity>{};
      focus.first_visible=next==nullptr;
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
    return focus.selected && candidate.id == focus.selected->id;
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
  if (best) focus.requested = IdentityFor(*best);
}

}  // namespace renodx::addons::dlss5::ui::controller
