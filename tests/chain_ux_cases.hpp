/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cmath>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>

#include "ui/widgets.hpp"

template <typename Check>
void RunChainUxCases(const Check& check) {
  namespace ui = renodx::addons::dlss5::ui;
  ImGuiIO& io = ImGui::GetIO();
  const auto compare_text = [&](const ui::ProcessingChainNode& node, ImVec2 size, bool old_button) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (old_button) {
      ImGui::Button("Pass 1\nB (Small FP8) *\nEditing###old_chain", size);
    } else {
      ui::ProcessingChainButton(node, size, true);
    }
    const ImVec2 begin = ImGui::GetItemRectMin();
    const ImVec2 end = ImGui::GetItemRectMax();
    const int actual_end = draw->VtxBuffer.Size;
    draw->PushClipRect(begin, end, true);
    float y = begin.y + (size.y - node.content_height) * 0.5f;
    for (const auto& line : node.lines) {
      draw->AddText(ImVec2(begin.x + (size.x - line.size.x) * 0.5f, y),
                    ImGui::GetColorU32(ImGuiCol_Text), line.text.c_str());
      y += line.size.y + ImGui::GetStyle().ItemInnerSpacing.y;
    }
    draw->PopClipRect();
    const int reference_count = draw->VtxBuffer.Size - actual_end;
    if (reference_count == 0 || actual_end < reference_count) return false;
    bool matches = true;
    for (int vertex = 0; vertex < reference_count; ++vertex) {
      const ImVec2 actual = draw->VtxBuffer[actual_end - reference_count + vertex].pos;
      const ImVec2 reference = draw->VtxBuffer[actual_end + vertex].pos;
      matches &= std::abs(actual.x - reference.x) < 0.01f && std::abs(actual.y - reference.y) < 0.01f;
    }
    return matches;
  };

  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
  ImGui::SetNextWindowSize(ImVec2(1000.f, 1300.f));
  ImGui::Begin("chain regression", nullptr, ImGuiWindowFlags_NoSavedSettings);
  {
    ui::StyleScope spacing;
    spacing.Var(ImGuiStyleVar_ItemInnerSpacing, ImVec2(4.f, 0.f));
    const auto node = ui::MeasureProcessingChainNode({"Pass 1", "B (Small FP8) *", "Editing"}, 500.f);
    check(!compare_text(node, ImVec2(500.f, 100.f), true),
          "old multiline Button reproduces independently misaligned short rows");
    check(compare_text(node, ImVec2(500.f, 100.f), false),
          "replacement centers each measured row and the full vertical block");
  }
  ImGui::End();
  ImGui::Render();

  for (const auto& theme : ui::kThemes) {
    ui::SetTheme(theme.id);
    for (int language = 0; language < ui::kLanguageCount; ++language) {
      ui::SelectLanguage(language);
      for (float font : {13.f, 26.f, 39.f}) {
        ImGui::GetStyle().FontSizeBase = font;
        for (float width : {120.f, 260.f, 760.f}) {
          ImGui::NewFrame();
          ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
          ImGui::SetNextWindowSize(ImVec2(1000.f, 1300.f));
          ImGui::Begin("chain regression", nullptr, ImGuiWindowFlags_NoSavedSettings);
          {
            ui::StyleScope panel;
            ui::PushPanelTheme(panel);
            const auto node = ui::MeasureProcessingChainNode(
                {ui::Tr("Pass 1"), std::string(ui::Tr(ui::text::kInheritModel)) + " *", ui::Tr(ui::text::kConfigured)}, width);
            const float height = node.content_height + ImGui::GetStyle().FramePadding.y * 2.f;
            check(node.lines.size() >= 3, "wrapped card retains title, model and configuration status");
            for (const auto& line : node.lines) {
              check(line.size.x <= width - ImGui::GetStyle().FramePadding.x * 2.f + 0.01f,
                    "localized wrapped text stays within horizontal padding");
              check(line.text.empty() || (static_cast<unsigned char>(line.text.front()) & 0xC0) != 0x80,
                    "wrapped model names retain complete UTF-8 code points");
            }
            check(compare_text(node, ImVec2(width, height), false),
                  "all themes, languages, widths and font sizes render independently centered lines");
            check(ImGui::GetItemRectSize().x == width && ImGui::GetItemRectSize().y == height,
                  "card hit rectangle covers the full uniform card geometry");
            check(ImGui::GetItemID() == ImGui::GetID("###chain_pass"),
                  "chain editor selection retains its existing button identity");
          }
          ImGui::End();
          ImGui::Render();
        }
      }
    }
  }

  ui::SelectLanguage(0);
  ImGui::GetStyle().FontSizeBase = 26.f;
  ImVec2 center;
  int selected_pass = -1;
  for (int tick = 0; tick < 4; ++tick) {
    if (tick > 0) io.AddMousePosEvent(center.x, center.y);
    if (tick == 2) io.AddMouseButtonEvent(0, true);
    if (tick == 3) io.AddMouseButtonEvent(0, false);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(220.f, 1300.f));
    ImGui::Begin("narrow chain click", nullptr, ImGuiWindowFlags_NoSavedSettings);
    const auto node = ui::MeasureProcessingChainNode({"Pass 4", "Long localized model name", "Editing"}, 120.f);
    for (int pass = 0; pass < 4; ++pass) {
      ImGui::PushID(pass);
      if (ui::ProcessingChainButton(node, ImVec2(120.f, node.content_height + 16.f), selected_pass == pass)) {
        selected_pass = pass;
      }
      const ImVec2 begin = ImGui::GetItemRectMin();
      const ImVec2 end = ImGui::GetItemRectMax();
      if (pass == 3) center = ImVec2((begin.x + end.x) * 0.5f, (begin.y + end.y) * 0.5f);
      ImGui::PopID();
    }
    ImGui::End();
    ImGui::Render();
  }
  check(selected_pass == 3, "four narrow wrapped pass cards keep independent clickable editor selection");
  io.AddMousePosEvent(-100.f, -100.f);
  check(ui::style_depth == 0, "chain geometry leaves style stacks balanced");

  constexpr const char* future_pages[] = {
      "Overview", "Neural Rendering", "Upscaling", "Frame Gen", "General", "Diagnostics"};
  for (int language = 0; language < 15; ++language) {
    ui::SelectLanguage(language);
    for (const float width : {450.f, 1000.f, 1080.f}) {
      for (const float size : {14.f, 22.f, 26.f}) {
        ImGui::GetStyle().FontSizeBase = size;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
        ImGui::SetNextWindowSize(ImVec2(width, 600.f));
        ImGui::Begin("wrapped primary navigation", nullptr, ImGuiWindowFlags_NoSavedSettings);
        const auto start = ImGui::GetCursorScreenPos();
        const auto avail = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(-1.f);
        const float item_width = ImGui::CalcItemWidth();
        const float full_width = (item_width - 10.f) / 6.f;
        float longest = 0.f;
        for (const auto* label : future_pages) {
          longest = (std::max)(longest, ImGui::CalcTextSize(ui::Tr(label)).x);
        }
        const float font = ImGui::GetFontSize();
        const float label_room = full_width - font * 1.07f
            - (std::min)(ImGui::GetStyle().FramePadding.x, font * .25f) * 2.f;
        int single = 0;
        bool two = true;
        for (const auto* label : future_pages) {
          const float lines = ImGui::CalcTextSize(ui::Tr(label), nullptr, false, label_room).y;
          single += lines <= font + 1.f;
          two &= lines <= 2.f * font + 1.f;
        }
        const bool wrapped = longest > label_room && !(label_room >= font * 5.5f && single >= 5 && two);
        const int columns = (wrapped ? 3 : 6);
        const float cell = (item_width - 2.f * (columns - 1)) / columns;
        check(ui::NavigationTabs("##navigation", future_pages, 6, 0) == -1,
              "layout alone never changes a page");
        const auto lo = ImGui::GetItemRectMin();
        const auto hi = ImGui::GetItemRectMax();
        check(std::abs(hi.x - (start.x + item_width)) <= 1.f && hi.x <= start.x + avail + 1.f,
              "the final tab ends inside the original horizontal bounds");
        check(std::abs(hi.x - lo.x - cell) <= 1.f && (wrapped ? lo.y > start.y : std::abs(lo.y - start.y) <= 1.f),
              "primary pages appear in one row or two equal-width rows, never a collapsed dropdown");
        ImGui::PushID("##navigation");
        check(ImGui::GetItemID() == ImGui::GetID("###Diagnostics"),
              "wrapped tabs retain stable locale-independent item identities");
        ImGui::PopID();
        ImGui::End();
        ImGui::Render();
      }
    }
  }
  ui::SelectLanguage(0);
  ImGui::GetStyle().FontSizeBase = 26.f;
  int selected_page = -1;
  for (int tick = 0; tick < 4; ++tick) {
    if (tick > 0) io.AddMousePosEvent(center.x, center.y);
    if (tick == 2) io.AddMouseButtonEvent(0, true);
    if (tick == 3) io.AddMouseButtonEvent(0, false);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(450.f, 600.f));
    ImGui::Begin("narrow tab click", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetNextItemWidth(-1.f);
    const int clicked = ui::NavigationTabs("##navigation", future_pages, 6, 0);
    if (clicked >= 0) selected_page = clicked;
    const auto lo = ImGui::GetItemRectMin();
    const auto hi = ImGui::GetItemRectMax();
    center = ImVec2((lo.x + hi.x) * .5f, (lo.y + hi.y) * .5f);
    ImGui::End();
    ImGui::Render();
  }
  check(selected_page == 5, "the last tab is directly clickable in a wrapped menu");
  io.AddMousePosEvent(-100.f, -100.f);
  check(ui::style_depth == 0, "primary tab geometry leaves style stacks balanced");
}
