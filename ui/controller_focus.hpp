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
struct FocusState {
  int page = -1;
  bool first_visible = true;
  bool adjustable = false;
  bool active = false;
  std::optional<size_t> selected, requested;
  // The existing fold scope separates NR Passes; page focus follows it.
  std::array<std::optional<size_t>, menu_navigation::kPageOrder.size()*8> remembered{};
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
          ?focus.remembered[page]:std::optional<size_t>{};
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
inline void Track(std::string_view local, unsigned index = 0, bool enabled = true, bool adjustable = false) {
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
  if (ImGui::IsItemFocused() && (!focus.requested || focus.requested==key)) {
    focus.selected = key;
    focus.adjustable = adjustable;
    if(focus.page>=0&&static_cast<size_t>(focus.page)<focus.remembered.size())
      focus.remembered[focus.page]=key;
    if (focus.requested == key) focus.requested.reset();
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
  if (focus.requested == key && visible) {
    // SetKeyboardFocusHere always centers an appearing window's target,
    // undoing the shared scroll restoration. Default focus does not center
    // an already visible item; keep the request for the first steady frame
    // if the host has not yet selected it.
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetItemDefaultFocus();
    } else {
      ImGui::SetKeyboardFocusHere(-1);
    }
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
      const auto previous=std::ranges::find_if(focus.candidates,[](const FocusCandidate& candidate){
        return candidate.key==focus.requested;
      });
      const FocusCandidate* next=nullptr;
      for(const auto& candidate:focus.candidates)if(candidate.visible){
        if(!next||(previous!=focus.candidates.end()
            &&std::abs(candidate.lo.y-previous->lo.y)<std::abs(next->lo.y-previous->lo.y)))next=&candidate;
      }
      focus.requested=next?std::optional{next->key}:std::optional<size_t>{};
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
