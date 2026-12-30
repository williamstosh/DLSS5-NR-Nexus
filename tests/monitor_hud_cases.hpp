/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "ui/runtime_monitor.hpp"

// Call between frames in the existing real-ImGui fixture, with fonts initialized.
// This function advances frames and owns neither creation nor destruction of the context.
template <typename Check>
void RunMonitorHudCases(const Check& check) {
  namespace ui = renodx::addons::dlss5::ui;
  auto& io = ImGui::GetIO();
  auto& context = *ImGui::GetCurrentContext();
  const auto original_display = io.DisplaySize;
  const auto original_config = io.ConfigFlags;
  const float original_font = ImGui::GetStyle().FontSizeBase;
  const auto original_theme = ui::CurrentThemeId();
  const int original_language = ui::CurrentLanguage();
  ui::SelectLanguage(0);
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  io.AddMousePosEvent(-100.f, -100.f);

  ui::MonitorInputs inputs;
  inputs.card.title = "Neural Rendering is on";
  inputs.current_conclusion = "Confirmed source frames";
  inputs.recent = {.available = true, .ready = true, .eligible = 60, .injected = 60,
                   .last_sample_ns = 1'000'000'000LL};
  inputs.now_ns = 1'500'000'000LL;
  inputs.gpu_scope = "Completed submission";
  inputs.current_limit = "Synthetic evidence only";
  inputs.summary = {.resolution = "2560x1440 -> 3840x2160", .stage = "Render", .gpu = "4.8ms"};
  inputs.summary.fps = "153";
  inputs.summary.fg = "3×";
  namespace meter = ui::instruments;
  namespace pm = renodx::addons::dlss5::presentmon;
  pm::Metrics observed{.attributed=true,.fresh=true,.hardware_only=true};
  observed.fps=153.;observed.latest_complete_multiplier=3;observed.pcl_ms=42.1;
  observed.one_percent_low=110.;observed.interval_p99_ms=8.7;
  pm::hardware::Sample power{.revision=1,.luid=1,.qpc=100,.begin_qpc=10,
      .milliwatts=315000,.state=pm::hardware::State::CURRENT,
      .provider=pm::hardware::Provider::NVML,.scope=pm::hardware::Scope::BOARD};
  inputs.instruments.Update(observed,power);
  check(inputs.instruments.Read(meter::Id::BOARD_POWER).value==315. &&
        inputs.instruments.Read(meter::Id::P99).value==8.7 &&
        inputs.instruments.Read(meter::Id::LOW).value==110.,
        "the shared meter keeps real board power, P99 and 1-percent low in distinct unit contracts");
  auto absent=observed;
  absent.hardware_only=false;absent.latest_complete_multiplier.reset();absent.effective_multiplier=1.5;
  auto rejected=power;rejected.scope=pm::hardware::Scope::CHIP;
  meter::Snapshot test;
  test.Update(absent,rejected);
  check(test.os_rate&&test.Read(meter::Id::FG).value==1.5&&!test.Read(meter::Id::BOARD_POWER).value,
        "OS timing and measured average multiplier remain distinct; chip power is not board power");
  absent.ambiguous=true;power.milliwatts=0;
  test.Update(absent,power);
  check(!test.Read(meter::Id::FPS).value&&test.Read(meter::Id::BOARD_POWER).value==0.,
        "a real API success zero is not a missing power reading; ambiguous timing remains absent");
  for (auto& pass : inputs.passes) {
    pass = {.requested_stage = "Render", .effective_stage = "Render",
            .execution_proof = "Completed submission", .requested_model = "Transformer",
            .created_model_request = "Transformer", .requested_size = "67%",
            .actual_size = "2560x1440", .gpu_cost = "1.2 ms", .gpu_state = ui::MonitorGpuState::CURRENT,
            .execution_confirmed = true};
  }
  ui::MonitorState state{.open = true};
  bool interactive = false;
  bool parent = false;
  const ui::MonitorGeometry* saved_geometry = nullptr;
  ImGuiWindow* window = nullptr;
  std::string output;
  const auto same_geometry = [](const ui::MonitorGeometry& first, const ui::MonitorGeometry& second) {
    return first.position.x == second.position.x && first.position.y == second.position.y
        && first.size.x == second.size.x && first.size.y == second.size.y
        && first.ui_scale == second.ui_scale && first.valid == second.valid;
  };
  const auto frame = [&] {
    ImGui::NewFrame();
    if (parent) {
      ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
      ImGui::SetNextWindowSize(io.DisplaySize);
      ImGui::Begin("monitor HUD parent", nullptr, ImGuiWindowFlags_NoSavedSettings);
      ImGui::SetWindowFocus();
    }
    const auto* focus = context.NavWindow;
    const ImGuiID active_id = context.ActiveId;
    const float before_y = ImGui::GetCursorPosY();
    ImGui::LogToBuffer();
    const auto actions = ui::DrawRuntimeMonitor(inputs, &state, saved_geometry, interactive, true);
    output = context.LogBuffer.c_str();
    ImGui::LogFinish();
    check(ImGui::GetCursorPosY() == before_y, "independent HUD consumes no parent layout even on a narrow screen");
    if (!interactive) {
      check(context.NavWindow == focus && context.ActiveId == active_id,
            "passive HUD leaves the current focus and active item unchanged");
      check(!actions.open_diagnostics && !actions.settings_changed, "passive HUD produces no interactive actions");
    }
    window = ImGui::FindWindowByName("###nr_runtime_monitor");
    if (parent) ImGui::End();
    ImGui::Render();
    check(ui::style_depth == 0, "HUD restores all theme scopes");
    return actions;
  };

  // Fresh state intentionally reuses the same ImGui window ID: state, not old
  // window contents, determines the first size (including a new settings session).
  for (const auto& theme : ui::kThemes) {
    ui::SetTheme(theme.id);
    for (float scale : {1.f, 1.5f, 2.f}) {
      ImGui::GetStyle().FontSizeBase = 13.f * scale;
      for (const ImVec2 display : {ImVec2(2400.f, 1400.f), ImVec2(700.f, 900.f), ImVec2(260.f, 180.f)}) {
        io.DisplaySize = ImVec2(display.x * scale, display.y * scale);
        parent = display.x == 700.f;
        for (bool detailed : {false, true}) {
          float previous_height = 0.f;
          for (unsigned count = 1; count <= 4; ++count) {
            inputs.pass_count = count;
            state = {.open = true, .detailed = detailed};
            const auto initial = frame();
            frame();
            check(initial.geometry_changed, "first independent geometry is returned for persistence");
            check(window != nullptr && window->Active && !window->HasCloseButton,
                  "passive HUD is an independent window without a close control");
            const ImGuiWindowFlags required = ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing
                | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar
                | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus;
            check((window->Flags & required) == required
                      && (window->Flags & (ImGuiWindowFlags_Modal | ImGuiWindowFlags_AlwaysAutoResize)) == 0,
                  "passive flags prohibit mouse, navigation, focus on appearance, movement, resizing and auto-size");
            check(state.geometry.valid && state.geometry.position.x >= 0.f && state.geometry.position.y >= 0.f
                      && state.geometry.position.x + state.geometry.size.x <= io.DisplaySize.x + 1.f
                      && state.geometry.position.y + state.geometry.size.y <= io.DisplaySize.y + 1.f,
                  "one through four passes fit wide, narrow and tiny displays at every tested DPI");
            check(state.geometry.size.x == (std::min)((detailed ? 620.f : 480.f) * scale, io.DisplaySize.x)
                      && state.geometry.size.y >= previous_height,
                  "first size respects mode, pass count and available screen space");
            previous_height = state.geometry.size.y;
            if (display.x == 2400.f) {
              check(window->ScrollMax.y <= 1.f && window->InnerRect.Max.y - window->DC.CursorMaxPos.y <= 32.f * scale,
                    "first height fits actual content without reserving blank detail rows");
            }
            check(output.find("Confirmed source frames") != std::string::npos
                      && output.find("Execution chain") != std::string::npos,
                  "both modes preserve the existing conclusion and stage evidence");
            check(output.find("Created model request") == std::string::npos
                      && output.find("Eligible / injected / gaps") == std::string::npos,
                  "neither passive dashboard submits raw tables or counters");
            check(output.find("FPS") != std::string::npos
                      && output.find("153") != std::string::npos && output.find("3×") != std::string::npos
                      && output.find("4.8ms") != std::string::npos && output.find("67%") != std::string::npos
                      && output.find("2560x1440") != std::string::npos,
                  "dashboard consumes formatted metrics, configured ratio and observed size");
            for (unsigned pass = 0; pass < count; ++pass) {
              check(output.find("P" + std::to_string(pass + 1)) != std::string::npos,
                    "both dashboards retain every vertical pass node");
            }
            if (!detailed && display.x != 260.f) {
              check(window->ContentSize.y <= window->InnerRect.GetHeight() + 1.f,
                    "first compact geometry fits its evidence without gameplay scrolling");
            }
            check(output.find("Open Diagnostics") == std::string::npos
                      && output.find("Close monitor") == std::string::npos
                      && output.find("Lock position and size") == std::string::npos
                      && output.find("Detailed monitor") == std::string::npos,
                  "passive mode submits no interactive controls");
            const auto geometry = state.geometry;
            inputs.current_conclusion.assign(1000, 'W');
            const auto changed_text = frame();
            check(same_geometry(geometry, state.geometry) && !changed_text.geometry_changed,
                  "changing runtime text never resizes or moves the HUD");
            inputs.current_conclusion = "Confirmed source frames";
          }
        }
      }
    }
  }

  parent = false;
  io.DisplaySize = ImVec2(2400.f, 1400.f);
  ImGui::GetStyle().FontSizeBase = 13.f;
  inputs.pass_count = 4;
  for (const int language : {0, ui::kLanguageCount - 2}) {
    ui::SelectLanguage(language);
    for (const auto [width, expected] : {std::pair{330.f, 1}, std::pair{600.f, 2}, std::pair{1200.f, 3}}) {
      state = {.open = true, .pin = false,
               .geometry = {.position = ImVec2(0.f, 0.f), .size = ImVec2(width, 700.f),
                            .ui_scale = 1.f, .valid = true},
               .detailed = false};
      ImGui::SetWindowSize("###nr_runtime_monitor", ImVec2(width, 700.f), ImGuiCond_Always);
      frame(); frame();
      const auto* table = context.Tables.GetByKey(window->GetID("monitor_passes"));
      check(table != nullptr && table->ColumnsCount == expected,
            "actual ImGui pass table adapts to narrow, medium and wide saved geometry");
    }
  }
  ui::SelectLanguage(0);
  state = {.open = true, .detailed = false};
  check(!ui::MonitorState{}.detailed, "compact dashboard fixture initializes without detail");
  frame();
  check(output.find("Open the menu to edit the monitor.") == std::string::npos
            && output.find("F11") == std::string::npos && output.find("Home") == std::string::npos,
        "passive HUD contains no persistent edit instructions");
  inputs.summary.fg = "4x";
  using renodx::addons::dlss5::temporal_backend::PacingOwner;
  for (const int language : {0, ui::kLanguageCount - 2}) {
    ui::SelectLanguage(language);
    const float width = window->Size.x;
    for (const auto owner : {PacingOwner::NVIDIA_DRIVER, PacingOwner::INTEL_SDK, PacingOwner::NEXUS,
                             PacingOwner::STREAMLINE}) {
      inputs.summary.pacing = ui::Tr(ui::XeFGPacingOwnerLabel(owner));
      frame();
      check(output.find("4×") != std::string::npos && output.find(inputs.summary.pacing) != std::string::npos,
            "monitor renders the active pacing path and confirmed multiplier");
      check(window->Size.x == width, "the pacing owner does not resize the dashboard");
    }
  }
  ui::SelectLanguage(0);
  inputs.summary.pacing.clear();
  inputs.summary.fps.clear();
  inputs.summary.fg.clear();
  frame();
  check(output.find("153") == std::string::npos && output.find("3×") == std::string::npos
            && output.find("—") != std::string::npos,
        "missing formatted FPS and FG remain unavailable without derived metrics");
  inputs.passes[0].effective_stage = "Upscaled";
  inputs.passes[0].stage_reason = "RR fallback requires Upscaled";
  inputs.passes[0].execution_confirmed = false;
  inputs.passes[0].created_model_request = "CNN";
  frame();
  const auto adjustment = output.find("Stage adjusted");
  check(adjustment != std::string::npos && output.find("Stage adjusted", adjustment + 1) == std::string::npos
            && output.find("RR fallback requires Upscaled") != std::string::npos
            && output.find("Model request adjusted") == std::string::npos
            && output.find("CNN") == std::string::npos && output.find("Pending confirmation") != std::string::npos,
        "compact monitor keeps model adjustment details out of the persistent rows");
  inputs.passes[0].effective_stage = "Render";
  inputs.passes[0].stage_reason.clear();
  inputs.passes[0].created_model_request = "Transformer";
  inputs.passes[0].execution_confirmed = true;
  inputs.summary.fps = "153";
  inputs.summary.fg = "3×";
  inputs.passes[0].gpu_cost = "CURRENT_GPU_COST";
  inputs.passes[1].gpu_state = ui::MonitorGpuState::STALE;
  inputs.passes[1].gpu_cost = "STALE_GPU_MUST_NOT_BE_CURRENT";
  inputs.passes[2].gpu_state = ui::MonitorGpuState::UNAVAILABLE;
  inputs.passes[2].gpu_cost = "UNAVAILABLE_GPU_MUST_NOT_BE_CURRENT";
  state.detailed = true;
  frame();
  frame();
  check(output.find("Dimensions") == std::string::npos
            && output.find("A created model request does not prove") == std::string::npos
            && output.find("Measurement scope") == std::string::npos,
        "ordinary detailed view keeps per-pass data without global dimensions or repeated developer notes");
  check(output.find("CURRENT_GPU_COST") != std::string::npos
            && output.find("Stale GPU sample") != std::string::npos
            && output.find("Pending confirmation") != std::string::npos
            && output.find("STALE_GPU_MUST_NOT_BE_CURRENT") == std::string::npos
            && output.find("UNAVAILABLE_GPU_MUST_NOT_BE_CURRENT") == std::string::npos,
        "detailed pass costs distinguish current, stale and missing evidence");
  const auto compact_geometry = state.geometry;
  inputs.pass_count = 1;
  check(!frame().geometry_changed && same_geometry(compact_geometry, state.geometry),
        "later pass-count changes do not auto-size established geometry");
  inputs.pass_count = 4;
  state.detailed = false;
  frame();
  check(state.geometry.size.y < compact_geometry.size.y
            && output.find("Created model request") == std::string::npos,
        "switching to compact automatically fits the actual content once");

  // Establish no foreground ImGui window, then move/click/type over the HUD.
  ImGui::SetWindowFocus(nullptr);
  io.AddMousePosEvent(window->Pos.x + 25.f, window->Pos.y + 25.f);
  frame();
  frame();
  io.AddMouseButtonEvent(0, true);
  io.AddKeyEvent(ImGuiKey_Tab, true);
  frame();
  check(!io.WantCaptureMouse && !io.WantCaptureKeyboard && !io.WantTextInput
            && context.ActiveId == 0 && context.NavWindow == nullptr,
        "passive HUD does not capture mouse, keyboard, text or navigation focus");
  io.AddMouseButtonEvent(0, false);
  io.AddKeyEvent(ImGuiKey_Tab, false);
  io.AddMousePosEvent(-100.f, -100.f);
  frame();

  interactive = true;
  state.detailed = false;
  frame();
  frame();
  check(window->HasCloseButton && (window->Flags & (ImGuiWindowFlags_NoMouseInputs
            | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) == 0
            && (window->Flags & (ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoNavFocus))
                == (ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoNavFocus),
        "editing restores mouse, title close, movement and resizing while keeping controller focus in Nexus settings");
  check(output.find("Details") != std::string::npos && output.find("Lock") != std::string::npos,
        "editing exposes mode and pin settings");
  const auto click_tool = [&](unsigned index) {
    const char* labels[] = {state.pin ? "Unlock" : "Lock", state.detailed ? "Compact" : "Details",
                            "Diagnostics", "Close", "Fit to content", "Trends", state.minimal ? "Compact" : "Minimal"};
    const char* ids[] = {"###monitor_pin", "###monitor_details", "###status_open_diagnostics", "###status_close",
                         "###monitor_fit", "###monitor_trends", "###monitor_minimal"};
    ImVec2 target = window->DC.CursorStartPos;
    {
      ui::StyleScope theme;
      ui::PushPanelTheme(theme);
      float previous_width = 0.f;
      for (unsigned item = 0; item <= index; ++item) {
        const float width = ImGui::CalcTextSize(labels[item]).x + ImGui::GetStyle().FramePadding.x * 2.f;
        if (item != 0) {
          const float next = target.x + previous_width + ImGui::GetStyle().ItemSpacing.x;
          if (next + width <= window->WorkRect.Max.x) {
            target.x = next;
          } else {
            target.x = window->DC.CursorStartPos.x;
            target.y += ImGui::GetFontSize() + ImGui::GetStyle().ItemSpacing.y;
          }
        }
        previous_width = width;
      }
    }
    io.AddMousePosEvent(target.x + 5.f, target.y + 5.f);
    frame();
    check(context.HoveredId == window->GetID(ids[index]), "toolbar uses its stable ID for hit testing");
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    const auto actions = frame();
    io.AddMousePosEvent(-100.f, -100.f);
    frame();
    return actions;
  };
  const auto mode_actions = click_tool(1);
  check(state.detailed && mode_actions.settings_changed, "details tool reports a persistable settings change");
  check(state.geometry.size.y > 0.f && window->ScrollMax.y <= 1.f,
        "interactive view switch automatically fits details without a second click");
  const auto pin_actions = click_tool(0);
  check(state.pin && pin_actions.settings_changed && pin_actions.geometry_changed
            && (window->Flags & (ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize))
                == (ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize),
        "pin tool reports settings changes and retains legacy geometry action");
  const auto unpin_actions = click_tool(0);
  check(!state.pin && unpin_actions.settings_changed
            && (window->Flags & (ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) == 0,
        "unpin restores movement and resizing");
  check(output.find("Eligible / injected / gaps") == std::string::npos
            && output.find("Execution proof") == std::string::npos,
        "editable detailed dashboard starts with raw evidence collapsed");
  window->StateStorage.SetInt(window->GetID("###monitor_raw_evidence"), 1);
  frame();
  check(output.find("Eligible / injected / gaps") != std::string::npos
            && output.find("Execution proof") != std::string::npos,
        "explicit raw disclosure preserves the original counters and six-column evidence");
  window->StateStorage.SetInt(window->GetID("###monitor_raw_evidence"), 0);
  ImGui::SetWindowSize(window->Name, ImVec2(320.f, 800.f));
  frame();
  check(click_tool(2).open_diagnostics, "narrow toolbar keeps the existing diagnostics action reachable");
  check(window->DC.CursorMaxPos.x <= window->InnerRect.Max.x + 1.f,
        "narrow toolbar and vertical nodes fit the available horizontal space");
  click_tool(3);
  check(!state.open, "narrow toolbar keeps the existing close action reachable");
  state.open = true;
  frame();
  const ImVec2 moved(1000.f, 90.f), resized(730.f, 580.f);
  ImGui::SetWindowPos(window->Name, moved);
  ImGui::SetWindowSize(window->Name, resized);
  check(frame().geometry_changed && state.geometry.position.x == moved.x
            && state.geometry.size.x == resized.x, "edited geometry is returned without overwriting it");
  interactive = false;
  const auto edited_geometry = state.geometry;
  ImGui::SetWindowCollapsed(window->Name, true);
  frame();
  frame();
  check(!window->Collapsed && state.geometry.size.x == edited_geometry.size.x
            && state.geometry.size.y < edited_geometry.size.y && !state.auto_fit,
        "returning to gameplay removes edit chrome while preserving manual width and height preference");
  state.open = false;
  frame();
  check(!window->Active, "hidden HUD submits no window");
  state = {.open = true, .pin = true, .detailed = false};
  saved_geometry = &edited_geometry;
  frame();
  check(same_geometry(edited_geometry, state.geometry), "saved geometry wins over first-size mode and pass heuristics");
  ImGui::GetStyle().FontSizeBase = 26.f;
  io.DisplaySize = ImVec2(1600.f, 900.f);
  const auto expected = ui::ClampMonitorGeometry(edited_geometry, ImVec2(0.f, 0.f), io.DisplaySize, 2.f);
  check(frame().geometry_changed && same_geometry(expected, state.geometry),
        "saved geometry uses the existing DPI and screen-boundary clamp");

  saved_geometry = nullptr;
  ImGui::GetStyle().FontSizeBase = 13.f;
  io.DisplaySize = ImVec2(2400.f, 1400.f);
  interactive = true;
  state = {.open = true, .geometry = {.size = ImVec2(800.f, 900.f), .valid = true},
           .apply_geometry = true, .anchor = 8, .offset = ImVec2(-20.f, -30.f)};
  frame();
  check(!state.apply_geometry && state.anchor == 8
            && state.geometry.position.x == 1580.f && state.geometry.position.y == 470.f,
        "active geometry application preserves the requested anchor and clears its one-shot flag");
  io.DisplaySize = ImVec2(2000.f, 1200.f);
  frame();
  check(state.anchor == 8 && state.geometry.position.x == 1180.f && state.geometry.position.y == 270.f,
        "display changes recompute anchored position without becoming manual dragging");
  ImGui::SetWindowPos(window->Name, ImVec2(900.f, 100.f));
  ImGui::SetWindowSize(window->Name, ImVec2(700.f, 800.f));
  const auto manual = frame();
  check(manual.geometry_changed && manual.settings_changed && state.anchor == -1
            && state.geometry.position.x == 900.f && state.geometry.size.x == 700.f,
        "manual movement and resizing detach an anchor and persist custom geometry");
  const auto fit = click_tool(4);
  check(fit.geometry_changed && !state.fit_content && state.geometry.size.y < 800.f,
        "Fit to content shrinks the current height once and clears the command");
  const auto fitted = state.geometry;
  inputs.current_conclusion.assign(500, 'W');
  frame();
  check(same_geometry(fitted, state.geometry), "later text changes never reapply Fit to content");
  inputs.current_conclusion = "Confirmed source frames";
  check(click_tool(5).settings_changed && state.trends && !state.detailed,
        "trends toggle combines with compact mode instead of replacing it");
  state.detailed = true;
  state.fit_content = true;
  frame();
  check(state.trends && state.detailed && !state.fit_content, "trends also combine with detailed mode");
  check(click_tool(6).settings_changed && state.minimal && !state.detailed && state.trends,
        "manual minimal mode preserves its independent trend preference");
  check(output.find("Execution chain") == std::string::npos
            && output.find("Transformer") == std::string::npos
            && output.find("Trends") != std::string::npos,
        "minimal trends show history controls but no execution chain");
  check(click_tool(5).settings_changed && !state.trends, "minimal trends can be turned off");
  interactive = false;
  frame(); frame();
  inputs.super_resolution = "Synthetic SR 67%";
  inputs.card.id = ui::CardId::kActive;
  inputs.card.tone = ui::CardTone::kGood;
  inputs.sr_state = ui::MonitorFeatureState::OFF;
  inputs.fg_state = ui::MonitorFeatureState::PENDING;
  frame();
  check(output.find("Synthetic SR 67%") == std::string::npos
            && output.find("Confirmed source frames") == std::string::npos
            && output.find("NR") != std::string::npos && output.find("SR") != std::string::npos
            && output.find("FG") != std::string::npos,
        "passive minimal replaces the long NR/SR descriptions with one NR/SR/FG status row");
  const auto feature_color = [&](ImVec4 tone) {
    const auto color = ui::ToU32(tone);
    return std::ranges::count_if(window->DrawList->VtxBuffer,
        [&](const auto& vertex) { return vertex.col == color; });
  };
  check(feature_color(ui::CurrentTheme().good)>10 && feature_color(ui::CurrentTheme().idle)>10,
        "confirmed active and explicitly off use distinct actual icon strokes");
  const auto calm_geometry=state.geometry;
  inputs.sr_state=ui::MonitorFeatureState::WARNING;
  inputs.fg_state=ui::MonitorFeatureState::FAILED;
  frame();
  check(feature_color(ui::CurrentTheme().warn)>10 && feature_color(ui::CurrentTheme().bad)>10
            && same_geometry(calm_geometry,state.geometry),
        "warning and failure draw their own vector shapes without changing monitor geometry");
  inputs.sr_state=ui::MonitorFeatureState::OFF;
  inputs.fg_state=ui::MonitorFeatureState::PENDING;
  frame();
  const auto minimal_height = state.geometry.size.y;
  const auto minimal_vertices = window->DrawList->VtxBuffer.Size;
  check(output.find("Confirmed source frames") == std::string::npos
            && output.find("153.0") != std::string::npos && output.find("×") != std::string::npos
            && output.find("315") != std::string::npos && output.find("8.7") != std::string::npos
            && output.find("GPU power") != std::string::npos && output.find("Execution chain") == std::string::npos,
        "passive minimal preserves status and actual metrics without any pass drawing");
  const auto before_outline_theme = ui::CurrentThemeId();
  const float before_outline_opacity = state.background_opacity;
  const auto has_outline = [&] {
    // The old contour generated black/white glyphs at 94% opacity.
    const auto black = ImGui::GetColorU32(ImVec4(0.f, 0.f, 0.f, .94f));
    const auto white = ImGui::GetColorU32(ImVec4(1.f, 1.f, 1.f, .94f));
    return std::ranges::any_of(window->DrawList->VtxBuffer, [&](const auto& vertex) {
      return vertex.col == black || vertex.col == white;
    });
  };
  for (const auto& theme : ui::kThemes) {
    ui::SetTheme(theme.id);
    state.background_opacity = 1.f;
    frame(); frame();
    const auto opaque_vertices = window->DrawList->VtxBuffer.Size;
    const auto opaque_geometry = state.geometry;
    check(!has_outline(), "opaque minimal has no extra outline geometry");
    state.background_opacity = 0.f;
    frame(); frame();
    check(!has_outline() && window->DrawList->VtxBuffer.Size <= opaque_vertices,
          "transparent passive minimal uses only the original crisp glyphs");
    const auto metric = output.find("153");
    check(metric != std::string::npos && output.find("153", metric + 3) == std::string::npos
              && same_geometry(opaque_geometry, state.geometry) && window->ScrollMax.y <= 1.f,
          "glyph contrast never duplicates the text item, resizes the HUD or clips its content");
  }
  ui::SetTheme(before_outline_theme);
  state.background_opacity = before_outline_opacity;
  frame();
  ui::AdvanceMonitorMode(&state);
  frame(); frame();
  check(!state.minimal && output.find("Execution chain") != std::string::npos
            && state.geometry.size.y > minimal_height && window->DrawList->VtxBuffer.Size > minimal_vertices,
        "F8 restores execution chain and minimal mode actually submits fewer vertices and fits lower");
  state.background_opacity = 0.f;
  frame();
  check(!has_outline(), "non-minimal transparent views keep their existing text rendering");
  interactive = true;
  frame(); frame();
  check(click_tool(6).settings_changed && state.minimal, "manual minimal entry works from compact");
  check(!has_outline(), "editable transparent minimal does not add passive HUD outlines");
  state.background_opacity = before_outline_opacity;
  check(click_tool(1).settings_changed && state.detailed && !state.minimal,
        "the details tool restores the execution chain directly from minimal");
  frame();
  check(output.find("Synthetic SR 67%") != std::string::npos,
        "the detail view retains the same actual SR status");
  inputs.super_resolution.clear();
  state.trends = true;
  state.fit_content = true;
  frame();

  auto history = std::make_unique<ui::MonitorHistory>();
  inputs.now_ns = 60'000'000'000LL;
  inputs.history = history.get();
  for (unsigned metric = 0; metric < static_cast<unsigned>(ui::MonitorMetric::COUNT); ++metric) {
    auto& series = history->series[metric];
    series.Add(inputs.now_ns - 200'000'000LL, 1.f);
    series.Add(inputs.now_ns - 180'000'000LL, 12.f);
    series.Add(inputs.now_ns - 150'000'000LL, 0.f, false);
    series.Add(inputs.now_ns - 100'000'000LL, 2.f, true, metric == 2);
  }
  inputs.summary.gpu_reference = true;
  interactive = false;
  for (const auto& theme : ui::kThemes) {
    ui::SetTheme(theme.id);
    for (float opacity : {0.f, .8f, 1.f}) {
      state.background_opacity = opacity;
      state.geometry.size = ImVec2(800.f, 1000.f);
      state.apply_geometry = true;
      for (int seconds : {10, 30, 60}) {
        state.history_seconds = seconds;
        for (unsigned metric = 0; metric < static_cast<unsigned>(ui::MonitorMetric::COUNT); ++metric) {
          state.trend_mask = 1u << metric;
          frame(); frame();
          const char* names[] = {"FPS", "Displayed Frame Time", "NR GPU", "Pass 1 GPU",
                                 "Pass 2 GPU", "Pass 3 GPU", "Pass 4 GPU", "1% LOW", "PCL"};
          check(output.find(names[metric]) != std::string::npos && state.trends
                    && (window->Flags & ImGuiWindowFlags_NoInputs) == ImGuiWindowFlags_NoInputs,
                "every metric supports independent 10/30/60 second passive trends at each background opacity");
          bool text_opaque = false, curve_opaque = false, background_present = false;
          // Monitor text stays white in every theme; the selected trend keeps its own theme colour.
          const ImU32 text_color = ImGui::ColorConvertFloat4ToU32(ui::kMonitorValueInk);
          const ImVec4 curve_colors[] = {theme.accent, theme.good, theme.accent, theme.good, theme.warn,
                                        theme.text_primary, theme.text_secondary, theme.warn, theme.accent};
          const ImU32 curve_color = ImGui::ColorConvertFloat4ToU32(curve_colors[metric]);
          ImVec4 background = ui::CurrentTheme().bg_card;
          background.w = opacity;
          const ImU32 background_color = ImGui::ColorConvertFloat4ToU32(background);
          for (const auto& vertex : window->DrawList->VtxBuffer) {
            text_opaque |= vertex.col == text_color;
            curve_opaque |= vertex.col == curve_color;
            background_present |= opacity > 0.f && vertex.col == background_color;
          }
          check(text_opaque && curve_opaque && (opacity == 0.f || background_present),
                "window opacity is exact, including opaque 100 percent, while text and accent alpha remain unchanged");
          check(output.find("Execution chain") < output.find("Trends")
                    && output.find("P4") < output.find("Trends"),
                "passive HUD draws every pass summary before the optional trend section");
        }
      }
    }
  }
  check(output.find("~ " + inputs.summary.gpu) == std::string::npos,
        "compact GPU totals keep reference explanations in the tooltip");
  check(history->series[0].At(0).low == 1.f && history->series[0].At(0).high == 12.f
            && !history->series[0].At(1).valid && history->series[0].count == 3,
        "drawing consumes true bucket peaks and explicit gaps without modifying history");
  state.trend_mask = 0x7f;
  for (bool edit : {false, true}) {
    interactive = edit;
    for (unsigned count = 0; count <= 4; ++count) {
      inputs.pass_count = count;
      frame();
      for (unsigned pass = 1; pass <= 4; ++pass) {
        const std::string label = "Pass " + std::to_string(pass) + " GPU";
        check((output.find(label) != std::string::npos) == (pass <= count),
              "trend checkboxes and GPU plot legends include only configured passes");
      }
      check(state.trend_mask == 0x7f, "hiding absent pass curves preserves their saved mask bits");
    }
  }
  window->StateStorage.SetInt(window->GetID("###monitor_raw_evidence"), 1);
  frame();
  const auto chain_at = output.find("Execution chain");
  const auto trends_at = output.find("Trends", chain_at);
  check(chain_at < trends_at && trends_at < output.find("Raw evidence"),
        "editable HUD orders pass summaries, optional trends and raw evidence disclosure");
  window->StateStorage.SetInt(window->GetID("###monitor_raw_evidence"), 0);
  interactive = false;
  state.trend_mask = 0;
  frame();
  check(output.find("Displayed Frame Time") == std::string::npos
            && output.find("Pass 4 GPU") == std::string::npos,
        "disabling all trend metrics leaves no empty plots");
  inputs.current_limit = "Synthetic exception reason";
  inputs.gpu_notice = "Synthetic missing GPU timing group: Render";
  for (bool detailed : {false, true}) {
    state.detailed = detailed;
    for (bool trends : {false, true}) {
      state.trends = trends;
      state.trend_mask = 0x7f;
      frame();
      const auto limit_at = output.find(inputs.current_limit);
      const auto notice_at = output.find(inputs.gpu_notice);
      const auto section_at = output.find(trends ? "Trends" : "P4");
      check(limit_at != std::string::npos && notice_at != std::string::npos
                && section_at < limit_at && limit_at < notice_at,
            "passive compact and detailed HUDs show exception reasons and missing GPU groups after summaries and trends");
    }
  }
  interactive = true;
  window->StateStorage.SetInt(window->GetID("###monitor_raw_evidence"), 1);
  frame();
  check(output.find(inputs.gpu_notice) < output.find("Raw evidence")
            && output.find(inputs.current_limit, output.find(inputs.current_limit) + 1) == std::string::npos,
        "footer notices precede raw evidence without repeating the current limitation inside it");
  window->StateStorage.SetInt(window->GetID("###monitor_raw_evidence"), 0);
  interactive = false;
  inputs.current_limit.clear();
  inputs.gpu_notice.clear();
  frame();
  check(output.find("Synthetic exception reason") == std::string::npos
            && output.find("Synthetic missing GPU timing group") == std::string::npos,
        "empty exception and GPU notices add no default footer text");
  inputs.history = nullptr;
  inputs.summary.gpu_reference = false;
  for (const auto& theme : ui::kThemes) {
    ui::SetTheme(theme.id);
    for (int view = 0; view < 5; ++view) {
      state = {.open = true, .detailed = view == 1, .minimal = view >= 3, .trends = view == 2 || view == 4};
      for (bool edit : {true, false, true, false}) {
        interactive = edit;
        frame(); frame(); frame();
        check(window->ScrollMax.y <= 1.f
                  && window->InnerRect.Max.y - window->DC.CursorMaxPos.y <= 32.f,
              "each view fits actual edit and gameplay content across repeated Home transitions");
        const auto geometry = state.geometry;
        const auto stable = frame();
        check(!stable.geometry_changed && same_geometry(geometry, state.geometry),
              "settled layout never re-fits or queues periodic geometry writes");
      }
    }
  }
  interactive = true;
  inputs.hotkey = "F8";
  frame();
  check(output.find("F8") != std::string::npos && output.find("F11") == std::string::npos,
        "interactive title displays the current shortcut");
  inputs.hotkey.clear();
  frame();
  check(output.find("F8") == std::string::npos && output.find("F11") == std::string::npos,
        "unavailable shortcut leaves no stale binding in the window title");

  state.open = false;
  frame();
  io.DisplaySize = original_display;
  io.ConfigFlags = original_config;
  ImGui::GetStyle().FontSizeBase = original_font;
  ui::SetTheme(original_theme);
  ui::SelectLanguage(original_language);
  check(ImGui::GetCurrentContext() == &context && !context.WithinFrameScope,
        "HUD cases return the caller's existing context between frames");
}

// A focused executable may compile this header as C++ with this define. The
// normal fixture simply includes the header and calls RunMonitorHudCases(check).
#ifdef NR_NEXUS_MONITOR_HUD_TEST_MAIN

int main() {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(2400.f, 1400.f);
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
      std::printf("FAIL: %s\n", message);
    }
  };
  RunMonitorHudCases(check);
  std::printf("monitor HUD checks=%u failures=%u\n", checks, failures);
  ImGui::DestroyContext();
  return failures == 0 ? 0 : 1;
}
#endif
