/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "ui/fg_route.hpp"
#include "ui/widgets.hpp"
#include "ui/runtime_monitor.hpp"
#include "chain_ux_cases.hpp"
#include "recent_health_cases.hpp"
#include "runtime_monitor_cases.hpp"
#include "monitor_history_cases.hpp"
#include "monitor_hud_cases.hpp"
#include "monitor_layout_cases.hpp"
#include "monitor_layout_editor_cases.hpp"
#include "monitor_layout_storage_cases.hpp"
#include "notice_position_cases.hpp"
#include "frame_metrics_cases.hpp"

namespace ui = renodx::addons::dlss5::ui;
static_assert(ui::menu_navigation::PageAt(ui::menu_navigation::PagePosition(ui::menu_navigation::Page::GENERAL)) == ui::menu_navigation::Page::GENERAL);
static_assert(ui::menu_navigation::ResetTarget(ui::menu_navigation::Page::GENERAL) == ui::menu_navigation::kResetGeneral);
static_assert(!ui::menu_navigation::ResetTarget(ui::menu_navigation::Page::DIAGNOSTICS));
static_assert(!ui::menu_navigation::ResetTarget(ui::menu_navigation::Page::OVERVIEW));
static_assert(ui::menu_navigation::kPageOrder.size() == 6);
static_assert(ui::menu_navigation::PagePosition(ui::menu_navigation::Page::UPSCALING) == 2);

int main() {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(2200.f, 1400.f);
  io.DeltaTime = 1.f / 60.f;
  io.Fonts->AddFontDefault();
  unsigned char* pixels;
  int width, height;
  io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
  unsigned checks = 0;
  unsigned failures = 0;
  const auto check = [&](bool result, const char* message) {
    ++checks;
    if (!result) {
      ++failures;
      if (failures < 12) {
        std::printf("FAIL: %s\n", message);
      }
    }
  };

  RunChainUxCases(check);
  RunRecentHealthCases(check);
  RunNoticePositionCases(check);

  const auto luminance = [](const ImVec4& color) {
    const auto linear = [](float value) {
      return (value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f));
    };
    return 0.2126f * linear(color.x) + 0.7152f * linear(color.y) + 0.0722f * linear(color.z);
  };
  const auto contrast = [&](const ImVec4& foreground, const ImVec4& background) {
    const float a = luminance(foreground);
    const float b = luminance(background);
    return ((std::max)(a, b) + 0.05f) / ((std::min)(a, b) + 0.05f);
  };
  const ui::ThemeId expected_ids[] = {ui::ThemeId::CYBER_NEON, ui::ThemeId::NEXUS_DARK,
                                    ui::ThemeId::FLUENT_LIGHT, ui::ThemeId::MIDNIGHT_OLED,
                                    ui::ThemeId::NEON_VIOLET, ui::ThemeId::TACTICAL_AMBER,
                                    ui::ThemeId::AURORA_GLASS, ui::ThemeId::OBSIDIAN};
  check(ui::kThemes.size() == 8, "eight public themes are available");
  check(static_cast<unsigned>(ui::ThemeId::CYBER_NEON)==0 && static_cast<unsigned>(ui::ThemeId::AURORA_GLASS)==6
            && static_cast<unsigned>(ui::ThemeId::CANDIDATE_NEON_VIOLET)==7
            && static_cast<unsigned>(ui::ThemeId::CANDIDATE_AURORA_GLASS)==11,
        "adding Obsidian retains the original public and historical candidate IDs");
  for (size_t index = 0; index < ui::kThemes.size(); ++index) {
    const auto& palette = ui::kThemes[index];
    check(palette.id == expected_ids[index], "theme IDs retain their public order");
    check(&ui::GetTheme(palette.id) == &palette, "theme lookup returns the registered palette");
    check(ui::ParseTheme(palette.slug) == palette.id, "stored slug parses to its public theme ID");
    check(palette.slug[0] != '\0' && palette.name[0] != '\0' && palette.description[0] != '\0',
          "theme identity and description are present");
    for (size_t previous = 0; previous < index; ++previous) {
      check(std::string_view(palette.slug) != ui::kThemes[previous].slug, "theme slugs are unique");
      check(std::string_view(palette.name) != ui::kThemes[previous].name, "theme names are unique");
    }
    for (const ImVec4 background : {palette.bg_window, palette.bg_card, palette.bg_control,
                                     palette.bg_control_hover, palette.bg_control_active}) {
      check(contrast(palette.text_primary, background) >= 4.5f, "primary text contrast includes active controls");
      check(contrast(palette.text_secondary, background) >= 3.f, "secondary text contrast includes active controls");
    }
    for (const ImVec4 accent : {palette.accent, palette.accent_hover, palette.accent_active}) {
      check(contrast(palette.on_accent, accent) >= 4.5f, "on-accent text contrast covers normal/hover/active");
    }
    check(contrast(palette.text_primary, palette.node_selected) >= 4.5f,
          "selected processing node retains readable text");
    check(palette.control_rounding == ui::tokens::kRadiusControl
          && palette.card_rounding == ui::tokens::kRadiusCard
          && palette.row_gap == ui::tokens::kRowGap,
          "the eight public themes share geometry");
    for (float game_luma : {0.f, 1.f}) {
      const float alpha = palette.bg_window.w;
      const ImVec4 composite(palette.bg_window.x * alpha + game_luma * (1.f - alpha),
                             palette.bg_window.y * alpha + game_luma * (1.f - alpha),
                             palette.bg_window.z * alpha + game_luma * (1.f - alpha), 1.f);
      check(contrast(palette.text_primary, composite) >= 4.5f
            && contrast(palette.text_secondary, composite) >= 4.5f,
            "the translucent base retains both text roles over black and white");
    }
    for (const ImVec4 background : {palette.bg_window, palette.bg_card}) {
      check(contrast(palette.MetricValueColor(), background) >= 4.5f,
            "theme-tinted monitor digits retain normal-text contrast on panels and cards");
      for (const ImVec4 status : {palette.good, palette.warn, palette.bad, palette.idle}) {
        check(contrast(status, background) >= 3.f, "semantic status indicators contrast with panel and card");
      }
    }
    for (const ImVec4 color : {palette.bg_window, palette.bg_card, palette.bg_control,
                              palette.bg_control_hover, palette.bg_control_active, palette.stroke,
                              palette.text_primary, palette.text_secondary, palette.good, palette.warn,
                              palette.bad, palette.idle, palette.accent, palette.accent_hover,
                              palette.accent_active, palette.on_accent, palette.node_selected,
                              palette.node_border, palette.connector, palette.slider_knob, palette.switch_knob,
                              palette.slider_rail, palette.text_selection}) {
      for (float channel : {color.x, color.y, color.z, color.w}) {
        check(std::isfinite(channel) && channel >= 0.f && channel <= 1.f, "palette channels are finite normalized values");
      }
    }
    ui::SetTheme(palette.id);
    check(ui::CurrentThemeId() == palette.id && &ui::CurrentTheme() == &palette, "theme selection exposes the selected palette");
    ImGui::NewFrame();
    ImGui::Begin("theme scope");
    const ImGuiStyle before = ImGui::GetStyle();
    ImGuiContext& context = *ImGui::GetCurrentContext();
    const int colors = context.ColorStack.Size;
    const int vars = context.StyleVarStack.Size;
    const int fonts = context.FontStack.Size;
    {
      ui::StyleScope scope;
      ui::PushPanelTheme(scope);
      scope.FontSize(21.f);
      check(ImGui::GetStyle().Colors[ImGuiCol_FrameBgActive].x == palette.bg_control_active.x
                && ImGui::GetStyle().Colors[ImGuiCol_FrameBgActive].y == palette.bg_control_active.y
                && ImGui::GetStyle().Colors[ImGuiCol_FrameBgActive].z == palette.bg_control_active.z,
            "active frame uses its own palette token");
      check(std::memcmp(&ImGui::GetStyle().Colors[ImGuiCol_TitleBg], &palette.bg_control, sizeof(ImVec4)) == 0
                && std::memcmp(&ImGui::GetStyle().Colors[ImGuiCol_TitleBgActive], &palette.bg_control_hover, sizeof(ImVec4)) == 0
                && std::memcmp(&ImGui::GetStyle().Colors[ImGuiCol_TitleBgCollapsed], &palette.bg_control, sizeof(ImVec4)) == 0,
            "floating and monitor title chrome uses the same public theme tokens");
      const float alpha = ImGui::GetStyle().Alpha;
      ImGui::BeginDisabled();
      check(ImGui::GetStyle().Alpha < alpha && context.DisabledStackSize > 0,
            "disabled controls retain the ImGui disabled state and dimming");
      ImGui::Button("disabled themed control");
      ImGui::EndDisabled();
    }
    check(std::memcmp(&before, &ImGui::GetStyle(), sizeof(before)) == 0, "complete ImGuiStyle restored after themed widgets");
    check(context.ColorStack.Size == colors && context.StyleVarStack.Size == vars
              && context.FontStack.Size == fonts && context.DisabledStackSize == 0 && ui::style_depth == 0,
          "color, variable, font and disabled stacks restored");
    ImGui::End();
    ImGui::Render();
  }
  check(ui::ParseTheme("") == ui::ThemeId::CYBER_NEON
            && ui::ParseTheme("invalid-theme") == ui::ThemeId::CYBER_NEON,
        "empty and unknown stored slugs use Cyber Neon");
  ui::SetTheme(ui::ThemeId::CYBER_NEON);

  {
    ui::StatusCard card;
    card.frame_gen_multiplier = 4;
    card.present_before_fg = true;
    check(ui::FrameGenText(card) == ui::text::kFrameGenUnconfirmed,
          "a single old Pre-FG flag must not confirm the summary route");
    card.observed_fg_route = ui::FgRoute::kBeforeFg;
    check(ui::FrameGenText(card) == ui::text::kFrameGenBeforeFg, "confirmed Pre-FG summary missing");
    card.observed_fg_route = ui::FgRoute::kGameFrames;
    check(ui::FrameGenText(card) == ui::text::kFrameGenGameFrames, "summary ignores observed game-frame route");
    card.frame_gen_multiplier = 1;
    card.observed_fg_route = ui::FgRoute::kBeforeFg;
    check(ui::FrameGenText(card) == ui::text::kFgBeforeUnknown, "unknown multiplier must not hide confirmed Pre-FG");
    card.observed_fg_route = ui::FgRoute::kUnknown;
    card.fg_declared = true;
    check(ui::FrameGenText(card) == ui::text::kFgDeclared, "declared FG is distinct from observed activity");
    card.fg_declared = false;
    check(ui::FrameGenText(card) == ui::text::kFgStatusUnknown, "missing multiplier is not proof that FG is disabled");
  }
  {
    ui::FgRouteObserver observation;
    ui::FgRouteInputs input{.enabled = true, .present = true, .prefg_active = true, .multiplier = 4, .prefg_policy = 3};
    int64_t ns = 1;
    observation.Update(input, ns);
    const auto sample = [&] {
      ns += 300'000'000LL;
      input.nr_successes += 8;
      input.prefg_evaluates += 4;
      observation.Update(input, ns);
    };
    input.prefg_frames += 4;
    sample();
    check(observation.route == ui::FgRoute::kUnknown, "one Pre-FG window is not stable evidence");
    input.prefg_frames += 4;
    sample();
    check(observation.route == ui::FgRoute::kBeforeFg, "repeated successful Pre-FG is recognized");
    input.prefg_active = false;
    input.fallbacks += 4;
    input.captures += 4;
    sample();
    check(observation.route == ui::FgRoute::kBeforeFg, "a transient miss does not flash a fallback warning");
    input.fallbacks += 4;
    input.captures += 4;
    sample();
    check(observation.route == ui::FgRoute::kFallbackPresent, "repeated Present fallback is recognized");
    input.upscaled_active = true;
    for (int i = 0; i < 2; ++i) {
      input.upscaled_frames += 4;
      sample();
    }
    check(observation.route == ui::FgRoute::kFallbackUpscaled, "Upscaled fallback must not be labeled ordinary Present");
    input.upscaled_active = false;
    input.prefg_policy = 0;
    observation.Update(input, ++ns);
    for (int i = 0; i < 2; ++i) {
      input.captures += 4;
      sample();
    }
    check(observation.route == ui::FgRoute::kEveryPresent, "explicit Present uses the every-present policy");
    input.frame_policy = 1;
    observation.Update(input, ++ns);
    for (int i = 0; i < 2; ++i) {
      input.captures += 4;
      sample();
    }
    check(observation.route == ui::FgRoute::kGameFrames, "game-frame policy is distinguished");
    ns += 300'000'000LL;
    observation.Update(input, ns);
    ns += 300'000'000LL;
    observation.Update(input, ns);
    check(observation.route == ui::FgRoute::kUnknown, "stale counters cannot confirm an active route");
    input.prefg_active = true;
    input.prefg_policy = 3;
    input.prefg_frames += 1000;
    observation.Update(input, ++ns);
    sample();
    sample();
    check(observation.route == ui::FgRoute::kUnknown, "configuration and old successful totals are insufficient");
    for (int i = 0; i < 2; ++i) {
      input.prefg_frames += 3;
      input.fallbacks += 1;
      sample();
    }
    check(observation.route == ui::FgRoute::kMixed, "simultaneous success and fallback remains mixed");
    input.submitted_before_fg = true;
    for (int i = 0; i < 2; ++i) {
      input.fg_submitted += 4;
      input.fallbacks += 1;
      sample();
    }
    check(observation.route == ui::FgRoute::kBeforeFg,
          "queue-confirmed native/XeFG handoff takes precedence over legacy Pre-FG misses");
    input.multiplier = 1;
    observation.Update(input, ++ns);
    input.fg_submitted += 4;
    sample();
    check(observation.route == ui::FgRoute::kUnknown, "one unknown-multiplier handoff cannot confirm the route");
    input.fg_submitted += 4;
    sample();
    check(observation.route == ui::FgRoute::kBeforeFg, "native Pre-FG must not depend on legacy Present multiplier");
    input.submitted_before_fg = false;
    for (int i = 0; i < 2; ++i) {
      input.captures += 4;
      sample();
    }
    check(observation.route == ui::FgRoute::kUnknown, "ordinary NR work without multiplier evidence is not FG activity");
    input.submitted_before_fg = false;
    input.enabled = false;
    observation.Update(input, ++ns);
    check(observation.route == ui::FgRoute::kUnknown, "disabled NR clears the route");
  }
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  for (const auto& palette : ui::kThemes) {
    ui::SetTheme(palette.id);
    for (bool selected : {false, true}) {
      for (int state = 0; state < 6; ++state) {
        // Rest, hover, held mouse, released mouse, keyboard focus, disabled.
        io.AddMouseButtonEvent(0, false);
        io.AddMousePosEvent(-100.f, -100.f);
        for (int tick = 0; tick < 4; ++tick) {
          ImGui::NewFrame();
          ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
          ImGui::SetNextWindowSize(ImVec2(500.f, 250.f));
          ImGui::Begin("slot colors", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
          {
            ui::StyleScope theme;
            ui::PushPanelTheme(theme);
            if (state == 4) ImGui::SetKeyboardFocusHere();
            ImGui::BeginDisabled(state == 5);
            auto* draw = ImGui::GetWindowDrawList();
            const int first_vertex = draw->VtxBuffer.Size;
            ui::ProfileSlotButton("##slot", "Slot", ImVec2(180.f, 0.f), selected, true);
            const auto center = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                                        (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive() && hovered;
            const ImU32 text = ImGui::GetColorU32(palette.text_primary);
            const ImVec4 background = (selected ? (held ? palette.node_selected : palette.SelectedSurface())
                                                : (held ? palette.bg_control_active : hovered ? palette.bg_control_hover : palette.bg_control));
            bool has_text = false, has_background = false;
            for (int vertex = first_vertex; vertex < draw->VtxBuffer.Size; ++vertex) {
              has_text |= draw->VtxBuffer[vertex].col == text;
              has_background |= draw->VtxBuffer[vertex].col == ImGui::GetColorU32(background);
            }
            if (tick == 3) {
              check(has_text && has_background, "slot mesh uses matching foreground/background in every theme and interaction state");
              check(ImGui::GetStyle().Colors[ImGuiCol_Text].x == palette.text_primary.x,
                    "selected slot restores text before tooltip and context popup");
              if (state == 1 || state == 2 || state == 3) check(hovered, "slot hover test reaches the real button");
              if (state == 2) check(held, "slot active test holds the real button");
              if (state == 4) check(ImGui::IsItemFocused(), "slot accepts keyboard focus");
              const float official_height = ImGui::GetItemRectSize().y;
              ui::ProfileSlotButton("##custom", "Custom", ImVec2(180.f, 0.f), false);
              check(official_height >= ImGui::GetItemRectSize().y * 1.30f,
                    "official presets have a larger real hit region than custom slots");

            }
            ImGui::EndDisabled();
            if (state == 1 || state == 2 || state == 3) io.AddMousePosEvent(center.x, center.y);
            if (state == 2 && tick == 1) io.AddMouseButtonEvent(0, true);
          }
          ImGui::End();
          ImGui::Render();
          check(ui::style_depth == 0, "slot interaction restores all theme scopes");
        }
      }
    }
  }
  io.AddMouseButtonEvent(0, false);
  io.AddMousePosEvent(-100.f, -100.f);
  // Movement is cosmetic: time-based, reversible, and explicitly retired.
  ui::SetInteractionMotionAllowed(true);
  ui::ResetInteractionMotion();
  constexpr ImGuiID motion_id = 1234u;
  const auto motion = [&](bool before, bool target, bool pressed, int tick, double time) {
    return ui::SwitchVisualPosition(motion_id, before, target, pressed, tick, time);
  };
  check(motion(false, true, true, 10, 1.) == 0.f, "switch begins from its previous value");
  check(std::abs(motion(true, true, false, 11, 1.06) - .5f) < .001f,
        "switch transition follows elapsed time, not frame count");
  check(std::abs(motion(true, false, true, 11, 1.06) - .5f) < .001f,
        "reversing a live switch continues from its visible position");
  check(std::abs(motion(false, false, false, 12, 1.12) - .25f) < .001f,
        "reversed animation converges without a position jump");
  check(motion(false, false, false, 13, 1.22) == 0.f && ui::switch_motion.empty(),
        "completed animations leave no retained entry");
  motion(false, true, true, 20, 2.);
  ui::PruneInteractionMotion(22);
  check(ui::switch_motion.empty(), "hidden controls retire their motion state within visible frames");
  ui::SetInteractionMotionAllowed(false);
  check(motion(false, true, true, 30, 3.) == 1.f && ui::switch_motion.empty(),
        "reduced motion makes cosmetic transitions immediate");
  ui::SetInteractionMotionAllowed(true);
  motion(false, true, true, 31, 3.1);
  ui::ResetInteractionMotion();
  check(ui::switch_motion.empty(), "menu closure releases every transition");
  const auto tab = [&](int selected, float x, float y, int frame, double time) {
    return ui::NavigationVisualLine(1234u, 3, 300.f, 44.f, selected,
        {.x = x, .y = y, .width = 80.f}, frame, time);
  };
  check(tab(0, 0.f, 44.f, 1, 4.).x == 0.f, "first tab has its immediate underline");
  check(tab(1, 100.f, 44.f, 2, 4.01).x == 0.f,
        "selection indicator starts at the old underline, not the new hit target");
  check(std::abs(tab(1, 100.f, 44.f, 3, 4.07).x - 50.f) < .001f,
        "tab underline slides in actual elapsed time");
  check(std::abs(tab(0, 0.f, 44.f, 3, 4.07).x - 50.f) < .001f,
        "a quick reversal resumes from the visible indicator");
  check(tab(0, 0.f, 44.f, 4, 4.20).x == 0.f && !ui::tab_motion.animating,
        "tab underline settles without extra motion work");
  const auto wrap = tab(4, 100.f, 90.f, 5, 4.21);
  check(wrap.x == 100.f && wrap.y == 90.f && wrap.alpha == 0.f,
        "moving across narrow rows has a destination fade instead of a diagonal path");
  check(std::abs(tab(4, 100.f, 90.f, 6, 4.27).alpha - .5f) < .001f,
        "cross-row indicator fades during the short transition");
  check(tab(4, 100.f, 90.f, 7, 4.34).alpha == 1.f && !ui::tab_motion.animating,
        "cross-row indicator settles at full contrast");
  namespace pad = ui::controller;
  check(pad::FocusFeedbackOpacity(100u, 1, 5.) == 1.f
            && std::abs(pad::FocusFeedbackOpacity(100u, 2, 5.06) - .5f) < .001f
            && pad::FocusFeedbackOpacity(100u, 3, 5.13) == 0.f
            && !pad::focus_feedback.animating,
        "native focus feedback appears immediately and retires after 120ms");
  check(pad::FocusFeedbackOpacity(101u, 4, 5.14) == 1.f,
        "the next real native focus starts a fresh peripheral tick");
  ui::SetInteractionMotionAllowed(false);
  check(tab(1, 100.f, 44.f, 8, 5.15).x == 100.f
            && pad::FocusFeedbackOpacity(102u, 5, 5.15) == 0.f
            && ui::tab_motion.owner == 0 && !pad::focus_feedback.animating,
        "the existing reduced-motion preference disables tabs, focus and switches");
  ui::SetInteractionMotionAllowed(true);
  ui::ResetInteractionMotion();
  bool switch_value = false;
  ImVec2 switch_center;
  bool pressed = false;
  for (int tick = 0; tick < 5; ++tick) {
    if (tick > 0) io.AddMousePosEvent(switch_center.x, switch_center.y);
    if (tick == 2) io.AddMouseButtonEvent(0, true);
    if (tick == 3) io.AddMouseButtonEvent(0, false);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(500.f, 250.f));
    ImGui::Begin("actual animated switch", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    {
      ui::StyleScope theme;
      ui::PushPanelTheme(theme);
      const bool changed = ui::Switch("##animated", &switch_value);
      const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
      switch_center = ImVec2((lo.x + hi.x) * .5f, (lo.y + hi.y) * .5f);
      if (changed) {
        pressed = true;
        check(switch_value && ui::switch_motion.contains(ImGui::GetItemID()),
              "the native switch updates actual value on the input frame, while its thumb animates");
      }
      check(std::abs(hi.y - lo.y - ImGui::GetFrameHeight()) <= 1.f, "animation never changes the real hit region");
    }
    ImGui::End();
    ImGui::Render();
  }
  check(pressed && switch_value, "the actual widget accepts the synthetic click");
  ui::ResetInteractionMotion();
  io.AddMousePosEvent(-100.f, -100.f);

  // Exercise the actual Overview metrics with distinct receipt sources and missing data.
  ui::SetTheme(ui::ThemeId::NEON_VIOLET);
  ui::SelectLanguage(0);
  for (float panel_width : {220.f, 450.f, 1000.f}) {
    ImGui::GetStyle().FontSizeBase = 20.f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(panel_width, 800.f));
    ImGui::Begin("overview metrics receipt", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    {
      ui::StyleScope theme;
      ui::PushPanelTheme(theme);
      ui::StatusSummaryFields fields;
      fields.fps_label = "Submitted FPS";
      fields.fps = "116";
      fields.base = "39";
      fields.fg = "3x";
      fields.pcl = "—";
      ImGui::LogToBuffer();
      const float available = ImGui::GetContentRegionAvail().x;
      ui::DrawOverviewMetrics(fields, available);
      ui::SectionCaption("Core features", nullptr, false, true);
      ui::OverviewWarningBadge(2);
      const std::string output = ImGui::GetCurrentContext()->LogBuffer.c_str();
      ImGui::LogFinish();
      check(output.find("Submitted FPS") != std::string::npos
                && output.find("116") != std::string::npos && output.find("39") == std::string::npos
                && output.find("FG multiplier") != std::string::npos && output.find("×") != std::string::npos
                && output.find("Latency (PCL)") != std::string::npos
                && output.find("—") != std::string::npos && output.find("Displayed output FPS") == std::string::npos,
            "Overview uses actual receipt source and multiplier, not base FPS or fabricated display FPS/PCL");
      check(ImGui::GetItemID() == ImGui::GetID("###status_warnings"), "real compact warning is the separate heading action");
      const auto* window = ImGui::GetCurrentWindow();
      check(window->DC.CursorMaxPos.x <= window->WorkRect.Max.x + 1.f, "Overview metrics remain within available width");
      // The Overview submits its next core feature after the badge. Model that item
      // before ending this isolated fixture, without changing the badge hit target.
      ImGui::Dummy(ImVec2(0.f, 0.f));
    }
    ImGui::End();
    ImGui::Render();
  }
  const auto frame = [&](const ui::StatusCard& card, float panel_width, float font,
                         unsigned warnings, bool summary, bool popup) {
    ImGui::GetStyle().FontSizeBase = font;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(panel_width, 1300.f));
    ImGui::Begin("layout", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    float next_y = 0.f;
    {
      ui::StyleScope theme;
      ui::PushPanelTheme(theme);
      ImGui::PushTextWrapPos(0.f);
      if (summary) {
        ui::DrawStatusSummary(card, warnings);
      } else {
        ui::DrawStatusCard(card);
      }
      if (popup) {
        ImGui::OpenPopup("details");
      }
      ImGui::SetNextWindowSize(ImVec2(400.f, 300.f), ImGuiCond_Appearing);
      if (ImGui::BeginPopup("details")) {
        ui::DrawStatusCard(card);
        ImGui::EndPopup();
      }
      next_y = ImGui::GetCursorScreenPos().y;
      ImGui::Button("main settings", ImVec2(120.f, 0.f));
      ImGui::PopTextWrapPos();
    }
    ImGui::End();
    ImGui::Render();
    check(ui::style_depth == 0, "balanced theme stack");
    if (summary) {
      for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && std::strstr(window->Name, "##nr_status_summary") != nullptr) {
          const float overflow = window->DC.CursorMaxPos.y - (window->Pos.y + window->Size.y - window->WindowPadding.y);
          if (overflow > 1.f && failures < 12) {
            std::printf("overflow font=%.0f width=%.0f delta=%.1f\n", font, panel_width, overflow);
          }
          check(overflow <= 1.f, "summary contents fit without clipping");
        }
      }
    }
    return next_y;
  };
  ui::StatusCard idle{.tone = ui::CardTone::kIdle, .title = "Neural Rendering is off", .body = "Off"};
  ui::StatusCard active{.tone = ui::CardTone::kWarn,
                        .title = "Neural Rendering is on",
                        .body = "A long status message that wraps on narrow panels.\nA second line.",
                        .path_note = "Direct3D 11 bridge, at the present",
                        .fix = {"A complete repair instruction that must remain accessible in the details.",
                                "A second repair instruction.", "A third repair instruction."},
                        .fix_count = 3,
                        .frames_enhanced = 9999999999ull,
                        .frames_eligible = 99999999999ull,
                        .input_width = 3840,
                        .input_height = 2160,
                        .output_width = 7680,
                        .output_height = 4320,
                        .nr_gpu_ms = 13.4f,
                        .nr_present_ms = 3.3f,
                        .frame_ms = 16.7f,
                        .frame_gen_multiplier = 4,
                        .present_gaps = 999999};
  {
    ui::SelectLanguage(0);
    ImGui::GetStyle().FontSizeBase = 13.f;
    ui::StatusCard off = idle;
    off.id = ui::CardId::kOffByUser;
    off.body = "Turned off in settings or by the toggle hotkey.";
    // Retained session evidence must not appear as current Off activity.
    off.fg_submitted_frames = 12345;
    off.nr_gpu_ms = 3.f;
    off.nr_present_ms = 3.f;
    off.frame_ms = 16.7f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(450.f, 1300.f));
    ImGui::Begin("off summary regression", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer();
    ui::DrawStatusSummary(off, 0);
    const std::string output = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    const size_t title = output.find(ui::Tr("NR disabled"));
    check(title != std::string::npos && output.find(ui::Tr("NR disabled"), title + 1) == std::string::npos,
          "Off summary displays its title exactly once");
    check(output.find(off.body) == std::string::npos,
          "Off reason stays in the heading tooltip instead of repeated visible rows");
    check(output.find("12345") == std::string::npos && output.find("3.0") == std::string::npos,
          "Off summary does not present retained NR submissions or GPU measurements as execution");
    char action[160];
    std::snprintf(action, sizeof(action), ui::Tr(ui::text::kStatusDetails), 0u);
    check(output.find(ui::Tr("Monitor")) != std::string::npos, "Off summary preserves its compact monitor action");
    ImGui::End();
    ImGui::Render();
  }
  // Preserve a measured baseline: the full detail card is still auto-sized.
  float old_idle = 0.f, old_active = 0.f;
  for (int tick = 0; tick < 4; ++tick) {
    old_idle = frame(idle, 450.f, 26.f, 0, false, false);
  }
  for (int tick = 0; tick < 4; ++tick) {
    old_active = frame(active, 450.f, 26.f, 4, false, false);
  }
  std::printf("auto-height baseline delta_y=%.1f px\n", old_active - old_idle);
  check(old_active - old_idle > 20.f, "baseline reproduces automatic height movement");
  float max_delta = 0.f;
  unsigned scenarios = 0;
  for (const auto& theme : ui::kThemes) {
    ui::SetTheme(theme.id);
    for (int language : {0, 3, 13}) {
      ui::SelectLanguage(language);
      for (const auto& size : {ImVec2(320.f, 13.f), ImVec2(450.f, 26.f), ImVec2(1600.f, 39.f)}) {
        const float anchor = frame(idle, size.x, size.y, 0, true, false);
        for (ui::CardTone tone : {ui::CardTone::kGood, ui::CardTone::kWarn, ui::CardTone::kBad, ui::CardTone::kIdle}) {
          auto card = active;
          card.tone = tone;
          const float measured_y = frame(card, size.x, size.y, 4, true, false);
          if (failures < 2 && std::abs(measured_y - anchor) > 0.01f) {
            std::printf("summary mismatch language=%d width=%.0f font=%.0f idle=%.0f active=%.0f\n", language, size.x, size.y, anchor, measured_y);
          }
          check(std::abs(measured_y - anchor) <= 0.01f,
                "all-theme summary geometry remains stable");
        }
      }
    }
  }
  ui::SetTheme(ui::ThemeId::CYBER_NEON);
  for (int language = 0; language < ui::kLanguageCount; ++language) {
    ui::SelectLanguage(language);
    for (float font : {13.f, 26.f, 39.f}) {
      for (float panel_width : {320.f, 450.f, 900.f, 1600.f}) {
        const float anchor = frame(idle, panel_width, font, 0, true, false);
        for (unsigned state = 0; state < ui::kCardIdCount; ++state) {
          for (unsigned variant = 0; variant < 8; ++variant) {
            ui::StatusCard card = (variant == 0 ? idle : active);
            card.id = static_cast<ui::CardId>(state);
            card.tone = static_cast<ui::CardTone>(variant % 4);
            card.frames_enhanced += state * 1000000u;
            card.nr_gpu_ms = (variant % 2 == 0 ? 0.f : 0.1f + state * 1.7f);
            card.frame_gen_multiplier = variant;
            card.present_every_frame = (variant % 2 != 0);
            card.present_before_fg = (variant % 3 == 0);
            const float y = frame(card, panel_width, font, variant, true, variant == 7);
            max_delta = (std::max)(max_delta, std::abs(y - anchor));
            check(std::abs(y - anchor) <= 0.01f, "main settings Y remains stable across live status changes");
            ++scenarios;
          }
        }
      }
    }
  }
  RunRuntimeMonitorCases(check);
  RunMonitorHistoryCases(check);
  RunFrameMetricsCases(check);
  RunNoticePositionCases(check);
  RunMonitorHudCases(check);
  RunMonitorLayoutCases(check);
  RunMonitorLayoutEditorCases(check);
  RunMonitorLayoutStorageCases(check);
  std::printf("summary scenarios=%u languages=%d max_delta_y=%.3f px checks=%u failures=%u\n",
              scenarios, ui::kLanguageCount, max_delta, checks, failures);
  ImGui::DestroyContext();
  return failures == 0 ? 0 : 1;
}
