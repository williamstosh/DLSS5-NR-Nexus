/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Included after the production menu's frame, click, fold and chain probes.
{
  namespace profile = runtime::profile_ui;
  std::vector<std::pair<const runtime::Setting*, float>> saved_settings;
  for (const auto group : runtime::kSettingSections) {
    for (const auto* setting : group) saved_settings.emplace_back(setting, setting->Get());
  }
  const auto saved_folds = ui::fold_scopes;
  const auto saved_width = panel_width;
  const auto saved_height = panel_height;
  const auto saved_font = font_size;
  const auto saved_display = io.DisplaySize;
  const auto saved_page = runtime::ui_menu_page;
  const auto saved_pass = runtime::ui_selected_pass;
  const auto saved_language = runtime::ui_language_choice.load();
  const auto saved_active = profile::active;
  profile::active = -1;
  runtime::ui_language_choice = 1;
  runtime::ui_menu_page = static_cast<int>(ui::menu_navigation::Page::NEURAL_RENDERING);
  runtime::ui_selected_pass = 0;
  runtime::hook_point = runtime::kHookRender;
  runtime::stack_passes = 4;
  runtime::preset = 1;
  runtime::nr_follow_input_res = false;
  runtime::nr_resolution_scale = .67f;
  runtime::look_mode = false;
  runtime::kLookResult[0].accumulation_mode.Store(1.f);
  panel_height = 900.f;
  font_size = 18.f;
  for (unsigned pass = 0; pass < 3; ++pass) {
    runtime::pass_stage[pass] = 0;
    runtime::pass_preset[pass] = 0;
    runtime::pass_resolution_mode[pass] = 0;
    runtime::pass_follow[pass] = false;
    runtime::pass_look_result[pass].follow = false;
    runtime::pass_look_result[pass].mode = false;
  }
  const auto text_item = [&](const char* label) {
    for (const auto& text : rendered_text) {
      if (text.text == ui::Tr(label)) return text;
    }
    throw std::runtime_error(std::string("r7 missing production text: ") + label);
  };
  const auto settings_window = [&]() {
    for (auto* window : ImGui::GetCurrentContext()->Windows) {
      if (window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr
          && std::strstr(window->Name, "/gpu_comparison_") == nullptr) return window;
    }
    throw std::runtime_error("r7 production settings scroller missing");
  };
  const auto result_scope = [&]() -> const ui::FoldScope& {
    return ui::fold_scopes[8 + runtime::ui_selected_pass];
  };
  const auto result_fold = [&](const char* key) {
    const auto& scope = result_scope();
    const auto shared = scope.shared.find(key);
    check(shared != scope.shared.end() && shared->second.widget != 0,
          "r7 real result fold registers its stable key in the selected pass scope");
    const auto widget = shared->second.widget;
    const auto node = scope.nodes.find(widget);
    check(node != scope.nodes.end() && node->second.seen && node->second.epoch == scope.epoch
              && shared->second.epoch == scope.epoch,
          "r7 actual result fold consumes the selected pass command");
    // The stable key resolves to the real widget ID even when the translated
    // header is clipped. The widget and shared host-transfer receipt must agree.
    const bool actual = settings_window()->StateStorage.GetInt(widget, 0) != 0;
    check(actual == shared->second.open, "r7 actual result fold agrees with its shared disclosure state");
    return actual;
  };
  runtime::edit_reuse_enabled = false;
  runtime::nr_adaptive_enabled = false;
  panel_width = 600.f;
  frame(); frame();
  const auto before_reuse = profile::Snapshot();
  const auto reuse_writes = configuration_writes;
  const auto reuse_history = runtime::history_reset_epoch.load();
  const auto reuse_restore_epoch = runtime::present_restore_configuration.epoch;
  // The ID survives clipping and stacked labels; click scrolls it into view.
  const auto reuse_scope = ImHashStr("NREditReuse", 0, ImHashStr("##quality_columns", 0, settings_window()->ID));
  const auto reuse_id = ImHashStr("##value", 0, reuse_scope);
  check(items.contains(reuse_id), "x2 request switch is registered in the production quality table");
  const Item initial_reuse_switch = items.at(reuse_id);
  float reuse_label_y = -1.f;
  for (const auto& text : rendered_text) {
    if (text.text == ui::text::kEditReuse || (text.text.ends_with("...")
        && std::string_view(ui::text::kEditReuse).starts_with(std::string_view(text.text).substr(0, text.text.size() - 3)))) {
      reuse_label_y = text.rect.GetCenter().y;
    }
  }
  std::printf("x2 locator id=%08x item_label='%s' label_y=%.1f switch_y=%.1f clip=%.1f..%.1f scroll=%.1f\n",
              reuse_id, initial_reuse_switch.label.c_str(), reuse_label_y, initial_reuse_switch.rect.GetCenter().y,
              initial_reuse_switch.window->InnerClipRect.Min.y, initial_reuse_switch.window->InnerClipRect.Max.y,
              initial_reuse_switch.window->Scroll.y);
  click(initial_reuse_switch);
  auto requested_reuse = before_reuse;
  requested_reuse["NREditReuse"] = true;
  check(profile::Snapshot() == requested_reuse && configuration_writes == reuse_writes + 1
            && runtime::history_reset_epoch.load() == reuse_history
            && runtime::present_restore_configuration.epoch == reuse_restore_epoch,
        "x2 switch saves only its request and preserves both history epochs");
  bool persisted_reuse = false;
  check(reshade::get_config_value(nullptr, runtime::kConfigSection, "NREditReuse", persisted_reuse)
            && persisted_reuse && has_text(ui::text::kEditReuseCompatibility)
            && has_text(ui::text::kEditReuseRequirements) && has_text(ui::text::kEditReuseFallback),
        "requested x2 exposes its production boundaries and persists a boolean setting");
  const Item reuse_switch = items.at(reuse_id);
  Item reuse_reset;
  for (const auto& [id, item] : items) {
    if (item.window == reuse_switch.window && item.label == ui::icons::kUndo
        && std::abs(item.rect.Min.y - reuse_switch.rect.Min.y) < 1.f) {
      reuse_reset = item;
      break;
    }
  }
  check(reuse_reset.id != 0, "x2 request has the ordinary per-row reset control");
  click(reuse_reset);
  persisted_reuse = true;
  check(profile::Snapshot() == before_reuse
            && configuration_writes == reuse_writes + 2
            && runtime::history_reset_epoch.load() == reuse_history
            && runtime::present_restore_configuration.epoch == reuse_restore_epoch
            && reshade::get_config_value(nullptr, runtime::kConfigSection, "NREditReuse", persisted_reuse)
            && !persisted_reuse && !has_text(ui::text::kEditReuseRequirements),
        "x2 row reset restores and saves Off while keeping the other quality settings");
  for (float width : {450.f, 600.f}) {
    panel_width = width;
    frame(); frame();
    click(find("collapse_all"));
    ImGui::SetScrollY(settings_window(), 0.f);
    frame(); frame();
    const auto core = text_item("Core quality");
    const auto processing = text_item("Processing & compatibility");
    const auto appearance = text_item("Appearance & result");
    check(core.rect.Max.y < processing.rect.Min.y && processing.rect.Max.y < appearance.rect.Min.y,
          "r7 quality has three ordered always-open groups instead of flat peer captions");
    const auto model = text_item("NR model");
    const auto strength = text_item(ui::text::kModelStrength);
    const auto resolution = text_item(ui::text::kResolution);
    check(model.rect.Min.y > core.rect.Max.y && model.rect.Max.y < processing.rect.Min.y
              && strength.rect.Min.y > core.rect.Max.y && strength.rect.Max.y < processing.rect.Min.y
              && resolution.rect.Min.y > core.rect.Max.y && resolution.rect.Max.y < processing.rect.Min.y,
          "r7 model, strength and working resolution belong to core quality");
    check(std::ranges::count_if(rendered_text, [](const auto& text) {
      return text.text == ui::Tr(ui::text::kResolution);
    }) == 1, "r7 working resolution has one label instead of a repeated section title");
    for (const char* label : {"Local tone", ui::text::kModelStructure, "Character / skin", "Character mask",
                              "Independent skin", "UI correction", "Adjust NR's look", ui::text::kResultStrength}) {
      check(text_item(label).rect.Min.y > appearance.rect.Max.y,
            "r7 common appearance and result controls remain available when parameter folds are closed");
    }
    const bool resolution_dropdown = open_resolution_choices();
    for (const char* id : {"nr_resolution_full", "nr_resolution_quality", "nr_resolution_balanced",
                           "nr_resolution_performance", "nr_resolution_follow"}) {
      check(find(id).id != 0, "r7 narrow quality retains all common resolution controls");
    }
    if (resolution_dropdown) {
      // In this mouse-only fixture ImGui keyboard navigation is disabled,
      // so Escape need not dismiss a combo. Click the empty left side of
      // the fixed controls row, rather than a stale/offscreen text rectangle.
      const auto expand = find("expand_all");
      const ImVec2 outside(expand.window->InnerRect.Min.x + 3.f, expand.rect.GetCenter().y);
      check(outside.x < expand.rect.Min.x, "r7 popup dismissal uses an empty part of the controls row");
      io.AddMousePosEvent(outside.x, outside.y);
      frame();
      io.AddMouseButtonEvent(0, true);
      frame();
      io.AddMouseButtonEvent(0, false);
      frame(); frame();
      check(!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel),
            "r7 real pointer click dismisses the resolution dropdown");
    }
    // The chain is now above this editor. Bring the actual resolution row into
    // the viewport instead of requiring an off-screen native slider label.
    auto* window = settings_window();
    const auto scale_row = text_item(ui::text::kResolution);
    ImGui::SetScrollY(window, window->Scroll.y + scale_row.rect.Min.y - window->InnerRect.Min.y);
    frame(); frame();
    check(find("##resolution_scale").id != 0, "r7 narrow NR editor retains the custom resolution slider");
    check(settings_window()->ScrollbarY && settings_window()->ScrollMax.y > 0.f,
          "r7 narrow common quality exposes a real vertical scroller");
    const auto unchanged = profile::Snapshot();
    const auto before_expand = result_scope().epoch;
    click(find("expand_all"));
    check(result_scope().epoch == before_expand + 1 && result_scope().target,
          "r7 real Expand button dispatches precisely one command after popup dismissal");
    check(result_fold("result_limits") && result_fold("result_temporal"),
          "r7 expand reaches result limits and temporal controls below all three quality groups");
    const auto before_collapse = result_scope().epoch;
    click(find("collapse_all"));
    check(result_scope().epoch == before_collapse + 1 && !result_scope().target,
          "r7 real Collapse button dispatches precisely one command");
    check(!result_fold("result_limits") && !result_fold("result_temporal")
              && profile::Snapshot() == unchanged,
          "r7 collapse changes disclosure state without changing quality settings");
    check(text_item("Core quality").rect.Min.y < text_item("Appearance & result").rect.Min.y,
          "r7 bulk collapse keeps quality hierarchy visible");
  }

  panel_width = 1000.f;
  panel_height = 1300.f;
  io.DisplaySize = ImVec2(1400.f, 1600.f);
  runtime::ui_menu_page = 1;
  for (unsigned pass = 0; pass < 4; ++pass) {
    ui::fold_scopes[8 + pass] = {};
    ui::fold_scopes[8 + pass].epoch = 10 + pass;
    ui::fold_scopes[8 + pass].target = pass % 2 == 0;
  }
  frame(); frame();
  const auto select_pass = [&](int pass) {
    ImGui::SetScrollY(settings_window(), 0.f);
    frame(); frame();
    const auto node = chain_nodes().at(pass);
    const auto source_pass = runtime::ui_selected_pass;
    const auto configuration = profile::Snapshot();
    const auto epoch = runtime::profile_commit_epoch.load();
    const auto writes = configuration_writes;
    const auto source_nodes = ui::fold_scopes[8 + source_pass].nodes;
    io.AddMousePosEvent(node.rect.GetCenter().x, node.rect.GetCenter().y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    // No settling frame: the releasing click must transfer fold ownership now.
    check(runtime::ui_selected_pass == pass, "r7 real chain click selects the requested pass in its release frame");
    const auto& destination = result_scope();
    check(destination.shared.contains("result_basic") &&
              destination.nodes.contains(destination.shared.at("result_basic").widget),
          "r7 newly selected editor registers folds in its own scope during the same frame");
    check(result_fold("result_basic") == destination.target,
          "r7 destination applies its pending fold command before drawing the selected editor");
    bool source_unchanged = ui::fold_scopes[8 + source_pass].nodes.size() == source_nodes.size();
    for (const auto& [id, state] : source_nodes) {
      const auto found = ui::fold_scopes[8 + source_pass].nodes.find(id);
      source_unchanged &= found != ui::fold_scopes[8 + source_pass].nodes.end()
          && found->second.epoch == state.epoch && found->second.seen == state.seen;
    }
    check(source_unchanged, "r7 pass switch does not register destination folds in the previous pass scope");
    check(profile::Snapshot() == configuration && runtime::profile_commit_epoch.load() == epoch
              && configuration_writes == writes,
          "r7 real pass navigation changes no configuration, commit epoch or persisted value");
    char heading[64];
    std::snprintf(heading, sizeof(heading), "Editing Pass %u", static_cast<unsigned>(pass + 1));
    const auto title = text_item(heading);
    const auto run = text_item(pass == 0 ? "Core quality" : "Run settings");
    const auto appearance = text_item(pass == 0 ? "Appearance & result" : "Appearance & inheritance");
    const auto result_count = std::size(runtime::kPassLookResultSettings) / 3;
    const bool result_changed = (pass == 0 ? runtime::AnyModified({runtime::kLookResultSettings})
        : runtime::AnyModified({runtime::SettingGroup(runtime::kPassLookResultSettings)
            .subspan((pass - 1) * result_count, result_count)}));
    const auto result = text_item(result_changed ? ui::text::kResultChanged : ui::text::kResultShaping);
    check(title.rect.Max.y < run.rect.Min.y && run.rect.Max.y < appearance.rect.Min.y
              && appearance.rect.Max.y < result.rect.Min.y,
          "r7 selected pass has a heading and three ordered always-open editor groups");
    check(!has_text(ui::text::kInput) && !has_text(ui::text::kOutput),
          "r7 configured chain does not repeat input and output captions");
  };
  for (int pass : {1, 2, 3, 0, 1}) select_pass(pass);
  click(find("expand_all"));
  check(result_fold("result_limits"), "r7 selected pass expand reaches result folds");
  click(find("collapse_all"));
  check(!result_fold("result_limits"), "r7 selected pass collapse reaches result folds");
  select_pass(2);
  check(result_fold("result_limits"), "r7 another pass retains its own expanded disclosure state");
  select_pass(1);
  check(!result_fold("result_limits"), "r7 returning to a pass retains its collapsed disclosure state");

  runtime::kModelSteering[1].local_tone.Store(.625f);
  runtime::kLookResult[1].halo.Store(.7f);
  runtime::kLookResult[1].accumulation_mode.Store(2.f);
  frame();
  click(switch_for_label("Same as pass 1"));
  check(runtime::pass_follow[0].load() && !has_text("Local tone") && has_text(ui::text::kStyleFollows),
        "r7 appearance inheritance hides independent steering and shows its Pass 1 summary");
  const auto inherited = profile::Snapshot();
  check(runtime::pass_preset[0].load() == 0 && runtime::pass_resolution_mode[0].load() == 0
            && text_item("Run settings").rect.Min.y < text_item("Appearance & inheritance").rect.Min.y,
        "r7 appearance inheritance preserves main-model and base-resolution controls in Run settings");
  click(switch_for_label("Same as pass 1"));
  check(!runtime::pass_follow[0].load() && has_text("Local tone")
            && runtime::kModelSteering[1].local_tone.Get() == .625f,
        "r7 independent appearance restores stored steering values");
  auto independent = inherited;
  independent["NRPass2FollowPass1"] = false;
  check(profile::Snapshot() == independent, "r7 appearance inheritance only changes its own setting");
  const auto reveal_result = [&]() {
    auto* window = settings_window();
    const auto count = std::size(runtime::kPassLookResultSettings) / 3;
    const bool changed = runtime::AnyModified({runtime::SettingGroup(runtime::kPassLookResultSettings).subspan(0, count)});
    const auto heading = text_item(changed ? ui::text::kResultChanged : ui::text::kResultShaping);
    ImGui::SetScrollY(window, window->Scroll.y + heading.rect.Min.y - window->InnerRect.Min.y);
    frame(); frame();
  };
  reveal_result();
  click(switch_for_label(ui::text::kInheritResult));
  check(runtime::pass_look_result[0].follow.load() && has_text(ui::text::kInheritedResult)
            && !has_text("Adjust NR's look") && !has_text("Response time"),
        "r7 result inheritance shows its own Pass 1 summary and hides independent result controls");
  check(!runtime::pass_follow[0].load() && runtime::kLookResult[1].halo.Get() == .7f
            && runtime::kLookResult[1].accumulation_mode.Get() == 2.f,
        "r7 result inheritance preserves independent appearance and stored result values");
  const auto saved_stage = runtime::pass_stage[0].exchange(2u);  // Upscaled.
  const auto inherited_plan = runtime::RequestedStagePlan();
  check(inherited_plan.valid && inherited_plan.effective[1] == renodx::addons::dlss5::stage_plan::Stage::UPSCALED,
        "inherited temporal permission is tested on a post-upscaling pass");
  const auto saved_classic = runtime::ui_classic_layout.load();
  const float saved_pass1_pre_sr = runtime::kLookResult[0].accumulation_pre_sr.Get();
  const float saved_pass2_pre_sr = runtime::kLookResult[1].accumulation_pre_sr.Get();
  for (const bool classic : {false, true}) {
    runtime::ui_classic_layout = classic;
    for (const bool inherited_pre_sr : {false, true}) {
      runtime::kLookResult[0].accumulation_pre_sr.Store(inherited_pre_sr ? 1.f : 0.f);
      runtime::kLookResult[1].accumulation_pre_sr.Store(inherited_pre_sr ? 0.f : 1.f);
      frame(); frame();
      check(has_text(inherited_pre_sr ? "Also before upscaling: On" : "Also before upscaling: Off")
                && !has_text(inherited_pre_sr ? "Also before upscaling: Off" : "Also before upscaling: On"),
            "both layouts show Pass 1's inherited pre-upscaling permission, not the stored independent value");
    }
  }
  runtime::ui_classic_layout = saved_classic;
  runtime::kLookResult[0].accumulation_pre_sr.Store(saved_pass1_pre_sr);
  runtime::kLookResult[1].accumulation_pre_sr.Store(saved_pass2_pre_sr);
  runtime::pass_stage[0] = saved_stage;
  frame(); frame();
  reveal_result();
  click(switch_for_label(ui::text::kInheritResult));
  click(find("expand_all"));
  reveal_result();
  frame(); frame();
  check(!runtime::pass_look_result[0].follow.load() && !runtime::pass_look_result[0].mode.load()
            && has_text("NR temporal stabilization"),
        "temporal stability remains inspectable while result adjustment is off");
  const auto choose_stability = [&](std::string_view option) {
    const auto row = text_item("NR temporal stabilization");
    const auto combo = std::ranges::find_if(items, [](const auto& entry) {
      return entry.second.label == "##look_accumulation_mode";
    });
    const bool dropdown = combo != items.end();
    if (dropdown) {
      check(!combo->second.disabled, "independent temporal stability remains editable with result shaping off");
      click(Item{combo->second});
    }
    for (const auto& [id, item] : items) {
      const bool in_control = (dropdown ? item.window != nullptr && (item.window->Flags & ImGuiWindowFlags_Popup) != 0
          : item.window == row.window && std::abs(item.rect.GetCenter().y - row.rect.GetCenter().y) < 5.f);
      if (item.label != option || !in_control) continue;
      check(!item.disabled, "choice in the temporal stability row remains enabled");
      click(Item{item});
      return;
    }
    throw std::runtime_error("temporal stability choice missing: " + std::string(option));
  };
  const auto generation = runtime::configuration_generation.load();
  choose_stability("Optical flow accumulation+");
  check(runtime::kLookResult[1].accumulation_mode.Get() == 2.f && runtime::kLookResult[0].accumulation_mode.Get() != 2.f,
        "the temporal stability choice belongs to the selected independent pass");
  choose_stability("Off");
  check(runtime::kLookResult[1].accumulation_mode.Get() == 0.f
            && runtime::configuration_generation.load() == generation && !runtime::pass_look_result[0].mode.load(),
        "independent temporal stability changes neither spatial Look nor the NR configuration generation");
  choose_stability("Auto");
  using AccumulationMode = renodx::addons::dlss5::look::AccumulationMode;
  check(runtime::kLookResult[1].accumulation_mode.Get() == 3.f
            && runtime::LookSettingsSnapshots(true, false, 1)[0].accumulation == AccumulationMode::OPTICAL_FLOW,
        "the Auto UI stores the distinct choice and requests ordinary accumulation");

  runtime::stack_passes = 2;
  runtime::ui_selected_pass = 0;
  runtime::pass_stage[0] = 2;
  runtime::hook_point = runtime::kHookRender;
  frame(); frame();
  ImGui::SetScrollY(settings_window(), 0.f);
  frame(); frame();
  const auto original = profile::Snapshot();
  const auto preview_writes = configuration_writes;
  const auto preview_epoch = runtime::profile_commit_epoch.load();
  click(find("Present"));
  check(runtime::stage_edit::pending && runtime::stage_edit::confirmation_required
            && runtime::stage_edit::changes.at("NRPass2Stage") == 3u,
        "r7 P1 Present selection previews the required P2 compatibility adjustment");
  check(profile::Snapshot() == original && configuration_writes == preview_writes
            && runtime::profile_commit_epoch.load() == preview_epoch,
        "r7 Stage preview publishes and persists no candidate setting");
  click(find("cancel_stage_change"));
  check(!runtime::stage_edit::pending && runtime::stage_edit::changes.empty()
            && profile::Snapshot() == original && configuration_writes == preview_writes,
        "r7 real Stage cancel discards compatibility changes and preserves exact configuration");
  click(find("After SR"));
  auto compatible = original;
  compatible["NRHookPoint"] = 0u;
  check(!runtime::stage_edit::pending && profile::Snapshot() == compatible,
        "r7 compatible P1 adjustment commits only P1 and preserves explicit P2 stage and inheritance");

  for (const auto& [setting, value] : saved_settings) setting->Store(value);
  panel_width = saved_width;
  panel_height = saved_height;
  font_size = saved_font;
  io.DisplaySize = saved_display;
  runtime::ui_menu_page = saved_page;
  runtime::ui_selected_pass = saved_pass;
  runtime::ui_language_choice = saved_language;
  ui::fold_scopes = saved_folds;
  profile::active = saved_active;
  profile::observed_snapshot = profile::Snapshot();
  io.AddMousePosEvent(-100.f, -100.f);
  frame(); frame();
}
