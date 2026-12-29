/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Design tokens and the scoped theme (PLAN_UI_V7.md 1).
//
// Everything here is pushed inside this addon's overlay callback and popped
// before it returns, so ReShade's own tabs and other add-ons never see it.
// Two constraints decided the shape (U0):
//   - ReShade calls Begin() for our window before our callback runs
//     (runtime_gui.cpp), so the window background is already drawn; the dark
//     background is a full-size child region, not a style push;
//   - an add-on cannot load a font (the add-on ImGui table has no ImFontAtlas
//     entry points and ReShade rebuilds its own atlas), so text sizes are
//     ReShade's font through PushFont(nullptr, size), and icons are the
//     ForkAwesome glyphs ReShade already merges into it.
// The capture lane (dlss5_e2e_ui_capture) renders the panel through a real
// ReShade overlay, reads the pixels back, and logs style_depth, which must be
// zero at the end of every callback.
//
// Include after <imgui.h> and reshade.hpp, like the rest of the overlay.

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace renodx::addons::dlss5::ui {

namespace tokens {

constexpr ImVec4 Hex(std::uint32_t rgb, float alpha = 1.f) {
  return ImVec4(static_cast<float>((rgb >> 16) & 0xff) / 255.f,
                static_cast<float>((rgb >> 8) & 0xff) / 255.f,
                static_cast<float>(rgb & 0xff) / 255.f, alpha);
}

inline constexpr float kRadiusCard = 12.f;
inline constexpr float kRadiusControl = 7.f;
inline constexpr float kRadiusSmall = 4.f;
inline constexpr float kRowGap = 6.f;
inline constexpr float kSectionGap = 12.f;
inline constexpr float kCardPadding = 12.f;
// Row geometry, in units of the font size so it follows the player's
// ReShade font.  alpha45 gave labels 42 % of the panel, which at 4K put
// every control in the middle of the screen; the label column is now a fixed
// width, and never more than kLabelShare of a narrow panel.  The panel is
// split into two columns at kWideEm, and a slider's value has its own column
// (kValueEm) instead of sitting under the knob.  A panel narrower than
// kStackEm has no room for a label column beside a usable control - ReShade
// docks it at ~450 px and doubles its font at 2160p - so each label goes on
// its own line over a control as wide as the panel.
inline constexpr float kLabelEm = 12.f;
inline constexpr float kLabelShare = 0.42f;
inline constexpr float kWideEm = 60.f;
inline constexpr float kPassNodeEm = 12.f;
// Initial undocked window width; independent of the responsive content layout.
inline constexpr float kColumnEm = 40.f;
inline constexpr float kValueEm = 3.5f;
inline constexpr float kStackEm = 24.f;
// A tooltip's text wraps at this width: ImGui sizes a tooltip to its text and
// never wraps it, so a paragraph tooltip ran as one line across the screen
// (Hook point at 2160p, v8.5.0-rc9).
inline constexpr float kTooltipEm = 35.f;

}  // namespace tokens

enum class ThemeId : std::uint8_t {
  CYBER_NEON, NEXUS_DARK, FLUENT_LIGHT, MIDNIGHT_OLED,
  NEON_VIOLET, TACTICAL_AMBER, AURORA_GLASS,
  CANDIDATE_NEON_VIOLET, CANDIDATE_TACTICAL_AMBER, CANDIDATE_IVORY_STUDIO,
  CANDIDATE_CRIMSON_NOIR, CANDIDATE_AURORA_GLASS,
  OBSIDIAN,
};

struct ThemeTokens {
  ThemeId id;
  const char* slug;
  const char* name;
  const char* description;
  ImVec4 bg_window, bg_card, bg_control, bg_control_hover, bg_control_active;
  ImVec4 stroke, text_primary, text_secondary;
  ImVec4 good, warn, bad, idle;
  ImVec4 accent, accent_hover, accent_active, on_accent;
  ImVec4 node_selected, node_border, connector, slider_knob, switch_knob, slider_rail;
  ImVec4 text_selection;
  float control_border_size = 1.f;
  float control_rounding = tokens::kRadiusControl;
  float card_rounding = tokens::kRadiusCard;
  float row_gap = tokens::kRowGap;

  // Apply glass opacity once at the owning panel, not on every nested child.
  constexpr ImVec4 PanelBackground() const {
    return ImVec4(bg_window.x, bg_window.y, bg_window.z, .80f);
  }
  constexpr ImVec4 PanelCard() const {
    return ImVec4(bg_card.x, bg_card.y, bg_card.z, .48f);
  }
  constexpr ImVec4 SelectedSurface() const {
    constexpr float tint = .22f;
    return ImVec4(node_selected.x + (accent.x - node_selected.x) * tint,
                  node_selected.y + (accent.y - node_selected.y) * tint,
                  node_selected.z + (accent.z - node_selected.z) * tint, 1.f);
  }

  // Instrument readings borrow the theme hue without competing with the
  // full-strength action accent or semantic warning/success colors.
  constexpr ImVec4 MetricValueColor() const {
    constexpr float accent_weight = .65f;
    return ImVec4(text_primary.x + (accent.x - text_primary.x) * accent_weight,
                  text_primary.y + (accent.y - text_primary.y) * accent_weight,
                  text_primary.z + (accent.z - text_primary.z) * accent_weight,
                  text_primary.w);
  }
};

// Immutable palettes, shared geometry. Theme changes select a table entry;
// widgets never rebuild a palette or branch on a theme's identity.
inline constexpr std::array<ThemeTokens, 8> kThemes = {{
    {.id = ThemeId::CYBER_NEON, .slug = "cyber_neon", .name = "Cyber Neon",
     .description = "Precision cyan on deep blue.",
     .bg_window = tokens::Hex(0x0D1421, 0.96f), .bg_card = tokens::Hex(0x141E2B),
     .bg_control = tokens::Hex(0x172333), .bg_control_hover = tokens::Hex(0x213247),
     .bg_control_active = tokens::Hex(0x2B4154), .stroke = tokens::Hex(0x36465A),
     .text_primary = tokens::Hex(0xEEF5FC), .text_secondary = tokens::Hex(0xB1C3D3),
     .good = tokens::Hex(0x9CCF54), .warn = tokens::Hex(0xFFC16B),
     .bad = tokens::Hex(0xFF8A91), .idle = tokens::Hex(0xA4B9CD),
     .accent = tokens::Hex(0x69CCE4), .accent_hover = tokens::Hex(0x90DDF0),
     .accent_active = tokens::Hex(0x50B7D1), .on_accent = tokens::Hex(0x07151D),
     .node_selected = tokens::Hex(0x1C3C4C), .node_border = tokens::Hex(0x546B7C),
     .connector = tokens::Hex(0x91B4C9), .slider_knob = tokens::Hex(0xEEF5FC),
     .switch_knob = tokens::Hex(0x07151D), .slider_rail = tokens::Hex(0x435A6D), .text_selection = tokens::Hex(0x31556E)},
    {.id = ThemeId::NEXUS_DARK, .slug = "nexus_dark", .name = "Nexus Dark",
     .description = "Classic teal and charcoal.",
     .bg_window = tokens::Hex(0x14181A, 0.96f), .bg_card = tokens::Hex(0x1C2224),
     .bg_control = tokens::Hex(0x202628), .bg_control_hover = tokens::Hex(0x2C3739),
     .bg_control_active = tokens::Hex(0x354544), .stroke = tokens::Hex(0x3C494A),
     .text_primary = tokens::Hex(0xEAF0F0), .text_secondary = tokens::Hex(0xB1C0BE),
     .good = tokens::Hex(0xA3CC80), .warn = tokens::Hex(0xF0C078),
     .bad = tokens::Hex(0xFA8F94), .idle = tokens::Hex(0x9EA9AD),
     .accent = tokens::Hex(0x79BEB2), .accent_hover = tokens::Hex(0x9CD5C9),
     .accent_active = tokens::Hex(0x66ACA1), .on_accent = tokens::Hex(0x101918),
     .node_selected = tokens::Hex(0x2B403D), .node_border = tokens::Hex(0x596D6C),
     .connector = tokens::Hex(0xA2BCB5), .slider_knob = tokens::Hex(0xEAF0F0),
     .switch_knob = tokens::Hex(0x101918), .slider_rail = tokens::Hex(0x465958), .text_selection = tokens::Hex(0x38655F)},
    {.id = ThemeId::FLUENT_LIGHT, .slug = "fluent_light", .name = "Fluent Light",
     .description = "Clear blue on bright surfaces.",
     .bg_window = tokens::Hex(0xC6CBD1, 0.98f), .bg_card = tokens::Hex(0xD0D5DB),
     .bg_control = tokens::Hex(0xD8DDE0), .bg_control_hover = tokens::Hex(0xCED9E2),
     .bg_control_active = tokens::Hex(0xBBCDDC), .stroke = tokens::Hex(0x8492A0),
     .text_primary = tokens::Hex(0x202A35), .text_secondary = tokens::Hex(0x344555),
     .good = tokens::Hex(0x335A18), .warn = tokens::Hex(0x714300),
     .bad = tokens::Hex(0x96243B), .idle = tokens::Hex(0x485563),
     .accent = tokens::Hex(0x115587), .accent_hover = tokens::Hex(0x206697),
     .accent_active = tokens::Hex(0x10416C), .on_accent = tokens::Hex(0xF5F8FB),
     .node_selected = tokens::Hex(0xBACDE1), .node_border = tokens::Hex(0x76899D),
     .connector = tokens::Hex(0x4B637B), .slider_knob = tokens::Hex(0x115587),
     .switch_knob = tokens::Hex(0xF5F8FB), .slider_rail = tokens::Hex(0x8195A8), .text_selection = tokens::Hex(0xABC7E1)},
    {.id = ThemeId::MIDNIGHT_OLED, .slug = "midnight_oled", .name = "Midnight OLED",
     .description = "Pure black with restrained green.",
     .bg_window = tokens::Hex(0x060808, 0.98f), .bg_card = tokens::Hex(0x0F1210),
     .bg_control = tokens::Hex(0x111513), .bg_control_hover = tokens::Hex(0x1D261F),
     .bg_control_active = tokens::Hex(0x29372C), .stroke = tokens::Hex(0x3A473E),
     .text_primary = tokens::Hex(0xF0F5F0), .text_secondary = tokens::Hex(0xB6C4B8),
     .good = tokens::Hex(0xA6CD8D), .warn = tokens::Hex(0xE9B65E),
     .bad = tokens::Hex(0xF38A8A), .idle = tokens::Hex(0xA2AEA3),
     .accent = tokens::Hex(0xA0C78E), .accent_hover = tokens::Hex(0xB3DCA2),
     .accent_active = tokens::Hex(0x88B779), .on_accent = tokens::Hex(0x111B0F),
     .node_selected = tokens::Hex(0x23352A), .node_border = tokens::Hex(0x596B5F),
     .connector = tokens::Hex(0xA8C0AB), .slider_knob = tokens::Hex(0xF0F5F0),
     .switch_knob = tokens::Hex(0x111B0F), .slider_rail = tokens::Hex(0x44584B), .text_selection = tokens::Hex(0x426345)},
    {.id = ThemeId::NEON_VIOLET, .slug = "neon_violet", .name = "Neon Violet",
     .description = "Magenta signal lines in a violet night control room.",
     .bg_window = tokens::Hex(0x121119, 0.96f), .bg_card = tokens::Hex(0x191720),
     .bg_control = tokens::Hex(0x211E2A), .bg_control_hover = tokens::Hex(0x302B3B),
     .bg_control_active = tokens::Hex(0x3C324D), .stroke = tokens::Hex(0x494452),
     .text_primary = tokens::Hex(0xF4F0FA), .text_secondary = tokens::Hex(0xC3BACA),
     .good = tokens::Hex(0x83D5B2), .warn = tokens::Hex(0xF4C175),
     .bad = tokens::Hex(0xFA9AAA), .idle = tokens::Hex(0xA99FB5),
     .accent = tokens::Hex(0xCB9DF2), .accent_hover = tokens::Hex(0xE0B8FF),
     .accent_active = tokens::Hex(0xB385D7), .on_accent = tokens::Hex(0x20142B),
     .node_selected = tokens::Hex(0x3D2F53), .node_border = tokens::Hex(0x78688D),
     .connector = tokens::Hex(0xB7A4C8), .slider_knob = tokens::Hex(0xF4F0FA),
     .switch_knob = tokens::Hex(0x20142B), .slider_rail = tokens::Hex(0x514760),
     .text_selection = tokens::Hex(0x665084)},
    {.id = ThemeId::TACTICAL_AMBER, .slug = "tactical_amber", .name = "Tactical Amber",
     .description = "Amber instrumentation over a deep field green chassis.",
     .bg_window = tokens::Hex(0x191713, 0.96f), .bg_card = tokens::Hex(0x22201A),
     .bg_control = tokens::Hex(0x29251F), .bg_control_hover = tokens::Hex(0x383129),
     .bg_control_active = tokens::Hex(0x473D30), .stroke = tokens::Hex(0x534A3D),
     .text_primary = tokens::Hex(0xF3EEE5), .text_secondary = tokens::Hex(0xC7BDA9),
     .good = tokens::Hex(0xB3CB91), .warn = tokens::Hex(0xF5D085),
     .bad = tokens::Hex(0xF29C8B), .idle = tokens::Hex(0xAFA390),
     .accent = tokens::Hex(0xF0BA70), .accent_hover = tokens::Hex(0xFFCC88),
     .accent_active = tokens::Hex(0xDBA157), .on_accent = tokens::Hex(0x2C2012),
     .node_selected = tokens::Hex(0x493A29), .node_border = tokens::Hex(0x7B6B54),
     .connector = tokens::Hex(0xC9B89E), .slider_knob = tokens::Hex(0xF3EEE5),
     .switch_knob = tokens::Hex(0x2C2012), .slider_rail = tokens::Hex(0x655746),
     .text_selection = tokens::Hex(0x775B38)},
    {.id = ThemeId::AURORA_GLASS, .slug = "aurora_glass", .name = "Aurora Glass",
     .description = "Cool translucent layers with mint and blue-gray guidance.",
     .bg_window = tokens::Hex(0x101823, 0.96f), .bg_card = tokens::Hex(0x182432, 0.98f),
     .bg_control = tokens::Hex(0x202C39), .bg_control_hover = tokens::Hex(0x2B4052),
     .bg_control_active = tokens::Hex(0x354A60), .stroke = tokens::Hex(0x46576A),
     .text_primary = tokens::Hex(0xE9F3FA), .text_secondary = tokens::Hex(0xB0C7D8),
     .good = tokens::Hex(0x84DFC3), .warn = tokens::Hex(0xF0C36A),
     .bad = tokens::Hex(0xF28A91), .idle = tokens::Hex(0xA1B5C8),
     .accent = tokens::Hex(0x90B5E4), .accent_hover = tokens::Hex(0xAECEF0),
     .accent_active = tokens::Hex(0x72A1D4), .on_accent = tokens::Hex(0x101D2B),
     .node_selected = tokens::Hex(0x30465D), .node_border = tokens::Hex(0x6B869E),
     .connector = tokens::Hex(0xAEC7DC), .slider_knob = tokens::Hex(0xE9F3FA),
     .switch_knob = tokens::Hex(0x101D2B), .slider_rail = tokens::Hex(0x4C657B),
     .text_selection = tokens::Hex(0x3D638A)},
    {.id = ThemeId::OBSIDIAN, .slug = "obsidian", .name = "Obsidian",
     .description = "Graphite black with cool white and silver.",
     .bg_window = tokens::Hex(0x101114, 0.96f), .bg_card = tokens::Hex(0x17191D),
     .bg_control = tokens::Hex(0x1D2025), .bg_control_hover = tokens::Hex(0x2A2E35),
     .bg_control_active = tokens::Hex(0x363A42), .stroke = tokens::Hex(0x34383F),
     .text_primary = tokens::Hex(0xF0F2F5), .text_secondary = tokens::Hex(0xB9BEC7),
     .good = tokens::Hex(0x91D5AE), .warn = tokens::Hex(0xF2C66E),
     .bad = tokens::Hex(0xF29BA2), .idle = tokens::Hex(0x9AA1AD),
     .accent = tokens::Hex(0xC9CDD4), .accent_hover = tokens::Hex(0xE7E9ED),
     .accent_active = tokens::Hex(0xA9B0BA), .on_accent = tokens::Hex(0x15171B),
     .node_selected = tokens::Hex(0x30343B), .node_border = tokens::Hex(0x555D68),
     .connector = tokens::Hex(0x8F98A4), .slider_knob = tokens::Hex(0xEEF0F3),
     .switch_knob = tokens::Hex(0x15171B), .slider_rail = tokens::Hex(0x454C56),
     .text_selection = tokens::Hex(0x49505B)},
}};

// Historical design directions remain available to the offline snapshot matrix. Ivory
// Studio and Crimson Noir remain candidates until a product review promotes
// them to the public selector; they share the same widget implementation.
inline constexpr std::array<ThemeTokens, 5> kDesignCandidates = {{
    {.id = ThemeId::CANDIDATE_NEON_VIOLET, .slug = "candidate_neon_violet", .name = "Neon Violet",
     .description = "Candidate palette: magenta signal lines in a violet night control room.",
     .bg_window = tokens::Hex(0x120D20), .bg_card = tokens::Hex(0x21142F), .bg_control = tokens::Hex(0x2B1A3E),
     .bg_control_hover = tokens::Hex(0x3A2352), .bg_control_active = tokens::Hex(0x4A2A66), .stroke = tokens::Hex(0x4C3761),
     .text_primary = tokens::Hex(0xF4EAFB), .text_secondary = tokens::Hex(0xB9A4C7), .good = tokens::Hex(0x67D6B0),
     .warn = tokens::Hex(0xFFC66D), .bad = tokens::Hex(0xFF8C9C), .idle = tokens::Hex(0x9C87AE),
     .accent = tokens::Hex(0xF05AC8), .accent_hover = tokens::Hex(0xFF76D7), .accent_active = tokens::Hex(0xC542A2),
     .on_accent = tokens::Hex(0x08020B), .node_selected = tokens::Hex(0x3A1D4C), .node_border = tokens::Hex(0x7D5C96),
     .connector = tokens::Hex(0xA88FC0), .slider_knob = tokens::Hex(0xF4EAFB), .switch_knob = tokens::Hex(0x1A0D20),
     .slider_rail = tokens::Hex(0x66477C), .text_selection = tokens::Hex(0x5B2E68), .control_rounding = 8.f, .card_rounding = 12.f},
    {.id = ThemeId::CANDIDATE_TACTICAL_AMBER, .slug = "candidate_tactical_amber", .name = "Tactical Amber",
     .description = "Candidate palette: amber instrumentation over a deep field green chassis.",
     .bg_window = tokens::Hex(0x171A16), .bg_card = tokens::Hex(0x242923), .bg_control = tokens::Hex(0x2D332B),
     .bg_control_hover = tokens::Hex(0x394338), .bg_control_active = tokens::Hex(0x465242), .stroke = tokens::Hex(0x56614F),
     .text_primary = tokens::Hex(0xF2F0E8), .text_secondary = tokens::Hex(0xB9C0AA), .good = tokens::Hex(0xA4C77A),
     .warn = tokens::Hex(0xF2AF4A), .bad = tokens::Hex(0xF07A69), .idle = tokens::Hex(0x8E9A84),
     .accent = tokens::Hex(0xF2AF4A), .accent_hover = tokens::Hex(0xFFC568), .accent_active = tokens::Hex(0xC7892D),
     .on_accent = tokens::Hex(0x24190A), .node_selected = tokens::Hex(0x403A22), .node_border = tokens::Hex(0x718064),
     .connector = tokens::Hex(0xAAB59B), .slider_knob = tokens::Hex(0xFFF4D6), .switch_knob = tokens::Hex(0x1B1F18),
     .slider_rail = tokens::Hex(0x68745D), .text_selection = tokens::Hex(0x625125), .control_rounding = 3.f, .card_rounding = 7.f, .row_gap = 7.f},
    {.id = ThemeId::CANDIDATE_IVORY_STUDIO, .slug = "candidate_ivory_studio", .name = "Ivory Studio",
     .description = "Candidate palette: warm paper, clay controls and a calm studio rhythm.",
     .bg_window = tokens::Hex(0xE9E3D7), .bg_card = tokens::Hex(0xF7F3EA), .bg_control = tokens::Hex(0xE5DDD0),
     .bg_control_hover = tokens::Hex(0xDCD0C0), .bg_control_active = tokens::Hex(0xD1C1AE), .stroke = tokens::Hex(0xA79D90),
     .text_primary = tokens::Hex(0x2C2A27), .text_secondary = tokens::Hex(0x625C55), .good = tokens::Hex(0x4E743A),
     .warn = tokens::Hex(0x965B2C), .bad = tokens::Hex(0xA63A3A), .idle = tokens::Hex(0x777067),
     .accent = tokens::Hex(0xB56B42), .accent_hover = tokens::Hex(0xC67C50), .accent_active = tokens::Hex(0x965132),
     .on_accent = tokens::Hex(0xFFF9F0), .node_selected = tokens::Hex(0xF0E1D2), .node_border = tokens::Hex(0x9A8B7C),
     .connector = tokens::Hex(0x786F65), .slider_knob = tokens::Hex(0xFFF9F0), .switch_knob = tokens::Hex(0x3A3029),
     .slider_rail = tokens::Hex(0xA9907E), .text_selection = tokens::Hex(0xE0B79E), .control_rounding = 5.f, .card_rounding = 10.f, .row_gap = 8.f},
    {.id = ThemeId::CANDIDATE_CRIMSON_NOIR, .slug = "candidate_crimson_noir", .name = "Crimson Noir",
     .description = "Candidate palette: black, crimson and milk-white signal hierarchy.",
     .bg_window = tokens::Hex(0x120D10), .bg_card = tokens::Hex(0x1A1115), .bg_control = tokens::Hex(0x2A1A20),
     .bg_control_hover = tokens::Hex(0x3A2029), .bg_control_active = tokens::Hex(0x4A2732), .stroke = tokens::Hex(0x70424F),
     .text_primary = tokens::Hex(0xFFF3F0), .text_secondary = tokens::Hex(0xC9AEB0), .good = tokens::Hex(0xA8D08D),
     .warn = tokens::Hex(0xF4C36E), .bad = tokens::Hex(0xF06470), .idle = tokens::Hex(0x9B7C84),
     .accent = tokens::Hex(0xE74D56), .accent_hover = tokens::Hex(0xF36B73), .accent_active = tokens::Hex(0xB93643),
     .on_accent = tokens::Hex(0x24090E), .node_selected = tokens::Hex(0x4A1C26), .node_border = tokens::Hex(0x905361),
     .connector = tokens::Hex(0xC18E95), .slider_knob = tokens::Hex(0xFFF3F0), .switch_knob = tokens::Hex(0x24090E),
     .slider_rail = tokens::Hex(0x713B48), .text_selection = tokens::Hex(0x702631), .control_rounding = 2.f, .card_rounding = 6.f, .row_gap = 7.f},
    {.id = ThemeId::CANDIDATE_AURORA_GLASS, .slug = "candidate_aurora_glass", .name = "Aurora Glass",
     .description = "Candidate palette: cool translucent layers with mint guidance.",
     .bg_window = tokens::Hex(0x0B1B20, 0.96f), .bg_card = tokens::Hex(0x10262B, 0.96f), .bg_control = tokens::Hex(0x18353A, 0.96f),
     .bg_control_hover = tokens::Hex(0x21474A, 0.98f), .bg_control_active = tokens::Hex(0x2B5A5A, 0.98f), .stroke = tokens::Hex(0x4D7377),
     .text_primary = tokens::Hex(0xE2F6F1), .text_secondary = tokens::Hex(0xA3C5C7), .good = tokens::Hex(0x79E0BF),
     .warn = tokens::Hex(0xF0C36A), .bad = tokens::Hex(0xF28A91), .idle = tokens::Hex(0x89AEB4), .accent = tokens::Hex(0x62D9C4),
     .accent_hover = tokens::Hex(0x8BE9D8), .accent_active = tokens::Hex(0x3BB39F), .on_accent = tokens::Hex(0x08201E),
     .node_selected = tokens::Hex(0x174B4B), .node_border = tokens::Hex(0x719BA0), .connector = tokens::Hex(0x9FC7CA),
     .slider_knob = tokens::Hex(0xE2F6F1), .switch_knob = tokens::Hex(0x08201E), .slider_rail = tokens::Hex(0x4D7C80),
     .text_selection = tokens::Hex(0x1E6C67), .control_rounding = 10.f, .card_rounding = 14.f, .row_gap = 8.f},
}};

inline const ThemeTokens& GetTheme(ThemeId id) {
  const auto index = static_cast<std::size_t>(id);
  if (index < kThemes.size() && kThemes[index].id == id) return kThemes[index];
  // The public selector can grow without recycling historical candidate IDs.
  for (const auto& theme : kThemes) {
    if (theme.id == id) return theme;
  }
  for (const auto& candidate : kDesignCandidates) {
    if (candidate.id == id) return candidate;
  }
  return kThemes[0];
}
static const ThemeTokens* current_theme = &kThemes[0];
inline const ThemeTokens& CurrentTheme() { return *current_theme; }
inline ThemeId CurrentThemeId() { return current_theme->id; }
inline void SetTheme(ThemeId id) { current_theme = &GetTheme(id); }

inline ThemeId ParseTheme(std::string_view slug) {
  for (const auto& theme : kThemes) {
    if (slug == theme.slug) return theme.id;
  }
  return ThemeId::CYBER_NEON;
}

// ForkAwesome glyphs, as ReShade merges them (external/reshade/res/fonts/
// forkawesome.h: the subset ReShade ships, which is all the atlas holds).
namespace icons {
inline constexpr const char* kCheck = "\xef\x80\x8c";          // U+F00C ok
inline constexpr const char* kWarning = "\xef\x81\xb1";        // U+F071 warning
inline constexpr const char* kCross = "\xef\x80\x8d";          // U+F00D cancel
inline constexpr const char* kCircle = "\xef\x84\x8c";         // U+F10C circle_empty
inline constexpr const char* kHourglass = "\xef\x89\x92";      // U+F252 hourglass_half
inline constexpr const char* kClipboard = "\xef\x83\xaa";      // U+F0EA clipboard
inline constexpr const char* kFolderOpen = "\xef\x84\x95";     // U+F115 folder_open
inline constexpr const char* kInfo = "\xef\x81\x9a";           // U+F05A info_circle
inline constexpr const char* kWrench = "\xef\x82\xad";         // U+F0AD wrench
inline constexpr const char* kPower = "\xef\x80\x91";          // U+F011 off
inline constexpr const char* kUndo = "\xef\x83\xa2";           // U+F0E2 undo
}  // namespace icons

// Text sizes, relative to the size the player chose for ReShade (its
// FontSize setting, 13 by default): 15 / 13 / 12 at the default, scaled with
// it otherwise, so a player who enlarged ReShade's font keeps that here.
inline float BaseFontSize() {
  const float base = ImGui::GetStyle().FontSizeBase;
  return base > 0.f ? base : 13.f;
}
inline float TitleFontSize() { return BaseFontSize() * (15.f / 13.f); }
inline float ModuleFontSize() { return BaseFontSize() * (14.f / 13.f); }
inline float BodyFontSize() { return BaseFontSize(); }
inline float SmallFontSize() { return BaseFontSize() * (12.f / 13.f); }

inline ImU32 ToU32(const ImVec4& color) { return ImGui::GetColorU32(color); }

// Pushes and pops in one object, so a return from the middle of a panel
// cannot leave a colour or a variable on ReShade's stacks.  The depth
// counter is the U0 witness: the capture lane logs it at the end of every
// callback, and anything but zero is a leak.
inline int style_depth = 0;

class StyleScope {
 public:
  StyleScope() = default;
  StyleScope(const StyleScope&) = delete;
  StyleScope& operator=(const StyleScope&) = delete;
  ~StyleScope() {
    if (vars_ != 0) ImGui::PopStyleVar(vars_);
    if (colors_ != 0) ImGui::PopStyleColor(colors_);
    if (fonts_ != 0) {
      for (int i = 0; i < fonts_; ++i) ImGui::PopFont();
    }
    style_depth -= vars_ + colors_ + fonts_;
  }
  StyleScope& Color(ImGuiCol index, const ImVec4& color) {
    ImGui::PushStyleColor(index, color);
    ++colors_;
    ++style_depth;
    return *this;
  }
  StyleScope& Var(ImGuiStyleVar index, float value) {
    ImGui::PushStyleVar(index, value);
    ++vars_;
    ++style_depth;
    return *this;
  }
  StyleScope& Var(ImGuiStyleVar index, const ImVec2& value) {
    ImGui::PushStyleVar(index, value);
    ++vars_;
    ++style_depth;
    return *this;
  }
  StyleScope& FontSize(float size) {
    ImGui::PushFont(nullptr, size);
    ++fonts_;
    ++style_depth;
    return *this;
  }

 private:
  int colors_ = 0;
  int vars_ = 0;
  int fonts_ = 0;
};

// The panel theme: every colour and shape token ImGui draws our widgets
// with.  Pushed once at the top of the callback.
inline void PushPanelTheme(StyleScope& scope) {
  using namespace tokens;
  scope.Color(ImGuiCol_Text, CurrentTheme().text_primary)
      .Color(ImGuiCol_TextDisabled, CurrentTheme().text_secondary)
      .Color(ImGuiCol_ChildBg, CurrentTheme().bg_window)
      .Color(ImGuiCol_WindowBg, CurrentTheme().bg_card)
      .Color(ImGuiCol_TitleBg, CurrentTheme().bg_control)
      .Color(ImGuiCol_TitleBgActive, CurrentTheme().bg_control_hover)
      .Color(ImGuiCol_TitleBgCollapsed, CurrentTheme().bg_control)
      .Color(ImGuiCol_Border, CurrentTheme().stroke)
      .Color(ImGuiCol_BorderShadow, tokens::Hex(0, 0.f))
      .Color(ImGuiCol_Separator, CurrentTheme().stroke)
      .Color(ImGuiCol_FrameBg, CurrentTheme().bg_control)
      .Color(ImGuiCol_FrameBgHovered, CurrentTheme().bg_control_hover)
      .Color(ImGuiCol_FrameBgActive, CurrentTheme().bg_control_active)
      .Color(ImGuiCol_Button, CurrentTheme().bg_control)
      .Color(ImGuiCol_ButtonHovered, CurrentTheme().bg_control_hover)
      .Color(ImGuiCol_ButtonActive, CurrentTheme().bg_control_active)
      .Color(ImGuiCol_Header, CurrentTheme().bg_card)
      .Color(ImGuiCol_HeaderHovered, CurrentTheme().bg_control_hover)
      .Color(ImGuiCol_HeaderActive, CurrentTheme().bg_control_active)
      .Color(ImGuiCol_SliderGrab, CurrentTheme().accent)
      .Color(ImGuiCol_SliderGrabActive, CurrentTheme().accent_hover)
      .Color(ImGuiCol_CheckMark, CurrentTheme().accent)
      .Color(ImGuiCol_PopupBg, CurrentTheme().bg_card)
      .Color(ImGuiCol_TextLink, CurrentTheme().accent)
      .Color(ImGuiCol_TextSelectedBg, CurrentTheme().text_selection)
      .Color(ImGuiCol_ScrollbarBg, CurrentTheme().bg_window)
      .Color(ImGuiCol_ScrollbarGrab, CurrentTheme().node_border)
      .Color(ImGuiCol_ScrollbarGrabHovered, CurrentTheme().connector)
      .Color(ImGuiCol_ScrollbarGrabActive, CurrentTheme().accent)
      .Color(ImGuiCol_SeparatorHovered, CurrentTheme().accent_hover)
      .Color(ImGuiCol_SeparatorActive, CurrentTheme().accent)
      .Color(ImGuiCol_TableHeaderBg, CurrentTheme().bg_control)
      .Color(ImGuiCol_TableBorderStrong, CurrentTheme().stroke)
      .Color(ImGuiCol_TableBorderLight, CurrentTheme().stroke)
      .Color(ImGuiCol_TableRowBg, tokens::Hex(0, 0.f))
      .Color(ImGuiCol_TableRowBgAlt, CurrentTheme().bg_card)
      // Navigation is the next action; the theme accent remains the selected state.
      .Color(ImGuiCol_NavCursor, CurrentTheme().text_primary)
      .Color(ImGuiCol_InputTextCursor, CurrentTheme().text_primary)
      .Color(ImGuiCol_PlotLines, CurrentTheme().connector)
      .Color(ImGuiCol_PlotLinesHovered, CurrentTheme().accent)
      .Color(ImGuiCol_PlotHistogram, CurrentTheme().accent)
      .Color(ImGuiCol_PlotHistogramHovered, CurrentTheme().accent_hover)
      .Var(ImGuiStyleVar_DisabledAlpha, 0.65f)
      .Var(ImGuiStyleVar_FrameRounding, CurrentTheme().control_rounding)
      .Var(ImGuiStyleVar_FrameBorderSize, CurrentTheme().control_border_size)
      .Var(ImGuiStyleVar_GrabRounding, kRadiusSmall)
      .Var(ImGuiStyleVar_WindowRounding, CurrentTheme().card_rounding)
      .Var(ImGuiStyleVar_ChildRounding, CurrentTheme().card_rounding)
      .Var(ImGuiStyleVar_PopupRounding, CurrentTheme().control_rounding)
      .Var(ImGuiStyleVar_ItemSpacing, ImVec2(CurrentTheme().row_gap, CurrentTheme().row_gap))
      .Var(ImGuiStyleVar_FramePadding, ImVec2(8.f, 4.f));
}

}  // namespace renodx::addons::dlss5::ui
