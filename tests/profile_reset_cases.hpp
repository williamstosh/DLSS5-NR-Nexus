/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Included inside RunProfileRuntimeCases; all files and host configuration are
// synthetic. Exercise the production worker, atomic store and Apply readback.
{
  namespace adapter = runtime::preset_ui;
  namespace presets = renodx::addons::dlss5::presets;
  const auto full_defaults = adapter::DefaultsDocument(3);
  Json page_keys = Json::object();
  for (int target = 0; target < 4; ++target) {
    const auto document = adapter::DefaultsDocument(target);
    auto& keys = page_keys[std::to_string(target)];
    keys = Json::array();
    for (const auto& [key, value] : document.settings.items()) keys.push_back(key);
  }
  {
    std::ofstream file(root / "page-defaults.json");
    file << page_keys.dump(2) << '\n';
    if (!file) throw std::runtime_error("Cannot write page-defaults.json.");
  }
  // A fixture snapshot preserves an absent FG output cap, not an explicit zero.
  auto original = full_defaults;
  for (auto& [key, value] : original.settings.items()) value = adapter::ReadSetting(key);
  constexpr unsigned fg_key = renodx::addons::dlss5::ui::hotkey::kCtrl | 'J';
  Check(adapter::Apply({.scope = presets::Scope::FULL, .settings = {{"NRToggleFGKey", fg_key}}},
                       true, true, &error), "Apply a complete optional FG shortcut from a full profile.");
  runtime::fg_toggle_hotkey = 0;
  runtime::LoadConfiguration();
  Check(runtime::fg_toggle_hotkey.load() == fg_key
            && adapter::Capture(presets::Scope::FULL, Json::object()).settings["NRToggleFGKey"] == fg_key,
        "Configuration reload and full export preserve the FG chord.");
  {
    const std::array hotkeys = {&runtime::kSetToggleKey, &runtime::kSetScreenshotKey, &runtime::kSetOfficialCycleKey,
                                &runtime::kSetCustomCycleKey, &runtime::kSetMonitorKey, &runtime::kSetMonitorModeKey,
                                &runtime::kSetFgToggleKey, &runtime::kSetFloatingMenuKey};
    Json clear = Json::object(), prior = Json::object();
    for (const auto* setting : hotkeys) {
      clear[setting->key] = 0;
      prior[setting->key] = static_cast<unsigned>(setting->Get());
    }
    Check(adapter::Apply({.scope = presets::Scope::FULL, .settings = clear}, true, true, &error),
          "Full profiles accept an explicitly unbound value for every keyboard action.");
    Check(adapter::Undo(&error) && std::ranges::all_of(hotkeys, [&](const auto* setting) {
            return prior[setting->key] == static_cast<unsigned>(setting->Get());
          }), "Undo restores the previous single/chord/unbound assignments.");
    Check(adapter::Apply({.scope = presets::Scope::FULL, .settings = clear}, true, false, &error),
          "Persist an explicit zero through each existing key.");
    runtime::LoadConfiguration();
    const auto full = adapter::Capture(presets::Scope::FULL, Json::object());
    for (const auto* setting : hotkeys) {
      Check(Read(setting->key) == "0" && setting->Get() == 0 && full.settings.at(setting->key) == 0,
            ("Explicit zero survives disk reload and full export: " + std::string(setting->key)).c_str());
    }
    Check(runtime::VirtualKeyName(0) == renodx::addons::dlss5::ui::Tr("Unbound"),
          "An unbound key has a player-readable name in every shortcut display.");
    const auto old_enabled = runtime::enabled.load();
    auto& screenshot_request = renodx::addons::dlss5::screenshot::internal::capture_requested;
    const auto previous_screenshot = screenshot_request.exchange(false);
    const auto old_monitor = runtime::monitor_requested.load();
    runtime::fg_toggle_key_request = 0;
    runtime::profile_cycle_request = 0;
    runtime::monitor_mode_cycle_request = 0;
    for (bool overlay : {false, true}) {
      for (bool held : {false, false, true, false}) {
        runtime::PollBoundHotkeys([&](uint32_t vk) {
          Check(vk != 0, "An unbound assignment never causes a physical key zero query.");
          return held && vk >= VK_F1 && vk <= VK_F24;
        }, true, overlay, true);
      }
    }
    Check(runtime::enabled.load() == old_enabled && runtime::monitor_requested.load() == old_monitor
              && !runtime::fg_toggle_key_request.load() && !runtime::profile_cycle_request.load()
              && !runtime::monitor_mode_cycle_request.load() && !screenshot_request.load(),
          "Unbound keys cannot dispatch actions through gameplay or overlay polling.");
    screenshot_request = previous_screenshot;
    for (const auto* setting : hotkeys) {
      Check(WritePrivateProfileStringA(runtime::kConfigSection, setting->key, nullptr, ini_path.c_str()) != FALSE,
            "Remove only the isolated fixture's saved key for the missing-key case.");
    }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
    runtime::LoadConfiguration();
    Check(std::ranges::all_of(hotkeys, [](const auto* setting) { return setting->Get() == setting->fallback; }),
          "Missing keys still load the original seven installation defaults, unlike explicit zero.");
    Check(adapter::Apply({.scope = presets::Scope::FULL, .settings = prior}, true, false, &error),
          "Restore prior fixture shortcut configuration after the reload checks.");
  }
  Check(adapter::Apply({.scope = presets::Scope::FULL,
                        .settings = {{"UiHudAnchor", 8}, {"UiHudOffsetX", -12.5f}, {"UiHudOffsetY", -7.25f}}},
                       true, false, &error), "Apply signed fractional notice offsets through the preset adapter.");
  Check(runtime::GetHudPosition().anchor == 8 && runtime::GetHudPosition().offset.x == -12.5f
            && runtime::GetHudPosition().offset.y == -7.25f, "Preset apply updates independent notice placement.");
  Check(adapter::Apply({.scope = presets::Scope::FULL, .settings = {{"UiHudAnchor", 8}, {"UiHudX", 41.f}}},
                       true, true, &error), "A new-format profile may keep its existing anchor.");
  Check(adapter::Undo(&error) && runtime::GetHudPosition().anchor == 8
            && runtime::GetHudPosition().offset.x == -12.5f,
        "Undo deltas never masquerade as old percentage-only profiles.");
  Check(adapter::Apply({.scope = presets::Scope::FULL, .settings = {{"UiHudX", 33.3f}, {"UiHudY", 73.f}}},
                       true, true, &error), "Old percentage profiles remain applicable with a current grid anchor.");
  Check(runtime::GetHudPosition().anchor == -1 && runtime::GetHudPosition().offset.x == 0.f
            && std::abs(runtime::GetHudPosition().legacy_percent.x - 33.3f) < .001f,
        "Legacy profiles restore their exact percentage placement rather than a new anchor.");
  Check(adapter::Undo(&error) && runtime::GetHudPosition().anchor == 8
            && runtime::GetHudPosition().offset.x == -12.5f, "Undo restores grid placement and fractional offsets.");
  Check(adapter::DefaultsDocument(2).settings["UiHudAnchor"] == -1
            && full_defaults.settings["UiHudOffsetX"] == 0.f
            && full_defaults.settings["UiHudOffsetY"] == 0.f,
        "Advanced and global defaults own the new placement fields.");
  Check(adapter::Apply(original, true, false, &error, true, nullptr, true),
        "Restore placement before the existing reset matrix.");
  const auto config_values = [&]() {
    Json result = Json::object();
    for (const auto& rule : presets::FieldRules()) result[rule.key] = adapter::ReadSetting(rule.key);
    return result;
  };
  const auto slot_bytes = [](const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  };
  const auto same_content = [&](data::State left, data::State right) {
    left.revision = right.revision = 0;
    return encoded(left) == encoded(right);
  };
  const auto wait_worker = [&]() {
    const auto deadline = GetTickCount64() + 10000;
    for (;;) {
      {
        std::shared_lock lock(profile::worker.mutex);
        if (!profile::worker.busy) return;
      }
      if (GetTickCount64() >= deadline) throw std::runtime_error("Reset worker timed out.");
      Sleep(1);
    }
  };
  const auto prepare = [&](int selected) {
    seed();
    profile::reset_notice.clear();
    Check(adapter::Apply({.scope = presets::Scope::FULL,
                          .settings = {{"NRIntensity", 0.375f}, {"NRPass4Intensity", 0.625f}, {"UiHudX", 25.f}}},
                         true, false, &error), "Seed distinct settings across reset pages.");
    for (int index = 0; index < 3; ++index) {
      profile::state.slots[index].snapshot = data::Template(index, profile::defaults_snapshot);
      profile::state.slots[index].overrides = {{"NRIntensity", 0.375f}};
      profile::state.slots[index].snapshot.update(profile::state.slots[index].overrides);
    }
    for (int index = 3; index < 6; ++index) {
      profile::Assign(index, profile::Snapshot());
      settle();
      profile::RenameSlot(index, "Synthetic custom " + std::to_string(index));
      settle();
    }
    select(selected);
    profile::reset_notice.clear();
  };
  const auto verify_reset = [&](int target, const data::State& before, const Json& running,
                                bool restore_official = false, bool clear_custom = false) {
    const auto document = adapter::DefaultsDocument(target);
    const auto current = config_values();
    for (const auto& [key, value] : running.items()) {
      const auto expected = (document.settings.contains(key) ? document.settings[key] : value);
      Check(current[key] == expected, "Reset applies exactly the page-owned defaults and keeps every other field.");
      if (!document.settings.contains(key)) continue;
      const bool implicit_rate = document.settings.contains("NRDLSSMFGDynamic")
          && (key == "NRDLSSMFGMultiplier" || key == "NRDLSSMFGDynamic"
              || key == "NRDLSSMFGDynamicTarget" || key == "NRDLSSMFGDynamicMaximum");
      if (implicit_rate) {
        Check(!runtime::ReadFgRouteRaw().contains(key),
              ("Reset removes the explicit MFG rate: " + key).c_str());
        continue;
      }
      bool matches = false;
      if (expected.is_boolean()) {
        bool actual = !expected.get<bool>();
        matches = reshade::get_config_value(nullptr, runtime::kConfigSection, key.c_str(), actual)
                  && actual == expected.get<bool>();
      } else if (expected.is_string()) {
        matches = runtime::ReadPresentRestoreRaw(key.c_str()) == expected.get<std::string>();
      } else {
        float actual = NAN;
        matches = reshade::get_config_value(nullptr, runtime::kConfigSection, key.c_str(), actual)
                  && std::abs(actual - expected.get<float>()) < 0.000001f;
      }
      // Apply may leave an unchanged absent key absent; its fallback is already
      // verified above. Explicit writes must agree with runtime values.
      Check(matches || (!runtime::ReadPresentRestoreRaw(key.c_str()) && value == expected),
            "Reset INI values agree with runtime or an unchanged registered fallback.");
    }
    Check(profile::active == -1 && profile::state.selected.empty(), "Reset detaches every selected Slot.");
    Check(profile::state.last_applied == profile::Snapshot(), "Saved reset marker matches managed runtime settings.");
    for (int index = 0; index < 6; ++index) {
      auto expected = before;
      if (restore_official && index < 3) {
        expected.slots[index].overrides = Json::object();
        expected.slots[index].snapshot = data::Template(index, profile::defaults_snapshot);
        expected.slots[index].template_version = data::TEMPLATE_VERSION;
      }
      if (clear_custom && index >= 3) expected.slots[index] = {};
      Check(encoded(profile::state)["slots"][std::string(data::SLOT_IDS[index])]
                == encoded(expected)["slots"][std::string(data::SLOT_IDS[index])],
            "Page reset preserves all Slots; full reset changes only official template data.");
    }
    Check(encoded(disk()) == encoded(profile::state), "Reset memory and actual Slot file are identical.");
    Check(!profile::Resetting() && !profile::dirty && !profile::save_failed
              && profile::reset_notice.find("Defaults restored") != std::string::npos,
          "Success appears only after both Slot storage and configuration application succeed.");
  };

  // Picture pages use only the NR portion of the immutable Balanced recipe.
  const auto picture_only = [](const Json& settings) {
    auto picture = Json::object();
    for (const auto& [key, value] : settings.items()) {
      const auto* rule = presets::FindRule(key);
      if (rule && key != "NRAdaptiveTargetFPS"
          && (rule->category == presets::FieldRule::QUALITY || rule->category == presets::FieldRule::MULTIPASS)) {
        picture[key] = value;
      }
    }
    return picture;
  };
  const auto standard_balanced = picture_only(data::Template(1, adapter::RegisteredProfileDefaults()));
  Check(adapter::DefaultsDocument(0).settings == standard_balanced
            && adapter::DefaultsDocument(1).settings == standard_balanced,
        "Quality and Multi-Pass reset exactly the Balanced NR controls, including all inactive layers.");
  for (int target = 0; target < 3; ++target) {
    const auto document = adapter::DefaultsDocument(target);
    Check(document.scope == presets::Scope::FULL && !document.settings.empty(), "Each page has a full-scope default document.");
    for (const auto& [key, value] : document.settings.items()) {
      const auto* rule = presets::FindRule(key);
      const bool game_quality = runtime::IsDlssSrSetting(key) || runtime::IsHdrSetting(key);
      const bool picture = data::UsesBalancedPageReset(target);
      const bool managed = standard_balanced.contains(key);
      const auto& expected = picture && managed ? standard_balanced : full_defaults.settings;
      Check(expected.contains(key) && expected.at(key) == value,
            "Picture defaults use the official Balanced recipe; independent fields retain their registered fallback.");
      Check(rule != nullptr && (picture ? managed
                                       : !game_quality && rule->category != presets::FieldRule::QUALITY
                                         && rule->category != presets::FieldRule::MULTIPASS && key != "NeuralUplift"),
            "Page ownership follows the combined picture/default registry contract.");
    }
    for (int selected = 0; selected < 6; ++selected) {
      prepare(selected);
      const auto before = profile::state;
      const auto running = config_values();
      runtime::ui_runtime_monitor_state.minimal = false;
      runtime::ui_runtime_monitor_state.detailed = true;
      runtime::ui_runtime_monitor_state.trends = true;
      profile::RequestReset(target);
      Check(profile::Resetting() && config_values() == running, "RequestReset is nonblocking and does not apply configuration.");
      profile::Request(profile::Action::SWITCH, (selected + 1) % 6);
      Check(profile::pending_action == profile::Action::NONE, "Profile actions cannot enter a pending reset transaction.");
      settle();
      verify_reset(target, before, running);
      Check(runtime::ui_runtime_monitor_state.minimal == (target == 2)
                && runtime::ui_runtime_monitor_state.detailed == (target != 2)
                && runtime::ui_runtime_monitor_state.trends == (target != 2),
            "Only restoring Advanced defaults changes the independent monitor view.");
    }
  }

  // New page transactions keep the immutable six slots and the other pages.
  namespace menu = renodx::addons::dlss5::ui::menu_navigation;
  const auto upscale_defaults = adapter::DefaultsDocument(menu::kResetUpscaling).settings;
  const auto general_defaults = adapter::DefaultsDocument(menu::kResetGeneral).settings;
  const auto nr_defaults = adapter::DefaultsDocument(menu::kResetNr).settings;
  const auto fg_defaults = adapter::DefaultsDocument(menu::kResetFrameGen).settings;
  Check(upscale_defaults.contains("NRUnifiedDLSSSR") && upscale_defaults.contains("NRVideoSRMode")
            && !upscale_defaults.contains("NRSceneFeed") && !upscale_defaults.contains("NRHdrBackend"),
        "Upscaling owns SR and VSR, not the scene feed or HDR converter.");
  Check(general_defaults.contains("NRSceneFeed") && general_defaults.contains("NRHdrBackend")
            && general_defaults.at("NRScenePictureLayers") == false && general_defaults.at("NRSceneInterfaceStands") == false
            && !general_defaults.contains("NRCodecMode") && !general_defaults.contains("NRIndependentFG"),
        "General owns scene data and HDR output rather than NR or FG internals.");
  Check(presets::FindRule(runtime::kSetFullscreenMode.key) == nullptr
            && !general_defaults.contains(runtime::kSetFullscreenMode.key)
            && runtime::kSetFullscreenMode.fallback == 0.f,
        "Fullscreen is a separately persisted Bridge preference with its original Follow reset.");
  Check(nr_defaults.contains("NRCodecMode") && nr_defaults.contains("NRPasses")
            && !nr_defaults.contains("NRMVecScaleX") && !nr_defaults.contains("NRUnifiedDLSSSR"),
        "NR uses the Balanced picture and restores its own compatibility fields.");
  Check(fg_defaults.contains("NRIndependentFG") && !fg_defaults.contains("NRSceneFeed")
            && !fg_defaults.contains("NRFullscreenMode"), "FG defaults are scoped to FG settings.");
  for (const int target : {menu::kResetUpscaling, menu::kResetGeneral, menu::kResetNr, menu::kResetFrameGen}) {
    prepare(2);
    const auto before = profile::state;
    const auto running = config_values();
    profile::RequestReset(target, true, true);
    settle();
    verify_reset(target, before, running);
  }

  Check(!adapter::DefaultsDocument(0).settings.contains("NeuralUplift")
            && !adapter::DefaultsDocument(2).settings.contains("NeuralUplift"),
        "Neither picture nor Advanced page reset changes the pipeline master switch.");

  // Exercise both reset pages from Max and a custom two-pass Slot. Existing
  // edits to Balanced must not replace the built-in single-pass NR defaults.
  for (int target : {0, 1}) {
    for (int selected : {2, 5}) {
      prepare(2);
      if (selected == 5) {
        auto custom = data::Template(2, profile::defaults_snapshot);
        custom["NRIntensity"] = 0.45f;
        custom["NRPass2Intensity"] = 0.58f;
        profile::Assign(5, custom);
        settle();
        select(5);
      }
      Check(profile::active == selected && adapter::ReadSetting("NRPasses") == 2u
                && adapter::ReadSetting("NRResolutionScale") == 1.f
                && adapter::ReadSetting("NRPass2ResolutionMode") == 2u
                && adapter::ReadSetting("NRPass2ResolutionScale") == 1.f,
            "Precondition is actual Max/custom two-pass 100/100, including explicit Pass 2 scale.");
      Check(profile::state.slots[1].overrides.at("NRIntensity") == 0.375f,
            "The user's Balanced Slot has a personal edit, not the original recipe.");
      Check(adapter::Apply({.scope = presets::Scope::FULL,
                            .settings = {{"NRDLSSMFGMultiplier", 4u}, {"NRIndependentFGFrayxelHudProtection", 1u},
                                         {"NRSceneFeed", false}, {"NRMotionEstimator", 0u}, {"NRAmdFlowRefinement", 1u},
                                         {"NRAdaptiveTargetFPS", 95.f}, {"NRUnifiedDLSSSR", false},
                                         {"NRDLSSSRMode", 4u}, {"NRDLSSSRRatioNativeAA", 5500u},
                                         {"UiHudAnchor", 8}, {"UiHudOffsetX", 23.f}}}, true, false, &error),
            "Change Scene Feed, motion estimation, frame generation and monitor settings before resetting the NR picture.");
      profile::Observe();
      settle();
      const auto before = profile::state;
      const auto running = config_values();
      // These page-level entry points can never overwrite stored profiles.
      profile::RequestReset(target, true, true);
      settle();
      verify_reset(target, before, running);
      Check(picture_only(profile::Snapshot()) == standard_balanced && adapter::ReadSetting("NRPasses") == 1u
                && adapter::ReadSetting("NRHookPoint") == data::kBalancedHookPoint
                && adapter::ReadSetting("NRResolutionScale") == data::kBalancedResolutionScale
                && adapter::ReadSetting("NRPreset") == data::kBalancedPreset,
            "Max/custom returns to exact built-in Balanced single Pass 67%, with all inactive-pass settings reset.");
      Check(adapter::ReadSetting("NRAdaptiveTargetFPS") == 95.f && adapter::ReadSetting("NRUnifiedDLSSSR") == false
                && adapter::ReadSetting("NRDLSSSRMode") == 4u && adapter::ReadSetting("NRDLSSSRRatioNativeAA") == 5500u
                && adapter::ReadSetting("NRDLSSMFGMultiplier") == 4u
                && adapter::ReadSetting("NRIndependentFGFrayxelHudProtection") == 1u
                && adapter::ReadSetting("NRSceneFeed") == false && adapter::ReadSetting("NRMotionEstimator") == 0u
                && adapter::ReadSetting("NRAmdFlowRefinement") == 1u && adapter::ReadSetting("UiHudOffsetX") == 23.f,
            "Picture reset preserves scene input, estimation, frame generation and monitor settings.");
      runtime::LoadConfiguration();
      Check(picture_only(profile::Snapshot()) == standard_balanced && adapter::ReadSetting("NRAdaptiveTargetFPS") == 95.f
                && adapter::ReadSetting("NRUnifiedDLSSSR") == false && adapter::ReadSetting("NRDLSSSRMode") == 4u
                && adapter::ReadSetting("NRDLSSSRRatioNativeAA") == 5500u && adapter::ReadSetting("NRDLSSMFGMultiplier") == 4u
                && adapter::ReadSetting("NRIndependentFGFrayxelHudProtection") == 1u
                && adapter::ReadSetting("NRSceneFeed") == false && adapter::ReadSetting("NRMotionEstimator") == 0u
                && adapter::ReadSetting("NRAmdFlowRefinement") == 1u && adapter::ReadSetting("UiHudOffsetX") == 23.f && disk().selected.empty(),
            "Configuration reload preserves standard Balanced, other pages, and the detached saved selection.");
    }
  }

  seed();
  {
    const presets::Document output{
        .scope = presets::Scope::FULL,
        .settings = {{"NRHdrBackend", 2u}, {"NRHdrOutput", 2u}, {"NRHdrPeakNits", 1200u}, {"NRHdrPaperWhite", 200u},
                     {"NRHdrHansStrength", 33u}, {"NRHdrHighlights", 85u}, {"NRHdrSaturation", 90u}, {"NRHdrContrast", 103u}, {"NRHdrHudProtection", 75u}}};
    Check(adapter::Apply(output, false, false, &error) && !renodx::addons::dlss5::hdr::Requested(),
          "Importing without compatibility settings cannot activate HDR.");
    Check(adapter::Apply(output, true, false, &error), "Apply the game's explicit HDR configuration.");
    const auto backup = adapter::Capture(presets::Scope::FULL, Json::object());
    const auto shared = adapter::Capture(presets::Scope::QUALITY_MULTIPASS, Json::object());
    const auto quality = adapter::DefaultsDocument(0);
    const auto advanced = adapter::DefaultsDocument(2);
    Check(!backup.settings.contains("NRHdrOutput") && !quality.settings.contains("NRHdrOutput"),
          "The retired format in an old preset is ignored; new full profiles omit it.");
    for (const auto* setting : runtime::kHdrSettings) {
      Check(backup.settings.at(setting->key) == output.settings.at(setting->key)
                && !shared.settings.contains(setting->key) && !profile::Managed(setting->key)
                && !advanced.settings.contains(setting->key) && !quality.settings.contains(setting->key)
                && full_defaults.settings.at(setting->key) == setting->fallback,
            "HDR stays game-specific across profiles and belongs to full reset and full backup.");
    }
    Check(adapter::Apply(quality, true, false, &error) && renodx::addons::dlss5::hdr::Requested(),
          "Quality reset preserves explicit HDR conversion.");
  }
  {
    const auto saved_mode = adapter::ReadSetting("NRDLSSSRMode");
    const auto saved_feed = adapter::ReadSetting("NRSceneFeed");
    const auto saved_unified = adapter::ReadSetting("NRDLSSSRUnifiedRatio");
    const auto saved_global = adapter::ReadSetting("NRDLSSSRGlobalRatio");
    const presets::Document legacy{.scope = presets::Scope::FULL, .settings = {{"NRDLSSSRQuality", 3u}}};
    Check(adapter::Apply(legacy, true, false, &error) && adapter::ReadSetting("NRDLSSSRQuality") == 3u
              && adapter::ReadSetting("NRDLSSSRMode") == saved_mode
              && adapter::ReadSetting("NRDLSSSRUnifiedRatio") == saved_unified
              && adapter::ReadSetting("NRDLSSSRGlobalRatio") == saved_global,
          "The legacy quality field selects the editor without changing the active ratio scope or value.");
    const presets::Document ratios{
        .scope = presets::Scope::FULL,
        .settings = {{"NRUnifiedDLSSSR", true}, {"NRDLSSSRMode", 3u}, {"NRSceneFeed", false},
                     {"NRDLSSSRPreset", 11u}, {"NRDLSSSRQuality", 7u},
                     {"NRDLSSSRUnifiedRatio", true}, {"NRDLSSSRGlobalRatio", 6000u},
                     {"NRDLSSSRRatioPerformance", 5000u}, {"NRDLSSSRRatioBalanced", 0u},
                     {"NRDLSSSRRatioQuality", 6667u}, {"NRDLSSSRRatioUltraPerformance", 3333u},
                     {"NRDLSSSRRatioUltraQuality", 7700u}, {"NRDLSSSRRatioNativeAA", 10000u},
                     {"NRDLSSSRRatioUltraQualityPlus", 8500u},
                     {"NRVideoSRMode", 1u}, {"NRVideoSRQuality", 4u}, {"NRVideoSRVulkanInput", 50u},
                     {"NRVideoSRStrength", 0u}, {"NRVideoSRPassesBefore", 4u}}};
    Check(adapter::Apply(ratios, false, false, &error) && adapter::ReadSetting("NRDLSSSRQuality") == 3u
              && adapter::ReadSetting("NRSceneFeed") == saved_feed && adapter::ReadSetting("NRDLSSSRMode") == saved_mode
              && adapter::ReadSetting("NRDLSSSRUnifiedRatio") == saved_unified
              && adapter::ReadSetting("NRDLSSSRGlobalRatio") == saved_global && adapter::ReadSetting("NRVideoSRMode") == 0u
              && adapter::ReadSetting("NRVideoSRVulkanInput") == 100u,
          "A full import without compatibility settings keeps the game's SR configuration.");
    Check(adapter::Apply(ratios, true, false, &error), "Apply independent SR ratios and the explicit global switch.");
    Check(full_defaults.settings.at("NRSceneFeed") == true && full_defaults.settings.at("NRDLSSSRMode") == 0u
              && full_defaults.settings.at("NRFrameGenerationInput") == 5u && !full_defaults.settings.contains("NRSceneTAA")
              && adapter::Apply({.scope = presets::Scope::FULL, .settings = {{"NRUnifiedDLSSSR", true}}},
                                true, false, &error)
              && adapter::ReadSetting("NRSceneFeed") == false && adapter::ReadSetting("NRDLSSSRMode") == 3u,
          "Defaults select automatic sources. Sparse Full imports preserve explicit Scene Feed and SR target choices.");
    {
      namespace sr = renodx::addons::dlss5::sr;
      auto individual = ratios;
      individual.settings["NRDLSSSRUnifiedRatio"] = false;
      individual.settings["NRDLSSSRGlobalRatio"] = 3333u;
      individual.settings["NRDLSSSRRatioQuality"] = 5000u;
      std::atomic_bool ready{false};
      std::atomic_bool mixed{false};
      std::jthread reader([&](std::stop_token stop) {
        do {
          const auto result = sr::ResolveRatio(sr::GameMode::QUALITY);
          if (result.basis_points != (result.unified ? 6000u : 5000u)) mixed = true;
          if (!ready.exchange(true)) ready.notify_one();
          std::this_thread::yield();
        } while (!stop.stop_requested());
      });
      ready.wait(false);
      for (int i = 0; i < 4; ++i) {
        Check(adapter::Apply(individual, true, false, &error) && sr::ResolveRatio(sr::GameMode::QUALITY).basis_points == 5000u
                  && adapter::Apply(ratios, true, false, &error) && sr::ResolveRatio(sr::GameMode::QUALITY).basis_points == 6000u,
              "Publish complete per-mode and global SR selections.");
      }
      reader.request_stop();
      reader.join();
      Check(!mixed.load(), "An SDK query cannot observe the inactive ratio while a backup changes scope.");
    }
    presets::Document backup;
    Check(presets::Parse(presets::Serialize(adapter::Capture(presets::Scope::FULL, Json::object())), &backup),
          "Round-trip a full SR backup.");
    const auto shared = adapter::Capture(presets::Scope::QUALITY_MULTIPASS, Json::object());
    const auto quality = adapter::DefaultsDocument(0);
    Check(full_defaults.settings.at("NRVideoSRMode") == 0u && full_defaults.settings.at("NRVideoSRQuality") == 2u
              && full_defaults.settings.at("NRVideoSRStrength") == 50u && full_defaults.settings.at("NRVideoSRPassesBefore") == 0u
              && full_defaults.settings.at("NRVideoSRVulkanInput") == 100u,
          "A full reset restores the VSR mode, quality, strength and pass order.");
    for (const auto& [key, value] : ratios.settings.items()) {
      const bool stored_in_slot = key != "NRDLSSSRQuality" && !key.starts_with("NRVideoSR");
      Check(backup.settings.at(key) == value && !shared.settings.contains(key)
                && profile::Managed(key) == stored_in_slot && !quality.settings.contains(key),
            "Slot requests include Scene Feed, SR and dormant ratios while the editor and VSR remain independent.");
      if (key != "NRDLSSSRGlobalRatio" && !key.starts_with("NRDLSSSRRatio")) continue;
      const auto* rule = presets::FindRule(key);
      Check(rule && adapter::ValidateValue(*rule, 0u) && adapter::ValidateValue(*rule, 3333u)
                && adapter::ValidateValue(*rule, 10000u) && !adapter::ValidateValue(*rule, 3332u)
                && !adapter::ValidateValue(*rule, 6666.5) && !adapter::ValidateValue(*rule, 10001u),
            "Render ratios accept only the game default or integral values in range.");
    }
  }
  Check(WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", nullptr, ini_path.c_str()) != FALSE,
        "Seed first reset without a persisted profile identity.");
  WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
  const auto first_state = profile::state;
  const auto first_running = config_values();
  profile::RequestReset(0);
  settle();
  verify_reset(0, first_state, first_running);
  Check(runtime::ReadPresentRestoreRaw("ProfileGameId") == profile::game_id,
        "First reset accepts its own verified identity write without detecting an external edit.");

  // Full reset also preserves unrelated game and library files byte-for-byte.
  prepare(5);
  const auto other_path = root / "other-game.json";
  auto other = data::EmptyState(std::string(64, 'b'));
  Check(data::Write(other_path, &other, 0, profile::Validate, &error), "Seed independent other-game file.");
  const auto library_path = root / "library.json";
  { std::ofstream file(library_path); file << "synthetic library sentinel"; }
  const auto other_bytes = slot_bytes(other_path);
  const auto library_bytes = slot_bytes(library_path);
  const auto before_full = profile::state;
  const auto running_full = config_values();
  runtime::ui_runtime_monitor_state.minimal = false;
  runtime::ui_runtime_monitor_state.detailed = true;
  runtime::ui_runtime_monitor_state.trends = true;
  profile::RequestReset(3);
  profile::Tick();
  wait_worker();
  Check(profile::Resetting() && config_values() == running_full, "Configuration is unchanged until detached manifest save is consumed.");
  Check(disk().selected.empty(), "Detached manifest is atomically published before Apply.");
  settle();
  verify_reset(3, before_full, running_full);
  Check(runtime::ui_runtime_monitor_state.minimal && !runtime::ui_runtime_monitor_state.detailed
            && !runtime::ui_runtime_monitor_state.trends,
        "Restoring all defaults selects the minimal monitor.");
  Check(!full_defaults.settings.contains("UiMonitorMinimal"), "Quality profiles do not own the independent monitor view.");

  // The two optional profile actions are independent and share the same
  // protected reset transaction. Exercise all four checkbox combinations.
  for (const bool restore_official : {false, true}) {
    for (const bool clear_custom : {false, true}) {
      prepare(0);
      const auto before = profile::state;
      const auto running = config_values();
      profile::RequestReset(3, restore_official, clear_custom);
      settle();
      verify_reset(3, before, running, restore_official, clear_custom);
    }
  }
  Check(slot_bytes(other_path) == other_bytes && slot_bytes(library_path) == library_bytes,
        "Reset never writes another game or shared preset library.");

  prepare(0);
  commit(runtime::kSetIntensity, 0.5625f);
  profile::RequestReset(0);
  settle();
  Check(profile::state.slots[0].overrides["NRIntensity"] == 0.5625f
            && disk().slots[0].overrides["NRIntensity"] == 0.5625f,
        "Reset flushes pending old edits before detaching and never autosaves reset values into the Slot.");

  prepare(0);
  commit(runtime::kSetIntensity, 0.6875f);
  profile::Request(profile::Action::SWITCH, 1);
  const auto pending = profile::pending_action;
  profile::RequestReset(3);
  Check(!profile::Resetting() && profile::pending_action == pending,
        "Reset cannot replace an existing pending profile action.");
  settle();
  Check(profile::active == 1, "Rejected reset leaves the earlier pending action intact.");

  prepare(0);
  auto flush_lock = profile::storage_path;
  flush_lock += L".lock";
  const auto flush_bytes = slot_bytes(profile::storage_path);
  {
    presets::internal::Handle held(CreateFileW(flush_lock.c_str(), GENERIC_READ | GENERIC_WRITE,
        0, nullptr, OPEN_EXISTING, 0, nullptr));
    if (held.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock pending flush destination.");
    commit(runtime::kSetIntensity, 0.8125f);
    const auto flush_state = encoded(profile::state);
    const auto flush_ini = Bytes();
    profile::RequestReset(3);
    settle();
    Check(profile::active == 0 && encoded(profile::state) == flush_state && profile::dirty
              && Bytes() == flush_ini && slot_bytes(profile::storage_path) == flush_bytes
              && profile::reset_notice.find("previous profile changes") != std::string::npos,
          "Failed old-edit flush refuses reset and retains unsaved edits without changing the stored Slot.");
  }
  profile::Schedule(true);
  settle();

  // The atomic writer must leave the original destination unchanged on failure.
  prepare(2);
  const auto before_store = profile::state;
  const auto store_ini = Bytes();
  const auto store_running = config_values();
  const auto store_bytes = slot_bytes(profile::storage_path);
  auto lock_path = profile::storage_path;
  lock_path += L".lock";
  {
    presets::internal::Handle held(CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE,
        0, nullptr, OPEN_EXISTING, 0, nullptr));
    if (held.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock reset Slot file.");
    profile::RequestReset(3);
    settle();
    Check(encoded(profile::state) == encoded(before_store) && profile::active == 2
              && config_values() == store_running && Bytes() == store_ini
              && slot_bytes(profile::storage_path) == store_bytes,
          "Initial Slot write failure restores association and leaves memory, INI and manifest unchanged.");
    Check(profile::reset_notice.find("Reset failed") != std::string::npos, "Slot failure has an independent visible reset error.");
  }

  prepare(3);
  const auto before_apply = profile::state;
  const auto apply_running = config_values();
  const auto apply_ini = Bytes();
  failed_key = "NRIntensity";
  profile::RequestReset(0);
  settle();
  failed_key.clear();
  Check(same_content(profile::state, before_apply) && profile::active == 3
            && config_values() == apply_running && Bytes() == apply_ini
            && encoded(profile::state) == encoded(disk())
            && profile::state.revision == before_apply.revision + 2,
        "Apply failure rolls back INI/runtime and asynchronously restores Slots using the latest revision.");
  Check(profile::reset_notice.find("Previous profiles restored.") != std::string::npos,
        "Successful rollback reports reset failure, never success.");

  for (int protection = 0; protection < 5; ++protection) {
    prepare(1);
    const auto before = encoded(profile::state);
    const auto before_ini = Bytes();
    const auto before_bytes = slot_bytes(profile::storage_path);
    if (protection == 0) profile::writable = false;
    if (protection == 1) { std::unique_lock lock(runtime::present_restore_configuration.mutex); runtime::present_restore_configuration.global_writable = false; }
    if (protection == 2) { std::unique_lock lock(runtime::present_restore_configuration.mutex); runtime::present_restore_configuration.scope.writable = false; }
    if (protection == 3) runtime::present_sdr_restore_config_writable = false;
    if (protection == 4) { std::unique_lock lock(runtime::hdr_pedestal_policy_state.mutex); runtime::hdr_pedestal_policy_state.configuration.writable = false; }
    profile::RequestReset(3);
    Check(!profile::Resetting() && encoded(profile::state) == before && Bytes() == before_ini
              && slot_bytes(profile::storage_path) == before_bytes
              && profile::reset_notice.find("read-only") != std::string::npos,
          "Read-only profile/global/current-policy protection refuses reset before any write.");
    profile::writable = true;
    { std::unique_lock lock(runtime::present_restore_configuration.mutex); runtime::present_restore_configuration.global_writable = true; runtime::present_restore_configuration.scope.writable = true; }
    runtime::present_sdr_restore_config_writable = true;
    { std::unique_lock lock(runtime::hdr_pedestal_policy_state.mutex); runtime::hdr_pedestal_policy_state.configuration.writable = true; }
  }

  for (int change = 0; change < 5; ++change) {
    prepare(4);
    const auto before = profile::state;
    profile::RequestReset(0);
    profile::Tick();
    wait_worker();
    if (change == 0) runtime::profile_reload_epoch.fetch_add(1);
    if (change == 1) runtime::kSetIntensity.Commit(0.8125f);
    if (change == 2) {
      WritePrivateProfileStringA(runtime::kConfigSection, "NRIntensity", "0.8125", ini_path.c_str());
      WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
      runtime::LoadConfiguration();
    }
    if (change == 3) {
      WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", std::string(32, 'b').c_str(), ini_path.c_str());
      WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
    }
    if (change == 4) {
      std::unique_lock lock(runtime::present_restore_configuration.mutex);
      runtime::present_restore_configuration.global_writable = false;
    }
    const auto changed = config_values();
    const auto changed_ini = Bytes();
    settle();
    if (config_values() != changed || Bytes() != changed_ini || !same_content(profile::state, before)
        || encoded(disk()) != encoded(profile::state)) {
      std::cerr << "reset external case=" << change << " notice=" << profile::reset_notice
                << " detail=" << profile::reset_error << '\n';
    }
    Check(config_values() == changed && Bytes() == changed_ini && same_content(profile::state, before)
              && encoded(disk()) == encoded(profile::state),
          "Reload or external configuration change cancels reset and restores the Slot transaction without overwriting settings.");
    Check(profile::reset_notice.find("cancelled") != std::string::npos, "External edits have a visible cancellation result.");
    if (change == 4) {
      std::unique_lock lock(runtime::present_restore_configuration.mutex);
      runtime::present_restore_configuration.global_writable = true;
    }
  }

  // Force a rollback failure after the detached file has really been saved.
  prepare(0);
  const auto recovery_before = profile::state;
  profile::RequestReset(0);
  profile::Tick();
  wait_worker();
  const auto detached = disk();
  lock_path = profile::storage_path;
  lock_path += L".lock";
  {
    presets::internal::Handle held(CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE,
        0, nullptr, OPEN_EXISTING, 0, nullptr));
    if (held.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock rollback destination.");
    failed_key = "NRIntensity";
    settle();
    failed_key.clear();
    Check(profile::reset.recovery_failed && !profile::Resetting() && profile::active == -1
              && encoded(profile::state) == encoded(detached) && encoded(disk()) == encoded(detached)
              && same_content(profile::reset.before, recovery_before),
          "Rollback failure retains proven detached memory/disk state and the original recovery snapshot.");
    Check(profile::reset_notice.find("rollback failed") != std::string::npos && !profile::dirty,
          "Rollback failure remains explicit and stops automatic retries.");
  }
  const auto recovery_bytes = slot_bytes(profile::storage_path);
  for (int iteration = 0; iteration < 5; ++iteration) profile::Tick();
  profile::Schedule(true);
  Check(!profile::Busy() && slot_bytes(profile::storage_path) == recovery_bytes,
        "Releasing failed rollback lock does not silently restart writes.");
  const auto recovery_ini = Bytes();
  const auto recovery_config = config_values();
  profile::RetryResetRecovery();
  Check(profile::Resetting(), "Manual recovery starts the existing asynchronous rollback path.");
  settle();
  Check(!profile::reset.recovery_failed && !profile::Resetting() && !profile::dirty
            && !profile::save_failed && profile::active == 0
            && same_content(profile::state, recovery_before) && encoded(disk()) == encoded(profile::state)
            && config_values() == recovery_config && Bytes() == recovery_ini,
        "Manual recovery restores the snapshot and association with latest revision, preserving INI and runtime.");
  const auto recovered_bytes = slot_bytes(profile::storage_path);
  profile::RetryResetRecovery();
  Check(!profile::Resetting() && !profile::Busy() && slot_bytes(profile::storage_path) == recovered_bytes,
        "Recovery retry is inert after successful restoration.");
  profile::active = -1;
  Check(adapter::Apply(original, true, false, &error, true, nullptr, true), "Restore all fixture settings after reset safety cases.");
  profile::observed_snapshot = profile::Snapshot();
  profile::observed_epoch = runtime::profile_commit_epoch.load();
  profile::observed_reload_epoch = runtime::profile_reload_epoch.load();
}
