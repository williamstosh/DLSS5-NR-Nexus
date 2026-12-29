/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "ui/monitor_layout_editor.hpp"

template <typename Check>
void RunMonitorLayoutEditorCases(const Check& check) {
  namespace ml = renodx::addons::dlss5::ui::monitor_layout;
  namespace controller = renodx::addons::dlss5::ui::controller;
  namespace instruments = renodx::addons::dlss5::ui::instruments;
  ml::Editor editor;
  editor.Start(ml::MakeLayout("editor", "Test", {"fps", "fg_multiplier", "pcl"}));
  editor.selected = editor.draft.layout.cards.front().id;
  editor.card_focus = true;
  const auto initial = ml::Encode(editor.draft.layout);
  const auto sample = [](uint32_t buttons) { return controller::Sample{.connected = true, .buttons = buttons}; };
  const auto moved = ml::HandleController(&editor, sample(XINPUT_GAMEPAD_Y), XINPUT_GAMEPAD_Y, true, false, 100);
  check(editor.mode == ml::EditMode::MOVE && moved.consumed == XINPUT_GAMEPAD_Y && moved.block_native_stick,
        "Y begins a local card move and owns navigation until completion");
  ml::HandleController(&editor, sample(XINPUT_GAMEPAD_DPAD_RIGHT), XINPUT_GAMEPAD_DPAD_RIGHT, true, false, 200);
  check(editor.preview && editor.target.col == 1 && ml::Encode(editor.draft.layout) == initial,
        "controller direction changes only transient preview");
  const auto back = controller::BackButton();
  auto cancelled = ml::HandleController(&editor, sample(back), back, true, false, 300);
  check(editor.mode == ml::EditMode::NONE && (cancelled.consumed & back) && ml::Encode(editor.draft.layout) == initial,
        "effective back cancels local move without changing draft");
  ml::HandleController(&editor, sample(XINPUT_GAMEPAD_X), XINPUT_GAMEPAD_X, true, false, 400);
  ml::HandleController(&editor, sample(XINPUT_GAMEPAD_DPAD_DOWN), XINPUT_GAMEPAD_DPAD_DOWN, true, false, 500);
  const auto confirm = controller::ConfirmButton();
  auto accepted = ml::HandleController(&editor, sample(confirm), confirm, true, false, 600);
  check(editor.mode == ml::EditMode::NONE && (accepted.consumed & confirm)
            && ml::Find(editor.draft.layout, editor.selected)->rect.height == 2,
        "effective confirm applies current resize and releases local mode");
  editor.card_focus = false;
  ml::HandleController(&editor, sample(XINPUT_GAMEPAD_X), XINPUT_GAMEPAD_X, true, false, 700);
  check(editor.mode == ml::EditMode::NONE, "X outside card context retains ordinary menu meaning");
  auto unowned = ml::HandleController(&editor, sample(back), back, false, false, 800);
  check(!unowned.cancel_editor && unowned.consumed == 0, "unowned editor does not take menu/game input");
  auto typing = ml::HandleController(&editor, sample(back), back, true, true, 900);
  check(!typing.cancel_editor, "existing text widget owns its own Back");
  auto close = ml::HandleController(&editor, sample(back), back, true, false, 1000);
  check(close.cancel_editor && close.consumed == back, "editor-level Back returns once");

  ml::Grid grid;
  auto empty = ml::MakeLayout("empty", "Empty", {});
  instruments::Snapshot data;
  ImGui::NewFrame();
  ImGui::SetNextWindowPos({0.f, 0.f});
  ImGui::SetNextWindowSize({300.f, 700.f});
  ImGui::Begin("monitor model fixture", nullptr, ImGuiWindowFlags_NoSavedSettings);
  ml::DrawGrid(editor.draft.layout, data, &grid, editor.revision, 260.f, 250.f);
  check(grid.width == 260.f && grid.height <= 250.f && !grid.cards.empty(),
        "passive grid uses bounded physical geometry and actual card list");
  grid.Prepare(empty, editor.revision, 260.f, 250.f, false);
  check(grid.cards.empty(), "switching to a different layout identity refreshes passive cache");
  ImGui::End();
  ImGui::Render();
}