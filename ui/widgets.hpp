/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// The status card, drawn (PLAN_UI_V7.md 1 and 3).
//
// state_card.hpp decides the card; this draws it: a rounded card with a
// stripe in the card's tone down its left edge, the glyph and title at the
// title size, the body, the counts line, the path note, the numbered fix
// steps and the card's button.  Nothing here decides anything, so a card the
// unit tests have pinned is the card the player sees.  Its text is drawn in
// the panel's language (i18n.hpp); the card itself stays English.
//
// Include after <imgui.h> and reshade.hpp, like theme.hpp.

#pragma once

#include "menu_navigation.hpp"
#include "controller_focus.hpp"
#include "controller_glyphs.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <format>
#include <optional>
#include <string>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

#include "state_card.hpp"
#include "strings.hpp"
#include "theme.hpp"
#include "../stage_plan.hpp"
#include "frame_metrics.hpp"

namespace renodx::addons::dlss5::ui {

// i18n: begin - display strings (tools/i18n/ui_strings.py catalog)
inline const char* StageDisplayName(stage_plan::Stage stage) {
  if (stage == stage_plan::Stage::RENDER) return Tr("Before SR");
  if (stage == stage_plan::Stage::UPSCALED) return Tr("After SR");
  return Tr(stage_plan::Name(stage));
}

// ImGui::SetItemTooltip, with the text wrapped at kTooltipEm.  The one way
// the add-on shows a tooltip.
inline bool ItemTooltipVisible(bool immediate = false) {
  const bool focus = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
  const bool hover = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled);
  // The stale mouse position must not override the dwell while a controller
  // is the effective device. Native keyboard and mouse tooltip behavior remains.
  if (!controller::gamepad_mode || immediate) return hover || focus;
  return focus && controller::FocusTooltipReady();
}
inline void DrawItemTooltipV(const char* fmt, va_list args) {
  StyleScope tooltip;
  tooltip.Color(ImGuiCol_Text, CurrentTheme().text_primary);
  ImGui::BeginTooltip();
  ImGui::PushTextWrapPos((std::min)(ImGui::GetFontSize() * 28.f, ImGui::GetIO().DisplaySize.x * 0.65f));
  ImGui::TextV(fmt, args);
  ImGui::PopTextWrapPos();
  ImGui::EndTooltip();
}
inline void ItemTooltip(const char* fmt, ...) {
  if (!ItemTooltipVisible()) return;
  va_list args;
  va_start(args, fmt);
  DrawItemTooltipV(fmt,args);
  va_end(args);
}
// Genuine unavailability is a reason, not a navigation hint.
inline void UnavailableItemTooltip(const char* fmt, ...) {
  if (!ItemTooltipVisible(true)) return;
  va_list args;
  va_start(args, fmt);
  DrawItemTooltipV(fmt,args);
  va_end(args);
}

inline controller::GlyphColors ShortcutGlyphColors() {
  const auto ink = ToU32(CurrentTheme().text_primary);
  return {ink, ink};
}
inline float FitChordHeight(controller::ChordGlyph glyph, float height, float available) {
  const auto width = controller::ChordGlyphWidth(glyph.buttons, height);
  return width > 0.f ? height * (std::min)(1.f, (std::max)(1.f, available) / width) : height;
}
inline void DrawShortcutGlyph(controller::ChordGlyph glyph, float available = 0.f) {
  if (!glyph) return;
  if (available <= 0.f) available = ImGui::GetContentRegionAvail().x;
  const auto h = FitChordHeight(glyph, ImGui::GetFontSize() * 1.05f, available);
  const auto pos = ImGui::GetCursorScreenPos();
  controller::DrawChordGlyphs(ImGui::GetWindowDrawList(), pos, glyph.buttons, glyph.style, h, ShortcutGlyphColors());
  ImGui::Dummy(ImVec2(controller::ChordGlyphWidth(glyph.buttons,h),h));
  ItemTooltip("%s", controller::ChordName(glyph.buttons,glyph.style).c_str());
}
// Preserve the native button's ID, hit box, focus and input; only its legend changes.
inline bool ShortcutGlyphButton(const char* id, controller::ChordGlyph glyph, float width) {
  const bool clicked = ImGui::Button(id, ImVec2(width, 0.f));
  const auto lo=ImGui::GetItemRectMin(), hi=ImGui::GetItemRectMax();
  const auto padding=ImGui::GetStyle().FramePadding;
  const auto h=FitChordHeight(glyph,ImGui::GetFontSize()*1.05f,hi.x-lo.x-padding.x*2.f);
  const auto w=controller::ChordGlyphWidth(glyph.buttons,h);
  controller::DrawChordGlyphs(ImGui::GetWindowDrawList(), ImVec2((lo.x+hi.x-w)*.5f,(lo.y+hi.y-h)*.5f),
      glyph.buttons,glyph.style,h,ShortcutGlyphColors());
  return clicked;
}
inline constexpr char kShortcutGlyphMarker[] = "\x1f";
// The icon is a separate item: SameLine already supplies the inter-item gap.
// Do not measure separator spaces as part of a line at its wrap boundary.
inline std::array<std::string_view, 2> ShortcutSentenceParts(std::string_view sentence) {
  const auto marker = sentence.find(kShortcutGlyphMarker);
  if (marker == std::string_view::npos) return {sentence, {}};
  auto prefix = sentence.substr(0, marker);
  auto suffix = sentence.substr(marker + 1);
  while (!prefix.empty() && prefix.back() == ' ') prefix.remove_suffix(1);
  while (!suffix.empty() && suffix.front() == ' ') suffix.remove_prefix(1);
  return {prefix, suffix};
}
inline void DrawShortcutSentence(std::string_view sentence, controller::ChordGlyph glyph) {
  const auto draw_wrapped = [](std::string_view words) {
    const float width = (std::max)(1.f, ImGui::GetContentRegionAvail().x - 1.f);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    ImGui::TextWrapped("%.*s", static_cast<int>(words.size()), words.data());
    ImGui::PopTextWrapPos();
  };
  if (!glyph || sentence.find(kShortcutGlyphMarker) == std::string_view::npos) {
    draw_wrapped(sentence);
    return;
  }
  const auto [prefix, suffix] = ShortcutSentenceParts(sentence);
  const auto same_line=[&](float needed) {
    const float right=ImGui::GetCursorScreenPos().x+ImGui::GetContentRegionAvail().x;
    if(ImGui::GetItemRectMax().x+ImGui::GetStyle().ItemSpacing.x+needed<=right) ImGui::SameLine();
  };
  if(!prefix.empty()) {
    draw_wrapped(prefix);
    same_line(controller::ChordGlyphWidth(glyph.buttons,ImGui::GetFontSize()*1.05f));
  }
  DrawShortcutGlyph(glyph);
  if(!suffix.empty()) {
    same_line(ImGui::CalcTextSize(suffix.data(),suffix.data()+suffix.size()).x);
    draw_wrapped(suffix);
  }
}

enum class ControllerGuideKind { BUTTON, ADJUST, SCROLL, DIRECTION };
enum class ControllerGuideContext { DEFAULT, CARD, MOVE, RESIZE };
struct ControllerGuideItem {
  ControllerGuideKind kind;
  uint32_t button = 0;
  const char* label = "";
  ImVec2 at{}, size{};
  float glyph_width = 0.f, text_height = 0.f;
};
struct ControllerGuide {
  std::array<ControllerGuideItem,5> items{};
  size_t count=0;
  float height=0.f, width=0.f, font=0.f, glyph=0.f;
  uint32_t style=1;
};
inline ControllerGuide PlanControllerGuide(uint32_t confirm,uint32_t back,uint32_t style,bool adjusting,bool scrollable,
    ControllerGuideContext context=ControllerGuideContext::DEFAULT) {
  ControllerGuide guide{.width=(std::max)(1.f,ImGui::GetContentRegionAvail().x),.font=SmallFontSize(),.style=style};
  StyleScope guide_font_scope; guide_font_scope.FontSize(guide.font);
  guide.glyph=guide.font*1.15f;
  if(context==ControllerGuideContext::CARD){
    guide.items[guide.count++]={ControllerGuideKind::BUTTON,XINPUT_GAMEPAD_X,Tr("Resize")};
    guide.items[guide.count++]={ControllerGuideKind::BUTTON,XINPUT_GAMEPAD_Y,Tr("Move")};
  }else if(context==ControllerGuideContext::MOVE||context==ControllerGuideContext::RESIZE){
    guide.items[guide.count++]={ControllerGuideKind::DIRECTION,0,Tr(context==ControllerGuideContext::MOVE?"Move":"Resize")};
  }
  guide.items[guide.count++]={adjusting&&context==ControllerGuideContext::DEFAULT?ControllerGuideKind::ADJUST:ControllerGuideKind::BUTTON,confirm,
      Tr(adjusting&&context==ControllerGuideContext::DEFAULT?"Adjust":"Confirm")};
  guide.items[guide.count++]={ControllerGuideKind::BUTTON,back,Tr(context==ControllerGuideContext::MOVE||context==ControllerGuideContext::RESIZE?"Cancel":"Back")};
  if(scrollable&&context!=ControllerGuideContext::MOVE&&context!=ControllerGuideContext::RESIZE)guide.items[guide.count++]={ControllerGuideKind::SCROLL,XINPUT_GAMEPAD_RIGHT_THUMB,Tr("Scroll")};
  const float padding=guide.font*.30f, gap=guide.font*.65f;
  float x=0.f,y=padding,row_height=0.f;
  for(size_t i=0;i<guide.count;++i){
    auto& item=guide.items[i];
    item.glyph_width=item.kind==ControllerGuideKind::ADJUST?guide.glyph*2.2f:
        item.kind==ControllerGuideKind::DIRECTION?guide.glyph*4.6f:
        item.kind==ControllerGuideKind::SCROLL?guide.glyph*1.6f:controller::ButtonGlyphWidth(item.button,guide.glyph);
    const float text_max=(std::max)(1.f,guide.width-item.glyph_width-padding);
    const auto text=ImGui::CalcTextSize(item.label,nullptr,false,text_max);
    item.text_height=text.y;
    item.size=ImVec2((std::min)(guide.width,item.glyph_width+padding+text.x),(std::max)(guide.glyph,text.y));
    if(x>0.f&&x+item.size.x>guide.width) {x=0.f;y+=row_height+padding;row_height=0.f;}
    item.at=ImVec2(x,y);x+=item.size.x+gap;row_height=(std::max)(row_height,item.size.y);
  }
  guide.height=y+row_height+padding;
  return guide;
}
inline void DrawControllerGuide(const ControllerGuide& guide) {
  auto* list=ImGui::GetWindowDrawList();
  const auto base=ImGui::GetCursorScreenPos();
  const auto colors=ShortcutGlyphColors();
  list->AddLine(base,ImVec2(base.x+guide.width,base.y),ToU32(CurrentTheme().stroke));
  const float padding=guide.font*.30f;
  for(size_t i=0;i<guide.count;++i){
    const auto& item=guide.items[i];
    const ImVec2 origin(base.x+item.at.x,base.y+item.at.y);
    const auto icon=ImVec2(origin.x,origin.y+(item.size.y-guide.glyph)*.5f);
    if(item.kind==ControllerGuideKind::ADJUST){
      controller::DrawButtonGlyph(list,icon,guide.glyph,XINPUT_GAMEPAD_DPAD_LEFT,guide.style,colors);
      controller::DrawButtonGlyph(list,ImVec2(icon.x+guide.glyph*1.2f,icon.y),guide.glyph,XINPUT_GAMEPAD_DPAD_RIGHT,guide.style,colors);
    }else if(item.kind==ControllerGuideKind::DIRECTION){
      constexpr uint32_t dirs[]={XINPUT_GAMEPAD_DPAD_LEFT,XINPUT_GAMEPAD_DPAD_UP,XINPUT_GAMEPAD_DPAD_DOWN,XINPUT_GAMEPAD_DPAD_RIGHT};
      for(size_t i=0;i<std::size(dirs);++i)
        controller::DrawButtonGlyph(list,ImVec2(icon.x+guide.glyph*1.2f*i,icon.y),guide.glyph,dirs[i],guide.style,colors);
    }else{
      controller::DrawButtonGlyph(list,icon,guide.glyph,item.button,guide.style,colors);
      if(item.kind==ControllerGuideKind::SCROLL){
        // Vertical arrows describe stick movement, not another button press.
        const float x=icon.x+guide.glyph*1.32f,y=icon.y+guide.glyph*.5f,r=guide.glyph*.12f;
        const float t=(std::max)(1.f,guide.glyph*.06f);
        list->AddLine(ImVec2(x,y-guide.glyph*.40f),ImVec2(x,y+guide.glyph*.40f),colors.ink,t);
        list->AddLine(ImVec2(x,y-guide.glyph*.40f),ImVec2(x-r,y-guide.glyph*.40f+r),colors.ink,t);
        list->AddLine(ImVec2(x,y-guide.glyph*.40f),ImVec2(x+r,y-guide.glyph*.40f+r),colors.ink,t);
        list->AddLine(ImVec2(x,y+guide.glyph*.40f),ImVec2(x-r,y+guide.glyph*.40f-r),colors.ink,t);
        list->AddLine(ImVec2(x,y+guide.glyph*.40f),ImVec2(x+r,y+guide.glyph*.40f-r),colors.ink,t);
      }
    }
    const float wrap=(std::max)(1.f,item.size.x-item.glyph_width-padding);
    list->AddText(ImGui::GetFont(),guide.font,ImVec2(origin.x+item.glyph_width+padding,
        origin.y+(item.size.y-item.text_height)*.5f),ToU32(CurrentTheme().text_secondary),item.label,nullptr,wrap);
  }
  ImGui::Dummy(ImVec2(guide.width,guide.height));
}

inline ImVec4 ToneColor(CardTone tone) {
  switch (tone) {
    case CardTone::kGood: return CurrentTheme().good;
    case CardTone::kWarn: return CurrentTheme().warn;
    case CardTone::kBad: return CurrentTheme().bad;
    case CardTone::kIdle: return CurrentTheme().idle;
  }
  return CurrentTheme().idle;
}

// The tone as 8-bit RGB, for the capture lane's pixel count.
inline std::uint32_t ToneRgb(CardTone tone) {
  const ImVec4 color = ToneColor(tone);
  const auto channel = [](float value) {
    return static_cast<std::uint32_t>(value * 255.f + 0.5f);
  };
  return (channel(color.x) << 16) | (channel(color.y) << 8) | channel(color.z);
}

inline const char* GlyphIcon(CardGlyph glyph) {
  switch (glyph) {
    case CardGlyph::kCheck: return icons::kCheck;
    case CardGlyph::kWarning: return icons::kWarning;
    case CardGlyph::kCross: return icons::kCross;
    case CardGlyph::kIdle: return icons::kCircle;
    case CardGlyph::kWaiting: return icons::kHourglass;
    case CardGlyph::kInfo: return icons::kInfo;
  }
  return icons::kCircle;
}

inline const char* ActionLabel(CardAction action) {
  switch (action) {
    case CardAction::kTurnOn: return Tr("Turn on");
    case CardAction::kOpenDiagnostics: return Tr("Open Diagnostics");
    case CardAction::kDismiss: return Tr("Got it");
    case CardAction::kNone: break;
  }
  return nullptr;
}

inline constexpr float kStripeWidth = 4.f;

inline const char* FrameGenText(const StatusCard& card) {
  if (card.frame_gen_multiplier <= 1) {
    return card.observed_fg_route == FgRoute::kBeforeFg ? text::kFgBeforeUnknown
           : card.fg_declared                           ? text::kFgDeclared
                                                        : text::kFgStatusUnknown;
  }
  switch (card.observed_fg_route) {
    case FgRoute::kBeforeFg:         return text::kFrameGenBeforeFg;
    case FgRoute::kEveryPresent:
    case FgRoute::kFallbackPresent:  return text::kFrameGenEvery;
    case FgRoute::kGameFrames:       return text::kFrameGenGameFrames;
    case FgRoute::kFallbackUpscaled: return text::kFrameGenFallback;
    default:                         return text::kFrameGenUnconfirmed;
  }
}

// Keep complete UTF-8 characters when a single-line summary or label is shortened.
inline std::string Ellipsize(const char* text, float width) {
  std::string shown(text);
  if (ImGui::CalcTextSize(text).x <= width) return shown;
  while (!shown.empty() && ImGui::CalcTextSize((shown + "...").c_str()).x > width) {
    while (!shown.empty() && (static_cast<unsigned char>(shown.back()) & 0xC0) == 0x80) {
      shown.pop_back();
    }
    if (!shown.empty()) shown.pop_back();
  }
  return shown + "...";
}

// A native TextLink has no wrapping or width argument. Keep its single
// navigation item inside a narrow host, including any reserved glyph suffix.
inline std::string FittedLinkCaption(const char* title, const char* suffix = "") {
  const float available = ImGui::GetContentRegionAvail().x;
  std::string full = std::string(title) + suffix;
  if (ImGui::CalcTextSize(full.c_str()).x <= available) return full;
  const float tail = ImGui::CalcTextSize(suffix).x;
  return Ellipsize(title, (std::max)(0.f, available - tail - 1.f)) + suffix;
}

inline bool ProfileSlotButton(const char* id, const char* label, ImVec2 size, bool selected, bool official = false) {
  StyleScope style;
  if (official) {
    size.y = (std::max)(size.y, ImGui::GetFrameHeight() * 1.35f);
  }
  if (selected) {
    style.Color(ImGuiCol_Button, CurrentTheme().SelectedSurface())
        .Color(ImGuiCol_ButtonHovered, CurrentTheme().SelectedSurface())
        .Color(ImGuiCol_ButtonActive, CurrentTheme().node_selected)
        .Color(ImGuiCol_Border, CurrentTheme().accent)
        .Var(ImGuiStyleVar_FrameBorderSize, 1.5f);
  }
  bool pressed;
  {
    StyleScope hidden;
    hidden.Color(ImGuiCol_Text, ImVec4(0.f, 0.f, 0.f, 0.f));
    pressed = ImGui::Button(id, size);
  }
  const ImVec2 begin = ImGui::GetItemRectMin();
  const ImVec2 end = ImGui::GetItemRectMax();
  const std::string shown = Ellipsize(label, end.x - begin.x - ImGui::GetStyle().FramePadding.x * 2.f);
  const ImVec2 text = ImGui::CalcTextSize(shown.c_str());
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(begin, end, true);
  draw->AddText(ImVec2(begin.x + (end.x - begin.x - text.x) * 0.5f,
                       begin.y + (end.y - begin.y - text.y) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), shown.c_str());
  if (selected) {
    const float inset = ImGui::GetStyle().FramePadding.x;
    draw->AddLine(ImVec2(begin.x + inset, end.y - 2.f), ImVec2(end.x - inset, end.y - 2.f),
                  ToU32(CurrentTheme().accent), 2.f);
  }
  draw->PopClipRect();
  return pressed;
}

struct ProcessingChainLine {
  std::string text;
  ImVec2 size;
};

struct ProcessingChainNode {
  std::vector<ProcessingChainLine> lines;
  float content_height = 0.f;
};

// Measure the actual wrapped lines, rather than centering a multiline button's
// widest bounding box. Use ImGui's exported measurement API for ReShade hosts.
inline ProcessingChainNode MeasureProcessingChainNode(const std::array<std::string, 3>& text, float width) {
  ProcessingChainNode node;
  const float available = (std::max)(1.f, width - ImGui::GetStyle().FramePadding.x * 2.f);
  for (const auto& section : text) {
    size_t begin = 0;
    do {
      size_t end = begin;
      size_t word_break = begin;
      while (end < section.size() && section[end] != '\n') {
        size_t next = end + 1;
        while (next < section.size() && (static_cast<unsigned char>(section[next]) & 0xC0) == 0x80) {
          ++next;
        }
        if (end > begin && ImGui::CalcTextSize(section.data() + begin, section.data() + next, false).x > available) {
          if (word_break > begin) end = word_break;
          break;
        }
        if (section[end] == ' ') word_break = end;
        end = next;
      }
      std::string line = section.substr(begin, end - begin);
      const ImVec2 size = ImGui::CalcTextSize(line.c_str(), nullptr, false);
      node.lines.push_back({.text = std::move(line), .size = size});
      node.content_height += size.y;
      begin = end;
      if (begin < section.size() && section[begin] == '\n') ++begin;
      while (begin < section.size() && section[begin] == ' ') ++begin;
    } while (begin < section.size());
  }
  node.content_height += ImGui::GetStyle().ItemInnerSpacing.y * (node.lines.size() - 1);
  return node;
}

inline bool ProcessingChainButton(const ProcessingChainNode& node, ImVec2 size, bool selected, unsigned pass = 0) {
  StyleScope style;
  style.Color(ImGuiCol_Button, selected ? CurrentTheme().node_selected : CurrentTheme().bg_card)
      .Color(ImGuiCol_Border, selected ? CurrentTheme().accent : CurrentTheme().node_border)
      .Var(ImGuiStyleVar_FrameBorderSize, selected ? 2.f : 1.f);
  // Keep a real button for keyboard navigation, hit testing and tooltips.
  const bool pressed = ImGui::Button("###chain_pass", size);
  controller::Track("chain_pass", pass);
  const ImVec2 begin = ImGui::GetItemRectMin();
  const ImVec2 end = ImGui::GetItemRectMax();
  float y = begin.y + (size.y - node.content_height) * 0.5f;
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(begin, end, true);
  size_t line_index = 0;
  for (const auto& line : node.lines) {
    draw->AddText(ImVec2(begin.x + (size.x - line.size.x) * 0.5f, y),
                  ToU32(line_index++ == 0 ? CurrentTheme().text_primary : CurrentTheme().text_secondary), line.text.c_str());
    y += line.size.y + ImGui::GetStyle().ItemInnerSpacing.y;
  }
  draw->PopClipRect();
  return pressed;
}

struct StatusSummaryFields {
  // Already formatted snapshot values. No runtime state is read by this widget.
  std::string resolution;
  std::string stage;
  std::string gpu;
  std::string fps;
  std::string fg;
  std::string resolution_ratio;
  const char* fps_label = "FPS";
  const char* fps_tip = frame_metrics::SourceTip(frame_metrics::Source::NONE);
  std::string fg_tip = "Observed frame generation route. FG GPU duration is unavailable.";
  std::string resolution_tip = "No current completed sample";
  const char* stage_tip = "Execution evidence for the current chain. A requested stage is not proof of execution.";
  const char* gpu_tip = "Recent valid NR GPU time. Shows — when no measurement is available.";
  bool gpu_reference = false;
  std::string low, pacing, pcl, base, p95, algorithm;
  uint32_t source_pid = 0;
  uint32_t output_pid = 0;
  struct HardwareSamples {
    std::optional<double> fps;
    uint32_t base = 0, generated = 0, repeated = 0, unknown = 0;
  } hardware;
};

// The in-game monitor can be completely transparent. Its readable ink is
// independent of theme accents; state symbols and graph series keep their own colors.
inline constexpr ImVec4 kMonitorValueInk=tokens::Hex(0xFFFFFF);
inline constexpr ImVec4 kMonitorLabelInk=tokens::Hex(0xF2F4F6);
inline constexpr ImVec4 kMonitorUnitInk=tokens::Hex(0xE6EBEF);

inline constexpr const char* kFrameReceiptHelp = "Displayed FPS uses hardware display timing; OS FPS uses OS display timing. Base FPS counts displayed game frames without generated frames. — means no valid reading.";
inline constexpr const char* kPclReceiptHelp = "PC latency (PCL) adds average game input-to-simulation time to average simulation-to-OS-display time (ms). — means matching current input/display samples are unavailable; display panel response is not measured.";
inline std::string FpsTooltip(const StatusSummaryFields& fields) {
  std::string text = Tr(fields.fps_tip);
  text += std::string("\n") + Tr(kFrameReceiptHelp);
  const auto& samples = fields.hardware;
  if (samples.fps || samples.base || samples.generated || samples.repeated || samples.unknown) {
    text += std::format("\n{}  {}\n{}\n{} / {} / {} / {}", Tr("Hardware-timed FPS"),
        samples.fps ? std::format("{:.1f}", *samples.fps) : "—",
        Tr("Hardware samples (base / generated / repeated / unknown)"),
        samples.base, samples.generated, samples.repeated, samples.unknown);
  }
  if (fields.source_pid && fields.output_pid) {
    text += std::format("\n{}  {}\n{}  {}", Tr("Game PID"), fields.source_pid,
        Tr("Display PID"), fields.output_pid);
  }
  return text;
}
inline void MonitorActionTooltip(const StatusSummaryFields& fields,const std::string& hotkey) {
  const auto* action=Tr("Open the movable runtime monitor. Diagnostics remain available separately.");
  if(controller::gamepad_mode){
    // Use the existing focusable monitor action for the same descriptions
    // that a mouse can inspect directly on the noninteractive readings.
    if(!ItemTooltipVisible())return;
    const auto fps=FpsTooltip(fields);
    ItemTooltip("%s%s%s\n%s\n\n%s\n%s: %s\n%s",
        Tr("Runtime monitor"),hotkey.empty()?"":" · ",hotkey.c_str(),action,
        fps.c_str(),Tr("FG multiplier"),fields.fg_tip.c_str(),Tr(kPclReceiptHelp));
  }else{
    ItemTooltip("%s%s%s\n%s",Tr("Runtime monitor"),hotkey.empty()?"":" · ",hotkey.c_str(),action);
  }
}

// Reserve representative widths instead of measuring live values, so the
// three metric groups stay in place as their readings change.
inline const char* CompactMetricLabel(const char* key) {
  const char* translated = Tr(key);
  if ((std::string_view(key) == "FG" || std::string_view(key) == "FPS")
      && ImGui::CalcTextSize(translated).x > ImGui::CalcTextSize("WWW").x) return key;
  return translated;
}

struct SummaryMetricGeometry {
  std::array<float, 3> widths;
  float gap;
  float inner;

  float Width(int columns) const {
    float total = gap * (columns - 1);
    for (int index = 0; index < columns; ++index) total += widths[index];
    return total;
  }
};

// Each group has intrinsic width, including its longest ordinary status text.
// Numeric values share the group's right edge while status text stays left aligned.
inline SummaryMetricGeometry MeasureSummaryMetrics() {
  const float font = ImGui::GetFontSize();
  const float inner = font * .45f;
  const auto pair = [&](const char* label, const char* sample) {
    return ImGui::CalcTextSize(CompactMetricLabel(label)).x + inner + ImGui::CalcTextSize(sample).x;
  };
  const float fg = pair("FG", "8×");
  const float pacing = (std::max)({ImGui::CalcTextSize(Tr("Streamline")).x,
      ImGui::CalcTextSize(Tr("NVIDIA driver")).x, ImGui::CalcTextSize(Tr("Intel SDK")).x,
      ImGui::CalcTextSize(Tr("Nexus pacing")).x, ImGui::CalcTextSize("AMD FSR").x});
  const float algorithm = (std::max)({ImGui::CalcTextSize("XeSS-FG").x, ImGui::CalcTextSize("DLSS-G").x,
      ImGui::CalcTextSize("NVIDIA VFG").x, ImGui::CalcTextSize("AMD FSR FG").x,
      ImGui::CalcTextSize(Tr("Native DLSS-G")).x, ImGui::CalcTextSize(Tr("Native XeSS-FG")).x,
      ImGui::CalcTextSize(Tr("Native FSR 3.0")).x, ImGui::CalcTextSize(Tr("Native FSR 3.1")).x});
  return {{(std::max)({pair("FPS", "9999"), pair("OS FPS", "9999"), pair("1%L", "9999"), pair("Base", "9999")}),
      (std::max)({pair("PCL", "999.9ms"), pair("NR", "999.9ms"), pair("DFT", "999.9ms")}),
      (std::max)({fg, algorithm, (std::min)(pacing, font * 8.f)})},
      font * 1.15f, inner};
}

struct SummaryMetricLayout {
  int columns = 3;
  int groups = 3;
  int lines = 3;
  bool stacked = false;
  float scale = 1.f;
};

inline float SummaryMetricBandWidth(const SummaryMetricGeometry& geometry, int columns, int groups) {
  float widest = 0.f;
  for (int first = 0; first < groups; first += columns) {
    const int last = (std::min)(groups, first + columns);
    float width = geometry.gap * (last - first - 1);
    for (int col = first; col < last; ++col) width += geometry.widths[col];
    widest = (std::max)(widest, width);
  }
  return widest;
}

inline SummaryMetricLayout PlanSummaryMetrics(float available) {
  const auto geometry = MeasureSummaryMetrics();
  constexpr float min_scale = .82f;
  // Keep a full three-column monitor at normal widths. In an exceptionally
  // narrow settings panel, flow the same groups onto the next band rather
  // than cutting off digits or making the type illegibly small.
  for (int columns : {3, 2, 1}) {
    const float width = SummaryMetricBandWidth(geometry, columns, 3);
    if (width * min_scale <= available) {
      return {columns, 3, ((3 + columns - 1) / columns) * 3, false, (std::min)(1.f, available / width)};
    }
  }
  // A single pair may not fit when the user uses very large global fonts.
  // In that case its name and value occupy separate lines.
  return {1, 3, 18, true, min_scale};
}

inline int SummaryMetricColumns(float available) {
  return PlanSummaryMetrics(available).columns;
}

inline void DrawStatusMetrics(const StatusSummaryFields& fields, float available, bool monitor_ink = false) {
  const auto layout = PlanSummaryMetrics(available);
  StyleScope compact;
  // PushFont takes the *unscaled* base size. Passing GetFontSize() applies
  // ReShade's global font/DPI scaling a second time.
  if (layout.scale < 1.f) compact.FontSize(BaseFontSize() * layout.scale);
  const auto geometry = MeasureSummaryMetrics();
  const float limit = (std::max)(1.f, available);
  const float fit = (std::min)(1.f, limit / SummaryMetricBandWidth(geometry, layout.columns, layout.groups));
  std::array<float, 3> offsets{};
  std::array<float, 3> boundaries{};
  for (int first = 0; first < layout.groups; first += layout.columns) {
    const int last = (std::min)(layout.groups, first + layout.columns);
    const int count = last - first;
    float band_width = (count - 1) * geometry.gap;
    for (int col = first; col < last; ++col) band_width += geometry.widths[col];
    // Share surplus horizontal space between groups, not between individual
    // labels and readings. Compact pairs retain their natural width even on
    // a large status panel, while each group occupies its share of the band.
    const float extra = layout.stacked ? 0.f : (std::max)(0.f, limit - band_width * fit) / count;
    float x = 0.f;
    for (int col = first; col < last; ++col) {
      offsets[col] = x + extra * .5f;
      boundaries[col] = x - geometry.gap * fit * .5f;
      x += geometry.widths[col] * fit + extra + geometry.gap * fit;
    }
  }
  const auto origin = ImGui::GetCursorPos();
  const auto screen_origin = ImGui::GetCursorScreenPos();
  const float line = ImGui::GetTextLineHeightWithSpacing();
  // Dividers occupy existing gutters; they do not change group widths or
  // input geometry. Only adjacent groups in the same three-row band are divided.
  auto* draw = ImGui::GetWindowDrawList();
  const auto divider = ImGui::GetColorU32(ImGuiCol_Border, .8f);
  const float font = ImGui::GetFontSize();
  for (int col = 1; col < layout.groups; ++col) {
    if (col % layout.columns == 0) continue;
    const float x = screen_origin.x + boundaries[col];
    const float y = screen_origin.y + (col / layout.columns) * 3.f * line;
    draw->AddLine(ImVec2(x, y + font * .12f), ImVec2(x, y + 3.f * line - font * .30f), divider);
  }
  const auto& theme = CurrentTheme();
  const ImVec4 metric_value_color = monitor_ink ? kMonitorValueInk : theme.MetricValueColor();
  const auto cell = [&](int col, int row, const char* label, const std::string& value, const char* tip = nullptr) {
    const int band = col / layout.columns;
    const int row_offset = layout.stacked ? (band * 6 + row * 2) : (band * 3 + row);
    const ImVec2 at(origin.x + offsets[col], origin.y + row_offset * line);
    const float width = layout.stacked ? limit : geometry.widths[col] * fit;
    ImGui::SetCursorPos(at);
    ImGui::BeginGroup();
    const auto* name = CompactMetricLabel(label);
    const auto* display = value.empty() ? "—" : value.c_str();
    const float measured = ImGui::CalcTextSize(display).x;
    const float name_width = ImGui::CalcTextSize(name).x;
    if (*name) {
      ImGui::PushStyleColor(ImGuiCol_Text, monitor_ink ? kMonitorLabelInk : theme.text_secondary);
      ImGui::TextUnformatted(name);
      ImGui::PopStyleColor();
    }
    const float left = *name && !layout.stacked ? name_width + geometry.inner * fit : 0.f;
    ImGui::SetCursorPos(ImVec2(at.x + (*name && !layout.stacked ? (std::max)(left, width - measured) : 0.f),
                              at.y + (layout.stacked && *name ? line : 0.f)));
    const float space = (std::max)(0.f, width - left);
    const bool missing = value.empty() || value == "—";
    const bool numeric = !missing && *name && value.front() >= '0' && value.front() <= '9';
    const ImVec4 text_color = monitor_ink ? kMonitorValueInk
        : missing ? theme.text_secondary : numeric ? metric_value_color : theme.text_primary;
    ImGui::PushStyleColor(ImGuiCol_Text, text_color);
    if (measured <= space || value.empty() || (value.front() >= '0' && value.front() <= '9')) {
      ImGui::TextUnformatted(display);
    } else {
      // Textual statuses can be longer than a number. Keep a visible
      // missing-count marker rather than presenting a clipped number.
      ImGui::TextUnformatted(space >= ImGui::CalcTextSize("...").x ? Ellipsize(display, space).c_str() : "—");
    }
    ImGui::PopStyleColor();
    ImGui::EndGroup();
    if (col == 0 && row == 0) {
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ItemTooltip("%s", FpsTooltip(fields).c_str());
      }
    } else if (tip) {
      ItemTooltip("%s", Tr(tip));
    } else if (measured > space) {
      ItemTooltip("%s", display);
    }
  };
  cell(0, 0, !monitor_ink && std::string_view(fields.fps_label) == "OS FPS" ? "OS FPS" : "FPS", fields.fps, fields.fps_tip);
  cell(0, 1, "1%L", fields.low, "1% LOW");
  cell(0, 2, "Base", fields.base,kFrameReceiptHelp);
  cell(1, 0, "PCL", fields.pcl,kPclReceiptHelp);
  cell(1, 1, "NR", fields.gpu, fields.gpu_tip);
  cell(1, 2, "DFT", fields.p95, "Displayed Frame Time (P95): 95% of displayed frame intervals are at or below this value.");
  const auto& fg = fields.fg;
  if (fg.size() > 1 && fg.back() == 'x' && fg.front() >= '0' && fg.front() <= '9') {
    cell(2, 0, "FG", fg.substr(0, fg.size() - 1) + "×", fields.fg_tip.c_str());
  } else if (fg == Tr("Pending confirmation")) {
    cell(2, 0, "FG", Tr("Pending"), fields.fg_tip.c_str());
  } else {
    cell(2, 0, "FG", fg, fields.fg_tip.c_str());
  }
  cell(2, 1, "", fields.algorithm, fields.fg_tip.c_str());
  cell(2, 2, "", fields.pacing, fields.fg_tip.c_str());
  ImGui::SetCursorPos(ImVec2(origin.x, origin.y + line * layout.lines));
  ImGui::Dummy(ImVec2(0.f, 0.f));
}

inline std::string_view OverviewFgReading(const StatusSummaryFields& fields) {
  const auto& observed=fields.fg;
  if(observed.empty())return "—";
  if(observed==Tr("Not enabled"))return Tr("Off");
  if(observed==Tr("Pending confirmation"))return Tr("Pending");
  return observed;
}
inline bool OverviewNumericMultiplier(std::string_view value) {
  return value.size()>1&&value.ends_with('x')&&
      std::ranges::all_of(value.substr(0,value.size()-1),[](char c){return c>='0'&&c<='9';});
}
// Use the real number strings and translated labels at readable sizes when
// allocating the overview columns, not a fixed combined-width threshold.
inline float OverviewMetricsMinimumWidth(const StatusSummaryFields& fields) {
  const float font=BodyFontSize();
  const float gap=ImGui::GetStyle().ItemSpacing.x;
  float cell=font*3.4f;
  {
    StyleScope label;
    label.FontSize(SmallFontSize()*.94f);
    for(const char* text:{Tr(fields.fps_label),Tr("FG multiplier"),Tr("Latency (PCL)")})
      cell=(std::max)(cell,ImGui::CalcTextSize(text).x);
  }
  {
    const std::string_view readings[]{fields.fps,OverviewFgReading(fields),fields.pcl};
    const float sizes[]{font*1.65f,font*(OverviewNumericMultiplier(readings[1])?1.4f:1.f),font*1.4f};
    for(size_t i=0;i<std::size(readings);++i){
      StyleScope reading;
      reading.FontSize(sizes[i]);
      const auto value=readings[i].empty()?std::string_view("—"):readings[i];
      cell=(std::max)(cell,ImGui::CalcTextSize(value.data(),value.data()+value.size()).x+font*.12f);
    }
  }
  return 3.f*cell+gap*2.f;
}
inline std::string SummaryWarningsLabel(unsigned warnings) {
  char label[256]{};
  std::snprintf(label,sizeof(label),Tr(text::kStatusDetails),warnings);
  return label;
}
// Draw immediately after the existing section caption. Only a real warning
// owns this one focusable control; the localized detail is still its tooltip.
inline bool OverviewWarningBadge(unsigned warnings) {
  if (!warnings) return false;
  const auto title_lo=ImGui::GetItemRectMin();
  const auto title_hi=ImGui::GetItemRectMax();
  const auto following=ImGui::GetCursorScreenPos();
  const float available=ImGui::GetContentRegionAvail().x;
  const auto padding=ImGui::GetStyle().FramePadding;
  const float gap=ImGui::GetStyle().ItemSpacing.x;
  const auto count=std::to_string(warnings);
  const auto number=ImGui::CalcTextSize(count.c_str());
  const float diameter=ImGui::GetFontSize()*1.05f;
  const float inner_gap=ImGui::GetStyle().ItemInnerSpacing.x;
  const ImVec2 size(diameter+inner_gap+number.x+2.f*padding.x,
                    (std::max)(diameter,number.y)+2.f*padding.y);
  const float x=(std::max)(following.x,following.x+available-size.x-gap*.5f);
  if (x>=title_hi.x+gap) {
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(x,(title_lo.y+title_hi.y-size.y)*.5f));
  } else {
    ImGui::SetCursorScreenPos(ImVec2(x,following.y));
  }
  StyleScope badge;
  badge.Color(ImGuiCol_Button,ImVec4(0.f,0.f,0.f,0.f)).Var(ImGuiStyleVar_FrameBorderSize,0.f);
  const bool clicked=ImGui::Button("###status_warnings",size);
  controller::Track("status_warnings");
  const auto lo=ImGui::GetItemRectMin();
  const auto hi=ImGui::GetItemRectMax();
  if(ImGui::IsItemVisible()){
    auto* draw=ImGui::GetWindowDrawList();
    const auto ink=ToU32(CurrentTheme().warn);
    const float radius=diameter*.44f;
    const ImVec2 center(lo.x+padding.x+diameter*.5f,(lo.y+hi.y)*.5f);
    const float stroke=(std::max)(1.f,diameter*.065f);
    draw->AddCircle(center,radius,ink,20,stroke);
    draw->AddLine(ImVec2(center.x,center.y-radius*.55f),
                  ImVec2(center.x,center.y+radius*.08f),ink,stroke);
    draw->AddCircleFilled(ImVec2(center.x,center.y+radius*.47f),stroke*.57f,ink,8);
    draw->AddText(ImGui::GetFont(),ImGui::GetFontSize(),
        ImVec2(lo.x+padding.x+diameter+inner_gap,(lo.y+hi.y-number.y)*.5f),
        ink,count.c_str());
  }
  const auto detail=SummaryWarningsLabel(warnings);
  ItemTooltip("%s",detail.c_str());
  const auto after=ImGui::GetCursorScreenPos();
  ImGui::SetCursorScreenPos(ImVec2(following.x,(std::max)(following.y,after.y)));
  return clicked;
}

// Overview uses the same authoritative metric strings as the runtime monitor.
// Keep the receipt basis in the tooltip and diagnostics even when the compact
// displayed/OS rate shares the FPS label; missing readings stay unknown.
inline void DrawOverviewMetrics(const StatusSummaryFields& fields, float width,
                                std::optional<float> row_center = std::nullopt) {
  ImVec2 origin = ImGui::GetCursorPos();
  ImVec2 screen = ImGui::GetCursorScreenPos();
  const float font = BodyFontSize();
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float label_size = SmallFontSize() * .94f;
  const float unit_gap = font * .10f;
  const char* labels[]{Tr(std::string_view(fields.fps_label)=="OS FPS"?"FPS":fields.fps_label),
                       Tr("FG multiplier"), Tr("Latency (PCL)")};
  std::array<std::string_view,3> numbers{
      fields.fps.empty()?std::string_view("—"):std::string_view(fields.fps),
      OverviewFgReading(fields),
      fields.pcl.empty()?std::string_view("—"):std::string_view(fields.pcl)};
  std::array<std::string_view,3> units{};
  const bool numeric_fg=OverviewNumericMultiplier(numbers[1]);
  if(numeric_fg){
    numbers[1].remove_suffix(1);
    units[1]="×";
  }
  // Only the leading frame rate is a headline. The other readings and
  // genuine nonnumeric FG states remain legible, including in narrow hosts.
  const std::array<float,3> preferred_value_sizes{font*2.10f,font*(numeric_fg?1.65f:1.f),font*1.65f};
  // PCL uses the existing measured value's ms suffix, never a fabricated unit.
  // Keep it visually secondary without changing the receipt or its precision.
  if (numbers[2].size() > 2 && numbers[2].ends_with("ms")) {
    units[2] = numbers[2].substr(numbers[2].size() - 2);
    numbers[2].remove_suffix(2);
    if (numbers[2].ends_with(' ')) numbers[2].remove_suffix(1);
  }
  const auto measure = [](std::string_view text) {
    return text.empty() ? ImVec2{} : ImGui::CalcTextSize(text.data(), text.data() + text.size());
  };
  std::array<float, 3> unit_width{}, value_width{};
  float unit_height = 0.f;
  {
    StyleScope unit_font;
    unit_font.FontSize(label_size);
    unit_height = ImGui::GetTextLineHeight();
    for (size_t i = 0; i < units.size(); ++i) {
      unit_width[i] = units[i].empty() ? 0.f : measure(units[i]).x + unit_gap;
    }
  }
  const float column_width = (width - gap * 2.f) / 3.f;
  const int columns = column_width >= font * 3.4f ? 3 : 1;
  const float cell = (width - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
  std::array<float,3> value_sizes=preferred_value_sizes,value_heights{};
  float value_height=0.f;
  for(size_t i=0;i<numbers.size();++i){
    {
      StyleScope preferred;
      preferred.FontSize(value_sizes[i]);
      value_width[i]=measure(numbers[i]).x;
    }
    if(value_width[i]>0.f)value_sizes[i]=(std::min)(value_sizes[i],
        value_sizes[i]*(std::max)(1.f,cell-unit_width[i]-font*.12f)/value_width[i]);
    StyleScope fitted;
    fitted.FontSize(value_sizes[i]);
    value_width[i]=measure(numbers[i]).x;
    value_heights[i]=ImGui::GetTextLineHeight();
    value_height=(std::max)(value_height,value_heights[i]);
  }
  std::array<ImVec2, 3> label_extent{};
  float label_height = 0.f;
  float label_line = 0.f;
  {
    StyleScope label_font;
    label_font.FontSize(label_size);
    label_line = ImGui::GetTextLineHeight();
    for (size_t i = 0; i < label_extent.size(); ++i) {
      label_extent[i] = ImGui::CalcTextSize(labels[i], nullptr, false, cell);
      label_height = (std::max)(label_height, label_extent[i].y);
    }
  }
  const float value_top = label_height + font * .10f;
  const float row_height = value_top + value_height;
  const float row_pitch = row_height + font * .30f;
  const int rows = (3 + columns - 1) / columns;
  if (row_center) {
    // Use the visible preset buttons, not their preceding heading or status.
    const float total_height = row_height + (rows - 1) * row_pitch;
    const float offset = (std::max)(0.f, *row_center - origin.y - total_height * .5f);
    origin.y += offset;
    screen.y += offset;
  }
  const auto& theme = CurrentTheme();
  auto divider = theme.stroke;
  divider.w *= .80f;
  for (int index = 0; index < 3; ++index) {
    const float x = origin.x + (index % columns) * (cell + gap);
    const float y = origin.y + (index / columns) * row_pitch;
    ImGui::SetCursorPos(ImVec2(x, y));
    ImGui::BeginGroup();
    {
      StyleScope label_font;
      label_font.FontSize(label_size).Color(ImGuiCol_Text, theme.text_secondary);
      const float inset = label_extent[index].y <= label_line + 1.f
          ? (std::max)(0.f, (cell - label_extent[index].x) * .5f) : 0.f;
      ImGui::SetCursorPos(ImVec2(x + inset, y));
      ImGui::PushTextWrapPos(x + cell);
      ImGui::TextWrapped("%s", labels[index]);
      ImGui::PopTextWrapPos();
    }
    const float value_x = x + (std::max)(0.f, (cell - value_width[index] - unit_width[index]) * .5f);
    {
      StyleScope number_font;
      number_font.FontSize(value_sizes[index]).Color(ImGuiCol_Text,
          numbers[index] == "—" || (index==1&&!numeric_fg) ? theme.text_secondary : theme.text_primary);
      ImGui::SetCursorPos(ImVec2(value_x,y+value_top+value_height-value_heights[index]));
      ImGui::TextUnformatted(numbers[index].data(), numbers[index].data() + numbers[index].size());
    }
    if (!units[index].empty()) {
      StyleScope unit_font;
      unit_font.FontSize(label_size).Color(ImGuiCol_Text, theme.text_secondary);
      ImGui::SetCursorPos(ImVec2(value_x + value_width[index] + unit_gap,
          y + value_top + (std::max)(0.f, value_height - unit_height - font * .08f)));
      ImGui::TextUnformatted(units[index].data(), units[index].data() + units[index].size());
    }
    ImGui::EndGroup();
    if (index == 0 && ImGui::IsItemHovered()) {
      ItemTooltip("%s", FpsTooltip(fields).c_str());
    }
    if(index==1)ItemTooltip("%s",fields.fg_tip.c_str());
    if (index == 2) {
      ItemTooltip("%s", Tr(kPclReceiptHelp));
    }
    if (index % columns != columns - 1 && index != 2) {
      // A single thin stroke in the shared gutter, aligned to the instrument
      // group instead of three separately boxed controls.
      const float right = screen.x + (index % columns + 1) * (cell + gap) - gap * .5f;
      const float top = screen.y + (index / columns) * row_pitch;
      ImGui::GetWindowDrawList()->AddLine(ImVec2(right, top + font * .12f),
          ImVec2(right, top + row_height - font * .12f), ToU32(divider));
    }
  }
  const float y = origin.y + rows * row_pitch;
  ImGui::SetCursorPos(ImVec2(origin.x, y));
  ImGui::Dummy(ImVec2(width, 0.f));
}

// Only the compact child participates in settings layout. The caller opens
// complete runtime details without expanding the summary's default height.
inline bool DrawStatusSummary(const StatusCard& card, unsigned warning_count, const StatusSummaryFields& fields,
                              const std::string& monitor_hotkey = {}, bool* open_diagnostics = nullptr) {
  StyleScope frame;
  frame.FontSize(BodyFontSize())
      .Color(ImGuiCol_ChildBg, CurrentTheme().bg_card)
      .Var(ImGuiStyleVar_WindowPadding, ImVec2(tokens::kCardPadding + kStripeWidth, tokens::kCardPadding));
  const float font = ImGui::GetFontSize();
  const float available = (std::max)(1.f, ImGui::GetContentRegionAvail().x - ImGui::GetStyle().WindowPadding.x * 2.f);
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const std::string monitor_label = std::string(Tr("Monitor"))
      + (available >= font * 42.f && !monitor_hotkey.empty() ? " · " + monitor_hotkey : "");
  // Classic's compact status card must keep its fixed height as runtime
  // warnings appear and disappear. Give the separate warning action a place
  // in the existing heading row, without turning the monitor into a warning.
  const std::string warning_label=warning_count?"! "+std::to_string(warning_count):"";
  const float warning_width=warning_count?(std::min)(available*.32f,
      ImGui::CalcTextSize(warning_label.c_str()).x+ImGui::GetStyle().FramePadding.x*2.f):0.f;
  const float warning_space=warning_width>0.f?warning_width+gap:0.f;
  const float action_width = (std::min)((std::max)(1.f,available-warning_space), ImGui::CalcTextSize(monitor_label.c_str()).x
      + ImGui::GetStyle().FramePadding.x * 2.f);
  const float title_width = (std::max)(1.f, available - action_width - gap - warning_space);
  const float heading_height = ImGui::GetFrameHeight();
  const float height = ImGui::GetStyle().WindowPadding.y * 2.f + heading_height + ImGui::GetStyle().ItemSpacing.y
      + ImGui::GetTextLineHeightWithSpacing() * PlanSummaryMetrics(available).lines;
  char title[256];
  FormatCardTitle(title, sizeof(title), card);
  const char* short_title = title;
  switch (card.id) {
    case CardId::kOffByUser: short_title = Tr("NR disabled"); break;
    case CardId::kActive: short_title = Tr(card.fg_submitted_frames.has_value() ? "NR submitted before FG" : "NR running normally"); break;
    case CardId::kActiveWithIssues: short_title = Tr("Active with warnings"); break;
    case CardId::kPartlyActive: short_title = Tr("Partly active"); break;
    case CardId::kStarting: short_title = Tr(card.tone == CardTone::kWarn ? "Needs attention" : "Checking NR"); break;
    default: break;
  }
  bool details = false;
  if (ImGui::BeginChild("##nr_status_summary", ImVec2(0.f, height), ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    const ImVec2 origin = ImGui::GetWindowPos();
    ImGui::GetWindowDrawList()->AddRectFilled(origin, ImVec2(origin.x + kStripeWidth, origin.y + ImGui::GetWindowSize().y),
        ToU32(ToneColor(card.tone)), tokens::kRadiusCard, ImDrawFlags_RoundCornersLeft);
    const ImVec2 heading_at = ImGui::GetCursorPos();
    ImGui::AlignTextToFramePadding();
    {
      StyleScope tone;
      tone.Color(ImGuiCol_Text, ToneColor(card.tone));
      const std::string heading = std::string(GlyphIcon(card.glyph)) + " " + short_title;
      ImGui::TextUnformatted(Ellipsize(heading.c_str(), title_width).c_str());
      ItemTooltip("%s\n%s", title, card.body != nullptr ? Tr(card.body) : "");
    }
    ImGui::SetCursorPos(ImVec2(heading_at.x + available - action_width, heading_at.y));
    details = ImGui::Button((monitor_label + "###status_details").c_str(), ImVec2(action_width, 0.f));
    controller::Track("status_details");
    MonitorActionTooltip(fields,monitor_hotkey);
    if(warning_width>0.f){
      ImGui::SetCursorPos(ImVec2(heading_at.x+available-action_width-warning_space,heading_at.y));
      {
        StyleScope tone;
        tone.Color(ImGuiCol_Text,CurrentTheme().warn);
        const bool clicked=ImGui::Button((warning_label+"###status_warnings").c_str(),ImVec2(warning_width,0.f));
        controller::Track("status_warnings");
        if(open_diagnostics)*open_diagnostics=clicked;
      }
      ItemTooltip("%s",SummaryWarningsLabel(warning_count).c_str());
    }
    ImGui::SetCursorPos(ImVec2(heading_at.x, heading_at.y + heading_height + ImGui::GetStyle().ItemSpacing.y));
    DrawStatusMetrics(fields, ImGui::GetContentRegionAvail().x);
  }
  ImGui::EndChild();
  return details;
}

inline bool DrawStatusSummary(const StatusCard& card, unsigned warning_count, const char* execution = nullptr) {
  StatusSummaryFields fields;
  const bool off = card.id == CardId::kOffByUser;
  if (!off && card.input_width != 0 && card.input_height != 0 && card.output_width != 0 && card.output_height != 0) {
    char sizes[96];
    std::snprintf(sizes, sizeof(sizes), "%ux%u -> %ux%u", card.input_width, card.input_height,
                  card.output_width, card.output_height);
    fields.resolution = sizes;
  }
  if (!off && execution != nullptr) fields.stage = execution;
  if (!off && card.nr_gpu_ms > 0.f) {
    char gpu[96];
    std::snprintf(gpu, sizeof(gpu), "%.1fms", card.nr_gpu_ms);
    fields.gpu = gpu;
  }
  if (card.frame_gen_multiplier > 1) {
    fields.fg = std::to_string(card.frame_gen_multiplier) + "x";
  }
  return DrawStatusSummary(card, warning_count, fields);
}

// The glyph in the card's tone and the title, at the title size: the card's
// first line, and all of the HUD pill but its hint.
inline void CardHeading(const StatusCard& card) {
  {
    StyleScope title;
    title.FontSize(TitleFontSize()).Color(ImGuiCol_Text, ToneColor(card.tone));
    ImGui::TextUnformatted(GlyphIcon(card.glyph));
  }
  ImGui::SameLine();
  StyleScope title;
  title.FontSize(TitleFontSize());
  char text[256];
  FormatCardTitle(text, sizeof(text), card);
  ImGui::TextUnformatted(text);
}

// Draws the card; returns true on the frame its button was pressed.
inline bool DrawStatusCard(const StatusCard& card, bool show_metrics = true) {
  using namespace tokens;
  bool pressed = false;

  StyleScope frame;
  frame.Color(ImGuiCol_ChildBg, CurrentTheme().bg_card)
      .Var(ImGuiStyleVar_WindowPadding,
           ImVec2(kCardPadding + kStripeWidth, kCardPadding));
  const bool visible = ImGui::BeginChild(
      "##nr_status_card", ImVec2(0.f, 0.f),
      ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
  if (visible) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    draw->AddRectFilled(origin,
                        ImVec2(origin.x + kStripeWidth, origin.y + size.y),
                        ToU32(ToneColor(card.tone)), kRadiusCard,
                        ImDrawFlags_RoundCornersLeft);

    // Before the title: a long title in a narrow docked panel wraps inside
    // the card instead of running past its edge.
    ImGui::PushTextWrapPos(0.f);
    CardHeading(card);
    ImGui::TextUnformatted(Tr(card.body));
    char detail[160];
    const bool has_detail = show_metrics && FormatCardDetail(detail, sizeof(detail), card) > 0;
    char cost[256];
    const bool has_cost =
        show_metrics && FormatNrCost(cost, sizeof(cost), card.nr_gpu_ms, card.nr_present_ms, card.frame_ms, true) > 0;
    const bool frame_gen = show_metrics && (card.frame_gen_multiplier > 1 || card.fg_declared || card.observed_fg_route != FgRoute::kUnknown);
    if (has_detail || (show_metrics && card.path_note != nullptr) || has_cost || frame_gen) {
      StyleScope secondary;
      secondary.FontSize(SmallFontSize()).Color(ImGuiCol_Text, CurrentTheme().text_secondary);
      if (has_detail) ImGui::TextUnformatted(detail);
      if (show_metrics && card.path_note != nullptr) ImGui::TextUnformatted(Tr(card.path_note));
      // The Present hook point with frame generation: its multiplier, and
      // whether the generated frames get NR too.
      if (frame_gen) {
        ImGui::Text(Tr(FrameGenText(card)),
                    card.frame_gen_multiplier);
      }
      if (has_cost) {
        ImGui::TextUnformatted(cost);
        ItemTooltip("%s", Tr(text::kNrCostTip));
      }
    }
    // The flicker at Present, in the warning colour with its most frequent
    // reason: the one Present counter a player has to see.
    if (card.present_gaps != 0) {
      StyleScope warn;
      warn.Color(ImGuiCol_Text, CurrentTheme().warn);
      ImGui::Text(Tr(text::kPresentGapsCard),
                  static_cast<unsigned long long>(card.present_gaps),
                  card.gap_reason != nullptr ? Tr(card.gap_reason) : Tr(text::kNoneYet));
    }
    for (std::size_t step = 0; step < card.fix_count; ++step) {
      if (card.fix[step] == nullptr) continue;
      ImGui::Text("%u. %s", static_cast<unsigned>(step + 1), Tr(card.fix[step]));
    }
    ImGui::PopTextWrapPos();

    if (const char* label = ActionLabel(card.action); label != nullptr) {
      StyleScope button;
      button.Color(ImGuiCol_Button, CurrentTheme().accent)
          .Color(ImGuiCol_ButtonHovered, CurrentTheme().accent_hover)
          .Color(ImGuiCol_ButtonActive, CurrentTheme().accent_active)
          .Color(ImGuiCol_Text, CurrentTheme().on_accent);
      pressed = ImGui::Button(label);
      controller::Track(label);
    }
  }
  ImGui::EndChild();
  return pressed;
}

// ---- the modern layout's controls (U2; rows reworked in alpha46) -----------
//
// Positions here are screen positions: the panel is a one-column table (the
// width cap), and SameLine's window-relative offsets are shifted by a table
// cell's own offset.

// The reset slot of the row RowLabel started, as a screen x.
inline float row_slot_x = 0.f;

// Test-only (RENODX_NR_TEST_UI_EXPAND): every section header opens, so a
// capture lane draws the collapsed sections' controls too.
inline bool expand_all_sections = false;

// This frame's count of drawn reset buttons: the capture line states it
// (resets=), so a lane can tell a changed setting's row from a stock one.
inline int reset_buttons_drawn = 0;

// A settings row: the label in the secondary colour in a fixed-width left
// column, then the control, then a reset slot one frame high at the end.
// The slot is reserved whether or not the row shows its reset button, so
// every control on the panel starts and ends at the same x.  A label longer
// than its column ends in "..." and shows in full on hover, and a row's
// `tooltip` shows over its label as well as over its control.  On a panel
// narrower than kStackEm the label takes its own line and the control the
// panel's width under it, a little apart from the row above.  Call right
// before a control whose own label is hidden ("##id"); the next item's width
// is the control column.  Both texts are English; the row draws them in the
// panel's language. Labels that opt into wrapping also stack if they exceed
// the label column.
inline void RowLabel(const char* label, const char* tooltip = nullptr, bool wrap_label = false) {
  label = Tr(label);
  tooltip = Tr(tooltip);
  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail = ImGui::GetContentRegionAvail().x;
  const float font = ImGui::GetFontSize();
  const float label_column = (std::min)(font * tokens::kLabelEm, avail * tokens::kLabelShare);
  const float label_width = ImGui::CalcTextSize(label).x;
  const bool stacked = avail < font * tokens::kStackEm
                       || (wrap_label && label_width > label_column - style.ItemSpacing.x);
  const float column = (stacked ? 0.f : label_column);
  if (stacked) ImGui::Dummy(ImVec2(0.f, 0.f));
  const ImVec2 at = ImGui::GetCursorScreenPos();
  row_slot_x = at.x + avail - ImGui::GetFrameHeight();
  const float fit = stacked ? avail : column - style.ItemSpacing.x;
  const bool clipped = !wrap_label && label_width > fit;
  if (!stacked) ImGui::AlignTextToFramePadding();
  // A stacked row without a label ("Custom" under Resolution) draws no
  // empty line; a side-by-side one keeps its label cell for SameLine.
  if (!stacked || *label != '\0') {
    {
      StyleScope secondary;
      secondary.Color(ImGuiCol_Text, CurrentTheme().text_secondary);
      if (wrap_label) {
        ImGui::TextWrapped("%s", label);
      } else {
        ImGui::TextUnformatted(Ellipsize(label, fit).c_str());
      }
    }
    if (clipped && tooltip != nullptr) {
      ItemTooltip("%s\n%s", label, tooltip);
    } else if (clipped || tooltip != nullptr) {
      ItemTooltip("%s", clipped ? label : tooltip);
    }
  }
  if (!stacked) {
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(at.x + column, ImGui::GetCursorScreenPos().y));
  }
  ImGui::SetNextItemWidth(row_slot_x - style.ItemSpacing.x - (at.x + column));
}

// SameLine when an item `width` wide still fits after the last one, so a
// pair of buttons wraps onto two lines on a narrow panel instead of running
// off its edge.
inline void SameLineIfFits(float width) {
  const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
    ImGui::SameLine();
  }
}

// One plain text link alongside the opening instructions. Native focus and
// activation remain on the link; controller glyphs are only its legend.
// ImGui rounds CalcTextSize of a single space up to a whole pixel. Reserving
// a run from that rounded advance can leave a glyph wider than the TextLink.
inline float ReserveMonitorChordLegend(std::string& caption, float icon_width) {
  const float icon_offset=ImGui::CalcTextSize(caption.c_str()).x;
  const float space_advance=(std::max)(.125f,ImGui::CalcTextSize("        ").x/8.f);
  caption.append(static_cast<size_t>(std::ceil(icon_width/space_advance)),' ');
  const float shortfall=icon_offset+icon_width-ImGui::CalcTextSize(caption.c_str()).x;
  if(shortfall>0.f)
    caption.append(static_cast<size_t>(std::ceil(shortfall/space_advance))+1,' ');
  return icon_offset;
}
// Measure the same plain link and optional controller glyph legend at their
// real drawing font, so a wide Overview may align both shortcuts to its title.
inline float OverviewMonitorLinkWidth(const std::string& key, controller::ChordGlyph glyph) {
  StyleScope hint;
  hint.FontSize(SmallFontSize());
  std::string caption=std::string(Tr("Monitor"))+(key.empty()?"":" · "+key);
  if(!glyph)return ImGui::CalcTextSize(caption.c_str()).x;
  caption+=(key.empty()?" · ":" / ");
  const auto icon=controller::ChordGlyphWidth(glyph.buttons,ImGui::GetFontSize()*.96f);
  ReserveMonitorChordLegend(caption,icon);
  return ImGui::CalcTextSize(caption.c_str()).x;
}

inline bool DrawOverviewMonitorLink(const StatusSummaryFields& fields, const std::string& key,
                                    controller::ChordGlyph glyph, bool follows_window_hint) {
  StyleScope hint;
  hint.FontSize(SmallFontSize()).Color(ImGuiCol_Text, CurrentTheme().text_secondary)
      .Color(ImGuiCol_TextLink, CurrentTheme().text_secondary);
  const float font = ImGui::GetFontSize();
  const float available = ImGui::GetContentRegionAvail().x;
  const float icon_height = font * .96f;
  const float icon_width = controller::ChordGlyphWidth(glyph.buttons, icon_height);
  const std::string name = Tr("Monitor");
  std::string caption = name + (key.empty() ? "" : " · " + key);
  const bool wrap_key = ImGui::CalcTextSize(caption.c_str()).x > available;
  if (wrap_key) caption = FittedLinkCaption(name.c_str());
  std::string rendered = caption;
  float icon_offset = 0.f;
  bool inline_glyph = false;
  if (glyph && !wrap_key) {
    std::string with_glyph = caption + (key.empty() ? " · " : " / ");
    icon_offset = ReserveMonitorChordLegend(with_glyph,icon_width);
    if (ImGui::CalcTextSize(with_glyph.c_str()).x <= available) {
      inline_glyph = true;
      rendered = std::move(with_glyph);
    }
  }
  if (follows_window_hint && !wrap_key && (!glyph || inline_glyph)) {
    const auto previous_lo = ImGui::GetItemRectMin();
    const auto previous_hi = ImGui::GetItemRectMax();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float right = ImGui::GetCursorScreenPos().x + available;
    const float needed = ImGui::CalcTextSize("·").x + spacing * 2.f
        + ImGui::CalcTextSize(rendered.c_str()).x;
    if (previous_hi.y - previous_lo.y <= font * 1.25f && previous_hi.x + needed <= right) {
      ImGui::SameLine();
      ImGui::TextUnformatted("·");
      ImGui::SameLine();
    }
  }
  const bool open = ImGui::TextLink((rendered + "###status_details").c_str());
  controller::Track("status_details");
  if (inline_glyph && ImGui::IsItemVisible()) {
    const auto lo = ImGui::GetItemRectMin();
    const auto hi = ImGui::GetItemRectMax();
    controller::DrawChordGlyphs(ImGui::GetWindowDrawList(),
        ImVec2(lo.x + icon_offset, (lo.y + hi.y - icon_height) * .5f),
        glyph.buttons, glyph.style, icon_height, ShortcutGlyphColors());
  }
  std::string binding_name = key;
  if (glyph) {
    if (!binding_name.empty()) binding_name += " / ";
    binding_name += controller::ChordName(glyph.buttons, glyph.style);
  }
  MonitorActionTooltip(fields, binding_name.empty() ? Tr("Unbound") : binding_name);
  if (wrap_key) ImGui::TextWrapped("%s", key.c_str());
  if (glyph && !inline_glyph) {
    if (wrap_key) SameLineIfFits(icon_width);
    DrawShortcutGlyph(glyph);
  }
  return open;
}

// Native controls keep their values and keyboard interaction; placing long
// labels above them lets the flat Developer view fit a narrow ReShade dock.
inline std::string ControlLabel(const char* label) {
  ImGui::TextWrapped("%s", label);
  ImGui::SetNextItemWidth(-1.f);
  return std::string("##") + label;
}

inline bool Checkbox(const char* label, bool* value) {
  if (ImGui::CalcTextSize(label).x + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x
      <= ImGui::GetContentRegionAvail().x) {
    const bool changed = ImGui::Checkbox(label, value);
    controller::Track(label);
    return changed;
  }
  ImGui::BeginGroup();
  bool changed = ImGui::Checkbox((std::string("##") + label).c_str(), value);
  controller::Track(label);
  ImGui::SameLine();
  ImGui::TextWrapped("%s", label);
  if (ImGui::IsItemClicked()) {
    *value = !*value;
    changed = true;
  }
  ImGui::EndGroup();
  return changed;
}

// Native button interaction with a fully wrapped action label. Long repair
// actions must remain readable at large font sizes in a narrow dock.
inline bool ActionButton(const char* label, const char* id = nullptr) {
  const ImVec2 padding = ImGui::GetStyle().FramePadding;
  const float width = (std::min)(ImGui::GetContentRegionAvail().x,
                                 ImGui::CalcTextSize(label).x + padding.x * 2.f);
  const float wrap_width = (std::max)(1.f, width - padding.x * 2.f);
  const ImVec2 text_size = ImGui::CalcTextSize(label, nullptr, false, wrap_width);
  const bool clicked = ImGui::Button((std::string("###") + (id != nullptr ? id : label)).c_str(),
                                     ImVec2(width, text_size.y + padding.y * 2.f));
  controller::Track(id != nullptr ? id : label);
  const ImVec2 origin = ImGui::GetItemRectMin();
  ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                                      ImVec2(origin.x + (width - text_size.x) * 0.5f, origin.y + padding.y),
                                      ImGui::GetColorU32(ImGuiCol_Text), label, nullptr, wrap_width);
  return clicked;
}

// Player commands are one-shot epochs, separate from capture-only forcing.
// Scopes separate pages and their mode-specific controls. Hidden descendants
// receive a pending command when reached; later individual toggles remain free.
struct FoldState {
  unsigned epoch = 0;
  bool seen = false;
};
struct SharedFold {
  ImGuiID widget = 0;
  unsigned epoch = 0;
  bool open = false;
};
struct FoldScope {
  unsigned epoch = 0;
  bool target = false;
  std::unordered_map<ImGuiID, FoldState> nodes;
  // Stable English keys in one page/pass. ImGui's own widget ID includes
  // the host window, so it cannot carry a disclosure across host transfer.
  std::map<std::string, SharedFold, std::less<>> shared;
};
inline std::array<FoldScope, menu_navigation::kPageOrder.size() * 8> fold_scopes;
inline int fold_scope = -1;
inline SharedFold* PrepareFold(const char* id, bool changed = false) {
  if (expand_all_sections) {
    ImGui::SetNextItemOpen(true);
    return nullptr;
  }
  if (fold_scope < 0) return nullptr;
  FoldScope& scope = fold_scopes[fold_scope];
  const auto widget = ImGui::GetID(id);
  FoldState& state = scope.nodes[widget];
  auto found = scope.shared.find(id);
  if (found == scope.shared.end()) found = scope.shared.try_emplace(id).first;
  auto& shared = found->second;
  if (shared.widget && shared.widget != widget && shared.epoch == scope.epoch) {
    ImGui::SetNextItemOpen(shared.open);
    state.epoch = scope.epoch;
  } else if (state.epoch != scope.epoch) {
    ImGui::SetNextItemOpen(scope.target);
    state.epoch = scope.epoch;
  } else if (!state.seen && changed && scope.epoch == 0) {
    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
  }
  state.seen = true;
  shared.widget = widget;
  shared.epoch = scope.epoch;
  return &shared;
}
inline bool TreeNode(const char* id, const char* title, ImGuiTreeNodeFlags flags = 0, bool changed = false) {
  auto* shared = PrepareFold(id, changed);
  const float width = (std::max)(0.f, ImGui::GetContentRegionAvail().x
                                          - ImGui::GetFontSize() - ImGui::GetStyle().FramePadding.x * 3.f);
  const std::string caption = std::string(title) + (changed ? std::string(" (") + Tr(text::kChanged) + ")" : "");
  const std::string shown = Ellipsize(caption.c_str(), width);
  const bool open = ImGui::TreeNodeEx(id, flags | ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_SpanAvailWidth,
                                      "%s", shown.c_str());
  controller::Track(id);
  if (shared) shared->open = open;
  if (open) {
    const ImVec2 begin = ImGui::GetItemRectMin();
    const ImVec2 end = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRectFilled(begin, ImVec2(begin.x + 2.f, end.y), ToU32(CurrentTheme().accent));
  }
  if (shown != caption) {
    ItemTooltip("%s", caption.c_str());
  }
  return open;
}

// The reset button in the row's slot: an undo arrow, drawn only for a
// setting that differs from its default (the caller decides).  `id` keeps
// the buttons apart; `default_text` names what a click restores.  Returns
// true when clicked.
inline bool ResetButton(const char* id, const char* default_text) {
  ++reset_buttons_drawn;
  ImGui::SameLine();
  ImGui::SetCursorScreenPos(ImVec2(row_slot_x, ImGui::GetCursorScreenPos().y));
  bool clicked = false;
  {
    StyleScope flat;
    flat.Color(ImGuiCol_Button, CurrentTheme().bg_control)
        .Color(ImGuiCol_Text, CurrentTheme().accent)
        .Var(ImGuiStyleVar_FramePadding, ImVec2(0.f, ImGui::GetStyle().FramePadding.y));
    ImGui::PushID(id);
    clicked = ImGui::Button(icons::kUndo, ImVec2(ImGui::GetFrameHeight(), 0.f));
    controller::Track(id, 1);
    ImGui::PopID();
  }
  ItemTooltip(Tr("Reset to default (%s)"), Tr(default_text));
  return clicked;
}

// The native ImGui slider still owns repeat cadence, minimum precision and
// activation. Grow only the delta it actually accepted on a sustained
// controller direction; a short press and every mouse/keyboard edit are unchanged.
struct SliderHold {
  ImGuiID item=0;
  int direction=0;
  double started=0.;
};
inline thread_local SliderHold slider_hold;
inline constexpr unsigned ControllerHoldGain(double elapsed) {
  return elapsed<.45?1u:elapsed<.9?2u:elapsed<1.4?3u:4u;
}
inline float ControllerHeldValue(float before,float accepted,float minimum,float maximum,double elapsed) {
  return std::clamp(before+(accepted-before)*ControllerHoldGain(elapsed),minimum,maximum);
}
inline bool SliderFloatWithControllerHold(const char* id,float* value,float minimum,float maximum,
    const char* format,ImGuiSliderFlags flags=ImGuiSliderFlags_None) {
  const float before=*value;
  const bool changed=ImGui::SliderFloat(id,value,minimum,maximum,format,flags);
  if(!controller::gamepad_mode){slider_hold={};return changed;}
  const auto item=ImGui::GetItemID();
  if(!ImGui::IsItemActive()){
    if(slider_hold.item==item)slider_hold={};
    return changed;
  }
  const int right=ImGui::IsKeyDown(ImGuiKey_GamepadDpadRight)||ImGui::IsKeyDown(ImGuiKey_GamepadLStickRight);
  const int left=ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft)||ImGui::IsKeyDown(ImGuiKey_GamepadLStickLeft);
  const int direction=right-left;
  if(!direction){slider_hold={};return changed;}
  const auto time=ImGui::GetTime();
  if(slider_hold.item!=item||slider_hold.direction!=direction||time<slider_hold.started)
    slider_hold={item,direction,time};
  if(changed&&(*value-before)*direction>0.f&&ControllerHoldGain(time-slider_hold.started)>1)
    *value=ControllerHeldValue(before,*value,minimum,maximum,time-slider_hold.started);
  return changed;
}

// A slider drawn the modern way: a thin rail filled up to the value, a round
// knob, and the value in its own column on the right, so the number never
// sits under the knob (alpha45 drew Strength's 1.00 under the grab).  ImGui's
// slider still runs underneath, invisible, so dragging, keyboard and gamepad
// steps and Ctrl+click typing behave as before; while it is being typed
// into, it is drawn as ImGui draws it.  Call after RowLabel.  Returns true
// on the frames *value changed.
inline bool Slider(const char* id, float* value, float min, float max,
                   const char* format, const char* tooltip) {
  static ImGuiID typing = 0;
  format = Tr(format);
  tooltip = Tr(tooltip);
  const ImGuiID item = ImGui::GetID(id);
  const bool was_typing = typing == item;
  const float height = ImGui::GetFrameHeight();
  const float knob = height * 0.25f;
  char text[32];
  std::snprintf(text, sizeof(text), format, *value);
  float text_width = ImGui::CalcTextSize(text).x;
  const float value_width = (std::max)(ImGui::GetFontSize() * tokens::kValueEm,
                                        text_width + ImGui::GetStyle().ItemSpacing.x);
  const float width = ImGui::CalcItemWidth();
  bool changed = false;
  {
    StyleScope hidden;
    // ImGui centres a grab of GrabMinSize on the value: the knob's diameter,
    // so the knob drawn below sits where the mouse drags it.
    hidden.Var(ImGuiStyleVar_GrabMinSize, knob * 2.f);
    // Fluent Light and Midnight OLED use a useful border on ordinary controls;
    // the custom rail already supplies the slider's edge, so suppress only the
    // invisible backing frame around this widget.
    hidden.Var(ImGuiStyleVar_FrameBorderSize, 0.f);
    if (!was_typing) {
      const ImVec4 clear(0.f, 0.f, 0.f, 0.f);
      hidden.Color(ImGuiCol_FrameBg, clear)
          .Color(ImGuiCol_FrameBgHovered, clear)
          .Color(ImGuiCol_FrameBgActive, clear)
          .Color(ImGuiCol_SliderGrab, clear)
          .Color(ImGuiCol_SliderGrabActive, clear)
          .Color(ImGuiCol_Text, clear);
    }
    ImGui::SetNextItemWidth(was_typing ? width : (std::max)(width - value_width, height * 2.f));
    changed = SliderFloatWithControllerHold(id, value, min, max, format,
                                 controller::gamepad_mode ? ImGuiSliderFlags_NoInput : ImGuiSliderFlags_None);
  }
  controller::Track(id,0,true,true);
  if (tooltip != nullptr) ItemTooltip("%s", tooltip);
  const bool active = ImGui::IsItemActive();
  // A Ctrl+click turns ImGui's slider into a text field; the text field
  // raises WantTextInput from the next frame on.
  if (active && ImGui::GetIO().WantTextInput) {
    typing = item;
  } else if (was_typing && !active) {
    typing = 0;
  }
  if (was_typing) return changed;

  const ImVec2 lo = ImGui::GetItemRectMin();
  const ImVec2 hi = ImGui::GetItemRectMax();
  // ImGui's own grab geometry: 2 px of padding, then half the grab.
  const float x0 = lo.x + 2.f + knob;
  const float x1 = hi.x - 2.f - knob;
  const float t = max > min ? std::clamp((*value - min) / (max - min), 0.f, 1.f) : 0.f;
  const float x = x0 + t * (x1 - x0);
  const float y = (lo.y + hi.y) * 0.5f;
  const float rail = (std::max)(1.5f, height * 0.10f);
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(ImVec2(x0, y - rail * 0.5f), ImVec2(x1, y + rail * 0.5f),
                      ToU32(CurrentTheme().slider_rail), rail);
  draw->AddRectFilled(ImVec2(x0, y - rail * 0.5f), ImVec2(x, y + rail * 0.5f),
                      ToU32(CurrentTheme().accent), rail);
  if (active || ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
    draw->AddCircleFilled(ImVec2(x, y), knob + 3.f, ToU32(ImVec4(CurrentTheme().accent.x,
                          CurrentTheme().accent.y, CurrentTheme().accent.z, 0.35f)));
  }
  draw->AddCircleFilled(ImVec2(x, y), knob, ToU32(CurrentTheme().slider_knob));

  if (changed) {
    std::snprintf(text, sizeof(text), format, *value);
    text_width = ImGui::CalcTextSize(text).x;
  }
  ImGui::SameLine(0.f, 0.f);
  ImGui::SetCursorScreenPos(
      ImVec2(hi.x + value_width - text_width, ImGui::GetCursorScreenPos().y));
  ImGui::TextUnformatted(text);
  return changed;
}

// Static captions have no disclosure arrow or interactive background.
inline void SubCaption(const char* caption) {
  StyleScope caption_text;
  caption_text.FontSize(SmallFontSize()).Color(ImGuiCol_Text, CurrentTheme().text_primary);
  ImGui::TextUnformatted(Tr(caption));
}

// A link at the right end of the current line (screen x `right`).  Returns
// true when clicked.
inline bool RightLink(const char* label, float right) {
  ImGui::SameLine();
  ImGui::SetCursorScreenPos(
      ImVec2(right - ImGui::CalcTextSize(label).x, ImGui::GetCursorScreenPos().y));
  const bool clicked = ImGui::TextLink(label);
  controller::Track(label);
  return clicked;
}

// An always-open section's caption: small text in the primary colour
// over a hairline, and at the right end a link that resets the section,
// shown while `modified`.  Returns true on the frame the link was clicked.
inline bool SectionCaption(const char* caption, const char* reset_label, bool modified, bool prominent = false) {
  StyleScope caption_font;
  caption_font.FontSize(prominent ? BaseFontSize() * 1.25f : ModuleFontSize());
  const char* title = Tr(caption);
  reset_label = Tr(reset_label);
  ImGui::Dummy(ImVec2(0.f, tokens::kRowGap * 0.5f));
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const float padding = (prominent ? BaseFontSize() * 0.3f : 0.f);
  const float width = ImGui::GetContentRegionAvail().x - padding * 2.f;
  const float right = at.x + width + padding;
  if (prominent) {
    ImGui::SetCursorScreenPos(ImVec2(at.x + padding, at.y + padding));
  }
  const float mark_width = ImGui::GetFontSize() * .75f;
  const bool words = !modified || ImGui::CalcTextSize(title).x + ImGui::CalcTextSize(reset_label).x
      + ImGui::GetFontSize() + mark_width <= width;
  const char* shown_reset = (words ? reset_label : icons::kUndo);
  const float title_width = width - mark_width - (modified ? ImGui::CalcTextSize(shown_reset).x + ImGui::GetFontSize() : 0.f);
  const ImVec2 mark = ImGui::GetCursorScreenPos();
  const float font = ImGui::GetFontSize();
  ImGui::GetWindowDrawList()->AddQuadFilled(
      ImVec2(mark.x + font * .04f, mark.y + font * .87f),
      ImVec2(mark.x + font * .23f, mark.y + font * .87f),
      ImVec2(mark.x + font * .59f, mark.y + font * .13f),
      ImVec2(mark.x + font * .40f, mark.y + font * .13f), ToU32(CurrentTheme().accent));
  ImGui::SetCursorScreenPos(ImVec2(mark.x + mark_width, mark.y));
  bool clicked = false;
  {
    StyleScope caption_text;
    {
      StyleScope secondary;
      secondary.Color(ImGuiCol_Text, CurrentTheme().text_primary);
      ImGui::TextUnformatted(Ellipsize(title, title_width).c_str());
      ItemTooltip("%s", title);
    }
    if (modified) {
      clicked = RightLink(shown_reset, right);
      ItemTooltip("%s", reset_label);
    }
  }
  if (prominent) {
    ImGui::SetCursorScreenPos(ImVec2(at.x,
        at.y + ImGui::GetFontSize() + padding * 2.f + ImGui::GetStyle().ItemSpacing.y));
  } else {
    ImGui::Separator();
  }
  return clicked;
}

// The gap between two sections: kSectionGap in all, counting the item
// spacing ImGui adds before and after the spacer.
inline void SectionGap() {
  ImGui::Dummy(ImVec2(
      0.f, (std::max)(0.f, tokens::kSectionGap - 2.f * ImGui::GetStyle().ItemSpacing.y)));
}

// A collapsible section: ImGui's header row, a little taller, a hint in the
// secondary colour after the title, and the same reset link at the right end
// while the section holds a changed setting.  A header too narrow for the
// link's words after the title shows the undo arrow instead, with the words
// on hover; the hint shows only while enough of it fits to say something.
// Returns whether the section is open; *reset is true on the frame the link
// was clicked.  The header's id is its English title, so a section keeps
// its open state across a language change.
inline bool SectionHeader(const char* english, const char* hint, const char* reset_label,
                          bool modified, bool* reset) {
  const std::string caption = std::string(Tr(english)) + (modified ? std::string(" (") + Tr(text::kChanged) + ")" : "");
  const char* title = caption.c_str();
  hint = Tr(hint);
  reset_label = Tr(reset_label);
  // The header's vertical padding, which is also where the hint's baseline
  // sits: the two must match or the hint drifts off the title line.
  constexpr float kPadY = 7.f;
  const float pad = tokens::kCardPadding * 0.75f;
  const float font = ImGui::GetFontSize();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const float right = at.x + ImGui::GetContentRegionAvail().x - pad;
  // ImGui draws a framed header's title after the arrow: one font size plus
  // three paddings in.
  const float full_title_end = at.x + font + pad * 3.f + ImGui::CalcTextSize(title).x;
  const bool reset_words = reset_label != nullptr
                           && full_title_end + font + ImGui::CalcTextSize(reset_label).x <= right;
  const char* shown_reset = (reset_words ? reset_label : icons::kUndo);
  const float reserved = (modified && reset_label != nullptr ? ImGui::CalcTextSize(shown_reset).x + font : 0.f);
  const std::string shown_title = Ellipsize(title, (std::max)(0.f, right - at.x - font - pad * 3.f - reserved));
  const float title_end = at.x + font + pad * 3.f + ImGui::CalcTextSize(shown_title.c_str()).x;
  bool open = false;
  auto* shared = PrepareFold((std::string("###") + english).c_str(), modified);
  {
    StyleScope tall;
    tall.Var(ImGuiStyleVar_FramePadding, ImVec2(pad, kPadY));
    open = ImGui::CollapsingHeader((shown_title + "###" + english).c_str(),
                                   ImGuiTreeNodeFlags_AllowOverlap);
  }
  controller::Track(english);
  if (shared) shared->open = open;
  if (shown_title != title) {
    ItemTooltip("%s", title);
  }
  // Continue the title's slanted accent in the existing leading padding,
  // leaving the native disclosure arrow, title and focus rectangle intact.
  const ImVec2 lo = ImGui::GetItemRectMin();
  const float mark_width = (std::min)(pad * .72f, font * .5f);
  const float top = lo.y + kPadY + font * .13f;
  const float bottom = lo.y + kPadY + font * .87f;
  const float x = lo.x + (std::max)(1.f, pad * .10f);
  const float stroke = (std::max)(1.f, mark_width * .34f);
  ImGui::GetWindowDrawList()->AddQuadFilled(
      ImVec2(x, bottom), ImVec2(x + stroke, bottom),
      ImVec2(x + mark_width, top), ImVec2(x + mark_width - stroke, top),
      ToU32(CurrentTheme().accent));
  float hint_end = right;
  *reset = false;
  if (modified && reset_label != nullptr) {
    const char* shown = shown_reset;
    hint_end -= ImGui::CalcTextSize(shown).x;
    ImGui::PushID(reset_label);
    *reset = RightLink(shown, right);
    ImGui::PopID();
    if (!reset_words) ItemTooltip("%s", reset_label);
  }
  if (hint != nullptr) {
    const ImVec2 hint_at(title_end + font, lo.y + kPadY);
    const float room = hint_end - font - hint_at.x;
    if (room >= (std::min)(ImGui::CalcTextSize(hint).x, font * 6.f)) {
      ImGui::GetWindowDrawList()->AddText(hint_at, ToU32(CurrentTheme().text_secondary),
                                          Ellipsize(hint, room).c_str());
    }
  }
  return open;
}

enum class MenuGlyph { OVERVIEW, NEURAL_RENDERING, UPSCALING, FRAME_GENERATION, GENERAL, DIAGNOSTICS, HDR, SCENE };

inline void DrawMenuGlyph(MenuGlyph glyph, ImVec2 origin, float icon_size, ImU32 ink) {
  auto* draw = ImGui::GetWindowDrawList();
  const auto point = [&](float px, float py) {
    return ImVec2(origin.x + px * icon_size, origin.y + py * icon_size);
  };
  const float stroke = (std::max)(1.f, icon_size * .085f);
  const auto line = [&](float ax, float ay, float bx, float by) {
    draw->AddLine(point(ax, ay), point(bx, by), ink, stroke);
  };
  // Draw the compact outline symbols with primitives already exported by
  // official ReShade; the host's font and locale need no new glyph atlas.
  switch (glyph) {
    case MenuGlyph::OVERVIEW:
      line(.07f, .47f, .5f, .08f); line(.5f, .08f, .93f, .47f);
      line(.19f, .38f, .19f, .9f); line(.81f, .38f, .81f, .9f);
      line(.19f, .9f, .42f, .9f); line(.59f, .9f, .81f, .9f);
      line(.42f, .9f, .42f, .59f); line(.42f, .59f, .59f, .59f); line(.59f, .59f, .59f, .9f);
      break;
    case MenuGlyph::NEURAL_RENDERING: {
      const ImVec2 top[]{point(.5f,.1f), point(.94f,.34f), point(.5f,.58f), point(.06f,.34f)};
      draw->AddPolyline(top, 4, ink, ImDrawFlags_Closed, stroke);
      const ImVec2 bottom[]{point(.06f,.57f), point(.5f,.82f), point(.94f,.57f)};
      draw->AddPolyline(bottom, 3, ink, ImDrawFlags_None, stroke);
      break;
    }
    case MenuGlyph::UPSCALING:
      line(.85f, .54f, .85f, .88f); line(.85f, .88f, .11f, .88f);
      line(.11f, .88f, .11f, .14f); line(.11f, .14f, .45f, .14f);
      line(.39f, .61f, .89f, .11f); line(.55f, .11f, .89f, .11f); line(.89f, .11f, .89f, .45f);
      break;
    case MenuGlyph::FRAME_GENERATION: {
      const ImVec2 first[]{point(.08f,.14f), point(.47f,.5f), point(.08f,.86f)};
      const ImVec2 second[]{point(.52f,.14f), point(.91f,.5f), point(.52f,.86f)};
      draw->AddPolyline(first, 3, ink, ImDrawFlags_Closed, stroke);
      draw->AddPolyline(second, 3, ink, ImDrawFlags_Closed, stroke);
      break;
    }
    case MenuGlyph::GENERAL: {
      draw->AddCircle(point(.5f,.5f), icon_size * .33f, ink, 16, stroke);
      draw->AddCircle(point(.5f,.5f), icon_size * .12f, ink, 12, stroke);
      for (int tooth = 0; tooth < 8; ++tooth) {
        const float angle = static_cast<float>(tooth) * 0.78539816f;
        const float dx = std::cos(angle), dy = std::sin(angle);
        line(.5f+dx*.32f, .5f+dy*.32f, .5f+dx*.46f, .5f+dy*.46f);
      }
      break;
    }
    case MenuGlyph::DIAGNOSTICS: {
      const ImVec2 pulse[]{point(.03f,.53f), point(.23f,.53f), point(.36f,.1f),
                          point(.56f,.9f), point(.69f,.53f), point(.97f,.53f)};
      draw->AddPolyline(pulse, 6, ink, ImDrawFlags_None, stroke);
      break;
    }
    case MenuGlyph::HDR:
      draw->AddRect(point(.08f,.16f), point(.92f,.75f), ink, icon_size*.07f, 0, stroke);
      line(.38f,.9f,.62f,.9f); line(.5f,.75f,.5f,.90f);
      line(.5f,.26f,.5f,.64f); line(.31f,.45f,.69f,.45f);
      break;
    case MenuGlyph::SCENE:
      draw->AddRect(point(.07f,.19f), point(.65f,.80f), ink, icon_size*.06f, 0, stroke);
      line(.65f,.40f,.93f,.23f); line(.93f,.23f,.93f,.76f); line(.93f,.76f,.65f,.59f);
      line(.22f,.36f,.45f,.5f); line(.45f,.5f,.22f,.64f);
      break;
  }
}

// A compact feature row holds the one owner action and a separate observation.
struct OverviewFeature {
  MenuGlyph icon;
  std::string detail;
  CardTone tone = CardTone::kIdle;
  bool single_line = false;
  std::string detail_tooltip;
};

struct OverviewRowEnd {
  ImVec2 origin;
  float bottom;
};

inline float SwitchWidth() { return ImGui::GetFrameHeight() * 1.9f; }

inline OverviewRowEnd BeginOverviewRow(const OverviewFeature& feature, const char* label,
                                       const std::string& shortcut, const std::string& requested,
                                       const char* tooltip, float action_width, controller::ChordGlyph glyph = {}) {
  const auto origin = ImGui::GetCursorPos();
  const auto screen = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x;
  const float font = ImGui::GetFontSize();
  const float gap = (std::max)(ImGui::GetStyle().ItemSpacing.x, font * .42f);
  const float pad = font * .50f;
  const float row_pad = font * .42f;
  const float icon = font * .9f;
  const float text_x = origin.x + pad + icon + gap;
  const float right = origin.x + width - pad;
  action_width = (std::min)(action_width, (std::max)(1.f, width - pad * 2.f));
  const float text_width = (std::max)(1.f, right - action_width - text_x - gap);
  const bool stack_action = text_width < font * 4.5f;
  const float available_text = (stack_action ? (std::max)(1.f, right - text_x) : text_width);
  const std::string primary = std::string(Tr(label)) + (shortcut.empty() ? "" : " · " + shortcut);
  // The switch already presents the requested setting; only observed state belongs in the row.
  const auto& detail = feature.detail;
  // Use the same value column across the five features. Narrow windows use
  // a second readable line instead of shrinking or clipping translations.
  const bool columns = !detail.empty() && available_text >= font * 18.f;
  const float label_width = columns ? (std::min)(font * 19.f, available_text * .46f) - gap : available_text;
  const float detail_x = columns ? text_x + label_width + gap * 2.f : text_x;
  const float detail_width = (std::max)(1.f, text_x + available_text - detail_x);
  const float label_text_height = ImGui::CalcTextSize(primary.c_str(), nullptr, false, label_width).y;
  const float glyph_h = glyph ? FitChordHeight(glyph,font*1.05f,label_width) : 0.f;
  const float label_height = label_text_height + (glyph ? gap*.25f+glyph_h : 0.f);
  const float detail_height = detail.empty() ? 0.f : feature.single_line ? ImGui::GetTextLineHeight()
      : ImGui::CalcTextSize(detail.c_str(), nullptr, false, detail_width).y;
  const float content = columns ? (std::max)(label_height, detail_height)
      : label_height + (detail.empty() ? 0.f : gap * .30f + detail_height);
  const float frame = ImGui::GetFrameHeight();
  const float row_height = row_pad * 2.f + (stack_action ? content + gap + frame : (std::max)(frame, content));
  const float text_y = origin.y + row_pad + (stack_action ? 0.f : ((std::max)(frame, content) - content) * .5f);
  const float label_y = columns ? text_y + (content - label_height) * .5f : text_y;
  auto* draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(screen, ImVec2(screen.x + width, screen.y + row_height),
                     ToU32(CurrentTheme().PanelCard()), CurrentTheme().control_rounding);
  // A quiet divider keeps the rows part of one feature group. The accent
  // belongs to the switch, status and actual navigation focus, not five boxes.
  auto hairline = CurrentTheme().stroke;
  hairline.w *= .55f;
  draw->AddLine(ImVec2(screen.x + pad, screen.y + row_height - .5f),
                ImVec2(screen.x + width - pad, screen.y + row_height - .5f), ToU32(hairline));
  DrawMenuGlyph(feature.icon,
      ImVec2(screen.x + pad, screen.y + label_y - origin.y + (label_text_height - icon) * .5f),
      icon, ToU32(CurrentTheme().text_primary));

  ImGui::SetCursorPos(ImVec2(text_x, label_y));
  ImGui::PushTextWrapPos(text_x + label_width);
  ImGui::TextWrapped("%s", primary.c_str());
  ImGui::PopTextWrapPos();
  ItemTooltip("%s", tooltip ? Tr(tooltip) : Tr(label));
  if(glyph) {
    ImGui::SetCursorPos(ImVec2(text_x,label_y+label_text_height+gap*.25f));
    DrawShortcutGlyph(glyph,label_width);
  }
  if (!detail.empty()) {
    StyleScope color;
    color.Color(ImGuiCol_Text, feature.tone == CardTone::kIdle ? CurrentTheme().MetricValueColor() : ToneColor(feature.tone));
    if (columns) {
      const float divider = screen.x + detail_x - origin.x - gap;
      draw->AddLine(ImVec2(divider, screen.y + row_pad), ImVec2(divider, screen.y + row_height - row_pad),
                    ToU32(CurrentTheme().stroke));
    }
    ImGui::SetCursorPos(ImVec2(detail_x, columns ? text_y + (content - detail_height) * .5f
                                                : text_y + label_height + gap * .30f));
    if (feature.single_line) {
      ImGui::TextUnformatted(Ellipsize(detail.c_str(), detail_width).c_str());
      const auto& full = feature.detail_tooltip.empty() ? detail : feature.detail_tooltip;
      ItemTooltip("%s%s%s", requested.c_str(), requested.empty() ? "" : "\n", full.c_str());
    } else {
      ImGui::PushTextWrapPos(detail_x + detail_width);
      ImGui::TextWrapped("%s", detail.c_str());
      ImGui::PopTextWrapPos();
    }
  }
  ImGui::SetCursorPos(ImVec2(right - action_width,
      origin.y + row_pad + (stack_action ? content + gap : ((std::max)(frame, content) - frame) * .5f)));
  ImGui::SetNextItemWidth(action_width);
  return {.origin = origin, .bottom = origin.y + row_height};
}

inline void EndOverviewRow(const OverviewRowEnd& row) {
  // The native control has consumed its own stable item identity and input.
  ImGui::SetCursorPos(ImVec2(row.origin.x, (std::max)(row.bottom, ImGui::GetCursorPosY())));
  ImGui::Dummy(ImVec2(0.f, 0.f));
}

// Only controls currently transitioning have state. A hidden menu needs no
// animation work; its close callback drops every in-flight transition.
inline constexpr double kSwitchMotionSeconds = controller::kInteractionMotionSeconds;
struct SwitchMotion {
  float from;
  bool target;
  double started;
  int last_frame;
};

static thread_local bool interaction_motion_allowed = true;
static thread_local std::unordered_map<ImGuiID, SwitchMotion> switch_motion;
struct TabVisual {
  float x = 0.f, y = 0.f, width = 0.f, alpha = 1.f;
};
struct TabMotion {
  ImGuiID owner = 0;
  int columns = 0, selection = -1, frame = -1;
  float layout_width = 0.f, row_height = 0.f;
  TabVisual from, target;
  double started = 0.;
  bool animating = false;
};
static thread_local TabMotion tab_motion;

inline void ResetInteractionMotion() {
  switch_motion.clear();
  tab_motion = {};
  controller::ResetFocusFeedback();
}
inline void SetInteractionMotionAllowed(bool allowed) {
  if (interaction_motion_allowed == allowed) return;
  interaction_motion_allowed = allowed;
  controller::SetFocusMotionAllowed(allowed);
  if (!allowed) ResetInteractionMotion();
}

inline void PruneInteractionMotion(int frame) {
  if (tab_motion.owner && (frame < tab_motion.frame || frame > tab_motion.frame + 1)) tab_motion = {};
  if (!switch_motion.empty()) {
    std::erase_if(switch_motion, [frame](const auto& entry) {
      return frame < entry.second.last_frame || frame > entry.second.last_frame + 1;
    });
  }
}

inline float SwitchVisualPosition(ImGuiID id, bool before, bool target, bool pressed, int frame, double time) {
  const float final = target ? 1.f : 0.f;
  if (!interaction_motion_allowed || (!pressed && switch_motion.empty())) return final;
  auto found = switch_motion.find(id);
  if (found != switch_motion.end() && (frame < found->second.last_frame || frame > found->second.last_frame + 1)) {
    switch_motion.erase(found);
    found = switch_motion.end();
  }
  if (found == switch_motion.end()) {
    if (!pressed) return final;
    found = switch_motion.emplace(id, SwitchMotion{.from = before ? 1.f : 0.f,
        .target = target, .started = time, .last_frame = frame}).first;
  }
  auto& motion = found->second;
  const float elapsed = static_cast<float>(std::clamp((time - motion.started) / kSwitchMotionSeconds, 0., 1.));
  const float easing = controller::InteractionProgress(time - motion.started);
  const float position = std::lerp(motion.from, motion.target ? 1.f : 0.f, easing);
  if (motion.target != target) {
    // A reversed click or rejected request starts from the current displayed
    // position, while the real configuration request changes immediately.
    motion = {.from = position, .target = target, .started = time, .last_frame = frame};
  } else if (elapsed >= 1.f) {
    switch_motion.erase(found);
    return final;
  } else {
    motion.last_frame = frame;
  }
  return position;
}

// The native control changes the requested value immediately. Only its
// track and thumb use a short, time-based transition.
inline bool Switch(const char* id, bool* value) {
  const float height = ImGui::GetFrameHeight();
  const float width = SwitchWidth();
  const float radius = height * 0.5f;
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const bool before = *value;
  const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height), ImGuiButtonFlags_EnableNav);
  controller::Track(id);
  if (pressed) *value = !*value;
  if (!ImGui::IsItemVisible()) return pressed;
  const bool hovered = ImGui::IsItemHovered();
  const float position = SwitchVisualPosition(ImGui::GetItemID(), before, *value, pressed,
                                              ImGui::GetFrameCount(), ImGui::GetTime());
  const auto mix = [position](const ImVec4& off, const ImVec4& on) {
    return ImVec4(std::lerp(off.x, on.x, position), std::lerp(off.y, on.y, position),
                  std::lerp(off.z, on.z, position), std::lerp(off.w, on.w, position));
  };
  const auto& theme = CurrentTheme();
  const ImVec4 track = mix(hovered ? theme.bg_control_hover : theme.bg_control,
                           hovered ? theme.accent_hover : theme.accent);
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ToU32(track), radius);
  draw->AddRect(at, ImVec2(at.x + width, at.y + height), ToU32(theme.node_border), radius);
  draw->AddCircleFilled(ImVec2(at.x + radius + position * (width - height), at.y + radius),
      (std::max)(1.f, radius - height * .13f), ToU32(mix(theme.slider_knob, theme.switch_knob)));
  return pressed;
}

// Equal-width buttons in one row, the selected one in the accent colour.
// `current` is -1 when no segment matches the setting; `tooltip`, when not
// null, shows over every segment.  The row is the next item's width, which
// RowLabel sets.  Returns the index clicked this frame, or -1.  A row too
// narrow for its longest label (ReShade docks the panel at ~450 px) draws a
// dropdown of the same choices instead of clipped words.
inline int Segmented(const char* id, const char* const* english, int count,
                     int current, const char* tooltip, const char* const* option_tips = nullptr, const bool* disabled = nullptr, bool compact_combo = false) {
  constexpr float kGap = 2.f;
  constexpr int kMaxSegments = 8;
  const char* labels[kMaxSegments] = {};
  count = (std::min)(count, kMaxSegments);
  for (int i = 0; i < count; ++i) labels[i] = Tr(english[i]);
  tooltip = Tr(tooltip);
  const float width =
      (ImGui::CalcItemWidth() - kGap * static_cast<float>(count - 1))
      / static_cast<float>(count);
  float widest = 0.f;
  for (int i = 0; i < count; ++i) {
    widest = (std::max)(widest, ImGui::CalcTextSize(labels[i], nullptr, true).x);
  }
  int clicked = -1;
  if (compact_combo || widest + ImGui::GetStyle().FramePadding.x * 2.f > width) {
    const bool open = ImGui::BeginCombo(id, current >= 0 && current < count ? labels[current] : Tr("Custom"));
    if (!open) controller::Track(id, current >= 0 ? static_cast<unsigned>(current + 1) : 0u);
    if (open) {
      for (int i = 0; i < count; ++i) {
        ImGui::BeginDisabled(disabled != nullptr && disabled[i]);
        if (ImGui::Selectable(labels[i], i == current)) clicked = i;
        controller::Track(id, static_cast<unsigned>(i + 1), disabled == nullptr || !disabled[i]);
        ImGui::EndDisabled();
        if (disabled != nullptr && disabled[i] && option_tips != nullptr)
          UnavailableItemTooltip("%s", Tr(option_tips[i]));
        else
          ItemTooltip("%s", option_tips != nullptr ? Tr(option_tips[i]) : labels[i]);
      }
      ImGui::EndCombo();
    } else if (current >= 0 && current < count) {
      if (disabled != nullptr && disabled[current] && option_tips != nullptr)
        UnavailableItemTooltip("%s", Tr(option_tips[current]));
      else
        ItemTooltip("%s", option_tips != nullptr ? Tr(option_tips[current]) : labels[current]);
    }
    return clicked;
  }
  ImGui::PushID(id);
  StyleScope row;
  row.Var(ImGuiStyleVar_ItemSpacing, ImVec2(kGap, ImGui::GetStyle().ItemSpacing.y));
  for (int i = 0; i < count; ++i) {
    if (i != 0) ImGui::SameLine();
    {
      StyleScope segment;
      if (i == current) {
        segment.Color(ImGuiCol_Button, CurrentTheme().accent)
            .Color(ImGuiCol_ButtonHovered, CurrentTheme().accent_hover)
            .Color(ImGuiCol_ButtonActive, CurrentTheme().accent_active)
            .Color(ImGuiCol_Text, CurrentTheme().on_accent);
      }
      ImGui::BeginDisabled(disabled != nullptr && disabled[i]);
      if (ImGui::Button(labels[i], ImVec2(width, 0.f))) clicked = i;
      controller::Track(id, static_cast<unsigned>(i + 1), disabled == nullptr || !disabled[i]);
      ImGui::EndDisabled();
    }
    // After the segment's colours pop: a tooltip draws its text in the
    // current ImGuiCol_Text, and the selected segment's is the window
    // background, which on the popup's dark fill left the text unreadable.
    if (option_tips != nullptr) {
      if (disabled != nullptr && disabled[i])
        UnavailableItemTooltip("%s", Tr(option_tips[i]));
      else
        ItemTooltip("%s", Tr(option_tips[i]));
    } else if (tooltip != nullptr)
      ItemTooltip("%s", labels[i]);
  }
  ImGui::PopID();
  return clicked;
}

// One slider-like underline for the whole native tab row. The actual
// selected page and button tint are immediate; only this cue moves.
inline TabVisual NavigationVisualLine(ImGuiID owner, int columns, float layout_width,
    float row_height, int selection, TabVisual target, int frame, double time) {
  if (!interaction_motion_allowed) return target;
  auto& motion = tab_motion;
  if (motion.owner != owner || motion.columns != columns || motion.layout_width != layout_width
      || motion.row_height != row_height || frame < motion.frame || frame > motion.frame + 1) {
    motion = {.owner = owner, .columns = columns, .selection = selection, .frame = frame,
        .layout_width = layout_width, .row_height = row_height, .from = target, .target = target};
    return target;
  }
  const auto position = [&]() {
    if (!motion.animating || time - motion.started >= controller::kInteractionMotionSeconds) {
      motion.animating = false;
      return motion.target;
    }
    const float t = controller::InteractionProgress(time - motion.started);
    return TabVisual{std::lerp(motion.from.x, motion.target.x, t), motion.target.y,
        std::lerp(motion.from.width, motion.target.width, t),
        std::lerp(motion.from.alpha, motion.target.alpha, t)};
  };
  auto visual = position();
  if (motion.selection != selection) {
    // Narrow layouts fade the new row's underline rather than sliding
    // diagonally across unrelated controls. Rapid taps start at the actual
    // visible underline rather than jumping to the prior destination.
    motion.from = visual.y == target.y ? visual : TabVisual{target.x, target.y, target.width, 0.f};
    motion.target = target;
    motion.selection = selection;
    motion.started = time;
    motion.animating = true;
    visual = motion.from;
  }
  motion.frame = frame;
  return visual;
}

// Primary pages always keep six full names and an icon in the same visual row.
// The actual font metrics decide when to reflow, not the game or language ID.
inline int NavigationTabs(const char* id, const char* const* english, int count, int current) {
  constexpr int kMaxTabs = 8;
  constexpr float kGap = 2.f;
  if (count <= 0 || count > kMaxTabs) return -1;
  std::array<const char*, kMaxTabs> labels{};
  float widest = 0.f;
  for (int index = 0; index < count; ++index) {
    labels[index] = Tr(english[index]);
    widest = (std::max)(widest, ImGui::CalcTextSize(labels[index], nullptr, false).x);
  }
  const float available = ImGui::CalcItemWidth();
  const float font = ImGui::GetFontSize();
  const ImVec2 padding((std::min)(ImGui::GetStyle().FramePadding.x, font * .25f),
                       (std::max)(ImGui::GetStyle().FramePadding.y, font * .33f));
  const float icon_size = font * .82f;
  const float icon_gap = font * .25f;
  const float leading = icon_size + icon_gap;
  const auto width_for = [&](int columns) {
    return (std::max)(1.f, (available - kGap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
  };
  const float full_label_width = width_for(count) - leading - padding.x * 2.f;
  bool one_row = widest <= full_label_width;
  if (!one_row && full_label_width >= font * 5.5f) {
    // A wide row may accommodate a single longer translated caption on two
    // lines, instead of wasting another complete row of three oversized tabs.
    int single_line = 0;
    bool fits_two = true;
    for (int index = 0; index < count; ++index) {
      const auto size = ImGui::CalcTextSize(labels[index], nullptr, false, full_label_width);
      single_line += size.y <= font + 1.f;
      fits_two &= size.y <= 2.f * font + 1.f;
    }
    one_row = fits_two && single_line >= count - 1;
  }
  const int columns = (one_row ? count : (count + 1) / 2);
  const float width = width_for(columns);
  const float wrap_width = (std::max)(1.f, width - leading - padding.x * 2.f);
  std::array<ImVec2, kMaxTabs> sizes{};
  float row_height = (std::max)(ImGui::GetFrameHeight(), font * 1.95f);
  for (int index = 0; index < count; ++index) {
    sizes[index] = ImGui::CalcTextSize(labels[index], nullptr, false, wrap_width);
    row_height = (std::max)(row_height, sizes[index].y + 2.f * padding.y);
  }

  const ImGuiID motion_owner = ImGui::GetID(id);
  const auto nav_origin = ImGui::GetCursorScreenPos();
  std::array<TabVisual, kMaxTabs> underlines{};
  ImGui::PushID(id);
  StyleScope row;
  row.Var(ImGuiStyleVar_ItemSpacing, ImVec2(kGap, ImGui::GetStyle().ItemSpacing.y));
  int clicked = -1;
  for (int index = 0; index < count; ++index) {
    if (index % columns != 0) ImGui::SameLine();
    StyleScope selected;
    if (index == current) {
      selected.Color(ImGuiCol_Button, CurrentTheme().SelectedSurface())
          .Color(ImGuiCol_ButtonHovered, CurrentTheme().SelectedSurface())
          .Color(ImGuiCol_ButtonActive, CurrentTheme().node_selected)
          .Color(ImGuiCol_Border, CurrentTheme().accent)
          .Var(ImGuiStyleVar_FrameBorderSize, 1.5f);
    }
    {
      StyleScope hidden;
      hidden.Color(ImGuiCol_Text, ImVec4(0.f, 0.f, 0.f, 0.f));
      // Full display names are separate from stable English item identity, so
      // a language change cannot move keyboard focus to an unrelated tab.
      char button_id[256];
      const int length = std::snprintf(button_id, sizeof(button_id), "%s###%s", labels[index], english[index]);
      if (length < 0 || length >= static_cast<int>(sizeof(button_id))) {
        std::snprintf(button_id, sizeof(button_id), "###%s", english[index]);
      }
      ImGui::PushItemFlag(ImGuiItemFlags_NoNav, controller::gamepad_mode);
      if (ImGui::Button(button_id, ImVec2(width, row_height))) clicked = index;
      ImGui::PopItemFlag();
    }
    const auto begin = ImGui::GetItemRectMin();
    const auto end = ImGui::GetItemRectMax();
    underlines[index] = {.x = begin.x + padding.x - nav_origin.x, .y = end.y - 2.f - nav_origin.y,
        .width = (std::max)(0.f, end.x - begin.x - padding.x * 2.f)};
    if (!ImGui::IsItemVisible()) continue;
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(begin, end, true);
    const float x = begin.x + (width - sizes[index].x - leading) * .5f;
    const float center_y = begin.y + row_height * .5f;
    const ImVec2 origin(x, center_y - icon_size * .5f);
    const std::array glyphs{MenuGlyph::OVERVIEW, MenuGlyph::NEURAL_RENDERING, MenuGlyph::UPSCALING,
        MenuGlyph::FRAME_GENERATION, MenuGlyph::GENERAL, MenuGlyph::DIAGNOSTICS};
    const ImU32 ink = ToU32(index == current ? CurrentTheme().accent : CurrentTheme().text_primary);
    DrawMenuGlyph(glyphs[(std::min)(index, static_cast<int>(glyphs.size()) - 1)], origin, icon_size, ink);
    draw->AddText(ImGui::GetFont(), font,
                  ImVec2(x + leading, center_y - sizes[index].y * .5f),
                  ImGui::GetColorU32(ImGuiCol_Text), labels[index], nullptr, wrap_width);
    draw->PopClipRect();
  }
  const int target = clicked >= 0 ? clicked : current;
  if (target >= 0 && target < count) {
    const auto line = NavigationVisualLine(motion_owner, columns, available, row_height,
        target, underlines[target], ImGui::GetFrameCount(), ImGui::GetTime());
    auto ink = CurrentTheme().accent;
    ink.w *= line.alpha;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(nav_origin.x + line.x, nav_origin.y + line.y),
        ImVec2(nav_origin.x + line.x + line.width, nav_origin.y + line.y), ToU32(ink), 2.f);
  }
  ImGui::PopID();
  return clicked;
}

// The caller owns the ID scope so independent position menus can share this grid.
inline bool DrawPositionGrid(int* anchor) {
  const char* labels[] = {"Top left", "Top center", "Top right",
      "Center left", "Center", "Center right",
      "Bottom left", "Bottom center", "Bottom right"};
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float side = (std::max)(1.f, (std::min)(ImGui::GetFrameHeight() * 1.5f,
      (ImGui::CalcItemWidth() - 2.f * gap) / 3.f));
  bool changed = false;
  ImGui::BeginGroup();
  for (int index = 0; index < 9; ++index) {
    if (index % 3 != 0) {
      ImGui::SameLine();
    }
    char id[24];
    std::snprintf(id, sizeof(id), "##position_anchor_%d", index);
    {
      StyleScope selected;
      if (*anchor == index) {
        selected.Color(ImGuiCol_Button, CurrentTheme().accent)
            .Color(ImGuiCol_ButtonHovered, CurrentTheme().accent_hover)
            .Color(ImGuiCol_ButtonActive, CurrentTheme().accent_active);
      }
      if (ImGui::Button(id, ImVec2(side, side)) && *anchor != index) {
        *anchor = index;
        changed = true;
      }
      controller::Track(id);
      const auto lo = ImGui::GetItemRectMin();
      const auto hi = ImGui::GetItemRectMax();
      const ImU32 ink = ToU32(*anchor == index ? CurrentTheme().on_accent : CurrentTheme().text_secondary);
      auto* draw = ImGui::GetWindowDrawList();
      draw->AddRect(ImVec2(lo.x + side * .2f, lo.y + side * .2f),
          ImVec2(hi.x - side * .2f, hi.y - side * .2f), ink, 1.f);
      draw->AddCircleFilled(ImVec2(lo.x + side * (.25f + .25f * static_cast<float>(index % 3)),
          lo.y + side * (.25f + .25f * static_cast<float>(index / 3))), side * .075f, ink);
    }
    ItemTooltip("%s", Tr(labels[index]));
  }
  ImGui::EndGroup();
  return changed;
}

// i18n: end

}  // namespace renodx::addons::dlss5::ui
