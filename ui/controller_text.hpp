/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

#include "../unicode_input.hpp"
#include "i18n.hpp"
#include "widgets.hpp"

namespace renodx::addons::dlss5::ui::text_input {

// Use native ImGui focus navigation and ordinary buttons, not a second input
// stack, hidden OS keyboard, or a click emulator. Share the native editor's
// validated UTF-8 contract, including caret movement across surrogate pairs.
struct ControllerEditor {
  std::wstring draft;
  std::string initial;
  std::string hex;
  size_t caret = 0;
  size_t capacity = 0;
  bool multiline = false;
  bool upper = false;
  bool symbols = false;
  bool scalar = false;
  bool invalid = false;

  bool Start(std::string_view value, size_t limit, bool lines) {
    *this = {};
    capacity = limit;
    multiline = lines;
    initial = value;
    if (!unicode_input::internal::Utf8ToWide(value, &draft)) return false;
    caret = draft.size();
    return true;
  }

  size_t Previous() const {
    if (!caret) return 0;
    size_t result = caret - 1;
    if (result && draft[result] >= 0xdc00 && draft[result] <= 0xdfff) --result;
    return result;
  }

  void MoveRight() {
    if (caret == draft.size()) return;
    const wchar_t ch = draft[caret++];
    if (ch >= 0xd800 && ch <= 0xdbff && caret < draft.size()) ++caret;
  }

  bool Insert(std::wstring_view value) {
    auto candidate = draft;
    candidate.insert(caret, value);
    std::string validated;
    if (!unicode_input::internal::WideToUtf8(candidate, &validated) || validated.size() >= capacity) {
      invalid = true;
      return false;
    }
    draft = std::move(candidate);
    caret += value.size();
    invalid = false;
    return true;
  }

  void Backspace() {
    if (scalar) {
      if (!hex.empty()) hex.pop_back();
    } else {
      const auto previous = Previous();
      draft.erase(previous, caret - previous);
      caret = previous;
    }
    invalid = false;
  }

  bool InsertScalar() {
    uint32_t codepoint = 0;
    const auto parsed = std::from_chars(hex.data(), hex.data() + hex.size(), codepoint, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != hex.data() + hex.size()
        || codepoint < 32 || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
      invalid = true;
      return false;
    }
    wchar_t units[2]{static_cast<wchar_t>(codepoint), 0};
    size_t count = 1;
    if (codepoint > 0xffff) {
      codepoint -= 0x10000;
      units[0] = static_cast<wchar_t>(0xd800 + (codepoint >> 10));
      units[1] = static_cast<wchar_t>(0xdc00 + (codepoint & 0x3ff));
      count = 2;
    }
    if (!Insert({units, count})) return false;
    scalar = false;
    hex.clear();
    return true;
  }

  enum class Action { NONE, APPLY, CANCEL };
  Action Draw(const char* caption, std::string* result) {
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.f,0.f),
        ImVec2(ImGui::GetIO().DisplaySize.x * .92f, ImGui::GetIO().DisplaySize.y * .92f));
    ImGui::SetNextWindowSize(ImVec2((std::min)(ImGui::GetFontSize() * 32.f, ImGui::GetIO().DisplaySize.x * .9f), 0.f),
                            ImGuiCond_Appearing);
    const auto title = std::string(Tr("Assisted input...")) + "###controller_text_editor";
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
      return Action::NONE;
    }
    ImGui::TextWrapped("%s", caption);
    std::string left, right;
    unicode_input::internal::WideToUtf8(std::wstring_view(draft).substr(0, caret), &left);
    unicode_input::internal::WideToUtf8(std::wstring_view(draft).substr(caret), &right);
    ImGui::TextWrapped("%s", (left + "|" + right).c_str());
    if (scalar) ImGui::TextWrapped("U+%s", hex.c_str());
    const std::string_view keys = (scalar ? "0123456789ABCDEF" : symbols
        ? "1234567890!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"
        : upper ? "1234567890QWERTYUIOPASDFGHJKLZXCVBNM" : "1234567890qwertyuiopasdfghjklzxcvbnm");
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const int columns = std::clamp(static_cast<int>(available / (ImGui::GetFontSize() * 2.6f)), 4, 10);
    const float width = (available - spacing * (columns - 1)) / columns;
    for (size_t i = 0; i < keys.size(); ++i) {
      if (i % columns != 0) ImGui::SameLine();
      ImGui::PushID(static_cast<int>(i));
      const char label[] = {keys[i], '\0'};
      // '#' may be used in file/report text; the push ID is independent.
      if (ImGui::Button(label, ImVec2(width, 0.f))) {
        if (scalar) {
          if (hex.size() < 6) hex += keys[i];
        } else {
          const wchar_t ch = static_cast<unsigned char>(keys[i]);
          Insert({&ch, 1});
        }
      }
      if (i == 0) ImGui::SetItemDefaultFocus();
      ImGui::PopID();
    }
    if (scalar) {
      if (ImGui::Button("U+")) InsertScalar();
      SameLineIfFits(ImGui::CalcTextSize(Tr("Cancel")).x + ImGui::GetStyle().FramePadding.x * 2.f);
      if (ImGui::Button((std::string(Tr("Cancel")) + "###scalar_cancel").c_str())) {
        scalar = false;
        hex.clear();
        invalid = false;
      }
    } else {
      if (ImGui::Button(upper ? "abc" : "ABC")) upper = !upper;
      ImGui::SameLine();
      if (ImGui::Button(symbols ? "ABC/123" : "!?#")) symbols = !symbols;
      ImGui::SameLine();
      if (ImGui::Button("U+")) scalar = true;
      if (ImGui::Button((std::string(Tr("Space")) + "###controller_space").c_str())) Insert(L" ");
      if (multiline && ImGui::Button((std::string(Tr("New line")) + "###controller_newline").c_str())) Insert(L"\n");
      if (ImGui::Button("<###cursor_left")) caret = Previous();
      ImGui::SameLine();
      if (ImGui::Button(">###cursor_right")) MoveRight();
    }
    SameLineIfFits(ImGui::CalcTextSize(Tr("Backspace")).x + ImGui::GetStyle().FramePadding.x * 2.f);
    if (ImGui::Button((std::string(Tr("Backspace")) + "###controller_backspace").c_str())) Backspace();
    if (invalid) ImGui::TextWrapped("%s", Tr("Text is invalid or exceeds the UTF-8 byte limit."));
    Action action = Action::NONE;
    ImGui::BeginDisabled(scalar);
    if (ImGui::Button((std::string(Tr("Apply")) + "###controller_text_apply").c_str())) {
      if (unicode_input::internal::WideToUtf8(draft, result) && result->size() < capacity) action = Action::APPLY;
      else invalid = true;
    }
    ImGui::EndDisabled();
    SameLineIfFits(ImGui::CalcTextSize(Tr("Cancel")).x + ImGui::GetStyle().FramePadding.x * 2.f);
    if (ImGui::Button((std::string(Tr("Cancel")) + "###controller_text_cancel").c_str())
        || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
      if (scalar) {
        scalar = false;
        hex.clear();
        invalid = false;
      } else {
        action = Action::CANCEL;
      }
    }
    if (action != Action::NONE) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return action;
  }
};

struct ControllerTextState {
  ImGuiID field = 0;
  uintptr_t context = 0;
  ControllerEditor editor;
  ImGuiID requested = 0;
};
inline ControllerTextState controller_text;

} // namespace renodx::addons::dlss5::ui::text_input
