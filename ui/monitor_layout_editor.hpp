/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "monitor_layout.hpp"
#include "monitor_instruments.hpp"
#include "controller.hpp"
#include "text_input.hpp"

namespace renodx::addons::dlss5::ui::monitor_layout {

enum class EditMode { NONE, MOVE, RESIZE };
struct Editor {
  Draft draft;
  uint64_t selected = 0;
  uint64_t revision = 1;
  EditMode mode = EditMode::NONE;
  Rect original;
  Rect target;
  std::optional<Layout> preview;
  bool invalid = false;
  bool card_focus = false;
  bool dragging = false;
  ImVec2 mouse_start{};
  uint32_t previous_direction = 0;
  uint64_t repeat_at = 0;

  void Start(Layout layout) {
    *this = {};
    draft.layout = std::move(layout);
  }
  bool Begin(EditMode next) {
    const auto* card = Find(draft.layout, selected);
    if (card == nullptr) return false;
    mode = next;
    original = card->rect;
    target = original;
    preview.reset();
    invalid = false;
    previous_direction = 0;
    return true;
  }
  bool Propose(Rect rect, bool grow = false) {
    target = rect;
    auto candidate = draft.layout;
    invalid = !Place(&candidate, selected, target, grow);
    if (invalid) {
      preview.reset();
    } else {
      preview = std::move(candidate);
    }
    return !invalid;
  }
  void Cancel() {
    mode = EditMode::NONE;
    preview.reset();
    invalid = false;
    dragging = false;
    previous_direction = 0;
  }
  bool Commit() {
    if (invalid) return false;
    if (preview) {
      draft.layout = std::move(*preview);
      ++revision;
    }
    Cancel();
    return true;
  }
};

struct ControllerResult {
  uint32_t consumed = 0;
  uint32_t block_native = 0;
  bool cancel_editor = false;
  bool block_native_stick = false;
};

// Feed the already sampled physical button edges once from the existing
// menu controller owner. Do not poll a device or emit/reinject key events.
inline ControllerResult HandleController(Editor* editor, const controller::Sample& sample,
                                         uint32_t pressed, bool owns_editor,
                                         bool widget_editing, uint64_t now_ms) {
  ControllerResult result;
  if (!owns_editor || !sample.connected) return result;
  constexpr uint32_t direction_mask = XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT
                                    | XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN;
  const uint32_t confirm = controller::ConfirmButton();
  const uint32_t back = controller::BackButton();
  if (editor->mode == EditMode::NONE) {
    if (widget_editing) return result;
    if (editor->card_focus && (pressed & (XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y))) {
      const bool resize = (pressed & XINPUT_GAMEPAD_X) != 0;
      if (editor->Begin(resize ? EditMode::RESIZE : EditMode::MOVE)) {
        result.consumed = pressed & (XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y);
      }
    } else if (pressed & back) {
      result.consumed = back;
      result.cancel_editor = true;
    }
  }
  if (editor->mode != EditMode::NONE) {
    // Native host navigation is blocked only while this local card transaction
    // owns directions. Confirm/Back remain the user's effective physical keys.
    result.block_native = direction_mask | confirm | back;
    result.block_native_stick = true;
    result.consumed |= pressed & result.block_native;
    if (pressed & back) {
      editor->Cancel();
      return result;
    }
    if (pressed & confirm) {
      editor->Commit();
      return result;
    }
    uint32_t held = sample.buttons & direction_mask;
    if (sample.lx > .5f) held |= XINPUT_GAMEPAD_DPAD_RIGHT;
    if (sample.lx < -.5f) held |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (sample.ly > .5f) held |= XINPUT_GAMEPAD_DPAD_UP;
    if (sample.ly < -.5f) held |= XINPUT_GAMEPAD_DPAD_DOWN;
    const bool new_direction = held != editor->previous_direction;
    if (new_direction) {
      editor->repeat_at = now_ms + 300;
      editor->previous_direction = held;
    }
    const bool repeat = held != 0 && !new_direction && now_ms >= editor->repeat_at;
    const uint32_t step = (pressed & direction_mask) | (new_direction ? held : 0u) | (repeat ? held : 0u);
    if (repeat) {
      editor->repeat_at = now_ms + 95;
    }
    if (step != 0) {
      const int dx = ((step & XINPUT_GAMEPAD_DPAD_RIGHT) != 0) - ((step & XINPUT_GAMEPAD_DPAD_LEFT) != 0);
      const int dy = ((step & XINPUT_GAMEPAD_DPAD_DOWN) != 0) - ((step & XINPUT_GAMEPAD_DPAD_UP) != 0);
      const auto bounded = [](int old, int delta, int lower, int upper) {
        return static_cast<int>(std::clamp(int64_t(old) + delta, int64_t(lower), int64_t(upper)));
      };
      Rect rect = editor->target;
      if (editor->mode == EditMode::MOVE) {
        rect.col = bounded(rect.col, dx, 0, editor->draft.layout.columns - rect.width);
        rect.row = bounded(rect.row, dy, 0, editor->draft.layout.rows - rect.height);
      } else {
        rect.width = bounded(rect.width, dx, 1, editor->draft.layout.columns - rect.col);
        rect.height = bounded(rect.height, dy, 1, editor->draft.layout.rows - rect.row);
      }
      editor->Propose(rect);
    }
  }
  return result;
}

struct HintState {
  EditMode mode = EditMode::NONE;
  bool card_actions = false;
  uint32_t confirm = 0;
  uint32_t back = 0;
};
inline HintState Hints(const Editor& editor) {
  return {.mode = editor.mode, .card_actions = editor.card_focus || editor.mode != EditMode::NONE,
          .confirm = controller::ConfirmButton(), .back = controller::BackButton()};
}

// Layout cache is owned by a single HUD/editor surface. Coordinate projection
// changes on layout/width/font revision only, never on individual samples.
struct VisualCard {
  size_t index = 0;
  Rect rect;
};
struct Grid {
  uint64_t revision = 0;
  std::string layout_id;
  float width = 0.f;
  float limit_height = 0.f;
  float font = 0.f;
  float cell_width = 0.f;
  float cell_height = 0.f;
  float height = 0.f;
  bool exact = false;
  bool folded = false;
  std::vector<VisualCard> cards;

  void Prepare(const Layout& layout, uint64_t version, float available, float max_height, bool editing) {
    available = (std::max)(1.f, available);
    max_height = (std::max)(1.f, max_height);
    const float size = BodyFontSize();
    if (revision == version && layout_id == layout.id && width == available && limit_height == max_height && font == size && exact == editing) return;
    revision = version;
    layout_id = layout.id;
    width = available;
    limit_height = max_height;
    font = size;
    exact = editing;
    cards.clear();
    const int visible_columns = (std::min)(layout.columns, (std::max)(1, static_cast<int>(available / (size * 5.f))));
    const int visible_rows = (std::max)(1, static_cast<int>(max_height / (size * 2.8f)));
    folded = !editing && (layout.columns > visible_columns || layout.rows > visible_rows);
    int columns = layout.columns;
    int rows = layout.rows;
    if (!folded) {
      for (size_t i = 0; i < layout.cards.size(); ++i) {
        cards.push_back({i, layout.cards[i].rect});
      }
    } else {
      // Physical extent can fold to a readable projection only.
      // The actual logical coordinates stored by the user never change.
      Layout projection{.id = "visual", .columns = visible_columns, .rows = 1};
      std::vector<size_t> order(layout.cards.size());
      for (size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
      }
      std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const auto x = layout.cards[a].rect;
        const auto y = layout.cards[b].rect;
        return x.row != y.row ? x.row < y.row : x.col < y.col;
      });
      for (size_t index : order) {
        Rect desired = layout.cards[index].rect;
        desired.width = (std::min)(desired.width, visible_columns);
        // Presentation spans are preserved until the physical height cannot
        // accommodate them; this limit is not written to the data model.
        desired.height = (std::min)(desired.height, (std::max)(1, static_cast<int>(max_height / (size * 3.f))));
        if (!Append(&projection, Card{.id = layout.cards[index].id, .metric = "visual", .rect = desired}, true)) continue;
        cards.push_back({index, projection.cards.back().rect});
      }
      columns = projection.columns;
      rows = projection.rows;
    }
    cell_width = available / static_cast<float>((std::max)(1, columns));
    cell_height = (std::min)(size * 3.35f, max_height / static_cast<float>((std::max)(1, rows)));
    height = cell_height * static_cast<float>(rows);
  }
};

inline void DrawCardValue(const Card& card, const instruments::Snapshot& data,
                          ImVec2 local, ImVec2 screen, float width, float height, bool interactive) {
  auto* draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(screen, ImVec2(screen.x + width, screen.y + height), true);
  const auto* spec = instruments::Find(card.metric);
  if (spec == nullptr || card.renderer_kind != "value") {
    ImGui::SetCursorPos(local);
    const std::string_view title = card.hide_name ? "" :
        card.display_name ? std::string_view(*card.display_name) : std::string_view(card.metric);
    if (!title.empty()) {
      ImGui::TextUnformatted(Ellipsize(std::string(title).c_str(), width).c_str());
    }
    ImGui::TextUnformatted("—");
    if (interactive) ItemTooltip("%s", Tr("Unsupported in this version"));
  } else {
    const std::string_view title = card.hide_name ? "" :
        card.display_name ? std::string_view(*card.display_name) : std::string_view(data.Label(spec->id));
    const float body = BodyFontSize();
    const float scale = std::clamp((std::min)(width / (body * 5.f), height / (body * 3.1f)), .55f, 1.55f);
    const auto reading = std::string_view(data.Value(spec->id));
    const bool numeric = data.Read(spec->id).value.has_value();
    auto measure = instruments::MeasureCell(*spec, title, reading, numeric, width, scale);
    float required = measure.label.y + measure.number_height + (title.empty() ? 0.f : body * scale * .14f);
    if (required > height && required > 0.f) {
      const float fitted = (std::max)(.45f, scale * height / required);
      measure = instruments::MeasureCell(*spec, title, reading, numeric, width, fitted);
      instruments::DrawCell(data, *spec, title, local, width, measure, measure.label.y, measure.number_height, fitted, interactive);
    } else {
      instruments::DrawCell(data, *spec, title, local, width, measure, measure.label.y, measure.number_height, scale, interactive);
    }
  }
  draw->PopClipRect();
}

inline void DrawGrid(const Layout& layout, const instruments::Snapshot& data, Grid* grid,
                     uint64_t revision, float width, float max_height, Editor* editor = nullptr) {
  grid->Prepare(layout, revision, width, max_height, editor != nullptr);
  const auto at = ImGui::GetCursorPos();
  const auto screen = ImGui::GetCursorScreenPos();
  auto* draw = ImGui::GetWindowDrawList();
  const auto accent = CurrentTheme().accent;
  const auto bounds = [&](Rect rect) {
    const float pad = (std::min)({grid->cell_width * .12f, grid->cell_height * .12f, BodyFontSize() * .18f});
    const float x = rect.col * grid->cell_width + pad;
    const float y = rect.row * grid->cell_height + pad;
    return std::array<float, 4>{x, y, (std::max)(.001f, rect.width * grid->cell_width - pad * 2.f),
                               (std::max)(.001f, rect.height * grid->cell_height - pad * 2.f)};
  };
  if (editor != nullptr) editor->card_focus = false;
  if (editor != nullptr && layout.cards.empty()) {
    ImGui::TextWrapped("%s", Tr("Choose metrics to add cards."));
  }
  for (const auto& visual : grid->cards) {
    const auto& card = layout.cards[visual.index];
    const auto [x, y, w, h] = bounds(visual.rect);
    const ImVec2 lo{screen.x + x, screen.y + y};
    const ImVec2 hi{lo.x + w, lo.y + h};
    if (editor == nullptr) {
      DrawCardValue(card, data, {at.x + x, at.y + y}, lo, w, h, false);
      continue;
    }
    const bool selected = editor->selected == card.id;
    ImVec4 color = accent;
    color.w = selected ? .85f : .20f;
    draw->AddRect(lo, hi, ToU32(color), 3.f);
    DrawCardValue(card, data, {at.x + x, at.y + y}, lo, w, h, false);
    // For very dense layouts numeric controls remain available; a subpixel
    // canvas target cannot be a usable pointer/widget hit area.
    if (w < 2.f || h < 2.f) continue;
    ImGui::PushID(std::to_string(card.id).c_str());
    const float edge = (std::min)({BodyFontSize() * .6f, w * .30f, h * .30f});
    ImGui::SetCursorPos({at.x + x, at.y + y});
    const bool clicked = ImGui::InvisibleButton("card", {w - edge, h - edge}, ImGuiButtonFlags_EnableNav);
    controller::Track("monitor_card", static_cast<unsigned>(card.id) ^ static_cast<unsigned>(card.id >> 32));
    if (ImGui::IsItemFocused()) {
      editor->card_focus = true;
      if (editor->mode == EditMode::NONE) editor->selected = card.id;
    }
    if (clicked || ImGui::IsItemActivated()) {
      if (editor->mode == EditMode::NONE) editor->selected = card.id;
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)
        && editor->mode == EditMode::NONE) {
      editor->selected = card.id;
      if (editor->Begin(EditMode::MOVE)) {
        editor->dragging = true;
        const auto now = ImGui::GetMousePos();
        const auto delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
        editor->mouse_start = {now.x - delta.x, now.y - delta.y};
      }
    }
    // Right edge, bottom edge and bottom-right corner all resize the selected
    // logical card. Their pointer controls are not extra controller stops.
    for (int edge_kind = 0; edge_kind < 3; ++edge_kind) {
      const bool right = edge_kind != 1;
      const bool bottom = edge_kind != 0;
      ImGui::PushID(edge_kind);
      ImGui::SetCursorPos({at.x + x + (right ? w - edge : 0.f), at.y + y + (bottom ? h - edge : 0.f)});
      ImGui::InvisibleButton("resize", {right ? edge : w - edge, bottom ? edge : h - edge});
      if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(right && bottom ? ImGuiMouseCursor_ResizeNWSE :
                              right ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
      }
      if (ImGui::IsItemActivated() && editor->mode == EditMode::NONE && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        editor->selected = card.id;
        if (editor->Begin(EditMode::RESIZE)) {
          editor->dragging = true;
          editor->mouse_start = ImGui::GetMousePos();
          // The unused axis remains unchanged for edge-only gestures.
          editor->previous_direction = (right ? XINPUT_GAMEPAD_DPAD_RIGHT : 0u) | (bottom ? XINPUT_GAMEPAD_DPAD_DOWN : 0u);
        }
      }
      ImGui::PopID();
    }
    ImGui::PopID();
  }
  if (editor != nullptr && editor->dragging) {
    const auto mouse = ImGui::GetMousePos();
    const auto delta = [](float value, float step) {
      return std::clamp(std::round(double(value) / step),
                        double(std::numeric_limits<int>::min()), double(std::numeric_limits<int>::max()));
    };
    const auto clamp = [](double value, int lo, int hi) { return static_cast<int>(std::clamp(value, double(lo), double(hi))); };
    const double dx = delta(mouse.x - editor->mouse_start.x, grid->cell_width);
    const double dy = delta(mouse.y - editor->mouse_start.y, grid->cell_height);
    Rect target = editor->original;
    if (editor->mode == EditMode::MOVE) {
      target.col = clamp(target.col + dx, 0, layout.columns - target.width);
      target.row = clamp(target.row + dy, 0, layout.rows - target.height);
    } else {
      if (editor->previous_direction & XINPUT_GAMEPAD_DPAD_RIGHT) {
        target.width = clamp(target.width + dx, 1, layout.columns - target.col);
      }
      if (editor->previous_direction & XINPUT_GAMEPAD_DPAD_DOWN) {
        target.height = clamp(target.height + dy, 1, layout.rows - target.row);
      }
    }
    if (target != editor->target) {
      editor->Propose(target);
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (!editor->Commit()) editor->Cancel();
    }
  }
  if (editor != nullptr && editor->mode != EditMode::NONE) {
    if (editor->preview) {
      for (const auto& card : editor->preview->cards) {
        if (card.id == editor->selected) continue;
        const auto* before = Find(layout, card.id);
        if (before == nullptr || before->rect == card.rect) continue;
        const auto [px, py, pw, ph] = bounds(card.rect);
        ImVec4 hint = accent;
        hint.w = .45f;
        draw->AddRect({screen.x + px, screen.y + py}, {screen.x + px + pw, screen.y + py + ph},
                      ToU32(hint), 3.f, ImDrawFlags_None, 1.f);
      }
    }
    const auto [x, y, w, h] = bounds(editor->target);
    ImVec4 color = editor->invalid ? ImVec4(1.f, .22f, .22f, .9f) : accent;
    draw->AddRect({screen.x + x, screen.y + y}, {screen.x + x + w, screen.y + y + h},
                  ToU32(color), 3.f, ImDrawFlags_None, 2.f);
  }
  ImGui::SetCursorPos({at.x, at.y + grid->height});
  ImGui::Dummy({grid->width, 0.f});
}

// Actual menu owner supplies Save/Cancel and layout selection/persistence.
// This core edits only its own draft, and both hosts can draw it.
inline void DrawEditor(Editor* editor, Grid* grid, const instruments::Snapshot& data, bool show_canvas = true) {
  auto& layout = editor->draft.layout;
  ImGui::TextUnformatted(Tr("Monitor layout"));
  int columns = layout.columns, rows = layout.rows;
  ImGui::TextWrapped("%s", Tr("Columns"));
  ImGui::SetNextItemWidth(-1.f);
  const bool columns_changed = ImGui::InputInt("##monitor_columns", &columns);
  controller::Track("monitor_grid_columns", 0, true, true);
  ImGui::TextWrapped("%s", Tr("Rows"));
  ImGui::SetNextItemWidth(-1.f);
  const bool rows_changed = ImGui::InputInt("##monitor_rows", &rows);
  controller::Track("monitor_grid_rows", 0, true, true);
  if ((columns_changed || rows_changed) && columns > 0 && rows > 0 && editor->mode == EditMode::NONE
      && ResizeGrid(&layout, columns, rows)) {
    ++editor->revision;
  }
  const auto choose_metrics = [&](bool checkbox) {
    for (const auto& spec : instruments::kSpecs) {
      const auto it = std::find_if(layout.cards.begin(), layout.cards.end(),
                                   [&](const Card& card) { return card.metric == spec.key; });
      const bool was_selected = it != layout.cards.end();
      bool enabled = was_selected;
      ImGui::PushID(spec.key);
      bool changed = false;
      if (checkbox) {
        changed = Checkbox(data.Label(spec.id), &enabled);
      } else {
        changed = ImGui::Selectable(data.Label(spec.id), enabled, ImGuiSelectableFlags_NoAutoClosePopups);
        controller::Track(spec.key);
      }
      if (changed && editor->mode == EditMode::NONE) {
        if (was_selected) {
          const auto id = it->id;
          Remove(&editor->draft, id);
          if (editor->selected == id) editor->selected = 0;
        } else {
          Add(&editor->draft, spec.key);
        }
        ++editor->revision;
      }
      ImGui::PopID();
    }
  };
  const float canvas_height = (std::max)(BodyFontSize() * 4.f, ImGui::GetIO().DisplaySize.y * .45f);
  const auto canvas = [&] {
    ImGui::TextUnformatted(Tr("Live preview"));
    DrawGrid(layout, data, grid, editor->revision, ImGui::GetContentRegionAvail().x, canvas_height, editor);
  };
  const bool wide = show_canvas && ImGui::GetContentRegionAvail().x >= BodyFontSize() * 54.f;
  if (wide && ImGui::BeginTable("monitor_layout_columns", 2, ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("metrics", ImGuiTableColumnFlags_WidthStretch, .35f);
    ImGui::TableSetupColumn("preview", ImGuiTableColumnFlags_WidthStretch, .65f);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(Tr("Choose metrics"));
    choose_metrics(true);
    ImGui::TableNextColumn();
    canvas();
    ImGui::EndTable();
  } else {
    if (ImGui::BeginCombo("##monitor_metrics", Tr("Choose metrics"))) {
      choose_metrics(false);
      ImGui::EndCombo();
    }
    controller::Track("monitor_metrics");
    if (show_canvas) {
      canvas();
    } else {
      editor->card_focus = false;
    }
  }
  // The card list also remains selectable if a large logical grid makes
  // canvas targets physically too small. It is not another data source.
  if (ImGui::BeginCombo("##monitor_selected", Tr("Select card"))) {
    for (const auto& card : layout.cards) {
      ImGui::PushID(std::to_string(card.id).c_str());
      const auto* spec = instruments::Find(card.metric);
      const char* name = card.display_name ? card.display_name->c_str() : spec ? data.Label(spec->id) : card.metric.c_str();
      if (ImGui::Selectable(name, editor->selected == card.id) && editor->mode == EditMode::NONE) {
        editor->selected = card.id;
      }
      controller::Track("monitor_select_card", static_cast<unsigned>(card.id) ^ static_cast<unsigned>(card.id >> 32));
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  controller::Track("monitor_select");
  if (ImGui::IsItemFocused() && editor->selected != 0) editor->card_focus = true;
  if (auto* card = Find(&layout, editor->selected)) {
    ImGui::PushID(std::to_string(card->id).c_str());
    const auto id = card->id;
    std::string name = card->display_name.value_or("");
    std::vector<char> label((std::max)(name.size() + 1, size_t(1024)), '\0');
    std::copy(name.begin(), name.end(), label.begin());
    const char* default_label = instruments::Find(card->metric) ? data.Label(instruments::Find(card->metric)->id) : card->metric.c_str();
    if (text_input::Draw("##monitor_card_name", label.data(), label.size(), false, {}, Tr("Card name"), default_label)) {
      if (label[0] == '\0') card->display_name.reset();
      else card->display_name = std::string(label.data());
      ++editor->revision;
    }
    controller::Track("monitor_card_name");
    if (Checkbox(Tr("Hide card name"), &card->hide_name)) ++editor->revision;
    if (ActionButton(Tr("Reset card name"), "monitor_reset_name")) {
      card->ResetLabel();
      ++editor->revision;
    }
    Rect rect = card->rect;
    const auto integer = [&](const char* key, const char* caption, int* value) {
      ImGui::TextWrapped("%s", Tr(caption));
      ImGui::SetNextItemWidth(-1.f);
      const bool changed = ImGui::InputInt(key, value);
      controller::Track(key, 0, true, true);
      return changed;
    };
    bool changed = integer("##monitor_col", "Column", &rect.col);
    changed |= integer("##monitor_row", "Row", &rect.row);
    changed |= integer("##monitor_width", "Width", &rect.width);
    changed |= integer("##monitor_height", "Height", &rect.height);
    if (changed && editor->mode == EditMode::NONE && rect.Positive() && Place(&layout, id, rect, true)) {
      ++editor->revision;
    }
    if (editor->mode != EditMode::NONE) {
      if (editor->invalid) ImGui::TextWrapped("%s", Tr("No room for this placement."));
      if (ActionButton(Tr("Confirm"), "monitor_commit")) editor->Commit();
      if (ActionButton(Tr("Cancel"), "monitor_cancel")) editor->Cancel();
      if (ActionButton(Tr("Expand grid"), "monitor_expand") && editor->Propose(editor->target, true)) editor->Commit();
    } else {
      if (ActionButton(Tr("Move"), "monitor_move")) editor->Begin(EditMode::MOVE);
      if (ActionButton(Tr("Resize"), "monitor_resize")) editor->Begin(EditMode::RESIZE);
      if (ActionButton(Tr("Remove"), "monitor_remove")) {
        Remove(&editor->draft, id);
        editor->selected = 0;
        ++editor->revision;
      }
    }
    ImGui::PopID();
  }
}

}  // namespace renodx::addons::dlss5::ui::monitor_layout