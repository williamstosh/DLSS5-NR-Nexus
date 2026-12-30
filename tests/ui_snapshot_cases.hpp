/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Included inside main after the shared production frame/click/mesh helpers.
// Preview invokes this before the matrix; the legacy doc opt-in invokes it after regression.
if (std::getenv("NR_NEXUS_UI_SNAPSHOTS") != nullptr || std::getenv("NR_NEXUS_DOC_CAPTURES") != nullptr) {
  namespace profile = runtime::profile_ui;
  namespace manager = runtime::preset_ui;
  namespace fg_panel = ui::independent_fg_panel;
  const char* mode_environment = std::getenv("NR_NEXUS_UI_SNAPSHOTS");
  const std::string snapshot_mode = (mode_environment == nullptr ? "Quick" : mode_environment);
  check(snapshot_mode == "Quick" || snapshot_mode == "Full", "unknown UI snapshot mode");
  const bool docs_only = mode_environment == nullptr;
  const bool include_docs = docs_only || std::getenv("NR_NEXUS_UI_DOCS") != nullptr;
  struct Scenario {
    std::string id;
    int page = 0;
    std::string action = "expanded";
    ui::ThemeId theme = ui::ThemeId::CYBER_NEON;
    int language = 14;
    float width = 827.f;
    float font = 18.f;
    std::string doc_role;
    unsigned passes = 2;
    int selected_pass = 0;
    unsigned monitor_passes = 1;
    float monitor_width = 480.f;
    bool monitor_detailed = false;
    bool monitor_trends = false;
    float monitor_opacity = .8f;
    float font_scale = 1.f;
    float font_dpi = 1.f;
    bool missing_metrics = false;
    float summary_width = 0.f;
    bool monitor_minimal = false;
  };
  const char* pages[] = {"quality", "multipass", "diagnostics", "advanced", "frame-generation", "upscaling"};
  std::vector<Scenario> scenarios;
  if (!docs_only) {
    for (int language : {1, 14}) {
      for (const auto page : ui::menu_navigation::kPageOrder) {
        const int index = static_cast<int>(page);
        scenarios.push_back({.id = "six-page-" + std::to_string(index) + (language == 14 ? "-zh" : "-en"),
            .page = index, .action = "six-page", .language = language,
            .width = language == 14 ? 450.f : 1000.f, .font = 20.f, .passes = 2});
      }
    }
    // Each public theme gets the same real Overview and both viewport widths.
    // Use the normal page interaction fixture, not a second presentation UI.
    for (const auto& theme : ui::kThemes) {
      for (int language : {1, 14}) {
        scenarios.push_back({.id = std::string("six-page-theme-") + theme.slug + (language == 14 ? "-zh" : "-en"),
            .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW), .action = "six-page",
            .theme = theme.id, .language = language,
            .width = language == 14 ? 450.f : 1080.f, .font = 20.f, .passes = 2});
      }
    }
    for (const auto& theme : ui::kThemes) {
      for (bool wide : {true, false}) {
        scenarios.push_back({.id = std::string("concept-glass-") + theme.slug + (wide ? "-wide" : "-narrow"),
            .action = "concept-glass", .theme = theme.id, .language = wide ? 1 : 14,
            .width = wide ? 1280.f : 450.f, .font = 20.f});
      }
    }
    for (const bool wide : {true, false}) {
      scenarios.push_back({.id=wide?"controller-artwork-switch2-wide":"controller-artwork-switch2-narrow",
          .page=static_cast<int>(ui::menu_navigation::Page::GENERAL),.action="six-page",
          .theme=ui::ThemeId::NEON_VIOLET,.language=wide?1:14,.width=wide?1280.f:450.f,.font=20.f});
      scenarios.push_back({.id = wide ? "overview-gauge-wide" : "overview-gauge-narrow",
          .action = "overview-gauge", .theme = ui::ThemeId::NEON_VIOLET, .language = wide ? 1 : 14,
          .width = wide ? 1280.f : 450.f, .font = 20.f});
    }
    for (int language = 1; language <= ui::kLanguageCount; ++language) {
      scenarios.push_back({.id = std::string("overview-window-hint-") + ui::kLanguages[language - 1].code,
          .action = "overview-window-hint", .theme = ui::ThemeId::NEON_VIOLET,
          .language = language, .width = 450.f, .font = 20.f});
    }
    scenarios.push_back({.id = "overview-window-hint-wide-en", .action = "overview-window-hint",
        .theme = ui::ThemeId::NEON_VIOLET, .language = 1, .width = 1250.f, .font = 20.f});
    for (const int language : {1, 14}) {
      scenarios.push_back({.id = (language == 14 ? "welcome-zh" : "welcome-en"),
          .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW), .action = "welcome",
          .theme = ui::ThemeId::NEON_VIOLET, .language = language,
          .width = (language == 14 ? 450.f : 1080.f), .font = 20.f});
    }
    // The responsive matrix exposed the 320px large-font Overview boundary
    // with a real first-run card, not just an isolated metric widget.
    scenarios.push_back({.id = "welcome-compact-en", .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
        .action = "welcome", .theme = ui::ThemeId::CYBER_NEON, .language = 1, .width = 320.f, .font = 26.f});
    scenarios.push_back({.id = "overview-community-compact-en", .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
        .action = "overview-community", .theme = ui::ThemeId::CYBER_NEON, .language = 1, .width = 320.f, .font = 39.f});
    scenarios.push_back({.id = "overview-community-zh", .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
        .action = "overview-community", .theme = ui::ThemeId::NEON_VIOLET, .language = 14, .width = 450.f, .font = 20.f});
    scenarios.push_back({.id = "overview-community-open-en", .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
        .action = "overview-community-open", .theme = ui::ThemeId::NEON_VIOLET, .language = 1, .width = 1080.f, .font = 20.f});
    scenarios.push_back({.id = "overview-community-open-zh", .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
        .action = "overview-community-open", .theme = ui::ThemeId::NEON_VIOLET, .language = 14, .width = 450.f, .font = 20.f});
    scenarios.push_back({.id = "overview-community-known-zh", .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
        .action = "overview-community-known", .theme = ui::ThemeId::NEON_VIOLET, .language = 14, .width = 450.f, .font = 20.f});
    for (const bool middle : {true, false}) {
      scenarios.push_back({.id = middle ? "tab-motion-mid" : "tab-motion-end", .action = "tab-motion",
          .theme = ui::ThemeId::NEON_VIOLET, .language = 1, .width = 1280.f, .font = 20.f});
    }
    for (const int language : {1, 2, 14}) {
      scenarios.push_back({.id = std::string("scene-summary-") + (language == 1 ? "en" : language == 2 ? "de" : "zh"),
          .action = "scene-summary", .language = language, .width = language == 1 ? 1080.f : 450.f, .font = 20.f});
    }
    for (const char* action : {"updates-checking", "updates-available", "updates-error",
                               "updates-downloading", "updates-complete"}) {
      scenarios.push_back({.id = action, .page = 3, .action = action});
    }
    for (int language : {1, 14}) {
      const std::string suffix = (language == 14 ? "-zh" : "-en");
      scenarios.push_back({.id = "floating-host" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
                           .action = "floating-host", .language = language, .width = 1280.f, .font = 20.f});
      scenarios.push_back({.id = "gamepad-host" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
                           .action = "gamepad-host", .language = language, .width = 1280.f, .font = 20.f});
      scenarios.push_back({.id = "gamepad-embedded" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
                           .action = "gamepad-host", .language = language, .width = 450.f, .font = 20.f});
      scenarios.push_back({.id = "floating-host-violet" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
                           .action = "floating-host", .theme = ui::ThemeId::NEON_VIOLET, .language = language,
                           .width = 1280.f, .font = 20.f});
      scenarios.push_back({.id = "layer-view" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::DIAGNOSTICS),
                           .action = "layer-view", .language = language, .width = language == 14 ? 450.f : 1080.f, .font = 20.f});
      for (const std::string action : {"scene-rules", "compatibility-report"}) {
        scenarios.push_back({.id = action + suffix, .page = static_cast<int>(ui::menu_navigation::Page::DIAGNOSTICS),
                             .action = action, .language = language, .width = language == 14 ? 480.f : 760.f, .font = 20.f});
      }
      scenarios.push_back({.id = "carrier-controls" + suffix, .action = "carrier-controls", .language = language,
                           .width = (language == 14 ? 480.f : 760.f), .font = 22.f});
      scenarios.push_back({.id = "dlss-sr" + suffix, .action = "r7-dlss-sr", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 22.f, .passes = 1});
      scenarios.push_back({.id = "video-sr" + suffix, .action = "r7-video-sr", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 22.f, .passes = 2});
      scenarios.push_back({.id = "sdr-hdr" + suffix, .page = 3, .action = "r7-sdr-hdr", .language = language,
                           .width = (language == 14 ? 500.f : 760.f), .font = 22.f, .passes = 1});
      scenarios.push_back({.id = "sdr-hdr-hans-advanced" + suffix, .page = 3, .action = "r7-sdr-hdr", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 22.f, .passes = 1});
      scenarios.push_back({.id = "frame-generation" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION),
                           .action = "frame-generation-restart", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-vfg" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION),
                           .action = "frame-generation-vfg", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-dlss-mfg" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION),
                           .action = "frame-generation-dlss-mfg", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-dlss-mfg-vfg" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION),
                           .action = "frame-generation-dlss-mfg-vfg", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-frayxel" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION),
                           .action = "frame-generation-frayxel", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-f11" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION),
                           .action = "frame-generation-f11", .language = language});
      scenarios.push_back({.id = "motion-estimator" + suffix, .page = 3, .action = "motion-estimator", .language = language,
                           .width = (language == 14 ? 665.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "amd-flow-feedback" + suffix, .page = 3, .action = "amd-flow-feedback", .language = language,
                           .width = 480.f});
    }
    scenarios.push_back({.id = "carrier-controls-light", .action = "carrier-controls",
                         .theme = ui::ThemeId::FLUENT_LIGHT, .language = 14, .width = 480.f, .font = 22.f});
    scenarios.push_back({.id = "updates-available-en", .page = 3, .action = "updates-available",
                         .language = 1, .width = 450.f});
    scenarios.push_back({.id = "updates-complete-en", .page = 3, .action = "updates-complete", .language = 1});
    for (int language : {1, 14}) {
      const auto suffix = (language == 14 ? "-zh" : "-en");
      scenarios.push_back({.id = std::string("updates-current-highlights") + suffix, .page = 3,
          .action = "updates-current-highlights", .language = language, .width = 450.f});
      scenarios.push_back({.id = std::string("updates-available-highlights") + suffix, .page = 3,
          .action = "updates-available-highlights", .language = language, .width = 450.f});
    }
    scenarios.push_back({.id = "adaptive-resolution", .action = "adaptive-resolution", .language = 1});
    scenarios.push_back({.id = "adaptive-resolution-zh", .action = "adaptive-resolution", .language = 14});
    for (int language : {1, 14}) {
      scenarios.push_back({.id = (language == 1 ? "edit-reuse-enabled-en" : "edit-reuse-enabled-zh"),
                           .action = "edit-reuse-enabled", .language = language, .width = 450.f, .passes = 1});
    }
    for (float width : {450.f, 600.f}) {
      scenarios.push_back({.id = "r7-quality-" + std::to_string(static_cast<int>(width)) + "-common",
                           .action = "r7-common", .width = width});
    }
    scenarios.push_back({.id = "r7-quality-expanded", .action = "r7-expanded", .language = 1});
    scenarios.push_back({.id = "scene-general-expanded-en", .page = 3, .action = "r7-expanded", .language = 1});
    scenarios.push_back({.id = "scene-general-expanded-zh", .page = 3, .action = "r7-expanded", .language = 14});
    for (int language : {1, 14}) {
      const std::string suffix = language == 14 ? "-zh" : "-en";
      scenarios.push_back({.id = "scene-overview" + suffix, .action = "scene-overview", .language = language});
      scenarios.push_back({.id = "scene-upscaling" + suffix, .page = 5, .action = "scene-upscaling", .language = language});
    }
    scenarios.push_back({.id = "r7-control-mask-depth-fine", .action = "r7-depth-fine", .language = 1});
    scenarios.push_back({.id = "control-mask-depth-zh", .action = "r7-depth-fine", .width = 600.f});
    scenarios.push_back({.id = "r7-quality-collapsed", .action = "r7-collapsed"});
    for (unsigned count = 1; count <= 4; ++count) {
      scenarios.push_back({.id = "r7-pass" + std::to_string(count) + (count == 2 ? "-p2" : ""),
                           .page = 1, .action = "r7-expanded", .passes = count,
                           .selected_pass = static_cast<int>(count - 1)});
    }
    scenarios.push_back({.id = "r7-pass2-p1", .page = 1, .action = "r7-expanded"});
    scenarios.push_back({.id = "r7-pass2-narrow-p1", .page = 1, .action = "r7-expanded", .width = 450.f});
    scenarios.push_back({.id = "r7-pass2-narrow-p2", .page = 1, .action = "r7-expanded", .width = 450.f, .selected_pass = 1});
    scenarios.push_back({.id = "r7-pass4-narrow", .page = 1, .action = "r7-expanded", .width = 450.f,
                         .passes = 4, .selected_pass = 3});
    scenarios.push_back({.id = "r7-pass4-collapsed", .page = 1, .action = "r7-collapsed", .width = 600.f,
                         .passes = 4, .selected_pass = 2});
    scenarios.push_back({.id = "r7-results-expanded", .page = 1, .action = "r7-results",
                         .language = 1, .width = 600.f, .selected_pass = 1});
    if (snapshot_mode == "Full") {
      unsigned theme_index = 0;
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string("r7-quality-") + theme.slug, .action = "r7-expanded",
                             .theme = theme.id, .language = (theme_index % 2 == 0 ? 14 : 1), .width = 600.f});
        scenarios.push_back({.id = std::string("r7-pass-") + theme.slug, .page = 1, .action = "r7-expanded",
                             .theme = theme.id, .language = (theme_index++ % 2 == 0 ? 1 : 14),
                             .width = 600.f, .passes = 4, .selected_pass = 3});
      }
      scenarios.push_back({.id = "r7-quality-dpi24-en", .action = "r7-expanded",
                           .language = 1, .width = 450.f, .font = 24.f});
      scenarios.push_back({.id = "r7-pass-dpi24-long", .page = 1, .action = "r7-results",
                           .language = 4, .width = 600.f, .font = 24.f, .passes = 3, .selected_pass = 2});
    }
    for (unsigned count = 1; count <= 4; ++count) {
      for (bool narrow : {false, true}) {
        const std::string id = "r5-monitor-" + std::to_string(count) + (narrow ? "-narrow" : "-wide");
        scenarios.push_back({.id = id, .action = "r5-monitor", .language = (narrow ? 14 : 1), .width = 2100.f,
                             .monitor_passes = count, .monitor_width = (narrow ? 360.f : 1100.f),
                             .monitor_detailed = count >= 3, .monitor_trends = count == 2});
      }
    }
    scenarios.push_back({.id = "r5-monitor-2-narrow-en", .action = "r5-monitor", .language = 1,
                         .width = 2100.f, .monitor_passes = 2, .monitor_width = 360.f, .monitor_trends = true});
    scenarios.push_back({.id = "r5-monitor-2-wide-zh", .action = "r5-monitor", .language = 14,
                         .width = 2100.f, .monitor_passes = 2, .monitor_width = 1100.f, .monitor_trends = true});
    for (int language : {1, 14}) {
      const auto suffix = language == 14 ? "-zh" : "-en";
      scenarios.push_back({.id = std::string("r5-monitor-centered") + suffix, .action = "r5-monitor-centered",
          .theme = ui::ThemeId::TACTICAL_AMBER, .language = language, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 1185.f, .monitor_opacity = 1.f, .font_scale = 2.f, .summary_width = 1970.f});
      scenarios.push_back({.id = std::string("r5-monitor-responsive-medium") + suffix, .action = "r5-monitor-centered",
          .theme = ui::ThemeId::TACTICAL_AMBER, .language = language, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 810.f, .monitor_opacity = 1.f, .font_scale = 1.5f, .summary_width = 1000.f});
      scenarios.push_back({.id = std::string("r5-monitor-responsive-compact") + suffix, .action = "r5-monitor-centered",
          .theme = ui::ThemeId::TACTICAL_AMBER, .language = language, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 430.f, .monitor_opacity = 1.f, .summary_width = 450.f});
      scenarios.push_back({.id = std::string("r5-monitor-native-wide") + suffix, .action = "r5-monitor-centered",
          .theme = ui::ThemeId::TACTICAL_AMBER, .language = language, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 1185.f, .monitor_opacity = 1.f, .font_scale = 2.f, .summary_width = 1970.f,
          .monitor_minimal = true});
      scenarios.push_back({.id = std::string("r5-monitor-native-compact") + suffix, .action = "r5-monitor-centered",
          .theme = ui::ThemeId::TACTICAL_AMBER, .language = language, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 430.f, .monitor_opacity = 1.f, .summary_width = 450.f,
          .monitor_minimal = true});
      scenarios.push_back({.id = std::string("r5-monitor-scaled") + suffix, .action = "r5-monitor", .language = language,
          .width = 2100.f, .font = 18.f, .monitor_passes = 1, .monitor_width = 330.f,
          .font_scale = 2.f, .font_dpi = 1.25f});
      scenarios.push_back({.id = std::string("r5-monitor-minimal-wide") + suffix, .action = "r5-monitor-centered",
          .theme = ui::ThemeId::TACTICAL_AMBER, .language = language, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 1185.f, .monitor_opacity = 1.f, .font_scale = 2.f, .summary_width = 1970.f,
          .monitor_minimal = true});
      scenarios.push_back({.id = std::string("r5-monitor-minimal-compact") + suffix, .action = "r5-monitor-centered",
          .theme = ui::ThemeId::TACTICAL_AMBER, .language = language, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 430.f, .monitor_opacity = 1.f, .summary_width = 450.f,
          .monitor_minimal = true});
      scenarios.push_back({.id = std::string("r5-monitor-minimal-scaled") + suffix, .action = "r5-monitor",
          .language = language, .width = 2100.f, .font = 18.f, .monitor_passes = 1, .monitor_width = 330.f,
          .monitor_opacity = ui::kDefaultMinimalBackgroundOpacity, .font_scale = 2.f, .font_dpi = 1.25f, .monitor_minimal = true});
      scenarios.push_back({.id = std::string("r5-monitor-scaled-missing") + suffix, .action = "r5-monitor", .language = language,
          .width = 2100.f, .font = 18.f, .monitor_passes = 1, .monitor_width = 330.f,
          .font_scale = 2.f, .font_dpi = 1.25f, .missing_metrics = true});
    }
    scenarios.push_back({.id = "r5-monitor-minimal-trends-en", .action = "r5-monitor-centered",
        .theme = ui::ThemeId::TACTICAL_AMBER, .language = 1, .width = 2100.f, .font = 18.f,
        .monitor_passes = 2, .monitor_width = 810.f, .monitor_trends = true, .monitor_opacity = 1.f,
        .font_scale = 1.5f, .summary_width = 1000.f, .monitor_minimal = true});
    for (const auto& theme : ui::kThemes) {
      scenarios.push_back({.id = std::string("r5-monitor-minimal-contrast-") + theme.slug, .action = "r5-monitor",
          .theme = theme.id, .language = 14, .width = 2100.f, .font = 18.f, .monitor_passes = 1, .monitor_width = 330.f,
          .monitor_opacity = 0.f, .font_scale = 2.f, .font_dpi = 1.25f, .monitor_minimal = true});
      scenarios.push_back({.id = std::string("r5-monitor-theme-") + theme.slug, .action = "r5-monitor-centered",
          .theme = theme.id, .language = 14, .width = 2100.f, .font = 18.f,
          .monitor_passes = 2, .monitor_width = 810.f, .monitor_opacity = 1.f, .font_scale = 1.5f, .summary_width = 1000.f});
    }
    scenarios.push_back({.id = "foveated-monitor-en", .action = "r5-monitor-foveated-center", .language = 1,
                         .width = 2100.f, .monitor_passes = 1, .monitor_width = 520.f, .monitor_detailed = true});
    scenarios.push_back({.id = "foveated-monitor-zh", .action = "r5-monitor-foveated-retry", .language = 14,
                         .width = 2100.f, .monitor_passes = 1, .monitor_width = 520.f, .monitor_detailed = true});
    for (float opacity : {0.f, 1.f}) {
      scenarios.push_back({.id = opacity == 0.f ? "r5-monitor-opacity0" : "r5-monitor-opacity100",
                           .action = "r5-monitor", .width = 2100.f, .monitor_passes = 2,
                           .monitor_width = 900.f, .monitor_trends = true, .monitor_opacity = opacity});
    }
    scenarios.push_back({.id = "r5-monitor-trends-detailed", .action = "r5-monitor", .language = 1, .width = 2100.f,
                         .monitor_passes = 4, .monitor_width = 1100.f, .monitor_detailed = true, .monitor_trends = true});
    for (int language : {1, 14}) {
      scenarios.push_back({.id = (language == 1 ? "r6-monitor-position-en" : "r6-monitor-position-zh"),
          .action = "r5-monitor-position", .language = language, .width = 2100.f,
          .monitor_passes = 2, .monitor_width = 640.f});
    }
    if (snapshot_mode == "Full") {
      unsigned index = 0;
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string("r5-monitor-") + theme.slug + "-long-scale",
                             .action = "r5-monitor-long", .theme = theme.id,
                             .language = (index++ % 2 == 0 ? 2 : 14), .width = 2400.f, .font = 24.f,
                             .monitor_passes = 3, .monitor_width = 1100.f, .monitor_detailed = true,
                             .monitor_trends = true});
      }
    }
    for (const int language : {1, 14}) {
      const std::string suffix = (language == 1 ? "-en" : "-zh");
      for (const char* action : {"a-stage-preview", "a-stage-cancel", "a-stage-confirm", "a-stage-direct", "a-stage-escape", "a-stage-reentry",
                                 "a-stage-return-render", "a-stage-return-upscaled",
                                 "a-f6-on", "a-f6-off", "a-checking", "a-active"}) {
        scenarios.push_back({.id = std::string(action) + suffix, .page = 1, .action = action,
                             .language = language, .width = 1100.f});
      }
    }
    scenarios.push_back({.id = "a-stage-narrow", .page = 1, .action = "a-stage-preview", .width = 600.f, .font = 24.f});
    for (const int language : {1, 14}) {
      const std::string suffix = language == 1 ? "-en" : "-zh";
      for (const char* action : {"b-hud-minimal", "b-hud-compact", "b-hud-detailed", "b-hud-trends", "b-hud-edit", "b-hud-hidden", "b-hud-keep", "b-hud-menuclose"}) {
        scenarios.push_back({.id = std::string(action) + suffix, .action = action, .language = language, .width = 1500.f});
      }
    }
    scenarios.push_back({.id = "b-hud-narrow", .action = "b-hud-compact", .width = 620.f, .font = 24.f});
    scenarios.push_back({.id = "b-hud-dpi", .action = "b-hud-detailed", .width = 1800.f, .font = 30.f});
    for (const int language : {1, 14}) {
      const std::string suffix = language == 1 ? "-en" : "-zh";
      scenarios.push_back({.id = "c-hud-single" + suffix, .action = "c-hud-single", .language = language, .width = 1500.f});
      scenarios.push_back({.id = "c-hud-pair" + suffix, .action = "c-hud-pair", .language = language, .width = 1500.f});
      scenarios.push_back({.id = "c-quality-narrow" + suffix, .action = "viewport", .language = language, .width = 640.f, .font = 24.f});
    }
    for (const char* action : {"r3-normal", "r3-yellow", "r3-pending", "r3-recovered",
                               "r3-pass1", "r3-pass2", "r3-pass4", "r3-monitor-open", "r3-monitor-close"}) {
      scenarios.push_back({.id = action, .action = action, .width = 1600.f});
    }
    scenarios.push_back({.id = "r3-monitor-narrow", .action = "r3-monitor-narrow", .width = 700.f});
    scenarios.push_back({.id = "r3-invalid-combination", .page = 1, .action = "cross-stage-backward"});
    scenarios.push_back({.id = "r3-hotkey", .page = 3, .action = "r3-hotkey"});
    scenarios.push_back({.id = "r3-fixed-scale", .action = "r3-fixed-scale"});
    scenarios.push_back({.id = "r3-custom-scale", .page = 1, .action = "r3-custom-scale"});
    for (const auto& theme : ui::kThemes) {
      for (const char* state : {"r3-normal", "r3-yellow", "r3-pending"}) {
        scenarios.push_back({.id = std::string(state) + "-" + theme.slug, .action = state,
                             .theme = theme.id, .width = 1600.f});
      }
    }
    scenarios.push_back({.id = "r2-quality", .action = "r2-quality"});
    scenarios.push_back({.id = "r2-quality-wide-en", .action = "r2-quality", .language = 1, .width = 1400.f});
    scenarios.push_back({.id = "r2-quality-follow", .action = "r2-follow"});
    scenarios.push_back({.id = "r2-pass1", .page = 1, .action = "r2-pass1"});
    scenarios.push_back({.id = "r2-pass2", .page = 1, .action = "r2-pass2"});
    scenarios.push_back({.id = "r2-pass3", .page = 1, .action = "r2-pass3"});
    scenarios.push_back({.id = "r2-pass4-blocked", .page = 1, .action = "r2-pass4"});
    for (const auto& theme : ui::kThemes) {
      scenarios.push_back({.id = std::string("r2-") + theme.slug + "-narrow", .action = "r2-follow",
                           .theme = theme.id, .width = 450.f});
    }
    for (int page : {0, 1, 3}) {
      scenarios.push_back({.id = std::string("r2-reset-") + pages[page], .page = page, .action = "r2-reset-confirm"});
    }
    scenarios.push_back({.id = "restore-all-confirmation", .page = 3, .action = "restore-all-confirmation"});
    scenarios.push_back({.id = "restore-all-confirmation-en-narrow", .page = 3,
                         .action = "restore-all-confirmation", .language = 1, .width = 450.f});
    scenarios.push_back({.id = "quality-viewport", .action = "viewport"});
    scenarios.push_back({.id = "status-details", .action = "status-details"});
    scenarios.push_back({.id = "header-profile-wide", .page = 1, .action = "header-profile-selector",
        .theme = ui::ThemeId::OBSIDIAN, .language = 1, .width = 1080.f});
    scenarios.push_back({.id = "header-profile-narrow", .page = 3, .action = "header-profile-selector",
        .theme = ui::ThemeId::OBSIDIAN, .language = 14, .width = 450.f});
    scenarios.push_back({.id = "monitor-diy-edit-wide", .action = "monitor-diy-edit", .language = 1, .width = 1080.f});
    scenarios.push_back({.id = "monitor-diy-edit-narrow", .action = "monitor-diy-edit", .language = 14, .width = 450.f});
    scenarios.push_back({.id = "issue-report-review-en", .page = 2, .action = "issue-report-review", .language = 1, .width = 1080.f});
    scenarios.push_back({.id = "issue-report-ready-zh", .page = 2, .action = "issue-report-ready", .language = 14, .width = 520.f});
    for (const char* action : {"slot-context", "official-context", "slot-rename", "slot-copy", "slot-export", "slot-import", "slot-clear"}) {
      scenarios.push_back({.id = action, .action = action});
    }
    for (const int language : {1, 14}) {
      const std::string suffix = language == 1 ? "-en" : "-zh";
      scenarios.push_back({.id = "c-slot-context-narrow" + suffix, .action = "slot-context", .language = language, .width = 640.f, .font = 24.f});
      scenarios.push_back({.id = "c-slot-rename-wide" + suffix, .action = "slot-rename", .language = language, .width = 1600.f});
    }
    for (int page = 0; page < 4; ++page) {
      for (const char* state : {"expanded", "collapsed"}) {
        scenarios.push_back({.id = std::string(pages[page]) + "-" + state, .page = page, .action = state});
      }
    }
    for (const auto& [id, page] : {std::pair{"model-dropdown", 0}, {"model-tooltip", 0},
                                  {"preset-library", 0}, {"preset-save", 0}, {"preset-import", 0},
                                  {"preset-export", 0}, {"preset-import-preview", 0},
                                  {"auxiliary-context", 0}, {"auxiliary-tooltip", 0},
                                  {"restore-confirmation", 0}, {"custom-slot-create", 0},
                                  {"pass-independent", 1}, {"pass-first", 1},
                                  {"diagnostics-normal", 2}, {"diagnostics-warning", 2}, {"diagnostics-error", 2}}) {
      scenarios.push_back({.id = id, .page = page, .action = id});
    }
    scenarios.push_back({.id = "pass-render-a-upscaled-b", .page = 1,
                         .action = "cross-stage", .language = 1});
    scenarios.push_back({.id = "pass-render-a-upscaled-b-zh", .page = 1,
                         .action = "cross-stage", .language = 14});
    scenarios.push_back({.id = "pass-resolution-67", .page = 1,
                         .action = "cross-stage-resolution", .language = 1});
    scenarios.push_back({.id = "pass-resolution-67-zh", .page = 1,
                         .action = "cross-stage-resolution", .language = 14});
    scenarios.push_back({.id = "same-stage-resolution", .page = 1,
                         .action = "same-stage-resolution", .language = 1});
    scenarios.push_back({.id = "same-stage-resolution-zh", .page = 1,
                         .action = "same-stage-resolution", .language = 14});
    scenarios.push_back({.id = "render-stage-resolution", .page = 1,
                         .action = "render-stage-resolution", .language = 1});
    scenarios.push_back({.id = "render-stage-resolution-zh", .page = 1,
                         .action = "render-stage-resolution", .language = 14});
    scenarios.push_back({.id = "present-stage-resolution", .page = 1,
                         .action = "present-stage-resolution", .language = 1});
    scenarios.push_back({.id = "present-stage-resolution-zh", .page = 1,
                         .action = "present-stage-resolution", .language = 14});
    scenarios.push_back({.id = "present-resolution-confirm", .page = 0,
                         .action = "present-resolution-confirm", .language = 1});
    scenarios.push_back({.id = "present-resolution-confirm-zh", .page = 0,
                         .action = "present-resolution-confirm", .language = 14});
    scenarios.push_back({.id = "present-passes-confirm", .page = 1,
                         .action = "present-passes-confirm", .language = 1});
    scenarios.push_back({.id = "present-passes-confirm-zh", .page = 1,
                         .action = "present-passes-confirm", .language = 14});
    scenarios.push_back({.id = "gpu-pass-diagnostics", .page = 2,
                         .action = "gpu-pass-diagnostics", .language = 1});
    scenarios.push_back({.id = "gpu-pass-diagnostics-zh", .page = 2,
                         .action = "gpu-pass-diagnostics", .language = 14});
    scenarios.push_back({.id = "gpu-comparison", .page = 2,
                         .action = "gpu-comparison", .language = 1, .doc_role = "gpu-comparison"});
    scenarios.push_back({.id = "gpu-comparison-zh", .page = 2,
                         .action = "gpu-comparison", .language = 14, .doc_role = "gpu-comparison"});
    if (snapshot_mode == "Full") {
      scenarios.push_back({.id = "status-details-narrow", .action = "status-details", .width = 450.f});
      scenarios.push_back({.id = "pass-cross-stage-collapsed-zh", .page = 1, .action = "cross-stage-collapsed"});
      scenarios.push_back({.id = "pass-render2-upscaled2-zh", .page = 1, .action = "cross-stage-four"});
      scenarios.push_back({.id = "pass-backward-stage-zh", .page = 1, .action = "cross-stage-backward"});
      scenarios.push_back({.id = "pass-mixed-present-zh", .page = 1, .action = "cross-stage-present"});
      for (const char* id : {"preset-selected", "preset-rename", "preset-delete-confirmation",
                             "preset-custom-slots", "preset-import-scope", "preset-import-scope-confirmed",
                             "preset-export-actions"}) {
        scenarios.push_back({.id = id, .action = id});
      }
      scenarios.push_back({.id = "issue-report-description", .page = 2, .action = "issue-report-description"});
      // Orthogonal additions reuse the same runner instead of multiplying every axis.
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string(theme.slug) + "-slot-hover", .action = "slot-hover", .theme = theme.id});
        for (int page = 0; page < 4; ++page) {
          scenarios.push_back({.id = std::string(theme.slug) + "-" + pages[page], .page = page, .theme = theme.id});
        }
      }
      // Render all five design directions through the same production fixture.
      // Three are already public themes; Ivory Studio and Crimson Noir remain
      // offline candidates until a product review promotes them.
      for (const auto& theme : ui::kDesignCandidates) {
        scenarios.push_back({.id = std::string(theme.slug) + "-slot-hover", .action = "slot-hover", .theme = theme.id});
        for (const char* action : {"restore-all-confirmation", "model-tooltip", "preset-import-scope", "preset-import-scope-confirmed"}) {
          scenarios.push_back({.id = std::string(theme.slug) + "-" + action,
                               .page = (std::string_view(action) == "restore-all-confirmation" ? 3 : 0),
                               .action = action, .theme = theme.id});
        }
        for (int page = 0; page < 4; ++page) {
          scenarios.push_back({.id = std::string(theme.slug) + "-" + pages[page], .page = page, .theme = theme.id});
        }
        scenarios.push_back({.id = std::string(theme.slug) + "-monitor", .action = "r5-monitor-long", .theme = theme.id,
                             .language = 1, .width = 2100.f, .monitor_passes = 3, .monitor_width = 1100.f,
                             .monitor_detailed = true, .monitor_trends = true});
      }
      for (int language : {1, 4}) {
        for (int page = 0; page < 4; ++page) {
          scenarios.push_back({.id = std::string(ui::kLanguages[language - 1].code) + "-" + pages[page],
                               .page = page, .language = language});
        }
      }
      for (int page = 0; page < 4; ++page) {
        scenarios.push_back({.id = std::string(pages[page]) + "-narrow", .page = page, .width = 450.f});
        scenarios.push_back({.id = std::string(pages[page]) + "-scaled", .page = page, .width = 1200.f, .font = 26.f});
        scenarios.push_back({.id = std::string(pages[page]) + "-viewport-narrow", .page = page,
                             .action = "viewport", .width = 450.f});
      }
    }
  }
  if (include_docs) {
    for (int language : {1, 14}) {
      const std::string suffix = (language == 14 ? "-zh" : "");
      scenarios.push_back({.id = "doc-dlss-sr" + suffix, .action = "r7-dlss-sr",
                           .language = language, .doc_role = "dlss-sr", .passes = 1});
      scenarios.push_back({.id = "doc-fg-route" + suffix, .page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION),
                           .action = "frame-generation-dlss-mfg-vfg", .language = language, .width = 760.f,
                           .font = 22.f, .doc_role = "fg-route"});
      scenarios.push_back({.id = "doc-video-sr" + suffix, .action = "r7-video-sr",
                           .language = language, .doc_role = "video-sr", .passes = 2});
      scenarios.push_back({.id = "doc-sdr-hdr" + suffix, .page = 3, .action = "r7-sdr-hdr",
                           .language = language, .doc_role = "sdr-hdr", .passes = 1});
      scenarios.push_back({.id = "doc-updates" + suffix, .page = 3, .action = "updates-complete",
                           .language = language, .doc_role = "updates"});
      for (const auto& [role, page] : {std::pair{"quality", 0}, {"multipass", 1}, {"results", 0},
                                     {"diagnostics", 2}, {"advanced", 3}, {"presets", 0}}) {
        scenarios.push_back({.id = std::string("doc-") + role + suffix, .page = page,
                             .action = (std::string_view(role) == "presets" ? "preset-save"
                                        : std::string_view(role) == "results" ? "expanded" : "doc-default"),
                             .language = language, .width = (page == 1 ? 1400.f : 827.f), .doc_role = role});
      }
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string("doc-theme-") + theme.slug + suffix,
                             .action = "doc-default", .theme = theme.id, .language = language,
                             .doc_role = std::string("theme-") + theme.slug});
      }
    }
  }
  std::vector<std::string> filters;
  if (const char* filter = std::getenv("NR_NEXUS_UI_SCENARIOS")) {
    std::string remaining(filter);
    while (!remaining.empty()) {
      const auto comma = remaining.find(',');
      std::string token = remaining.substr(0, comma);
      const auto first = token.find_first_not_of(" \t");
      if (first != std::string::npos) {
        token = token.substr(first, token.find_last_not_of(" \t") - first + 1);
        check(std::ranges::any_of(scenarios, [&](const auto& scenario) {
          return scenario.id == token || pages[scenario.page] == token;
        }), "unknown UI snapshot scenario filter");
        filters.push_back(token);
      }
      if (comma == std::string::npos) break;
      remaining.erase(0, comma + 1);
    }
  }
  Json registry{{"schema", "nr-nexus-ui-captures/1"}, {"mode", snapshot_mode},
                {"synthetic", true}, {"expected", Json::array()}, {"captures", Json::array()},
                {"limitations", {"Synthetic fixture, not a game runtime or GPU validation.",
                                  "Fixture system fonts do not include the ReShade icon font; icon glyph fidelity is not certified.",
                                  "Native file dialogs, compatibility editor and IME candidates require their existing native tests.",
                                  "Rename is an inline editor and delete uses an inline consent checkbox; neither is a modal in the production UI.",
                                  "Snapshot scenarios do not execute file rename/delete, preset apply, or custom-slot writes.",
                                  "Reset confirmations are production modals; the report description wizard remains inline.",
                                  "Dedicated report cases collect and pack only isolated synthetic fixture text; the browser, clipboard, screenshot and platform attachment are not executed."}}};
  for (const auto& scenario : scenarios) {
    if (filters.empty() || std::ranges::any_of(filters, [&](const auto& filter) {
      return filter == scenario.id || filter == pages[scenario.page];
    })) registry["expected"].push_back(scenario.id);
  }
  check(!registry["expected"].empty(), "UI snapshot selection is empty");
  runtime::ui_classic_layout = false;
  ui::expand_all_sections = false;
  // The loader regression that precedes capture applied a different synthetic preset.
  manager::undo.clear();
  manager::notice.clear();
  manager::active_name.clear();
  manager::active_settings = Json::object();
  runtime::hook_point = runtime::kHookPresent;
  runtime::stack_passes = 4;
  runtime::pass_follow[0] = false;
  runtime::pass_look_result[0].follow = false;
  runtime::pass_look_result[0].mode = true;
  runtime::look_mode = true;
  const auto drain_workers = [&]() {
    const auto deadline = GetTickCount64() + 10000;
    for (;;) {
      profile::Tick();
      manager::Pump();
      bool preset_busy;
      {
        std::shared_lock lock(manager::worker.mutex);
        preset_busy = manager::worker.busy;
      }
      if (!profile::Busy() && !preset_busy) break;
      check(GetTickCount64() < deadline, "snapshot fixture workers did not finish");
      Sleep(1);
    }
    check(!renodx::addons::dlss5::unicode_input::Busy(), "snapshot must not launch native input worker");
  };
  const auto settle = [&]() {
    // The offline overlay has no swapchain Present. Consume the same completion
    // step as a real game frame before checking an asynchronous route edit.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      runtime::PumpFgConfiguration();
      frame();
      if (!runtime::FgConfigurationPending()) break;
      check(std::chrono::steady_clock::now() < deadline, "FG configuration save did not settle");
      std::this_thread::yield();
    } while (true);
    frame();
    frame();
  };
  const auto& click_in_overlay = click;
  const auto click = [&](Item item) {
    click_in_overlay(item);
    if (runtime::FgConfigurationPending()) settle();
  };
  const auto custom_slot_button = [&](int slot) {
    const auto* window = find("open_presets").window;
    const auto scope = ImHashStr("nr_profiles", 0, ImHashStr("presets", 0, window->ID));
    const auto id = ImHashStr("##custom_slot", 0, ImHashData(&slot, sizeof(slot), scope));
    check(items.contains(id), "snapshot requires the actual fixed-ID custom slot");
    return Item(items.at(id));
  };
  const auto complete_driver_worker = [&](bool draw_page) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      runtime::CompleteDriverSettings();
      if (draw_page) { frame(); }
      std::this_thread::yield();
    } while (ui::driver_settings::state.Busy() && std::chrono::steady_clock::now() < deadline);
    check(!ui::driver_settings::state.Busy(), "the mocked driver profile worker publishes its result");
  };
  for (const auto& scenario : scenarios) {
    if (std::find(registry["expected"].begin(), registry["expected"].end(), scenario.id)
        == registry["expected"].end()) continue;
    const bool round_seven = scenario.action.starts_with("r7-");
    const bool scene_quality = scenario.id == "r7-quality-expanded" || scenario.id == "quality-expanded";
    const bool scene_general = scenario.id.starts_with("scene-general-expanded");
    const bool scene_overview = scenario.action == "scene-overview";
    const bool scene_upscale = scenario.action == "scene-upscaling";
    const bool sr_snapshot = scenario.action == "r7-dlss-sr";
    const bool video_sr_snapshot = scenario.action == "r7-video-sr";
    const bool hdr_snapshot = scenario.action == "r7-sdr-hdr";
    const bool hans_advanced = scenario.id.starts_with("sdr-hdr-hans-advanced");
    namespace hdr = renodx::addons::dlss5::hdr;
    const auto saved_hdr = (hdr_snapshot ? hdr::Snapshot() : hdr::Status{});
    namespace video = renodx::addons::dlss5::sr::video;
    const auto saved_video = (video_sr_snapshot ? video::Snapshot() : video::Observation{});
    const auto saved_vulkan_present = runtime::vulkan_present_seen.load();
    const auto saved_vulkan_ready = runtime::temporal_vulkan_present_ready.load();
    const bool edit_reuse_snapshot = scenario.action == "edit-reuse-enabled";
    const bool updates_snapshot = scenario.action.starts_with("updates-");
    const bool rules_snapshot = scenario.action == "scene-rules";
    const bool report_snapshot = scenario.action == "compatibility-report";
    const bool carrier_snapshot = scenario.action == "carrier-controls";
    const bool fg_panel_snapshot = scenario.action == "frame-generation-restart";
    const bool fg_mfg_frayxel_snapshot = scenario.action == "frame-generation-frayxel";
    const bool fg_mfg_vfg_snapshot = fg_mfg_frayxel_snapshot || scenario.action == "frame-generation-dlss-mfg-vfg";
    const bool fg_dlss_mfg_snapshot = fg_mfg_vfg_snapshot || scenario.action == "frame-generation-dlss-mfg";
    const bool fg_vfg_snapshot = scenario.action == "frame-generation-vfg";
    const bool fg_monitor_snapshot = scenario.action == "frame-generation-f11";
    const bool fg_motion_snapshot = scenario.action == "motion-estimator";
    const bool amd_flow_snapshot = scenario.action == "amd-flow-feedback";
    namespace temporal_client = renodx::addons::dlss5::temporal_backend::client;
    std::shared_ptr<temporal_client::Module> saved_amd_flow_module;
    std::function<void()> restore_hotkey_fixture;
    std::function<void()> restore_floating_fixture;
    update::Snapshot update_evidence;
    const auto sample_highlights = update::internal::ParseHighlights(
        R"({"schema":1,"version":"9.8.7","locales":{"en":["Synthetic first highlight.","Synthetic second highlight.","Synthetic third highlight."],"zh-Hans":["合成第一项速览。","合成第二项速览。","合成第三项速览。"]}})", "9.8.7");
    std::optional<ui::driver_settings::State> saved_carrier_state;
    if (carrier_snapshot) {
      auto& control = ui::driver_settings::state;
      // Reopening diagnostics on the previous page may have queued a profile read.
      // Finish it without drawing the old page or consuming an unverified write.
      if (control.Busy()) {
        check(!control.pending->kind && !control.pending->management && !control.RestoringGlobal(),
              "the synthetic Carrier panel cannot replace a pending driver edit");
        complete_driver_worker(false);
      }
      saved_carrier_state.emplace(std::move(control));
      // Keep the menu's synthetic read and write paths. A profile selection
      // must never dispatch a real per-executable driver edit.
      control = {.read = saved_carrier_state->read, .write = saved_carrier_state->write,
          .write_endpoint = [](driver::Endpoint, const driver::Snapshot&, driver::Kind, std::optional<uint32_t>) -> int32_t {
            return -1;
          },
          .endpoint = (scenario.language == 14 ? driver::Endpoint::SOURCE : driver::Endpoint::OUTPUT),
          .snapshot = {.status = 0, .vsync = {driver::kVsyncOn, false, 0}, .fps = {116, false, 0},
              .source_pid = 4242, .source_status = 0, .source_fps = {0, false, 0},
              .source_vsync = {driver::kVsyncOff, false, 0},
              .source_profile = {.access = driver::Access::SHARED, .pid = 4242,
                  .vrr_mode = {0, false, 0}, .vrr_override = {0, false, 0},
                  .vrr_request = {1, false, 0}, .vrr_state = {0, false, 0}},
              .output_profile = {.access = driver::Access::DEDICATED, .pid = 8484,
                  .vrr_mode = {1, false, 0}, .vrr_override = {1, false, 0},
                  .vrr_request = {0, false, 0}, .vrr_state = {1, false, 0}}}};
      carrier_panel.emplace();
      using namespace renodx::addons::dlss5::bridge;
      SourceTuningValues defaults{};
      for (size_t i = 0; i < defaults.size(); ++i) defaults[i] = SourceTuningDefault(static_cast<SourceTuningField>(i));
      carrier_panel->tuning.Initialize(0xa000, defaults, defaults);
      if (scenario.language == 1) {
        carrier_sr_fixture = {.state = video::State::ACTIVE, .input_width = 1920, .input_height = 1080,
            .output_width = 3840, .output_height = 2160, .before = 1, .accepted = 16,
            .sr_motion = "nvof", .sr_depth = "current_or_plane", .reason = "active",
            .carrier = {42, 2, 3, 16}, .accepted_ns = 500};
      }
    }
    if (updates_snapshot) {
      update_evidence.addon_directory = LR"(C:\Example Game\Addons)";
      if (scenario.action == "updates-checking") {
        update_evidence.check_state = update::CheckState::CHECKING;
        update_evidence.busy = true;
      } else if (scenario.action == "updates-error") {
        update_evidence.settings.auto_check = false;
        update_evidence.check_state = update::CheckState::FAILED;
        update_evidence.check_error = {.code = update::Error::NETWORK, .os_code = 12007};
      } else {
        auto release = UpdateUiRelease();
        if (scenario.action == "updates-current-highlights") {
          release->version = NR_NEXUS_VERSION;
          update_highlights_fixture = &sample_highlights;
        } else if (scenario.action == "updates-available-highlights") {
          release->version = "65535.0.0";
          release->highlights = sample_highlights;
        }
        update_evidence.release = release;
        update_evidence.check_state = (scenario.action == "updates-current-highlights"
            ? update::CheckState::UP_TO_DATE : update::CheckState::UPDATE_AVAILABLE);
        update_evidence.settings.download_directory = LR"(C:\Downloads\NR Nexus)";
        if (scenario.action == "updates-downloading") {
          update_evidence.download_state = update::DownloadState::DOWNLOADING;
          update_evidence.downloaded_bytes = 1966080;
          update_evidence.download_size = update_evidence.release->asset->size;
          update_evidence.busy = true;
        } else if (scenario.action == "updates-complete") {
          update_evidence.download_state = update::DownloadState::COMPLETED;
          update_evidence.completed_path = update_evidence.settings.download_directory / update_evidence.release->asset->name;
          update_evidence.settings.download_directory = LR"(C:\Next Download)";
        }
      }
      update_fixture = &update_evidence;
    }
    const bool saved_adaptive_enabled = runtime::nr_adaptive_enabled.load();
    const float saved_adaptive_target = runtime::nr_adaptive_target_fps.load();
    const float saved_adaptive_minimum = runtime::nr_adaptive_min_scale.load();
    const uint32_t saved_adaptive_levels = runtime::nr_adaptive_selected_levels.load();
    const bool saved_adaptive_limited = runtime::nr_adaptive_limited_residency.load();
    const uint32_t saved_adaptive_strategy = runtime::adaptive_feature_mode.load();
    const bool motion_snapshot = scenario.action == "r7-depth-fine";
    const bool saved_motion_enabled = runtime::control_mask_motion_enabled.load();
    const float saved_motion_start = runtime::control_mask_motion_start.load();
    const float saved_motion_end = runtime::control_mask_motion_end.load();
    std::vector<std::pair<const runtime::Setting*, float>> round_seven_restore;
    if (round_seven || edit_reuse_snapshot) {
      for (const runtime::SettingGroup group : {runtime::SettingGroup(runtime::kCoreSettings),
               runtime::SettingGroup(runtime::kStrengthSettings),
               runtime::SettingGroup(runtime::kLookSettings), runtime::SettingGroup(runtime::kLookResultSettings),
               runtime::SettingGroup(runtime::kPassLookResultSettings), runtime::SettingGroup(runtime::kHookPointSettings),
               runtime::SettingGroup(runtime::kDlssSrSettings), runtime::SettingGroup(runtime::kHdrSettings),
               runtime::SettingGroup(runtime::kPerformanceSettings), runtime::SettingGroup(runtime::kStackingSettings)}) {
        for (const auto* setting : group) {
          round_seven_restore.emplace_back(setting, setting->Get());
          setting->Store(setting->fallback);
        }
      }
    }
    const auto profile_state_before = profile::state;
    const auto saved_dx11_route = runtime::dx11_route.load();
    const bool saved_dx11_swapchain = runtime::d3d11_swapchain_seen.load();
    const bool saved_dx12_swapchain = runtime::d3d12_swapchain_seen.load();
    const bool saved_dx12_present = runtime::d3d12_present_seen.load();
    if (scene_quality || scene_general || scene_overview || scene_upscale) {
      // Keep the DX12 receipt scenarios separate. These two Quality views show a native DX11 session.
      runtime::dx11_route = runtime::kDx11RouteNative;
      runtime::d3d11_swapchain_seen = true;
      runtime::d3d12_present_seen = false;
      runtime::d3d12_swapchain_seen = false;
      if (!round_seven) {
        for (const auto* setting : {&runtime::kSetUnifiedDlssSr, &runtime::kSetDlssSrMode, &runtime::kSetSceneFeed,
                                    &runtime::kSetDlssSrUnifiedRatio, &runtime::kSetDlssSrGlobalRatio}) {
          round_seven_restore.emplace_back(setting, setting->Get());
        }
      }
      runtime::kSetUnifiedDlssSr.Store(1.f);
      runtime::kSetDlssSrUnifiedRatio.Store(1.f);
      runtime::kSetDlssSrGlobalRatio.Store(0.f);
      runtime::kSetDlssSrMode.Store(scenario.language == 14 ? 6.f : 0.f);
      runtime::kSetSceneFeed.Store(1.f);
    }
    monitor_fixture = nullptr;
    synthetic_monitor_standalone = false;
    synthetic_monitor_independent = false;
    synthetic_monitor_summary_width = 0.f;
    hud_fixture = false;
    independent_hud_fixture = false;
    runtime::monitor_requested = false;
    runtime::ui_monitor_edit_requested = false;
    // Reopening the host menu restores this preference even if the window is currently hidden.
    runtime::monitor_visible_preference = false;
    runtime::monitor_snapshot = {};
    runtime::monitor_observation_epoch.fetch_add(1);
    runtime::stage_edit::pending = false;
    runtime::stage_edit::error.clear();
    runtime::stage_edit::notice.clear();
    runtime::stage_edit::undo.clear();
    runtime::resolution_edit::Cancel();
    runtime::resolution_edit::undo.clear();
    runtime::resolution_edit::redo.clear();
    runtime::resolution_edit_request = renodx::addons::dlss5::presets::Json::object();
    synthetic_monitor_state = {};
    runtime::ui_runtime_monitor_state.open = false;
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty()) ImGui::ClosePopupToLevel(0, true);
    io.AddMousePosEvent(-100.f, -100.f);
    runtime::ui_theme_choice = scenario.theme;
    runtime::ui_language_choice = scenario.language;
    runtime::RefreshUiLanguage();
    const auto production_page = [&] {
      using Page = ui::menu_navigation::Page;
      if (scenario.action == "six-page" || scenario.action == "floating-host" || scenario.action == "gamepad-host"
          || scenario.action == "concept-glass" || scenario.action == "overview-gauge"
          || scenario.action == "overview-window-hint" || scenario.action.starts_with("overview-community")
          || scenario.action == "welcome"
          || scenario.action == "scene-summary"
          || scenario.action == "tab-motion") return static_cast<Page>(scenario.page);
      if (scene_overview) return Page::OVERVIEW;
      if (scene_upscale) return Page::UPSCALING;
      if (sr_snapshot || video_sr_snapshot) return Page::UPSCALING;
      if (carrier_snapshot) return Page::GENERAL;
      if (scenario.action.starts_with("updates-")) return Page::DIAGNOSTICS;
      if (scenario.action.starts_with("profile") || scenario.action.starts_with("preset")
          || scenario.action.starts_with("slot-") || scenario.action.starts_with("auxiliary-")
          || scenario.action == "official-context" || scenario.action == "custom-slot-create"
          || scenario.action == "restore-confirmation" || scenario.action == "status-details" || scenario.action == "monitor-diy-edit"
          || scenario.id.find("presets") != std::string::npos) return Page::OVERVIEW;
      if (scenario.page == 0 || scenario.page == 1) return Page::NEURAL_RENDERING;
      return static_cast<Page>(scenario.page);
    }();
    runtime::ui_menu_page = static_cast<int>(fg_panel_snapshot ? ui::menu_navigation::Page::OVERVIEW : production_page);
    runtime::ui_return_page.reset();
    runtime::ui_open_motion_settings = false;
    runtime::ui_open_driver_settings = false;
    struct UnboundDxgiChain final : IDXGISwapChain {
      unsigned live_rate_reads = 0;
      std::optional<renodx::addons::dlss5::temporal_backend::dlss_mfg::LiveRateStatus> rate;
      std::optional<renodx::addons::dlss5::fg_route_recommendation::RetiredStreamlineTrial> retired_trial;
      HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (out == nullptr) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDXGIObject) && iid != __uuidof(IDXGIDeviceSubObject)
            && iid != __uuidof(IDXGISwapChain)) return E_NOINTERFACE;
        *out = static_cast<IDXGISwapChain*>(this);
        AddRef();
        return S_OK;
      }
      ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
      ULONG STDMETHODCALLTYPE Release() override { return 1; }
      HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID key, UINT bytes, const void* data) override {
        if (key != runtime::kRetiredStreamlineTrial || !data
            || bytes != sizeof(renodx::addons::dlss5::fg_route_recommendation::RetiredStreamlineTrial)) return E_NOTIMPL;
        std::memcpy(&retired_trial.emplace(), data, bytes);
        return S_OK;
      }
      HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID key, UINT* bytes, void* data) override {
        if (key == runtime::kRetiredStreamlineTrial && retired_trial && bytes && data && *bytes >= sizeof(*retired_trial)) {
          *bytes = sizeof(*retired_trial);
          std::memcpy(data, &*retired_trial, *bytes);
          return S_OK;
        }
        if (key == renodx::addons::dlss5::temporal_backend::dlss_mfg::LIVE_RATE_DXGI) {
          ++live_rate_reads;
          if (rate && data && bytes && *bytes >= sizeof(*rate)) {
            *bytes = sizeof(*rate);
            std::memcpy(data, &*rate, sizeof(*rate));
            return S_OK;
          }
        }
        return DXGI_ERROR_NOT_FOUND;
      }
      HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID, void**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL*, IDXGIOutput**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
    };
    std::optional<UnboundDxgiChain> fg_native;
    std::unique_ptr<OutputRuntimeFixture> sr_runtime;
    std::optional<OutputRuntimeFixture> fg_runtime;
    namespace report_feed = renodx::addons::dlss5::scene_feed;
    namespace report_db = report_feed::database;
    namespace report_ui = runtime::compatibility_report;
    std::unique_ptr<OutputRuntimeFixture> report_output;
    const report_db::ViewProvider* previous_provider = nullptr;
    bool previous_feed = false;
    if (rules_snapshot || report_snapshot) {
      check(runtime::issue_report::step.load() == report_ui::Step::kClosed && !runtime::issue_report::worker_active.load(),
            "the isolated report panel starts without an active report");
      if (rules_snapshot) {
        static const report_db::ViewProvider provider{.share = [] {
          static const auto view = std::make_shared<const report_db::View>(report_db::View{
              .game_id = "sample-game", .api = "dx12", .route = "carrier",
              .fields = {{.field = "depth", .method = "depth.copy", .state = "confirmed", .source = "shared",
                          .score = 98, .route = "bridge", .layout = "1122334455667788"},
                         {.field = "motion", .method = "motion.decode", .state = "learning", .source = "local",
                          .score = 74, .en = "Check whether TAA is enabled in the game.", .zh = "请检查游戏中是否已开启 TAA。",
                          .missing = true, .route = "carrier", .layout = "aabbccddeeff0011"}},
              .data_version = 12, .pending_version = 13});
          return view;
        }};
        previous_feed = report_feed::enabled.exchange(true);
        previous_provider = report_db::view_provider.exchange(&provider);
        report_output = std::make_unique<OutputRuntimeFixture>();
        check(static_cast<bool>(report_output->output), "the rule panel has an isolated mock output");
      } else {
        // Seed only the in-memory editor. Collection, file and Shell actions
        // stay untouched, including when the dashboard runs without a GPU.
        runtime::issue_report::step = report_ui::Step::kCompatibility;
        auto& editor = report_ui::editor;
        editor = {};
        editor.manual = true; // The retained v1 editor has its own published preview.
        auto& input = editor.report;
        input.id = "community-2026-01-02-sample";
        input.date = "2026-01-02";
        input.game_id = "sample-game";
        input.api = "dx12";
        input.route = "carrier";
        input.gpu = "Sample GPU";
        input.driver = "1.0";
        input.scene_feed = input.nr_requested = true;
        input.results[0] = {.status = report_ui::submission::Status::PASSED, .motion = "nvof", .depth = "discovered"};
        input.rules = Json::parse(R"([{
          "rule_id":"sample-motion","revision":1,"game_id":"sample-game","game_build":null,"engine":"Sample",
          "api":"dx12","route":"carrier","layout":"aabbccddeeff0011","match":{},"settings":[],"sources":[],"history":[],
          "fields":[{"field":"motion","method":"motion.decode","format":34,"value":"plain/uv/x-/y-","words":[],
                     "confidence":{"score":0,"state":"learning","source":"local","evidence_ids":[],
                                   "verified_sessions":0,"layout":"aabbccddeeff0011","last_verified_at":null,"contradictions":0}}]
        }])");
        input.notes = scenario.language == 14 ? "DemoPlayer 在关闭 TAA 后使用运动估算。" : "DemoPlayer used motion estimation with TAA off.";
        std::memcpy(editor.game_id, input.game_id.c_str(), input.game_id.size() + 1);
        std::memcpy(editor.notes, input.notes.c_str(), input.notes.size() + 1);
      }
      draw_scene_report = [&] {
        if (report_output) {
          const auto output = report_output->output;
          const auto now = runtime::SteadyNowNs();
          const auto sequence = static_cast<uint64_t>(ImGui::GetFrameCount());
          const report_feed::Frame base{.output = output, .source = {.source = 5, .generation = 1, .sequence = sequence},
                                        .time = {.ticks = now, .clock = 1}, .region = {.width = 1920, .height = 1080}};
          const auto plan = report_feed::Resolve(base, {.nr = true, .allow_estimation = true},
              {.depth = true, .exact_view = true, .depth_source = report_feed::Source::DISCOVERED});
          report_feed::Observe(base, output.generation, plan, now);
          report_feed::Record(output, output.generation, sequence, report_feed::Consumer::NR,
                              report_feed::Source::NVOF, report_feed::Source::DISCOVERED);
        }
        runtime::DrawIssueReport(report_output.get());
      };
    }
    fg_panel::Settings saved_fg_confirmation;
    decltype(runtime::independent_fg_saved.parameters) saved_fg_parameters;
    decltype(runtime::independent_fg_saved.expected) saved_fg_disk_expected;
    int64_t saved_fg_disk_check_ns = 0;
    bool saved_fg_disk_observed = false;
    const auto wait_for_fg_disk = [&](std::optional<uint32_t> expected = std::nullopt,
                                     fg_panel::SettingState fg_panel::Settings::* field = &fg_panel::Settings::engine) {
      for (int attempt = 0; attempt < 250; ++attempt) {
        runtime::PumpFgConfiguration();
        {
          std::shared_lock lock(runtime::independent_fg_saved.mutex);
          const auto& saved = runtime::independent_fg_saved.values.*field;
          if (expected ? (saved.confirmed == expected && !saved.awaiting_disk && !saved.save_failed)
                       : !runtime::independent_fg_saved.disk_check_running) {
            return true;
          }
        }
        if (expected) {
          // The test shim writes synchronously; exercise the real observer
          // without sleeping through its production cadence on a stale read.
          runtime::ObserveIndependentFgConfigurationFile(runtime::SteadyNowNs() + 1'100'000'000);
        }
        Sleep(2);
      }
      if (expected) {
        std::shared_lock lock(runtime::independent_fg_saved.mutex);
        const auto& saved = runtime::independent_fg_saved.values.*field;
        const auto confirmed = (saved.confirmed ? std::to_string(*saved.confirmed) : "none");
        std::fprintf(stderr, "%s INI confirmation: expected=%u confirmed=%s awaiting=%d failed=%d worker=%d\n",
                     scenario.id.c_str(), *expected, confirmed.c_str(), saved.awaiting_disk, saved.save_failed,
                     runtime::independent_fg_saved.disk_check_running);
      }
      return false;
    };
    constexpr std::array fg_settings{&runtime::kSetIndependentFg, &runtime::kSetIndependentDxgiBackend,
                                     &runtime::kSetMotionEstimator, &runtime::kSetNvofInputWidth,
                                     &runtime::kSetNvofAnalysisSize, &runtime::kSetNvofSourcePercent,
                                     &runtime::kSetSceneFeed,
                                     &runtime::kSetIndependentVfgMultiplier, &runtime::kSetIndependentVfgModel, &runtime::kSetIndependentVfgInferenceBackend, &runtime::kSetIndependentVfgFlowShortSide,
                                     &runtime::kSetIndependentVfgDynamic, &runtime::kSetIndependentVfgDynamicMaximum,
                                     &runtime::kSetIndependentFgDynamicTarget,
                                     &runtime::kSetIndependentXeFGDynamic, &runtime::kSetIndependentXeFGDynamicMaximum,
                                     &runtime::kSetIndependentVfgTargetLimit, &runtime::kSetIndependentXeFGTargetLimit,
                                     &runtime::kSetXeFGTensorCore,
                                     &runtime::kSetFgInput, &runtime::kSetNativeReflexToXeLL,
                                     &runtime::kSetDlssMfgModel, &runtime::kSetDlssMfgMultiplier,
                                     &runtime::kSetDlssMfgDynamic, &runtime::kSetDlssMfgDynamicTarget,
                                     &runtime::kSetDlssMfgDynamicMaximum, &runtime::kSetStreamlineLimiter,
                                     &runtime::kSetStreamlineLimitFps, &runtime::kSetAmdFlowRefinement};
    const size_t fg_setting_count = fg_settings.size() - (amd_flow_snapshot ? 0 : 1);
    const bool nvof_requested = fg_panel_snapshot && scenario.language == 1;
    const float fixture_engine = (fg_monitor_snapshot ? static_cast<float>(fg_panel::Engine::INTEL_XEFG)
        : fg_dlss_mfg_snapshot ? static_cast<float>(fg_panel::Engine::NVIDIA_DLSS_MFG)
        : fg_vfg_snapshot ? static_cast<float>(fg_panel::Engine::NVIDIA_VFG) : static_cast<float>(fg_panel::Engine::AMD_FSR));
    const std::array requested_fg_settings{1.f, fixture_engine, (nvof_requested ? 1.f : 0.f), 960.f, 0.f, 50.f,
                                          (fg_panel_snapshot || fg_vfg_snapshot || fg_mfg_vfg_snapshot ? 0.f : 1.f),
                                          runtime::kSetIndependentVfgMultiplier.fallback, runtime::kSetIndependentVfgModel.fallback, runtime::kSetIndependentVfgInferenceBackend.fallback, runtime::kSetIndependentVfgFlowShortSide.fallback,
                                          0.f, runtime::kSetIndependentVfgDynamicMaximum.fallback, 0.f,
                                          0.f, runtime::kSetIndependentXeFGDynamicMaximum.fallback, 0.f, 0.f,
                                          0.f, 0.f, 0.f, 0.f, 3.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
    std::array<float, fg_settings.size()> saved_fg_settings{};
    std::array<std::array<char, 32>, fg_settings.size()> saved_fg_ini{};
    std::optional<std::string> saved_xefg_multiplier_ini;
    std::optional<std::string> saved_xefg_high_multiplier_pacing_ini;
    float saved_xefg_multiplier = 1.f;
    float saved_xefg_high_multiplier_pacing = 0.f;
    if (fg_panel_snapshot || fg_vfg_snapshot || fg_dlss_mfg_snapshot || fg_monitor_snapshot || fg_motion_snapshot || amd_flow_snapshot) {
      check(wait_for_fg_disk(), "wait for the prior snapshot's settings reader");
      {
        std::shared_lock lock(runtime::independent_fg_saved.mutex);
        saved_fg_confirmation = runtime::independent_fg_saved.values;
        saved_fg_parameters = runtime::independent_fg_saved.parameters;
        saved_fg_disk_expected = runtime::independent_fg_saved.expected;
        saved_fg_disk_check_ns = runtime::independent_fg_saved.next_disk_check_ns.load();
        saved_fg_disk_observed = runtime::independent_fg_saved.initial_disk_observed;
      }
      // Each synthesized game starts with its own on-disk settings, not with
      // save acknowledgements (or an in-flight expectation) from another scene.
      {
        std::unique_lock lock(runtime::independent_fg_saved.mutex);
        runtime::independent_fg_saved.values = {};
        runtime::independent_fg_saved.parameters = {};
        runtime::independent_fg_saved.expected = {};
        runtime::independent_fg_saved.initial_disk_observed = false;
        runtime::independent_fg_saved.next_disk_check_ns.store(0);
        ++runtime::independent_fg_saved.revision;
      }
      for (size_t index = 0; index < fg_setting_count; ++index) {
        const auto* setting = fg_settings[index];
        saved_fg_settings[index] = setting->Get();
        auto& value = saved_fg_ini[index];
        GetPrivateProfileStringA(runtime::kConfigSection, setting->key, "", value.data(),
                                 static_cast<DWORD>(value.size()), ".\\ReShade.ini");
        setting->Store(requested_fg_settings[index]);
        if (renodx::addons::dlss5::fg_route_config::Groups(setting->key)) {
          const auto raw = setting->f ? renodx::addons::dlss5::fg_route_config::FloatValue(setting->Get())
                                      : std::to_string(static_cast<uint32_t>(setting->Get()));
          check(WritePrivateProfileStringA(runtime::kConfigSection, setting->key, raw.c_str(), ".\\\\ReShade.ini") != FALSE,
                "seed the pre-existing game profile before the cold load");
        } else {
          setting->Persist();
        }
      }
      // Seed both the settings and the normalized route as a new game configuration would.
      const auto seed = renodx::addons::dlss5::fg_route_config::Route{static_cast<uint32_t>(fixture_engine),
          static_cast<uint32_t>(runtime::kSetDlssMfgModel.Get())};
      runtime::LoadConfiguration();
      runtime::ui_theme_choice = scenario.theme;
      runtime::ui_language_choice = scenario.language;
      runtime::RefreshUiLanguage();
      const auto loaded = runtime::ReadFgRouteIntent().route;
      if (loaded.backend != seed.backend || (loaded.backend == 3 && loaded.model != seed.model))
        std::fprintf(stderr, "scenario=%s seeded=%u/%u loaded=%u/%u\n", scenario.id.c_str(), seed.backend, seed.model, loaded.backend, loaded.model);
      check(loaded.backend == seed.backend && (loaded.backend != 3 || loaded.model == seed.model),
            "the cold load sees the algorithm and active model seeded for this window");
      if (fg_dlss_mfg_snapshot) {
        fg_native.emplace();
      }
      fg_runtime.emplace(true, fg_native ? &*fg_native : nullptr);
      overlay_runtime_fixture = &*fg_runtime;
      check(static_cast<bool>(fg_runtime->output), "FG UI fixture resolves the current mock output");
      const auto now = runtime::SteadyNowNs();
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        const auto [entry, inserted] = runtime::present_streams.try_emplace(
            reinterpret_cast<const void*>(fg_runtime->output.swapchain));
        check(inserted, "FG snapshot must own its synthetic stream");
        auto& stream = entry->second;
        stream.application_output = fg_runtime->output;
        stream.temporal_fg_owner = true;
        if (fg_monitor_snapshot) stream.temporal_registered_frontend = fg_runtime->output.swapchain;
        stream.temporal_fg_status = renodx::addons::dlss5::temporal_backend::WindowResult::WARMING;
        stream.temporal_fg_status_ns = now;
        stream.temporal_fg_ui = {.current_output = true, .owner = fg_panel::Owner::NEXUS_FSR,
                                 .availability = fg_panel::Availability::ATTACHED,
                                 .installed_engine = fg_panel::Engine::AMD_FSR, .enabled = true};
        stream.temporal_fg_ui.route_api = fg_panel::Runtime::Api::DX12;
        if (fg_dlss_mfg_snapshot) {
          stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_DLSS_MFG;
          stream.temporal_fg_ui.installed_engine = fg_panel::Engine::NVIDIA_DLSS_MFG;
          stream.temporal_fg_ui.dlss = fg_panel::DlssMfgChoice{0, 3};
        }
        if (fg_vfg_snapshot) {
          stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_VFG;
          stream.temporal_fg_ui.installed_engine = fg_panel::Engine::NVIDIA_VFG;
          stream.temporal_fg_ui.vfg_loaded_model = 1u;
          stream.temporal_fg_ui.vfg_loaded_inference_backend = 0u;
          stream.temporal_fg_ui.vfg_applied_multiplier = 2u;
        }
        if (fg_monitor_snapshot) {
          namespace backend = renodx::addons::dlss5::temporal_backend;
          stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_XEFG;
          stream.temporal_fg_ui.installed_engine = fg_panel::Engine::INTEL_XEFG;
          stream.temporal_xefg_ui.emplace().pacing_owner = backend::PacingOwner::NEXUS;
        }
        if (fg_motion_snapshot || amd_flow_snapshot) {
          namespace temporal = renodx::addons::dlss5::temporal_backend;
          // The active grid requires a current guide receipt. No GPU work is submitted.
          struct MotionReceiptFence final : ID3D12Fence {
            ULONG references = 1;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
            ULONG STDMETHODCALLTYPE Release() override {
              const ULONG remaining = --references;
              if (remaining == 0) delete this;
              return remaining;
            }
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
            UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return 1; }
            HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Signal(UINT64) override { return E_NOTIMPL; }
          };
          stream.temporal_epoch = 1;
          stream.temporal_source.pair.current.source.sequence = 1;
          auto& delivery = stream.temporal_delivery;
          delivery.fence.Attach(new MotionReceiptFence);
          delivery.value = 1;
          delivery.guides = {.result = temporal::Result::READY, .source_generation = 1, .source_sequence = 1, .motion_ready = true};
          if (amd_flow_snapshot) {
            delivery.motion_source = temporal::MotionSourceDx12::AMD_ESTIMATED;
            delivery.amd_analysis = {.grid = {960, 544}, .x = 8, .y = 16, .width = 1904, .height = 1048};
          } else {
            delivery.motion_source = temporal::MotionSourceDx12::NV_ESTIMATED;
            delivery.nvof = {.result = temporal::Result::READY};
            delivery.nvof_settings = {.supported_grids = 4 | 2 | 1, .initialized_grid = 4, .input = {960, 544}};
          }
        }
      }
      if (fg_monitor_snapshot) {
        // The application cadence is available while the owner's accepted rate is still warming up.
        for (int index = 96; index >= 0; --index) {
          fixture_rate::ObservePresent(fg_runtime->output, now - index * 22'222'222LL);
        }
        independent_hud_fixture = true;
        runtime::monitor_requested = true;
        runtime::hud_overlay_open = false;
        runtime::profile_feedback_until_ns = 0;
      }
    }
    // The former Quality and Multi-Pass scenarios now share one NR page. Only Pass 1 draws the base editor.
    runtime::ui_selected_pass = (scenario.page == 1 && scenario.action != "pass-first" && scenario.action != "r2-pass1") ? 1 : 0;
    runtime::hook_point = runtime::kHookPresent;
    runtime::stack_passes = 4;
    runtime::preset = 0;
    // Earlier profile and monitor scenarios can restore inheritance. Recreate
    // the documented editing state for each language before measuring it.
    if (scenario.doc_role == "multipass") {
      runtime::pass_follow[0] = false;
      runtime::pass_look_result[0].follow = false;
      runtime::pass_look_result[0].mode = true;
    } else if (scenario.doc_role == "results") {
      runtime::look_mode = true;
    }
    renodx::addons::dlss5::gpu_timers::comparison.Reset();
    renodx::addons::dlss5::gpu_timers::comparison_result = {};
    if (scenario.action == "gpu-comparison") {
      runtime::hook_point = runtime::kHookUpscaled;
      runtime::stack_passes = 2;
      runtime::vulkan_present_seen = false;
      runtime::stage_source_rr = false;
    }
    if (scenario.action == "gpu-pass-diagnostics" || scenario.action == "status-details" || scenario.action == "monitor-diy-edit") {
      namespace timers = renodx::addons::dlss5::gpu_timers;
      for (auto& timing : timers::stage_stats) timing = {};
      auto& sample = timers::stage_stats[1];
      sample.total_us = 1500;
      sample.eval_us = 1000;
      sample.own_us = 500;
      sample.width = 3840;
      sample.height = 2160;
      sample.valid = true;
      sample.state = timers::SampleState::VALID;
      sample.samples = 4;
      sample.measured_ns = timers::NowNs();
      sample.passes[0] = {.id = 0, .model = 1, .width = 3840, .height = 2160,
          .output_width = 3840, .output_height = 2160, .encode_us = 60, .eval_us = 750,
          .resolve_us = 100, .look_us = 40, .total_us = 930, .look_measured = true,
          .state = timers::SampleState::VALID};
      sample.passes[1] = {.id = 1, .model = 2, .width = 2573, .height = 1447,
          .output_width = 2573, .output_height = 1447, .encode_us = 30, .eval_us = 250,
          .resolve_us = 80, .total_us = 380, .state = timers::SampleState::VALID};
      sample.passes[2].id = 2;  // Planned but not executed: never draw a zero timing.
      timers::stage_stats[2].state = timers::SampleState::REPLAYED;
      timers::stats = {};
    }
    for (uint32_t pass = 0; pass < 3; ++pass) {
      runtime::pass_stage[pass] = 0;
      runtime::pass_preset[pass] = 0;
      runtime::pass_resolution_mode[pass] = 0;
      runtime::pass_resolution_scale[pass] = 1.f;
    }
    const bool resolution_confirmation = scenario.action == "present-resolution-confirm"
        || scenario.action == "present-passes-confirm";
    if (resolution_confirmation) {
      runtime::d3d12_present_seen = true;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOn;
      runtime::native_fg_public_off = false;
      runtime::native_fg_owns = true;
      runtime::auto_fg_fallback_active = false;
      runtime::experimental_native_prefg_resolution = false;
      runtime::experimental_present_chain = false;
      runtime::direct_runtime_requirements.dual_models = true;
      runtime::hook_point = runtime::kHookPresent;
      runtime::stack_passes = (scenario.page == 0 ? 2u : 1u);
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = (scenario.page == 0 ? 1.f : .67f);
      runtime::pass_stage[0] = 3;
      runtime::pass_resolution_mode[0] = 2;
      runtime::pass_resolution_scale[0] = 1.f;
      runtime::stage_telemetry[2].width = 1920;
      runtime::stage_telemetry[2].height = 1080;
    }
    if (round_seven) {
      runtime::hook_point = (video_sr_snapshot ? runtime::kHookPresent : runtime::kHookRender);
      runtime::preset = 1;
      runtime::stack_passes = scenario.passes;
      runtime::ui_selected_pass = scenario.selected_pass;
      runtime::look_mode = scenario.action != "r7-common";
      if (scenario.action == "r7-depth-fine") {
        runtime::control_mask_enabled = true;
        runtime::control_mask_mode = runtime::kControlMaskDepthFar;
        runtime::control_mask_depth_near = 0.99989f;
        runtime::control_mask_depth_far = 0.99997f;
        runtime::control_mask_motion_enabled = true;
        runtime::control_mask_motion_start = 2.f;
        runtime::control_mask_motion_end = 16.f;
      }
      for (unsigned pass = 0; pass < 3; ++pass) {
        runtime::pass_follow[pass] = true;
        runtime::pass_look_result[pass].follow = scenario.action != "r7-results";
        runtime::pass_look_result[pass].mode = true;
      }
      if (scenario.action == "r7-results") {
        runtime::kLookResult[scenario.selected_pass].halo.Store(.7f);
        runtime::kLookResult[scenario.selected_pass].accumulation_mode.Store(2.f);
      }
    }
    if (scenario.action.starts_with("a-")) {
      runtime::d3d12_swapchain_seen = true;
      runtime::d3d11_swapchain_seen = false;
      runtime::vulkan_present_seen = false;
      runtime::stage_source_rr = false;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
      runtime::native_fg_public_off = true;
      runtime::direct_runtime_requirements.dual_models = true;
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = 2;
      runtime::pass_stage[0] = 2;
      runtime::ui_selected_pass = 0;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = 1.f;
      if (scenario.action == "a-stage-reentry") {
        runtime::hook_point = runtime::kHookPresent;
        runtime::stack_passes = 1;
        runtime::pass_stage[0] = 2;
      }
    }
    if (scenario.action.starts_with("r2-")) {
      runtime::nr_follow_input_res = scenario.action == "r2-follow";
      runtime::nr_resolution_scale = .67f;
      runtime::hook_point = runtime::kHookRender;
      for (auto& observed : runtime::stage_telemetry) observed = {};
      for (auto& timing : renodx::addons::dlss5::gpu_timers::stage_stats) timing = {};
      if (scenario.action == "r2-pass2" || scenario.action == "r2-pass4") {
        runtime::pass_stage[0] = 2;
        runtime::pass_resolution_mode[0] = 2;
        runtime::pass_resolution_scale[0] = .58f;
      }
      if (scenario.action == "r2-pass4") {
        runtime::ui_selected_pass = 3;
        auto& observed = runtime::stage_telemetry[1];
        observed.groups = 1;
        observed.pass_begin = 1;
        observed.pass_count = 3;
        observed.width = 3840;
        observed.height = 2160;
        observed.resolution_blocked = true;
        observed.pass_resolutions[3].requested_width = 2573;
        observed.pass_resolutions[3].requested_height = 1447;
      }
      if (scenario.action == "r2-pass3") {
        runtime::ui_selected_pass = 2;
      }
    }
    if (scenario.action == "adaptive-resolution") {
      runtime::nr_adaptive_enabled = true;
      runtime::nr_adaptive_target_fps = 120.f;
      runtime::nr_adaptive_min_scale = .67f;
      runtime::nr_adaptive_selected_levels = 6;
      runtime::nr_adaptive_limited_residency = false;
      runtime::adaptive_feature_mode = runtime::AdaptiveFeatureMode::OFF;
    }
    if (edit_reuse_snapshot) {
      runtime::hook_point = runtime::kHookUpscaled;
      runtime::stack_passes = 1;
      runtime::preset = 2;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = 1.f;
      runtime::look_mode = false;
      runtime::look_accumulation_mode = 0;
      runtime::control_mask_enabled = false;
      runtime::nr_adaptive_enabled = false;
      runtime::edit_reuse_enabled = false;
    }
    const bool render_stage_resolution = scenario.action == "render-stage-resolution";
    const bool present_stage_resolution = scenario.action == "present-stage-resolution";
    const bool same_stage_resolution = scenario.action == "same-stage-resolution"
        || render_stage_resolution || present_stage_resolution;
    const bool cross_stage = scenario.action.starts_with("cross-stage") || same_stage_resolution;
    const bool collapsed = scenario.action == "collapsed" || scenario.action.ends_with("-collapsed")
        || scenario.action.starts_with("preset-") || scenario.action.starts_with("auxiliary-");
    if (cross_stage) {
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = 2;
      runtime::preset = 1;
      runtime::pass_stage[0] = 2;
      runtime::pass_preset[0] = 2;
      if (scenario.action == "cross-stage-resolution" || same_stage_resolution) {
        runtime::pass_resolution_mode[0] = 2;
        runtime::pass_resolution_scale[0] = .67f;
      }
      if (same_stage_resolution) {
        runtime::hook_point = (render_stage_resolution ? runtime::kHookRender : runtime::kHookUpscaled);
        if (present_stage_resolution) runtime::hook_point = runtime::kHookPresent;
        runtime::pass_stage[0] = 0;
        runtime::nr_follow_input_res = false;
        runtime::nr_resolution_scale = 1.f;
      }
      if (scenario.action == "cross-stage-four") {
        runtime::stack_passes = 4;
        runtime::pass_stage[0] = 0;
        runtime::pass_stage[1] = 2;
        runtime::pass_preset[1] = 1;
        runtime::pass_preset[2] = 2;
        runtime::ui_selected_pass = 2;
      } else if (scenario.action == "cross-stage-backward") {
        runtime::hook_point = runtime::kHookUpscaled;
        runtime::pass_stage[0] = 1;
      } else if (scenario.action == "cross-stage-present") {
        runtime::hook_point = runtime::kHookUpscaled;
        runtime::pass_stage[0] = 3;
      }
      const auto plan = runtime::RequestedStagePlan();
      namespace stages = renodx::addons::dlss5::stage_plan;
      if (scenario.action == "cross-stage-backward" || scenario.action == "cross-stage-present") {
        check(!plan.valid && plan.reason == (scenario.action == "cross-stage-backward"
                  ? stages::Reason::BACKWARD_STAGE : stages::Reason::MIXED_PRESENT),
              "unsupported snapshot plan must preserve and explain the requested configuration");
      } else if (same_stage_resolution) {
        check(plan.valid && !plan.mixed && plan.group_count == 1 && plan.groups[0].count == 2,
              "same-stage resolution snapshot keeps one group and two logical passes");
        const auto expected_stage = (present_stage_resolution ? stages::Stage::PRESENT
            : (render_stage_resolution ? stages::Stage::RENDER : stages::Stage::UPSCALED));
        check(plan.groups[0].stage == expected_stage,
              "same-stage resolution editor preserves the requested stage");
      } else {
        check(plan.valid && plan.mixed && plan.group_count == 2,
              "representative cross-stage snapshot requires a valid two-stage plan");
        if (scenario.action == "cross-stage-four") {
          check(plan.groups[0].count == 2 && plan.groups[1].count == 2,
                "four-pass snapshot must show two Render and two Upscaled passes");
        }
      }
    }
    profile::active = -1;
    ui::MonitorInputs window_evidence;
    const bool round_five_monitor = scenario.action.starts_with("r5-monitor");
    auto window_history = (round_five_monitor ? std::make_unique<ui::MonitorHistory>() : nullptr);
    const bool scene_summary_window = scenario.action == "scene-summary";
    const bool synthetic_window = round_five_monitor || scene_summary_window || (scenario.action.starts_with("r3-")
        && scenario.action != "r3-hotkey" && scenario.action != "r3-fixed-scale" && scenario.action != "r3-custom-scale");
    if (synthetic_window) {
      window_evidence.card = {.id = ui::CardId::kActive, .tone = ui::CardTone::kGood,
                              .glyph = ui::CardGlyph::kCheck, .title = "Neural Rendering is on"};
      window_evidence.current_conclusion = "Synthetic clean window";
      window_evidence.recent = {.available = true, .ready = true, .eligible = 120, .injected = 120,
                                .last_sample_ns = 1'000'000'000LL};
      window_evidence.now_ns = 1'500'000'000LL;
      window_evidence.pass_count = (scenario.action == "r3-pass1" ? 1u : (scenario.action == "r3-pass4" ? 4u : 2u));
      if (round_five_monitor) {
        window_evidence.pass_count = scenario.monitor_passes;
        window_evidence.super_resolution = "Synthetic SR 67%";
        // Controlled UI states for showing both the normal and mixed
        // minimalist status icons; not a physical game receipt.
        if (scenario.monitor_minimal) {
          const bool mixed = scenario.id.ends_with("-zh");
          window_evidence.sr_state = mixed ? ui::MonitorFeatureState::PENDING : ui::MonitorFeatureState::ACTIVE;
          window_evidence.fg_state = mixed ? ui::MonitorFeatureState::WARNING : ui::MonitorFeatureState::ACTIVE;
        }
      }
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = window_evidence.pass_count;
      runtime::preset = 2;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = .67f;
      for (unsigned index = 0; index < window_evidence.pass_count; ++index) {
        auto& pass = window_evidence.passes[index];
        const char* stage = ui::StageDisplayName(index == 0
            ? renodx::addons::dlss5::stage_plan::Stage::RENDER
            : renodx::addons::dlss5::stage_plan::Stage::UPSCALED);
        const char* model = (index == 0 ? "B" : "A");
        if (index != 0) {
          runtime::pass_stage[index - 1] = 2;
          runtime::pass_preset[index - 1] = 1;
        }
        pass = {.requested_stage = stage, .effective_stage = stage,
                .execution_proof = "Synthetic completed submission", .requested_model = model,
                .created_model_request = model, .requested_size = "67%",
                .actual_size = "2560x1440", .gpu_cost = "1.2 ms", .gpu_state = ui::MonitorGpuState::CURRENT};
      }
      if (scenario.action.starts_with("r5-monitor-foveated-")) {
        const bool centered = scenario.action == "r5-monitor-foveated-center";
        runtime::hook_point = runtime::kHookUpscaled;
        runtime::nr_foveated_enabled = true;
        runtime::look_upsample = renodx::addons::dlss5::look::kUpsampleClassic;
        runtime::look_mode = false;
        auto& pass = window_evidence.passes.front();
        pass.requested_stage = pass.effective_stage = ui::StageDisplayName(renodx::addons::dlss5::stage_plan::Stage::UPSCALED);
        pass.execution_confirmed = true;
        pass.spatial_layout = ui::Tr(centered ? "Center-prioritized layout" : "Regular layout");
        pass.spatial_layout += (centered ? "  |  1.403 ms" : "  |  1.632 ms");
        pass.spatial_reason = (centered ? "" : ui::Tr("The compact NR model is temporarily unavailable."));
        pass.actual_size = (centered ? "1199 x 664 (47%)" : "1715 x 965 (67%)");
      }
      window_evidence.gpu_scope = "Synthetic completed submission; not a performance measurement";
      window_evidence.current_limit = "Synthetic window evidence only; no game or GPU inference";
      if (scenario.action == "r3-yellow") {
        window_evidence.card.tone = ui::CardTone::kWarn;
        window_evidence.card.glyph = ui::CardGlyph::kWarning;
        window_evidence.recent.partial = true;
        window_evidence.recent.injected = 80;
        window_evidence.recent.gaps = 40;
        window_evidence.current_conclusion = "Synthetic partial window";
      } else if (scenario.action == "r3-pending") {
        window_evidence.card.tone = ui::CardTone::kIdle;
        window_evidence.recent = {};
        window_evidence.current_conclusion = "Synthetic pending window";
        for (auto& pass : window_evidence.passes) {
          pass.effective_stage.clear();
          pass.execution_proof.clear();
          pass.created_model_request.clear();
          pass.actual_size.clear();
          pass.gpu_cost.clear();
          pass.gpu_state = ui::MonitorGpuState::UNAVAILABLE;
        }
      }
      monitor_fixture = &window_evidence;
      synthetic_monitor_standalone = scenario.font_scale > 1.f && scenario.action != "r5-monitor-centered";
      // Match the independent window used by the runtime monitor. The older
      // r3 fixtures still exercise the inline monitor and its disclosure.
      synthetic_monitor_independent = round_five_monitor;
      synthetic_monitor_state.open = !scene_summary_window;
      if (scene_summary_window) {
        namespace feed = renodx::addons::dlss5::scene_feed;
        feed::Snapshot source;
        source.frame.output = {.swapchain = 123, .generation = 1};
        source.frame.source.sequence = 9;
        source.observed_ns = 44;
        source.plan.demand = {.nr = true, .sr = true, .fg = true};
        source.plan.availability = feed::Availability::LOST;
        source.UpdateReaders(source.plan.demand, 9);
        source.bases[9 % source.bases.size()] = {9, 44, 1920, 1080};
        source.consumers[static_cast<size_t>(feed::Consumer::NR)] = {9, 1, feed::Source::RECONSTRUCTED, feed::Source::DISCOVERED};
        source.consumers[static_cast<size_t>(feed::Consumer::SR)] = {9, 1, feed::Source::RECONSTRUCTED, feed::Source::DISCOVERED};
        source.consumers[static_cast<size_t>(feed::Consumer::FG)] = {9, 1, feed::Source::NVOF, feed::Source::PLANE};
        window_evidence.scene = runtime::SceneUsage(source, 44, &window_evidence.scene_summary);
        check(std::count(window_evidence.scene.begin(), window_evidence.scene.end(), '\n') == 3
                  && window_evidence.scene_summary.find('\n') == std::string::npos
                  && window_evidence.scene_summary.find("NR/SR: ") != std::string::npos
                  && window_evidence.scene_summary.find("FG: ") != std::string::npos
                  && window_evidence.scene_summary.starts_with(ui::Tr("Input lost")),
              "the actual scene summary groups shared reader sources, preserves loss and retains complete details");
        runtime::hook_point = runtime::kHookPresent;
      }
      if (round_five_monitor) {
        window_evidence.hotkey = runtime::VirtualKeyName(static_cast<unsigned>(runtime::kSetMonitorKey.fallback));
        window_evidence.current_conclusion = (scenario.action == "r5-monitor-long"
            ? "Synthetic evidence: a deliberately long status for testing wrapping at a larger UI scale"
            : "Synthetic monitor — layout preview");
        window_evidence.now_ns = 60'000'000'000LL;
        window_evidence.summary = {.resolution = "Synthetic global dimensions (raw evidence only)",
            .gpu = "12.4ms", .fps = "120", .fg = "3x", .gpu_reference = true,
            .low = "100", .pacing = "Streamline", .pcl = "70.4ms", .base = "40", .p95 = "10.2ms", .algorithm = "XeSS-FG"};
        if (scenario.action == "r5-monitor-centered") {
          synthetic_monitor_summary_width = scenario.summary_width;
          window_evidence.card.id = ui::CardId::kActive;
          window_evidence.current_conclusion = ui::Tr("NR running normally");
          window_evidence.summary.fps = "116";
          window_evidence.summary.low = "107";
          window_evidence.summary.pcl = "45.6ms";
          window_evidence.summary.base = "39";
          window_evidence.summary.p95 = "8.9ms";
          window_evidence.summary.algorithm = (scenario.id.starts_with("r5-monitor-native-")
              ? ui::Tr("Native DLSS-G") : "NVIDIA VFG");
        }
        if (scenario.monitor_minimal) {
          // Normal-state preview of the minimal HUD; the manifest still marks synthetic evidence.
          window_evidence.card.id = ui::CardId::kActive;
          window_evidence.current_conclusion = ui::Tr("NR running normally");
          window_evidence.current_limit.clear();
        }
        if (scenario.missing_metrics) {
          window_evidence.summary.fps = "0";
          window_evidence.summary.low.clear();
          window_evidence.summary.fg.clear();
          window_evidence.summary.pacing.clear();
          window_evidence.summary.algorithm.clear();
          window_evidence.summary.pcl.clear();
          window_evidence.summary.base.clear();
          window_evidence.summary.p95.clear();
          window_evidence.summary.gpu = "8.8ms";
        }
        {
          namespace instrument=ui::instruments;
          namespace pm=renodx::addons::dlss5::presentmon;
          pm::Metrics measurement{.attributed=true,.fresh=true,.hardware_only=true};
          measurement.fps=scenario.missing_metrics?0.0:scenario.action=="r5-monitor-centered"?116.0:120.0;
          if (!scenario.missing_metrics) {
            measurement.latest_complete_multiplier=3;
            measurement.pcl_ms=scenario.action=="r5-monitor-centered"?45.6:70.4;
            measurement.one_percent_low=scenario.action=="r5-monitor-centered"?107.:100.;
            measurement.interval_p99_ms=scenario.action=="r5-monitor-centered"?9.1:10.8;
          }
          const pm::hardware::Sample power{.revision=1,.luid=1,.qpc=100,.begin_qpc=10,
              .milliwatts=scenario.missing_metrics?0u:315000u,.state=pm::hardware::State::CURRENT,
              .provider=pm::hardware::Provider::NVML,.scope=pm::hardware::Scope::BOARD};
          window_evidence.instruments.Update(measurement,power);
        }
        for (unsigned metric = 0; metric < static_cast<unsigned>(ui::MonitorMetric::COUNT); ++metric) {
          auto& series = window_history->series[metric];
          for (int tick = 0; tick < 600; ++tick) {
            const int64_t time = 100'000'000LL * (tick + 1);
            const bool valid = tick < 440 || tick > 460;
            const float value = (metric == 0 ? 120.f : metric == 1 ? 8.3f : metric == 7 ? 100.f : metric == 8 ? 70.4f : 1.f + metric * .25f)
                * (1.f + .12f * std::sin(tick * .12f));
            series.Add(time, value, valid, metric == 2 && tick < 400);
            if (tick % 63 == 0 && valid) {
              series.Add(time + 10'000'000LL, value * 1.7f, true, metric == 2 && tick < 400);
            }
          }
        }
        window_evidence.history = window_history.get();
        for (auto& pass : window_evidence.passes) {
          pass.execution_confirmed = true;
        }
        synthetic_monitor_state = {.open = true,
            .geometry = {.position = ImVec2(690.f, 30.f), .size = ImVec2(scenario.monitor_width, 1000.f),
                         .ui_scale = scenario.font / 13.f, .valid = true},
            .detailed = scenario.monitor_detailed, .minimal = scenario.monitor_minimal,
            .background_opacity = scenario.monitor_opacity,
            .trends = scenario.monitor_trends, .history_seconds = 30, .trend_mask = 0x1ff, .apply_geometry = true, .fit_content = true};
        if (scenario.action == "r5-monitor-centered") {
          synthetic_monitor_state.geometry.position = ImVec2(40.f, 380.f);
        }
      }
    } else if (scenario.action == "r3-fixed-scale") {
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = .58f;
    } else if (scenario.action == "r3-custom-scale") {
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = 2;
      runtime::pass_stage[0] = 2;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = .67f;
      runtime::pass_resolution_mode[0] = 2;
      runtime::pass_resolution_scale[0] = .63f;
    }
    panel_width = scenario.width;
    panel_height = (round_five_monitor ? 1800.f : (scenario.action == "viewport" ? 900.f : 1100.f));
    font_size = scenario.font;
    ImGui::GetStyle().FontScaleMain = scenario.font_scale;
    ImGui::GetStyle().FontScaleDpi = scenario.font_dpi;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    for (auto* window : ImGui::GetCurrentContext()->Windows) {
      window->StateStorage.Clear();
      ImGui::SetScrollY(window, 0.f);
    }
    for (auto& scope : ui::fold_scopes) scope = {};
    settle();
    drain_workers();
    std::optional<profile::UndoState> quality_undo;
    if (scenario.doc_role == "quality") {
      // Use the first-install switch path without saving an association to the fixture's profile library.
      check(profile::loaded && !profile::applying && profile::pending_action == profile::Action::NONE,
            "the profile library is ready for the Balanced example");
      quality_undo.emplace(std::move(profile::undo));
      profile::state = profile::data::EmptyState(profile::state.owner);
      profile::pending_action = profile::Action::SWITCH;
      profile::pending_index = 1;
      profile::ExecuteAction(false);
      settle();
      check(profile::active == 1 && profile::SlotLabel(1) == ui::Tr("Balanced")
                && runtime::enabled.load() && runtime::preset.load() == 2 && runtime::stack_passes.load() == 1
                && runtime::hook_point.load() == runtime::kHookPresent && !runtime::edit_reuse_enabled.load()
                && runtime::nr_resolution_scale.load() == profile::data::kBalancedResolutionScale
                && runtime::kSetUnifiedDlssSr.Get() && runtime::kSetSceneFeed.Get(),
            "the Quality guide shows the unmodified Balanced profile on a fresh synthetic game");
    }
    if (scenario.action != "doc-default" && scenario.action != "r7-common"
        && runtime::ui_menu_page != static_cast<int>(ui::menu_navigation::Page::OVERVIEW)
        && !hdr_snapshot && !edit_reuse_snapshot && !synthetic_window && !updates_snapshot && !carrier_snapshot
        && !draw_scene_report && !fg_runtime) {
      // Settings pages expose the fold toolbar; Overview deliberately has none.
      click(find(collapsed ? "collapse_all" : "expand_all"));
    }
    settle();
    const bool long_page = scenario.action == "expanded" || scenario.action == "collapsed"
        || scenario.action == "pass-independent" || scenario.action == "pass-first" || scenario.action == "doc-default"
        || cross_stage || scenario.action == "gpu-pass-diagnostics" || scenario.action == "gpu-comparison"
        || round_seven || edit_reuse_snapshot || fg_motion_snapshot || amd_flow_snapshot
        || scenario.action == "adaptive-resolution"
        || (scenario.action.starts_with("r2-") && scenario.action != "r2-reset-confirm");
    if (scenario.action == "cross-stage-resolution" || same_stage_resolution) {
      check(items.contains(find("##pass_resolution_scale").id), "independent pass resolution slider is drawn");
      check(runtime::pass_resolution_mode[0].load() == 2
                && std::abs(runtime::pass_resolution_scale[0].load() - .67f) < .0001f,
            "drawing the resolution editor preserves its independent mode and scale");
      check(runtime::pass_stage[0].load() == (same_stage_resolution ? 0u : 2u) && runtime::pass_preset[0].load() == 2,
            "resolution editor preserves Stage and Model selection");
    }
    std::array<ImGuiID, 5> spatial_slider_ids{};
    const auto exercise_adaptive_controls = [&](ImGuiWindow* foveated_window) {
      const auto minimum = find("##adaptive_minimum");
      check(runtime::ui_selected_pass == 0 && minimum.window == foveated_window
                && foveated_window->InnerClipRect.Contains(minimum.rect.GetCenter()) && !minimum.disabled,
            "Pass 1 shows the editable adaptive minimum in the NR settings child");
      check(runtime::nr_adaptive_target_fps.load() == 120.f && runtime::nr_adaptive_min_scale.load() == .67f,
            "drawing adaptive controls preserves the target and relative minimum");
      const auto table_scope = ImHashStr("##quality_columns", 0, foveated_window->ID);
      const auto foveated_scope = ImHashStr(runtime::kSetFoveatedEnabled.key, 0, table_scope);
      const auto foveated_switch = ImHashStr("##value", 0, foveated_scope);
      check(items.contains(foveated_switch), "foveated request switch is drawn alongside adaptive resolution");
      const auto foveated_pos = items.at(foveated_switch).rect.GetCenter();
      io.AddMousePosEvent(foveated_pos.x, foveated_pos.y);
      for (int tick = 0; tick < 40; ++tick) frame();
      check(std::ranges::any_of(tooltip_text, [&](const std::string& line) {
        return line.find(ui::Tr("Classic")) != std::string::npos
            && line.find(scenario.language == 14 ? "常规布局" : "regular layout") != std::string::npos;
      }), "hover names the Classic requirement and the regular-layout fallback");
      const auto original_upsample = runtime::look_upsample.load();
      const auto original = profile::Snapshot();
      check(!runtime::nr_foveated_enabled.load(), "foveated request starts off");
      click(items.at(foveated_switch));
      bool persisted_foveated = false;
      reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetFoveatedEnabled.key, persisted_foveated);
      check(runtime::nr_foveated_enabled.load() && persisted_foveated && profile::Snapshot() == original
                && runtime::look_upsample.load() == original_upsample,
            "enabling foveated NR preserves upsampling, global resolution and adaptive profile");
      for (size_t index = 0; index < std::size(runtime::kFoveatedLayoutSettings); ++index) {
        const auto* setting = runtime::kFoveatedLayoutSettings[index];
        spatial_slider_ids[index] = ImHashStr("##value", 0, ImHashStr(setting->key, 0, table_scope));
        check(items.contains(spatial_slider_ids[index]), "all spatial controls are drawn under the same production switch");
      }
      const auto drag_layout = [&](const runtime::Setting& setting, bool toward_high) {
        const auto slider_id = ImHashStr("##value", 0, ImHashStr(setting.key, 0, table_scope));
        for (int attempt = 0; attempt < 4; ++attempt) {
          const auto& slider = items.at(slider_id);
          const float y = slider.rect.GetCenter().y;
          if (y >= foveated_window->InnerClipRect.Min.y + 1.f && y < foveated_window->InnerClipRect.Max.y - 1.f) break;
          ImGui::SetScrollY(slider.window, slider.window->Scroll.y + y - foveated_window->InnerClipRect.GetCenter().y);
          frame();
          frame();
        }
        const auto track = items.at(slider_id).rect;
        auto expected = runtime::ReadFoveatedLayout();
        const auto old_value = expected.*setting.spatial_field;
        const auto old_config = runtime::configuration_generation.load();
        const auto old_persisted = runtime::ReadPresentRestoreRaw(setting.key);
        io.AddMousePosEvent(track.GetCenter().x, track.GetCenter().y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(toward_high ? track.Max.x - 8.f : track.Min.x + 8.f, track.GetCenter().y);
        frame();
        const auto preview = runtime::deferred_slider_edit.preview;
        check(runtime::deferred_slider_edit.setting == &setting && std::lround(preview) != old_value
                  && runtime::ReadFoveatedLayout() == expected
                  && runtime::ReadPresentRestoreRaw(setting.key) == old_persisted
                  && runtime::configuration_generation.load() == old_config,
              "dragging each spatial parameter only previews its value");
        expected.*setting.spatial_field = static_cast<uint32_t>(std::lround(preview));
        io.AddMouseButtonEvent(0, false);
        settle();
        uint32_t persisted = 0;
        reshade::get_config_value(nullptr, runtime::kConfigSection, setting.key, persisted);
        check(persisted == expected.*setting.spatial_field && runtime::ReadFoveatedLayout() == expected
                  && runtime::configuration_generation.load() == old_config + 1u && profile::Snapshot() == original,
              "release changes just the selected layout parameter, saves it and refreshes once");
      };
      drag_layout(runtime::kSetFoveatedCenterSize, true);
      drag_layout(runtime::kSetFoveatedCenterX, false);
      drag_layout(runtime::kSetFoveatedTransitionWidth, false);
      drag_layout(runtime::kSetFoveatedCenterY, true);
      drag_layout(runtime::kSetFoveatedOuterDensity, false);
      const auto old_config = runtime::configuration_generation.load();
      click(find(ui::Tr("Restore default spatial layout")));
      check(runtime::ReadFoveatedLayout() == renodx::addons::dlss5::foveated_nr::kDefaultLayout
                && runtime::nr_foveated_enabled.load() && runtime::configuration_generation.load() == old_config + 1u
                && profile::Snapshot() == original,
            "one real reset restores all spatial controls together and keeps the effect enabled");
      click(items.at(foveated_switch));
      reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetFoveatedEnabled.key, persisted_foveated);
      check(!runtime::nr_foveated_enabled.load() && !persisted_foveated && profile::Snapshot() == original,
            "disabling foveated NR restores the previous profile");
      click(find("##adaptive_levels"));
      click(find("2###adaptive_level_2"));
      check(runtime::nr_adaptive_selected_levels.load() == 2,
            "the real level-count control commits two selected levels");
      click(find("##adaptive_levels"));
      click(find("6###adaptive_level_6"));
      check(runtime::nr_adaptive_selected_levels.load() == 6
                && runtime::nr_adaptive_target_fps.load() == 120.f,
            "changing the selected count preserves the independent FPS target");
      const auto choose_adaptive = [&](const runtime::Setting& setting, const char* label) {
        const auto group = ImHashStr("##value", 0, ImHashStr(setting.key, 0, table_scope));
        if (items.contains(group)) {
          click(items.at(group));
          click(find(ui::Tr(label)));
        } else {
          const auto option = ImHashStr(ui::Tr(label), 0, group);
          check(items.contains(option) && !items.at(option).disabled, "the requested adaptive option is available");
          click(items.at(option));
        }
      };
      choose_adaptive(runtime::kSetAdaptiveLimitedResidency, "On-demand (experimental)");
      check(runtime::nr_adaptive_limited_residency.load() && runtime::nr_adaptive_selected_levels.load() == 6
                && runtime::nr_adaptive_target_fps.load() == 120.f,
            "the real preparation-mode choice preserves the six logical levels and target in both snapshot languages");
      choose_adaptive(runtime::kSetAdaptiveResourceStrategy, "Upper capacity on demand");
      uint32_t persisted_strategy = 0;
      reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetAdaptiveResourceStrategy.key, persisted_strategy);
      check(runtime::adaptive_feature_mode.load() == runtime::AdaptiveFeatureMode::UPPER_CAPACITY_ON_DEMAND
                && persisted_strategy == 3 && runtime::nr_adaptive_selected_levels.load() == 6 && runtime::nr_adaptive_limited_residency.load(),
            "the real strategy control changes only the resource strategy, preserving previous residency and level count");
      click(items.at(foveated_switch));
      check(runtime::nr_foveated_enabled.load() && items.contains(spatial_slider_ids[0]),
            "the combined settings preview shows the spatial controls");
    };
    ImGuiID edit_reuse_toggle_id = 0;
    if (edit_reuse_snapshot) {
      auto* const quality_window = menu_settings_window();
      const auto scope = ImHashStr("NREditReuse", 0, ImHashStr("##quality_columns", 0, quality_window->ID));
      edit_reuse_toggle_id = ImHashStr("##value", 0, scope);
      check(items.contains(edit_reuse_toggle_id), "snapshot requires the production x2 request switch");
      auto expected = profile::Snapshot();
      expected["NREditReuse"] = true;
      click(items.at(edit_reuse_toggle_id));
      check(runtime::edit_reuse_enabled.load() && profile::Snapshot() == expected,
            "the real x2 snapshot switch changes only its requested setting");
    }
    ImGuiWindow* settings = nullptr;
    const auto fit_settings_page = [&]() {
      bool fitted = false;
      for (int attempt = 0; attempt < 12; ++attempt) {
        settle();
        settings = menu_settings_window();
        // Measure the host's complete chrome budget, including spacing below BeginChild.
        // ContentSize is from the previous frame. A runtime-status change can add a
        // wrapped line this frame, so measure the rendered bottom before declaring fit.
        const float bottom_overflow = settings->DC.CursorMaxPos.y - settings->InnerRect.Max.y;
        const float desired = std::ceil((std::max)(panel_height - settings->InnerRect.GetHeight()
                                       + settings->ContentSize.y + settings->WindowPadding.y * 2.f + font_size,
                                       bottom_overflow > 1.f ? panel_height + bottom_overflow + font_size : 0.f));
        check(desired < 24000.f, "snapshot content exceeds bounded virtual viewport");
        if (std::abs(panel_height - desired) < 2.f && settings->ScrollMax.y <= 1.f) {
          fitted = true;
          break;
        }
        panel_height = desired;
        io.DisplaySize = ImVec2(panel_width, panel_height);
        ImGui::SetScrollY(settings, 0.f);
      }
      if (!fitted || settings->Scroll.y > 1.f)
        std::fprintf(stderr, "capture=%s page=%d height=%.0f child=%s inner=%.0f content=%.0f scroll=%.0f max=%.0f\n",
                     scenario.id.c_str(), runtime::ui_menu_page, panel_height, settings->Name, settings->InnerRect.GetHeight(),
                     settings->ContentSize.y, settings->Scroll.y, settings->ScrollMax.y);
      check(fitted && settings->Scroll.y <= 1.f, "full-height snapshot did not settle without scrolling");
      check(settings->DC.CursorMaxPos.y <= settings->InnerRect.Max.y + 1.f, "snapshot bottom controls are clipped");
    };
    if (scene_overview || scene_upscale) fit_settings_page();
    if (long_page && !fg_motion_snapshot && !amd_flow_snapshot) {
      fit_settings_page();
      if (scenario.action == "adaptive-resolution") {
        exercise_adaptive_controls(settings);
        fit_settings_page();
      }
      unsigned fold_count = 0;
      for (const auto& [id, item] : items) {
        if ((item.status & ImGuiItemStatusFlags_Openable) == 0) continue;
        // This technical disclosure intentionally does not follow parameter folds.
        if (item.label == "##Recorded working sizes") continue;
        ++fold_count;
        if (scenario.action != "doc-default" && scenario.action != "r7-common" && !hdr_snapshot && !edit_reuse_snapshot) {
          check(((item.status & ImGuiItemStatusFlags_Opened) != 0) == !collapsed,
                "snapshot tree/header disagrees with real expand/collapse command");
        }
      }
      const int scope = static_cast<int>(production_page) * 8
          + (production_page == ui::menu_navigation::Page::NEURAL_RENDERING ? runtime::ui_selected_pass : 0);
      if (scenario.action != "doc-default" && scenario.action != "r7-common" && !hdr_snapshot && !edit_reuse_snapshot) {
        check(ui::fold_scopes[scope].target == !collapsed, "snapshot fold scope target mismatch");
      }
      std::printf("snapshot %s height=%.0f fold_nodes=%u\n", scenario.id.c_str(), panel_height, fold_count);
    }
    if (scenario.action == "viewport") {
      bool scroller = false;
      for (auto* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr
            && std::strstr(window->Name, "/gpu_comparison_") == nullptr) {
          scroller = window->ScrollbarY && window->ScrollMax.y > 0.f;
        }
      }
      check(scroller, "fixed viewport must expose the production vertical scroller");
      if (scenario.page == 0 && scenario.language == 14) {
        check(std::ranges::any_of(rendered_text, [](const auto& item) { return item.text == "神经渲染"; }),
              "the Chinese Quality page labels the neural rendering switch in Chinese");
      }
    }
    std::string interaction = (scenario.action == "doc-default" || production_page == ui::menu_navigation::Page::OVERVIEW ? "production default folds" : "real expand_all/collapse_all button");
    const auto restart_line = std::string(ui::Tr("Restart required")) + ": " + ui::Tr("FG algorithm");
    const auto shows_temporal_text = [&](const std::string& phrase) {
      return std::ranges::any_of(rendered_text, [&](const auto& text) { return text.text == phrase; });
    };
    const auto reveal_motion_controls = [&]() {
      fit_settings_page();
      const Item section = items.at(ImHashStr("scene_data", 0, settings->ID));
      if (!(section.status & ImGuiItemStatusFlags_Opened)) {
        click(section);
        fit_settings_page();
      }
      check_scene_data(settings);
      check(shows_temporal_text(ui::Tr("Scene Feed")) && shows_temporal_text(ui::Tr("Motion estimator"))
                && shows_temporal_text(ui::Tr("Picture motion layers")) && shows_temporal_text(ui::Tr("Detect stationary UI")),
            "Scene data shows the discovery switch, optional refinements and estimator");
    };
    const auto setting_value_id = [](const ImGuiWindow* window, const runtime::Setting& setting) {
      return ImHashStr("##value", 0, ImHashStr(setting.key, 0, window->ID));
    };
    // The diagnostics disclosure also has a read-only "FG input" row.
    const auto fg_input_visible = [&](const ImGuiWindow* window) {
      const auto group = setting_value_id(window, runtime::kSetFgInput);
      return items.contains(group) || items.contains(ImHashStr(ui::Tr("Nexus FG"), 0, group));
    };
    const auto popup_option = [&](const char* label) -> Item {
      const auto match = std::ranges::find_if(items, [&](const auto& entry) {
        const auto& item = entry.second;
        return item.window && item.window->Active && (item.window->Flags & ImGuiWindowFlags_Popup) &&
               item.label == ui::Tr(label);
      });
      if (match == items.end()) {
        std::fprintf(stderr, "%s missing popup option %s (stack=%d):", scenario.id.c_str(), label, ImGui::GetCurrentContext()->OpenPopupStack.Size);
        for (const auto& [id, item] : items) if (item.window && item.window->Active && (item.window->Flags & ImGuiWindowFlags_Popup))
          std::fprintf(stderr, " [%s]", item.label.c_str());
        std::fprintf(stderr, "\n");
      }
      check(match != items.end(), "the requested item is in the open selector popup");
      return match->second;
    };
    const auto choose_setting = [&](const ImGuiWindow* window, const runtime::Setting& setting,
                                    const char* label, const char* following = nullptr) {
      const auto value_id = setting_value_id(window, setting);
      const bool dropdown = items.contains(value_id);
      if (dropdown) {
        const Item target = items.at(value_id);
        click(target);
      }
      const auto option_item = [&](const char* name) -> Item {
        if (dropdown) return popup_option(name);
        // Clipped segment buttons still emit ItemAdd, but not their label.
        const auto option = items.find(ImHashStr(ui::Tr(name), 0, value_id));
        if (option == items.end()) std::fprintf(stderr, "scenario=%s setting=%s missing option=%s B=%g M=%g\n",
            scenario.id.c_str(), setting.key, name, runtime::kSetIndependentDxgiBackend.Get(), runtime::kSetDlssMfgModel.Get());
        check(option != items.end(), "the production option exists before scrolling it into view");
        return option->second;
      };
      const auto choice = option_item(label);
      if (following != nullptr) {
        const auto next = option_item(following);
        check(choice.window == next.window && (dropdown ? choice.rect.Min.y < next.rect.Min.y
                                                        : choice.rect.Min.x < next.rect.Min.x),
              "the first production option is displayed before the second");
      }
      check(!choice.disabled, "the production option is enabled");
      click(choice);
    };
    if (scenario.action == "floating-host") {
      using Page = ui::menu_navigation::Page;
      using Surface = runtime::MenuHostState::Surface;
      const auto saved_page = runtime::ui_menu_page;
      const auto saved_overlay = runtime::hud_overlay_open.load();
      const auto saved_key = runtime::floating_menu_key.load();
      const auto saved_monitor = runtime::monitor_requested.load();
      const auto original_display = io.DisplaySize;
      const auto width = panel_width;
      const auto height = panel_height;
      runtime::monitor_requested = false;
      runtime::floating_menu_key = ui::hotkey::Chord(VK_F12, ui::hotkey::kCtrl);
      runtime::floating_menu_open = false;
      runtime::hud_overlay_open = true;
      runtime::menu_host = {};
      runtime::ui_menu_page = static_cast<int>(Page::GENERAL);
      floating_menu_fixture = true;
      panel_width = 380.f;
      panel_height = 760.f;
      io.DisplaySize = ImVec2(1280.f, 800.f);
      frame(); frame();
      const auto* embedded = menu_settings_window();
      const auto scene_id = ImHashStr("scene_data", 0, embedded->ID);
      check(items.contains(scene_id), "the actual narrow General page has Scene data");
      if (!(items.at(scene_id).status & ImGuiItemStatusFlags_Opened)) click(items.at(scene_id));
      check(items.at(scene_id).status & ImGuiItemStatusFlags_Opened, "embedded host opens the real Scene data group");
      const auto before = profile::Snapshot();
      const auto press_window = [&](bool overlay) {
        runtime::floating_menu_key_edge = {};
        for (bool down : {false, false, true, true, false}) {
          runtime::PollBoundHotkeys([&](uint32_t vk) { return down && (vk == VK_CONTROL || vk == VK_F12); },
              true, overlay, false);
        }
      };
      press_window(true);
      check(runtime::floating_menu_open, "Ctrl+F12 edge opens independent host once");
      settle();
      check(runtime::menu_host.drawn == Surface::FLOATING && runtime::ui_menu_page == static_cast<int>(Page::GENERAL)
                && std::string_view(menu_settings_window()->Name).find("nr_nexus_floating") != std::string_view::npos,
            "one actual floating body keeps the General page, the inactive embedded host has a transfer action");
      const auto* floating = menu_settings_window();
      const auto floating_scene = ImHashStr("scene_data", 0, floating->ID);
      check(items.contains(floating_scene) && (items.at(floating_scene).status & ImGuiItemStatusFlags_Opened),
            "the floating host retains the actual open Scene data disclosure");
      check(profile::Snapshot() == before, "host navigation alone leaves player configuration untouched");
      const auto* floating_window = ImGui::FindWindowByName(NR_NEXUS_ADDON_NAME "###nr_nexus_floating");
      check(floating_window && floating_window->Active && floating_window->Size.x > 700.f,
            "the real independent window uses wide geometry");
      click(find(ui::Tr("Neural Rendering")));
      settle();
      check(runtime::ui_menu_page == static_cast<int>(Page::NEURAL_RENDERING), "floating host uses real shared navigation");
      const auto transfer = find("take_nexus_menu");
      click(transfer);
      settle();
      check(runtime::menu_host.drawn == Surface::EMBEDDED && runtime::ui_menu_page == static_cast<int>(Page::NEURAL_RENDERING)
                && std::string_view(menu_settings_window()->Name).find("NR Nexus menu fixture") != std::string_view::npos,
            "transfer uses the same settings and navigation, not a second body");
      runtime::hud_overlay_open = false;
      embedded_menu_fixture = false;
      settle();
      check(runtime::menu_host.drawn == Surface::FLOATING && runtime::ui_menu_page == static_cast<int>(Page::NEURAL_RENDERING),
            "floating surface continues when ReShade overlay closes");
      click(find(ui::Tr("Overview")));
      settle();
      if (runtime::ui_menu_page != static_cast<int>(Page::OVERVIEW)) {
        const auto* hovered = ImGui::GetCurrentContext()->HoveredWindow;
        std::printf("standalone tab actual=%d hovered=%s\n", runtime::ui_menu_page, hovered ? hovered->Name : "none");
      }
      check(runtime::ui_menu_page == static_cast<int>(Page::OVERVIEW),
            "standalone Overview uses the shared navigation on reclaim");
      if (profile::Snapshot() != before) {
        std::printf("navigation configuration changes: %s\n", profile::Json::diff(before, profile::Snapshot()).dump().c_str());
      }
      check(profile::Snapshot() == before, "standalone navigation leaves profile settings untouched");
      interaction = "production independent ImGui floating host; transfer and navigation exercised without game";
      press_window(true);
      settle();
      check(!runtime::floating_menu_open && !runtime::MenuOpen(), "toggle closes the last menu surface");
      check(!floating_window->Active && !runtime::menu_host.floating_seen, "closed floating menu does not render a settings body");
      // Reopen from the gameplay reader for the actual standalone screenshot.
      press_window(false);
      settle();
      check(runtime::floating_menu_open && runtime::menu_host.drawn == Surface::FLOATING,
            "standalone hotkey reopens the same production surface");
      check((floating_window->Flags & ImGuiWindowFlags_NoTitleBar) != 0,
            "the standalone host uses the actual branded title instead of a duplicate ImGui title");
      const auto root_before_drag = floating_window->Pos;
      const auto root_size = floating_window->Size;
      const auto drag = find("##nexus_title_drag").rect.GetCenter();
      io.AddMousePosEvent(drag.x, drag.y); frame();
      io.AddMouseButtonEvent(0, true); frame();
      io.AddMousePosEvent(drag.x + 35.f, drag.y + 24.f); frame(); frame();
      io.AddMouseButtonEvent(0, false); frame(); frame();
      check(std::abs(floating_window->Pos.x - root_before_drag.x - 35.f) <= 1.f
                && std::abs(floating_window->Pos.y - root_before_drag.y - 24.f) <= 1.f
                && floating_window->Size.x == root_size.x && floating_window->Size.y == root_size.y,
            "dragging the actual brand row moves the standalone window without resizing it");
      const auto saved_position = floating_window->Pos;
      click(find("##nexus_title_close")); settle();
      check(!runtime::floating_menu_open && !runtime::menu_host.floating_seen,
            "the custom close action closes the same native window and releases its menu lifecycle");
      press_window(false); settle();
      check(runtime::floating_menu_open && floating_window->Pos.x == saved_position.x
                && floating_window->Pos.y == saved_position.y,
            "the native saved window identity preserves the actual dragged position on reopen");
      panel_width = 1280.f;
      panel_height = 800.f;
      settle();
      restore_floating_fixture = [&, saved_overlay, saved_key, saved_monitor, width, height, original_display, saved_page] {
        runtime::floating_menu_open = false;
        runtime::CloseFloatingMenu();
        floating_menu_fixture = false;
        embedded_menu_fixture = true;
        runtime::hud_overlay_open = saved_overlay;
        runtime::floating_menu_key = saved_key;
        runtime::monitor_requested = saved_monitor;
        panel_width = width;
        panel_height = height;
        io.DisplaySize = original_display;
        runtime::ui_menu_page = saved_page;
        runtime::menu_host = {};
      };
    }
    if (scenario.action == "gamepad-host") {
      namespace pad = ui::controller;
      using Page = ui::menu_navigation::Page;
      const auto old_overlay = runtime::hud_overlay_open.load();
      const auto old_monitor = runtime::monitor_requested.load();
      const auto old_chord = pad::menu_chord.load();
      const auto old_icons = pad::icon_style.load();
      const float old_width = panel_width, old_height = panel_height;
      const auto old_display = io.DisplaySize;
      const bool embedded = scenario.id.starts_with("gamepad-embedded");
      runtime::hud_overlay_open = embedded;
      runtime::floating_menu_open = false;
      runtime::monitor_requested = false;
      runtime::menu_host = {};
      pad::state = {};
      pad::focus = {};
      pad::menu_chord = pad::kDefaultChord;
      pad::icon_style = scenario.language == 14 ? 2u : 1u;
      pad::gamepad_mode = false;
      const auto baseline = profile::Snapshot();
      floating_menu_fixture = !embedded;
      embedded_menu_fixture = embedded;
      panel_width = embedded ? 450.f : 1280.f;
      panel_height = 800.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      // The real product consumes a physical input sample. This fixture feeds
      // that same entry without taking the user's controller or installing hooks.
      controller_fixture = pad::Sample{.connected = true};
      const auto press = [&](uint32_t buttons) {
        controller_fixture->buttons = buttons;
        frame(); frame();
        controller_fixture->buttons = 0;
        frame(); frame();
      };
      if (embedded) {
        // The ReShade host supplies its initially focused Add-ons surface.
        ImGui::SetNextWindowFocus();
        frame(); frame();
        check(runtime::menu_host.drawn == runtime::MenuHostState::Surface::EMBEDDED
                  && runtime::menu_host.focused && !runtime::floating_menu_open,
              "the real narrow embedded surface has control before controller navigation");
      } else {
        frame(); frame();
        constexpr auto trigger_chord = pad::kLeftTrigger | pad::kRightTrigger;
        check(runtime::kSetControllerChord.AcceptsValue(static_cast<float>(trigger_chord))
                  && runtime::kSetControllerChord.AcceptsValue(static_cast<float>(pad::kLeftTrigger | XINPUT_GAMEPAD_A))
                  && !runtime::kSetControllerChord.AcceptsValue(static_cast<float>(pad::kLeftTrigger))
                  && pad::ChordName(trigger_chord, 1) == "LT + RT" && pad::ChordName(trigger_chord, 2) == "L2 + R2"
                  && pad::ChordName(trigger_chord, 3) == "ZL + ZR",
              "analog chord has real runtime validation and controller-style labels");
        check(runtime::kSetControllerGlyphTheme.AcceptsValue(0.f)&&runtime::kSetControllerGlyphTheme.AcceptsValue(1.f)
                  &&!runtime::kSetControllerGlyphTheme.AcceptsValue(2.f)
                  &&runtime::kSetControllerIcons.AcceptsValue(5.f)
                  &&runtime::kSetControllerIcons.AcceptsValue(6.f)&&!runtime::kSetControllerIcons.AcceptsValue(7.f)
                  &&pad::ButtonName(pad::kGamepadC,6)=="C"&&pad::ButtonName(pad::kPaddleLeft1,6)=="GL"
                  &&pad::ButtonName(pad::kPaddleRight1,6)=="GR"&&std::size(pad::kenney::controllers)==10
                  &&pad::ButtonName(XINPUT_GAMEPAD_BACK,5)=="Share"&&pad::ButtonName(XINPUT_GAMEPAD_BACK,2)=="Create"
                  &&pad::KenneyButton(XINPUT_GAMEPAD_BACK,5)->points!=pad::KenneyButton(XINPUT_GAMEPAD_BACK,2)->points,
              "original Kenney and Nexus hand-drawn themes share physical inputs with distinct PS4 and PS5 utility glyphs");
        pad::FocusTooltipDwell dwell;
        auto tooltip_context=ImGui::GetCurrentContext();
        check(!dwell.Update(tooltip_context,1,0,0.,false)
                  && !dwell.Update(tooltip_context,1,1,.59,false)
                  && dwell.Update(tooltip_context,1,2,.61,false)
                  && !dwell.Update(tooltip_context,1,3,.62,true)
                  && !dwell.Update(tooltip_context,1,4,1.20,false)
                  && dwell.Update(tooltip_context,1,5,1.24,false)
                  && !dwell.Update(tooltip_context,2,6,1.25,false)
                  && !dwell.Update(tooltip_context,2,9,2.00,false),
              "controller tooltip requires stationary visible focus dwell; navigation, adjustment and interruption restart it");
        check(ui::ControllerHoldGain(.20)==1&&ui::ControllerHoldGain(.60)==2
                  &&ui::ControllerHoldGain(1.10)==3&&ui::ControllerHoldGain(1.60)==4
                  &&ui::ControllerHeldValue(100.f,101.f,0.f,200.f,.20)==101.f
                  &&ui::ControllerHeldValue(100.f,101.f,0.f,200.f,1.60)==104.f
                  &&ui::ControllerHeldValue(198.f,199.f,0.f,200.f,1.60)==200.f
                  &&ui::ControllerHeldValue(2.f,1.f,0.f,200.f,1.60)==0.f,
              "controller hold keeps the native short step, accelerates repeat deltas and clamps actual bounds");
        auto& nr_chord = *runtime::kControllerShortcutSettings[0];
        check(nr_chord.AcceptsValue(static_cast<float>(trigger_chord))
                  && !nr_chord.AcceptsValue(static_cast<float>(pad::kLeftTrigger)),
              "each action uses actual runtime controller validation");
        const auto previous_recent = pad::recent_gamepad.exchange(true);
        pad::feature_chords[0] = trigger_chord;
        check(runtime::DisplayShortcut(pad::ShortcutAction::NR).chord == trigger_chord,
              "latest controller input displays the configured physical combo");
        pad::recent_gamepad = false;
        check(runtime::DisplayShortcut(pad::ShortcutAction::NR).chord == 0,
              "keyboard input selects the unchanged valid keyboard shortcut");
        pad::feature_chords[0] = 0;
        pad::recent_gamepad = true;
        check(runtime::DisplayShortcut(pad::ShortcutAction::NR).chord == 0,
              "unbound controller action retains available keyboard shortcut");
        pad::recent_gamepad = previous_recent;
        pad::menu_chord = trigger_chord;
        frame(); frame();
        controller_fixture->lt = controller_fixture->rt = .8f;
        frame(); frame();
        check(runtime::floating_menu_open, "two analog triggers open the actual floating menu");
        controller_fixture->lt = .45f;
        frame(); frame();
        check(runtime::floating_menu_open, "analog travel inside hysteresis keeps the actual menu open");
        controller_fixture->lt = controller_fixture->rt = 0.f;
        frame(); frame();
        controller_fixture->lt = controller_fixture->rt = .8f;
        frame(); frame();
        check(!runtime::floating_menu_open, "fresh analog trigger chord closes the actual menu");
        controller_fixture->lt = controller_fixture->rt = 0.f;
        frame(); frame();
        pad::menu_chord = pad::kDefaultChord;
        frame(); frame();
        press(pad::kDefaultChord);
        check(runtime::floating_menu_open && pad::gamepad_mode
                  && runtime::menu_host.drawn == runtime::MenuHostState::Surface::FLOATING,
              "real gamepad chord opens floating Nexus without the ReShade overlay");
        auto* window = ImGui::FindWindowByName(NR_NEXUS_ADDON_NAME "###nr_nexus_floating");
        for (unsigned size : {2u, 3u}) {
          runtime::menu_host.resize_request = size;
          frame(); frame();
          const auto center = ImVec2(window->Pos.x + window->Size.x * .5f, window->Pos.y + window->Size.y * .5f);
          check(std::abs(center.x - io.DisplaySize.x * .5f) <= 1.f
                    && std::abs(center.y - io.DisplaySize.y * .5f) <= 1.f,
                "controller's explicit larger sizes are centered, not expanded from the previous top-left");
        }
        runtime::menu_host.resize_request = 2;
        frame(); frame();
      }
      press(XINPUT_GAMEPAD_RIGHT_SHOULDER);
      if (runtime::ui_menu_page != static_cast<int>(Page::NEURAL_RENDERING)) {
        std::printf("controller page=%d mode=%d focused=%d nav=%08x\n", runtime::ui_menu_page,
                    pad::gamepad_mode, runtime::menu_host.focused, ImGui::GetCurrentContext()->NavId);
      }
      check(runtime::ui_menu_page == static_cast<int>(Page::NEURAL_RENDERING), "RB reaches the next actual page");
      press(XINPUT_GAMEPAD_LEFT_SHOULDER);
      check(runtime::ui_menu_page == static_cast<int>(Page::OVERVIEW), "LB returns to the previous actual page");
      press(XINPUT_GAMEPAD_LEFT_SHOULDER);
      check(runtime::ui_menu_page == static_cast<int>(Page::DIAGNOSTICS), "six primary pages wrap around");
      press(XINPUT_GAMEPAD_RIGHT_SHOULDER);
      press(XINPUT_GAMEPAD_RIGHT_SHOULDER);
      check(runtime::ui_menu_page == static_cast<int>(Page::NEURAL_RENDERING), "two RB edges advance two pages, not four");
      auto* const nav_context = ImGui::GetCurrentContext();
      const auto nr_switch = find("##nr_enable").id;
      check(items.contains(nr_switch), "the real NR enable switch is present");
      for (int n = 0; n < 12 && nav_context->NavId != nr_switch; ++n) {
        press(n < 6 ? XINPUT_GAMEPAD_DPAD_UP : XINPUT_GAMEPAD_DPAD_DOWN);
      }
      if (nav_context->NavId != nr_switch) {
        std::printf("controller focus actual=%08x requested=%08x window=%s mode=%d focused=%d flags=%x backend=%x\n",
            nav_context->NavId, nr_switch, nav_context->NavWindow ? nav_context->NavWindow->Name : "none",
            pad::gamepad_mode, runtime::menu_host.focused, io.ConfigFlags, io.BackendFlags);
        for (const auto& candidate : pad::focus.candidates) {
          if (candidate.visible) std::printf("visible candidate=%08x\n", candidate.id);
        }
      }
      check(nav_context->NavId == nr_switch, "native controller focus reaches the real NR enable switch");
      const auto expand = find("expand_all").id;
      const auto collapse = find("collapse_all").id;
      const auto reset = find("reset_page").id;
      const auto toolbar = [&] { return nav_context->NavId == expand || nav_context->NavId == collapse
          || nav_context->NavId == reset; };
      for (int n = 0; n < 8 && !toolbar(); ++n) press(XINPUT_GAMEPAD_DPAD_UP);
      check(toolbar(), "D-pad reaches the actual page tools from the settings child without A activation");
      for (int n = 0; n < 8 && nav_context->NavId != nr_switch; ++n) press(XINPUT_GAMEPAD_DPAD_DOWN);
      check(nav_context->NavId == nr_switch, "D-pad returns from page tools into the actual settings without A activation");
      io.AddMousePosEvent(160.f, 160.f); frame(); frame();
      check(!pad::gamepad_mode, "mouse movement switches the real menu away from controller navigation");
      io.AddMousePosEvent(161.f, 161.f); frame(); frame();
      press(XINPUT_GAMEPAD_DPAD_DOWN);
      check(pad::gamepad_mode, "controller direction resumes the same native menu navigation after mouse use");
      for (int n = 0; n < 8 && nav_context->NavId != nr_switch; ++n) press(XINPUT_GAMEPAD_DPAD_UP);
      check(nav_context->NavId == nr_switch, "input mode changes leave the actual settings reachable");
      const auto* guide_child=menu_settings_window();
      check(guide_child&&guide_child->ParentWindow
          &&guide_child->ParentWindow->InnerRect.Max.y-(guide_child->Pos.y+guide_child->Size.y)>=ui::SmallFontSize()-1.f,
          "controller action footer occupies fixed parent space below the actual scrolling child");
      const bool requested = runtime::enabled.load();
      press(XINPUT_GAMEPAD_A);
      check(runtime::enabled.load() != requested, "A activates the real NR setting");
      press(XINPUT_GAMEPAD_A);
      check(runtime::enabled.load() == requested, "A restores the real NR setting");
      pad::swap_confirm_back = true;
      press(XINPUT_GAMEPAD_B);
      check(runtime::enabled.load() != requested, "swapped physical right button confirms the same NR setting");
      press(XINPUT_GAMEPAD_B);
      check(runtime::enabled.load() == requested, "swapped confirmation restores the real setting");
      pad::swap_confirm_back = false;
      for (int n = 0; n < 4; ++n) press(XINPUT_GAMEPAD_DPAD_DOWN);
      check(nav_context->NavId != 0, "native ImGui gamepad navigation focuses real controls");
      auto* content = menu_settings_window();
      const float scroll_before = content->Scroll.y;
      controller_fixture->ry = -1.f;
      for (int n = 0; n < 24; ++n) frame();
      controller_fixture->ry = 0.f;
      frame(); frame();
      check(content->Scroll.y >= scroll_before && content->Scroll.y <= content->ScrollMax.y
                && (content->ScrollMax.y <= scroll_before + 1.f || content->Scroll.y > scroll_before),
            "the right stick actually moves scrollable content without leaving its bounds");
      if (nav_context->NavWindow == content && content->Scroll.y > scroll_before) {
        // NavRectRel is ImGui's private navigation scoring cache and can retain
        // pre-scroll coordinates. The public item receipt matches the focus
        // outline actually rendered in the current native child.
        const auto active = items.find(nav_context->NavId);
        check(active != items.end(), "right-stick scroll keeps a real focused control");
        const auto& rect = active->second.rect;
        if (rect.Min.y < content->InnerClipRect.Min.y - 1.f
            || rect.Max.y > content->InnerClipRect.Max.y + 1.f) {
          std::printf("scroll focused=%08x item=[%.1f,%.1f] clip=[%.1f,%.1f] scroll=%.1f\n",
              nav_context->NavId, rect.Min.y, rect.Max.y,
              content->InnerClipRect.Min.y, content->InnerClipRect.Max.y, content->Scroll.y);
        }
        check(rect.Min.y >= content->InnerClipRect.Min.y - 1.f
                  && rect.Max.y <= content->InnerClipRect.Max.y + 1.f,
              "right-stick scrolling retains a visible actual focus target");
      }
      const float remembered_scroll=content->Scroll.y;
      const ImGuiID remembered_focus=nav_context->NavId;
      std::vector<std::string> scroll_trace;
      const auto trace_scroll = [&](const char* label) {
        const auto* window = menu_settings_window();
        const auto item = items.find(remembered_focus);
        const auto rect = (item != items.end() ? item->second.rect : ImRect{});
        char record[1024]{};
        std::snprintf(record, sizeof(record),
            "%s page=%d appearing=%d scroll=%.1f target=%.1f saved=%.1f clip=%.1f..%.1f item=%.1f..%.1f nav=%08x win=%s nav_move=%d flags=%x scroll_flags=%x result=%08x request=%zu selected=%zu",
            label, runtime::ui_menu_page, window->Appearing, window->Scroll.y, window->ScrollTarget.y,
            runtime::menu_host.scroll[runtime::ui_menu_page], window->InnerClipRect.Min.y, window->InnerClipRect.Max.y,
            rect.Min.y, rect.Max.y, nav_context->NavId, nav_context->NavWindow ? nav_context->NavWindow->Name : "-",
            nav_context->NavMoveSubmitted, unsigned(nav_context->NavMoveFlags), unsigned(nav_context->NavMoveScrollFlags),
            nav_context->NavMoveResultLocal.ID,
            ui::controller::focus.requested ? ui::controller::focus.requested->key : size_t{},
            ui::controller::focus.selected ? ui::controller::focus.selected->key : size_t{});
        scroll_trace.emplace_back(record);
      };
      trace_scroll("before");
      const auto page_press = [&](uint32_t buttons) {
        controller_fixture->buttons = buttons;
        frame(); trace_scroll("pressed1");
        frame(); trace_scroll("pressed2");
        controller_fixture->buttons = 0;
        frame(); trace_scroll("released1");
        frame(); trace_scroll("released2");
      };
      page_press(XINPUT_GAMEPAD_RIGHT_SHOULDER);
      page_press(XINPUT_GAMEPAD_LEFT_SHOULDER);
      frame(); trace_scroll("after1");
      frame(); trace_scroll("after2");
      content=menu_settings_window();
      if (std::abs(content->Scroll.y-remembered_scroll)>1.f) {
        for (const auto& record : scroll_trace) std::puts(record.c_str());
      }
      check(std::abs(content->Scroll.y-remembered_scroll)<=1.f,
            "LB/RB restores the same page scroll position shared with mouse input");
      check(nav_context->NavId==remembered_focus,
            "returning to an unchanged page restores the last actual focus without pressing A");
      if (!embedded) {
        pad::swap_confirm_back = true;
        press(XINPUT_GAMEPAD_A);
        check(!runtime::floating_menu_open, "swapped physical bottom button closes the last focused menu surface");
        press(pad::kDefaultChord);
        check(runtime::floating_menu_open, "physical menu shortcut remains unchanged under swapped navigation");
        frame();frame();
        check(std::abs(menu_settings_window()->Scroll.y-remembered_scroll)<=1.f&&nav_context->NavId==remembered_focus,
              "reopening the same menu restores its scroll and last valid actual focus");
        pad::swap_confirm_back = false;
        press(XINPUT_GAMEPAD_B);
        check(!runtime::floating_menu_open, "B closes the last focused menu surface");
        press(pad::kDefaultChord);
        check(runtime::floating_menu_open, "controller chord reopens without a mouse");
      }
      const auto navigate = [&](Page page) {
        const auto current = static_cast<Page>(runtime::ui_menu_page);
        const int steps = (ui::menu_navigation::PagePosition(page) - ui::menu_navigation::PagePosition(current) + 6) % 6;
        for (int step = 0; step < steps; ++step) press(XINPUT_GAMEPAD_RIGHT_SHOULDER);
      };
      navigate(Page::OVERVIEW);
      check(profile::Snapshot() == baseline, "navigation and scrolling do not rewrite player settings");
      // Position focus on the real visible control for this targeted fixture;
      // activation, text entry, apply and cancellation all use physical sample A/B.
      const auto focus_item = [&](Item item) {
        pad::focus.requested.reset();
        ImGui::FocusWindow(item.window);
        ImGui::SetFocusID(item.id, item.window);
        frame(); frame();
        if (nav_context->NavId != item.id) {
          std::printf("text focus actual=%08x expected=%08x label=%s mode=%d focused=%d\n",
                      nav_context->NavId, item.id, item.label.c_str(), pad::gamepad_mode, runtime::menu_host.focused);
        }
        check(nav_context->NavId == item.id, "controller fixture focuses the selected real widget");
      };
      // Focus a known actual official button, then drive the same physical
      // D-pad samples used by the player. The relocated monitor shortcut
      // remains above the presets; official to custom navigation is unchanged.
      const auto official = find(ui::Tr("Max"));
      const auto custom = custom_slot_button(5);
      const auto monitor = find("status_details");
      focus_item(official);
      press(XINPUT_GAMEPAD_DPAD_DOWN);
      if (nav_context->NavId != custom.id) {
        std::printf("overview after Max: actual=%08x custom=%08x monitor=%08x\n",
                    nav_context->NavId, custom.id, monitor.id);
      }
      check(nav_context->NavId == custom.id, "Down from the official Max preset reaches the actual Custom 3 slot");
      check(monitor.rect.Max.y <= official.rect.Min.y + 1.f,
            "the actual monitor link is in the heading guide, before the preset controls");
      focus_item(monitor);
      press(XINPUT_GAMEPAD_DPAD_DOWN);
      const auto heading_destination=items.find(nav_context->NavId);
      check(heading_destination!=items.end()&&heading_destination->second.rect.Min.y>=monitor.rect.Max.y-1.f
                 &&heading_destination->second.rect.Min.y<=custom.rect.Max.y+1.f,
            "physical D-pad Down leaves the heading link for the real preset controls");
      focus_item(find("status_details"));
      const bool monitor_before=runtime::monitor_requested.load();
      press(XINPUT_GAMEPAD_A);
      check(runtime::monitor_requested.load()!=monitor_before, "A activates the actual heading monitor link");
      focus_item(find("status_details"));
      press(XINPUT_GAMEPAD_A);
      check(runtime::monitor_requested.load()==monitor_before, "A closes the same monitor without leaving the Overview");
      focus_item(find("status_details"));
      const auto shows_monitor_tip=[&]{
        const std::string hint=ui::Tr("Open the movable runtime monitor. Diagnostics remain available separately.");
        return std::ranges::any_of(tooltip_text,[&](const auto& line){return line.find(hint)!=std::string::npos;});
      };
      check(!shows_monitor_tip(),"actual controller focus does not show monitor tooltip immediately");
      for(int tick=0;tick<40;++tick)frame();
      check(shows_monitor_tip(),"actual controller focus shows monitor tooltip after 0.6 seconds stationary");
      check(std::ranges::any_of(tooltip_text,[](const auto& line){return line.find(ui::Tr(ui::kFrameReceiptHelp))!=std::string::npos;})
                &&std::ranges::any_of(tooltip_text,[](const auto& line){return line.find(ui::Tr(ui::kPclReceiptHelp))!=std::string::npos;}),
            "existing monitor focus explains actual FPS and PCL receipts without adding a navigation stop");
      controller_fixture->buttons=XINPUT_GAMEPAD_DPAD_RIGHT;
      frame();  // Host's real order: draw, then receive the new controller sample.
      check(pad::tooltip_navigation_input,"same physical sample marks ongoing controller navigation");
      frame();  // First actual menu draw consuming that sample.
      check(!shows_monitor_tip(),"actual ongoing controller navigation hides monitor tooltip at its next draw");
      frame();
      check(!shows_monitor_tip(),"held direction does not start or re-show help");
      controller_fixture->buttons=0;
      frame();
      focus_item(find("open_presets"));
      press(XINPUT_GAMEPAD_A);
      check(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel),
            "A opens the actual preset library");
      manager::Navigate(1);
      frame(); frame();
      const auto field_label = std::string("##") + ui::Tr("Preset name");
      const auto field = find(field_label.c_str());
      const auto assisted_id = ImHashStr("###assisted_input", 0, field.id);
      auto original_name = std::string(manager::name);
      focus_item(items.at(assisted_id));
      press(XINPUT_GAMEPAD_A);
      check(ui::text_input::controller_text.field == field.id && !renodx::addons::dlss5::unicode_input::Busy(),
            "A opens the same-host gamepad editor instead of spawning a native keyboard dialog");
      // Default focus is a real key. D-pad selects and A edits the draft.
      press(XINPUT_GAMEPAD_DPAD_RIGHT);
      const auto previous_size = ui::text_input::controller_text.editor.draft.size();
      press(XINPUT_GAMEPAD_A);
      check(ui::text_input::controller_text.editor.draft.size() == previous_size + 1
                && std::string(manager::name) == original_name,
            "D-pad and A type one character into the private draft without writing original settings");
      focus_item(find("controller_text_apply"));
      press(XINPUT_GAMEPAD_A);
      check(ui::text_input::controller_text.field == 0 && std::string(manager::name).size() == original_name.size() + 1,
            "A applies gamepad text through the actual preset name field");
      const auto applied_name = std::string(manager::name);
      {
        ui::text_input::ControllerEditor editor;
        check(editor.Start("中文😀", 18, false), "existing Unicode text opens without loss");
        editor.Backspace();
        std::string unicode;
        check(renodx::addons::dlss5::unicode_input::internal::WideToUtf8(editor.draft, &unicode)
                  && unicode == "中文", "backspace removes an entire UTF-16 surrogate pair");
        editor.scalar = true;
        editor.hex = "1F600";
        check(editor.InsertScalar() && renodx::addons::dlss5::unicode_input::internal::WideToUtf8(editor.draft, &unicode)
                  && unicode == "中文😀", "Unicode scalar keys can insert characters outside basic keyboard pages");
        editor.scalar = true;
        editor.hex = "D800";
        check(!editor.InsertScalar(), "invalid UTF-16 surrogate scalar is rejected");
        check(!editor.Insert(L"12345678"), "UTF-8 byte capacity is checked before changing the draft");
      }
      focus_item(items.at(assisted_id));
      press(XINPUT_GAMEPAD_A);
      check(ui::text_input::controller_text.field == field.id, "same field reopens");
      press(XINPUT_GAMEPAD_DPAD_RIGHT);
      press(XINPUT_GAMEPAD_A);
      press(XINPUT_GAMEPAD_B);
      check(ui::text_input::controller_text.field == 0 && std::string(manager::name) == applied_name,
            "B cancels private editing and preserves the original name");
      std::memcpy(manager::name, original_name.c_str(), original_name.size() + 1);
      manager::Navigate(0);
      ImGui::ClosePopupToLevel(0, true);
      frame(); frame();
      // Capture the actual active controller state (including fixed footer
      // and source-vector LB/RB), not the final keyboard test state.
      press(XINPUT_GAMEPAD_DPAD_DOWN);
      frame();frame();
      interaction = "native ImGui gamepad events through the production controller adapter (synthetic physical samples), including same-host preset text Apply/Cancel";
      restore_floating_fixture = [&, old_overlay, old_monitor, old_chord, old_icons, old_width, old_height, old_display] {
        runtime::floating_menu_open = false;
        runtime::CloseFloatingMenu();
        pad::state.ReleaseNavigation(io);
        pad::state = {};
        pad::gamepad_mode = false;
        pad::right_stick_y = 0.f;
        pad::focus = {};
        pad::menu_chord = old_chord;
        pad::icon_style = old_icons;
        controller_fixture.reset();
        floating_menu_fixture = false;
        embedded_menu_fixture = true;
        runtime::hud_overlay_open = old_overlay;
        runtime::monitor_requested = old_monitor;
        runtime::menu_host = {};
        panel_width = old_width;
        panel_height = old_height;
        io.DisplaySize = old_display;
      };
    }
    if (scenario.action == "layer-view") {
      namespace lv = ui::layer_view;
      const auto previous = lv::GetRequest();
      const auto detail_previous = lv::DetailsWanted();
      lv::SetRequest({.consumer=lv::Reader::NR,.mode=lv::Mode::OFF});
      settle();
      const auto select = [&](const char* id, const char* option) {
        const auto combo = ImHashStr(id, 0, menu_settings_window()->ID);
        const auto button = ImHashStr(ui::Tr(option), 0, combo);
        if (items.contains(button)) {
          click(items.at(button));
        } else {
          check(items.contains(combo), "layer view exposes the actual choice control");
          click(items.at(combo));
          click(find(ui::Tr(option)));
        }
        settle();
      };
      check(!lv::Wanted(lv::Reader::NR) && !lv::Wanted(lv::Reader::FG), "default layer view is truly Off");
      select("##layer_consumer", "FG");
      select("##layer_view_mode", "Depth");
      check(lv::Wanted(lv::Reader::FG) && !lv::Wanted(lv::Reader::NR),
            "the live layer view is requested only for the selected consumer");
      select("##layer_view_mode", "All");
      check(lv::GetRequest().mode == lv::Mode::ALL, "the combined view has its own mode");
      const auto detail = find("Actual input details");
      if (!(detail.status & ImGuiItemStatusFlags_Opened)) click(detail);
      check(lv::DetailsWanted(), "the actual metadata sampler follows its advanced disclosure");
      lv::PublishDetails(lv::Details{.api=lv::Api::DX12,.consumer=lv::Reader::FG,
          .motion={.resource=1,.format=DXGI_FORMAT_R16G16_FLOAT,
              .region={.width=1280,.height=720},.origin=lv::Origin::NVOF},
          .depth={.resource=2,.format=DXGI_FORMAT_R32_FLOAT,
              .region={.width=1280,.height=720},.origin=lv::Origin::PLANE},
          .motion_scale_x=1280.f,.motion_scale_y=720.f,.jitter_known=true,
          .depth_direction_known=true,.depth_near_one=true,.render_width=1280,.render_height=720,
          .output_width=1920,.output_height=1080});
      settle();
      check(shows_temporal_text(std::string(ui::Tr("Motion")) + ": " + ui::Tr("NVIDIA Optical Flow"))
                && shows_temporal_text(std::string(ui::Tr("Depth")) + ": " + ui::Tr("Depth plane")),
            "the diagnostics readout reflects the actual reported source tags, not the selected label");
      check(shows_temporal_text(ui::Tr("Latest accepted input (all outputs)")),
            "unassociated metadata is explicitly a session-wide receipt");
      // The exact GPU preview lease would carry its own Details even when
      // another output has published a newer session-wide observation.
      {
        auto original_request = lv::GetRequest();
        auto selected = std::make_shared<lv::Preview>();
        selected->request = original_request;
        selected->details = {.consumer=lv::Reader::FG, .context=11, .frame_serial=73};
        // Final-output association now inspects the actual runtime's API and
        // window. Reuse real interface fixtures instead of opaque sentinel addresses.
        OutputRuntimeFixture owner_runtime, another_runtime;
        owner_runtime.device.api = another_runtime.device.api = reshade::api::device_api::vulkan;
        auto* owner = &owner_runtime;
        auto* another = &another_runtime;
        {
          std::lock_guard lock(lv::gui_mutex);
          auto& surface = lv::gui_surfaces[owner];
          surface.current = selected.get();
          surface.reads.push_back({.preview=selected});
        }
        const auto bound = lv::CurrentGuiInput(owner, original_request);
        check(bound && bound->context == 11 && bound->frame_serial == 73
                  && !lv::CurrentGuiInput(another, original_request),
              "shown preview readout retains exact output lease rather than global metadata");
        ++original_request.generation;
        check(!lv::CurrentGuiInput(owner, original_request), "request change invalidates the old preview readout");
        {
          std::lock_guard lock(lv::gui_mutex);
          lv::gui_surfaces.erase(owner);
        }
      }
      select("##layer_consumer", "NR");
      lv::PublishDetails(lv::Details{.consumer=lv::Reader::NR,.nr_pass=1});
      settle();
      check(shows_temporal_text(std::string("NR · ") + ui::Tr("Pass") + " 1"),
            "NR image and receipt identify the first logical pass consistently");
      select("##layer_consumer", "FG");
      select("##layer_view_mode", "Off");
      check(!lv::Wanted(lv::Reader::FG), "Off stops the extra GPU view request even when details remain open");
      click(find("Actual input details"));
      check(!lv::DetailsWanted(), "collapsing the details stops their metadata demand");
      // The evidence image deliberately shows the genuine unavailable state:
      // no game resources or rendered diagnostics image are fabricated.
      select("##layer_view_mode", "All");
      interaction = "production Diagnostics controls, synthetic metadata receipt only; no GPU layer capture";
      restore_floating_fixture = [previous, detail_previous] {
        lv::SetRequest(previous);
        lv::SetDetailsWanted(detail_previous);
        lv::ForgetConsumed(0);
      };
    }
    if (scenario.action == "tab-motion") {
      const bool old_motion = runtime::ui_animations.exchange(true);
      const bool old_system_motion = runtime::ui_system_animations.exchange(true);
      ui::SetInteractionMotionAllowed(true);
      ui::ResetInteractionMotion();
      runtime::ui_menu_page = static_cast<int>(ui::menu_navigation::Page::OVERVIEW);
      frame(); frame();
      click(find(ui::Tr("Upscaling")));
      check(runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::UPSCALING)
                && ui::tab_motion.selection == 2 && ui::tab_motion.animating,
            "actual tab click changes the page immediately while its underline is still moving");
      if (scenario.id == "tab-motion-end") {
        for (int tick = 0; tick < 12; ++tick) frame();
        check(!ui::tab_motion.animating, "the actual production underline settles after elapsed time");
      }
      interaction = scenario.id == "tab-motion-mid"
          ? "real tab click, selected page active immediately; transient underline"
          : "same real tab click, steady selected page after the short transition";
      restore_floating_fixture = [old_motion, old_system_motion] {
        runtime::ui_animations = old_motion;
        runtime::ui_system_animations = old_system_motion;
        ui::SetInteractionMotionAllowed(old_motion && old_system_motion);
        ui::ResetInteractionMotion();
      };
    }
    if (scenario.action == "welcome") {
      using Page = ui::menu_navigation::Page;
      const auto welcome_root = std::filesystem::current_path() / std::filesystem::path(scenario.id);
      check(SetEnvironmentVariableW(L"LOCALAPPDATA", welcome_root.c_str()) != 0,
            "isolate shared welcome state in the current D-drive fixture");
      const auto old_welcome = runtime::ui_welcomed.load();
      const auto old_checked = runtime::ui_welcome_open_checked;
      const auto old_revisit = runtime::ui_revisit_welcome;
      bool old_ini = false;
      const bool had_ini = renodx::addons::dlss5::configuration::Get(nullptr, runtime::kConfigSection, "UiWelcomed", old_ini);
      runtime::ui_welcomed = false;
      runtime::ui_welcome_open_checked = false;
      runtime::ui_revisit_welcome = false;
      const auto nr = runtime::enabled.load(), sr = renodx::addons::dlss5::sr::enabled.load();
      const auto hdr = renodx::addons::dlss5::hdr::backend.load();
      frame(); frame();
      check(find("welcome_done").id != 0 && !runtime::ReadWelcomeCompletion(),
            "the first visible Overview shows the full welcome without completing it");
      const auto has_welcome_text = [&](const char* key) {
        return std::ranges::any_of(rendered_text, [&](const auto& item) { return item.text == ui::Tr(key); });
      };
      for (const char* feature : ui::text::kWelcomeFeatures) {
        check(has_welcome_text(feature), "the welcome submits each of the seven approved feature descriptions");
      }
      check(has_welcome_text(ui::text::kWelcomeStart), "the welcome includes the Balanced recommendation and User Guide");
      const auto reveal_welcome_action = [&](const char* key) {
        auto item = find(key);
        auto* scroller = menu_settings_window();
        const auto visible = [&] {
          const auto center = item.rect.GetCenter();
          return scroller->InnerClipRect.Contains(center) && item.window->InnerClipRect.Contains(center);
        };
        // The card is auto-height and belongs to the surrounding settings
        // scroller. At large font sizes its link/button starts below the
        // viewport; scrolling the card itself cannot reveal them.
        if (!visible()) {
          const auto center = item.rect.GetCenter();
          ImGui::SetScrollY(scroller, scroller->Scroll.y + center.y - scroller->InnerClipRect.GetCenter().y);
          frame(); frame();
          item = find(key);
        }
        check(visible(), "the real welcome action can be revealed in its settings scroller");
        return item;
      };
      // The real link dispatches the official Wiki URL off the render thread.
      // Replace the existing shell endpoint, never open a browser from a test.
      namespace dialogs = renodx::addons::dlss5::presets::dialogs;
      static std::atomic_int guide_open{0};
      guide_open = 0;
      const auto previous_shell = dialogs::internal::shell_execute;
      dialogs::internal::shell_execute = +[](HWND, LPCWSTR verb, LPCWSTR target, LPCWSTR, LPCWSTR, INT) -> HINSTANCE {
        guide_open = verb && std::wstring_view(verb) == L"open" && target
                && std::wstring_view(target) == L"https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide" ? 1 : -1;
        return reinterpret_cast<HINSTANCE>(33);
      };
      click(reveal_welcome_action("welcome_user_guide"));
      const auto guide_deadline = GetTickCount64() + 5000;
      while (guide_open.load() == 0 && GetTickCount64() < guide_deadline) Sleep(1);
      dialogs::internal::shell_execute = previous_shell;
      check(guide_open.load() == 1 && !runtime::ReadWelcomeCompletion(),
            "actual User Guide link opens the official Wiki without dismissing the welcome");
      click(reveal_welcome_action("welcome_done"));
      frame(); frame();
      check(runtime::ui_welcomed.load() && runtime::ReadWelcomeCompletion(),
            "the actual Start playing button completes the shared user guide");
      const auto directory = runtime::WelcomeCompletionPath().parent_path();
      check(!runtime::ClaimVersionHighlightsAt(directory, NR_NEXUS_VERSION, true, true),
            "first installation already recorded the installed version: no second automatic guide");
      check(runtime::ClaimVersionHighlightsAt(directory, "9.8.7", true, true)
                && !runtime::ClaimVersionHighlightsAt(directory, "9.8.7", true, true),
            "an available version highlights card is claimed only once across games");
      check(!runtime::ClaimVersionHighlightsAt(directory, "9.8.8", true, false)
                && !runtime::ClaimVersionHighlightsAt(directory, "9.8.8", true, true)
                && !runtime::ClaimVersionHighlightsAt(directory, "9.8.7", true, true),
            "silent updates and rollback do not cause later duplicate prompts");
      check(!runtime::ClaimVersionHighlightsAt(directory, "9.8.9", false, true)
                && !runtime::ClaimVersionHighlightsAt(directory, "9.8.9", true, true),
            "a version without a summary does not generate an automatic card");

      check(runtime::enabled.load() == nr && renodx::addons::dlss5::sr::enabled.load() == sr
                && renodx::addons::dlss5::hdr::backend.load() == hdr,
            "welcome dismissal never changes rendering settings");
      const bool card_visible = std::ranges::any_of(rendered_text, [&](const auto& item) {
        return item.text == ui::Tr(ui::text::kWelcomeTitle);
      });
      check(!card_visible, "dismissed guide does not occupy the normal Overview");
      runtime::ui_menu_page = static_cast<int>(Page::GENERAL);
      frame(); frame();
      click(find("quick_start"));
      frame(); frame();
      check(runtime::ui_menu_page == static_cast<int>(Page::OVERVIEW) && runtime::ui_revisit_welcome
                && find("welcome_done").id != 0 && runtime::ReadWelcomeCompletion(),
            "General Quick start reopens the same welcome without erasing shared completion");
      restore_floating_fixture = [&, old_welcome, old_checked, old_revisit, old_ini, had_ini] {
        runtime::ui_welcomed = old_welcome;
        runtime::ui_welcome_open_checked = old_checked;
        runtime::ui_revisit_welcome = old_revisit;
        runtime::ui_return_page.reset();
        SetEnvironmentVariableW(L"LOCALAPPDATA", profile_fixture_root.c_str());
        if (had_ini) renodx::addons::dlss5::configuration::Set(nullptr, runtime::kConfigSection, "UiWelcomed", old_ini);
        else WritePrivateProfileStringA(runtime::kConfigSection, "UiWelcomed", nullptr, ".\\ReShade.ini");
      };
      interaction = "first-run guide, actual dismissal and reopened guide; shared completion and settings preserved";
    }
    if (scenario.action.starts_with("overview-community")) {
      const bool known = scenario.action == "overview-community-known";
      const auto* previous = report_db::view_provider.load();
      if (known) {
        static const report_db::ViewProvider provider{
            .export_rules = [] { return Json::array(); },
            .share = [] {
              static const auto view = std::make_shared<const report_db::View>(report_db::View{
                  .game_id = "sample-game", .api = "dx11", .route = "native",
                  .game_name_en = "Synthetic game", .game_name_zh = "示例游戏"});
              return view;
            }};
        report_db::view_provider = &provider;
      }
      // Drive the real report editor with an isolated user store. Only the HTTP
      // receiver is replaced; storage, batching and acknowledgement stay real.
      static std::filesystem::path contribution_test_root;
      static unsigned contribution_posts = 0;
      namespace delivery = report_ui::community;
      contribution_test_root = profile_fixture_root / L"cc" / delivery::RandomId().substr(0, 8);
      contribution_posts = 0;
      const auto previous_root = report_ui::contribution_root;
      const auto previous_send = report_ui::private_send;
      report_ui::contribution_root = +[] { return contribution_test_root; };
      report_ui::private_send = +[](std::string_view wire) {
        const auto payload = Json::parse(wire);
        ++contribution_posts;
        Json records = Json::array();
        for (const auto& record : payload.at("records")) records.push_back({
            {"record_id", record.at("record_id")}, {"digest", record.at("digest")}, {"status", "accepted"}});
        const Json receipt{{"intake_schema", 1}, {"dataset", "scene-feed"}, {"batch_id", payload.at("batch_id")},
            {"digest", payload.at("digest")}, {"receipt_id", delivery::RandomId()}, {"status", "received"}, {"records", records}};
        return delivery::Response{.code = 202, .body = delivery::Canonical(receipt)};
      };
      if (known) {
        for (const char* game : {"sample-game", "previous-game"}) {
          report_ui::submission::Report sample;
          sample.game_id = game;
          sample.api = "dx11";
          sample.route = "native";
          sample.sr_requested = true;
          sample.results[1] = {.status = report_ui::submission::Status::PASSED, .motion = "native", .depth = "discovered"};
          const Json source{{"executable", std::string(game) + ".exe"}, {"source_api", "dx11"}};
          const Json evidence = Json::array({{{"consumer", "sr"}, {"field", "motion"}, {"requested", true},
              {"actual", true}, {"source", "native"}, {"status", "consumed"}}});
          check(delivery::Persist(contribution_test_root, {{"report", report_ui::submission::ObservedReport(sample)},
                    {"identity", source}, {"observations", evidence}, {"rules", Json::array()}}),
                "real observation serializer persists the two synthetic game identities");
        }
      }
      frame(); frame();
      check(runtime::issue_report::step.load() == report_ui::Step::kClosed
                && !runtime::issue_report::worker_active.load(),
            "the Overview contribution link does not collect or open a report before a click");
      const auto link = find("overview_community");
      check(runtime::hook_point.load() == runtime::kHookPresent
                && std::ranges::none_of(items, [](const auto& entry) {
                     return entry.second.label == std::string("###") + ui::Tr(ui::text::kOpenPresentSettings);
                   }), "the Overview keeps contribution without an unrelated Present settings shortcut");
      check(link.rect.Max.x <= link.window->InnerClipRect.Max.x + 1.f,
            "the Overview contribution link fits the current host width");
      if (scenario.action == "overview-community-open" || known) {
        click(link);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (runtime::issue_report::worker_active.load() && std::chrono::steady_clock::now() < deadline) {
          frame();
          Sleep(1);
        }
        frame(); frame();
        check(runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::DIAGNOSTICS)
                  && runtime::issue_report::step.load() == report_ui::Step::kCompatibility
                  && !runtime::issue_report::worker_active.load() && !report_ui::editor.saved,
              "one actual Overview click opens the existing editable contribution flow without saving or submitting");
        check(std::ranges::any_of(items, [](const auto& entry) {
                return entry.second.label == std::string("###") + ui::Tr(ui::text::kOpenPresentSettings);
              }), "the Present settings action remains in Diagnostics");
        const auto contribution = find("community_send_all");
        check(contribution.window->InnerClipRect.Contains(contribution.rect.GetCenter())
                  && std::ranges::none_of(items, [](const auto& entry) {
                       return entry.second.label.find("compatibility_game") != std::string::npos;
                     }) && contribution_posts == 0,
              "the default private contribution is a single explicit action without form fields");
        if (known) {
          check(!contribution.disabled && report_ui::editor.inventory.games == 2 && report_ui::editor.inventory.records == 2,
                "the currently selected game does not restrict historical results");
          click(find("community_details")); frame(); frame();
          check(std::ranges::any_of(rendered_text, [](const auto& entry) {
                  return entry.text.find("previous-game") != std::string::npos; }), "expanded details show the previous game");
          click(contribution);
          const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
          while (runtime::issue_report::worker_active.load() && std::chrono::steady_clock::now() < until) { frame(); Sleep(1); }
          frame(); frame();
          check(!runtime::issue_report::worker_active.load() && contribution_posts == 1
                && report_ui::editor.inventory.received == 2 && report_ui::editor.inventory.records == 0
                && find("community_send_all").disabled, "one real click sends both games and verifies the matching receipt");
        } else {
          check(contribution.disabled && report_ui::editor.inventory.records == 0, "no results means no upload");
        }
        restore_floating_fixture = [previous, previous_root, previous_send] {
          report_ui::contribution_root = previous_root;
          report_ui::private_send = previous_send;
          runtime::issue_report::step = report_ui::Step::kClosed;
          report_ui::editor = {};
          runtime::ui_open_community_report = false;
          report_db::view_provider = previous;
        };
        interaction = "explicit Overview link opens the same compatibility editor; no upload or export";
      } else {
        report_ui::contribution_root = previous_root;
        report_ui::private_send = previous_send;
        interaction = "passive narrow community entry, no report collection before the explicit click";
      }
    }
    if (scenario.action == "overview-window-hint") {
      namespace pad = ui::controller;
      const auto old_key = runtime::floating_menu_key.exchange(
          static_cast<uint32_t>(runtime::kSetFloatingMenuKey.fallback));
      const auto old_chord = pad::menu_chord.exchange(pad::kDefaultChord);
      const auto old_icon = pad::icon_style.exchange(1u);
      const auto old_overlay = runtime::hud_overlay_open.load();
      const auto old_floating = runtime::floating_menu_open.load();
      const auto old_monitor = runtime::monitor_requested.load();
      constexpr size_t monitor_index=static_cast<size_t>(pad::ShortcutAction::MONITOR);
      const auto old_monitor_key=runtime::monitor_hotkey.exchange(VK_F10);
      const auto old_monitor_chord=pad::feature_chords[monitor_index].exchange(XINPUT_GAMEPAD_BACK|XINPUT_GAMEPAD_DPAD_UP);
      const auto old_recent=pad::recent_gamepad.exchange(false);
      runtime::hud_overlay_open = true;
      runtime::floating_menu_open = false;
      runtime::monitor_requested = false;
      runtime::menu_host = {};
      embedded_menu_fixture = true;
      floating_menu_fixture = false;
      const auto expected_hint = [&] {
        const auto binding = runtime::floating_menu_key.load();
        const auto key = (binding ? runtime::VirtualKeyName(binding) : std::string{});
        const std::string chord=pad::menu_chord.load()?ui::kShortcutGlyphMarker:"";
        char text[512]{};
        if (!key.empty() && !chord.empty()) {
          std::snprintf(text, sizeof(text), ui::Tr("Press %s or %s to open the Nexus window."), key.c_str(), chord.c_str());
        } else if (!key.empty() || !chord.empty()) {
          std::snprintf(text, sizeof(text), ui::Tr("Press %s to open the Nexus window."),
                        (key.empty() ? chord : key).c_str());
        } else {
          std::snprintf(text, sizeof(text), "%s", ui::Tr("Set a shortcut in General to open the Nexus window."));
        }
        return std::string(text);
      };
      const auto check_guidance = [&] {
        frame(); frame();
        const auto expected = expected_hint();
        const auto* body = menu_settings_window();
        const auto marker=expected.find(ui::kShortcutGlyphMarker);
        const std::array<std::string,2> parts{expected.substr(0,marker),marker==std::string::npos?std::string{}:expected.substr(marker+1)};
        for(const auto& part:parts){
          if(part.empty()) continue;
          const auto actual=std::ranges::find_if(rendered_text,[&](const auto& item){return item.window==body&&item.text==part;});
          check(actual!=rendered_text.end(),"embedded Overview shows current localized shortcut guidance");
          check(actual->rect.Min.x>=body->InnerClipRect.Min.x-1.f&&actual->rect.Max.x<=body->InnerClipRect.Max.x+1.f
              &&actual->rect.Max.y<=find("open_presets").rect.Min.y+1.f,
              "actual text around the rendered vector guidance fits before profiles at narrow width");
        }
        check(std::ranges::none_of(items, [&](const auto& item) {
          return item.second.label == expected || item.second.label.ends_with("###open_nexus_window");
        }), "the guidance is not an interactive control and no direct-open button is created");
      };
      const auto check_monitor_guide = [&] {
        frame(); frame();
        const auto monitor=find("status_details");
        const auto expected=runtime::BothShortcuts(pad::ShortcutAction::MONITOR);
        const std::string caption=std::string(ui::Tr("Monitor"))+(expected.key.empty()?"":" · "+expected.key);
        check(monitor.label.starts_with(caption), "the real monitor link uses its valid current keyboard binding");
        check(monitor.rect.Max.x<=menu_settings_window()->InnerClipRect.Max.x+1.f
                 &&monitor.rect.Max.y<=find("open_presets").rect.Min.y+1.f,
              "monitor text link stays inside the heading guide at narrow width");
        check(std::ranges::count_if(items,[](const auto& item){
              return item.second.label.ends_with("###status_details");})==1,
              "monitor has exactly one interactive action");
        if (scenario.id == "overview-window-hint-wide-en") {
          const auto statement=expected_hint();
          const auto marker=statement.find(ui::kShortcutGlyphMarker);
          const auto first=statement.substr(0,marker);
          const auto opening=std::ranges::find_if(rendered_text,[&](const auto& text){
            return text.window==menu_settings_window()&&text.text==first;
          });
          check(opening!=rendered_text.end()&&std::abs(opening->rect.Min.y-monitor.rect.Min.y)<=3.f,
                "the two actual shortcut hints share one row when both fit the embedded host");
          const auto title=std::ranges::find_if(rendered_text,[&](const auto& text) {
            return text.window==menu_settings_window()&&text.text==ui::Tr("Overview");
          });
          check(title!=rendered_text.end() && title->rect.Max.x<opening->rect.Min.x &&
                title->rect.Min.y<monitor.rect.Max.y && monitor.rect.Min.y<title->rect.Max.y,
              "the actual wide Overview places its title left and both shortcut guides on the same right-aligned row");
          const auto tail=marker==std::string::npos?first:statement.substr(marker+1);
          const auto ending=std::ranges::find_if(rendered_text,[&](const auto& text){
            return text.window==menu_settings_window()&&text.text==tail;
          });
          const auto separator=std::ranges::find_if(rendered_text,[&](const auto& text){
            return text.window==menu_settings_window()&&text.text=="·"&&
                std::abs(text.rect.Min.y-monitor.rect.Min.y)<=3.f;
          });
          check(ending!=rendered_text.end()&&separator!=rendered_text.end()&&
                ending->rect.Max.x+1.f<=separator->rect.Min.x&&
                separator->rect.Max.x+1.f<=monitor.rect.Min.x&&
                monitor.rect.Max.x<=menu_settings_window()->InnerClipRect.Max.x,
              "actual title guide fragments, separator and monitor link do not overlap or clip at the visible edge");
        }
        if(expected.chord){
          check(monitor.label.starts_with(caption+(expected.key.empty()?" · ":" / ")),
                "the actual handpad glyph accompanies the monitor link independently of input mode");
          const auto ink=ui::ShortcutGlyphColors().ink;
          check(std::ranges::count_if(monitor.window->DrawList->VtxBuffer,[&](const auto& v){
                return v.col==ink && monitor.rect.Contains(v.pos);})>20,
                "actual monitor link draws the vector button legend inside its focusable rectangle");
          if (scenario.id == "overview-window-hint-wide-en") {
            // The text item's bounds alone can hide clipped outline vertices.
            const float right=monitor.window->InnerClipRect.Max.x;
            check(std::ranges::none_of(monitor.window->DrawList->VtxBuffer,[&](const auto& v){
                  return v.col==ink && v.pos.y>=monitor.rect.Min.y-1.f &&
                      v.pos.y<=monitor.rect.Max.y+1.f && v.pos.x>right &&
                      v.pos.x>=monitor.rect.Min.x;}),
                  "all actual right-aligned monitor chord geometry stays inside the visible body");
          }
        } else {
          check(monitor.label==caption+"###status_details","unbound controller adds no space or separator");
        }
      };
      check_guidance();
      check_monitor_guide();
      if (scenario.language == 1 || scenario.language == ui::kLanguageCount - 1) {
        pad::recent_gamepad=true;check_monitor_guide();
        runtime::monitor_hotkey=0;check_monitor_guide();
        pad::feature_chords[monitor_index]=0;check_monitor_guide();
        runtime::monitor_hotkey=VK_F10;check_monitor_guide();
        pad::feature_chords[monitor_index]=XINPUT_GAMEPAD_BACK|XINPUT_GAMEPAD_DPAD_UP;
        pad::recent_gamepad=false;check_monitor_guide();
        runtime::floating_menu_key = ui::hotkey::kCtrl | ui::hotkey::kAlt | VK_F12;
        pad::menu_chord = pad::kLeftTrigger | pad::kRightTrigger;
        pad::icon_style = 2u;
        check_guidance();
        pad::menu_chord = 0;
        check_guidance();
        runtime::floating_menu_key = 0;
        check_guidance();
        pad::menu_chord = pad::kDefaultChord;
        check_guidance();
        runtime::floating_menu_key = static_cast<uint32_t>(runtime::kSetFloatingMenuKey.fallback);
        pad::icon_style = 1;
        check_guidance();
      }
      interaction = "embedded production Overview read-only dynamic shortcut guidance; physical game not running";
      restore_floating_fixture = [&, old_key, old_chord, old_icon, old_overlay, old_floating, old_monitor,
                                  old_monitor_key, old_monitor_chord, old_recent] {
        runtime::monitor_hotkey=old_monitor_key;
        pad::feature_chords[monitor_index]=old_monitor_chord;
        pad::recent_gamepad=old_recent;
        runtime::floating_menu_key = old_key;
        pad::menu_chord = old_chord;
        pad::icon_style = old_icon;
        runtime::hud_overlay_open = old_overlay;
        runtime::floating_menu_open = old_floating;
        runtime::monitor_requested = old_monitor;
        runtime::menu_host = {};
      };
    }
    if (scenario.action == "overview-gauge") {
      const auto old_active = profile::active;
      profile::active = 1;
      // Use the existing production Overview with explicit deterministic
      // receipt values. These are example inputs, not physical game data.
      window_evidence.summary.fps_label = "OS FPS";
      window_evidence.summary.fps = "116";
      window_evidence.summary.base = "39";
      window_evidence.summary.fg = "3x";
      window_evidence.summary.pcl = "42.0ms";
      overview_receipt_fixture = &window_evidence;
      frame(); frame();
      const auto metric = [&](std::string_view value) {
        const auto item = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == menu_settings_window() && text.text == value;
        });
        check(item != rendered_text.end(), (std::string("actual gauge renders receipt text: ") + std::string(value)).c_str());
        return item->rect;
      };
      const auto headline=metric(ui::Tr("FPS")), fg_label=metric(ui::Tr("FG multiplier")), pcl=metric(ui::Tr("Latency (PCL)"));
      const auto fps=metric("116"), fg_number=metric("3"), fg_unit=metric("×"), latency=metric("42.0"), unit=metric("ms");
      check(std::abs(fps.Max.y-fg_number.Max.y)<=2.f&&std::abs(fps.Max.y-latency.Max.y)<=2.f,
            "actual metric values share a baseline at both viewport widths");
      if (scenario.id=="overview-gauge-wide") {
        const auto official=find(ui::Tr("Lite")).rect;
        const auto custom=custom_slot_button(5).rect;
        const float center=(official.Min.y+custom.Max.y)*.5f;
        const float metric_top=(std::min)({headline.Min.y,fg_label.Min.y,pcl.Min.y});
        const float metric_bottom=(std::max)({fps.Max.y,fg_number.Max.y,latency.Max.y});
        check(std::abs((metric_top+metric_bottom)*.5f-center)<=3.f,
              "wide instruments vertically center on the actual two rows of profile buttons, not their title");
      }
      check(std::abs(headline.GetCenter().x-fps.GetCenter().x)<=2.f
                &&std::abs(fg_label.GetCenter().x-(fg_number.Min.x+fg_unit.Max.x)*.5f)<=2.f
                &&std::abs(pcl.GetCenter().x-(latency.Min.x+unit.Max.x)*.5f)<=2.f,
            "labels center on actual rate, delivered multiplier and latency units");
      check(std::ranges::none_of(rendered_text,[&](const auto& text) {
                return text.window==menu_settings_window() &&
                    text.text.starts_with(std::string(ui::Tr("Requested")) + ": ");
              }), "Overview switches no longer repeat their requested on/off state");
      check(fps.GetHeight()>headline.GetHeight()*1.5f&&fps.GetHeight()>fg_number.GetHeight()
                &&fps.GetHeight()>latency.GetHeight()&&latency.GetHeight()>unit.GetHeight()*1.35f,
            "actual display rate is the main instrument; multiplier and latency remain readable");
      check(std::ranges::none_of(rendered_text,[&](const auto& text){
        return text.window==menu_settings_window()&&text.text=="39";}),
            "Overview no longer exposes base FPS, while the monitor contract still retains it");
      window_evidence.summary.fg="4x";frame();frame();metric("4");
      window_evidence.summary.fg=ui::Tr("Not enabled");frame();frame();metric(ui::Tr("Off"));
      window_evidence.summary.fg=ui::Tr("Pending confirmation");frame();frame();metric(ui::Tr("Pending"));
      window_evidence.summary.fg="3x";frame();frame();
      check(find("status_details").rect.Max.y <= find("open_presets").rect.Min.y+1.f,
            "the unique monitor link precedes the performance and preset instruments");
      window_evidence.summary.pcl.clear(); frame(); frame();
      metric("—");
      check(std::ranges::none_of(rendered_text, [&](const auto& text) {
        return text.window == menu_settings_window() && text.text == "ms";
      }), "unknown latency shows a dash without a fabricated unit");
      window_evidence.summary.pcl = "42.0ms"; frame(); frame();
      check(std::ranges::none_of(items,[](const auto& item){return item.second.label.ends_with("###status_warnings");}),
            "no warning action without actual warning count");
      window_evidence.recent.partial=true; frame(); frame();
      const auto monitor_before=runtime::monitor_requested.load();
      const auto monitor_action=find("status_details");
      const auto warning_action=find("status_warnings");
      const auto features_title=metric(ui::Tr("Core features"));
      check(warning_action.rect.Min.y>=monitor_action.rect.Max.y&&warning_action.id!=monitor_action.id &&
              warning_action.rect.Min.x>=features_title.Max.x &&
              warning_action.rect.Min.y<features_title.Max.y &&
              features_title.Min.y<warning_action.rect.Max.y &&
              warning_action.rect.Max.x<=menu_settings_window()->InnerClipRect.Max.x,
            "compact actual warning shares the Core features title row, separate from the monitor");
      click(warning_action);frame();frame();
      check(runtime::ui_menu_page==static_cast<int>(ui::menu_navigation::Page::DIAGNOSTICS)
                &&runtime::monitor_requested.load()==monitor_before,
            "warning opens diagnostics, not the monitor");
      click(find("return_to_page"));frame();frame();
      check(runtime::ui_menu_page==static_cast<int>(ui::menu_navigation::Page::OVERVIEW),
            "diagnostics returns to the actual Overview");
      window_evidence.recent.partial=true;frame();frame();
      interaction = "actual production Overview gauge and warning badge; controlled synthetic OS 116 / observed FG 3x / PCL 42.0ms inputs, not a game measurement";
      restore_floating_fixture = [&, old_active] {
        overview_receipt_fixture = nullptr;
        profile::active = old_active;
      };
    }
    if (scenario.action == "concept-glass") {
      const bool wide = scenario.id.ends_with("-wide");
      const auto display = io.DisplaySize;
      const auto old_overlay = runtime::hud_overlay_open.load();
      const auto old_hdr = runtime::kSetHdrBackend.Get();
      const auto old_active = profile::active;
      const auto old_monitor = runtime::monitor_requested.load();
      runtime::monitor_requested = false;
      runtime::menu_host = {};
      runtime::floating_menu_open = wide;
      runtime::hud_overlay_open = !wide;
      floating_menu_fixture = wide;
      embedded_menu_fixture = !wide;
      concept_background_fixture = true;
      panel_width = wide ? 1280.f : 450.f;
      panel_height = 760.f;
      io.DisplaySize = ImVec2(wide ? 1280.f : 450.f, 800.f);
      if (wide) runtime::menu_host.resize_request = 3;
      profile::active = 1;  // visual fixture: show the selected slot without applying a game configuration
      frame(); frame(); frame();
      const auto* body = menu_settings_window();
      const auto monitor = find("status_details");
      const auto custom = find("##custom_slot");
      check(monitor.rect.GetWidth() < menu_settings_window()->InnerRect.GetWidth() * .75f,
            "the Overview monitor action is a compact text link, not a full-width bar");
      check(std::ranges::none_of(items, [](const auto& entry) {
        return entry.second.label.ends_with("###open_nexus_window");
      }), "the floating-window action is no longer duplicated in Overview");
      check(monitor.rect.Max.y <= custom.rect.Min.y, "monitor link precedes the custom slot row in both hosts");
      check(monitor.rect.Max.x<=body->InnerClipRect.Max.x+1.f,
            "monitor guide remains inside the real host content width");
      check(items.contains(setting_value_id(body, runtime::kSetHdrBackend)),
            "Overview draws the production HDR quick switch");
      if (wide && scenario.theme == ui::ThemeId::NEON_VIOLET) {
        runtime::kSetHdrBackend.Store(2.f);
        frame(); frame();
        click(items.at(setting_value_id(menu_settings_window(), runtime::kSetHdrBackend)));
        check(runtime::kSetHdrBackend.Get() == 0.f, "Overview switch disables the actual configured HDR converter");
        click(items.at(setting_value_id(menu_settings_window(), runtime::kSetHdrBackend)));
        check(runtime::kSetHdrBackend.Get() == 2.f, "Overview switch restores the last selected HAnS converter");
        runtime::kSetHdrBackend.Commit(old_hdr);
        frame(); frame();
      }
      if (wide) {
        char guidance[512]{};
        std::snprintf(guidance, sizeof(guidance), ui::Tr("Press %s or %s to open the Nexus window."),
                      runtime::VirtualKeyName(runtime::floating_menu_key.load()).c_str(),
                      ui::kShortcutGlyphMarker);
        const std::string hint(guidance);
        const auto marker=hint.find(ui::kShortcutGlyphMarker);
        check(!shows_temporal_text(hint.substr(0,marker)), "the independent floating window does not present its own opening instructions");
        const auto* window = ImGui::FindWindowByName(NR_NEXUS_ADDON_NAME "###nr_nexus_floating");
        const auto background = ui::ToU32(ui::CurrentTheme().PanelBackground());
        check(window && std::ranges::any_of(window->DrawList->VtxBuffer, [&](const auto& vertex) {
                return vertex.col == background;
              }), "actual independent window submits the single translucent backdrop");
      }
      interaction = "native production Overview on controlled bright/dark synthetic background; embedded parent remains the host's window";
      restore_floating_fixture = [&, display, old_overlay, old_hdr, old_active, old_monitor] {
        runtime::floating_menu_open = false;
        runtime::CloseFloatingMenu();
        runtime::hud_overlay_open = old_overlay;
        runtime::monitor_requested = old_monitor;
        runtime::kSetHdrBackend.Commit(old_hdr);
        profile::active = old_active;
        floating_menu_fixture = false;
        embedded_menu_fixture = true;
        concept_background_fixture = false;
        io.DisplaySize = display;
        runtime::menu_host = {};
      };
    }
    if (scenario.action == "six-page") {
      using Page = ui::menu_navigation::Page;
      const auto baseline = profile::Snapshot();
      const auto target = production_page;
      auto visit = [&](Page page) {
        click(find(ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(page)])));
        fit_settings_page();
        check(runtime::ui_menu_page == static_cast<int>(page), "the actual six-page navigation reaches its owner");
      };
      visit(target == Page::OVERVIEW ? Page::NEURAL_RENDERING : Page::OVERVIEW);
      visit(target);
      check(profile::Snapshot() == baseline, "reorganizing navigation does not edit settings");
      const auto* title = ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(target)]);
      check(std::ranges::any_of(rendered_text, [&](const auto& text) {
        return text.window == menu_settings_window() && text.text == title;
      }), "all six actual pages draw a consistent page caption");
      const auto contains = [&](const runtime::Setting& setting) {
        return items.contains(setting_value_id(settings, setting));
      };
      if (target == Page::OVERVIEW) {
        check(find("open_presets").id != 0 && find("##nr_enable").id != 0
                  && contains(runtime::kSetUnifiedDlssSr) && contains(runtime::kSetIndependentFg)
                  && contains(runtime::kSetSceneFeed) && contains(runtime::kSetHdrBackend),
              "Overview uses real quick actions and one six-slot profile manager");
        check(shows_temporal_text(NR_NEXUS_ADDON_NAME) && find("status_details").id != 0,
              "Overview exposes the real brand, three receipt metrics, and runtime monitor entry");

      } else if (target == Page::NEURAL_RENDERING) {
        check(std::ranges::any_of(items, [](const auto& entry) {
          return entry.second.label.ends_with("###chain_pass");
        }), "NR contains one pass chain and the selected phase editor");
        check(!contains(runtime::kSetUnifiedDlssSr) && !contains(runtime::kSetHdrBackend),
              "NR no longer repeats the SR or HDR converter editor");
        check(find("##present_restore_scope").id != 0 && contains(runtime::kSetPresentSdrRestorePolicy),
              "NR owns the actual versioned Present scope and SDR restore control");
      } else if (target == Page::UPSCALING) {
        check(contains(runtime::kSetUnifiedDlssSr) && shows_temporal_text(ui::Tr("NVIDIA RTX VSR"))
                  && !shows_temporal_text(ui::Tr("Fullscreen mode")), "Upscaling owns DLSS SR and VSR only");
      } else if (target == Page::FRAME_GENERATION) {
        check(contains(runtime::kSetIndependentFg) && find("open_driver_settings").id != 0
                  && !fg_input_visible(settings) && !items.contains(ImHashStr("fg_input_protocol", 0, settings->ID)),
              "FG shows its actual enable control and driver shortcut without manual input selection");
        click(find("open_driver_settings")); fit_settings_page();
        check(runtime::ui_menu_page == static_cast<int>(Page::GENERAL) && find("return_to_page").id != 0,
              "driver shortcut opens General and remembers its source");
        click(find("return_to_page")); fit_settings_page();
        check(runtime::ui_menu_page == static_cast<int>(Page::FRAME_GENERATION),
              "return restores the source FG page");
      } else if (target == Page::GENERAL) {
        if (scenario.id.starts_with("controller-artwork-switch2-")) {
          namespace pad=ui::controller;
          const auto old_style=pad::icon_style.exchange(6);
          const auto old_identity=pad::devices::active;
          pad::devices::active={};  // controlled virtual/unknown controller; explicit player layout
          const auto has_switch2_choice=[&]{
            const auto group=setting_value_id(menu_settings_window(),runtime::kSetControllerIcons);
            return items.contains(group)||items.contains(ImHashStr(ui::Tr("Switch 2 Pro"),0,group));
          };
          fit_settings_page();
          if(!has_switch2_choice()){
            click(find("Controller"));fit_settings_page();
          }
          check(has_switch2_choice(),
                "existing production Controller section shows independent Switch 2 Pro choice in combo or segment");
          auto body=ui::CurrentTheme().text_secondary;body.w*=.46f;
          const auto ink=ui::ToU32(body);
          const size_t expected=pad::kenney::controllers[9].icon.count/3*4;
          const auto* content=menu_settings_window();
          check(std::ranges::count_if(content->DrawList->VtxBuffer,[&](const auto& v){return v.col==ink;})>=expected,
                "actual General/controller source submits the selected original Switch 2 controller silhouette");
          restore_floating_fixture=[&,old_style,old_identity]{
            pad::icon_style=old_style;pad::devices::active=old_identity;
          };
        }
        check(shows_temporal_text(ui::Tr("Fullscreen mode")) && shows_temporal_text(ui::Tr("SDR to HDR"))
                  && !contains(runtime::kSetUnifiedDlssSr), "General owns display and HDR, not SR");
        if (runtime::menu_host.drawn == runtime::MenuHostState::Surface::EMBEDDED) {
          if (std::ranges::none_of(items, [](const auto& entry) {
                return entry.second.label.ends_with("###UiFloatingMenuKey");
              })) {
            click(find(ui::text::kHotkeys));
            fit_settings_page();
          }
          check(find("UiFloatingMenuKey").id != 0
                    && std::ranges::none_of(items, [](const auto& entry) {
                      return entry.second.label.ends_with("###open_nexus_window");
                    }), "General Hotkeys retains keyboard binding configuration, not a duplicate direct-open action");
        }
      } else {
        check(shows_temporal_text(ui::Tr(ui::text::kAbout)), "Diagnostics owns the version/about section");
        const auto input_fold = ImHashStr("fg_input_protocol", 0, settings->ID);
        check(items.contains(input_fold), "Diagnostics owns the advanced override disclosure");
        if (!fg_input_visible(settings)) {
          click(items.at(input_fold));
          fit_settings_page();
        }
        check(fg_input_visible(settings), "the real override is available only after opening the Diagnostics disclosure");
        check(!contains(runtime::kSetPresentSdrRestorePolicy) && std::ranges::none_of(items, [](const auto& entry) {
          return entry.second.label.ends_with("##present_restore_scope") || entry.second.label.ends_with("##present_hdr_pedestal");
        }), "Diagnostics retains receipts and capture tools without editing formal Present policy");
      }
      check(profile::Snapshot() == baseline, "page navigation and driver return preserve profile settings");
      interaction = "real six-page navigation, current control ownership and configuration preservation; synthetic ImGui fixture";
    }
    if (sr_snapshot) {
      namespace sr = renodx::addons::dlss5::sr;
      const auto& toggle = runtime::kSetUnifiedDlssSr;
      const auto& preset = runtime::kSetDlssSrPreset;
      const auto& quality = runtime::kSetDlssSrQuality;
      const auto initial = profile::Snapshot();
      const auto toggle_id = ImHashStr("##value", 0, ImHashStr(toggle.key, 0, settings->ID));
      check(items.contains(toggle_id) && !items.at(toggle_id).disabled, "the SR switch is available on Upscaling");
      click(items.at(toggle_id));
      fit_settings_page();
      check(sr::enabled.load() && shows_temporal_text(ui::Tr("Waiting for a successful DLSS SR call."))
                && !shows_temporal_text(ui::Tr("DLSS SR version"))
                && !shows_temporal_text(ui::Tr("NGX preset report")),
            "an SR request alone does not claim a successful evaluation");
      const auto& target = runtime::kSetDlssSrMode;
      check(target.Get() == 0.f && shows_temporal_text(ui::Tr("Actual render ratio"))
                && !items.contains(setting_value_id(settings, target))
                && !shows_temporal_text(ui::Tr("Target quality"))
                && !shows_temporal_text(ui::Tr("Game mode to edit"))
                && !shows_temporal_text(ui::Tr("Global render ratio")),
            "without a scoped query the game size is read-only, with no duplicate controls");
      choose_setting(settings, preset, "Recommended");
      check(preset.Get() == sr::RECOMMENDED_PRESET, "Recommended is distinct from the game model");
      choose_setting(settings, preset, "Auto");
      check(preset.Get() == 0.f && runtime::ReadPresentRestoreRaw(preset.key) == "0",
            "Auto preserves the game's model selection");
      choose_setting(settings, preset, "K");
      const auto& per_mode = runtime::kSetDlssSrRatios[static_cast<size_t>(sr::GameMode::BALANCED)];
      per_mode.Commit(6667.f);
      std::string error;
      check(!runtime::CommitSrResolution(3, 5000, &error)
                && !runtime::CommitSrResolution(0, 10001, &error)
                && !runtime::CommitSrResolution(sr::GAME_MODE_COUNT + 1, 0, &error)
                && !target.Get() && !runtime::kSetDlssSrGlobalRatio.Get(),
            "a single request cannot contain two targets or an invalid mode or percentage");
      check(runtime::CommitSrResolution(6, 0, &error) && target.Get() == 6.f
                && runtime::ReadPresentRestoreRaw(target.key) == "6" && quality.Get() == 0.f,
            "the real size editor commits DLAA without changing the legacy per-mode page selection");
      check(runtime::CommitSrResolution(0, 5000, &error) && !target.Get() && sr::unified_ratio
                && sr::ResolveRatio(sr::GameMode::QUALITY).basis_points == 5000
                && runtime::ReadPresentRestoreRaw(target.key) == "0"
                && runtime::ReadPresentRestoreRaw(runtime::kSetDlssSrGlobalRatio.key) == "5000"
                && per_mode.Get() == 6667.f,
            "a precise percentage replaces the mode and retains dormant per-mode requests");
      check(runtime::CommitSrResolution(3, 0, &error)
                && sr::ReadSettings() == sr::Settings{.enabled = true, .preset = 11}
                && runtime::ReadPresentRestoreRaw(toggle.key) == "1" && runtime::ReadPresentRestoreRaw(preset.key) == "11"
                && runtime::ReadPresentRestoreRaw(target.key) == "3"
                && sr::unified_ratio && !sr::global_ratio && profile::Snapshot() != initial
                && runtime::ReadPresentRestoreRaw(per_mode.key) == "6667",
            "switching to Quality replaces the custom ratio and is recorded in the shared Slot");
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Manual override"))
                && !items.contains(setting_value_id(settings, target)),
            "a pending manual request remains visible without a live size controller");
      check(runtime::CommitSrResolution(0, 0, &error) && !target.Get() && !sr::global_ratio
                && sr::unified_ratio && per_mode.Get() == 6667.f,
            "following the game releases the size override without discarding the legacy ratios");
      if (scenario.doc_role.empty()) {
        // Use the same two-axis bounds as sr_query_size_capability_cases.hpp.
        constexpr auto index = static_cast<size_t>(sr::GameMode::QUALITY);
        const sr::QueryStatus query{
            .size_queries = 1, .size_mode = 2,
            .output = {sr_resolution_size.output_width, sr_resolution_size.output_height},
            .original = {sr_resolution_size.render_width, sr_resolution_size.render_height},
            .minimum = {1919, 1180}, .maximum = {2510, 1577}};
        sr::SizeCapability live{.mode = sr::GameMode::QUALITY, .modes = 1u << index, .query = query, .accepted = true};
        live.ranges[index] = sr::ProjectQueryRatioRange(sr::Source::NATIVE, query, query.output, true);
        const sr::SizeCapability read_only{};
        const auto epoch = runtime::profile_commit_epoch.load();
        sr_resolution_fixture = &live;
        settle();
        const auto* host = ImGui::FindWindowByName("NR Nexus menu fixture");
        const auto combo = setting_value_id(host, target);
        check(items.contains(combo) && combo_previews.at(combo) == ui::Tr("Follows the game"),
              "a scoped query exposes a single size selector following the game");
        const auto previous = sr::profile_mode.exchange(sr::GameMode::BALANCED);
        sr::SizeCapability automatic{.query = query};
        automatic.query.size_mode = -1;
        automatic.query.native_default = true;
        automatic.query.size_profile = sr::GameMode::BALANCED;
        automatic.query.returned = {2227, 1253};
        sr_resolution_fixture = &automatic;
        settle();
        check(combo_previews.at(combo) == ui::Tr("Auto"),
              "a profile recommendation is not a confirmed input size");
        automatic.accepted = true;
        sr_resolution_output.size = {2227, 1253, 3840, 2160};
        settle();
        check(combo_previews.at(combo) == std::string(ui::Tr("Auto")) + " · " + ui::Tr("Balanced")
                  && !target.Get() && runtime::profile_commit_epoch.load() == epoch,
              "a confirmed automatic size names its quality without changing the request");
        sr::profile_mode = previous;
        sr_resolution_output.size = sr_resolution_size;
        sr_resolution_fixture = &live;
        settle();
        choose_setting(host, target, "Quality");
        check(target.Get() == 3.f && !sr::global_ratio && combo_previews.at(combo) == ui::Tr("Quality")
                  && runtime::ReadPresentRestoreRaw(target.key) == "3" && runtime::profile_commit_epoch.load() == epoch + 1,
              "selecting Quality commits one mode request without a percentage");

        sr_resolution_fixture = &read_only;
        settle();
        check(!items.contains(combo) && shows_temporal_text(ui::Tr("Actual render ratio"))
                  && shows_temporal_text(runtime::RenderRatioLabel(sr_resolution_size))
                  && shows_temporal_text(ui::Tr("Manual override")) && shows_temporal_text(ui::Tr("Quality"))
                  && runtime::profile_commit_epoch.load() == epoch + 1,
              "losing size control distinguishes the measured ratio from the saved mode without a write");

        sr_resolution_output.last_call = true;
        settle();
        check(!items.contains(combo) && shows_temporal_text(ui::Tr("Render ratio at last call"))
                  && shows_temporal_text(runtime::RenderRatioLabel(sr_resolution_size))
                  && !shows_temporal_text(ui::Tr("Actual render ratio"))
                  && !shows_temporal_text(ui::Tr("Waiting for first valid frame"))
                  && runtime::profile_commit_epoch.load() == epoch + 1,
              "a successful unlinked call shows both measured axes without claiming this window or enabling size control");
        sr_resolution_output.size = {};
        settle();
        check(!items.contains(combo) && shows_temporal_text(ui::Tr("Render size not reported"))
                  && !shows_temporal_text(runtime::RenderRatioLabel(sr_resolution_size)),
              "an unreported size never reuses the previous call or implies DLAA");
        sr_resolution_output.last_call = false;
        settle();
        check(!items.contains(combo) && shows_temporal_text(ui::Tr("Waiting for first valid frame"))
                  && runtime::profile_commit_epoch.load() == epoch + 1,
              "no current or historical call retains the original waiting state without a config write");
        sr_resolution_output.size = sr_resolution_size;
        sr_resolution_fixture = &live;
        settle();
        click(items.at(combo));
        const auto slider = popup_option("##percent");
        const auto center = slider.rect.GetCenter();
        io.AddMousePosEvent(center.x, center.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(slider.rect.Max.x - 2.f, center.y);
        frame();
        check(ImGui::GetCurrentContext()->ActiveId == slider.id && target.Get() == 3.f && !sr::global_ratio
                  && runtime::profile_commit_epoch.load() == epoch + 1,
              "dragging previews a percentage without replacing the saved mode");
        io.AddMouseButtonEvent(0, false);
        settle();
        check(!target.Get() && sr::unified_ratio && sr::global_ratio == 6537
                  && combo_previews.at(combo) == runtime::FormatDlssSrPercent(6537)
                  && runtime::ReadPresentRestoreRaw(target.key) == "0"
                  && runtime::ReadPresentRestoreRaw(runtime::kSetDlssSrGlobalRatio.key) == "6537"
                  && runtime::profile_commit_epoch.load() == epoch + 2,
              "releasing at the query limit commits 65.37 percent once and clears Quality");

        if (ImGui::GetCurrentContext()->OpenPopupStack.Size == 0) click(items.at(combo));
        click(popup_option("Follows the game"));
        check(!target.Get() && !sr::global_ratio && sr::unified_ratio && per_mode.Get() == 6667.f
                  && combo_previews.at(combo) == ui::Tr("Follows the game")
                  && runtime::ReadPresentRestoreRaw(runtime::kSetDlssSrGlobalRatio.key) == "0"
                  && runtime::profile_commit_epoch.load() == epoch + 3,
              "following the game commits once and keeps legacy ratios dormant");
        sr_resolution_fixture = nullptr;
        settle();
      }
      runtime::kSetDlssSrUnifiedRatio.Commit(0.f);
      fit_settings_page();
      check(!sr::unified_ratio && sr::ResolveRatio(sr::GameMode::BALANCED).basis_points == 6667
                && shows_temporal_text(ui::Tr("Saved per-mode ratios")) && !shows_temporal_text(ui::Tr("Global render ratio")),
            "a restored legacy request remains effective and is identified without reviving the old editor");
      const bool fsr = scenario.doc_role.empty() && scenario.language == 14;
      sr::Binding binding{.token = 1, .source = (fsr ? sr::Source::FFX : sr::Source::XESS),
                          .requested = sr::ReadSettings(), .create_preset = 11,
                          .create_quality = sr::QualityFromDimensions(2560, 1440, 3840, 2160),
                          .render_width = 3840, .render_height = 2160, .output_width = 3840, .output_height = 2160,
                          .game_mode = (fsr ? sr::GameMode::UNKNOWN : sr::GameMode::BALANCED)};
      const auto evaluate = [&](uint32_t width, uint32_t height) {
        renodx::addons::dlss5::bridge::OwnedParameters input;
        input.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, width);
        input.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, height);
        sr::ObserveEvaluation(binding, &input, NVSDK_NGX_Result_Success, runtime::SteadyNowNs());
      };
      binding.runtime = {.major = 310, .minor = 9, .patch = 16};
      const auto report_row = [&](const char* label, const std::string& value) {
        const auto row = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == settings && text.text == ui::Tr(label);
        });
        return row != rendered_text.end() && std::next(row) != rendered_text.end()
            && std::next(row)->window == settings && std::next(row)->text == value;
      };
      sr::ObserveEvaluation(binding, nullptr, NVSDK_NGX_Result_Success);
      fit_settings_page();
      check(!sr::Snapshot().render_confirmed && !shows_temporal_text(ui::Tr("Target render size")),
            "a create maximum is not presented as an evaluated image");
      evaluate(2561, 1439);
      auto& cache = sr::internal::driver_cache;
      check(cache.Begin(cache.next_query_ms), "synthetic SR evaluation requests driver feedback");
      cache.Publish({.available = true, .evaluated = true, .preset = 11});
      fit_settings_page();
      check(report_row("DLSS SR version", ui::Tr("Not reported"))
                && !shows_temporal_text(ui::Tr("Target render size")),
            "a version without runtime evidence stays unknown and one-pixel rounding does not flag a mismatch");
      check(report_row("NGX preset report", ui::Tr("Not reported"))
                && report_row("Driver report", std::string(ui::Tr("DLSS SR preset")) + " K")
                && !shows_temporal_text(ui::Tr("Driver override")),
            "the driver cannot supply a missing per-feature NGX report");
      sr::RequestDriverRefresh();
      check(cache.Begin(cache.next_query_ms), "the driver can select a runtime independently of the preset");
      cache.Publish({.available = true, .evaluated = true, .dll_loaded = true, .dll_selected = true});
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Driver selected the DLSS SR runtime."))
                && !shows_temporal_text(ui::Tr("No driver override reported."))
                && !shows_temporal_text(ui::Tr("Driver override")),
            "DLL selection alone reports neither a preset override nor a conflicting negative message");
      ++binding.token;
      binding.ngx_preset = 11;
      binding.runtime.evidence = sr::RuntimeEvidence::FEATURE_IMAGE;
      binding.runtime.revision = 7;
      binding.create_quality = sr::QualityFromDimensions(1920, 1080, 3840, 2160);
      if (!fsr) {
        sr::RecordSizeQuery(sr::Source::XESS, 102, sr::ResolveRatio(sr::GameMode::BALANCED),
                            {3840, 2160}, {1920, 1080}, {2560, 1440}, {1920, 1080}, {3840, 2160});
      }
      evaluate(1920, 1080);
      check(cache.Begin(cache.next_query_ms), "the driver can report a mode-only override");
      cache.Publish({.available = true, .evaluated = true, .quality_overridden = true, .preset = 13, .quality = 2});
      fit_settings_page();
      check(report_row("DLSS SR version", "310.9.16.7")
                && (fsr ? !shows_temporal_text(ui::Tr("Target render size"))
                        : report_row("Target render size", std::string("2560x1440 · ") + ui::Tr("Actual size differs")))
                && shows_temporal_text(fsr
                    ? "DX12 · FSR -> DLSS SR · 1920x1080 -> 3840x2160"
                    : "DX12 · XeSS -> DLSS SR · 1920x1080 -> 3840x2160"),
            "a different target never replaces the actual render size or asserts why it differs");
      check(!shows_temporal_text(ui::Tr("Last size query")) && !items.contains(setting_value_id(settings, target)),
            "an unrelated process-level query cannot authorize controls on this output");
      check(report_row("NGX preset report", "K")
                && shows_temporal_text(ui::Tr("NGX and the driver reported different presets."))
                && report_row("Driver report", std::string(ui::Tr("DLSS SR preset")) + " M")
                && report_row("Driver override", std::string(ui::Tr("DLSS SR mode")) + " " + ui::Tr("Quality")),
            "a quality override neither hides the reported preset nor marks it as overridden");
      check(runtime::CommitSrResolution(0, 0, &error) && sr::unified_ratio && per_mode.Get() == 6667.f,
            "the final size example follows the game without deleting the tested legacy ratio");
      ++binding.token;
      binding.ngx_preset = 13;
      binding.ngx_preset_override = true;
      binding.runtime.evidence = sr::RuntimeEvidence::NGX_LOG;
      binding.runtime.revision = 0;
      binding.create_quality = sr::QualityFromDimensions(2560, 1440, 3840, 2160);
      evaluate(2560, 1440);
      check(cache.Begin(cache.next_query_ms), "the driver feedback can refresh");
      cache.Publish({.available = true, .evaluated = scenario.language != 14, .preset_overridden = true, .preset = 13});
      // Link only the final evaluation to this synthetic window. Earlier calls deliberately lack an output.
      sr_runtime = std::make_unique<OutputRuntimeFixture>();
      overlay_runtime_fixture = sr_runtime.get();
      const auto evaluated = sr::Snapshot();
      check(sr_runtime->output && evaluated.render_confirmed, "the final SR example has an output and an evaluated subrect");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        const auto [entry, inserted] = runtime::present_streams.try_emplace(
            reinterpret_cast<const void*>(sr_runtime->output.swapchain));
        check(inserted, "the SR example owns its output stream");
        auto& stream = entry->second;
        stream.application_output = sr_runtime->output;
        stream.application_sequence = 1;
        stream.application_time_ns = evaluated.evaluated_ns;
        stream.present_sr_activity.observation = {
            .owner = sr_runtime->output, .configuration = runtime::configuration_generation.load(),
            .returned_ns = evaluated.evaluated_ns,
            .size = {evaluated.render_width, evaluated.render_height, evaluated.output_width, evaluated.output_height},
            .source = evaluated.source, .exact_output = true, .sr_token = evaluated.token};
      }
      fit_settings_page();
      check(shows_temporal_text(fsr
                ? "DX12 · FSR -> DLSS SR · 2560x1440 -> 3840x2160"
                : "DX12 · XeSS -> DLSS SR · 2560x1440 -> 3840x2160"),
            "the SR source and dimensions use arrows supported by the default font");
      check(report_row("DLSS SR version", "310.9.16")
                && !shows_temporal_text(ui::Tr("Target render size")),
            "the confirmed SR runtime omits its zero revision and the actual size matches the requested target");
      check(report_row("NGX preset report", std::string("M · ") + ui::Tr("Override applied"))
                && !shows_temporal_text(ui::Tr("NGX and the driver reported different presets."))
                && report_row("Driver override", std::string(ui::Tr("DLSS SR preset")) + " M")
                && report_row("At creation", std::string("K · ") + ui::Tr("Quality"))
                && (fsr ? !shows_temporal_text(ui::Tr("Game mode in use"))
                        : report_row("Game mode in use", ui::Tr("Balanced"))),
            "the application mode, translated DLSS mode and driver preset have independent evidence");
      interaction = "real SR switch and model controls, size transactions and a synthetic driver override";
    }
    const bool deblur = video_sr_snapshot && scenario.doc_role.empty() && scenario.language == 14;
    const auto* video_sr_receipt = (deblur ? "1920x1080 -> 1920x1080 · NR x1 -> VSR -> NR x1"
                                          : "1920x1080 -> 3840x2160 · NR x1 -> VSR -> NR x1");
    if (video_sr_snapshot) {
      const auto initial = profile::Snapshot();
      const auto mode = (deblur ? video::Mode::ENHANCE : video::Mode::FIT);
      const bool vulkan = !scenario.doc_role.empty() || deblur;
      runtime::vulkan_present_seen = vulkan;
      runtime::temporal_vulkan_present_ready = false;
      choose_setting(settings, runtime::kSetVideoSrMode, deblur ? "Deblur only" : "Fit window or screen");
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Vulkan input scale")) == (vulkan && !deblur),
            "the optional Vulkan input scale appears only for fitting a Vulkan window");
      if (vulkan && !deblur) {
        click(items.at(setting_value_id(settings, runtime::kSetVideoSrVulkanInput)));
        const auto percent = video::RequestedVulkanInputPercent();
        check(percent > 25u && percent < 100u
                  && runtime::ReadPresentRestoreRaw("NRVideoSRVulkanInput") == std::to_string(percent),
              "the Vulkan input slider saves a game-specific percentage");
        runtime::kSetVideoSrVulkanInput.Commit(50.f);
        fit_settings_page();
      }
      check(shows_temporal_text(ui::Tr("VSR is not attached. Restart the game to enable it."))
                && !runtime::kSetUnifiedDlssSr.Get(),
            "VSR can be requested on its own without reporting an active output");
      choose_setting(settings, runtime::kSetVideoSrQuality, "3");
      choose_setting(settings, runtime::kSetVideoSrPassesBefore, "1");
      // Start away from the midpoint so the click exercises persistence.
      runtime::kSetVideoSrStrength.Commit(75.f);
      const auto slider = items.at(setting_value_id(settings, runtime::kSetVideoSrStrength));
      click(slider);
      const auto strength = video::strength.load();
      check(runtime::ReadPresentRestoreRaw("NRVideoSRMode") == (deblur ? "2" : "1")
                && runtime::ReadPresentRestoreRaw("NRVideoSRQuality") == "3"
                && runtime::ReadPresentRestoreRaw("NRVideoSRPassesBefore") == "1"
                && strength == 50u
                && runtime::ReadPresentRestoreRaw("NRVideoSRStrength") == std::to_string(strength)
                && profile::Snapshot() == initial,
            "VSR mode, quality, strength and order persist independently of profile slots");
      {
        // A Vulkan window accepting both Present passes has registered its NR route.
        runtime::temporal_vulkan_present_ready = vulkan;
        std::unique_lock lock(video::output.mutex);
        video::output.latest = {.state = video::State::ACTIVE, .mode = mode,
            .input_width = 1920, .input_height = 1080,
            .output_width = (deblur ? 1920u : 3840u), .output_height = (deblur ? 1080u : 2160u),
            .level = video::QualityLevel(!deblur, 3), .before = 1, .after = 1, .accepted = 73};
      }
      fit_settings_page();
      check(shows_temporal_text(video_sr_receipt)
                && !shows_temporal_text(ui::Tr("Restart the game to change the VSR output mode.")),
            "the VSR receipt shows actual dimensions and the successful passes on either side");
      interaction = "real VSR controls with a synthetic two-pass Present receipt";
    }
    const bool show_truehdr = hdr_snapshot && !hans_advanced && scenario.language == 14 && scenario.doc_role.empty();
    const auto* hdr_receipt = (show_truehdr ? "NVIDIA TrueHDR · scRGB · 1000 nit" : "RenoFX + HAnS · HDR10 · 1000 nit");
    if (hdr_snapshot) {
      const auto initial = profile::Snapshot();
      const auto nr_enabled = runtime::enabled.load();
      const auto publish = [&](hdr::Status status) {
        {
          std::unique_lock lock(hdr::published.mutex);
          hdr::published.latest = status;
        }
        fit_settings_page();
      };
      const auto manual_format_id = ImHashStr("##value", 0, ImHashStr("NRHdrOutput", 0, settings->ID));
      const auto no_manual_format = [&] {
        return !items.contains(manual_format_id) && !shows_temporal_text(ui::Tr("HDR format"));
      };
      const auto no_delivered_format = [&] {
        return std::ranges::none_of(rendered_text, [&](const auto& item) {
          return item.window == settings &&
              (item.text == ui::Tr("HDR10") || item.text == ui::Tr("scRGB")
               || item.text.find(" · HDR10 · ") != std::string::npos
               || item.text.find(" · scRGB · ") != std::string::npos);
        });
      };
      const auto hans_visible = [&] {
        return items.contains(setting_value_id(settings, runtime::kSetHdrHansStrength));
      };
      check(no_manual_format() && !hans_visible(), "the HDR page has no manual format or inactive HAnS control");
      choose_setting(settings, runtime::kSetHdrBackend, "RenoFX");
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Restart the game to enable HDR conversion.")) && no_delivered_format()
                && no_manual_format(),
            "an HDR request alone cannot confirm or select the output format");
      publish({.state = hdr::State::NATIVE});
      check(shows_temporal_text(ui::Tr("HDR input detected. Conversion skipped.")) && no_delivered_format(),
            "native HDR without a received format only reports the detected input");
      publish({.state = hdr::State::NATIVE, .output = 2});
      check(shows_temporal_text(ui::Tr("HDR input detected. Conversion skipped."))
                && shows_temporal_text(ui::Tr("scRGB")) && !shows_temporal_text(ui::Tr("HDR10")),
            "native HDR reports the received scRGB format");
      publish({.state = hdr::State::PRESERVED, .output = 2});
      check(shows_temporal_text(ui::Tr("Unconfirmed")) && shows_temporal_text(ui::Tr("scRGB"))
                && !shows_temporal_text(ui::Tr("HDR input detected. Conversion skipped.")),
            "a preserved FP16 carrier reports physical scRGB without confirming HDR content");
      publish({.state = hdr::State::EXTERNAL});
      check(shows_temporal_text(ui::Tr("Another HDR converter is active.")) && no_delivered_format(),
            "an external converter without a received format is not reported as HDR10 or scRGB");
      publish({.state = hdr::State::EXTERNAL, .output = 1});
      check(shows_temporal_text(ui::Tr("Another HDR converter is active."))
                && shows_temporal_text(ui::Tr("HDR10")) && !shows_temporal_text(ui::Tr("scRGB")),
            "external HDR reports the received HDR10 format");
      choose_setting(settings, runtime::kSetHdrBackend, "NVIDIA TrueHDR");
      publish({.state = hdr::State::FALLBACK, .backend = 1, .output = 1,
               .peak_nits = 1000, .width = 3840, .height = 2160, .accepted = 1, .internal_encoding = 2});
      check(shows_temporal_text("RenoFX · HDR10 · 1000 nit")
                && shows_temporal_text(ui::Tr("The selected mode is unavailable. Using RenoFX."))
                && no_manual_format(),
            "the accepted fallback and physical format stay distinct from backend and internal encoding");
      publish({.state = hdr::State::ACTIVE, .backend = 3, .output = 2,
               .peak_nits = 1000, .accepted = 1, .internal_encoding = 1});
      check(shows_temporal_text("NVIDIA TrueHDR · scRGB · 1000 nit")
                && !shows_temporal_text("NVIDIA TrueHDR · HDR10 · 1000 nit"),
            "a received scRGB output is reported even when the intermediate is HDR10");
      publish({.state = hdr::State::ACTIVE, .backend = 3,
               .peak_nits = 1000, .accepted = 1, .internal_encoding = 2});
      check(shows_temporal_text(ui::Tr("Unconfirmed")) && no_delivered_format(),
            "internal encoding without a confirmed physical format does not advertise HDR output");
      choose_setting(settings, runtime::kSetHdrBackend, "Off");
      publish({.state = hdr::State::OFF});
      check(shows_temporal_text(ui::Tr("SDR uses paper white until you restart the game.")) && no_delivered_format()
                && no_manual_format(),
            "turning the converter off does not leave a stale HDR output format");
      choose_setting(settings, runtime::kSetHdrBackend, show_truehdr ? "NVIDIA TrueHDR" : "RenoFX + HAnS");
      runtime::kSetHdrHudProtection.Commit(75.f);
      fit_settings_page();
      const auto protection = items.at(setting_value_id(settings, runtime::kSetHdrHudProtection));
      click(protection);
      check(runtime::ReadPresentRestoreRaw("NRHdrBackend") == (show_truehdr ? "3" : "2")
                && !runtime::ReadPresentRestoreRaw("NRHdrOutput")
                && runtime::ReadPresentRestoreRaw("NRHdrHudProtection") == "50"
                && runtime::enabled.load() == nr_enabled && !runtime::kSetUnifiedDlssSr.Get() && !runtime::kSetVideoSrMode.Get()
                && profile::Snapshot() == initial,
            "the converter and HUD control persist without an output-format setting or changes to NR, SR or profiles");
      // The display format may differ from the intermediate encoding, including
      // when an FG presenter converts its intermediate to the physical output.
      const unsigned actual_format = (show_truehdr ? 2u : 1u);
      publish({.state = hdr::State::ACTIVE, .backend = hdr::backend.load(), .output = actual_format,
               .peak_nits = 1000, .width = 3840, .height = 2160, .accepted = 32,
               .display = {.peak_nits = 1000, .hdr_active = true},
               .peak_source = hdr::PeakSource::DISPLAY, .internal_encoding = (show_truehdr ? 1u : 2u)});
      if (scenario.doc_role.empty()) {
        const auto quality_status = hdr::Snapshot();
        const auto visit = [&](ui::menu_navigation::Page page) {
          if (std::ranges::any_of(items, [](const auto& entry) { return entry.second.label == "##nr_pages"; })) {
            click(find("##nr_pages"));
          }
          click(find(ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(page)])));
          fit_settings_page();
          check(runtime::ui_menu_page == static_cast<int>(page), "HDR diagnostics use the real page tab");
        };
        auto sample = quality_status;
        sample.state = hdr::State::ACTIVE;
        sample.input_encoding = 3;
        sample.input_format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sample.input_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        sample.internal_encoding = 2;
        sample.internal_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        sample.output = 1;
        sample.output_format = DXGI_FORMAT_R10G10B10A2_UNORM;
        publish(sample);
        visit(ui::menu_navigation::Page::DIAGNOSTICS);
        const auto input = std::string(ui::Tr("Input")) + ": SDR · RGBA8 UNORM";
        const auto working = std::string(ui::Tr("Working image")) + ": scRGB · RGBA16F";
        const auto pq = std::string(ui::Tr("Output")) + ": HDR10 (PQ) · RGB10A2 UNORM";
        check(shows_temporal_text(ui::Tr("HDR signal path")) && shows_temporal_text(input)
                  && shows_temporal_text(working) && shows_temporal_text(pq),
              "the actual signal is SDR to linear FP16 to a separately confirmed PQ target");
        sample.internal_encoding = 1;
        sample.internal_format = sample.output_format;
        publish(sample);
        check(shows_temporal_text(input) && shows_temporal_text(pq) && !shows_temporal_text(working),
              "a direct output does not advertise an extra linear working texture");
        sample.state = hdr::State::NOT_ATTACHED;
        sample.accepted = 0;
        publish(sample);
        check(!shows_temporal_text(pq) && shows_temporal_text(std::string(ui::Tr("Output")) + ": " + ui::Tr("Unconfirmed")),
              "a requested target is not shown as a delivered color signal");
        publish(quality_status);
        visit(ui::menu_navigation::Page::NEURAL_RENDERING);
        check(!items.contains(setting_value_id(settings, runtime::kSetHdrBackend))
                  && !hans_visible(), "NR Quality no longer repeats HDR conversion settings");
        visit(ui::menu_navigation::Page::GENERAL);
      }
      // The mode selector shares the player-owned peak setting, but uses an
      // independent ImGui scope so the manual slider can appear underneath.
      const runtime::Setting peak_mode{"##hdr_peak_source", &hdr::peak_nits, 0u, runtime::SettingEffect::kNone};
      choose_setting(settings, peak_mode, "Custom");
      fit_settings_page();
      check(hdr::peak_nits == 1000 && runtime::ReadPresentRestoreRaw("NRHdrPeakNits") == "1000",
            "Manual brightness starts from detected peak and persists the explicit override.");
      choose_setting(settings, peak_mode, "Auto");
      fit_settings_page();
      check(hdr::peak_nits == 0 && runtime::ReadPresentRestoreRaw("NRHdrPeakNits") == "0",
            "Auto mode clears the manual override through the production setting.");
      check(shows_temporal_text(hdr_receipt)
                && no_manual_format(),
            "the current HDR format, backend and target use the accepted output receipt");
      check(hans_visible() == !show_truehdr,
            "HAnS strength is visible beside the current HDR backend only when applicable");
      interaction = "real HDR controls with synthetic unconfirmed, native, external, fallback, off and physically received outputs";
      if (hans_advanced) {
        if (std::ranges::any_of(items, [](const auto& entry) { return entry.second.label == "##nr_pages"; })) {
          click(find("##nr_pages"));
        }
        click(find(ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(ui::menu_navigation::Page::GENERAL)])));
        fit_settings_page();
        check(runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::GENERAL), "HAnS uses the actual General page");
        const auto strength_id = [&] { return setting_value_id(settings, runtime::kSetHdrHansStrength); };
        const auto one_label = [&] {
          return std::ranges::count_if(rendered_text, [&](const auto& item) {
            return item.window == settings && item.text == ui::Tr("HAnS strength");
          }) == 1;
        };
        check(hans_visible() && one_label(), "exactly one labeled HAnS control is shown in General");
        runtime::kSetHdrHansStrength.Commit(0.f);
        fit_settings_page();
        check(hdr::ReadSettings().hans_strength == 0u && runtime::ReadPresentRestoreRaw("NRHdrHansStrength") == "0",
              "HAnS zero is a persisted neutral setting");
        click(items.at(strength_id()));
        fit_settings_page();
        check(hdr::ReadSettings().hans_strength == 50u && runtime::ReadPresentRestoreRaw("NRHdrHansStrength") == "50",
              "the real HAnS slider commits the midpoint");
        const auto reset_id = ImHashStr(ui::icons::kUndo, 0, ImHashStr("reset", 0,
            ImHashStr(runtime::kSetHdrHansStrength.key, 0, settings->ID)));
        check(items.contains(reset_id), "the modified HAnS slider offers its own reset");
        click(items.at(reset_id));
        fit_settings_page();
        check(hdr::ReadSettings().hans_strength == 100u && runtime::ReadPresentRestoreRaw("NRHdrHansStrength") == "100"
                  && !items.contains(reset_id), "the slider reset persists the default 100 percent");
        for (unsigned backend : {0u, 1u, 3u}) {
          runtime::kSetHdrBackend.Commit(static_cast<float>(backend));
          fit_settings_page();
          check(!hans_visible(), "the HAnS control is absent for other backends");
        }
        runtime::kSetHdrBackend.Commit(2.f);
        runtime::kSetHdrHansStrength.Commit(50.f);
        fit_settings_page();
        check(hans_visible() && one_label() && profile::Snapshot() == initial,
              "returning to HAnS preserves one visible General control without changing NR profiles");
        interaction = "real General HAnS control, persisted zero/midpoint/default and actual per-row reset";
      }
    }
    ImGuiID fg_switch_id = 0;
    ImRect motion_bounds;
    const auto multiplier_option_id = [&](const ImGuiWindow* window, const runtime::Setting& setting, const char* label) {
      return ImHashStr(ui::Tr(label), 0, setting_value_id(window, setting));
    };
    const auto current_pacing_is = [&](const ImGuiWindow* window, const char* value) {
      const auto label = std::ranges::find_if(rendered_text, [&](const auto& item) {
        return item.window == window && item.text == ui::Tr("Current pacing");
      });
      return label != rendered_text.end() && std::next(label) != rendered_text.end()
          && std::next(label)->window == window && std::next(label)->text == value;
    };
    const auto click_segment = [&](ImGuiID scope, const char* id, const char* value) {
      const auto group = ImHashStr(id, 0, scope);
      if (items.contains(group)) {
        click(items.at(group));
        click(popup_option(value));
      } else {
        click(items.at(ImHashStr(ui::Tr(value), 0, group)));
      }
      settle();
    };
    const auto select_route = [&](fg_panel::Algorithm algorithm, const char* method) {
      const auto* window = find("open_fg_diagnostics").window;
      click_segment(window->ID, "##fg_algorithm", fg_panel::kAlgorithmLabels[static_cast<size_t>(algorithm)]);
      const auto method_scope = ImHashStr("fg_method_group", 0, window->ID);
      if (algorithm == fg_panel::Algorithm::XESS || algorithm == fg_panel::Algorithm::VFG) {
        const auto combo = ImHashStr("##fg_method", 0, method_scope);
        check(items.contains(combo) || items.contains(ImHashStr(ui::Tr(method), 0, combo)),
              "output method is always visible without opening a second group");
        click_segment(method_scope, "##fg_method", method);
      } else {
        const auto intent = runtime::ReadFgRouteIntent();
        check(algorithm == fg_panel::Algorithm::FSR ? intent.route.backend == 0
                  : intent.route.backend == 3 && intent.route.model == (algorithm == fg_panel::Algorithm::FRAYXEL
                      ? fg_panel::kDlssMfgFrayxelModel : 0u),
              "selecting a single-method algorithm saves it without a second click on the output method");
      }
      fit_settings_page();
    };
    const auto select_backend = [&](fg_panel::Engine engine) {
      switch (engine) {
        case fg_panel::Engine::INTEL_XEFG: select_route(fg_panel::Algorithm::XESS, "Intel SDK"); break;
        case fg_panel::Engine::NVIDIA_VFG: select_route(fg_panel::Algorithm::VFG, "Nexus pacing"); break;
        case fg_panel::Engine::AMD_FSR: select_route(fg_panel::Algorithm::FSR, "AMD FSR"); break;
        case fg_panel::Engine::NVIDIA_DLSS_MFG: select_route(fg_panel::Algorithm::XESS, "NVIDIA Streamline"); break;
      }
    };
    const auto wait_for_driver = [&](bool draw_page = true) {
      complete_driver_worker(draw_page);
      if (draw_page) { fit_settings_page(); }
    };
    const auto open_driver_profile = [&]() {
      using Page = ui::menu_navigation::Page;
      // Restoring a native input or window receipt can move the shortcut before the next frame.
      fit_settings_page();
      const Item shortcut = find("open_driver_settings");
      const auto center = shortcut.rect.GetCenter();
      check(runtime::ui_menu_page == static_cast<int>(Page::FRAME_GENERATION) && !shortcut.disabled
                && shortcut.window->InnerClipRect.Contains(center), "Frame Gen shows a clickable driver profile shortcut");
      click(shortcut);
      wait_for_driver();
      if (runtime::ui_menu_page != static_cast<int>(Page::GENERAL)) {
        std::fprintf(stderr, "%s driver shortcut at %.0f,%.0f hovered=%08x expected=%08x page=%d\n",
                     scenario.id.c_str(), center.x, center.y, ImGui::GetCurrentContext()->HoveredId, shortcut.id, runtime::ui_menu_page);
      }
      check(runtime::ui_menu_page == static_cast<int>(Page::GENERAL), "the driver profile shortcut opens General");
      check(items.contains(ImHashStr("##driver_vsync", 0, settings->ID)), "General shows driver V-Sync");
      check(items.contains(ImHashStr("##driver_gsync", 0, settings->ID)), "General shows driver G-SYNC");
      check(!find("driver_refresh").disabled, "Refresh is available after the driver read completes");
      check(!find("return_to_page").disabled, "Back is available in the linked driver profile");
    };
    const auto return_to_fg = [&]() {
      click(find("return_to_page"));
      wait_for_driver();
      check(runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION)
                && !find("open_driver_settings").disabled, "Back returns to the FG controls");
    };
    const auto refresh_driver_profile = [&]() {
      open_driver_profile();
      click(find("driver_refresh"));
      wait_for_driver();
      return_to_fg();
    };
    const auto toggle_window_details = [&](bool opening) {
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Current owner")) != opening, "FG window details start in the expected state");
      click(find("open_fg_diagnostics"));
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Current owner")) == opening
                && shows_temporal_text(ui::Tr(fg_panel::RateLabel(fg_panel::RateBasis::DISPLAYED))) == opening,
            "the diagnostics disclosure owns both the window identity and final display rate");
    };
    const auto check_streamline_diagnostics = [&](std::initializer_list<std::pair<const char*, bool>> warnings) {
      for (const auto& [message, expected] : warnings) {
        check(!shows_temporal_text(ui::Tr(message)), "the FG controls do not repeat volatile Streamline warnings");
      }
      const auto visit = [&](ui::menu_navigation::Page page) {
        if (std::ranges::any_of(items, [](const auto& entry) { return entry.second.label == "##nr_pages"; })) {
          click(find("##nr_pages"));
        }
        click(find(ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(page)])));
        frame();
        check(runtime::ui_menu_page == static_cast<int>(page), "the real top-level tab selects the requested page");
      };
      visit(ui::menu_navigation::Page::DIAGNOSTICS);
      for (const auto& [message, expected] : warnings) {
        if (shows_temporal_text(ui::Tr(message)) != expected) std::fprintf(stderr, "top Diagnostics expected=%d: %s\n", expected, message);
        check(shows_temporal_text(ui::Tr(message)) == expected, "top-level Diagnostics follows this window's actual Streamline warning");
      }
      visit(ui::menu_navigation::Page::FRAME_GENERATION);
      wait_for_driver();
    };
    if (fg_vfg_snapshot || fg_dlss_mfg_snapshot) {
      // The manual driver menu fixture represents an explicit opt-out of the
      // automatic Streamline driver cap policy.
      ui::driver_settings::state.management.enabled = false;
      ui::driver_settings::state.management.status = renodx::addons::dlss5::streamline_driver_takeover::Status::DISABLED;
      toggle_window_details(true);
      wait_for_driver();
      const bool reflex_cap = fg_dlss_mfg_snapshot && runtime::kSetStreamlineLimiter.Get() == 0.f;
      check(items.contains(ImHashStr("##driver_fps", 0, settings->ID)) == reflex_cap,
            "only the Reflex cap is edited directly on Frame Gen");
      check(shows_temporal_text(ui::Tr("NVIDIA Streamline requests V-Sync by default. When V-Sync and G-SYNC are active, Reflex automatically caps FPS just below the refresh rate (about 116 FPS at 120 Hz). This is normal; no manual frame cap is needed.")) == fg_dlss_mfg_snapshot,
            "only Streamline shows permanent Reflex cap guidance beneath its FPS limit");
      open_driver_profile();
      check(items.contains(ImHashStr("##driver_fps", 0, settings->ID)) != reflex_cap,
            "the driver FPS editor is in General when Reflex does not own the cap");
      if (fg_dlss_mfg_snapshot && !fg_mfg_vfg_snapshot) {
        const auto original_cap = runtime::kSetIndependentFgOutputFps.Get();
        const auto original_xefg_cap = runtime::kSetIndependentXeFGTargetLimit.Get();
        const auto original_vfg_cap = runtime::kSetIndependentVfgTargetLimit.Get();
        const auto select_driver = [&](const char* id, const char* label) {
          click(items.at(ImHashStr(id, 0, settings->ID)));
          click(find(ui::Tr(label)));
          wait_for_driver();
        };
        const unsigned prior_writes = driver_fixture_writes;
        check(driver_fixture.vsync.inherited && driver_fixture.fps.inherited && driver_fixture.gsync.inherited,
              "opening the driver settings does not change any profile setting");
        select_driver("##driver_gsync", "Disabled");
        check(driver_fixture.gsync.value == driver::kGsyncDisabled && !driver_fixture.gsync.inherited,
              "the production G-SYNC combo explicitly disables G-SYNC");
        select_driver("##driver_gsync", "Enabled");
        check(driver_fixture.gsync.value == driver::kGsyncEnabled && driver_fixture.gsync.inherited,
              "the production G-SYNC combo enables G-SYNC and reads back the profile");
        select_driver("##driver_vsync", "Force on");
        check(driver_fixture.vsync.value == driver::kVsyncOn && !driver_fixture.vsync.inherited,
              "the production V-Sync combo explicitly forces on and reads back the game profile");
        check(runtime::kSetStreamlineLimiter.Get() == 0.f && runtime::kSetStreamlineLimitFps.Get() == 0.f,
              "Streamline defaults to Reflex with no additional cap");
        return_to_fg();
        select_driver("##driver_fps", "116 FPS (120 Hz)");
        check(runtime::kSetStreamlineLimitFps.Get() == 116.f && driver_fixture.fps.inherited
                  && driver_fixture_writes == prior_writes + 3,
              "the Reflex VRR preset changes only the Nexus limit");
        choose_setting(settings, runtime::kSetStreamlineLimiter, "NVIDIA driver");
        wait_for_driver();
        open_driver_profile();
        select_driver("##driver_fps", "116 FPS (120 Hz)");
        check(driver_fixture.fps.value == 116 && !driver_fixture.fps.inherited,
              "the production FPS combo writes the 120 Hz VRR cap and reads it back");
        select_driver("##driver_fps", "Custom");
        click(find("driver_cancel"));
        wait_for_driver();
        check(!ui::driver_settings::state.limit.editing && driver_fixture.fps.value == 116
                  && driver_fixture_writes == prior_writes + 4,
              "cancel preserves the selected preset and writes nothing");
        select_driver("##driver_fps", "Custom");
        const auto type_limit = [&](const char* value) {
          const auto custom_id = ImHashStr("##driver_custom_fps", 0, settings->ID);
          check(items.contains(custom_id), "selecting Custom opens the real numeric FPS field");
          click(items.at(custom_id));
          io.AddKeyEvent(ImGuiMod_Ctrl, true);
          io.AddKeyEvent(ImGuiKey_A, true);
          frame();
          io.AddKeyEvent(ImGuiKey_A, false);
          io.AddKeyEvent(ImGuiMod_Ctrl, false);
          frame();
          io.AddInputCharactersUTF8(value);
          frame();
          frame();
        };
        type_limit("111");
        click(find("driver_apply"));
        wait_for_driver();
        check(driver_fixture.fps.value == 111 && !driver_fixture.fps.inherited,
              "custom FPS is written through the actual input and Apply button");
        click(items.at(ImHashStr("##driver_fps", 0, settings->ID)));
        check(find(std::format("{} ({})", ui::Tr("Global"), ui::Tr("Off"))).id != 0,
              "Global previews the inherited value even with a per-game override");
        click(find(std::format("111 FPS ({})", ui::Tr("Custom"))));
        wait_for_driver();
        check(driver_fixture_writes == prior_writes + 5 && !ui::driver_settings::state.limit.editing,
              "reselecting the saved custom value does not open the editor or rewrite the profile");
        return_to_fg();
        choose_setting(settings, runtime::kSetStreamlineLimiter, "NVIDIA Reflex");
        wait_for_driver();
        reject_driver_reset = true;
        select_driver("##driver_fps", "Global");
        reject_driver_reset = false;
        check(runtime::kSetStreamlineLimiter.Get() == 0.f && driver_fixture.fps.value == 111
                  && runtime::kSetStreamlineLimitFps.Get() == 116.f,
              "a failed Global reset keeps the previous Reflex owner and its limit");
        click(items.at(ImHashStr("##driver_fps", 0, settings->ID)));
        click(find(ui::Tr("Global")));
        check(runtime::kSetStreamlineLimiter.Get() == 0.f && ui::driver_settings::state.RestoringGlobal(),
              "Global leaves Reflex in control until the confirmed profile reset is consumed");
        wait_for_driver(false);
        check(runtime::kSetStreamlineLimiter.Get() == 1.f && driver_fixture.fps.inherited
                  && runtime::ReadPresentRestoreRaw(runtime::kSetStreamlineLimiter.key) == "1",
              "Global changes and saves the owner without drawing the FG page");
        fit_settings_page();
        open_driver_profile();
        select_driver("##driver_vsync", "Global");
        check(driver_fixture.vsync.inherited && driver_fixture.fps.inherited && driver_fixture.gsync.inherited
                  && driver_fixture_writes == prior_writes + 7
                  && runtime::kSetIndependentFgOutputFps.Get() == original_cap
                  && runtime::kSetIndependentXeFGTargetLimit.Get() == original_xefg_cap
                  && runtime::kSetIndependentVfgTargetLimit.Get() == original_vfg_cap,
              "Global restores inheritance without modifying the independent FG limit or target linkage");
        return_to_fg();
        choose_setting(settings, runtime::kSetStreamlineLimiter, "NVIDIA Reflex");
        wait_for_driver();
        check(runtime::kSetStreamlineLimitFps.Get() == 116.f && driver_fixture_writes == prior_writes + 7
                  && !ui::driver_settings::state.write_status,
              "returning to Reflex restores the cap without another driver write or a stale restart prompt");
        ui::driver_settings::state.write_status = 0;
        select_driver("##driver_fps", "Custom");
        type_limit("113");
        io.AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        wait_for_driver();
        check(!ui::driver_settings::state.limit.editing && runtime::kSetStreamlineLimitFps.Get() == 113.f
                  && driver_fixture_writes == prior_writes + 7 && !ui::driver_settings::state.write_status,
              "Enter commits a custom Reflex cap without touching the driver or retaining its restart prompt");
        select_driver("##driver_fps", "116 FPS (120 Hz)");
        driver_fixture.fps.value = 97;
        open_driver_profile();
        click(find("driver_refresh"));
        wait_for_driver();
        check(driver::saved_limit.load() == 97 && runtime::kSetStreamlineLimitFps.Get() == 116.f,
              "Refresh updates the driver value independently of the saved Reflex limit");
        driver_fixture.fps.value = 0;
        click(find("driver_refresh"));
        wait_for_driver();

        select_driver("##driver_vsync", "Force off");
        check(driver_fixture.vsync.value == driver::kVsyncOff && !driver_fixture.vsync.inherited,
              "Force off overrides automatic V-Sync in the current game profile");
        select_driver("##driver_vsync", "On by default");
        check(driver_fixture.vsync.value == driver::kVsyncApp && !driver_fixture.vsync.inherited,
              "the DLSS MFG default keeps the driver application controlled");
        select_driver("##driver_vsync", "Global");
        check(driver_fixture.vsync.inherited && driver_fixture.vsync.value == driver::kVsyncApp,
              "restoring Global preserves the inherited application-controlled mode");
        const auto before_external_edits = driver_fixture_writes;
        driver_fixture.fps = {.value = 111, .inherited = false, .status = 0};
        return_to_fg();
        select_driver("##driver_fps", "Global");
        check(runtime::kSetStreamlineLimiter.Get() == 1.f && driver_fixture.fps.inherited
                  && driver_fixture_writes == before_external_edits + 1,
              "Global rechecks a cached inherited setting before switching away from Reflex");
        open_driver_profile();
        select_driver("##driver_fps", "116 FPS (120 Hz)");
        const auto before_reselect = driver_fixture_writes;
        driver_fixture.fps.value = 111;
        select_driver("##driver_fps", "116 FPS (120 Hz)");
        check(driver_fixture.fps.value == 116 && !driver_fixture.fps.inherited
                  && driver_fixture_writes == before_reselect + 1,
              "reselecting a displayed driver cap reapplies it after an external change");
        driver_fixture.fps.value = 15;
        click(find("driver_refresh"));
        wait_for_driver();
        driver_fixture.fps.value = 116;
        click(items.at(ImHashStr("##driver_fps", 0, settings->ID)));
        check(find(std::format("15 FPS ({})", ui::Tr("Custom")).c_str()).disabled,
              "an out-of-range cached driver cap is visible but cannot be written back");
        click(find(ui::Tr("Global")));
        wait_for_driver();
        const auto before_reselect_global = driver_fixture_writes;
        driver_fixture.fps = {.value = 111, .inherited = false, .status = 0};
        select_driver("##driver_fps", "Global");
        check(driver_fixture.fps.inherited && driver_fixture_writes == before_reselect_global + 1,
              "reselecting the displayed Global clears an unseen external override in driver mode");
        return_to_fg();
        choose_setting(settings, runtime::kSetStreamlineLimiter, "NVIDIA Reflex");
        wait_for_driver();
      } else {
        return_to_fg();
      }
    }

    if (fg_panel_snapshot) {
      const auto& shows = shows_temporal_text;
      const auto* cap_guidance = ui::Tr(
          "For the best experience, set the frame rate limit in your graphics driver or RTSS to 3–4 FPS below your display refresh rate and enable VSync.");
      const auto* vfg_guidance = ui::Tr(
          "For NVIDIA VFG, turn off in-game VSync and use the FG output FPS limit below "
          "instead of limiting FPS in the graphics driver or RTSS.");
      const auto select_page = [&](ui::menu_navigation::Page page) {
        std::optional<ImRect> previous;
        for (const char* name : ui::menu_navigation::kPageNames) {
          const Item tab = find(ui::Tr(name));
          check(!tab.disabled && (!previous || tab.rect.Min.y >= previous->Max.y
                    || (std::abs(tab.rect.Min.y - previous->Min.y) < 1.f && tab.rect.Min.x >= previous->Max.x)),
                "the six production tabs follow reading order across one or two rows");
          previous = tab.rect;
        }
        click(find(ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(page)])));
        settle();
        check(runtime::ui_menu_page == static_cast<int>(page), "FG snapshot navigation uses stable production page IDs");
      };
      const auto engine_line = [](const char* selected) {
        return std::string(ui::Tr("Saved")) + ": " + ui::Tr(selected);
      };
      const auto choose_engine = [&](fg_panel::Engine engine, const char* following = nullptr) {
        select_backend(engine);
        check(wait_for_fg_disk(static_cast<uint32_t>(engine)), "the worker has seen the engine in the isolated INI");
        settle();
        uint32_t saved = UINT32_MAX;
        check(runtime::kSetIndependentDxgiBackend.Get() == static_cast<float>(engine)
                  && reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetIndependentDxgiBackend.key, saved)
                  && saved == static_cast<uint32_t>(engine),
              "actual engine control persists through the isolated ReShade.ini writer");
        check(shows(engine_line(fg_panel::kAlgorithmLabels[static_cast<size_t>(fg_panel::PlayerAlgorithm(static_cast<uint32_t>(engine), 1u))])), "saved engine and current-window engine are rendered separately");
      };
      const ImVec2 overview_switch_size = find("##nr_enable").rect.GetSize();
      const auto toggle_fg = [&](bool enabled) {
        const auto& setting = runtime::kSetIndependentFg;
        const auto* window = find("open_fg_diagnostics").window;
        fg_switch_id = ImHashStr("##value", 0, ImHashStr(setting.key, 0, window->ID));
        check(items.contains(fg_switch_id) && !items.at(fg_switch_id).disabled, "the actual FG switch is available");
        const Item toggle = items.at(fg_switch_id);
        check(std::abs(toggle.rect.GetWidth() - overview_switch_size.x) <= 1.f
                  && std::abs(toggle.rect.GetHeight() - overview_switch_size.y) <= 1.f,
              "the FG control has the same switch shape as the Overview NR toggle");
        const bool nr_enabled = runtime::enabled.load();
        const float engine = runtime::kSetIndependentDxgiBackend.Get();
        click(toggle);
        check(setting.Get() == (enabled ? 1.f : 0.f)
                  && runtime::ReadPresentRestoreRaw(setting.key) == (enabled ? "1" : "0")
                  && runtime::enabled.load() == nr_enabled && runtime::kSetIndependentDxgiBackend.Get() == engine,
              "clicking the FG switch saves NRIndependentFG without changing NR or the selected engine");
      };

      select_page(ui::menu_navigation::Page::FRAME_GENERATION);
      check(!shows(ui::Tr("Driver V-Sync")) && !shows(ui::Tr("Driver FPS limit")) && !shows(ui::Tr("Driver G-SYNC"))
                && !shows(ui::Tr("NVIDIA Streamline requests V-Sync by default. When V-Sync and G-SYNC are active, Reflex automatically caps FPS just below the refresh rate (about 116 FPS at 120 Hz). This is normal; no manual frame cap is needed.")),
            "the initial AMD FSR page keeps driver controls in General and omits the DLSS recommendation");
      open_driver_profile();
      check(shows(ui::Tr("Driver V-Sync")) && shows(ui::Tr("Driver FPS limit")) && shows(ui::Tr("Driver G-SYNC")),
            "the AMD FSR shortcut exposes all three per-game driver controls in General");
      return_to_fg();
      check(wait_for_fg_disk(0u), "the worker has seen the initial AMD engine in the isolated INI");
      settle();
      if (scenario.language == 14) {
        check(std::string_view(ui::Tr("Frame Gen")) == "帧生成" && std::string_view(ui::Tr("Frame generation")) == "补帧",
              "the FG tab and feature use their Simplified Chinese translations");
        check(std::string_view(ui::Tr("Nexus pacing")) == "Nexus 排帧", "all XeFG multipliers use the same short Nexus label");
        check(std::string_view(cap_guidance)
                  == "建议在显卡驱动或 RTSS 中将帧率上限设为比显示器刷新率低 3–4 FPS，并开启垂直同步，以获得最佳体验",
              "XeSS-FG guidance uses its Simplified Chinese translation");
        check(std::string_view(vfg_guidance)
                  == "使用 NVIDIA VFG 时，建议关闭游戏内垂直同步，并用下方的「补帧输出上限（FPS）」限帧，不要用显卡驱动或 RTSS 锁帧。",
              "VFG guidance recommends disabling in-game VSync and using the Simplified Chinese output limit");
      }
      toggle_window_details(true);
      const auto* fg_window = find("open_fg_diagnostics").window;
      const auto previous_hotkey = runtime::fg_toggle_hotkey.exchange(VK_F2);
      settle();
      const auto top_switch = ImHashStr("##value", 0, ImHashStr(runtime::kSetIndependentFg.key, 0, fg_window->ID));
      check(items.contains(top_switch) && !items.contains(ImHashStr("fg_input_protocol", 0, fg_window->ID))
                && !fg_input_visible(fg_window), "the main FG switch is independent of the advanced input override");
      const auto visit_protocol_page = [&](ui::menu_navigation::Page page, bool wait_for_save = true) {
        if (runtime::ui_menu_page != static_cast<int>(page)) {
          const auto item = find(ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(page)]));
          if (wait_for_save) click(item);
          else click_in_overlay(item);
          frame();
        }
        check(runtime::ui_menu_page == static_cast<int>(page), "the actual navigation reaches the requested owner page");
        if (page == ui::menu_navigation::Page::DIAGNOSTICS) {
          const auto* window = menu_settings_window();
          if (!fg_input_visible(window)) {
            const auto fold = ImHashStr("fg_input_protocol", 0, window->ID);
            check(items.contains(fold), "diagnostics owns the advanced input disclosure");
            if (wait_for_save) click(items.at(fold));
            else click_in_overlay(items.at(fold));
            frame();
          }
          check(fg_input_visible(window), "advanced input choices are rendered in Diagnostics");
        }
        if (wait_for_save) fit_settings_page();
        return menu_settings_window();
      };
      visit_protocol_page(ui::menu_navigation::Page::DIAGNOSTICS);
      visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION);
      check(shows(scenario.language == 14 ? "帧生成" : "Enable frame generation"),
            "the primary switch names the action rather than the underlying backend");
      const auto shortcut_shares_switch_row = [&](uint32_t key) {
        const auto& box = items.at(top_switch).rect;
        return std::ranges::any_of(rendered_text, [&](const auto& item) {
          return item.window == fg_window && item.text == runtime::VirtualKeyName(key)
                 && item.rect.Min.x >= box.Max.x && item.rect.GetCenter().y >= box.Min.y
                 && item.rect.GetCenter().y <= box.Max.y;
        });
      };
      check(shortcut_shares_switch_row(VK_F2), "FG switch stays beside the rebound key when reset is visible");
      runtime::fg_toggle_hotkey = previous_hotkey;
      settle();
      const auto toggle_id = [&](const runtime::Setting& setting) {
        return ImHashStr("##value", 0, ImHashStr(setting.key, 0, fg_window->ID));
      };
      check(!items.at(toggle_id(runtime::kSetIndependentFg)).disabled
                && !items.contains(toggle_id(runtime::kSetSceneFeed))
                && !items.contains(ImHashStr("##value", 0, ImHashStr("NRTemporalGuideEstimation", 0, fg_window->ID)))
                && !shows(cap_guidance) && !shows(vfg_guidance),
            "The FG switch is independent of the scene controls on General");
      const auto* input_window = visit_protocol_page(ui::menu_navigation::Page::DIAGNOSTICS);
      choose_setting(input_window, runtime::kSetFgInput, "Auto", "Nexus FG");
      check(runtime::kSetFgInput.Get() == 5.f && runtime::ReadPresentRestoreRaw("NRFrameGenerationInput") == "5",
            "The advanced FG input picker saves Auto independently of the available protocols");
      {
        namespace input = renodx::addons::dlss5::fg::input;
        const auto prior = input::available.load();
        input::Expose(input::Source::DLSS_G);
        const bool hooks = runtime::hooks_enabled.exchange(true);
        const bool sl = runtime::streamline_hooks_enabled.exchange(false);
        const bool automatic = runtime::streamline_escalation_allowed.exchange(true);
        settle();
        // Segmented uses buttons or a combo. Neither is an ImGui::Text call.
        const auto shows_dlss_g = [&] {
          const auto group = setting_value_id(input_window, runtime::kSetFgInput);
          const auto* label = ui::Tr("DLSS-G");
          if (const auto combo = combo_previews.find(group); combo != combo_previews.end()) return combo->second == label;
          return items.contains(ImHashStr(label, 0, group));
        };
        check(runtime::AllowsFgInput(input::Source::DLSS_G) && !shows_dlss_g(),
              "the AMD FSR engine does not expose a detected native input");
        visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION);
        choose_engine(fg_panel::Engine::INTEL_XEFG);
        visit_protocol_page(ui::menu_navigation::Page::DIAGNOSTICS);
        runtime::streamline_escalation_allowed = false;
        settle();
        check(!runtime::AllowsFgInput(input::Source::DLSS_G) && runtime::AllowsFgInput(input::Source::NEXUS)
                  && !shows_dlss_g(),
              "explicit NGX-only mode does not offer DLSS-G conversion when its options are detectable");
        runtime::streamline_escalation_allowed = true;
        settle();
        choose_setting(input_window, runtime::kSetFgInput, "DLSS-G");
        fit_settings_page();
        check(runtime::kSetFgInput.Get() == 1.f, "native input selection stores DLSS-G");
        runtime::streamline_escalation_allowed = false;
        settle();
        check(!runtime::AllowsFgInput(input::Source::DLSS_G) && shows_dlss_g()
                  && runtime::kSetFgInput.Displayed() == 1.f
                  && runtime::ReadPresentRestoreRaw("NRFrameGenerationInput") == "1",
              "A saved game protocol stays visible if its producer becomes unavailable");
        runtime::streamline_escalation_allowed = true;
        settle();
        check(runtime::kSetIndependentDxgiBackend.Get() == static_cast<float>(fg_panel::Engine::INTEL_XEFG),
              "choosing the native input preserves the selected XeSS-FG output method");
        check(shows(std::string(ui::Tr("Restart required")) + ": " + ui::Tr("FG input")),
              "changing the FG input marks the existing window as needing restart");
        check(input::route.Selected() == input::Source::NEXUS, "a native input request does not transfer the live swap chain");
        fit_settings_page();
        visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION);
        const auto reflex_toggle = toggle_id(runtime::kSetNativeReflexToXeLL);
        check(runtime::kSetNativeReflexToXeLL.fallback == 0.f && runtime::kSetNativeReflexToXeLL.Get() == 0.f
                  && items.contains(reflex_toggle) && shows(ui::Tr("Use XeLL instead of Reflex (experimental)")),
              "DLSS-G conversion offers the default-off experimental XeLL option");
        click(items.at(reflex_toggle));
        fit_settings_page();
        check(runtime::kSetNativeReflexToXeLL.Get() == 1.f
                  && !renodx::addons::dlss5::fg::native_reflex::active.load(),
              "the menu saves the new choice without changing the live input wait");
        click(items.at(reflex_toggle));
        fit_settings_page();
        check(runtime::kSetNativeReflexToXeLL.Get() == 0.f, "the XeLL choice is reversible");
        visit_protocol_page(ui::menu_navigation::Page::DIAGNOSTICS);
        choose_setting(input_window, runtime::kSetFgInput, "Nexus FG");
        visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION);
        input::available.store(prior);
        runtime::streamline_escalation_allowed = automatic;
        runtime::streamline_hooks_enabled = sl;
        runtime::hooks_enabled = hooks;
        settle();
        check(runtime::kSetFgInput.Get() == 0.f && !items.contains(toggle_id(runtime::kSetSceneFeed)) && !items.contains(reflex_toggle),
              "switching back to Nexus FG restores independent controls and hides native Reflex translation");
        choose_engine(fg_panel::Engine::AMD_FSR);
      }
      visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION);
      const auto match_id = ImHashStr("##value", 0, ImHashStr("NRNativeGuideSingleView", 0, fg_window->ID));
      check(!items.contains(match_id) && !shows(ui::Tr("Match single-view guides")),
            "standalone FSR does not offer manual guide matching");
      {
        choose_engine(fg_panel::Engine::NVIDIA_VFG, "AMD FSR");
        const auto& multiplier = runtime::kSetIndependentVfgMultiplier;
        check(shows(vfg_guidance) && !shows(cap_guidance)
                  && !items.contains(ImHashStr("NRIndependentVFGPreferDriverPacing", 0, fg_window->ID)),
              "VFG uses Nexus timing without a legacy driver preference control");
        choose_setting(fg_window, multiplier, "8x");
        check(runtime::ReadPresentRestoreRaw(multiplier.key) == "8", "Nexus VFG keeps 8x");
        choose_setting(fg_window, multiplier, "2x");
        settle();
        toggle_fg(false);
        settle();
        check(shortcut_shares_switch_row(runtime::fg_toggle_hotkey.load()), "FG switch stays beside its shortcut when disabled");
        toggle_fg(true);
        choose_engine(fg_panel::Engine::AMD_FSR);
        check(runtime::RequestedIndependentFgEnabled() && runtime::TemporalGuideEstimationEnabled()
                  && runtime::ReadPresentRestoreRaw("NRIndependentFG") == "1",
              "Switching VFG to AMD preserves the enabled request and automatic guide selection");
        if (scenario.language == 1) {
          const auto old_binding = runtime::fg_toggle_hotkey.exchange(VK_F7);
          const auto visible_request = [&] {
            const runtime::FgMenuScope view;
            return runtime::kSetIndependentFg.Displayed();
          };
          const auto press_f7 = [&] {
            for (bool down : {false, false, true, false}) {
              runtime::PollBoundHotkeys([&](uint32_t key) { return down && key == VK_F7; }, true, true, true);
            }
            const auto key = runtime::fg_toggle_key_request.exchange(0);
            check(key == VK_F7, "the bound F7 edge reaches the FG action");
            if (key == VK_F7) {
              const runtime::FgRenderScope render;
              runtime::ApplyFrameGenerationHotkey(nullptr);
            }
          };
          click_in_overlay(items.at(toggle_id(runtime::kSetIndependentFg)));
          check(visible_request() == 0.f && runtime::kSetIndependentFg.Get() == 1.f,
                "the FG switch shows off before its worker receipt is consumed");
          press_f7();
          check(visible_request() == 1.f, "F7 immediately reverses the last mouse request");
          press_f7();
          check(visible_request() == 0.f, "a second F7 reverses the first outstanding key request");
          press_f7();
          settle();
          check(runtime::kSetIndependentFg.Get() == 1.f && runtime::ReadPresentRestoreRaw("NRIndependentFG") == "1",
                "mouse and F7 preserve the last FG request through disk confirmation");
          runtime::fg_toggle_hotkey = old_binding;
        }
      }
      settle();
      check(runtime::EffectiveIndependentFgEnabled() && !items.at(toggle_id(runtime::kSetIndependentFg)).disabled,
            "The selected AMD route retains its enabled state");
      check(shows(engine_line("AMD FSR FG")) && !shows(restart_line) && shows(ui::Tr("FG output FPS limit")),
            "the installed AMD engine shows the shared output cap");
      if (scenario.language == 1) {
        // Stock ReShade keeps config edits in memory until a later Present flush.
        // Drive the real widget, while the actual temporary INI still has the preceding value.
        const auto exact_line = [&](std::string_view line) {
          return std::ranges::any_of(rendered_text, [&](const auto& item) { return item.text == line; });
        };
        const auto saved_line = ui::Tr("Saved");
        const auto pending_line = ui::Tr("Waiting for configuration save");
        const auto failed_line = ui::Tr("The last configuration write was not confirmed; the last confirmed saved value is retained.");
        check(wait_for_fg_disk(static_cast<uint32_t>(runtime::kSetIndependentFg.Get()), &fg_panel::Settings::enabled),
              "the earlier FG preference has an actual disk receipt");
        frame();
        check(exact_line(saved_line), "the old preference has a visible saved receipt before the new click");
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        {
          std::unique_lock lock(renodx::addons::dlss5::configuration::internal::mutex);
          configuration_fixture::defer_fg_switch = true;
          configuration_fixture::deferred_fg_switch.reset();
        }
        click_in_overlay(items.at(toggle_id(runtime::kSetIndependentFg)));
        const auto visible = Clock::now();
        check(exact_line(pending_line) && !exact_line(saved_line),
              "first overlay frame after the click shows pending, not the previous saved receipt");
        check(shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::STOPPING)))
                  && runtime::FgConfigurationPending(),
              "the next actual FG overlay frame shows the new choice before disk confirmation");
        while (runtime::kSetIndependentFg.Get() != 0.f && Clock::now() - start < std::chrono::seconds(3)) {
          runtime::PumpFgConfiguration();
          std::this_thread::yield();
        }
        const auto activated = Clock::now();
        check(runtime::kSetIndependentFg.Get() == 0.f && runtime::FgConfigurationPending(),
              "the validated preference reaches the live setting without waiting for the host flush");
        char original[16]{};
        GetPrivateProfileStringA(runtime::kConfigSection, "NRIndependentFG", "", original, sizeof(original), ".\\ReShade.ini");
        check(std::string_view(original) == "1" || std::string_view(original) == "2", "physical INI still holds the old request");
        std::this_thread::sleep_until(start + std::chrono::milliseconds(1050));
        {
          std::unique_lock lock(renodx::addons::dlss5::configuration::internal::mutex);
          check(configuration_fixture::deferred_fg_switch == "0", "worker staged the switch in the host cache");
          check(WritePrivateProfileStringA(runtime::kConfigSection, "NRIndependentFG", "0", ".\\ReShade.ini") != 0,
                "flush the accepted host value to the real INI");
          configuration_fixture::defer_fg_switch = false;
          configuration_fixture::deferred_fg_switch.reset();
        }
        settle();
        check(wait_for_fg_disk(0u, &fg_panel::Settings::enabled), "the new FG value reached disk");
        frame();
        check(runtime::kSetIndependentFg.Get() == 0.f && exact_line(saved_line) && !exact_line(pending_line),
              "only the matching disk receipt restores the saved label for the new live value");
        std::printf("FG UI: mouse gesture + first drawn request %.2f ms; validated runtime request %.2f ms; confirmed disk save %.2f ms\n",
                    std::chrono::duration<double,std::milli>(visible-start).count(),
                    std::chrono::duration<double,std::milli>(activated-start).count(),
                    std::chrono::duration<double,std::milli>(Clock::now()-start).count());

        // An accepted host cache edit need not survive to disk (another editor can replace it).
        // The displayed and live preference must both return to the last confirmed switch.
        {
          std::unique_lock lock(renodx::addons::dlss5::configuration::internal::mutex);
          configuration_fixture::defer_fg_switch = true;
        }
        click_in_overlay(items.at(toggle_id(runtime::kSetIndependentFg)));
        const auto retry = Clock::now();
        while (runtime::kSetIndependentFg.Get() == 0.f && Clock::now() - retry < std::chrono::seconds(3)) {
          runtime::PumpFgConfiguration();
          std::this_thread::yield();
        }
        check(runtime::kSetIndependentFg.Get() != 0.f && runtime::FgConfigurationPending(),
              "the accepted but not yet flushed request is live");
        {
          std::unique_lock lock(renodx::addons::dlss5::configuration::internal::mutex);
          configuration_fixture::defer_fg_switch = false;
          configuration_fixture::deferred_fg_switch.reset();
        }
        settle();
        check(runtime::kSetIndependentFg.Get() == 0.f && runtime::ReadPresentRestoreRaw("NRIndependentFG") == "0"
                  && !runtime::FgConfigurationPending() && shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::STOPPING))),
              "lost cache edit restores the previous actual setting, disk value and FG menu");
        check(exact_line(failed_line) && !exact_line(saved_line) && !exact_line(pending_line),
              "a rejected write reports its failure rather than claiming the restored value was the requested save");

        // Three real gestures before one host flush: Auto input, FG on, then explicit Nexus input.
        const auto input_choice = [&](const char* label) {
          const auto* window = visit_protocol_page(ui::menu_navigation::Page::DIAGNOSTICS, false);
          const auto group = setting_value_id(window, runtime::kSetFgInput);
          if (items.contains(group)) {
            click_in_overlay(items.at(group));
            return popup_option(label);
          }
          return items.at(ImHashStr(ui::Tr(label), 0, group));
        };
        const auto burst = [&](bool flush) {
          const auto old_input = runtime::ReadPresentRestoreRaw("NRFrameGenerationInput");
          check(old_input == "0" && runtime::kSetIndependentFg.Get() == 0.f, "known starting state for burst");
          {
            std::unique_lock lock(renodx::addons::dlss5::configuration::internal::mutex);
            configuration_fixture::deferred_fg_switch.reset();
            configuration_fixture::deferred_input.reset();
            configuration_fixture::defer_fg_switch = true;
          }
          const auto begin = Clock::now();
          const auto gesture = [&](Item target, const char* name, const auto& reached) {
            const auto start = Clock::now();
            click_in_overlay(target);
            while (!reached() && Clock::now() - start < std::chrono::milliseconds(750)) {
              runtime::PumpFgConfiguration();
              std::this_thread::yield();
            }
            if (!reached() || !runtime::FgConfigurationPending())
              std::fprintf(stderr, "burst key=%s reached=%d pending=%d FG=%g input=%g\n", name, reached(),
                           runtime::FgConfigurationPending(), runtime::kSetIndependentFg.Get(), runtime::kSetFgInput.Get());
            check(reached() && runtime::FgConfigurationPending(), "each live request precedes the outstanding disk receipt");
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
          };
          const double first = gesture(input_choice("Auto"), "Auto", [] { return runtime::kSetFgInput.Get() == 5.f; });
          visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION, false);
          const double second = gesture(items.at(toggle_id(runtime::kSetIndependentFg)), "FG", [] {
            return runtime::RequestedIndependentFgEnabled();
          });
          const double third = gesture(input_choice("Nexus FG"), "Nexus FG", [] { return runtime::kSetFgInput.Get() == 0.f; });
          namespace cfg = renodx::addons::dlss5::fg_route_config;
          const auto disk = cfg::ReadDisk(std::filesystem::current_path() / "ReShade.ini", runtime::kConfigSection);
          check(disk && cfg::Value(disk->raw, "NRIndependentFG") == "0"
                    && cfg::Value(disk->raw, "NRFrameGenerationInput") == old_input,
                "original physical file unchanged through both distinct and repeated clicks");
          if (flush) std::this_thread::sleep_until(begin + std::chrono::milliseconds(1050));
          {
            std::unique_lock lock(renodx::addons::dlss5::configuration::internal::mutex);
            check(configuration_fixture::deferred_fg_switch == "1" && configuration_fixture::deferred_input == "0",
                  "one host cache holds latest request for both controls");
            if (flush) check(WritePrivateProfileStringA(runtime::kConfigSection, "NRIndependentFG", "1", ".\\ReShade.ini") != 0,
                             "Flush the final FG request. The input returned to its original value.");
            configuration_fixture::defer_fg_switch = false;
            configuration_fixture::deferred_fg_switch.reset();
            configuration_fixture::deferred_input.reset();
          }
          settle();
          visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION);
          check(runtime::kSetIndependentFg.Get() == (flush ? 1.f : 0.f) && runtime::kSetFgInput.Get() == 0.f
                    && runtime::ReadPresentRestoreRaw("NRIndependentFG") == (flush ? "1" : "0"),
                "successful burst retains final choices; rejected burst unwinds same-key and distinct changes");
          std::printf("FG burst %s: actual requests %.2f / %.2f / %.2f ms; final disk/result %.2f ms\n",
                      flush ? "saved" : "rejected", first, second, third,
                      std::chrono::duration<double,std::milli>(Clock::now()-begin).count());
        };
        // Reject only the second edit before host cache acceptance. The first still gets its own durable result.
        {
          auto& mutex = renodx::addons::dlss5::configuration::internal::mutex;
          unsigned rejected;
          {
            std::unique_lock lock(mutex);
            configuration_fixture::defer_fg_switch = true;
            configuration_fixture::dropped_key = "NRFrameGenerationInput";
            rejected = configuration_fixture::rejected_writes;
          }
          click_in_overlay(items.at(toggle_id(runtime::kSetIndependentFg)));
          const auto until = Clock::now() + std::chrono::milliseconds(750);
          while (!runtime::RequestedIndependentFgEnabled() && Clock::now() < until) runtime::PumpFgConfiguration();
          check(runtime::RequestedIndependentFgEnabled(), "first edit accepted before the unrelated refusal");
          click_in_overlay(input_choice("Auto"));
          for (;;) {
            { std::unique_lock lock(mutex); if (configuration_fixture::rejected_writes > rejected) break; }
            if (Clock::now() >= until) { check(false, "host refused second control without waiting for the first to flush"); break; }
            std::this_thread::yield();
          }
          {
            std::unique_lock lock(mutex);
            check(configuration_fixture::deferred_fg_switch && *configuration_fixture::deferred_fg_switch != "0"
                      && WritePrivateProfileStringA(runtime::kConfigSection, "NRIndependentFG",
                           configuration_fixture::deferred_fg_switch->c_str(), ".\\ReShade.ini") != 0, "flush prior accepted edit");
            configuration_fixture::defer_fg_switch = false;
            configuration_fixture::deferred_fg_switch.reset();
          }
          settle();
          { std::unique_lock lock(mutex); configuration_fixture::dropped_key.clear(); }
          check(runtime::RequestedIndependentFgEnabled() && runtime::kSetFgInput.Get() == 0.f,
                "host refusal of the later edit preserves the preceding accepted switch");
          visit_protocol_page(ui::menu_navigation::Page::FRAME_GENERATION);
          click(items.at(toggle_id(runtime::kSetIndependentFg)));
          settle();
        }
        burst(false);
        burst(true);
        click(items.at(toggle_id(runtime::kSetIndependentFg)));
        settle();
      } else {
        toggle_fg(false);
      }
      check(shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::STOPPING)))
                && !shows(cap_guidance) && !shows(vfg_guidance),
            "the attached AMD window reports stopping without showing another engine's guidance");
      toggle_fg(true);
      check(shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING))),
            "the attached window reports its existing preparing state when the request is turned On");
      if (nvof_requested) {
        if (!shows(ui::Tr("Pacing safety margin (ms)"))) {
          click(find("independent_ffx_pacing"));
          settle();
        }
        check(shows(ui::Tr("Pacing safety margin (ms)")) && shows(ui::Tr("Pacing variance factor"))
                  && shows(ui::Tr("Allow hybrid sleep")) && shows(ui::Tr("Use fence event waits")),
              "the AMD-owned DXGI window exposes its actual advanced pacing controls");
      }
      check(!shows("Depth estimator") && !shows("深度估算器") && !shows("DA2 input resolution") && !shows("DA2 推理分辨率"),
            "the generation page omits the retired depth estimator controls");
      choose_engine(fg_panel::Engine::INTEL_XEFG, "NVIDIA VFG");
      check(!items.contains(match_id) && !shows(ui::Tr("Match single-view guides")),
            "standalone XeFG does not offer manual guide matching");
      check(shows(restart_line) && shows(cap_guidance) && !shows(vfg_guidance),
            "selecting XeSS-FG shows its driver cap tip and the visible restart warning");
      click(find("open_motion_settings"));
      settle();
      check(runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::GENERAL),
            "Frame generation links back to the common motion settings");
      check(!shows("Depth estimator") && !shows("深度估算器") && !shows("DA2 input resolution") && !shows("DA2 推理分辨率"),
            "the General page also omits the retired controls");
      check(shows(ui::Tr("Motion vectors"))
                && shows(std::string(ui::Tr("Frame generation")) + ": " + ui::Tr("Unconfirmed")),
            "the motion settings show their consumer separately without counting the selected estimator as use");
      select_page(ui::menu_navigation::Page::FRAME_GENERATION);
      check(shows(engine_line("XeSS-FG")) && shows(restart_line),
            "navigation retains the real saved value and its restart warning without changing the owner");
      choose_engine(fg_panel::Engine::AMD_FSR);
      check(!shows(restart_line), "returning to the current engine clears this restart warning");
      choose_engine(fg_panel::Engine::INTEL_XEFG);
      check(shows(restart_line) && shows(ui::Tr("Unmeasured")) && shows(ui::Tr("FG output FPS limit")),
            "the Intel selection keeps the shared output cap and the pending output rate unmeasured");
      fit_settings_page();
      const auto& multiplier = runtime::kSetXeFGInterpolations;
      const auto xefg_combo_id = setting_value_id(fg_window, multiplier);
      const auto fixed_choice_id = multiplier_option_id(fg_window, multiplier, "2x");
      const auto multiplier_id = items.contains(xefg_combo_id) ? xefg_combo_id : fixed_choice_id;
      check(items.contains(multiplier_id) && !items.at(multiplier_id).disabled
                && shows(ui::Tr("FG output FPS limit")) && shows(ui::Tr("FG algorithm"))
                && !items.contains(ImHashStr("independent_ffx_pacing", 0, fg_window->ID)),
            "selecting Intel exposes its settings while AMD still owns the current window");
      check(shows(ui::Tr("If frame pacing is uneven or camera movement stutters, try switching this setting on or off and restarting the game.")),
            "the XeSS-FG pacing guidance is visible without a tooltip");
      const auto& high_multiplier_pacing = runtime::kSetXeFGHighMultiplierPacing;
      saved_xefg_multiplier = multiplier.Get();
      saved_xefg_multiplier_ini = runtime::ReadPresentRestoreRaw(multiplier.key);
      saved_xefg_high_multiplier_pacing = high_multiplier_pacing.Get();
      saved_xefg_high_multiplier_pacing_ini = runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key);
      multiplier.Store(multiplier.fallback);
      settle();
      const auto saved_pacing = runtime::kSetXeFGPresentPacing.Get();
      runtime::kSetXeFGPresentPacing.Commit(0.f);
      multiplier.Commit(2.f);
      settle();
      select_route(fg_panel::Algorithm::XESS, "Intel SDK");
      check(runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "1", "explicit SDK preference is saved");
      select_route(fg_panel::Algorithm::XESS, "Nexus pacing");
      check(runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "3", "explicit Nexus preference is saved");
      multiplier.Commit(1.f);
      runtime::kSetXeFGPresentPacing.Commit(saved_pacing);
      settle();
      check(high_multiplier_pacing.Get() == 3.f, "2x preserves the high-rate preference");
      const auto& dynamic = runtime::kSetIndependentXeFGDynamic;
      const auto manual_cap_id = ImHashStr("##independent_fg_output_fps", 0, fg_window->ID);
      const auto auto_target_id = ImHashStr("##independent_fg_dynamic_target", 0, fg_window->ID);
      choose_setting(fg_window, multiplier, "Dynamic");
      settle();
      check(dynamic.Get() == 1.f && multiplier.Get() == 1.f && shows(ui::Tr("Maximum FG multiplier"))
                && shows(ui::Tr("Target output FPS")) && shows(ui::Tr("Pending confirmation"))
                && items.contains(toggle_id(runtime::kSetXeFGPresentPacing)) && high_multiplier_pacing.Get() == 3.f,
            "XeFG Auto displays its separate maximum and soft target without changing saved 2x or high-multiplier owner");
      const auto xe_limit = toggle_id(runtime::kSetIndependentXeFGTargetLimit);
      check(items.contains(auto_target_id) && !items.contains(manual_cap_id) && items.contains(xe_limit)
                && runtime::kSetIndependentXeFGTargetLimit.Get() == 0.f,
            "XeFG Auto offers one FPS input and the default-off Nexus link");
      const auto auto_fps_width = items.at(auto_target_id).rect.GetWidth();
      click(items.at(xe_limit));
      settle();
      check(runtime::kSetIndependentXeFGTargetLimit.Get() == 1.f && runtime::kSetIndependentVfgTargetLimit.Get() == 0.f,
            "the production link is saved only for the selected backend");
      choose_setting(fg_window, multiplier, "2x");
      settle();
      check(dynamic.Get() == 0.f && !shows(ui::Tr("Maximum FG multiplier")) && multiplier.Get() == 1.f
                && items.contains(manual_cap_id) && !items.contains(auto_target_id) && !items.contains(xe_limit),
            "the existing fixed choice restores the original independent FPS input and hides the Auto link");
      check(auto_fps_width <= 8.f * scenario.font + 1.f && std::abs(items.at(manual_cap_id).rect.GetWidth() - auto_fps_width) <= 1.f,
            "the XeFG target and fixed limit have the same compact input width");
      const char* priority_combo = "##independent_xefg_display_queue_priority";
      const auto& copy_order = runtime::kSetXeFGDx11CopyOrder;
      const auto copy_order_id = ImHashStr("##value", 0, ImHashStr(copy_order.key, 0, find(priority_combo).window->ID));
      check(shows(ui::Tr("DX11 copy ordering (experimental)")), "the DX11 copy ordering label retains the experimental notice");
      check(shows(ui::Tr("Requires XeSS-FG 2x with experimental pacing on DX11 Bridge. Frame pacing and camera response can vary by game. "
                         "Restart the game after changing this setting."))
                && items.at(copy_order_id).disabled == (saved_pacing == 0.f) && copy_order.Get() == 0.f,
            "the copy ordering switch starts Off, requires pacing, and shows its scope without a tooltip");
      check(shows(ui::Tr("XeSS-FG display queue priority"))
                && find(priority_combo).disabled == (saved_pacing == 0.f)
                && runtime::kSetXeFGDisplayQueuePriority.Get() == 0.f,
            "the actual XeFG panel starts at Normal and gates the combo on async pacing");
      runtime::kSetXeFGPresentPacing.Commit(1.f);
      settle();
      check(!items.at(copy_order_id).disabled, "copy ordering can be selected at 2x with experimental pacing");
      click(items.at(copy_order_id));
      check(copy_order.Get() == 1.f && runtime::ReadPresentRestoreRaw(copy_order.key) == "1",
            "the copy ordering control saves On");
      multiplier.Commit(2.f);
      settle();
      check(items.at(copy_order_id).disabled && copy_order.Get() == 1.f,
            "3x keeps the saved copy ordering choice dormant");
      multiplier.Commit(1.f);
      settle();
      click(items.at(copy_order_id));
      check(copy_order.Get() == 0.f && runtime::ReadPresentRestoreRaw(copy_order.key) == "0",
            "the copy ordering control saves Off again");
      click(find(priority_combo));
      click(find(ui::Tr("High priority")));
      check(runtime::kSetXeFGDisplayQueuePriority.Get() == 1.f
                && runtime::ReadPresentRestoreRaw(runtime::kSetXeFGDisplayQueuePriority.key) == "1",
            "the actual display queue priority combo saves High");
      click(find(priority_combo));
      click(find(ui::Tr("Normal priority")));
      check(runtime::kSetXeFGDisplayQueuePriority.Get() == 0.f
                && runtime::ReadPresentRestoreRaw(runtime::kSetXeFGDisplayQueuePriority.key) == "0",
            "the actual display queue priority combo saves Normal again");
      runtime::kSetXeFGPresentPacing.Commit(saved_pacing);
      settle();
      const auto window = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      fg_panel::Runtime previous;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(window).temporal_fg_ui;
        previous = actual;
        actual.owner = fg_panel::Owner::EXTERNAL_XEFG;
        actual.installed_engine.reset();
      }
      settle();
      check(shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::EXTERNAL_XEFG)))
                && shows(ui::Tr("Provide inputs to external FG"))
                && runtime::kSetIndependentDxgiBackend.Get() == 1,
            "the actual external owner is rendered without changing the saved Intel engine");
      check(!items.contains(xefg_combo_id) && !items.contains(fixed_choice_id)
                && !shows(ui::Tr("FG multiplier")) && shows(ui::Tr("FG output FPS limit"))
                && !items.contains(match_id)
                && !items.contains(copy_order_id) && !shows(ui::Tr("XeSS-FG display queue priority"))
                && !items.contains(toggle_id(runtime::kSetXeFGTensorCore))
                && !shows(ui::Tr("FG algorithm")),
            "external frame generation hides saved Intel controls and the independent engine summary");
      toggle_fg(false);
      toggle_fg(true);
      namespace xefg = renodx::addons::dlss5::temporal_backend::standalone_xefg;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(window);
        stream.temporal_fg_ui = previous;
        stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_XEFG;
        stream.temporal_fg_ui.installed_engine = fg_panel::Engine::INTEL_XEFG;
        stream.temporal_xefg_ui.emplace();
        stream.temporal_xefg_ui->settings = {.requested = {.interpolations = 1},
                                            .device_max_interpolations = 1, .initialized_max_interpolations = 1,
                                            .applied_interpolations = 1, .interpolation_state = xefg::SettingState::APPLIED,
                                            .last_sdk_count_valid = true, .last_sdk_interpolations = 1};
      }
      fit_settings_page();
      check(multiplier.Get() == 1.f && runtime::RequestedStandaloneXeFGSettings().interpolations == 1u,
            "the live multiplier starts at 2x in the fixture");
      check(shows(std::string(ui::Tr("Generated frames reported by SDK")) + ": 1"),
            "the matching Intel receipt still displays its SDK diagnostic");
      const auto current_prefix = std::string(ui::Tr("This window")) + ": ";
      for (const uint32_t count : {4u, 5u, 3u, 1u, 2u}) {
        const auto label = std::to_string(count + 1u) + "x";
        choose_setting(fg_window, multiplier, label.c_str(), count == 4u ? "6x" : nullptr);
        check(multiplier.Get() == static_cast<float>(count)
                  && runtime::ReadPresentRestoreRaw(multiplier.key) == std::to_string(count)
                  && runtime::RequestedStandaloneXeFGSettings().interpolations == count,
               "clicking a multiplier with unchanged stock capacity saves and updates the actual frontend request");
        check(!shows(ui::Tr("Restart required")) && !shows(current_prefix + "2x")
                  && !shows(current_prefix + ui::Tr("Unconfirmed")),
              "the live multiplier has no restart warning or separate current multiplier row");
      }
      check(shows(ui::Tr("Pending confirmation")), "the old 2x receipt leaves the selected 3x multiplier pending");
      const auto* base_only = ui::Tr("The selected pacing provider is unavailable. Only base frames are displayed.");
      const auto set_pacing_receipt = [&](uint32_t interpolations, xefg::PacingMode mode, xefg::SettingState state,
                                          bool unavailable) {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
        receipt.settings.requested = {.interpolations = interpolations, .pacing_mode = mode};
        receipt.settings.applied_interpolations = interpolations;
        receipt.settings.interpolation_state = state;
        receipt.settings.pacing_unavailable = unavailable;
        receipt.pacing_owner = renodx::addons::dlss5::temporal_backend::PacingOwner::NEXUS;
      };
      high_multiplier_pacing.Store(1.f);
      set_pacing_receipt(3u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "a stale pacing receipt for another multiplier stays pending");
      set_pacing_receipt(2u, xefg::PacingMode::NEXUS_SOFTWARE, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "a stale pacing receipt for another choice stays pending");
      set_pacing_receipt(2u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, base_only), "a matching base-only receipt replaces a previous pacing owner");
      set_pacing_receipt(2u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::RECREATE_REQUIRED, false);
      settle();
      check(shows(ui::Tr("Frame generation needs to be rebuilt for this window.")) && !shows(base_only),
            "a matching rebuild-required receipt reports the window rebuild separately");
      select_route(fg_panel::Algorithm::XESS, "Nexus pacing");
      check(high_multiplier_pacing.Get() == 3.f && runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "3"
                && current_pacing_is(fg_window, ui::Tr("Pending confirmation")),
            "selecting Nexus at 3x saves the choice while actual pacing awaits a matching submission");
      set_pacing_receipt(2u, xefg::PacingMode::NEXUS_SOFTWARE, xefg::SettingState::APPLIED, false);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Nexus pacing")), "a matching Nexus submission supplies the short current pacing label");
      {
        using renodx::addons::dlss5::temporal_backend::PacingOwner;
        const auto& tensor = runtime::kSetXeFGTensorCore;
        const auto method = ImHashStr("###restore_fg_output", 0, ImHashStr("fg_method_group", 0, fg_window->ID));
        const auto id = toggle_id(tensor);
        check(items.at(id).rect.Min.y >= items.at(method).rect.Max.y
                  && items.at(id).rect.Max.y < items.at(items.contains(xefg_combo_id) ? xefg_combo_id : fixed_choice_id).rect.Min.y,
              "the single Tensor control sits directly below output settings and above multiplier controls");
        const bool was_on = tensor.Get() != 0.f;
        click(items.at(id));
        settle();
        check(runtime::ReadPresentRestoreRaw(tensor.key) == (was_on ? "0" : "1"),
              "the real Tensor switch saves independently of output method");
        if (was_on) {
          click(items.at(id));
          settle();
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
          receipt.tensor_requested = true;
          receipt.tensor_active = true;
        }
        settle();
        check(shows(ui::Tr("Tensor Cores used in this window.")), "Tensor activity is reported only from this window");
        tensor.Commit(0.f);
      }
      const auto saved_dynamic = runtime::kSetIndependentXeFGDynamic.Get();
      runtime::kSetIndependentXeFGDynamic.Store(1.f);
      high_multiplier_pacing.Store(1.f);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
        receipt.dynamic = {.intent = 3, .desired = 3, .last_confirmed = 2, .accepted_mask = 1u,
                           .delivery = xefg::DynamicDelivery::BASE_ONLY};
      }
      set_pacing_receipt(2u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::APPLIED, false);
      fit_settings_page();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "Auto with a warming base-only source has no pacing denial");
      set_pacing_receipt(3u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "Auto does not use a pacing refusal for another multiplier");
      set_pacing_receipt(2u, xefg::PacingMode::NEXUS_SOFTWARE, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "Auto does not use a pacing refusal for another provider");
      set_pacing_receipt(2u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, base_only) && shows(current_prefix + ui::Tr("Base frames only")),
            "Auto shows the matching strict pacing refusal and the real base-only delivery");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
        receipt.dynamic.applied = 3;
        receipt.dynamic.accepted_mask = 7u;
        receipt.dynamic.delivery = xefg::DynamicDelivery::CONFIRMED;
        receipt.dynamic.first_owner = renodx::addons::dlss5::temporal_backend::PacingOwner::INTEL_SDK;
      }
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Intel SDK")) && !shows(base_only),
            "Auto restores its confirmed pacing owner on its own interpolated delivery");
      runtime::kSetIndependentXeFGDynamic.Store(saved_dynamic);
      high_multiplier_pacing.Store(3.f);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(window);
        stream.temporal_fg_ui = previous;
        stream.temporal_xefg_ui.reset();
      }
      fit_settings_page();
      interaction = "production OnOverlay, ImGui navigation, FG switch, engine and live multiplier, isolated INI readback; "
                    "synthetic AMD-owned DX12 window, no generation or display evidence";
    } else if (fg_mfg_vfg_snapshot) {
      fit_settings_page();
      const auto* window = find("open_fg_diagnostics").window;
      select_route(fg_panel::Algorithm::VFG, "NVIDIA Streamline");
      fit_settings_page();
      check(wait_for_fg_disk(2u, &fg_panel::Settings::dlss_model)
                && !runtime::kSetSceneFeed.Get() && runtime::RequestedIndependentFgEnabled()
                && shows_temporal_text(ui::Tr("NVIDIA VFG model")) && shows_temporal_text(ui::Tr("VFG inference backend"))
                && !shows_temporal_text(ui::Tr("Frame pacing"))
                && !shows_temporal_text(ui::Tr("Maximum FG multiplier")) && !shows_temporal_text(ui::Tr("FG output FPS limit")),
            "DLSS MFG exposes VFG quality without standalone pacing, dynamic multiplier or Nexus cap settings");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "6x");
      choose_setting(window, runtime::kSetIndependentVfgModel, "High");
      check(wait_for_fg_disk(2u, &fg_panel::Settings::vfg_model)
                && wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier)
                && runtime::kSetIndependentVfgMultiplier.Get() == 2.f,
            "changing VFG quality preserves both independent multiplier settings");
      {
        namespace backend = renodx::addons::dlss5::temporal_backend;
        const auto* key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
        const auto current = std::string(ui::Tr("NVIDIA VFG")) + " · 4x · Streamline";
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(key);
          auto& active = stream.temporal_fg_ui;
          active.dlss = fg_panel::DlssMfgChoice{fg_panel::kDlssMfgVfgModel, 3};
          active.first_color_read_submitted = active.generation_scheduled = active.generated_submitted = true;
          active.consumed_input = renodx::addons::dlss5::fg::input::Source::NEXUS;
          active.vfg_loaded_model = 2;
          active.vfg_loaded_inference_backend = 0u;
          active.vfg_applied_multiplier = 4;
          stream.temporal_fg_status_ns = runtime::SteadyNowNs();
        }
        fg_native->rate = backend::dlss_mfg::LiveRateStatus{.delivered = 4, .refused = 6};
        fit_settings_page();
        check_streamline_diagnostics({{current.c_str(), false}});
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(key);
          stream.temporal_vfg_pacing = {.generation = 1, .owner = backend::PacingOwner::STREAMLINE};
          stream.temporal_fg_status_ns = runtime::SteadyNowNs();
        }
        settle();
        check_streamline_diagnostics({{current.c_str(), true}});
        check(shows_temporal_text(std::string(ui::Tr("FG multiplier")) + " 6x: " + ui::Tr("Unsupported")),
              "the refused player request stays on the FG settings page");
        choose_setting(window, runtime::kSetDlssMfgMultiplier, "4x");
        fg_native->rate->refused = 0;
        check(wait_for_fg_disk(4u, &fg_panel::Settings::dlss_multiplier), "DLSS MFG VFG saves the supported multiplier");
        fit_settings_page();
        check_streamline_diagnostics({{current.c_str(), true}});
        // Dynamic delivery can alternate between base-only and generated groups.
        // The warning must follow that evidence without moving later controls.
        {
          const auto saved_rate = *fg_native->rate;
          const auto saved_dynamic = runtime::kSetDlssMfgDynamic.Get();
          const auto saved_startup = runtime::streamline_startup_cap.exchange(0);
          runtime::kSetDlssMfgDynamic.Store(1.f);
          fg_native->rate->dynamic.enabled = true;
          fg_native->rate->dynamic_supported = true;
          fg_native->rate->driver_dynamic = true;
          fg_native->rate->reflex_limit_us = 10000;
          fg_native->rate->delivered = 1;
          fit_settings_page();
          check_streamline_diagnostics({{"A lower FPS limit can keep Dynamic MFG at 1×.", true}});
          const float limit_y = find("open_driver_settings").rect.Min.y;
          const float details_y = find("open_fg_diagnostics").rect.Min.y;
          for (int phase = 0; phase < 6; ++phase) {
            fg_native->rate->delivered = (phase % 2 == 0 ? 4u : 1u);
            settle();
            check(std::abs(find("open_driver_settings").rect.Min.y - limit_y) < 1.f
                      && std::abs(find("open_fg_diagnostics").rect.Min.y - details_y) < 1.f,
                  "dynamic VFG Streamline keeps settings fixed while cap evidence changes");
            check_streamline_diagnostics({{"A lower FPS limit can keep Dynamic MFG at 1×.", phase % 2 != 0}});
          }
          const auto previous_cap = driver_fixture.fps;
          driver_fixture.fps = {.value = 110, .inherited = false, .status = 0};
          refresh_driver_profile();
          fg_native->rate->delivered = 3;
          fg_native->rate->reflex_limit_us = 0;
          fg_native->rate->native_vrr_fps = 116;
          fit_settings_page();
          const auto action = find("driver_limit_off");
          const auto profile_y = find("open_driver_settings").rect.Min.y;
          const auto diagnostics = find("open_fg_diagnostics").rect.Min.y;
          for (unsigned vrr : {0u, 116u, 0u, 116u}) {
            fg_native->rate->native_vrr_fps = vrr;
            fg_native->rate->reflex_limit_refused = vrr == 0;
            settle();
            const auto off = find("driver_limit_off");
            check(!off.disabled && off.id == action.id && std::abs(off.rect.Min.y - action.rect.Min.y) < 1.f
                      && std::abs(find("open_driver_settings").rect.Min.y - profile_y) < 1.f
                      && std::abs(find("open_fg_diagnostics").rect.Min.y - diagnostics) < 1.f,
                  "the saved 110 FPS cap action and lower controls stay fixed across 116/0 VRR and Reflex refusal");
            check_streamline_diagnostics({{"A lower FPS limit can keep Dynamic MFG at 1×.", vrr == 116},
                                          {"Reflex limit unavailable", vrr == 0}});
          }
          driver_fixture.fps = previous_cap;
          refresh_driver_profile();
          runtime::streamline_startup_cap.store(saved_startup);
          runtime::kSetDlssMfgDynamic.Store(saved_dynamic);
          *fg_native->rate = saved_rate;
          fit_settings_page();
        }
        const auto original_rate = *fg_native->rate;
        fg_native->rate->capability_mark = 0xd6;
        fg_native->rate->device_max_generated = 1;
        fg_native->rate->dynamic_capability_known = true;
        fg_native->rate->dynamic_supported = false;
        fit_settings_page();
        const auto rate_item = [&](const char* label) {
          return items.contains(multiplier_option_id(window, runtime::kSetDlssMfgMultiplier, label));
        };
        check(rate_item("2x") && !rate_item("3x") && !rate_item("Auto") &&
                  runtime::kSetDlssMfgMultiplier.Get() == 4.f,
              "the matched window limits MFG to 2x without rewriting the player's saved 4x");
        fg_native->rate = original_rate;
        fit_settings_page();
      }
      // A color-only producer has no need to force game discovery on.
      // Selecting it keeps the shared Streamline rate and the quality remains model-specific.
      select_route(fg_panel::Algorithm::FRAYXEL, "NVIDIA Streamline");
      check(wait_for_fg_disk(fg_panel::kDlssMfgFrayxelModel, &fg_panel::Settings::dlss_model)
                && runtime::RequestedIndependentFgEnabled() && !runtime::kSetSceneFeed.Get()
                && shows_temporal_text(ui::Tr("Frayxel-FG quality"))
                && !shows_temporal_text(ui::Tr("NVIDIA VFG model"))
                && runtime::kSetDlssMfgMultiplier.Get() == 4.f,
            "Frayxel uses color input, Streamline rate controls and separate quality");
      choose_setting(window, runtime::kSetFrayxelQuality, "Performance");
      check(wait_for_fg_disk(2u, &fg_panel::Settings::frayxel_quality)
                && runtime::kSetIndependentVfgModel.Get() == 2.f,
            "Frayxel quality persists without changing VFG quality");
      select_route(fg_panel::Algorithm::VFG, "NVIDIA Streamline");
      check(wait_for_fg_disk(2u, &fg_panel::Settings::dlss_model)
                && runtime::kSetFrayxelQuality.Get() == 2.f
                && !shows_temporal_text(ui::Tr("Frayxel-FG quality")),
            "switching away keeps the Frayxel quality dormant");
      if (scenario.doc_role == "fg-route") {
        const auto* host = find("open_fg_diagnostics").window;
        const auto scope = ImHashStr("fg_method_group", 0, host->ID);
        const auto action = ImHashStr("###restore_fg_output", 0, scope);
        check(items.contains(action) && !items.contains(scope), "documentation shows the always-visible FG output choice");
      }
      interaction = "DLSS MFG VFG, Scene Feed off, High quality and 4x saved, synthetic Streamline group";
      if (fg_mfg_frayxel_snapshot) {
        select_route(fg_panel::Algorithm::FRAYXEL, "NVIDIA Streamline");
        choose_setting(window, runtime::kSetFrayxelQuality, "Standard");
        check(wait_for_fg_disk(0u, &fg_panel::Settings::frayxel_quality),
              "Frayxel returns to its original quality through the player control");
        {
          const auto* key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(key);
          auto& active = stream.temporal_fg_ui;
          active.dlss = fg_panel::DlssMfgChoice{fg_panel::kDlssMfgFrayxelModel, 4};
          active.vfg_loaded_model.reset();
          active.vfg_applied_multiplier.reset();
          stream.temporal_vfg_pacing = {};
          stream.temporal_fg_status_ns = runtime::SteadyNowNs();
        }
        fg_native->rate->capability_mark = 0xd6;
        fg_native->rate->device_max_generated = 5;
        fg_native->rate->dynamic_capability_known = true;
        fg_native->rate->dynamic_supported = true;
        fg_native->rate->delivered = 4;
        fit_settings_page();
        check_streamline_diagnostics({{"Frayxel-FG · 4x · Streamline", true}});
        interaction = "Frayxel-FG, Scene Feed off, Standard quality and 4x saved, synthetic Streamline group";
      }
    } else if (fg_dlss_mfg_snapshot) {
      fit_settings_page();
      check(fg_native && fg_native->live_rate_reads != 0,
            "the private DLSS MFG window queries an actual DXGI interface with no live-rate provider");
      const auto* window = find("open_fg_diagnostics").window;
      const auto output_limit_is = [&](std::string_view value) {
        const auto label = std::ranges::find_if(rendered_text, [&](const auto& item) {
          return item.window == window && item.text == ui::Tr("Current limit setting");
        });
        return label != rendered_text.end() && std::next(label) != rendered_text.end()
            && std::next(label)->window == window && std::next(label)->text == value;
      };
      using renodx::addons::dlss5::temporal_backend::dlss_mfg::LiveRateStatus;
      fg_native->rate = LiveRateStatus{.reflex_limit_us = 6944};
      const auto previous_startup = runtime::streamline_startup_cap.exchange(UINT32_MAX);
      fit_settings_page();
      check(output_limit_is(ui::Tr("Unconfirmed")),
            "an accepted Reflex limit cannot confirm the effective limit when the startup driver read failed");
      runtime::streamline_startup_cap.store(116);
      fit_settings_page();
      check(output_limit_is(std::string("116 FPS · ") + ui::Tr("Driver limit at startup")),
            "the known stricter driver cap remains the displayed limit");
      runtime::streamline_startup_cap.store(0);
      fit_settings_page();
      check(output_limit_is("144 FPS · NVIDIA Reflex"),
            "a confirmed startup Off value allows the accepted Reflex cap to be displayed");
      fg_native->rate = LiveRateStatus{.delivered = 1, .driver_dynamic = true, .native_vrr_fps = 116};
      fit_settings_page();
      check(output_limit_is(ui::Tr("Automatic VRR limit")),
            "the native VRR ceiling is shown without claiming an extra Reflex limit");

      const auto limiter_before_vrr_gap = runtime::kSetStreamlineLimiter.Get();
      const auto reflex_before_vrr_gap = runtime::kSetStreamlineLimitFps.Get();
      const auto saved_before_vrr_gap = driver::saved_limit.exchange(0);
      const auto rate_before_vrr_gap = fg_native->rate;
      runtime::kSetStreamlineLimiter.Store(1.f);
      for (const auto& sample : std::array<std::optional<LiveRateStatus>, 3>{
             LiveRateStatus{.delivered = 3, .driver_dynamic = true, .native_vrr_fps = 116},
             LiveRateStatus{.delivered = 1}, std::nullopt}) {
        fg_native->rate = sample;
        fit_settings_page();
        check(output_limit_is(ui::Tr("No extra FPS cap")),
              "no requested cap renders consistently across valid, base-only and missing VRR receipts");
      }
      runtime::kSetStreamlineLimiter.Store(0.f);
      runtime::kSetStreamlineLimitFps.Store(116.f);
      fit_settings_page();
      check(output_limit_is(ui::Tr("Unconfirmed")),
            "a requested Reflex cap without a receipt is not reported as no independent limit");
      runtime::kSetStreamlineLimiter.Store(limiter_before_vrr_gap);
      runtime::kSetStreamlineLimitFps.Store(reflex_before_vrr_gap);
      driver::saved_limit.store(saved_before_vrr_gap);
      fg_native->rate = rate_before_vrr_gap;
      fit_settings_page();

      const auto previous_fps = driver_fixture.fps;
      const auto before_off = driver_fixture_writes;
      driver_fixture.fps = {.value = 116, .inherited = false, .status = 0};
      refresh_driver_profile();
      check_streamline_diagnostics({{"A lower FPS limit can keep Dynamic MFG at 1×.", true}});
      check(output_limit_is(ui::Tr("Automatic VRR limit")) && find("driver_limit_off").id,
            "the saved driver cap can be removed before it takes effect on restart");
      runtime::streamline_startup_cap.store(116);
      fit_settings_page();
      const auto startup_limit = std::string("116 FPS · ") + ui::Tr("Driver limit at startup");
      check_streamline_diagnostics({{"This driver limit can keep Dynamic MFG at 1×. Turn it off and restart the game to use automatic VRR limiting.", true}});
      check(output_limit_is(startup_limit),
            "a matching startup driver cap takes precedence and explains the 1x risk");
      const auto off = find("driver_limit_off");
      check(!off.disabled && off.window == menu_settings_window(), "the saved-cap action is available after returning from Diagnostics");
      click(off);
      wait_for_driver();
      if (driver_fixture_writes != before_off + 1 || driver_fixture.fps.value != 0 || driver::saved_limit.load() != 0
          || runtime::kSetStreamlineLimitFps.Get() != 116.f || runtime::kSetStreamlineLimiter.Get() != 0.f) {
        std::fprintf(stderr, "driver cap action id=%08x hover=%08x y=%.0f writes=%u baseline=%u profile=%u inherited=%d saved=%u limiter=%.0f reflex=%.0f\n",
                     off.id, ImGui::GetCurrentContext()->HoveredId, off.rect.GetCenter().y, driver_fixture_writes,
                     before_off, driver_fixture.fps.value, driver_fixture.fps.inherited, driver::saved_limit.load(),
                     runtime::kSetStreamlineLimiter.Get(), runtime::kSetStreamlineLimitFps.Get());
      }
      check(driver_fixture_writes == before_off + 1 && !driver_fixture.fps.inherited && driver_fixture.fps.value == 0
                && driver::saved_limit.load() == 0 && runtime::kSetStreamlineLimiter.Get() == 0.f
                && runtime::kSetStreamlineLimitFps.Get() == 116.f,
            "turning off the driver cap writes explicit Off once and preserves the Reflex preset");
      check_streamline_diagnostics({{"This driver limit can keep Dynamic MFG at 1×. Turn it off and restart the game to use automatic VRR limiting.", false},
                                    {"Reflex applies immediately. A lower driver limit stays in effect until you restart the game.", true}});
      check(!items.contains(off.id) && output_limit_is(startup_limit),
            "the saved change hides the action but keeps the loaded driver cap visible until restart");
      driver_fixture.fps = previous_fps;
      refresh_driver_profile();
      runtime::streamline_startup_cap.store(previous_startup);
      fg_native->rate.reset();

      select_route(fg_panel::Algorithm::FSR, "AMD FSR");
      if (scenario.language == 1) {
        namespace cfg_restore = renodx::addons::dlss5::fg_route_config;
        constexpr auto restore_preference = "NRIndependentXeFGHighMultiplierPacing";
        const auto original_restore_raw = runtime::ReadFgRouteRaw();
        const auto* restore_output_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
        fg_panel::Runtime restore_window;
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& actual = runtime::present_streams.at(restore_output_key).temporal_fg_ui;
          restore_window = actual;
          actual.owner = fg_panel::Owner::NEXUS_XEFG;
          actual.installed_engine = fg_panel::Engine::INTEL_XEFG;
          actual.dlss.reset();
          actual.dlss_rate.reset();
          actual.intel_device_max = actual.intel_receiver_max = 5;
        }
        runtime::QueueFgEdit({{"NRIndependentXeFGFrames","2"}, {"NRIndependentXeFGDynamic","0"},
                              {"NRDLSSMFGMultiplier","3"}, {"NRDLSSMFGDynamic","0"}});
        settle();
        const auto reload = [&] {
          runtime::LoadConfiguration();
          runtime::ui_theme_choice = scenario.theme;
          runtime::ui_language_choice = scenario.language;
          runtime::RefreshUiLanguage();
          fit_settings_page();
        };
        for (const auto& [method, preference] : {std::pair{"Intel SDK", "1"}, {"Nexus pacing", "3"}}) {
          select_route(fg_panel::Algorithm::XESS, method);
          reload();
          check(runtime::ReadFgRouteIntent().route.backend == 1 && !runtime::ReadFgRouteIntent().pending_algorithm
                    && runtime::ReadPresentRestoreRaw(restore_preference) == preference,
                "explicit XeSS output is preserved by a cold configuration load");
          const auto action = ImHashStr("###restore_fg_output", 0, ImHashStr("fg_method_group", 0, find("open_fg_diagnostics").window->ID));
          click(items.at(action));
          settle();
          const auto saved = cfg_restore::ReadDisk(runtime::ReShadeBaseDirectory() / L"ReShade.ini", runtime::kConfigSection);
          check(saved && cfg_restore::Value(saved->raw, cfg_restore::PENDING_EDIT)
                    && cfg_restore::Value(saved->raw, restore_preference) == preference
                    && cfg_restore::Value(saved->raw, "NRIndependentFGBackend") == "1",
                "the real Restore recommended output button persists its draft without rewriting the selected independent writer");
          reload();
          check(runtime::ReadFgRouteIntent().pending_algorithm == static_cast<uint32_t>(fg_panel::Algorithm::XESS)
                    && runtime::independent_fg_startup_engine.load() == 3
                    && runtime::dlss_mfg_startup.load().model == 1
                    && runtime::ReadPresentRestoreRaw(restore_preference) == preference
                    && runtime::ReadPresentRestoreRaw("NRIndependentXeFGFrames") == "2"
                    && runtime::ReadPresentRestoreRaw("NRDLSSMFGMultiplier") == "3",
                "cold load trials the preferred 3x XeSS Streamline writer while preserving both saved rate groups");
          {
            renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
            auto& actual = runtime::present_streams.at(restore_output_key).temporal_fg_ui;
            actual.owner = fg_panel::Owner::NEXUS_DLSS_MFG;
            actual.installed_engine = fg_panel::Engine::NVIDIA_DLSS_MFG;
            actual.dlss = fg_panel::DlssMfgChoice{1, 3};
            actual.dlss_rate = LiveRateStatus{.device_max_generated = 5, .capability_mark = 0xd6};
          }
          settle();
          check(!runtime::ReadFgRouteIntent().pending_algorithm && runtime::ReadFgRouteIntent().route.backend == 3
                    && runtime::ReadFgRouteIntent().route.model == 1
                    && runtime::ReadPresentRestoreRaw(restore_preference) == preference,
                "confirmed XeSS Streamline resolves the persisted recommendation and retains the dormant independent preference");
          {
            renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
            auto& actual = runtime::present_streams.at(restore_output_key).temporal_fg_ui;
            actual.owner = fg_panel::Owner::NEXUS_XEFG;
            actual.installed_engine = fg_panel::Engine::INTEL_XEFG;
            actual.dlss.reset();
            actual.dlss_rate.reset();
          }
        }
        namespace rec_restore = renodx::addons::dlss5::fg_route_recommendation;
        namespace backend_restore = renodx::addons::dlss5::temporal_backend;
        const auto original_intel_receipt = runtime::present_streams.at(restore_output_key).temporal_xefg_ui;
        runtime::QueueFgEdit({{"NRIndependentVFGMultiplier","3"}, {"NRIndependentVFGDynamic","0"}});
        settle();
        struct FallbackCase {
          fg_panel::Algorithm algorithm;
          const char* method;
          backend_restore::PacingOwner pacing;
        };
        for (const auto& fallback : std::array{
                 FallbackCase{fg_panel::Algorithm::XESS, "Intel SDK", backend_restore::PacingOwner::INTEL_SDK},
                 FallbackCase{fg_panel::Algorithm::XESS, "Nexus pacing", backend_restore::PacingOwner::NEXUS},
                 FallbackCase{fg_panel::Algorithm::VFG, "Nexus pacing", backend_restore::PacingOwner::NEXUS}}) {
          const bool vfg = fallback.algorithm == fg_panel::Algorithm::VFG;
          const uint32_t backend = vfg ? 2u : 1u;
          {
            renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
            auto& stream = runtime::present_streams.at(restore_output_key);
            auto& actual = stream.temporal_fg_ui;
            actual.owner = vfg ? fg_panel::Owner::NEXUS_VFG : fg_panel::Owner::NEXUS_XEFG;
            actual.installed_engine = vfg ? fg_panel::Engine::NVIDIA_VFG : fg_panel::Engine::INTEL_XEFG;
            actual.dlss.reset();
            actual.dlss_rate.reset();
            actual.retired_streamline_trial.reset();
            actual.intel_device_max = actual.intel_receiver_max = 5;
            actual.vfg_loaded_model = vfg ? std::optional(1u) : std::nullopt;
            actual.vfg_applied_multiplier = vfg ? std::optional(3u) : std::nullopt;
            actual.generated_submitted = true;
            stream.temporal_fg_status_ns = runtime::SteadyNowNs();
            stream.temporal_xefg_ui.emplace().pacing_owner = fallback.pacing;
          }
          select_route(fallback.algorithm, fallback.method);
          reload();
          const auto restore_action = ImHashStr("###restore_fg_output", 0,
              ImHashStr("fg_method_group", 0, find("open_fg_diagnostics").window->ID));
          click(items.at(restore_action));
          settle();
          check(runtime::ReadFgRouteIntent().pending_algorithm == static_cast<uint32_t>(fallback.algorithm)
                    && runtime::ReadFgRouteIntent().route.backend == backend,
                "restore with an old active independent writer requests a new trial, not a false lower-priority receipt");
          reload();
          const auto revision = runtime::ReadFgRouteIntent().revision;
          check(runtime::independent_fg_startup_engine.load() == 3
                    && runtime::dlss_mfg_startup.load().model == (vfg ? 2u : 1u),
                "cold load actually projects the matching 3x Streamline trial");
          runtime::OnProfilePresent(&*fg_runtime);
          check(!runtime::FgConfigurationPending()
                    && runtime::ReadFgRouteIntent().pending_algorithm == static_cast<uint32_t>(fallback.algorithm),
                "the actual Present path cannot complete a cold trial from an old independent writer");
          runtime::InitialXeSSAdmission trial{.demand = {.multiplier = 3}, .algorithm = fallback.algorithm, .model_maximum = 5};
          sl::DLSSGState state{};
          state.numFramesToGenerateMax = 1;
          state.minWidthOrHeight = 256;
          const DXGI_SWAP_CHAIN_DESC1 desc{.Width = 1920, .Height = 1080, .SampleDesc = {1, 0}};
          const auto rejection = trial.CheckState(state, desc);
          check(rejection == rec_restore::Reason::MULTIPLIER && trial.Exclude(rejection) == DXGI_ERROR_UNSUPPORTED,
                "the real SDK admission rejects fixed 3x on a one-generated-frame SL capability");
          trial.ObserveShutdown(S_OK);
          check(trial.CanSelectIndependent(true, false), "the rejected scoped SL trial has fully retired");
          UnboundDxgiChain replacement;
          const auto publish_from_frontend = [&](uint64_t trial_revision, fg_panel::Algorithm trial_algorithm) {
            const rec_restore::RetiredStreamlineTrial receipt{
                .revision = trial_revision, .algorithm = trial_algorithm, .reason = rejection};
            check(replacement.SetPrivateData(runtime::kRetiredStreamlineTrial, sizeof(receipt), &receipt) == S_OK
                && !runtime::ReadRetiredStreamlineTrial(&*fg_native),
                "the scoped negative receipt belongs only to the replacement DXGI frontend");
            renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
            runtime::present_streams.at(restore_output_key).temporal_fg_ui.retired_streamline_trial
                = runtime::ReadRetiredStreamlineTrial(&replacement);
          };
          publish_from_frontend(revision - 1, fallback.algorithm);
          fit_settings_page();
          runtime::OnProfilePresent(&*fg_runtime);
          check(!runtime::FgConfigurationPending() && runtime::ReadFgRouteIntent().revision == revision,
                "a stale frontend receipt cannot resolve the current restored recommendation");
          publish_from_frontend(revision, vfg ? fg_panel::Algorithm::XESS : fg_panel::Algorithm::VFG);
          fit_settings_page();
          runtime::OnProfilePresent(&*fg_runtime);
          check(!runtime::FgConfigurationPending() && runtime::ReadFgRouteIntent().revision == revision,
                "a rejected trial of another algorithm cannot resolve this output");
          publish_from_frontend(revision, fallback.algorithm);
          runtime::OnProfilePresent(&*fg_runtime);
          const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
          do { runtime::PumpFgConfiguration(); std::this_thread::yield(); }
          while (runtime::FgConfigurationPending() && std::chrono::steady_clock::now() < until);
          const auto saved = cfg_restore::ReadDisk(runtime::ReShadeBaseDirectory() / L"ReShade.ini", runtime::kConfigSection);
          check(saved && !cfg_restore::Value(saved->raw, cfg_restore::PENDING_EDIT)
                    && cfg_restore::Value(saved->raw, "NRIndependentFGBackend") == std::to_string(backend)
                    && cfg_restore::Value(saved->raw, "NRIndependentXeFGFrames") == "2"
                    && cfg_restore::Value(saved->raw, "NRIndependentVFGMultiplier") == "3"
                    && cfg_restore::Value(saved->raw, "NRDLSSMFGMultiplier") == "3"
                    && (vfg || cfg_restore::Value(saved->raw, restore_preference) == "0"),
                "the actual Present callback saves the rejected trial's confirmed independent backend without another overlay click");
          reload();
          check(!runtime::ReadFgRouteIntent().pending_algorithm
                    && runtime::pending_fg_startup_algorithm.load() == UINT32_MAX
                    && runtime::independent_fg_startup_engine.load() == backend,
                "the next cold load keeps the legal independent backend rather than retrying the rejected trial");
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(restore_output_key);
          stream.temporal_fg_ui = restore_window;
          stream.temporal_xefg_ui = original_intel_receipt;
        }
        runtime::QueueFgEdit({{"NRIndependentVFGMultiplier",cfg_restore::Value(original_restore_raw,"NRIndependentVFGMultiplier")},
              {"NRIndependentVFGDynamic",cfg_restore::Value(original_restore_raw,"NRIndependentVFGDynamic")},
              {restore_preference,cfg_restore::Value(original_restore_raw,restore_preference)},
              {"NRIndependentXeFGFrames",cfg_restore::Value(original_restore_raw,"NRIndependentXeFGFrames")},
              {"NRIndependentXeFGDynamic",cfg_restore::Value(original_restore_raw,"NRIndependentXeFGDynamic")},
              {"NRDLSSMFGMultiplier",cfg_restore::Value(original_restore_raw,"NRDLSSMFGMultiplier")},
              {"NRDLSSMFGDynamic",cfg_restore::Value(original_restore_raw,"NRDLSSMFGDynamic")}});
        settle();
        select_route(fg_panel::Algorithm::FSR, "AMD FSR");
        const auto original_vfg_fixed = runtime::ReadPresentRestoreRaw("NRIndependentVFGMultiplier");
        const auto select_vfg = [&] {
          click_segment(find("open_fg_diagnostics").window->ID, "##fg_algorithm",
                        fg_panel::kAlgorithmLabels[static_cast<size_t>(fg_panel::Algorithm::VFG)]);
        };
        runtime::QueueFgEdit({{"NRIndependentVFGMultiplier", "2"}, {"NRDLSSMFGMultiplier", "3"}});
        settle();
        select_vfg();
        check(runtime::ReadFgRouteIntent().route.backend == 0
                  && runtime::ReadFgRouteIntent().pending_algorithm == static_cast<uint32_t>(fg_panel::Algorithm::VFG)
                  && runtime::ReadPresentRestoreRaw("NRDLSSMFGMultiplier") == "3"
                  && runtime::ReadPresentRestoreRaw("NRIndependentVFGMultiplier") == "2",
              "filtering the saved Streamline 3x method does not confirm the remaining unverified Nexus 2x method");
        select_route(fg_panel::Algorithm::FSR, "AMD FSR");
        runtime::QueueFgEdit({{"NRIndependentVFGMultiplier", "3"}});
        settle();
        select_vfg();
        const auto request = runtime::ReadFgRouteIntent();
        check(request.pending_algorithm == static_cast<uint32_t>(fg_panel::Algorithm::VFG) && request.route.backend == 0,
              "one ordinary VFG selection remembers the algorithm without selecting an unconfirmed output");
        const auto saved_width = panel_width;
        panel_width = io.DisplaySize.x = 340.f;
        fit_settings_page();
        check(fg_method_preview == "NVIDIA Streamline",
              "the pending algorithm renders the proposed Streamline method in the production compact selector");
        panel_width = io.DisplaySize.x = saved_width;
        fit_settings_page();
        const float previous_enable = runtime::kSetIndependentFg.Get();
        runtime::kSetIndependentFg.Commit(previous_enable == 0.f ? 1.f : 0.f);
        settle();
        check(runtime::ReadFgRouteIntent().pending_algorithm == static_cast<uint32_t>(fg_panel::Algorithm::VFG),
              "the ordinary settings transaction can switch FG on or off without canceling its pending algorithm");
        runtime::kSetIndependentFg.Commit(previous_enable);
        settle();
        runtime::LoadConfiguration();
        runtime::ui_theme_choice = scenario.theme;
        runtime::ui_language_choice = scenario.language;
        runtime::RefreshUiLanguage();
        fit_settings_page();
        check(runtime::ReadFgRouteIntent().pending_algorithm == static_cast<uint32_t>(fg_panel::Algorithm::VFG),
              "a fresh configuration load recovers the pending ordinary-menu selection");
        const auto pending_revision = runtime::ReadFgRouteIntent().revision;
        check(!runtime::CompletePendingFgRoute(pending_revision - 1, fg_panel::Algorithm::VFG,
                  renodx::addons::dlss5::fg_route_recommendation::Method::NEXUS),
              "a receipt for an older window request cannot resolve the persisted pending selection");
        click_segment(find("open_fg_diagnostics").window->ID, "##fg_algorithm", fg_panel::kAlgorithmLabels[static_cast<size_t>(fg_panel::Algorithm::FSR)]);
        check(!runtime::ReadFgRouteIntent().pending_algorithm && runtime::ReadFgRouteIntent().route.backend == 0,
              "returning to the saved algorithm cancels its unfinished replacement");
        click_segment(find("open_fg_diagnostics").window->ID, "##fg_algorithm", fg_panel::kAlgorithmLabels[static_cast<size_t>(fg_panel::Algorithm::VFG)]);
        const auto repeated = runtime::ReadFgRouteIntent();
        const auto rate_groups = [] {
          namespace cfg = renodx::addons::dlss5::fg_route_config;
          const auto raw = runtime::ReadFgRouteRaw();
          std::array<std::optional<std::string>, 11> values;
          constexpr std::array keys{"NRIndependentVFGMultiplier", "NRIndependentVFGDynamic", "NRIndependentVFGDynamicMaxMultiplier",
              "NRIndependentVFGDynamicTargetLimit", "NRIndependentFGOutputFps", "NRDLSSMFGMultiplier", "NRDLSSMFGDynamic",
              "NRDLSSMFGDynamicMaximum", "NRDLSSMFGDynamicTarget", "NRStreamlineLimiter", "NRStreamlineLimitFps"};
          for (size_t i = 0; i < keys.size(); ++i) values[i] = cfg::Value(raw, keys[i]);
          return values;
        };
        const auto before_rates = rate_groups();
        check(repeated.pending_algorithm == static_cast<uint32_t>(fg_panel::Algorithm::VFG)
                  && runtime::CompletePendingFgRoute(repeated.revision, fg_panel::Algorithm::VFG,
                      renodx::addons::dlss5::fg_route_recommendation::Method::NEXUS),
              "the confirmed current-window route queues completion without clicking the advanced output method");
        settle();
        check(!runtime::ReadFgRouteIntent().pending_algorithm && runtime::ReadFgRouteIntent().route.backend == 2,
              "a matching receipt completes the request with the original independent backend ID");
        check(rate_groups() == before_rates, "completing a VFG software recommendation preserves each route's raw rate, limit and absence");
        select_route(fg_panel::Algorithm::VFG, "NVIDIA Streamline");
        check(runtime::ReadFgRouteIntent().route.backend == 3 && runtime::ReadFgRouteIntent().route.model == 2
                  && rate_groups() == before_rates, "switching back to VFG Streamline leaves both saved rate groups unchanged");
        namespace cfg = renodx::addons::dlss5::fg_route_config;
        namespace rec = renodx::addons::dlss5::fg_route_recommendation;
        constexpr auto preference = "NRIndependentXeFGHighMultiplierPacing";
        const auto original = runtime::ReadFgRouteRaw();
        const auto pump = [&] {
          const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
          do { runtime::PumpFgConfiguration(); std::this_thread::yield(); }
          while (runtime::FgConfigurationPending() && std::chrono::steady_clock::now() < until);
          check(!runtime::FgConfigurationPending(), "pending XeSS transaction completed without another overlay action");
        };
        for (auto saved : std::array<std::optional<std::string>,3>{"1", "0", std::nullopt}) {
          runtime::QueueFgEdit({{"NRIndependentFGBackend","0"}, {preference,saved},
              {"NRIndependentXeFGFrames","1"}, {"NRIndependentXeFGDynamic",saved == "0" ? "1" : "0"}});
          pump();
          check(runtime::RememberPendingFgAlgorithm(static_cast<uint32_t>(rec::Algorithm::XESS)), "queue XeSS algorithm only");
          pump();
          check(runtime::CompletePendingFgRoute(runtime::ReadFgRouteIntent().revision, rec::Algorithm::XESS, rec::Method::NEXUS),
                "confirm the independently paced 2x window without assuming its high-rate preference");
          pump();
          check(runtime::ReadFgRouteIntent().route.backend == 1 && runtime::ReadPresentRestoreRaw(preference) == saved,
                "fixed or Auto at 2x preserves explicit Intel, automatic and originally missing high-rate preferences");
        }
        runtime::QueueFgEdit({{"NRIndependentVFGMultiplier",original_vfg_fixed},
            {preference,cfg::Value(original,preference)}, {"NRIndependentXeFGFrames",cfg::Value(original,"NRIndependentXeFGFrames")},
            {"NRIndependentXeFGDynamic",cfg::Value(original,"NRIndependentXeFGDynamic")}});
        pump();
        select_route(fg_panel::Algorithm::FSR, "AMD FSR");
      }
      fit_settings_page();
      check(items.contains(setting_value_id(settings, runtime::kSetStreamlineLimiter)) && shows_temporal_text(ui::Tr("Streamline FPS limit"))
                && !shows_temporal_text(ui::Tr("Driver FPS limit")) && !shows_temporal_text(ui::Tr("FG output FPS limit")),
            "a pending FSR selection keeps the active Streamline limit controls available");
      const auto* output_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(output_key).temporal_fg_ui.enabled = false;
      }
      fit_settings_page();
      check(!items.contains(setting_value_id(settings, runtime::kSetStreamlineLimiter))
                && !shows_temporal_text(ui::Tr("Streamline FPS limit")) && !shows_temporal_text(ui::Tr("Driver FPS limit")),
            "disabling Streamline removes its limiter from Frame Gen");
      open_driver_profile();
      check(shows_temporal_text(ui::Tr("Driver FPS limit")) && items.contains(ImHashStr("##driver_fps", 0, settings->ID)),
            "a disabled Streamline output leaves the ordinary driver limit available for FSR in General");
      return_to_fg();
      select_route(fg_panel::Algorithm::DLSS, "NVIDIA Streamline");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(output_key).temporal_fg_ui.enabled = true;
      }
      fit_settings_page();
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "6x");
      check(wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier), "DLSS-G can request 6x");
      select_route(fg_panel::Algorithm::XESS, "NVIDIA Streamline");
      check(wait_for_fg_disk(1u, &fg_panel::Settings::dlss_model)
                && wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier),
            "switching to XeSS-FG preserves the saved 6x request");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "5x");
      check(wait_for_fg_disk(5u, &fg_panel::Settings::dlss_multiplier), "MFG XeSS-FG can request 5x");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "6x");
      check(wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier), "MFG XeSS-FG can request 6x");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "Auto");
      fit_settings_page();
      check(runtime::kSetDlssMfgDynamic.Get() == 1.f && runtime::kSetDlssMfgMultiplier.Get() == 6.f
                && shows_temporal_text(ui::Tr("Dynamic MFG maximum"))
                && !shows_temporal_text(ui::Tr("Dynamic MFG target (FPS)")),
            "Dynamic MFG keeps the last fixed selection");
      choose_setting(window, runtime::kSetDlssMfgDynamicMaximum, "4x");
      fit_settings_page();
      const auto target_id = ImHashStr("##driver_fps", 0, ImHashStr(runtime::kSetDlssMfgDynamicTarget.key, 0, window->ID));
      check(!items.contains(target_id) && runtime::kSetDlssMfgDynamicMaximum.Get() == 4.f
                && runtime::kSetDlssMfgDynamicTarget.Get() == 0.f && runtime::kSetStreamlineLimitFps.Get() == 116.f,
            "the sole FPS editor limits Reflex and leaves the dynamic target on Auto");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "6x");
      fit_settings_page();
      check(runtime::kSetDlssMfgDynamic.Get() == 0.f && !shows_temporal_text(ui::Tr("Dynamic MFG maximum")),
            "reselecting 6x exits Dynamic");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "Auto");
      settle();
      // The native game's adopted model and GPU capability survive gaps in same-source SDK groups.
      // Draw successive frames without resizing or scrolling the menu between observations.
      {
        namespace input = renodx::addons::dlss5::fg::input;
        const auto prior_source = input::route.Selected();
        const auto prior_available = input::available.load();
        const auto prior_input = runtime::kSetFgInput.Get();
        const auto prior_cap = driver_fixture.fps;
        const auto prior_startup_cap = runtime::streamline_startup_cap.exchange(0);
        const auto prior_startup = runtime::dlss_mfg_startup.exchange({1, 4});
        fg_panel::Runtime prior_window;
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          prior_window = runtime::present_streams.at(output_key).temporal_fg_ui;
        }
        input::Expose(input::Source::DLSS_G);
        input::route.Configure(input::Source::DLSS_G);
        runtime::kSetFgInput.Commit(1.f);
        settle();
        driver_fixture.fps = {.value = 116, .inherited = false, .status = 0};
        refresh_driver_profile();
        constexpr std::array names{"restore", "tensor", "multiplier", "maximum", "limit", "driver shortcut", "diagnostics"};
        const auto rect_y = [&](ImGuiID id, const char* option = nullptr) {
          auto item = items.find(id);
          if (item == items.end() && option) item = items.find(ImHashStr(ui::Tr(option), 0, id));
          return item == items.end() ? -1.f : item->second.rect.Min.y;
        };
        bool stable = true;
        for (bool details : {false, true}) {
          toggle_window_details(details);
          for (bool dynamic : {false, true}) {
            choose_setting(window, runtime::kSetDlssMfgMultiplier, dynamic ? "Auto" : "4x");
            fit_settings_page();
            struct Group { const char* stage; uint32_t delivered, vrr; bool has_rate, refused; };
            std::array<float, names.size()> reference{};
            for (const auto sample : {Group{"complete", 4, 116, true, false}, Group{"vrr-gap", 4, 0, true, true},
                                      Group{"no-pair", 0, 116, true, false}, Group{"base", 1, 0, true, false},
                                      Group{"no-rate", 0, 0, false, false}, Group{"recovered", 4, 116, true, false}}) {
              {
                renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
                auto& stream = runtime::present_streams.at(output_key);
                stream.temporal_fg_status_ns = runtime::SteadyNowNs();
                auto& actual = stream.temporal_fg_ui;
                actual.owner = fg_panel::Owner::NEXUS_DLSS_MFG;
                actual.installed_engine = fg_panel::Engine::NVIDIA_DLSS_MFG;
                actual.enabled = actual.dlss_game_streamline = actual.dlss_game_multiplier_live = true;
                actual.dlss_game_multiplier_accepted = 4;
                actual.ObserveNativeStreamlineCapability(1u, 5u, true);
                actual.first_color_read_submitted = actual.generation_scheduled = true;
                actual.generated_submitted = sample.delivered > 1;
                actual.consumed_input = input::Source::DLSS_G;
                actual.dlss = sample.delivered > 1 ? std::optional(fg_panel::DlssMfgChoice{1, sample.delivered}) : std::nullopt;
                actual.dlss_rate = sample.has_rate ? std::optional(LiveRateStatus{
                    .delivered = sample.delivered, .dynamic = {.enabled = dynamic, .maximum = 4}, .dynamic_supported = true,
                    .device_max_generated = 5, .dynamic_capability_known = 1, .capability_mark = 0xd6,
                    .reflex_limit_refused = sample.refused, .native_vrr_fps = sample.vrr}) : std::nullopt;
              }
              frame();
              const std::array coords{
                  rect_y(ImHashStr("###restore_fg_output", 0, ImHashStr("fg_method_group", 0, window->ID))),
                  rect_y(setting_value_id(window, runtime::kSetXeFGTensorCore)),
                  rect_y(setting_value_id(window, runtime::kSetDlssMfgMultiplier), "2x"),
                  rect_y(setting_value_id(window, runtime::kSetDlssMfgDynamicMaximum), "Auto"),
                  rect_y(setting_value_id(window, runtime::kSetStreamlineLimiter), "NVIDIA Reflex"),
                  find("open_driver_settings").rect.Min.y, find("open_fg_diagnostics").rect.Min.y};
              if (std::string_view(sample.stage) == "complete") reference = coords;
              const char* first = "none";
              for (size_t i = 0; i < coords.size(); ++i) {
                if (i == 3 && !dynamic) continue;
                if (coords[i] < 0.f || std::abs(coords[i] - reference[i]) > 1.f) {
                  first = names[i];
                  stable = false;
                  break;
                }
              }
              std::printf("Native XeSS UI %s %s %s %s: restore=%.0f tensor=%.0f multiplier=%.0f maximum=%.0f limit=%.0f profile=%.0f diagnostics=%.0f first_moved=%s\n",
                          scenario.id.c_str(), details ? "diagnostics" : "settings", dynamic ? "dynamic" : "fixed", sample.stage, coords[0], coords[1],
                          coords[2], coords[3], coords[4], coords[5], coords[6], first);
              const std::string base_only = std::string("1x · ") + ui::Tr("Base frame only");
              check_streamline_diagnostics({{"Reflex limit unavailable", sample.refused},
                  {"A lower FPS limit can keep Dynamic MFG at 1×.", dynamic && sample.has_rate && sample.vrr == 116},
                  {"XeSS-FG · 4x", sample.delivered == 4}, {base_only.c_str(), sample.delivered == 1}});
            }
          }
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          runtime::present_streams.at(output_key).temporal_fg_ui = prior_window;
        }
        input::route.Configure(prior_source);
        input::available.store(prior_available);
        runtime::kSetFgInput.Commit(prior_input);
        runtime::streamline_startup_cap.store(prior_startup_cap);
        runtime::dlss_mfg_startup.store(prior_startup);
        driver_fixture.fps = prior_cap;
        refresh_driver_profile();
        fit_settings_page();
        check(stable, "native DLSS-G to XeSS on Streamline: fixed and dynamic controls do not move across missing and returning SDK groups");
      }
      if (scenario.language == 1) {
        namespace route = renodx::addons::dlss5::fg_route_config;
        // The config fixture covers decoding and saving; here hold a decoded legacy
        // request constant and read the actual preview string passed to Dear ImGui.
        const auto saved_intent = runtime::ReadFgRouteIntent();
        const auto saved_input = runtime::kSetFgInput.Get();
        const auto saved_pacing = runtime::kSetXeFGHighMultiplierPacing.Get();
        const auto saved_width = panel_width;
        fg_panel::Runtime saved_window;
        {
          std::unique_lock lock(runtime::fg_route_state.mutex);
          runtime::fg_route_state.intent = route::Decode({{"NRIndependentFGBackend","1"}, {"NRIndependentXeFGStreamline","1"}});
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          saved_window = runtime::present_streams.at(output_key).temporal_fg_ui;
        }
        panel_width = io.DisplaySize.x = 340.f;
        runtime::kSetXeFGHighMultiplierPacing.Store(1.f);
        runtime::kSetFgInput.Store(1.f);  // Game-native DLSS-G is not a private SL migration.
        const auto set_writer = [&](fg_panel::Owner owner, fg_panel::Engine engine) {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& actual = runtime::present_streams.at(output_key).temporal_fg_ui;
          actual.owner = owner;
          actual.installed_engine = engine;
          actual.dlss = fg_panel::DlssMfgChoice{1, 3};
        };
        set_writer(fg_panel::Owner::NEXUS_XEFG, fg_panel::Engine::INTEL_XEFG);
        fit_settings_page();
        check(fg_method_preview == "Intel SDK", "legacy B1 native DLSS-G input renders Intel SDK as the selected method");
        runtime::kSetFgInput.Store(0.f);
        set_writer(fg_panel::Owner::NEXUS_DLSS_MFG, fg_panel::Engine::NVIDIA_DLSS_MFG);
        fit_settings_page();
        check(fg_method_preview == "NVIDIA Streamline", "legacy B1 adopted by this DX12 3/1 writer renders Streamline");
        set_writer(fg_panel::Owner::NEXUS_FSR, fg_panel::Engine::NVIDIA_DLSS_MFG);
        fit_settings_page();
        check(fg_method_preview == "Intel SDK", "a stale 3/1 receipt belonging to a different writer does not select Streamline");
        const auto before_input = runtime::ReadFgRouteRaw();
        click(find(ui::Tr("Diagnostics")));
        fit_settings_page();
        if (!fg_input_visible(settings)) {
          click(items.at(ImHashStr("fg_input_protocol", 0, settings->ID)));
          fit_settings_page();
        }
        for (auto api : {reshade::api::device_api::d3d11, reshade::api::device_api::d3d12, reshade::api::device_api::vulkan}) {
          fg_runtime->device.api = api;
          fit_settings_page();
          const auto group = setting_value_id(settings, runtime::kSetFgInput);
          check(fg_input_visible(settings) && (items.contains(group)
                    || (items.contains(ImHashStr(ui::Tr("Auto"), 0, group)) && items.contains(ImHashStr(ui::Tr("Nexus FG"), 0, group)))),
                "Auto and explicit Nexus input are available on DX11, DX12 and Vulkan");
          if (api != reshade::api::device_api::d3d12) {
            check(!items.contains(ImHashStr(ui::Tr("DLSS-G"), 0, group))
                      && !items.contains(ImHashStr(ui::Tr("FSR FG"), 0, group)),
                  "a single-source API does not offer game-native FG input buttons");
          }
        }
        check(runtime::ReadFgRouteRaw() == before_input, "displaying the available inputs on each API does not rewrite the game configuration");
        click(find(ui::Tr("Frame Gen")));
        fit_settings_page();
        check(fg_method_preview.empty() && shows_temporal_text(ui::Tr("AMD FSR")),
              "Vulkan legacy B1 renders AMD FSR as its sole output method");
        fg_runtime->device.api = reshade::api::device_api::d3d12;
        {
          std::unique_lock lock(runtime::fg_route_state.mutex);
          runtime::fg_route_state.intent = saved_intent;
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          runtime::present_streams.at(output_key).temporal_fg_ui = saved_window;
        }
        runtime::kSetFgInput.Store(saved_input);
        runtime::kSetXeFGHighMultiplierPacing.Store(saved_pacing);
        panel_width = io.DisplaySize.x = saved_width;
        fit_settings_page();
      }
      interaction = "DLSS MFG with XeSS-FG and Reflex, dynamic target and maximum, synthetic DLSS-G window";
    } else if (fg_vfg_snapshot) {
      const auto& shows = shows_temporal_text;
      fit_settings_page();
      const auto* window = find("open_fg_diagnostics").window;
      const auto fixed_fps_width = items.at(ImHashStr("##independent_fg_output_fps", 0, window->ID)).rect.GetWidth();
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "4x");
      choose_setting(window, runtime::kSetIndependentVfgModel, "High");
      choose_setting(window, runtime::kSetIndependentVfgInferenceBackend, "Optimized DirectML");
      fit_settings_page();
      choose_setting(window, runtime::kSetIndependentVfgFlowShortSide, "384");
      check(wait_for_fg_disk(384u, &fg_panel::Settings::vfg_flow_short_side)
                && shows(ui::Tr("Optical flow short side (px)")),
            "the optimized VFG path exposes and persists its flow target");
      check(wait_for_fg_disk(4u, &fg_panel::Settings::vfg_multiplier)
                && wait_for_fg_disk(2u, &fg_panel::Settings::vfg_model)
                && wait_for_fg_disk(1u, &fg_panel::Settings::vfg_inference_backend),
            "the production controls save both VFG choices with Scene Feed off");
      settle();
      const auto setting_line = [](const char* requested, const char* current) {
        return std::string(ui::Tr("Requested")) + ": " + ui::Tr(requested)
            + " | " + ui::Tr("Saved") + ": " + ui::Tr(requested)
            + " | " + ui::Tr("This window") + ": " + ui::Tr(current);
      };
      check(!shows(restart_line) && !runtime::kSetSceneFeed.Get()
                && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_VFG)))
                && shows(setting_line("4x", "2x")) && shows(setting_line("High", "Medium"))
                && shows(setting_line("Optimized DirectML", "Original CUDA"))
                && shows(ui::Tr("Pending confirmation")),
            "a VFG window displays its last loaded values separately from the saved ones");
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "Dynamic");
      fit_settings_page();
      check(runtime::kSetIndependentVfgDynamic.Get() == 1.f && runtime::kSetIndependentVfgMultiplier.Get() == 4.f
                && shows(ui::Tr("Maximum FG multiplier")) && shows(ui::Tr("Target output FPS")),
            "the shared multiplier row enters Dynamic without overwriting VFG's fixed choice");
      const auto target_fps_width = items.at(ImHashStr("##independent_fg_dynamic_target", 0, window->ID)).rect.GetWidth();
      check(target_fps_width <= 8.f * scenario.font + 1.f && std::abs(target_fps_width - fixed_fps_width) <= 1.f,
            "the VFG target and fixed limit have the same compact input width");
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "4x");
      fit_settings_page();
      check(runtime::kSetIndependentVfgDynamic.Get() == 0.f && !shows(ui::Tr("Maximum FG multiplier")),
            "selecting the saved fixed choice leaves Dynamic and hides only its controls");
      const auto* stream_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      const auto fsr_pacing_id = ImHashStr("independent_ffx_pacing", 0, window->ID);
      fg_panel::Runtime loaded_window;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        loaded_window = actual;
      }
      const auto select_engine = [&](fg_panel::Engine engine) {
        select_backend(engine);
        check(wait_for_fg_disk(static_cast<uint32_t>(engine)), "the engine switch is saved without restarting the fixture");
        fit_settings_page();
        check(std::ranges::count_if(rendered_text, [&](const auto& item) {
                return item.window == window && item.text == ui::Tr("FG multiplier");
              }) == 1,
              "each selected backend renders exactly one shared multiplier row");
        const bool reflex_cap = items.contains(ImHashStr("##driver_fps", 0, settings->ID));
        open_driver_profile();
        check(items.contains(ImHashStr("##driver_fps", 0, settings->ID)) != reflex_cap,
              "switching engines keeps the FPS editor on the page that owns the limit");
        return_to_fg();
      };
      select_engine(fg_panel::Engine::INTEL_XEFG);
      check(shows(restart_line) && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_VFG)))
                && shows(ui::Tr("XeSS-FG display queue priority")) && !shows(ui::Tr("NVIDIA VFG model"))
                && !items.contains(fsr_pacing_id),
            "VFG to Intel switches the editor immediately and preserves the actual VFG owner");
      check(runtime::RequestedIndependentFgEnabled() && runtime::IndependentFgEnabledForEngine(runtime::kNvidiaVfgEngine)
                && shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING))),
            "The Intel request keeps the installed color-only window active");
      click(items.at(ImHashStr("##value", 0, ImHashStr(runtime::kSetIndependentFg.key, 0, window->ID))));
      check(wait_for_fg_disk(0u, &fg_panel::Settings::enabled) && !runtime::RequestedIndependentFgEnabled(),
            "The FG switch can disable the pending engine");
      click(items.at(ImHashStr("##value", 0, ImHashStr(runtime::kSetIndependentFg.key, 0, window->ID))));
      check(wait_for_fg_disk(1u, &fg_panel::Settings::enabled)
                && !runtime::kSetSceneFeed.Get() && runtime::RequestedIndependentFgEnabled(),
            "The pending engine can be re-enabled without turning on discovery");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        actual = {.current_output = true, .owner = fg_panel::Owner::NEXUS_XEFG,
                  .availability = fg_panel::Availability::ATTACHED, .installed_engine = fg_panel::Engine::INTEL_XEFG,
                  .enabled = true};
      }
      select_engine(fg_panel::Engine::AMD_FSR);
      const auto fsr_2x = ImHashStr(ui::Tr("2x"), 0, ImHashStr("##fixed_fsr_multiplier", 0, window->ID));
      check(shows(restart_line) && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_XEFG))),
            "selecting AMD keeps the actual Intel owner and the restart warning");
      check(items.contains(fsr_pacing_id) && !shows(ui::Tr("XeSS-FG display queue priority"))
                && !shows(ui::Tr("NVIDIA VFG model")),
            "selecting AMD displays its pacing controls and removes the Intel and VFG settings");
      check(items.contains(fsr_2x) && items.at(fsr_2x).disabled
                && !items.contains(ImHashStr(ui::Tr("3x"), 0, ImHashStr("##fixed_fsr_multiplier", 0, window->ID))),
            "the AMD multiplier has a single read-only 2x choice");
      select_engine(fg_panel::Engine::INTEL_XEFG);
      check(!shows(restart_line) && shows(ui::Tr("XeSS-FG display queue priority")) && !items.contains(fsr_pacing_id),
            "AMD to Intel restores its controls and clears the restart warning on the Intel window");
      select_engine(fg_panel::Engine::NVIDIA_VFG);
      check(shows(restart_line) && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_XEFG)))
                && shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING)))
                && shows(ui::Tr("NVIDIA VFG model")) && !shows(ui::Tr("XeSS-FG display queue priority"))
                && runtime::kSetIndependentVfgMultiplier.Get() == 4.f && runtime::kSetIndependentVfgModel.Get() == 2.f,
            "Intel to VFG restores its saved multiplier and model while Intel still owns the output");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        actual = loaded_window;
        actual.vfg_loaded_model.reset();
        actual.vfg_loaded_inference_backend.reset();
        actual.vfg_applied_multiplier.reset();
        actual.vfg_failure = fg_panel::VfgFailure::MISSING_RUNTIME;
      }
      settle();
      check(shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::UNAVAILABLE)))
                && shows(ui::Tr(fg_panel::VfgFailureLabel(fg_panel::VfgFailure::MISSING_RUNTIME)))
                && shows(setting_line("High", "Unconfirmed")),
            "missing Maxine runtime reports a specific recovery without a loaded model claim");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(stream_key).temporal_fg_ui = loaded_window;
      }
      // The recovered window removes its failure message and shifts the selector.
      fit_settings_page();
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "Dynamic");
      using GoalSource = renodx::addons::dlss5::temporal_backend::dynamic_fg::GoalSource;
      runtime::kSetIndependentFgDynamicTarget.Commit(120.f);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        using namespace renodx::addons::dlss5::temporal_backend;
        actual.vfg_applied_multiplier.reset();
        actual.vfg_dynamic = VfgDynamicStatusDxgi{
            .desired = 2, .maximum = 4, .target_fps = 120, .driver_limit = 100, .goal = 100., .target = 120.,
            .target_source = static_cast<uint32_t>(GoalSource::CUSTOM), .last_confirmed = 3, .group_accepted_mask = 1,
            .delivery = VfgDynamicDeliveryState::BASE_ONLY, .preparation = WindowResult::READY};
        actual.generated_submitted = actual.generation_scheduled = actual.first_color_read_submitted = false;
      }
      fit_settings_page();
      const auto vfg_target_limit = ImHashStr("##value", 0,
          ImHashStr(runtime::kSetIndependentVfgTargetLimit.key, 0, window->ID));
      check(!items.contains(ImHashStr("##independent_fg_output_fps", 0, window->ID)) && items.contains(vfg_target_limit)
                && runtime::kSetIndependentVfgTargetLimit.Get() == 0.f,
            "VFG Auto replaces the second FPS box with its own default-off Nexus link");
      check(shows(ui::Tr("For NVIDIA VFG, turn off in-game VSync. To limit FPS in Nexus, use the target cap switch below "
                         "instead of your graphics driver or RTSS."))
                && shows(ui::Tr("Use target as Nexus cap")) && !shows(ui::Tr("FG output FPS limit")),
            "dynamic Nexus pacing points to the visible target cap switch, not the old FPS input");
      const auto external_limit = std::string(ui::Tr("External output limit")) + ": 100 FPS";
      check(shows(ui::Tr("Base frames only")) && shows(ui::Tr("No interpolated frame was submitted."))
                && shows(std::string(ui::Tr("Effective target FPS")) + ": 100.0 FPS")
                && shows(std::string(ui::Tr("Requested")) + ": " + ui::Tr("2x"))
                && shows(std::string(ui::Tr("Last confirmed multiplier")) + ": " + ui::Tr("3x"))
                && shows(external_limit) && runtime::kSetIndependentFgDynamicTarget.Get() == 120.f
                && !shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING))),
            "a confirmed external limit caps the effective target without changing the entered target or pretending to warm up");
      // Alternate real group feedback while a nonzero external limit is active.
      // Keep the failure and base-only evidence; only its layout must stop moving.
      {
        const float limit_y = find("open_driver_settings").rect.Min.y;
        const float details_y = find("open_fg_diagnostics").rect.Min.y;
        for (int phase = 0; phase < 6; ++phase) {
          const bool confirmed = phase % 2 == 0;
          {
            using namespace renodx::addons::dlss5::temporal_backend;
            renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
            auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
            auto& real = *actual.vfg_dynamic;
            real.desired = 2;
            real.applied = confirmed ? 2u : 0u;
            real.last_confirmed = 3;
            real.group_accepted_mask = confirmed ? 3u : 1u;
            real.accepted_fps = confirmed ? 100. : 0.;
            real.delivery = confirmed ? VfgDynamicDeliveryState::CONFIRMED : VfgDynamicDeliveryState::BASE_ONLY;
            actual.vfg_applied_multiplier = confirmed ? std::optional<uint32_t>{2u} : std::nullopt;
            actual.generated_submitted = actual.generation_scheduled = actual.first_color_read_submitted = confirmed;
          }
          settle();
          check(std::abs(find("open_driver_settings").rect.Min.y - limit_y) < 1.f
                    && std::abs(find("open_fg_diagnostics").rect.Min.y - details_y) < 1.f,
                "dynamic VFG Nexus keeps settings fixed while delivery evidence changes");
          check(shows(ui::Tr("Base frames only")) == !confirmed,
                "dynamic VFG Nexus preserves the actual base-only status");
        }
      }
      {
        using namespace renodx::addons::dlss5::temporal_backend;
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& real = *runtime::present_streams.at(stream_key).temporal_fg_ui.vfg_dynamic;
        real.delivery = VfgDynamicDeliveryState::UNAVAILABLE;
        real.preparation = WindowResult::FAILED;
        real.allocation_refused = true;
      }
      fit_settings_page();
      check(shows(ui::Tr("Could not allocate frames for this multiplier."))
                && shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::UNAVAILABLE))),
            "a real multiplier allocation refusal has its own explanation even with the engine attached");
      runtime::kSetIndependentFgDynamicTarget.Commit(0.f);
      fit_settings_page();
      check(shows(ui::Tr("Auto")) && !shows(std::string(ui::Tr("Auto")) + ": 120.0 FPS"),
            "a previous custom target does not appear as an Auto result");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        using namespace renodx::addons::dlss5::temporal_backend;
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        auto& dynamic = *actual.vfg_dynamic;
        dynamic.generation = 7;
        actual.vfg_applied_multiplier = 2;
        actual.generated_submitted = true;
        check(!fg_panel::AcceptedVfgDiagnostic(actual, WindowResult::WARMING),
              "a prior generated count does not override the dynamic writer's current refused state");
        dynamic.delivery = VfgDynamicDeliveryState::CONFIRMED;
        check(fg_panel::AcceptedVfgDiagnostic(actual, WindowResult::WARMING)
                  == fg_panel::ProgressLabel(fg_panel::Progress::SUBMITTED)
                  && !fg_panel::AcceptedVfgDiagnostic(actual, WindowResult::DISABLED)
                  && !fg_panel::AcceptedVfgDiagnostic(actual, WindowResult::FAILED),
              "accepted VFG output outranks application warmup without overriding off or failure");
        auto warming = actual;
        warming.generated_submitted = false;
        check(!fg_panel::AcceptedVfgDiagnostic(warming, WindowResult::WARMING),
              "no generated submission is inferred from VFG's requested or installed multiplier");
        dynamic.applied = dynamic.last_confirmed = 2;
        dynamic.group_accepted_mask = 3;
        dynamic.delivery = VfgDynamicDeliveryState::CONFIRMED;
        dynamic.allocation_refused = false;
        dynamic.preparation = WindowResult::READY;
        dynamic.target_fps = 0;
        dynamic.target = 100.;
        dynamic.target_source = static_cast<uint32_t>(GoalSource::EXTERNAL_LIMIT);
      }
      fit_settings_page();
      check(current_pacing_is(window, ui::Tr("Unconfirmed")),
            "a dynamic 2x pair does not confirm the VFG pacing provider on its own");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        using renodx::addons::dlss5::temporal_backend::PacingOwner;
        auto& stream = runtime::present_streams.at(stream_key);
        stream.temporal_vfg_pacing = {.generation = stream.temporal_fg_ui.vfg_dynamic->generation, .owner = PacingOwner::NEXUS};
      }
      fit_settings_page();
      check(current_pacing_is(window, ui::Tr("Nexus pacing")),
            "dynamic VFG shows 2x Nexus pacing after same-generation owner feedback");
      click(items.at(vfg_target_limit));
      fit_settings_page();
      check(runtime::kSetIndependentVfgTargetLimit.Get() == 1.f
                && shows(ui::Tr("External driver limit active. No linked Nexus limit was added.")),
            "linked Auto with a confirmed external limiter explains that no second cap is added");
      check(shows(std::string(ui::Tr("Auto")) + ": 100.0 FPS · " + ui::Tr("External output limit")) && shows(external_limit),
            "Auto names the confirmed external limit when it selects the target");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& dynamic = *runtime::present_streams.at(stream_key).temporal_fg_ui.vfg_dynamic;
        dynamic.driver_limit = 0;
        dynamic.driver_limit_configured = true;
      }
      fit_settings_page();
      check(shows(ui::Tr("A driver FPS limit is configured. Nexus has not added a linked limit."))
                && !shows(ui::Tr("External driver limit active. No linked Nexus limit was added.")),
            "a driver profile setting blocks linkage without showing a physically confirmed limiter");
      interaction = "production VFG controls, confirmed 2x and distinct B-only state, engine switching and isolated INI; synthetic DX12 receipts";
    } else if (fg_motion_snapshot) {
      using Size = renodx::addons::dlss5::temporal_backend::NvofAnalysisSize;
      const auto& estimator = runtime::kSetMotionEstimator;
      const auto& discovery = runtime::kSetSceneFeed;
      const auto previous_source = discovery.Get();
      const auto saved_source = runtime::ReadPresentRestoreRaw(discovery.key);
      discovery.Store(discovery.fallback);
      check(WritePrivateProfileStringA(runtime::kConfigSection, discovery.key, nullptr, ".\\ReShade.ini")
                && !runtime::ReadPresentRestoreRaw(discovery.key),
            "the synthetic game starts with no source override");
      reveal_motion_controls();
      const auto scene_toggle = setting_value_id(settings, discovery);
      check(discovery.Get() == 1.f && items.contains(scene_toggle), "Scene Feed defaults on");
      click(items.at(scene_toggle));
      check(discovery.Get() == 0.f && runtime::ReadPresentRestoreRaw(discovery.key) == "0"
                && runtime::TemporalGuideEstimationEnabled() && shows_temporal_text(ui::Tr("Motion estimator")),
            "Scene Feed can be disabled without hiding or disabling optical flow");
      const auto legacy = runtime::ReadPresentRestoreRaw("NRPresentGuides");
      check(WritePrivateProfileStringA(runtime::kConfigSection, "NRPresentGuides", "2", ".\\ReShade.ini")
                && runtime::ReadPresentRestoreRaw("NRPresentGuides") == "2",
            "seed an existing game with an explicit legacy value");
      const auto legacy_writes = legacy_guide_writes.load();
      const auto route = runtime::ReadFgRouteRaw();
      auto expected = profile::Snapshot();
      expected[discovery.key] = true;
      click(items.at(scene_toggle));
      check(discovery.Get() == 1.f && runtime::TemporalGuideEstimationEnabled()
                && runtime::ReadPresentRestoreRaw(discovery.key) == "1"
                && runtime::ReadPresentRestoreRaw("NRPresentGuides") == "2" && legacy_guide_writes.load() == legacy_writes
                && profile::Snapshot() == expected && runtime::ReadFgRouteRaw() == route,
            "restoring Scene Feed changes only that profile field and preserves legacy guide data and the FG route");
      check(WritePrivateProfileStringA(runtime::kConfigSection, "NRPresentGuides", legacy ? legacy->c_str() : nullptr,
                                       ".\\ReShade.ini") != FALSE, "restore legacy data in the synthetic game");
      discovery.Store(previous_source);
      check(WritePrivateProfileStringA(runtime::kConfigSection, discovery.key,
                                       saved_source ? saved_source->c_str() : nullptr, ".\\ReShade.ini") != FALSE,
            "restore the synthetic game's source preference");
      const auto expect_estimator = [&](uint32_t stored, const char* active_key) {
        check(estimator.Get() == static_cast<float>(stored)
                  && runtime::ReadPresentRestoreRaw(estimator.key) == std::to_string(stored) && shows_temporal_text(ui::Tr(active_key)),
              "the clicked motion estimator saves its existing numeric value and exposes its own controls");
      };
      check(std::string_view(ui::Tr("NVIDIA Optical Flow")) == (scenario.language == 14 ? "NVIDIA光流" : "NVIDIA Optical Flow")
                && std::string_view(ui::Tr("AMD FidelityFX")) == (scenario.language == 14 ? "AMD光流" : "AMD FidelityFX"),
            "the production motion choices keep their English names and use the exact Simplified Chinese names");
      fit_settings_page();
      choose_setting(settings, estimator, "NVIDIA Optical Flow", "AMD FidelityFX");
      expect_estimator(1, "NVOF preset");
      choose_setting(settings, estimator, "AMD FidelityFX");
      expect_estimator(0, "AMD analysis detail");
      choose_setting(settings, estimator, "NVIDIA Optical Flow");
      expect_estimator(1, "NVOF preset");
      const auto check_motion_label = [&](const char* english, const char* chinese) -> const TextItem& {
        const char* expected = (scenario.language == 14 ? chinese : english);
        const auto row = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == settings && text.text == expected;
        });
        check(row != rendered_text.end() && settings->InnerClipRect.Contains(row->rect), expected);
        return *row;
      };
      const auto choose_nvof_size = [&](const char* label) {
        choose_setting(settings, runtime::kSetNvofAnalysisSize, label);
        settle();
        fit_settings_page();
      };
      check(std::ranges::none_of(items, [](const auto& item) { return item.second.label == "##nvof_input_width"; }),
            "the compatible mode does not show an inactive fixed width");
      choose_nvof_size("Custom source scale");
      check_motion_label("NVOF source scale", "NVIDIA光流源画面比例");
      const auto* window = find("##nvof_output_grid").window;
      const auto scope = ImHashStr(runtime::kSetNvofSourcePercent.key, 0, window->ID);
      const auto slider_id = ImHashStr("##value", 0, scope);
      check(runtime::kSetNvofAnalysisSize.Get() == static_cast<float>(Size::SOURCE_SCALE)
                && items.contains(slider_id),
            "the actual source-scale choice creates its slider instead of fixed width");
      for (int attempt = 0; attempt < 4; ++attempt) {
        const auto& slider = items.at(slider_id);
        const float y = slider.rect.GetCenter().y;
        if (y >= window->InnerClipRect.Min.y + 1.f && y < window->InnerClipRect.Max.y - 1.f) break;
        ImGui::SetScrollY(slider.window, slider.window->Scroll.y + y - window->InnerClipRect.GetCenter().y);
        frame();
        frame();
      }
      const auto track = items.at(slider_id).rect;
      const float previous_scale = runtime::kSetNvofSourcePercent.Get();
      const auto previous_raw_scale = runtime::ReadPresentRestoreRaw(runtime::kSetNvofSourcePercent.key);
      io.AddMousePosEvent(track.GetCenter().x, track.GetCenter().y);
      frame();
      io.AddMouseButtonEvent(0, true);
      frame();
      io.AddMousePosEvent(track.Max.x - 7.f, track.GetCenter().y);
      frame();
      check(runtime::deferred_slider_edit.setting == &runtime::kSetNvofSourcePercent
                && runtime::deferred_slider_edit.preview > previous_scale
                && runtime::kSetNvofSourcePercent.Get() == previous_scale
                && runtime::ReadPresentRestoreRaw(runtime::kSetNvofSourcePercent.key) == previous_raw_scale,
            "the real drag changes the preview without changing live or persistent configuration");
      io.AddMouseButtonEvent(0, false);
      settle();
      check(runtime::kSetNvofSourcePercent.Get() > previous_scale
                && runtime::ReadPresentRestoreRaw(runtime::kSetNvofSourcePercent.key) != previous_raw_scale,
            "the actual drag release commits the new source scale");
      choose_nvof_size("Fixed width");
      check(runtime::kSetNvofAnalysisSize.Get() == static_cast<float>(Size::FIXED_WIDTH),
            "the actual fixed-size choice enables its integer setting");
      click(find("##nvof_input_width"));
      io.AddKeyEvent(ImGuiMod_Ctrl, true);
      io.AddKeyEvent(ImGuiKey_A, true);
      frame();
      io.AddKeyEvent(ImGuiKey_A, false);
      io.AddKeyEvent(ImGuiMod_Ctrl, false);
      io.AddInputCharactersUTF8("1120");
      frame();
      check(runtime::kSetNvofInputWidth.Get() == 960.f, "typing in the actual NVOF control waits for Enter");
      io.AddKeyEvent(ImGuiKey_Enter, true);
      frame();
      io.AddKeyEvent(ImGuiKey_Enter, false);
      settle();
      uint32_t width = 0;
      check(reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetNvofInputWidth.key, width)
                && width == 1120u && runtime::kSetNvofInputWidth.Get() == 1120.f,
            "the actual NVOF width control accepts an integer with Enter and persists it");
      check_motion_label("NVOF input width", "NVIDIA光流分析宽度");
      if (scenario.language == 14) {
        choose_nvof_size("Custom source scale");
        check_motion_label("NVOF source scale", "NVIDIA光流源画面比例");
      }
      const auto& estimator_label = check_motion_label("Motion estimator", "运动估算器");
      check(std::ranges::none_of(rendered_text, [](const auto& row) {
        return row.text == "Depth estimator" || row.text == "深度估算器"
            || row.text == "DA2 input resolution" || row.text == "DA2 推理分辨率";
      }), "the quality page omits the retired depth estimator controls");
      check_motion_label("NVOF preset", "NVIDIA光流档位");
      check_motion_label("NVOF analysis size", "NVIDIA光流分析尺寸");
      check_motion_label("NVOF output grid", "NVIDIA光流输出网格");
      check_motion_label("NVOF active grid", "NVIDIA光流当前输出网格");
      const auto& hints_label = check_motion_label("NVOF temporal hints", "NVIDIA光流时序提示");
      const auto hints_scope = ImHashStr(runtime::kSetNvofTemporalHints.key, 0, settings->ID);
      const auto& hints = items.at(ImHashStr("##value", 0, hints_scope));
      motion_bounds = ImRect(ImVec2(settings->InnerClipRect.Min.x, estimator_label.rect.Min.y),
                            ImVec2(settings->InnerClipRect.Max.x, (std::max)(hints_label.rect.Max.y, hints.rect.Max.y)));
      interaction = "production Quality motion controls, actual estimator and size selection, isolated INI readback; "
                    "synthetic NVOF active grid";
    } else if (amd_flow_snapshot) {
      namespace temporal = renodx::addons::dlss5::temporal_backend;
      using Refinement = temporal::AmdFlowRefinement;
      using Fallback = temporal::AmdFlowFallback;
      using WriteStatus = temporal::AmdFlowWriteStatus;
      using Completion = temporal::AmdFlowCompletionState;
      reveal_motion_controls();
      choose_setting(settings, runtime::kSetAmdFlowRefinement, "High quality");
      io.AddMousePosEvent(-100.f, -100.f);

      constexpr uint64_t limited_product = 1, pending_product = 2;
      auto module = std::make_shared<temporal::client::Module>();
      module->query_amd_flow_completion = +[](uint64_t product_id, temporal::AmdFlowCompletionDx12*) noexcept {
        return (product_id == pending_product ? Completion::PENDING : Completion::UNAVAILABLE);
      };
      module->query_amd_flow_local_completion = +[](uint64_t product_id, temporal::AmdFlowLocalCompletionV1Dx12* result) noexcept {
        if (product_id == pending_product) return Completion::PENDING;
        if (product_id != limited_product) return Completion::UNAVAILABLE;
        *result = {.completion = {.actual = Refinement::HIGH, .write_status = WriteStatus::WRITTEN},
                   .work = {.requested_taps = 190, .requested_revisits = 29,
                            .local_flags = temporal::AmdFlowLocalWorkDx12::TAPS_LIMIT
                                | temporal::AmdFlowLocalWorkDx12::REVISITS_LIMIT,
                            .admitted_taps = 128, .admitted_revisits = 19, .executed_revisits = 11,
                            .motion_writes = 1, .available = true}};
        return Completion::COMPLETE;
      };
      {
        std::unique_lock lock(temporal::client::modules.mutex);
        saved_amd_flow_module = std::exchange(temporal::client::modules.current, std::move(module));
      }
      const auto stream_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      const auto* size_reason = ui::Tr("Requested analysis grid unavailable");
      const auto text_matches = [&](const auto& text, std::string_view value) {
        return text.window == settings && text.text == value;
      };
      const auto shows_visible_row = [&](std::string_view value) {
        return std::ranges::any_of(rendered_text, [&](const auto& text) {
          return text_matches(text, value) && settings->InnerClipRect.Contains(text.rect);
        });
      };
      const auto check_feedback = [&](temporal::AmdFlowReceiptDx12 receipt, const char* english, const char* chinese) {
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& analysis = runtime::present_streams.at(stream_key).temporal_delivery.amd_analysis;
          receipt.requested = Refinement::HIGH;
          receipt.source_generation = receipt.source_sequence = 1;
          receipt.grid = analysis.grid;
          analysis.refinement = receipt;
        }
        fit_settings_page();
        const char* expected = (scenario.language == 14 ? chinese : english);
        for (const char* key : {"High quality active", "Standard refinement active", "Preparing high quality",
                                "Pending confirmation"}) {
          const auto count = std::ranges::count_if(rendered_text, [&](const auto& text) {
            return text_matches(text, ui::Tr(key));
          });
          check(count == (std::string_view(key) == english ? 1 : 0), "show only the AMD receipt's actual status");
        }
        const auto status = std::ranges::find_if(rendered_text, [&](const auto& text) { return text_matches(text, expected); });
        check(status != rendered_text.end() && settings->InnerClipRect.Contains(status->rect), expected);
        const auto grid = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text_matches(text, ui::Tr("AMD analysis grid"));
        });
        check(grid != rendered_text.end() && settings->InnerClipRect.Contains(grid->rect),
              "the AMD analysis grid remains visible");
        check(std::ranges::none_of(rendered_text, [&](const auto& text) {
          return text_matches(text, "%u × %u (+%u, +%u)") || text_matches(text, size_reason);
        }), "the Quality page keeps crop dimensions and the grid fallback reason out of its status rows");
        for (const char* key : {"Active source area", "Local search limited", "Local contour refinement limited",
                                "Local sampling limited", "Local revisits limited", "Local refinement details unconfirmed"}) {
          check(std::ranges::none_of(rendered_text, [&](const auto& text) { return text_matches(text, ui::Tr(key)); }),
                "the Quality page hides AMD crop details and local limits");
        }
        check(runtime::kSetAmdFlowRefinement.Get() == static_cast<float>(Refinement::HIGH)
                  && runtime::ReadPresentRestoreRaw(runtime::kSetAmdFlowRefinement.key) == "1",
              "AMD receipt changes preserve the selected and saved High quality setting");
        motion_bounds = ImRect(ImVec2(settings->InnerClipRect.Min.x, grid->rect.Min.y),
                              ImVec2(settings->InnerClipRect.Max.x, status->rect.Max.y));
        return status->rect.GetCenter();
      };
      check_feedback({.actual = Refinement::STANDARD, .fallback = Fallback::WORK_BUDGET, .write_status = WriteStatus::WRITTEN},
                     "Standard refinement active", "常规细化已生效");
      check_feedback({.actual = Refinement::STANDARD, .fallback = Fallback::SHADERS_PREPARING,
                      .write_status = WriteStatus::WRITTEN}, "Preparing high quality", "正在准备高质量");
      check_feedback({.actual = Refinement::PENDING, .product_id = pending_product}, "Pending confirmation", "待确认");
      const ImVec2 size_status = check_feedback({.actual = Refinement::HIGH, .fallback = Fallback::ANALYSIS_UNAVAILABLE,
                                               .write_status = WriteStatus::WRITTEN, .product_id = limited_product},
                                              "High quality active", "高质量已生效");
      check(std::ranges::find(tooltip_text, size_reason) == tooltip_text.end(), "the grid fallback tooltip requires hover");
      io.AddMousePosEvent(size_status.x, size_status.y);
      for (int tick = 0; tick < 40; ++tick) frame();
      check(std::ranges::find(tooltip_text, size_reason) != tooltip_text.end(), "hover explains the active AMD grid fallback");
      io.AddMousePosEvent(-100.f, -100.f);

      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(stream_key);
        stream.temporal_fg_motion = {.source = temporal::MotionSourceDx12::AMD_ESTIMATED,
                                     .observed_ns = runtime::SteadyNowNs(),
                                     .configuration = runtime::configuration_generation.load(),
                                     .amd_analysis = stream.temporal_delivery.amd_analysis};
      }
      frame();
      const std::string consumer_row = std::string(ui::Tr("Frame generation")) + ": "
          + ui::Tr("AMD FidelityFX") + " (" + ui::Tr("High quality active") + ")";
      check(shows_visible_row(consumer_row), "the independent FG owner shows its consumed high-quality AMD motion");
      check(std::ranges::none_of(rendered_text, [&](const auto& text) {
        return text_matches(text, ui::Tr("AMD optical flow output")) || text_matches(text, ui::Tr("High quality active"));
      }), "the FG consumer row replaces the standalone AMD output status");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(stream_key).temporal_fg_motion = {};
      }

      runtime::ui_menu_page = static_cast<int>(ui::menu_navigation::Page::DIAGNOSTICS);
      fit_settings_page();
      check(shows_visible_row(size_reason), "Diagnostics lists the AMD analysis grid fallback reason");
      check(shows_visible_row(std::string(ui::Tr("Guide samples reserved / requested")) + ": 128 / 190"),
            "Diagnostics shows reserved and requested guide sample counts");
      check(shows_visible_row(std::string(ui::Tr("Guide revisits executed / requested")) + ": 11 / 29"),
            "Diagnostics shows executed and requested guide revisit counts");
      runtime::ui_menu_page = static_cast<int>(production_page);
      check_feedback({.actual = Refinement::HIGH, .write_status = WriteStatus::WRITTEN, .product_id = limited_product},
                     "High quality active", "高质量已生效");
      interaction = "production Quality page with High quality selected and synthetic AMD motion receipts; "
                    "capture shows the confirmed High quality result of a locally limited receipt";
    } else if (fg_monitor_snapshot) {
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      const auto& inputs = runtime::monitor_snapshot.monitor;
      const auto& summary = inputs.summary;
      const auto base = fixture_rate::Read(fg_runtime->output, runtime::SteadyNowNs());
      check(monitor != nullptr && monitor->Active && !runtime::ui_monitor_was_interactive,
            "the actual F11 monitor draws passively while Home is closed");
      check(base.available && base.source == fixture_rate::Source::PRESENT && std::lround(base.fps) == 45,
            "the F11 fixture has measured application cadence while the independent owner warms up");
      check(inputs.output_rates.accepted_output_owner && !inputs.output_rates.accepted_output_fps.has_value()
                && inputs.output_rates.displayed == 0. && inputs.output_rates.sdk_estimate == 0.,
            "the independent owner has no accepted, displayed or SDK rate sample");
      check(std::string_view(summary.fps_label) == "Submitted FPS" && summary.fps.empty()
                && std::string_view(summary.fps_tip) == "Physically accepted FPS"
                && summary.fg == ui::Tr("Pending confirmation")
                && summary.fg_tip.find(ui::Tr("Waiting for first valid frame")) != std::string::npos,
            "the actual F11 monitor leaves the independent accepted rate pending during warm-up");
      for (const auto& expected : {ui::CompactMetricLabel("FPS"), "—", ui::Tr("Pending"), ui::Tr("Nexus pacing")}) {
        check(std::ranges::any_of(rendered_text, [&](const auto& text) {
          return text.window == monitor && text.text == expected;
        }), "F11 keeps its compact FPS label and marks the unmeasured rate unavailable");
      }
      const auto pacing = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == monitor && text.text == ui::Tr("Nexus pacing");
      });
      check(pacing != rendered_text.end() && std::ranges::any_of(rendered_text, [&](const auto& text) {
        return text.window == monitor && text.text == ui::CompactMetricLabel("FG") && text.rect.Min.y < pacing->rect.Min.y;
      }), "F11 renders the pacing owner below the FG status");
      check(std::ranges::none_of(rendered_text, [&](const auto& text) {
        return text.window == monitor && (text.text == "45" || text.text == "90" || text.text == ui::Tr("Displayed output FPS")
            || text.text == ui::Tr("Game FPS") || text.text == ui::Tr("Motion vectors"));
      }), "F11 keeps application cadence, unmeasured output and menu-only details out of the accepted rate readout");
      interaction = "production passive OnHudOverlay with synthetic 45 FPS application cadence and an Intel "
                    "window with a submitted pacing owner and no accepted or displayed rate sample";
    }
    if (carrier_snapshot) {
      // This fixture draws the production Carrier controls together, outside the settings page child.
      const auto requested = runtime::carrier_queue_limit.load();
      if (carrier_sr_fixture.state == video::State::NOT_ATTACHED) {
        const auto* size_hint = ui::Tr("Waiting for the output. The game image must be smaller in both dimensions.");
        check(shows_temporal_text(ui::Tr("Waiting for first valid frame")) && !shows_temporal_text(size_hint),
              "a retired output does not diagnose an unsupported size");
        carrier_sr_fixture = {.state = video::State::UNSUPPORTED, .reason = "no_larger_client_area"};
        frame();
        check(shows_temporal_text(size_hint), "the SR size warning needs an actual size rejection");
        carrier_sr_fixture = {};
        frame();
      } else {
        const auto accepted = carrier_sr_fixture;
        --carrier_sr_fixture.carrier.display_epoch;
        frame();
        check(shows_temporal_text(ui::Tr("Waiting for first valid frame"))
                  && !shows_temporal_text("1920x1080 -> 3840x2160 · NR x1 -> DLSS SR")
                  && !shows_temporal_text(ui::Tr("DLSS SR depth and motion")),
              "a successful base from a previous display epoch cannot supply current dimensions or guides");
        carrier_sr_fixture = accepted;
        frame();
      }
      check((requested == 1 || requested == 2) && shows_temporal_text(ui::Tr("Pending confirmation")),
            "the Carrier queue request is valid but remains pending without a display receipt");
      const auto current = std::string(ui::Tr("Current")) + "  ";
      carrier_panel->observed = requested;
      frame();
      check(!shows_temporal_text(ui::Tr("Pending confirmation")) && !shows_temporal_text(current + "1")
                && !shows_temporal_text(current + "2"),
            "a matching synthetic queue limit clears both pending and mismatch indicators");
      carrier_panel->observed = 3u - requested;
      frame();
      check(!shows_temporal_text(ui::Tr("Pending confirmation"))
                && shows_temporal_text(current + std::to_string(carrier_panel->observed)),
            "a differing queue limit displays the observed value rather than the request");

      const bool show_source = scenario.language == 14;
      for (const bool source : {!show_source, show_source}) {
        const auto name = std::string(ui::Tr(source ? "Game PID" : "Display PID")) + (source ? "  4242" : "  8484");
        click(find("##driver_profile"));
        click(popup_option(name.c_str()));
        const auto& control = ui::driver_settings::state;
        check(control.endpoint == (source ? driver::Endpoint::SOURCE : driver::Endpoint::OUTPUT)
                  && !control.Busy() && !control.write_status && carrier_panel->previews.at("##driver_profile") == name,
              "switching Carrier profiles selects the requested PID without writing driver settings");
        const auto* window = find("##driver_profile").window;
        const auto scope = ImHashStr(source ? "source_profile" : "output_profile", 0, window->ID);
        for (const char* id : {"##driver_vsync", "##driver_fps"}) {
          const auto& item = items.at(ImHashStr(id, 0, scope));
          check(item.disabled == source && window->InnerClipRect.Contains(item.rect),
                "the shared game profile is read-only and the dedicated display controls are editable");
        }
        check(shows_temporal_text(ui::Tr("This profile is read-only. Changes require a dedicated profile for this executable path.")) == source
                  && shows_temporal_text(source ? "0 / 0 / 1 / 0" : "1 / 1 / 0 / 1")
                  && carrier_panel->previews.at("##driver_vsync") == ui::Tr(source ? "Force off" : "Force on")
                  && carrier_panel->previews.at("##driver_fps") == (source ? ui::Tr("Off") : "116 FPS (120 Hz)"),
              "the Carrier selector changes the displayed VRR policy, V-Sync and cap together");
      }
      using namespace renodx::addons::dlss5::bridge;
      auto& tuning = carrier_panel->tuning;
      const auto edit_source = [&](SourceTuningField field, const char* value_text, uint32_t value, bool succeed) {
        const auto before = tuning.Read().Get(field);
        const auto* window = find("##driver_profile").window;
        const auto id = ImHashStr("##source_tuning_value", 0, ImHashStr(SourceTuningKey(field), 0, window->ID));
        click(items.at(id));
        click(popup_option(value_text));
        frame();
        const auto proposed = tuning.Read().Get(field);
        check(proposed.requested == value && proposed.saved == before.saved && proposed.active == before.active
                  && items.at(id).disabled,
              "source tuning waits for the producer before acknowledging a config edit");
        tuning.Receive([&](SourceTuningField key, uint32_t requested_value) {
          check(key == field && requested_value == value, "source tuning sends the requested key and value");
          return succeed;
        });
        frame();
        const auto after = tuning.Read().Get(field);
        check(after.requested == SOURCE_TUNING_NO_REQUEST && after.active == before.active
                  && after.saved == (succeed ? value : before.saved) && (after.failed == 0) == succeed
                  && !items.at(id).disabled,
              "source tuning distinguishes saved settings and current launch and allows retry");
      };
      edit_source(SourceTuningField::DEPTH_DX10, ui::Tr("FP32"), 2, false);
      check(shows_temporal_text(ui::Tr("Could not save game settings.")), "the source save error is visible");
      edit_source(SourceTuningField::DEPTH_DX10, ui::Tr("FP32"), 2, true);
      edit_source(SourceTuningField::PRESERVE_SIZE, ui::Tr("On"), 1, true);
      edit_source(SourceTuningField::MAX_FRAME_LATENCY, "1", 1, true);
      edit_source(SourceTuningField::SYNC_INTERVAL, ui::Tr("Off"), 0, true);
      if (show_source) carrier_panel->observed = 0;
      io.AddMousePosEvent(-100.f, -100.f);
      settle();
      panel_height = std::ceil(snapshot_regions.at("carrier_controls").Max.y + font_size);
      io.DisplaySize.y = panel_height;
      settle();
      interaction = "Production Carrier queue, source settings and driver profile controls with synthetic source saves and PID profiles";
    }
    if (draw_scene_report) {
      if (rules_snapshot) {
        const auto disclosure = find("scene_feed_rules");
        if (!(disclosure.status & ImGuiItemStatusFlags_Opened)) {
          click(disclosure);
        }
        interaction = "expand production Scene Feed rules with a synthetic missing motion signal and NR fallback";
      } else {
        auto& editor = report_ui::editor;
        const renodx::addons::dlss5::report::Redaction privacy{.user = "DemoPlayer"};
        editor.preview = report_ui::submission::Serialize(editor.report, privacy);
        check(!editor.preview.empty(), "the synthetic editor has a reviewable report");
        settle();
        click(find(ui::Tr("Include GPU and driver")));
        check(!editor.report.include_hardware && editor.preview.empty() && !find("community_preview").disabled,
              "editing the real hardware checkbox invalidates the previous review");
        // Generate the exact reviewed bytes without dispatching a collection or export job.
        editor.preview = report_ui::submission::Serialize(editor.report, privacy);
        check(editor.preview.find("<user>") != std::string::npos && editor.preview.find("DemoPlayer") == std::string::npos
                  && editor.preview.find("Sample GPU") == std::string::npos && editor.preview.find("sample-motion") == std::string::npos,
              "preview redacts the synthetic alias and omits deselected hardware and local rules");
        editor.fallback = report_ui::submission::BuildDraft(editor.report, privacy, editor.preview).fallback;
        interaction = "edit the real hardware checkbox and preview a fixed redacted report in memory";
      }
      io.AddMousePosEvent(-100.f, -100.f);
      settle();
      panel_height = std::ceil(snapshot_regions.at("scene_report").Max.y + font_size);
      io.DisplaySize.y = panel_height;
      settle();
    }
    if (updates_snapshot) {
      interaction = "production update panel; synthetic update state without network or file actions";
      for (const char* id : {"update_check", "update_choose_directory", "update_open_directory"}) {
        check(find(id).disabled == update_evidence.busy, "update action interlock disagrees with snapshot task state");
      }
      check(!find(ui::Tr(ui::text::kUpdateAutoCheck)).disabled,
            "automatic checks remain independently configurable during a task");
      check(!find(ui::Tr("Update database automatically")).disabled
                && !find(ui::Tr("Update notifications")).disabled
                && !find("database_update_check").disabled,
            "a plugin task does not interlock database updates or either independent preference");
      const auto shows = [&](std::string_view text) {
        return std::ranges::any_of(rendered_text, [&](const auto& item) { return item.text.find(text) != std::string::npos; });
      };
      const char* status = ui::text::kUpdateAvailable;
      if (scenario.action == "updates-checking") {
        status = ui::text::kUpdateChecking;
      } else if (scenario.action == "updates-error") {
        status = ui::text::kUpdateCheckFailed;
        check(shows(ui::Tr(ui::text::kUpdateErrorNetwork)), "check failure draws the error category");
      } else if (scenario.action == "updates-complete") {
        status = ui::text::kUpdateComplete;
        check(shows("C:\\Downloads\\NR Nexus") && shows("C:\\Next Download") && shows("C:\\Example Game\\Addons")
                  && shows(update_evidence.release->asset->name) && shows(ui::Tr(ui::text::kUpdateInstallSteps)),
              "completion shows the finished ZIP, its directory, the next destination, the installed directory and replacement steps");
      }
      if (scenario.action == "updates-current-highlights") {
        status = ui::text::kUpdateLatest;
        const auto* update_window = find("update_check").window;
        const auto id = ImHashStr("installed_highlights", 0, ImHashStr("nr_updates", 0, update_window->ID));
        check(items.contains(id), "current installed highlights can be reviewed without a network request");
        // A full snapshot may already have expanded the fold; open only if needed.
        const char* first = scenario.language == 14 ? "合成第一项速览。" : "Synthetic first highlight.";
        if (!shows(first)) click(items.at(id));
        check(shows(first) && find("update_history").id != 0,
              "the offline installed notes and release history are both present");
        check(std::ranges::none_of(items, [](const auto& entry) {
          return entry.second.label.find("update_download") != std::string::npos;
        }) && !shows("2026-11-26T10:42:50Z"),
              "same installed release never duplicates downloadable remote details");
      } else if (update_evidence.release != nullptr) {
        check(find("update_download").disabled == update_evidence.busy
                  && find("update_release_page").disabled == update_evidence.busy
                  && shows("2026-11-26T10:42:50Z"),
              "release information and explicit actions agree with the snapshot");
      }
      if (scenario.action == "updates-available-highlights") {
        const char* first = scenario.language == 14 ? "合成第一项速览。" : "Synthetic first highlight.";
        check(shows(first) && find("update_history").id != 0,
              "new official update defaults to the concise localized summary");
        const auto* update_window = find("update_check").window;
        const auto id = ImHashStr("update_full_notes", 0, ImHashStr("nr_updates", 0, update_window->ID));
        check(items.contains(id), "complete existing release notes remain available on request");
      }
      if (scenario.action == "updates-downloading") {
        std::string label = ui::Tr(ui::text::kUpdateDownloading);
        label.replace(label.find("%s"), 2, update_evidence.release->version);
        check(shows(label), "download progress names the official version");
      }
      check(shows(ui::Tr(status)), "update snapshot displays its intended status");
    }
    if (edit_reuse_snapshot) {
      interaction = "real x2 request switch; no NR or FG execution";
    }
    if (resolution_confirmation) {
      const auto unchanged = profile::Snapshot();
      const auto epoch = runtime::profile_commit_epoch.load();
      if (scenario.page == 0) open_resolution_choices();
      click(find(scenario.page == 0 ? "nr_resolution_quality" : "2"));
      settle();
      check(runtime::resolution_edit::pending && runtime::resolution_edit::confirmation_required,
            "real resolution / pass-count click opens one inheritance confirmation");
      check(profile::Snapshot() == unchanged && runtime::profile_commit_epoch.load() == epoch,
            "opening resolution confirmation leaves the complete configuration unchanged");
      check(!find("confirm_resolution_change").disabled && !find("cancel_resolution_change").disabled,
            "resolution confirmation exposes enabled explicit repair and cancel actions");
      interaction = "real blocked-candidate click and cancellable complete-configuration preview; synthetic FG On, no GPU execution";
    }
    if (round_seven) {
      const auto configuration = profile::Snapshot();
      const auto epoch = runtime::profile_commit_epoch.load();
      settle();
      check(profile::Snapshot() == configuration && runtime::profile_commit_epoch.load() == epoch,
            "r7 production snapshots do not commit configuration while drawing");
      if (motion_snapshot) {
        const auto motion_control = [&](const char* label) {
          const std::string translated = ui::Tr(label);
          for (const auto& text : rendered_text) {
            const bool matches = text.text == translated
                || (text.text.ends_with("...")
                    && std::string_view(translated).starts_with(std::string_view(text.text).substr(0, text.text.size() - 3)));
            if (!matches) continue;
            for (const auto& [id, item] : items) {
              if (item.label == "##value" && item.window == text.window
                  && std::abs(item.rect.GetCenter().y - text.rect.GetCenter().y) < 5.f) return item;
            }
          }
          throw std::runtime_error(std::string("motion control missing: ") + label);
        };
        const auto check_motion_parameters = [&](bool visible) {
          for (const char* label : {"Motion fade start", "Motion fade end"}) {
            const std::string translated = ui::Tr(label);
            check(std::ranges::any_of(rendered_text, [&](const auto& text) { return text.text == translated; }) == visible,
                  "motion parameters are visible only while motion attenuation is enabled");
          }
        };
        check_motion_parameters(true);
        click(motion_control("Motion attenuation"));
        check(!runtime::control_mask_motion_enabled.load(), "motion attenuation switch disables the global setting");
        check_motion_parameters(false);
        click(motion_control("Motion attenuation"));
        check(runtime::control_mask_motion_enabled.load(), "motion attenuation switch enables the global setting");
        check_motion_parameters(true);
        click(motion_control("Motion fade end"));
        check(runtime::control_mask_motion_end.load() != 16.f, "motion fade end slider updates its setting");
        auto start_slider = motion_control("Motion fade start");
        start_slider.rect.Max.x = start_slider.rect.GetCenter().x;
        click(start_slider);
        check(runtime::control_mask_motion_start.load() != 2.f, "motion fade start slider updates its setting");
        const float edited_start = runtime::control_mask_motion_start.load();
        const float edited_end = runtime::control_mask_motion_end.load();
        click(motion_control("Motion attenuation"));
        check(!runtime::control_mask_motion_enabled.load(), "motion attenuation switch disables the global setting");
        check_motion_parameters(false);
        click(motion_control("Motion attenuation"));
        check(runtime::control_mask_motion_enabled.load(), "motion attenuation can be enabled again for capture");
        check_motion_parameters(true);
        check(runtime::control_mask_motion_start.load() == edited_start
                  && runtime::control_mask_motion_end.load() == edited_end,
              "hiding motion parameters preserves their edited values");
        interaction = "real motion switch and slider edits; motion enabled for capture";
      }
      if (scenario.action == "r7-common") interaction = "production default folds; always-open common quality controls";
      if (sr_snapshot || video_sr_snapshot) {
        check(runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::UPSCALING)
                  && std::ranges::none_of(items, [](const auto& entry) {
                    return entry.second.label.ends_with("###chain_pass");
                  }), "Upscaling shows SR/VSR without an NR Pass editor");
      } else if (hdr_snapshot || scene_general) {
        check(runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::GENERAL)
                  && std::ranges::none_of(items, [](const auto& entry) {
                    return entry.second.label.ends_with("###chain_pass");
                  }), "General shows the requested control group without an NR Pass editor");
        if (scene_general) {
          check(find("update_check").id != 0 && find("database_update_check").id != 0,
                "the actual expanded General page owns both independent update actions");
        }
      } else if (scenario.page == 0) {
        for (const char* group : {"Core quality", "Processing & compatibility", "Appearance & result"}) {
          check(std::ranges::any_of(rendered_text, [&](const auto& text) { return text.text == ui::Tr(group); }),
                "r7 quality keeps all three lightweight groups visible");
        }
      } else {
        unsigned nodes = 0;
        for (const auto& [id, item] : items) {
          if (item.label.ends_with("###chain_pass")) ++nodes;
        }
        check(nodes == scenario.passes && runtime::ui_selected_pass == scenario.selected_pass,
              "r7 chain shows the registered count and selected production editor");
        if (scenario.action == "r7-results") {
          check(!runtime::pass_look_result[scenario.selected_pass - 1].follow.load()
                    && find(ui::Tr(ui::text::kResultTemporal)).id != 0,
                "r7 result snapshot exposes independent result and temporal controls");
        }
      }
    }
    const ui::StatusCard* diagnostic = nullptr;
    const ui::StatusCard card{
        .tone = (scenario.action == "diagnostics-error" ? ui::CardTone::kBad
                 : scenario.action == "diagnostics-warning" ? ui::CardTone::kWarn : ui::CardTone::kGood),
        .title = "Synthetic diagnostic fixture",
        .body = "Deterministic test state; not a game measurement or runtime failure.",
        .fix = {"Synthetic repair instruction"}, .fix_count = 1};
    ui::StatusCard phase_a_card;
    if (scenario.action.starts_with("a-stage-")) {
      const bool returning = scenario.action.starts_with("a-stage-return-");
      if (returning) {
        runtime::hook_point = runtime::kHookPresent;
        runtime::pass_stage[0] = 3u;
        frame();
      }
      const auto original = profile::Snapshot();
      const char* target = (scenario.action == "a-stage-reentry" ? "2"
          : scenario.action == "a-stage-return-render" ? "Before SR"
          : scenario.action == "a-stage-direct" || scenario.action == "a-stage-return-upscaled" ? "After SR" : "Present");
      const auto window = menu_settings_window()->ID;
      const auto group = scenario.action == "a-stage-reentry" ? ImHashStr("##passes", 0, window)
          : ImHashStr("##stage_value", 0, ImHashStr(runtime::kSetHookPoint.key, 0, window));
      const bool dropdown = items.contains(group);
      if (dropdown) click(items.at(group));
      const auto option = dropdown ? popup_option(target) : items.at(ImHashStr(ui::Tr(target), 0, group));
      check(!option.disabled, "stage preview must be reachable through the real control");
      click(option);
      if (scenario.action == "a-stage-direct") {
        auto expected = original;
        expected["NRHookPoint"] = 0u;
        check(!runtime::stage_edit::pending && profile::Snapshot() == expected,
              "real Stage selection directly commits only the chosen pass when no collateral stage changes");
        check(!ImGui::IsPopupOpen("###nr_stage_change", ImGuiPopupFlags_AnyPopupId),
              "direct stage edit does not open a confirmation modal");
      } else {
        check(runtime::stage_edit::pending && profile::Snapshot() == original, "stage selection opens preview without mutation");
        check(!find("cancel_stage_change").disabled && !find("confirm_stage_change").disabled, "stage preview provides cancel and confirm");
        if (scenario.action == "a-stage-reentry") {
          check(runtime::stage_edit::changes == Json{{"NRPasses", 2u}, {"NRPass2Stage", 3u}},
                "pass reentry preview contains count and the saved dormant Upscaled stage repair");
        }
        if (scenario.action == "a-stage-cancel") {
          click(find("cancel_stage_change"));
          check(!runtime::stage_edit::pending && profile::Snapshot() == original, "real Cancel keeps original configuration");
        } else if (returning) {
          const uint32_t hook = (scenario.action == "a-stage-return-render" ? 1u : 0u);
          auto expected = original;
          expected.update({{"NRHookPoint", hook}, {"NRPass2Stage", 2u}});
          click(find("confirm_stage_change"));
          check(!runtime::stage_edit::pending && profile::Snapshot() == expected,
                "real Present pair controls reach and commit Render/Upscaled candidates without altering other fields");
        } else if (scenario.action == "a-stage-confirm") {
          click(find("confirm_stage_change"));
          check(!runtime::stage_edit::pending && runtime::hook_point.load() == 2
                    && runtime::pass_stage[0].load() == 3, "real Confirm publishes the complete candidate chain");
        } else if (scenario.action == "a-stage-escape") {
          io.AddKeyEvent(ImGuiKey_Escape, true);
          frame();
          io.AddKeyEvent(ImGuiKey_Escape, false);
          frame();
          check(!runtime::stage_edit::pending && runtime::stage_edit::changes.empty()
                    && profile::Snapshot() == original, "Escape cancels the staged transaction without publishing settings");
        }
      }
      interaction = "real Stage selection and transaction modal; synthetic configuration only";
    } else if (scenario.action.starts_with("b-hud-") || scenario.action.starts_with("c-hud-")) {
      if (scenario.action == "c-hud-single") { runtime::stack_passes = 1; }
      if (scenario.action == "c-hud-pair") { runtime::stack_passes = 2; }
      const bool edit = scenario.action == "b-hud-edit";
      const bool closing = scenario.action == "b-hud-keep" || scenario.action == "b-hud-menuclose";
      runtime::ui_runtime_monitor_state = {.detailed = scenario.action == "b-hud-detailed",
          .minimal = scenario.action == "b-hud-minimal", .trends = scenario.action == "b-hud-trends"};
      runtime::ui_monitor_edit_requested = edit;
      runtime::ui_monitor_saved_detailed = runtime::ui_runtime_monitor_state.detailed;
      const auto saved_monitor_key = runtime::monitor_hotkey.exchange(VK_F11);
      restore_hotkey_fixture = [saved_monitor_key] { runtime::monitor_hotkey = saved_monitor_key; };
      runtime::monitor_key_edge = {};
      runtime::hud_enabled = false;
      runtime::hud_overlay_open = edit || closing;
      runtime::PollMonitorKey(false, true, edit || closing);
      runtime::PollMonitorKey(false, true, edit || closing);
      runtime::PollMonitorKey(true, true, edit || closing);
      check(runtime::monitor_requested.load(), "F11 opens the independent monitor without opening Home");
      if (closing) {
        const auto flush = runtime::flush_profile_storage;
        runtime::flush_profile_storage = nullptr;
        runtime::monitor_keep_visible = scenario.action == "b-hud-keep";
        runtime::OnReshadeOpenOverlay(nullptr, false, reshade::api::input_source::keyboard);
        runtime::flush_profile_storage = flush;
        check(runtime::monitor_requested.load() == runtime::monitor_keep_visible.load(), "Home close obeys the keep-visible option");
      }
      if (scenario.action == "b-hud-hidden") {
        runtime::PollMonitorKey(false, true, false);
        runtime::PollMonitorKey(true, true, false);
        check(!runtime::monitor_requested.load(), "the next F11 edge hides the monitor");
      }
      independent_hud_fixture = !edit;
      frame(); frame();
      if (runtime::monitor_requested.load()) {
        const auto* window = ImGui::FindWindowByName("###nr_runtime_monitor");
        check(window != nullptr && window->Active, "independent HUD is drawn with Home closed");
        if (!edit) check((window->Flags & ImGuiWindowFlags_NoInputs) == ImGuiWindowFlags_NoInputs,
            "gameplay HUD accepts neither mouse nor keyboard input");
      }
      interaction = "production F11 edge / Home visibility / independent draw; synthetic runtime, no game input or performance claim";
    } else if (scenario.action == "a-f6-on" || scenario.action == "a-f6-off") {
      const bool on = scenario.action == "a-f6-on";
      runtime::enabled = !on;
      runtime::hud_enabled = true;
      runtime::ToggleNrFromHotkey(VK_F6, true);
      check(runtime::enabled.load() == on && runtime::profile_feedback_until_ns.load() > runtime::SteadyNowNs(),
            "F6 operation feedback is immediate without any execution evidence");
      runtime::hud_overlay_open = true;
      hud_fixture = true;
      interaction = "production F6 handler and existing HUD draw; synthetic input, no game focus claim";
    } else if (scenario.action == "a-checking" || scenario.action == "a-active") {
      auto verdict = renodx::addons::dlss5::ComputeNrVerdict(runtime::CollectFunnelInputs());
      verdict.state = renodx::addons::dlss5::NrState::kEngaged;
      ui::CardInputs evidence{.verdict = verdict, .active_features = 1};
      evidence.recent = ui::RecentHealth{.gpu_completed = scenario.action == "a-active"};
      phase_a_card = ui::ComputeStatusCard(evidence);
      diagnostic = &phase_a_card;
      interaction = "synthetic checking / completed GPU evidence card; no measured performance values";
    } else if (synthetic_window) {
      if (scene_summary_window) {
        const auto* body = menu_settings_window();
        const auto present_action = find(ui::Tr(ui::text::kOpenPresentSettings));
        const auto summary = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == body && text.text.starts_with(ui::Tr("Input lost"));
        });
        check(summary != rendered_text.end() && summary->text.find('\n') == std::string::npos
                  && summary->rect.Max.y <= present_action.rect.Min.y + 1.f
                  && summary->rect.Max.x <= body->InnerClipRect.Max.x + 1.f,
              "live Scene Feed value is one actual line within the panel and above the Present action");
        check(window_evidence.scene.find('\n') != std::string::npos,
              "the full per-consumer status remains available for diagnostics");
      }
      if (round_five_monitor) {
        const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
        check(monitor != nullptr && monitor->Active && monitor->ScrollMax.y <= 1.f,
              "round-five synthetic monitor fits selected content after one Fit command");
        check(monitor->DC.CursorMaxPos.x <= monitor->InnerRect.Max.x + 1.f,
              "round-five synthetic monitor has no horizontal overflow");
        if (scenario.action == "r5-monitor-centered") {
          if (!scenario.monitor_minimal) check_summary_alignment(monitor, window_evidence.summary);
          const auto summary = std::ranges::find_if(rendered_text, [](const auto& text) {
            return std::strstr(text.window->Name, "##nr_status_summary") != nullptr;
          });
          check(summary != rendered_text.end(), "the wide status summary is actually rendered");
          check_summary_alignment(summary->window, window_evidence.summary);
        }
        const bool sr_visible = std::ranges::any_of(rendered_text, [&](const auto& text) {
          return text.window == monitor && text.text.find("Synthetic SR 67%") != std::string::npos;
        });
        check(sr_visible == !scenario.monitor_minimal,
              "the detailed SR status is hidden only in Minimal monitor mode");
        if (scenario.monitor_minimal) {
          const auto status_text = [&](std::string_view name) {
            return std::ranges::find_if(rendered_text,[&](const auto& text){
              return text.window==monitor && text.text==name;
            });
          };
          const auto nr=status_text("NR"),sr=status_text("SR"),fg=status_text("FG");
          check(nr!=rendered_text.end()&&sr!=rendered_text.end()&&fg!=rendered_text.end(),
                "minimal monitor renders all three short feature labels");
          check(std::abs(nr->rect.Min.y-sr->rect.Min.y)<=2.f&&std::abs(nr->rect.Min.y-fg->rect.Min.y)<=2.f,
                "the actual NR, SR and FG status labels occupy one row at real monitor widths and DPI");
          check(std::abs((sr->rect.Min.x-nr->rect.Max.x)-(fg->rect.Min.x-sr->rect.Max.x))<=2.f,
                "the three compact feature status items have a consistent space between them");
          const auto& data=window_evidence.instruments;
          std::vector<const TextItem*> labels;
          for (const auto id:ui::instruments::kDefaults) {
            const auto label=std::ranges::find_if(rendered_text,[&](const auto& text){
              return text.window==monitor && text.text==data.Label(id);});
            const auto value=std::ranges::find_if(rendered_text,[&](const auto& text){
              return text.window==monitor && text.text==data.Value(id)
                  && text.rect.Min.y>=fg->rect.Max.y;});
            check(label!=rendered_text.end() && value!=rendered_text.end()
                && label->rect.Max.x<=monitor->InnerRect.Max.x+1.f
                && value->rect.Max.x<=monitor->InnerRect.Max.x+1.f
                && value->rect.Max.y<=monitor->InnerRect.Max.y+1.f,
                "minimal monitor renders all six real labels and typed values within its actual geometry");
            for (const auto* prior:labels) {
              check(prior->rect.Max.x<=label->rect.Min.x+1.f||label->rect.Max.x<=prior->rect.Min.x+1.f
                  ||prior->rect.Max.y<=label->rect.Min.y+1.f||label->rect.Max.y<=prior->rect.Min.y+1.f,
                    "instrument labels do not overlap across the grid");
            }
            labels.push_back(&*label);
          }
          if (scenario.id=="r5-monitor-minimal-wide-en" || scenario.id=="r5-monitor-minimal-compact-zh") {
            check(labels.size()==6 && std::abs(labels[0]->rect.Min.y-labels[1]->rect.Min.y)<=2.f
                && std::abs(labels[0]->rect.Min.y-labels[2]->rect.Min.y)<=2.f
                && labels[3]->rect.Min.y>labels[0]->rect.Max.y
                && std::abs(labels[3]->rect.Min.y-labels[4]->rect.Min.y)<=2.f
                && std::abs(labels[3]->rect.Min.y-labels[5]->rect.Min.y)<=2.f,
                "the ordinary default HUD places FPS/FG/PCL above Low/P99/Power in two rows at native usable widths");
          }
        }
        if (scenario.font_scale > 1.f && scenario.action != "r5-monitor-centered" && !scenario.monitor_minimal) {
          const auto value_visible = [&](std::string_view value) {
            return std::ranges::any_of(rendered_text, [&](const auto& text) {
              return text.window == monitor && text.text == value && text.rect.Min.x >= monitor->InnerRect.Min.x - 1.f
                  && text.rect.Max.x <= monitor->InnerRect.Max.x + 1.f
                  && text.rect.Max.y <= monitor->InnerRect.Max.y + 1.f;
            });
          };
          check(value_visible(scenario.missing_metrics ? "0" : "120")
                    && value_visible(scenario.missing_metrics ? "8.8ms" : "12.4ms")
                    && value_visible(scenario.missing_metrics ? "—" : "70.4ms"),
                "scaled narrow HUD preserves full numeric readings and true missing markers");
          if (scenario.missing_metrics) {
            const auto& theme = ui::CurrentTheme();
            const auto value_color = ImGui::GetColorU32(theme.MetricValueColor());
            const auto missing_color = ImGui::GetColorU32(theme.text_secondary);
            const auto colored = [&](std::string_view value, ImU32 color) {
              return std::ranges::any_of(rendered_text, [&](const auto& text) {
                return text.window == monitor && text.text == value && text.text_color == color;
              });
            };
            check(colored("0", value_color) && colored("8.8ms", value_color) && colored("—", missing_color),
                  "real zero and valid time remain tinted, while missing readings use secondary text");
          } else {
            check(value_visible("100") && value_visible("3×") && value_visible("XeSS-FG")
                      && value_visible("Streamline") && value_visible("40") && value_visible("10.2ms"),
                  "scaled narrow HUD displays every core metric, algorithm and pacing method");
            check_summary_alignment(monitor, window_evidence.summary);
          }
        }
        if (scenario.monitor_minimal && scenario.monitor_opacity == 0.f && synthetic_monitor_standalone) {
          const auto black = ImGui::GetColorU32(ImVec4(0.f, 0.f, 0.f, .94f));
          const auto white = ImGui::GetColorU32(ImVec4(1.f, 1.f, 1.f, .94f));
          check(std::ranges::none_of(monitor->DrawList->VtxBuffer, [&](const auto& vertex) {
                  return vertex.col == black || vertex.col == white;
                }), "transparent minimal capture uses crisp glyphs without additional outline geometry");
        }
        check(synthetic_monitor_state.detailed == scenario.monitor_detailed
                  && synthetic_monitor_state.minimal == scenario.monitor_minimal
                  && synthetic_monitor_state.trends == scenario.monitor_trends
                  && synthetic_monitor_state.background_opacity == scenario.monitor_opacity,
              "synthetic snapshot preserves independent detail, trend and background controls");
        if (scenario.monitor_minimal) {
          check(std::ranges::none_of(rendered_text, [&](const auto& text) {
            return text.window == monitor && (text.text.starts_with(ui::Tr("Observed working size"))
                || text.text.starts_with(ui::Tr("GPU cost")) || text.text == ui::Tr("Execution chain"));
          }), "minimal screenshot contains no execution chain rows");
        }
        if (scenario.monitor_trends) {
          float pass_bottom = 0.f;
          float trend_top = panel_height;
          bool found_pass = false, found_trend = false;
          for (const auto& text : rendered_text) {
            if (text.window != monitor) continue;
            if (text.text.starts_with(ui::Tr("Observed working size"))
                || text.text.starts_with(ui::Tr("GPU cost"))) {
              pass_bottom = (std::max)(pass_bottom, text.rect.Max.y);
              found_pass = true;
            }
          }
          for (const auto& [id, item] : items) {
            if (item.window == monitor
                && (item.label == ui::Tr("FPS") || item.label == ui::Tr("Displayed Frame Time"))) {
              trend_top = (std::min)(trend_top, item.rect.Min.y);
              found_trend = true;
            }
          }
          check(found_trend && (scenario.monitor_minimal ? !found_pass : found_pass && pass_bottom <= trend_top),
                "synthetic capture preserves optional trends and positions them after any pass summary");
        }
        if (scenario.action == "r5-monitor-position") {
          click(find("monitor_position"));
          const auto grid = find("##position_anchor_8");
          check(grid.window != nullptr && (grid.window->Flags & ImGuiWindowFlags_Popup) != 0,
                "monitor placement opens the shared nine-anchor popup");
          const auto trigger = find("monitor_position").rect;
          check(std::abs(grid.window->Pos.x - trigger.Min.x) <= 2.f
                    && std::abs(grid.window->Pos.y - trigger.Max.y) <= 2.f,
                "placement popup appears next to its toolbar trigger");
          click(grid);
          settle();
          check(synthetic_monitor_state.anchor == 8 && !synthetic_monitor_state.apply_geometry
                    && std::abs(synthetic_monitor_state.geometry.position.x + synthetic_monitor_state.geometry.size.x
                        - ImGui::GetIO().DisplaySize.x) < 2.f,
                "toolbar placement survives frame-end capture and reaches the requested screen edge");
          click(find("monitor_position"));
          click(find("monitor_reset_geometry"));
          settle();
          check(synthetic_monitor_state.anchor == 0
                    && std::abs(synthetic_monitor_state.geometry.position.x - 12.f * scenario.font / 13.f) < 2.f
                    && std::abs(synthetic_monitor_state.geometry.size.x - 480.f * scenario.font / 13.f) < 2.f,
                "toolbar reset preserves its queued position and size instead of capturing the old window");
          click(find("monitor_position"));
        }
      }
      if (scenario.action == "r3-recovered") {
        ui::RecentHealthWindow recent;
        std::uint64_t eligible = 0, injected = 0, gaps = 0;
        std::int64_t now = 1'000'000'000LL;
        recent.Observe(1, eligible, injected, gaps, now);
        for (int tick = 0; tick < 12; ++tick) {
          now += 100'000'000LL;
          eligible += 10; injected += 5; gaps += 5;
          recent.Observe(1, eligible, injected, gaps, now);
        }
        window_evidence.card.tone = ui::CardTone::kWarn;
        window_evidence.current_conclusion = "Synthetic partial window";
        settle();
        ui::RecentHealth clean;
        for (int tick = 0; tick < 40; ++tick) {
          now += 100'000'000LL;
          eligible += 10; injected += 10;
          clean = recent.Observe(1, eligible, injected, gaps, now);
        }
        check(clean.ready && !clean.partial && clean.gaps == 0, "synthetic recent window recovers despite historical gaps");
        window_evidence.card.tone = ui::CardTone::kGood;
        window_evidence.current_conclusion = "Synthetic recovered window; historical gaps retained";
        window_evidence.recent = {.available = true, .ready = clean.ready, .partial = clean.partial,
                                  .eligible = clean.eligible, .injected = clean.injected, .gaps = clean.gaps,
                                  .last_sample_ns = clean.last_sample_ns};
        window_evidence.now_ns = now;
        settle();
      } else if (scenario.action == "r3-monitor-close") {
        click(find("status_close"));
        check(!synthetic_monitor_state.open, "monitor close fixture uses the real close button");
      } else if (scenario.action == "r3-monitor-narrow") {
        click(find("nr_monitor_inline"));
        check(!find("status_close").disabled, "narrow monitor disclosure retains close action");
      }
      interaction = "production summary/monitor widgets with explicitly synthetic window evidence; no game, network or GPU validation";
    } else if (scenario.action == "r3-fixed-scale") {
      check(!find("##resolution_scale").disabled && std::abs(runtime::nr_resolution_scale.load() - .58f) < .001f,
            "fixed-scale scene retains the saved editable value");
      interaction = "production fixed-scale editor; synthetic fixture configuration";
    } else if (scenario.action == "r3-custom-scale") {
      check(!find("##pass_resolution_scale").disabled && std::abs(runtime::pass_resolution_scale[0].load() - .63f) < .001f,
            "independent custom scale stays editable without changing stored encoding");
      check(std::ranges::any_of(rendered_text, [](const auto& text) { return text.text == ui::Tr("Custom"); }),
            "non-preset independent scale is labeled Custom");
      interaction = "production independent 100/67/58/50 shortcuts and Custom 63% slider; synthetic configuration";
    } else if (scenario.action == "r3-hotkey") {
      const std::array settings = {&runtime::kSetToggleKey, &runtime::kSetScreenshotKey, &runtime::kSetOfficialCycleKey,
                                   &runtime::kSetCustomCycleKey, &runtime::kSetMonitorKey, &runtime::kSetMonitorModeKey,
                                   &runtime::kSetFgToggleKey, &runtime::kSetIndependentFg, &runtime::kSetFloatingMenuKey};
      std::array<float, 9> original{};
      std::array<std::array<char, 24>, 9> ini{};
      for (size_t i = 0; i < settings.size(); ++i) {
        original[i] = settings[i]->Get();
        GetPrivateProfileStringA(runtime::kConfigSection, settings[i]->key, "", ini[i].data(),
                                 static_cast<DWORD>(ini[i].size()), ".\\ReShade.ini");
      }
      restore_hotkey_fixture = [&, original, ini, settings] {
        runtime::hotkey_capture_target = 0;
        for (size_t i = 0; i < settings.size(); ++i) {
          settings[i]->Store(original[i]);
          check(WritePrivateProfileStringA(runtime::kConfigSection, settings[i]->key,
                    ini[i][0] ? ini[i].data() : nullptr, ".\\ReShade.ini") != FALSE, "restore isolated shortcut fixture");
        }
      };
      const auto press = [&](ImGuiKey key) {
        io.AddKeyEvent(key, true); frame();
        io.AddKeyEvent(key, false); frame();
      };
      const auto modifiers = [&](bool down) {
        for (const auto key : {ImGuiKey_LeftCtrl, ImGuiKey_LeftShift, ImGuiKey_LeftAlt, ImGuiMod_Ctrl,
                               ImGuiMod_Shift, ImGuiMod_Alt}) io.AddKeyEvent(key, down);
        frame();
      };
      const auto visit_page = [&](ui::menu_navigation::Page page) {
        if (std::ranges::any_of(items, [](const auto& entry) { return entry.second.label == "##nr_pages"; })) {
          click(find("##nr_pages"));
        }
        click(find(ui::Tr(ui::menu_navigation::kPageNames[ui::menu_navigation::PagePosition(page)])));
        settle();
        check(runtime::ui_menu_page == static_cast<int>(page), "shortcut hints use the selected production page");
      };
      const auto check_shortcut_hints = [&](const char* nr_key, const char* monitor_key, const char* mode_key,
                                            const char* official_key, const char* custom_key) {
        char mode_tip[512];
        std::snprintf(mode_tip, sizeof(mode_tip), ui::Tr("Shortcut: %s. Cycle through monitor modes."), mode_key);
        hover(find("NRMonitorModeKey"), mode_tip, nullptr);
        const auto hover_hint = [&](const Item& item, const char* format, const char* key) {
          char expected[512];
          std::snprintf(expected, sizeof(expected), ui::Tr(format), key);
          hover(item, expected, nullptr);
        };
        hover_hint(find("NROfficialCycleKey"), "Shortcut: %s. Cycle through the Lite, Balanced and Max profiles.", official_key);
        hover_hint(find("NRCustomCycleKey"), "Shortcut: %s. Cycle through saved custom profiles, skipping empty slots.", custom_key);
        hover_hint(Item(items.at(setting_value_id(menu_settings_window(), runtime::kSetMonitorKeepVisible))), "Shortcut: %s. Show or hide the monitor. Edit its layout in General.", monitor_key);

        visit_page(ui::menu_navigation::Page::OVERVIEW);
        Item toggle = find("##nr_enable");
        if (!toggle.window->InnerClipRect.Contains(toggle.rect.GetCenter())) {
          ImGui::SetScrollY(toggle.window, toggle.window->Scroll.y
              + toggle.rect.GetCenter().y - toggle.window->InnerClipRect.GetCenter().y);
          frame(); frame();
          toggle = find("##nr_enable");
        }
        const bool actual_label = std::ranges::any_of(rendered_text, [&](const auto& item) {
            return item.window == toggle.window
                && item.text == std::string(ui::Tr(ui::kModernText.nr_enable)) + " · " + nr_key
                && item.rect.Max.x <= toggle.rect.Min.x && item.rect.Min.y < toggle.rect.Max.y
                && item.rect.Max.y > toggle.rect.Min.y && item.window->InnerClipRect.Contains(item.rect.GetCenter());
          });
        if (!actual_label) {
          const auto shortcut = runtime::DisplayShortcut(ui::controller::ShortcutAction::NR);
          std::printf("NR hint expected=%s actual=%s chord=%u item_visible=%d\n", nr_key,
                      shortcut.key.c_str(), shortcut.chord, toggle.window->InnerClipRect.Contains(toggle.rect.GetCenter()));
        }
        check(actual_label, "the visible Overview NR label shows its current binding beside the switch");

        const auto resize = [&](float width) {
          panel_width = width;
          io.DisplaySize.x = width;
          settle();
        };
        resize(600.f);
        const std::string summary_tip = std::string(ui::Tr("Runtime monitor")) + " · " + monitor_key + "\n"
            + ui::Tr("Open the movable runtime monitor. Diagnostics remain available separately.");
        hover(find("status_details"), summary_tip.c_str(), nullptr);
        resize(1500.f);
        const auto monitor = find("status_details");
        const bool unbound_monitor = std::string_view(monitor_key) == ui::Tr("Unbound");
        const std::string summary = std::string(ui::Tr("Monitor")) +
            (unbound_monitor ? "###status_details" : std::string(" · ") + monitor_key);
        const bool visible = monitor.window->InnerClipRect.Contains(monitor.rect.GetCenter());
        check(visible && monitor.label.starts_with(summary),
              "the visible native Overview monitor link carries the current keyboard shortcut");
        const auto set_monitor_open = [&](bool open) {
          if (runtime::monitor_requested.load() == open) return;
          const auto status = find("status_details");
          click(status);
          if (runtime::monitor_requested.load() != open) {
            const auto* hovered = ImGui::GetCurrentContext()->HoveredWindow;
            std::printf("status toggle expected open=%d button=%s center=%.0f,%.0f hovered=%s\n",
                        open, status.label.c_str(), status.rect.GetCenter().x, status.rect.GetCenter().y,
                        hovered ? hovered->Name : "(none)");
          }
          check(runtime::monitor_requested.load() == open, "the top status button reaches the requested monitor state");
        };
        set_monitor_open(true);
        ImGui::NewFrame();
        ImGui::LogToBuffer(0);
        runtime::ui_monitor_edit_requested = true;
        runtime::DrawIndependentMonitor(nullptr, true);
        runtime::ui_monitor_edit_requested = false;
        const std::string title = std::string(ui::Tr("Runtime monitor")) + " · " + monitor_key + " · " + mode_key;
        const std::string_view drawn = ImGui::GetCurrentContext()->LogBuffer.c_str();
        const bool title_drawn = drawn.find(title) != std::string_view::npos;
        if (!title_drawn) {
          std::printf("monitor title expected=%s actual render log begins: %.240s\n", title.c_str(), drawn.data());
        }
        ImGui::LogFinish();
        ImGui::Render();
        check(title_drawn, "the monitor title renders the current visibility and mode shortcuts");
        settle();
        set_monitor_open(false);
        resize(scenario.width);
        visit_page(ui::menu_navigation::Page::GENERAL);
      };
      constexpr std::array<unsigned, 7> factory_keys{VK_F6, VK_F3, 0, 0, VK_F10, VK_F8, VK_F7};
      const auto visible_shortcut = [&](const char* key) {
        auto row = find(key);
        const auto center = row.rect.GetCenter();
        if (row.window != nullptr && !row.window->InnerClipRect.Contains(center)) {
          ImGui::SetScrollY(row.window, row.window->Scroll.y
              + center.y - row.window->InnerClipRect.GetCenter().y);
          frame();
          frame();
          row = find(key);
        }
        return row;
      };
      const auto check_factory_keys = [&](bool restored) {
        for (size_t i = 0; i < factory_keys.size(); ++i) {
          const auto expected = factory_keys[i];
          const auto row = visible_shortcut(settings[i]->key);
          if(settings[i]->fallback!=expected||settings[i]->Get()!=expected
              ||!row.label.starts_with(runtime::VirtualKeyName(expected)+"###")){
            std::printf("shortcut row key=%s expected=%u actual=%g fallback=%g rendered=%s\n",
                settings[i]->key,expected,settings[i]->Get(),settings[i]->fallback,row.label.c_str());
          }
          check(settings[i]->fallback == expected && settings[i]->Get() == expected
                    && row.label.starts_with(runtime::VirtualKeyName(expected) + "###"),
                "the production shortcut row shows its factory binding");
          if (restored) {
            check(GetPrivateProfileIntA(runtime::kConfigSection, settings[i]->key, 999, ".\\ReShade.ini") == expected,
                  "restoring a shortcut saves its current factory binding");
          }
        }
      };
      check_factory_keys(false);
      check(settings[8]->Get() == (0x100u | VK_F12) && visible_shortcut(settings[8]->key).label.starts_with("Ctrl+F12"),
            "the window shortcut displays its actual new binding");
      float previous_bottom = find(settings[0]->key).rect.Max.y;
      for (const auto* setting : {settings[6], settings[4], settings[5], settings[2], settings[3], settings[1]}) {
        const Item row = find(setting->key);
        check(row.rect.Min.y >= previous_bottom, "shortcut rows follow the player-facing order with their original IDs");
        previous_bottom = row.rect.Max.y;
      }
      click(find("NRToggleKey"));
      modifiers(true);
      check(runtime::hotkey_capture_target.load() == 1 && settings[0]->Get() == original[0],
            "modifier-only input keeps the recorder listening");
      press(ImGuiKey_K);
      modifiers(false);
      constexpr unsigned chord = 0x700 | 'K';
      check(runtime::hotkey_capture_target.load() == 0 && settings[0]->Get() == chord
                && find("NRToggleKey").label.starts_with(runtime::VirtualKeyName(chord)),
            "real shortcut control records and displays all three modifiers");
      check(GetPrivateProfileIntA(runtime::kConfigSection, settings[0]->key, 0, ".\\ReShade.ini") == chord,
            "the complete chord reaches the isolated INI");
      click(find("NRScreenshotKey"));
      modifiers(true);
      press(ImGuiKey_K);
      modifiers(false);
      check(runtime::hotkey_capture_target.load() == 2 && settings[1]->Get() == original[1],
            "an identical chord is rejected across actions without losing the existing binding");
      const auto shows_conflict = [&](unsigned candidate, const char* owner) {
        char message[1024]{};
        std::snprintf(message, sizeof(message),
                      ui::Tr("%s is already used by %s. Choose another shortcut or press Esc to cancel."),
                      runtime::VirtualKeyName(candidate).c_str(), ui::Tr(owner));
        return std::ranges::any_of(rendered_text, [&](const auto& line) { return line.text == message; });
      };
      check(shows_conflict(chord, "Toggle NR"), "the recorder names the attempted chord and its actual Nexus owner");
      press(ImGuiKey_Escape);
      check(runtime::hotkey_capture_target.load() == 0 && settings[1]->Get() == original[1],
            "Escape cancels without rebinding");
      click(find("NRScreenshotKey"));
      io.AddKeyEvent(ImGuiKey_LeftShift, true);
      io.AddKeyEvent(ImGuiMod_Shift, true);
      frame();
      check(runtime::hotkey_capture_target.load() == 2 && settings[1]->Get() == original[1],
            "holding a modifier does not end capture before the player chooses a main key");
      io.AddKeyEvent(ImGuiKey_LeftShift, false);
      io.AddKeyEvent(ImGuiMod_Shift, false);
      frame();
      check(runtime::hotkey_capture_target.load() == 0 && settings[1]->Get() == VK_LSHIFT,
            "releasing a standalone Shift records a new single-key shortcut");
      const auto saved_host_binding = runtime::host_overlay_hotkey.exchange(VK_INSERT);
      click(find("NRScreenshotKey"));
      press(ImGuiKey_Insert);
      check(runtime::hotkey_capture_target.load() == 2 && settings[1]->Get() == VK_LSHIFT,
            "the actual host overlay shortcut remains reserved");
      check(shows_conflict(VK_INSERT, "ReShade overlay"), "the recorder identifies the actual host binding and its owner");
      press(ImGuiKey_Home);
      check(runtime::hotkey_capture_target.load() == 0 && settings[1]->Get() == VK_HOME,
            "Home can be recorded after the host moves to Insert");
      runtime::host_overlay_hotkey = saved_host_binding;
      struct HostMenuInput final : OutputRuntimeFixture {
        HostMenuInput() : OutputRuntimeFixture(false) {}
        bool is_key_pressed(uint32_t vk) const override { return vk == VK_HOME; }
        bool is_key_down(uint32_t) const override { return false; }
      } host_input;
      click(find("NRScreenshotKey"));
      check(!runtime::OnReshadeOpenOverlay(&host_input, false, reshade::api::input_source::mouse)
                && runtime::hotkey_capture_target == 0 && runtime::capture_closed_by_host.load() != 0,
            "the host keeps ownership of its menu, including when its last navigation source was the mouse");
      runtime::OnReshadeOpenOverlay(&host_input, true, reshade::api::input_source::keyboard);
      settle();
      check(runtime::hotkey_capture_target == 2 && shows_conflict(VK_HOME, "ReShade overlay")
                && settings[1]->Get() == VK_HOME,
            "reopening the panel resumes the interrupted edit with the exact host conflict");
      press(ImGuiKey_Escape);
      settle();
      check(runtime::hotkey_capture_target.load() == 0, "Escape closes the restored shortcut recorder");
      click(find("NRScreenshotKey"));
      check(runtime::hotkey_capture_target.load() == 2, "the screenshot row is listening before sending bare K");
      press(ImGuiKey_K);
      check(settings[1]->Get() == 'K' && settings[0]->Get() == chord,
            "the same base key with different modifiers remains independently assignable");
      click(find("NRToggleFGKey"));
      press(ImGuiKey_PrintScreen);
      check(settings[6]->Get() == VK_SNAPSHOT && find("NRToggleFGKey").label.starts_with("Print Screen")
                && GetPrivateProfileIntA(runtime::kConfigSection, settings[6]->key, 0, ".\\ReShade.ini") == VK_SNAPSHOT,
            "physical Print Screen records, displays and persists the Windows snapshot key");
      click(find("NRToggleFGKey"));
      modifiers(true);
      press(ImGuiKey_PrintScreen);
      modifiers(false);
      constexpr unsigned fg_chord = 0x700 | VK_SNAPSHOT;
      check(settings[6]->Get() == fg_chord && find("NRToggleFGKey").label.starts_with("Ctrl+Shift+Alt+Print Screen")
                && GetPrivateProfileIntA(runtime::kConfigSection, settings[6]->key, 0, ".\\ReShade.ini") == fg_chord,
            "FG chord is recorded, displayed and persisted under its own key");
      const auto old_input = runtime::requested_fg_input.exchange(0);
      const auto old_engine = runtime::independent_dxgi_backend.exchange(static_cast<unsigned>(ui::independent_fg_panel::Engine::INTEL_XEFG));
      const auto old_discovery = runtime::kSetSceneFeed.Get();
      runtime::kSetSceneFeed.Store(0.f);
      const auto multiplier = runtime::kSetDlssMfgMultiplier.Get();
      const auto model = runtime::kSetDlssMfgModel.Get();
      runtime::kSetIndependentFg.Store(0);
      const auto dispatch = [&](bool held, unsigned mods, bool overlay) {
        runtime::PollBoundHotkeys([&](uint32_t vk) {
          if (vk == VK_CONTROL) return (mods & ui::hotkey::kCtrl) != 0;
          if (vk == VK_SHIFT) return (mods & ui::hotkey::kShift) != 0;
          if (vk == VK_MENU) return (mods & ui::hotkey::kAlt) != 0;
          return vk == VK_SNAPSHOT && held;
        }, true, overlay, true);
        if (const auto key = runtime::fg_toggle_key_request.exchange(0); key && key == runtime::fg_toggle_hotkey.load()) {
          runtime::ApplyFrameGenerationHotkey(nullptr);
        }
      };
      for (bool overlay : {false, true}) {
        dispatch(false, 0, overlay); dispatch(false, 0, overlay);
        dispatch(true, 0, overlay);
        check(settings[7]->Get() == 0, "wrong modifiers never change the FG request");
        dispatch(false, 0, overlay); dispatch(true, 0x700, overlay);
        dispatch(true, 0x700, overlay);
        check(settings[7]->Get() == 1.f && !runtime::kSetSceneFeed.Get()
                  && GetPrivateProfileIntA(runtime::kConfigSection, settings[7]->key, 0, ".\\ReShade.ini") == 1,
              "Game and overlay shortcuts enable FG once without changing Scene Feed");
        dispatch(false, 0, overlay); dispatch(true, 0x700, overlay);
        check(settings[7]->Get() == 0, "the next complete chord disables that same FG route");
      }
      runtime::kSetSceneFeed.Store(1.f);
      dispatch(false, 0, true); dispatch(true, 0x700, true);
      check(settings[7]->Get() == 1 && runtime::kSetDlssMfgModel.Get() == model
                && runtime::kSetDlssMfgMultiplier.Get() == multiplier && runtime::requested_fg_input.load() == 0
                && runtime::independent_dxgi_backend.load() == static_cast<unsigned>(ui::independent_fg_panel::Engine::INTEL_XEFG),
            "The FG shortcut also preserves engine, model, multiplier and input with Scene Feed enabled");
      dispatch(false, 0, true);
      runtime::requested_fg_input = old_input;
      runtime::independent_dxgi_backend = old_engine;
      runtime::kSetSceneFeed.Store(old_discovery);
      click(find("clear_NRToggleFGKey"));
      check(settings[6]->Get() == 0 && GetPrivateProfileIntA(runtime::kConfigSection, settings[6]->key, 999,
                ".\\ReShade.ini") == 0 && find("NRToggleFGKey").label.starts_with(ui::Tr("Unbound")),
            "the optional FG shortcut can be unbound and persists zero");
      click(find("NRMonitorKey"));
      press(ImGuiKey_M);
      click(find("NRMonitorModeKey"));
      press(ImGuiKey_J);
      click(find(settings[2]->key));
      press(ImGuiKey_O);
      click(find(settings[3]->key));
      press(ImGuiKey_C);
      check_shortcut_hints("Ctrl+Shift+Alt+K", "M", "J", "O", "C");
      for (std::size_t index = 0; index < 7; ++index) {
        // Exercise the same exposed button on every row with a nonzero binding.
        if (settings[index]->Get() == 0) settings[index]->Store(static_cast<float>('A' + index));
        settle();
        const std::string clear_id = std::string("clear_") + settings[index]->key;
        click(find(clear_id.c_str()));
        check(settings[index]->Get() == 0 && find(clear_id.c_str()).disabled
                  && find(settings[index]->key).label.starts_with(ui::Tr("Unbound"))
                  && GetPrivateProfileIntA(runtime::kConfigSection, settings[index]->key, 999, ".\\ReShade.ini") == 0,
              "every clear button removes, persists and displays the binding");
      }
      const char* unbound = ui::Tr("Unbound");
      check_shortcut_hints(unbound, unbound, unbound, unbound, unbound);
      click(find(settings[2]->key));
      press(ImGuiKey_O);
      click(find(settings[3]->key));
      press(ImGuiKey_C);
      for (size_t i = 0; i < factory_keys.size(); ++i) {
        const auto& setting = *settings[i];
        const auto reset_id = ImHashStr(ui::icons::kUndo, 0, ImHashStr(setting.key, 0, menu_settings_window()->ID));
        check(items.contains(reset_id), "each modified shortcut exposes its own restore-default button");
        click(Item(items.at(reset_id)));
      }
      check_factory_keys(true);
      settle();
      click(find("NRScreenshotKey"));
      press(ImGuiKey_F6);
      check(shows_conflict(VK_F6, "Toggle NR") && settings[1]->Get() == original[1],
            "a rejected edit keeps the original shortcut and its reason visible for the next attempt");
      interaction = "production shortcut recorder: all seven unbind, named conflicts, recovery, host shortcut and FG dispatch";
    } else if (scenario.action == "r2-reset-confirm") {
      click(find("reset_page"));
      check(!find("cancel_page_reset").disabled, "shared page reset confirmation is accessible");
      interaction = "real reset-page command; confirmation only, no persistence or reset";
    } else if (scenario.action == "header-profile-selector") {
      const auto original_page=runtime::ui_menu_page;
      const int official=profile::active==0?1:0;
      click(find("##header_profiles"));
      check(!find(profile::SlotLabel(official)).disabled,"actual header exposes the same available official slot on a non-Overview page");
      click(find(profile::SlotLabel(official)));
      drain_workers();settle();
      check(profile::active==official && runtime::ui_menu_page==original_page,
            "actual header switch applies the existing profile action without jumping pages");
      check(combo_previews.at(find("##header_profiles").id)==profile::SlotLabel(official,true),
            "when the active official name fits, the real combo preview retains the full caption");
      const auto previous_custom=profile::state.slots[3];
      profile::state.slots[3].populated=false;
      click(find("##header_profiles"));
      std::string empty=profile::SlotLabel(3);
      if(profile::Name(3)!=ui::Tr("Custom 1"))empty=std::string(ui::Tr("Custom 1"))+": "+empty;
      click(find(empty));
      check(!find("cancel_create_slot").disabled && !profile::state.slots[3].populated,
            "same actual empty-slot creation dialog is offered outside Overview; no implicit creation");
      click(find("cancel_create_slot"));
      check(!profile::state.slots[3].populated && profile::active==official,
            "same Cancel preserves existing active association");
      profile::state.slots[3]=previous_custom;
      settle();
      click(find("##header_profiles"));
      interaction="production non-Overview header dropdown: actual official switch and existing empty-slot dialog/cancel; same six shared choices";
    } else if (scenario.action == "status-details" || scenario.action == "monitor-diy-edit") {
      click(find("status_details"));
      check(!runtime::ui_monitor_was_interactive, "opening from Overview leaves the monitor passive");
      click(find(ui::Tr("General")));
      const auto section = ImHashStr("###Runtime monitor", 0, menu_settings_window()->ID);
      check(items.contains(section), "General exposes the monitor layout controls");
      if ((items.at(section).status & ImGuiItemStatusFlags_Opened) == 0) click(items.at(section));
      click(find("layout_edit"));
      check(runtime::ui_monitor_layout_session.open, "existing monitor action opens the shared layout editor");
      if (scenario.action == "monitor-diy-edit") {
        namespace layout = ui::monitor_layout;
        auto& session = runtime::ui_monitor_layout_session;
        const auto wait_layout = [&] {
          const auto deadline = GetTickCount64() + 10000;
          do {
            runtime::monitor_layout_runtime::Pump();
            settle();
            check(GetTickCount64() < deadline, "monitor layout worker did not settle");
            Sleep(1);
          } while (session.storage.Busy() || session.loading || session.saving);
        };
        const auto reveal = [&](const char* key) {
          auto* window=menu_settings_window();
          const auto visible=[&](){
            return std::ranges::find_if(items,[&](const auto& entry){
              const auto& item=entry.second;
              return item.window==window &&
                  (item.label==key || item.label.ends_with(std::string("###")+key)) &&
                  item.rect.GetCenter().y>=window->InnerClipRect.Min.y &&
                  item.rect.GetCenter().y<window->InnerClipRect.Max.y;
            });
          };
          if(const auto target=visible();target!=items.end())return target->second;
          for(float offset=0.f; ; ){
            ImGui::SetScrollY(window,offset);
            settle();
            if(const auto target=visible();target!=items.end())return target->second;
            if(offset>=window->ScrollMax.y)break;
            offset=(std::min)(offset+window->InnerClipRect.GetHeight()*.65f,window->ScrollMax.y);
          }
          return find(key);
        };
        const auto edit_text = [&](const char* key, const char* value) {
          click(reveal(key));
          io.AddKeyEvent(ImGuiMod_Ctrl, true);
          io.AddKeyEvent(ImGuiKey_A, true); frame();
          io.AddKeyEvent(ImGuiKey_A, false);
          io.AddKeyEvent(ImGuiMod_Ctrl, false); frame();
          io.AddInputCharactersUTF8(value); settle();
        };
        wait_layout();
        check(runtime::InterfaceRecordPath(L"monitor-layouts.json").wstring().starts_with(profile_fixture_root.wstring()),
              "layout storage is confined to the isolated fixture profile root");
        const int old_rows=session.editor.draft.layout.rows;
        edit_text("##monitor_rows",std::to_string(old_rows+1).c_str());
        check(session.editor.draft.layout.rows==old_rows+1,"actual row editor expands the grid without discarding cards");
        const auto card_item=find("card");
        click(card_item);
        check(session.editor.selected != 0, "clicking the actual preview card selects its draft item");
        const auto card_id = session.editor.selected;
        const auto before_rect=layout::Find(session.editor.draft.layout,card_id)->rect;
        const auto before_move=layout::Encode(session.editor.draft.layout);
        const int dx=before_rect.col+before_rect.width<session.editor.draft.layout.columns?1:-1;
        const auto origin=items.at(card_item.id).rect.GetCenter();
        io.AddMousePosEvent(origin.x,origin.y);frame();
        io.AddMouseButtonEvent(0,true);frame();
        io.AddMousePosEvent(origin.x+session.editor_grid.cell_width*dx,origin.y);frame();frame();
        check(session.editor.mode==layout::EditMode::MOVE && session.editor.dragging &&
                  session.editor.preview.has_value() && layout::Encode(session.editor.draft.layout)==before_move,
              "actual pointer drag previews a valid grid swap without writing the draft before release");
        io.AddMouseButtonEvent(0,false);settle();
        check(layout::Find(session.editor.draft.layout,card_id)->rect.col==before_rect.col+dx &&
                  session.editor.mode==layout::EditMode::NONE,"actual mouse release commits the moved card");

        namespace pad=ui::controller;
        const auto old_overlay=runtime::hud_overlay_open.load();
        runtime::hud_overlay_open=true;
        controller_fixture=pad::Sample{.connected=true};
        const auto press=[&](uint32_t buttons) {
          controller_fixture->buttons=buttons;frame();frame();
          controller_fixture->buttons=0;frame();frame();
        };
        // The actual card receives mouse focus; the existing host controller
        // consumes its next physical sample and uses the same editor.
        click(items.at(card_item.id));
        const auto committed_move=layout::Encode(session.editor.draft.layout);
        press(XINPUT_GAMEPAD_Y);
        check(session.editor.mode==layout::EditMode::MOVE,"actual Y starts card move via host controller dispatch");
        press(dx>0?XINPUT_GAMEPAD_DPAD_LEFT:XINPUT_GAMEPAD_DPAD_RIGHT);
        check(session.editor.preview.has_value() && layout::Encode(session.editor.draft.layout)==committed_move,
              "actual host direction previews a move without committing");
        press(pad::BackButton());
        check(session.editor.mode==layout::EditMode::NONE && layout::Encode(session.editor.draft.layout)==committed_move,
              "actual effective Back cancels only the card transaction");
        press(XINPUT_GAMEPAD_X);
        check(session.editor.mode==layout::EditMode::RESIZE,"actual X starts card resize via host controller dispatch");
        const auto resize_before=layout::Find(session.editor.draft.layout,card_id)->rect;
        press(XINPUT_GAMEPAD_DPAD_DOWN);
        check(session.editor.preview.has_value(),"actual host D-pad creates a valid resize preview in the expanded grid");
        press(pad::ConfirmButton());
        check(session.editor.mode==layout::EditMode::NONE &&
                  layout::Find(session.editor.draft.layout,card_id)->rect.height==resize_before.height+1,
              "actual effective Confirm applies resized span");
        controller_fixture->connected=false;frame();frame();
        controller_fixture.reset();
        runtime::hud_overlay_open=old_overlay;
        click(items.at(card_item.id));
        // Find the actual bottom-edge pointer target attached to this card,
        // rather than calling the pure resize method directly.
        auto face=items.at(card_item.id);
        if(face.rect.Max.y>=face.window->InnerClipRect.Max.y-2.f){
          ImGui::SetScrollY(face.window,face.window->Scroll.y+face.rect.Max.y-face.window->InnerClipRect.GetCenter().y);
          settle();
          face=items.at(card_item.id);
        }
        const auto edge=std::ranges::find_if(items,[&](const auto& entry){
          const auto& item=entry.second;
          return item.window==face.window && item.label=="resize" &&
              std::abs(item.rect.Min.x-face.rect.Min.x)<=1.f &&
              std::abs(item.rect.Min.y-face.rect.Max.y)<=1.f &&
              item.rect.GetWidth()>item.rect.GetHeight();
        });
        check(edge!=items.end(),"actual bottom resize handle is available");
        const auto resize_origin=edge->second.rect.GetCenter();
        const auto resized=layout::Find(session.editor.draft.layout,card_id)->rect;
        io.AddMousePosEvent(resize_origin.x,resize_origin.y);frame();
        io.AddMouseButtonEvent(0,true);frame();
        io.AddMousePosEvent(resize_origin.x,resize_origin.y-session.editor_grid.cell_height);frame();frame();
        check(session.editor.mode==layout::EditMode::RESIZE && session.editor.preview.has_value(),
              "actual bottom-edge drag previews a smaller span");
        io.AddMouseButtonEvent(0,false);settle();
        check(layout::Find(session.editor.draft.layout,card_id)->rect.height==resized.height-1,
              "actual pointer resize commits on release");
        check(session.editor.selected==card_id,"the edited card remains selected after the pointer resize");
        edit_text("##monitor_card_name", "Fixture metric");
        check(layout::Find(session.editor.draft.layout, card_id)->display_name == std::optional<std::string>("Fixture metric"),
              "actual card label field updates only the draft");
        click(reveal(ui::Tr("Hide card name")));
        check(layout::Find(session.editor.draft.layout, card_id)->hide_name, "actual checkbox hides card title");
        click(reveal("monitor_reset_name"));
        check(!layout::Find(session.editor.draft.layout, card_id)->hide_name
                  && !layout::Find(session.editor.draft.layout, card_id)->display_name,
              "actual reset restores the automatic metric label");
        edit_text("##monitor_layout_name", scenario.language == 14 ? "Synthetic narrow monitor" : "Synthetic wide monitor");
        click(reveal("monitor_save_as"));
        wait_layout();
        check(!session.selected_id.empty() && session.selected_id != "draft" &&
                  runtime::monitor_layout_runtime::FindLayout(session.selected_id) != nullptr &&
                  std::filesystem::is_regular_file(runtime::InterfaceRecordPath(L"monitor-layouts.json")),
              "actual Save as action persists the selected named layout in the isolated profile");
        edit_text("##monitor_layout_name", "Unsaved fixture change");
        click(reveal("monitor_layout_done"));
        check(session.close_requested,"dirty layout close opens the actual confirmation");
        const auto save_close=find("monitor_save_close");
        const auto discard=find("monitor_discard");
        const auto keep=find("monitor_keep");
        check(save_close.window==discard.window && discard.window==keep.window &&
                  save_close.window->InnerRect.GetWidth()>=scenario.font*8.f &&
                  save_close.rect.GetWidth()>=scenario.font*4.f &&
                  keep.rect.Max.y<=keep.window->InnerRect.Max.y+1.f,
              "actual close modal has a natural usable width and all three visible actions");
        click(keep);
        check(session.open&&!session.close_requested,"Keep editing preserves the dirty draft");
        click(reveal("monitor_layout_done"));
        click(find("monitor_discard"));
        check(!session.open&&!session.close_requested,"Discard closes the draft without saving");
        interaction = "production card drag/resize, host X/Y/D-pad/A/B, named save and usable dirty-close confirmation";
      } else {
      click(find("monitor_layout_position_preview"));
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      check(monitor != nullptr && monitor->Active && (monitor->Flags & ImGuiWindowFlags_ChildWindow) == 0,
            "narrow runtime details remain an independent window");
      check(!find("status_close").disabled && !find("status_open_diagnostics").disabled,
            "runtime details must open without changing the selected page");
      for (const char* id : {"status_close", "status_open_diagnostics"}) {
        const Item action = find(id);
        check(action.rect.Min.y >= action.window->InnerRect.Min.y && action.rect.Max.y <= action.window->InnerRect.Max.y,
              "runtime detail navigation must remain visible outside the scrolling status body");
      }
      interaction = "real Overview monitor toggle, General DIY editor and independent position preview; GPU data is synthetic";
      }

    } else if (scenario.action.starts_with("diagnostics-")) {
      diagnostic = &card;
      frame(diagnostic); frame(diagnostic); frame(diagnostic);
      interaction = "production DrawRuntimeStatus with explicitly synthetic card";
    } else if (scenario.action.starts_with("slot-") || scenario.action == "official-context") {
      const int slot = 3;
      profile::state.slots[slot].populated = true;
      profile::state.slots[slot].name = (scenario.language == 14 ? "我的夜景方案（自定义）" : "My night profile");
      profile::state.slots[slot].snapshot = profile::Snapshot();
      profile::active = slot;
      profile::observed_snapshot = profile::Snapshot();
      profile::state.selected = std::string(profile::data::SLOT_IDS[slot]);
      settle();
      Item target = (scenario.action == "official-context" ? find(ui::Tr("Lite")) : custom_slot_button(slot));
      const auto center = target.rect.GetCenter();
      const int before = profile::active;
      io.AddMousePosEvent(center.x, center.y);
      if (scenario.action == "slot-hover") {
        for (int tick = 0; tick < 45; ++tick) frame();
      } else {
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, true); frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, false); frame(); settle();
        check(profile::active == before, "right-click snapshot must never switch the selected slot");
        const Item first_action = find(scenario.action == "official-context" ? "restore_profile" : "Rename slot");
        // Measure the popup rendered with its locked legacy atlas. CalcTextSize
        // after Render() can bake a new size and invalidate that atlas between frames.
        check(first_action.window->ContentSize.x <= first_action.window->InnerRect.GetWidth() + 1.f,
              "slot menu width accommodates its translated action within the display");
        const char* action = nullptr;
        if (scenario.action == "slot-rename") action = "Rename slot";
        if (scenario.action == "slot-copy") action = "Copy from official profile";
        if (scenario.action == "slot-export") action = "Export profile";
        if (scenario.action == "slot-import") action = "Import profile";
        if (scenario.action == "slot-clear") action = "Clear slot";
        if (action != nullptr) {
          click(find(action));
          drain_workers(); settle();
          check(!find("close_slot_operation").disabled, "compact slot task must open without the library");
        }
      }
      interaction = "synthetic populated slot; real right-click/hover and compact task; no file or slot write";
    } else if (scenario.action == "custom-slot-create") {
      const int slot = 3;
      check(!profile::state.slots[slot].populated, "creation snapshot requires an empty synthetic slot");
      click(custom_slot_button(slot));
      check(!find("create_slot_current").disabled && !find("cancel_create_slot").disabled,
            "empty custom slot creation popup did not open");
      interaction = "click real empty Custom 1 slot; no capture/copy/save action";
    } else if (scenario.action == "restore-all-confirmation") {
      for (auto* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr
            && std::strstr(window->Name, "/gpu_comparison_") == nullptr) {
          ImGui::SetScrollY(window, window->ScrollMax.y);
        }
      }
      settle();
      click(find("open_reset_all"));
      check(!find("cancel_page_reset").disabled, "restore-all protected confirmation did not open");
      interaction = "click restore-all action and open shared confirmation; no restore";
    } else if (scenario.action == "issue-report-review" || scenario.action == "issue-report-ready") {
      namespace flow = runtime::issue_report;
      const auto wait_report = [&] {
        const auto deadline = GetTickCount64() + 10000;
        while (flow::worker_active.load()) {
          settle();
          check(GetTickCount64() < deadline, "report worker did not complete in the synthetic fixture");
          Sleep(1);
        }
        settle();
      };
      const auto reveal_and_click = [&](const std::string& label) {
        auto item = find(label);
        for (auto* parent = item.window; parent != nullptr; parent = parent->ParentWindow) {
          const float center_y = item.rect.GetCenter().y;
          if (parent->ScrollMax.y > 1.f &&
              (center_y < parent->InnerClipRect.Min.y + 1.f || center_y >= parent->InnerClipRect.Max.y - 1.f)) {
            ImGui::SetScrollY(parent, parent->Scroll.y + center_y - parent->InnerClipRect.GetCenter().y);
            settle();
            item = find(label);
          }
        }
        click(item);
      };
      flow::test_reason.clear();
      reveal_and_click("report_start");
      check(flow::step == flow::Step::kDescribe && !flow::typed_capture, "capture checkbox defaults Off");
      reveal_and_click("##issue_description");
      io.AddInputCharactersUTF8("Synthetic fixture issue"); settle();
      reveal_and_click(ui::Tr("Full diagnostic report (recommended)"));
      wait_report();
      check(flow::step == flow::Step::kReview && !flow::capture_requested &&
                !flow::items.empty() && !flow::upload, "actual collection leads to one review; no capture or upload");
      const auto effective = std::ranges::find_if(flow::items, [](const auto& item) {
        return item.entry == "nexus-effective-config.json";
      });
      check(effective != flow::items.end() && effective->include &&
                !effective->reviewed_digest.empty(), "effective configuration included by default");
      for (const auto* entry : {"report.json", "support-report.txt"}) {
        const auto actual = std::ranges::find_if(flow::items, [&](const auto& item) { return item.entry == entry; });
        check(actual != flow::items.end() && actual->evidence.session == "current_session_confirmed"
                  && std::string_view(runtime::ReportSessionLabel(actual->evidence.session)) == "Current session confirmed",
              "actual generated evidence shows its confirmed current session, not Unknown");
      }
      check(std::string_view(runtime::ReportSessionLabel("confirmed_current")) == "Current session confirmed"
                && std::string_view(runtime::ReportSessionLabel("related_session_unconfirmed")) == "Related session unconfirmed",
            "existing real current-log and unconfirmed evidence labels remain distinct");
      reveal_and_click(ui::Tr("Effective Nexus settings"));
      check(!effective->include, "actual review checkbox can exclude the diagnostic item");
      // Keep real platform boundaries suppressed; dedicated report_flow_tests
      // independently exercise the exact mocked Shell/clipboard parameters.
      flow::test_reason = "fixture";
      // Preparing the ZIP replaces the long attachment-review child with a
      // shorter destination panel. Return the actual parent scroller to
      // that panel before discovering its controls, like a player navigating
      // from the old review position. No dialog state is fabricated.
      const auto reveal_ready_panel=[&] {
        auto* parent=menu_settings_window();
        ImGui::SetScrollY(parent,0.f);
        settle();
        ImGuiWindow* panel=nullptr;
        for(auto* window:ImGui::GetCurrentContext()->Windows)
          if(window->Active && window->ParentWindow==parent &&
              std::strstr(window->Name,"##nr_issue_report_")!=nullptr) {
            panel=window;break;
          }
        check(panel!=nullptr,"the real destination panel remains part of the diagnostic page");
        ImGui::SetScrollY(parent,parent->Scroll.y+panel->Pos.y-parent->InnerClipRect.Min.y);
        settle();
      };
      if (scenario.action == "issue-report-ready") {
        reveal_and_click("report_prepare_local");
        wait_report();
        check(flow::step == flow::Step::kDone && !flow::public_scope_confirmed &&
                  std::filesystem::is_regular_file(flow::zip) && flow::zip_size == std::filesystem::file_size(flow::zip)
                  && !flow::zip_digest.empty(), "actual Prepare action produces a local ZIP and a non-prechecked scope");
        reveal_ready_panel();
        check(find("report_github").disabled && find("report_discord").disabled,
              "public destinations initially require actual reviewed content selection");
        const auto zip = flow::zip;
        const auto digest = flow::zip_digest;
        reveal_and_click(ui::Tr("I reviewed the selected public content"));
        check(flow::public_scope_confirmed && !find("report_github").disabled && !find("report_discord").disabled,
              "actual scope checkbox enables both destination actions");
        reveal_and_click("report_github");
        wait_report();
        reveal_ready_panel();
        check(flow::destination == renodx::addons::dlss5::report::issue::Destination::GITHUB && !flow::issue_body.empty(),
              "actual GitHub action reaches production job");
        reveal_and_click("report_discord");
        wait_report();
        check(flow::destination == renodx::addons::dlss5::report::issue::Destination::DISCORD && flow::zip == zip &&
                  flow::zip_digest == digest && !flow::browser_attempted && !flow::clipboard_attempted,
              "actual Discord action uses same saved ZIP and does not contact a real platform in the fixture");
        interaction = "real description, capture-Off collection, selection, local ZIP, scope confirmation and both production destination actions; OS boundaries suppressed";
      } else {
        interaction = "real description and capture-Off collection, default complete diagnostic review and checkbox exclusion";
      }
    } else if (scenario.action == "issue-report-description") {
      click(find("report_start"));
      check(runtime::issue_report::step.load() == runtime::issue_report::Step::kDescribe
                && !runtime::issue_report::worker_active.load(), "report description started an unexpected worker");
      click(find("##issue_description"));
      auto* report_window = find("##issue_description").window;
      auto* parent = report_window->ParentWindow;
      check(parent != nullptr, "report description parent scroller missing");
      ImGui::SetScrollY(parent, parent->Scroll.y + report_window->Pos.y - parent->InnerRect.Min.y);
      settle();
      check(items.contains(find("##issue_steps").id), "report description steps field missing");
      interaction = "click report entry and description field; first step only, no collection or network";
    } else if (scenario.action == "restore-confirmation") {
      profile::active = 0;
      profile::state.slots[0].overrides["NRIntensity"] = 0.625f;
      settle();
      const auto lite_center = find(ui::Tr("Lite")).rect.GetCenter();
      io.AddMousePosEvent(lite_center.x, lite_center.y); frame();
      io.AddMouseButtonEvent(1, true); frame();
      io.AddMouseButtonEvent(1, false); frame(); settle();
      click(find("restore_profile"));
      check(!find("confirm_restore").disabled, "restore confirmation did not open");
      interaction = "right-click official slot and restore_profile; no restore performed";
    } else if (scenario.action.starts_with("preset-") || scenario.action.starts_with("auxiliary-")) {
      manager::Navigate(0);
      manager::save_options = manager::export_options = manager::import_path_options = false;
      manager::have_preview = false;
      manager::search[0] = '\0';
      std::strcpy(manager::name, "Synthetic snapshot profile");
      click(find("open_presets"));
      drain_workers();
      // These fields only describe the fixture. No file action uses this display-only synthetic destination.
      manager::library_path = L"X:/NR Nexus synthetic library";
      std::strcpy(manager::path, "X:/NR Nexus synthetic library/Snapshot example.nrnexus.json");
      if (scenario.doc_role == "presets") {
        std::strcpy(manager::name, (scenario.language == 14 ? "中文电影画质" : "Snapshot example"));
      }
      settle();
      interaction = "click open_presets";
      if (scenario.action == "preset-selected" || scenario.action == "preset-rename"
          || scenario.action == "preset-delete-confirmation") {
        manager::files = {L"Synthetic snapshot A.nrnexus.json", L"Synthetic snapshot B.nrnexus.json"};
        manager::selected.clear();
        settle();
        click(find("##preset_file"));
        check(!manager::selected.empty(), "synthetic library file selection missing");
        interaction += ", select synthetic library row";
        if (scenario.action == "preset-rename") {
          click(find(std::string("##") + ui::Tr("Preset name")));
          io.AddKeyEvent(ImGuiMod_Ctrl, true);
          io.AddKeyEvent(ImGuiKey_A, true); frame();
          io.AddKeyEvent(ImGuiKey_A, false);
          io.AddKeyEvent(ImGuiMod_Ctrl, false); frame();
          io.AddInputCharactersUTF8("Synthetic renamed profile");
          settle();
          check(std::string(manager::name) == "Synthetic renamed profile", "inline rename draft missing");
          check(!find("rename_preset").disabled, "inline rename action unavailable");
          interaction += ", keyboard edit inline rename draft; no file operation";
        } else if (scenario.action == "preset-delete-confirmation") {
          check(find("delete_preset").disabled, "delete must start unconfirmed");
          click(find(ui::Tr("Confirm deletion of selected file")));
          check(manager::confirm_delete && !find("delete_preset").disabled, "delete consent did not enable action");
          interaction += ", click delete consent checkbox; no delete";
        }
      } else if (scenario.action == "preset-custom-slots") {
        click(find("custom_slot_tools"));
        check(!find("rename_slot").disabled, "custom slot management did not expand");
        interaction += ", click custom_slot_tools; no slot write";
      } else if (scenario.action != "preset-library") {
        const bool importing = scenario.action.starts_with("preset-import");
        click(find(importing ? "preset_import_task" : "preset_save_task"));
        interaction += (importing ? ", preset_import_task" : ", preset_save_task");
        if (scenario.action == "preset-import-preview" || scenario.action.starts_with("preset-import-scope")) {
          const bool full_scope = scenario.action.starts_with("preset-import-scope");
          const renodx::addons::dlss5::presets::Document document{
              .metadata = {{"name", "Synthetic snapshot import"}},
              .scope = (full_scope ? renodx::addons::dlss5::presets::Scope::FULL
                                  : renodx::addons::dlss5::presets::Scope::QUALITY_MULTIPASS),
              .settings = {{"NRControlMaskMode", 5}}};
          check(runtime::CopyReportText(renodx::addons::dlss5::presets::Serialize(document)),
                "seed isolated synthetic clipboard");
          click(find("paste_preset"));
          drain_workers();
          settle();
          check(manager::have_preview, "synthetic pasted preset preview missing");
          interaction += ", paste_preset from test-only clipboard; no apply";
          if (full_scope) {
            check(find("apply_preset").disabled && !manager::confirm_full, "full import must start scope-gated");
            if (scenario.action == "preset-import-scope-confirmed") {
              click(find(ui::Tr("Confirm the full backup scope shown below")));
              check(manager::confirm_full && !find("apply_preset").disabled, "full import consent did not enable apply");
              interaction += ", click full backup scope consent; no apply";
            }
          }
        } else if (scenario.action == "preset-export" || scenario.action == "preset-export-actions") {
          click(find(ui::Tr("More options")));
          click(find("preview_export"));
          click(find(ui::Tr("Export file")));
          interaction += ", More options, preview_export, Export file (no write)";
          if (scenario.action == "preset-export-actions") {
            const auto action = find("export_preset");
            ImGui::SetScrollY(action.window, action.window->Scroll.y + action.rect.Max.y
                                              - action.window->InnerRect.Max.y + font_size);
            settle();
            const auto visible = find("export_preset");
            check(visible.window->InnerRect.Contains(visible.rect), "export action viewport clips the final button");
            interaction += ", scroll real manager content to reveal final export action";
          }
        } else if (scenario.action.starts_with("auxiliary-")) {
          const auto field = find(std::string("##") + ui::Tr("Preset name"));
          if (scenario.action == "auxiliary-context") {
            click(field);
            const auto center = items.at(field.id).rect.GetCenter();
            io.AddMousePosEvent(center.x, center.y);
            io.AddMouseButtonEvent(1, true); frame();
            io.AddMouseButtonEvent(1, false); settle();
            check(!find(ui::Tr("Assisted input...")).disabled, "assisted input context did not open");
            interaction += ", right click name field; native editor excluded";
          } else {
            const auto icon = ImHashStr("###assisted_input", 0, field.id);
            check(items.contains(icon), "assisted input icon missing");
            const auto center = items.at(icon).rect.GetCenter();
            io.AddMousePosEvent(center.x, center.y);
            for (int tick = 0; tick < 40; ++tick) frame();
            check(!tooltip_text.empty(), "assisted input tooltip missing");
            interaction += ", hover associated compatibility input icon";
          }
        }
      }
    } else if (scenario.action == "model-dropdown") {
      // The responsive production combo is used at its real narrow breakpoint.
      panel_width = 450.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      settle();
      click(find("##model"));
      check(std::ranges::any_of(items, [](const auto& entry) { return entry.second.label == "B"; }),
            "model dropdown choices missing");
      interaction = "click responsive production model combo at 450px viewport";
    } else if (scenario.action == "model-tooltip") {
      panel_width = 1400.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      settle();
      const auto target = find("A");
      io.AddMousePosEvent(target.rect.GetCenter().x, target.rect.GetCenter().y);
      for (int tick = 0; tick < 40; ++tick) frame();
      check(!tooltip_text.empty(), "model tooltip missing");
      interaction = "hover real model A control at segmented-control breakpoint";
    }
    if (scenario.action == "gpu-comparison") {
      namespace cmp = renodx::addons::dlss5::gpu_comparison;
      namespace timers = renodx::addons::dlss5::gpu_timers;
      const auto configuration_epoch = runtime::present_restore_configuration.epoch;
      const float comparison_height = find(ui::Tr("Capture baseline")).window->Size.y;
      check(find(ui::Tr("Capture comparison")).disabled, "B capture requires completed A");
      click(find(ui::Tr("Capture baseline")));
      check(timers::ComparisonActive() && !find(ui::Tr("Clear comparison")).disabled,
            "real baseline action starts a cancellable bounded capture");
      check(find(ui::Tr("Capture baseline")).disabled && find(ui::Tr("Capture comparison")).disabled,
            "capture actions cannot overlap");
      const auto fill = [&](bool baseline) {
        const uint64_t started = (baseline ? timers::comparison.baseline[1] : timers::comparison.control[1]).started_ns;
        for (uint32_t i = 0; i < cmp::SAMPLE_COUNT; ++i) {
          cmp::Sample sample{.stage = 1, .sequence = 1000u + i,
              .recorded_ns = started + cmp::STABILITY_NS + i * cmp::INTERVAL_NS,
              .valid = true, .stable = true,
              .identity = {.source_generation = 1, .device_session = 1, .queue = 1,
                  .sr_width = 2560, .sr_height = 1440, .out_width = 3840, .out_height = 2160},
              .pass_count = 2, .total_us = (baseline ? 1500.0 : 1300.0)};
          sample.completed_ns = sample.recorded_ns + 1;
          sample.passes[0] = {.id = 0, .model = 1, .width = 3840, .height = 2160,
              .output_width = 3840, .output_height = 2160, .eval_us = 700, .state = cmp::PassState::VALID};
          sample.passes[1] = {.id = 1, .model = 2, .width = (baseline ? 3840u : 2573u),
              .height = (baseline ? 2160u : 1447u), .output_width = (baseline ? 3840u : 2573u),
              .output_height = (baseline ? 2160u : 1447u), .eval_us = (baseline ? 400.0 : 200.0),
              .state = cmp::PassState::VALID};
          timers::comparison.Observe(sample, sample.completed_ns);
        }
        timers::comparison_result = timers::comparison.Results();
        settle();
      };
      fill(true);
      check(!find(ui::Tr("Capture comparison")).disabled, "completed A enables real B action");
      click(find(ui::Tr("Capture comparison")));
      fill(false);
      check(timers::comparison_result.reason == cmp::Reason::NONE
                && timers::comparison_result.stages[1].passes[1].delta_us == -200,
            "production comparison UI displays synthetic 100 to 67 percent GPU evidence");
      check(runtime::present_restore_configuration.epoch == configuration_epoch,
            "comparison actions never change processing or save presets");
      check(find(ui::Tr("Capture baseline")).window->Size.y == comparison_height,
            "comparison progress and result keep the same fixed height");
      for (const auto& timing : rendered_text) {
        if (timing.text != "0.700 ms" && timing.text != "0.400 ms" && timing.text != "0.200 ms") continue;
        for (const auto& size : rendered_text) {
          if (size.text != "3840x2160" && size.text != "2573x1447") continue;
          check(!timing.rect.Overlaps(size.rect), "GPU times and working dimensions must not overlap");
        }
      }
      interaction = "real A/B buttons; 16 synthetic completed samples per side; no game or performance claim";
    }
    if (fg_panel_snapshot || fg_vfg_snapshot || fg_dlss_mfg_snapshot) toggle_window_details(false);
    if (scenario.action.find("tooltip") == std::string::npos) {
      io.AddMousePosEvent(-100.f, -100.f);
      frame(diagnostic);
      frame(diagnostic);
    }
    if (hud_fixture) {
      const auto* foreground = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
      const auto* data = ImGui::GetDrawData();
      check(foreground->VtxBuffer.Size != 0 && data->CmdListsCount != 0
                && data->CmdLists[data->CmdListsCount - 1] == foreground,
            "F6 notice must reach the foreground mesh above the menu, not only submit hidden text");
    }
    if (scenario.action == "tab-motion") {
      check(ui::tab_motion.animating == (scenario.id == "tab-motion-mid")
                && runtime::ui_menu_page == static_cast<int>(ui::menu_navigation::Page::UPSCALING),
            "the captured actual underline distinguishes transition and stable state without delaying page content");
    }
    capture(scenario.id.c_str(), diagnostic, false);
    Json regions = Json::object();
    if (scene_quality) {
      check(!items.contains(setting_value_id(settings, runtime::kSetSceneFeed))
                && !items.contains(setting_value_id(settings, runtime::kSetUnifiedDlssSr)),
            "NR does not repeat scene discovery or SR controls");
    }
    if (scene_overview || scene_upscale) {
      auto visible = settings->InnerClipRect;
      visible.Expand(.5f);
      if (scene_overview) {
        const auto manage = find("open_presets").rect;
        const auto lite = find(ui::Tr("Lite")).rect;
        const auto custom = custom_slot_button(5).rect;
        check(manage.Max.y <= lite.Min.y && lite.Max.y <= custom.Min.y
                  && visible.Contains(manage) && visible.Contains(lite) && visible.Contains(custom),
              "official and custom slots share one visible profile selector");
        regions["game_preset"] = {settings->InnerRect.Min.x, manage.Min.y, settings->InnerRect.Max.x, custom.Max.y};
      } else {
        const auto& sr = items.at(setting_value_id(settings, runtime::kSetUnifiedDlssSr));
        const bool manual = scenario.language == 14;
        check(!sr.disabled && visible.Contains(sr.rect) && shows_temporal_text(ui::Tr("Actual render ratio"))
                  && !items.contains(setting_value_id(settings, runtime::kSetDlssSrMode))
                  && shows_temporal_text(ui::Tr("Manual override")) == manual
                  && (!manual || shows_temporal_text(ui::Tr("Native AA / DLAA")))
                  && runtime::kSetDlssSrMode.Get() == (manual ? 6.f : 0.f),
              "read-only ratio and stored override remain separate on Upscaling");
        regions["sr_control"] = {settings->InnerRect.Min.x, sr.rect.Min.y, settings->InnerRect.Max.x, sr.rect.Max.y};
      }
      check(runtime::Dx11NativeRoute() && runtime::D3D11OnlySession() && runtime::kSetSceneFeed.Get() == 1.f,
            "the same DX11 source contract is shared by all its settings pages");
    }
    if (scene_general) {
      check_scene_data(settings);
      const auto& feed = items.at(setting_value_id(settings, runtime::kSetSceneFeed));
      auto visible = settings->InnerClipRect;
      visible.Expand(.5f);
      check(runtime::Dx11NativeRoute() && runtime::D3D11OnlySession() && !feed.disabled
                && runtime::kSetSceneFeed.Get() == 1.f && visible.Contains(feed.rect)
                && !items.contains(setting_value_id(settings, runtime::kSetUnifiedDlssSr)),
            "Scene Feed remains visible on General in DX11 without duplicating SR");
      regions["scene_controls"] = {settings->InnerRect.Min.x, feed.rect.Min.y, settings->InnerRect.Max.x, feed.rect.Max.y};
    }
    if (hans_advanced) {
      const auto label = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == ui::Tr("HAnS strength");
      });
      const auto slider = items.find(setting_value_id(settings, runtime::kSetHdrHansStrength));
      check(label != rendered_text.end() && slider != items.end()
                && settings->InnerClipRect.Contains(label->rect) && settings->InnerClipRect.Contains(slider->second.rect),
            "the actual General HAnS label and slider fit the visible area");
      regions["hans_strength"] = {label->rect.Min.x, label->rect.Min.y - font_size * .4f,
          settings->InnerRect.Max.x, slider->second.rect.Max.y + font_size * .3f};
    } else if (hdr_snapshot) {
      const auto first = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == ui::Tr("SDR to HDR");
      });
      const auto last = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == hdr_receipt;
      });
      check(first != rendered_text.end() && last != rendered_text.end() && first->rect.Max.y < last->rect.Min.y
                && settings->InnerClipRect.Contains(first->rect) && settings->InnerClipRect.Contains(last->rect),
            "the HDR switch and current output fit the visible area");
      regions["sdr_hdr"] = {first->rect.Min.x, first->rect.Min.y - font_size * .4f,
                            settings->InnerRect.Max.x, last->rect.Max.y + font_size * .3f};
    }
    if (sr_snapshot) {
      check(shows_temporal_text(ui::Tr("Current SR path")) && shows_temporal_text(ui::Tr("Actual render ratio"))
                && shows_temporal_text("66.67% x 66.67%") && !shows_temporal_text(ui::Tr("Waiting for first valid frame")),
            "the captured ratio and the final successful SR call belong to the same window");
    }
    if (sr_snapshot || video_sr_snapshot) {
      // Upscaling has no NR section caption. Start each crop at its own live control.
      const auto& setting = video_sr_snapshot ? runtime::kSetVideoSrMode : runtime::kSetUnifiedDlssSr;
      const auto value = setting_value_id(settings, setting);
      auto control = items.find(value);
      if (video_sr_snapshot && control == items.end()) {
        control = items.find(ImHashStr(ui::Tr(deblur ? "Deblur only" : "Fit window or screen"), 0, value));
      }
      const auto first = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == ui::Tr(video_sr_snapshot ? "NVIDIA RTX VSR" : "DLSS Super Resolution");
      });
      // Use the value's full text rectangle so a wrapped execution order is included.
      const std::string last_value = (video_sr_snapshot ? video_sr_receipt : std::string(ui::Tr("DLSS SR preset")) + " M");
      const auto last = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == last_value;
      });
      auto visible = settings->InnerClipRect;
      visible.Expand(.5f);
      check(control != items.end() && control->second.window == settings && !control->second.disabled
                && visible.Contains(control->second.rect) && first != rendered_text.end() && last != rendered_text.end()
                && visible.Contains(first->rect) && visible.Contains(last->rect)
                && first->rect.Max.y < last->rect.Min.y && control->second.rect.Max.y < last->rect.Min.y,
            "the Upscaling control, its label and the final output receipt are visible");
      const float top = (std::min)(first->rect.Min.y, control->second.rect.Min.y);
      regions[video_sr_snapshot ? "video_sr" : "dlss_sr"] = {
          settings->InnerRect.Min.x, (std::max)(settings->InnerRect.Min.y, top - font_size * .25f),
          settings->InnerRect.Max.x, last->rect.Max.y + font_size * .3f};
    }
    if (spatial_slider_ids[0] != 0) {
      const std::array labels{"Center position X", "Center position Y", "Transition width",
                              "Center area size", "Peripheral sampling density"};
      ImRect layout_bounds;
      for (size_t index = 0; index < labels.size(); ++index) {
        const auto& slider = items.at(spatial_slider_ids[index]);
        const auto label = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == slider.window && text.text == ui::Tr(labels[index]);
        });
        check(label != rendered_text.end(), "the preview shows each localized spatial label");
        auto bounds = slider.rect;
        bounds.Add(label->rect);
        check(slider.window->InnerClipRect.Contains(bounds), "all spatial controls fit in the preview");
        layout_bounds.Add(bounds);
      }
      layout_bounds.Add(find(ui::Tr("Restore default spatial layout")).rect);
      regions["foveated_layout"] = {layout_bounds.Min.x, layout_bounds.Min.y, layout_bounds.Max.x, layout_bounds.Max.y};
    }
    if (fg_panel_snapshot) {
      const auto restart = std::ranges::find_if(rendered_text, [&](const auto& text) { return text.text == restart_line; });
      check(restart != rendered_text.end() && restart->window->InnerClipRect.Contains(restart->rect),
            "restart warning remains inside the actual settings viewport without hover");
      regions["engine_restart"] = {restart->rect.Min.x, restart->rect.Min.y, restart->rect.Max.x, restart->rect.Max.y};
      const auto& toggle = items.at(fg_switch_id);
      check(toggle.window->InnerClipRect.Contains(toggle.rect), "the production FG switch is visible in the capture");
      regions["fg_switch"] = {toggle.rect.Min.x, toggle.rect.Min.y, toggle.rect.Max.x, toggle.rect.Max.y};
      const auto label = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == toggle.window && text.text == ui::Tr("FG multiplier");
      });
      check(label != rendered_text.end(), "the capture shows the live multiplier label");
      auto bounds = label->rect;
      const auto& multiplier = runtime::kSetXeFGInterpolations;
      const auto combo = items.find(setting_value_id(toggle.window, multiplier));
      if (combo != items.end()) {
        bounds.Add(combo->second.rect);
      } else {
        for (const char* option : {"2x", "3x", "4x", "5x", "6x"}) {
          bounds.Add(items.at(multiplier_option_id(toggle.window, multiplier, option)).rect);
        }
      }
      check(toggle.window->InnerClipRect.Contains(bounds), "the live multiplier control fits in the capture");
      regions["xefg_multiplier"] = {bounds.Min.x, bounds.Min.y, bounds.Max.x, bounds.Max.y};
      std::printf("PASS production XeFG multiplier live clicks scenario=%s\n", scenario.id.c_str());
    } else if (fg_motion_snapshot) {
      regions["motion_settings"] = {motion_bounds.Min.x, motion_bounds.Min.y, motion_bounds.Max.x, motion_bounds.Max.y};
    } else if (amd_flow_snapshot) {
      regions["amd_flow_feedback"] = {motion_bounds.Min.x, motion_bounds.Min.y, motion_bounds.Max.x, motion_bounds.Max.y};
    } else if (fg_monitor_snapshot) {
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      check(monitor != nullptr && monitor->Active, "passive F11 remains visible in the captured frame");
      regions["runtime_monitor"] = {monitor->Pos.x, monitor->Pos.y,
          monitor->Pos.x + monitor->Size.x, monitor->Pos.y + monitor->Size.y};
    }
    if (edit_reuse_snapshot) {
      check(items.contains(edit_reuse_toggle_id), "x2 capture retains its production switch");
      ImRect bounds = items.at(edit_reuse_toggle_id).rect;
      for (const char* key : {ui::text::kEditReuseCompatibility, ui::text::kEditReuseRequirements, ui::text::kEditReuseFallback}) {
        const auto text = std::ranges::find_if(rendered_text, [&](const auto& entry) { return entry.text == ui::Tr(key); });
        check(text != rendered_text.end(), "x2 capture includes every compatibility and fallback paragraph");
        bounds.Add(text->rect);
      }
      check(bounds.Min.y >= 0.f && bounds.Max.y <= panel_height, "x2 explanation is inside the settled capture");
      regions["edit_reuse"] = {(std::max)(0.f, bounds.Min.x - 4.f), bounds.Min.y - 4.f,
          (std::min)(panel_width, bounds.Max.x + 4.f), bounds.Max.y + 4.f};
    }
    if (scenario.action == "gpu-pass-diagnostics") {
      ImRect metrics(ImVec2(panel_width, panel_height), ImVec2(0.f, 0.f));
      bool inside = false;
      bool skipped = false;
      bool replayed = false;
      for (const auto& text : rendered_text) {
        if (text.text.starts_with("Pre-FG independent-resolution pair:")) inside = true;
        if (!inside) continue;
        metrics.Add(text.rect);
        skipped |= text.text.find("Pass 3: Not executed") != std::string::npos;
        replayed |= text.text.find("Rejected: command list replayed") != std::string::npos;
        if (replayed) break;
      }
      check(inside && skipped && replayed, "GPU diagnostics must draw valid, unexecuted and rejected samples");
      regions["gpu_pass_metrics"] = {metrics.Min.x - 4.f, metrics.Min.y - 4.f,
                                     (std::min)(panel_width, metrics.Max.x + 4.f), metrics.Max.y + 4.f};
    }
    for (auto* window : ImGui::GetCurrentContext()->Windows) {
      if (!window->Active) continue;
      if (scenario.action == "gpu-comparison" && std::strstr(window->Name, "/gpu_comparison_") != nullptr) {
        regions["gpu_comparison"] = {window->Pos.x, window->Pos.y,
            window->Pos.x + window->Size.x, window->Pos.y + window->Size.y};
      }
      std::string name;
      if (is_menu_settings_window(window)) name = "page_body";
      if ((window->Flags & ImGuiWindowFlags_Popup) != 0
          && std::strstr(window->Name, "nr_preset_manager") != nullptr
          && (window->Flags & ImGuiWindowFlags_ChildWindow) == 0) name = "library";
      if (!name.empty()) {
        const float bottom = (name == "page_body" && long_page
            ? (std::min)(window->InnerRect.Max.y, window->DC.CursorMaxPos.y + window->WindowPadding.y)
            : window->Pos.y + window->Size.y);
        regions[name] = {window->Pos.x, window->Pos.y, window->Pos.x + window->Size.x, bottom};
      }
    }
    for (const auto& [name, rect] : snapshot_regions) {
      regions[name] = {(std::max)(0.f, rect.Min.x - 4.f), (std::max)(0.f, rect.Min.y - 4.f),
                       (std::min)(panel_width, rect.Max.x + 4.f), (std::min)(panel_height, rect.Max.y + 4.f)};
    }
    if (draw_scene_report) {
      const auto bounds = snapshot_regions.at("scene_report");
      check(bounds.Min.x >= 0.f && bounds.Max.x <= panel_width && bounds.Min.y >= 0.f && bounds.Max.y <= panel_height
                && !runtime::issue_report::worker_active.load(), "the complete report panel is visible without starting a worker");
      if (rules_snapshot) {
        const auto shows = [&](const char* text) {
          return std::ranges::any_of(rendered_text, [&](const auto& item) { return item.text.find(text) != std::string::npos; });
        };
        char current[128]{}, pending[128]{};
        std::snprintf(current, sizeof(current), ui::Tr(ui::text::kUpdateCurrentVersion), "12");
        std::snprintf(pending, sizeof(pending), ui::Tr("Version %s takes effect on the next launch."), "13");
        check(shows(current) && shows(pending) && shows("Bridge") && shows("Carrier")
                  && shows(ui::Tr("Direct read available")) && shows(ui::Tr("Learning"))
                  && shows(ui::Tr("Check game settings")) && shows("TAA")
                  && !find("community_contribute").disabled,
              "expanded rule details include the route, state, versions and qualified settings advice");
      } else {
        const auto& editor = report_ui::editor;
        const auto* draft = editor.fallback ? ui::text::kReportPlainIssue : "Open GitHub draft";
        check(!find("##compatibility_game").disabled && !find("##compatibility_notes").disabled
                  && !find(ui::Tr("Include local rules")).disabled && !find("##compatibility_preview").disabled
                  && !find(ui::Tr("Save JSON locally")).disabled && !find(ui::Tr(draft)).disabled,
              "the report remains editable and shows both manual export choices");
      }
    }
    if (updates_snapshot) {
      check(snapshot_regions.contains("updates") && snapshot_regions.at("updates").Max.y <= panel_height,
            "the captured update panel fits within the fixture viewport");
    }
    if (carrier_snapshot) {
      const auto selector = find("##driver_profile");
      const auto& clip = selector.window->InnerClipRect;
      check(!selector.disabled && clip.Contains(selector.rect) && clip.Contains(snapshot_regions.at("carrier_controls")),
            "the Carrier controls fit inside the captured viewport");
      for (const char* label : {"Carrier queue limit (frames)", "DLSS SR at Present", "Driver profile",
                                "VRR policy", "Driver V-Sync", "Driver FPS limit", "Depth precision",
                                "Preserve source resolution", "Game queue limit (frames)", "Game V-Sync"}) {
        check(shows_temporal_text(ui::Tr(label)), "the production Carrier panel shows each complete translated row label");
      }
      const bool active = scenario.language == 1;
      check(shows_temporal_text("1920x1080 -> 3840x2160 · NR x1 -> DLSS SR") == active
                && shows_temporal_text(ui::Tr("DLSS SR depth and motion")) == active
                && shows_temporal_text(std::string(ui::Tr("Current depth or flat plane")) + " · " + ui::Tr("NVIDIA Optical Flow")) == active
                && shows_temporal_text(ui::Tr("Waiting for first valid frame")) != active,
            "the Carrier SR panel distinguishes a simulated base-frame receipt from an unattached output");
      const auto queue_id = setting_value_id(selector.window, runtime::kSetCarrierQueueLimit);
      for (const char* value : {"1", "2"}) {
        const auto& item = items.at(ImHashStr(value, 0, queue_id));
        check(!item.disabled && clip.Contains(item.rect), "both queue depth buttons are visible and enabled");
      }
      check(carrier_panel->observed == 0 ? shows_temporal_text(ui::Tr("Pending confirmation"))
                                        : shows_temporal_text(std::string(ui::Tr("Current")) + "  " + std::to_string(carrier_panel->observed)),
            "the captured queue status corresponds to the selected synthetic readback");
    }
    if (!scenario.doc_role.empty()) {
      const std::string region = (scenario.doc_role == "gpu-comparison" ? "gpu_comparison"
                                  : scenario.doc_role == "dlss-sr" ? "dlss_sr"
                                  : scenario.doc_role == "video-sr" ? "video_sr"
                                  : scenario.doc_role == "sdr-hdr" ? "sdr_hdr"
                                  : scenario.doc_role == "results" ? "result_controls"
                                  : scenario.doc_role == "updates" ? "updates"
                                  : scenario.doc_role == "presets" ? "library" : "page_body");
      check(regions.contains(region), "documentation semantic crop region missing");
      regions["doc"] = regions[region];
      if (scenario.doc_role == "fg-route") {
        const auto* host = find("open_fg_diagnostics").window;
        const auto title = std::ranges::find_if(rendered_text, [&](const auto& item) {
          return item.window == host && item.text == ui::Tr("FG algorithm");
        });
        const auto action = ImHashStr("###restore_fg_output", 0, ImHashStr("fg_method_group", 0, host->ID));
        check(title != rendered_text.end() && items.contains(action), "FG algorithm and output method share a documentation crop");
        regions["doc"][1] = title->rect.Min.y - font_size * 0.3f;
        regions["doc"][3] = items.at(action).rect.Max.y + font_size * 0.3f;
      }
      if (scenario.doc_role == "quality") {
        bool appearance_boundary = false;
        for (const auto& text : rendered_text) {
          if (text.window == settings && text.text == ui::Tr("Appearance & result")) {
            regions["doc"][3] = text.rect.Min.y - font_size * 0.25f;
            appearance_boundary = true;
            break;
          }
        }
        check(appearance_boundary, "quality crop requires the real appearance section boundary");
      } else if (scenario.doc_role.starts_with("theme-")) {
        check(regions.contains("model_primary"), "documentation model control region missing");
        regions["doc"][3] = regions["model_primary"][3];
      } else if (scenario.doc_role == "multipass") {
        check(regions.contains("chain") && regions.contains("pass_editor"), "documentation chain/editor region missing");
        ImRect feature_bounds(ImVec2(panel_width, panel_height), ImVec2(0.f, 0.f));
        for (const char* name : {"chain", "pass_editor", "result_controls"}) {
          check(regions.contains(name), "documentation pass feature region missing");
          feature_bounds.Add(ImVec2(regions[name][0].get<float>(), regions[name][1].get<float>()));
          feature_bounds.Add(ImVec2(regions[name][2].get<float>(), regions[name][3].get<float>()));
        }
        bool heading_found = false;
        for (const auto& text : rendered_text) {
          if (text.window == settings && text.text == ui::Tr("Execution chain")) {
            feature_bounds.Add(ImVec2(text.rect.Min.x, text.rect.Min.y - 4.f));
            heading_found = true;
            break;
          }
        }
        check(heading_found, "multipass crop requires its section heading above pass count");
        regions["doc"] = {feature_bounds.Min.x, feature_bounds.Min.y, feature_bounds.Max.x, feature_bounds.Max.y};
      }
      check(regions["doc"][2].get<float>() > regions["doc"][0].get<float>()
                && regions["doc"][3].get<float>() > regions["doc"][1].get<float>(), "documentation crop is empty");
      check(regions["doc"][0].get<float>() >= 0.f && regions["doc"][1].get<float>() >= 0.f
                && regions["doc"][2].get<float>() <= panel_width && regions["doc"][3].get<float>() <= panel_height,
            "documentation semantic crop extends outside the capture");
    }
    const char* actual_page_slugs[] = {"overview", "neural-rendering", "diagnostics", "general", "frame-generation", "upscaling"};
    Json entry{{"id", scenario.id}, {"file", scenario.id + ".json"}, {"page", runtime::ui_menu_page},
               {"page_slug", actual_page_slugs[std::clamp(runtime::ui_menu_page, 0, 5)]},
               {"category", (long_page ? "pages" : "interactions")}, {"state", scenario.action},
               {"theme", ui::CurrentTheme().slug}, {"language", scenario.language},
               {"language_code", ui::kLanguages[scenario.language - 1].code},
               {"font_size", font_size}, {"width", static_cast<int>(panel_width)}, {"height", static_cast<int>(panel_height)},
               {"kind", (long_page ? "full-page" : "viewport")}, {"interaction", interaction},
               {"regions", regions}, {"checks", {{"synthetic", true}, {"capture_bounds", true}}}};
    if (round_five_monitor) {
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      regions["runtime_monitor"] = {monitor->Pos.x, monitor->Pos.y,
          monitor->Pos.x + monitor->Size.x, monitor->Pos.y + monitor->Size.y};
      entry["regions"] = regions;
      entry["monitor"] = {{"synthetic", true}, {"passes", scenario.monitor_passes},
          {"detailed", scenario.monitor_detailed}, {"minimal", scenario.monitor_minimal}, {"trends", scenario.monitor_trends},
          {"background_opacity", scenario.monitor_opacity}, {"history_seconds", 30}};
    }
    if (long_page) entry["checks"]["zero_scroll"] = true;
    if (draw_scene_report) {
      entry["checks"][rules_snapshot ? "rule_versions_routes_and_advice" : "report_edit_and_redaction"] = true;
    }
    if (carrier_snapshot) {
      entry["checks"]["carrier_queue_pending_match_and_mismatch"] = true;
      entry["checks"]["driver_profile_selection_and_editability"] = true;
      entry["checks"]["source_settings_source_ack_and_restart"] = true;
      entry["carrier"] = {{"synthetic", true}, {"queue_requested", runtime::carrier_queue_limit.load()},
                          {"queue_observed", (carrier_panel->observed ? Json(carrier_panel->observed) : Json(nullptr))},
                          {"present_sr", (carrier_sr_fixture.state == video::State::ACTIVE ? "active" : "not_attached")},
                          {"endpoint", (ui::driver_settings::state.endpoint == driver::Endpoint::SOURCE ? "source" : "output")}};
    }
    if (fg_panel_snapshot) {
      entry["checks"]["real_ui_save_and_revert"] = true;
      entry["checks"]["restart_survives_navigation"] = true;
      entry["checks"]["xefg_multiplier_live_clicks_and_ini"] = true;
      entry["frame_generation"] = {{"synthetic", true}, {"saved_engine", "Intel XeSS-FG"},
                                     {"current_engine", "AMD FSR"}, {"xefg_multiplier", 3}, {"observed_display", false}};
    } else if (fg_mfg_vfg_snapshot) {
      entry["checks"]["dlss_mfg_vfg_color_only_quality_and_group"] = true;
      if (fg_mfg_frayxel_snapshot) entry["checks"]["frayxel_quality_and_actual_group"] = true;
    } else if (fg_dlss_mfg_snapshot) {
      entry["checks"]["dlss_mfg_model_and_multiplier_live_choices"] = true;
      entry["checks"]["driver_profile_ui_mock_roundtrip_and_independent_limits"] = true;
    } else if (fg_vfg_snapshot) {
      entry["checks"]["vfg_live_choices_and_window_receipts"] = true;
      entry["checks"]["engine_settings_follow_selection"] = true;
    } else if (fg_motion_snapshot) {
      entry["checks"]["motion_choice_order_and_ini"] = true;
      entry["checks"]["unclipped_motion_labels"] = true;
    } else if (amd_flow_snapshot) {
      entry["checks"]["amd_flow_quality_status"] = true;
      entry["checks"]["amd_flow_consumer_and_diagnostics"] = true;
    } else if (fg_monitor_snapshot) {
      entry["checks"]["base_fps_without_display_claim"] = true;
      entry["checks"]["accepted_rate_pending"] = true;
      entry["frame_generation"] = {{"synthetic", true}, {"application_fps", 45},
                                     {"observed_accepted_output", false}, {"observed_display", false}};
    }
    if (round_seven) {
      entry["editor"] = {{"passes", scenario.passes}, {"selected_pass", scenario.selected_pass + 1},
                           {"configuration_commit", sr_snapshot || video_sr_snapshot || hdr_snapshot}, {"production_overlay", true}};
    }
    if (cross_stage) {
      const auto plan = runtime::RequestedStagePlan();
      entry["plan"] = {{"requested", Json::array()}, {"models", Json::array()},
                        {"valid", plan.valid}, {"reason", renodx::addons::dlss5::stage_plan::ReasonText(plan.reason)},
                        {"execution_confirmed", false}};
      for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
        entry["plan"]["requested"].push_back(renodx::addons::dlss5::stage_plan::Name(plan.requested[pass]));
        entry["plan"]["models"].push_back(pass == 0 ? runtime::preset.load() : runtime::pass_preset[pass - 1].load());
      }
    }
    if (!scenario.doc_role.empty()) entry["doc_role"] = scenario.doc_role;
    if (scenario.action == "preset-export") {
      entry["limitations"] = {"Metadata/export options viewport; use Full preset-export-actions for the scrolled final action."};
    }
    std::ifstream input(scenario.id + ".json");
    Json mesh;
    input >> mesh;
    check(input.good() || input.eof(), "snapshot mesh metadata read failed");
    mesh["regions"] = regions;
    mesh["width"] = static_cast<int>(panel_width);
    mesh["height"] = static_cast<int>(panel_height);
    mesh["snapshot"] = entry;
    if (!scenario.doc_role.empty()) mesh["doc_role"] = scenario.doc_role;
    std::ofstream output(scenario.id + ".json", std::ios::trunc);
    output << mesh;
    output.close();
    check(static_cast<bool>(output), "snapshot mesh metadata write failed");
    registry["captures"].push_back(entry);
    if (spatial_slider_ids[0] != 0) runtime::kSetFoveatedEnabled.Commit(0.f);
    if (fg_monitor_snapshot && scenario.language == 1) {
      // Use the same production overlay fixture after capturing the rate warm-up state.
      static struct {
        IDXGISwapChain4* frontend = nullptr;
        HWND window = nullptr;
        uint64_t generation = 0;
        fixture_rate::AcceptedOutputRate physical_rate;
        UINT physical_ordinal = 0;
        int64_t sampled_ns = 0;
        unsigned intervals = 0, accepted = 0, mismatches = 0;
      } calls;
      constexpr uint64_t generation = 7;
      const auto window = reinterpret_cast<HWND>(&fg_runtime->window);
      calls = {.frontend = reinterpret_cast<IDXGISwapChain4*>(fg_runtime->output.swapchain),
               .window = window, .generation = generation};
      auto module = std::make_shared<temporal_client::Module>();
      module->accepted_output_dxgi = +[](IDXGISwapChain4* frontend, HWND hwnd, uint64_t current, bool attached,
                                         double* rate) noexcept {
        ++calls.accepted;
        if (frontend != calls.frontend || hwnd != nullptr || current != calls.generation || attached || rate == nullptr) {
          ++calls.mismatches;
          return false;
        }
        const auto sampled_rate = calls.physical_rate.Read(calls.sampled_ns);
        if (!sampled_rate.has_value()) return false;
        *rate = *sampled_rate;
        return true;
      };
      module->read_display_intervals_dxgi = +[](IDXGISwapChain4* frontend, HWND hwnd, uint64_t current,
                                               fixture_rate::DisplayIntervals* intervals) noexcept {
        ++calls.intervals;
        if (frontend != calls.frontend || hwnd != calls.window || current != calls.generation || intervals == nullptr) {
          ++calls.mismatches;
          return;
        }
        *intervals = {.samples = 12, .p50_ms = 5., .p95_ms = 17.};
      };
      std::shared_ptr<temporal_client::Module> saved_module;
      {
        std::unique_lock lock(temporal_client::modules.mutex);
        saved_module = std::exchange(temporal_client::modules.current, std::move(module));
      }
      const auto owner_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      fg_panel::Runtime saved_owner;
      namespace backend = renodx::addons::dlss5::temporal_backend;
      std::optional<backend::standalone_xefg_present::Diagnostics> saved_diagnostics;
      uint64_t saved_generation = 0;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        saved_owner = stream.temporal_fg_ui;
        saved_generation = std::exchange(stream.temporal_fg_cadence.application_generation, generation);
        stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_XEFG;
        stream.temporal_fg_ui.installed_engine = fg_panel::Engine::INTEL_XEFG;
        saved_diagnostics = std::exchange(stream.temporal_xefg_ui,
            backend::standalone_xefg_present::Diagnostics{.pacing_owner = backend::PacingOwner::INTEL_SDK});
      }
      const auto saved_page = runtime::ui_menu_page;
      const auto saved_window = std::exchange(fg_runtime->window, window);
      const auto saved_monitor_state = runtime::ui_runtime_monitor_state;
      const auto* saved_monitor_view = runtime::ui_monitor_view;
      const auto saved_fg_status = runtime::present_streams.at(owner_key).temporal_fg_status;
      const auto saved_fg_status_ns = runtime::present_streams.at(owner_key).temporal_fg_status_ns;
      const auto saved_vfg_source = runtime::present_streams.at(owner_key).temporal_vfg_source;
      const auto saved_vfg_pacing = runtime::present_streams.at(owner_key).temporal_vfg_pacing;
      const bool saved_monitor_requested = runtime::monitor_requested.exchange(false);
      const bool saved_hud_fixture = std::exchange(independent_hud_fixture, false);
      const auto publish_batch = [&](uint64_t source, UINT interpolations, bool have_sample = true) {
        if (have_sample) {
          // Model the physical counter advancing on each accepted I and B.
          for (UINT index = 0; index <= interpolations; ++index) ++calls.physical_ordinal;
          calls.sampled_ns += 100'000'000;
          calls.physical_rate.Observe(calls.physical_ordinal, calls.sampled_ns);
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(owner_key);
          stream.temporal_epoch = calls.generation;
          stream.temporal_source.pair.current.source.sequence = source;
        }
        const backend::WindowReceiptDx12 receipt{
            .result = interpolations != 0 ? backend::WindowResult::READY : backend::WindowResult::WARMING,
            .source_epoch = calls.generation, .source_sequence = source,
            .first_color_read_submitted = true, .generation_scheduled = interpolations != 0};
        bool attached = false;
        runtime::PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(calls.frontend), calls.generation,
            receipt, S_OK, have_sample ? std::optional<uint64_t>(calls.physical_ordinal) : std::nullopt,
            0., -1, 0, &attached);
        check(attached, "the physical count follows the registered application's real submitted callback");
      };
      const auto publish_groups = [&](UINT interpolations) {
        const auto start = std::chrono::steady_clock::now();
        for (uint64_t source = 1; source <= 7; ++source) {
          std::this_thread::sleep_until(start + std::chrono::milliseconds(100 * (source - 1)));
          publish_batch(source, interpolations);
        }
      };
      // The physical counter proves accepted cadence; the presenter separately
      // publishes a completed B/I group receipt for a discrete multiplier.
      const auto set_live_group = [&](bool enabled, uint32_t delivered) {
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& observed = *runtime::present_streams.at(owner_key).temporal_xefg_ui;
          observed.live_rate = enabled;
          observed.delivered_multiplier = delivered;
        }
        std::this_thread::sleep_for(std::chrono::nanoseconds(runtime::kIndependentHeadlineRefreshNs));
        settle();
      };
      const auto check_accepted = [&](double expected) {
        const auto& monitor = runtime::monitor_snapshot.monitor;
        check(std::exchange(calls.accepted, 0u) > 0 && monitor.output_rates.accepted_output_fps.has_value()
                  && std::abs(*monitor.output_rates.accepted_output_fps - expected) < 0.001
                  && monitor.summary.fps == std::to_string(std::lround(expected))
                  && std::string_view(monitor.summary.fps_label) == "Submitted FPS"
                  && std::string_view(monitor.summary.fps_tip) == "Physically accepted FPS",
              "visible UI routes keep the independent accepted FPS on its existing submission source");
      };
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::UNCONFIRMED;
      }
      publish_batch(1, 0, false);
      independent_hud_fixture = true;
      runtime::monitor_requested = true;
      settle();
      {
        const auto& monitor = runtime::monitor_snapshot.monitor;
        check(monitor.output_rates.accepted_output_owner && monitor.summary.fps.empty()
                  && monitor.summary.fg == ui::Tr("Pending confirmation")
                  && monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
              "empty independent evidence has no headline and projects unconfirmed pacing");
      }
      independent_hud_fixture = false;
      runtime::monitor_requested = false;
      calls.intervals = 0;
      publish_groups(0);
      for (const auto page : {ui::menu_navigation::Page::OVERVIEW, ui::menu_navigation::Page::NEURAL_RENDERING}) {
        runtime::ui_menu_page = static_cast<int>(page);
        settle();
        check(calls.intervals == 0, "Home Quality and Multi-Pass do not renew display intervals with F11 hidden");
        check_accepted(10.);
      }
      runtime::ui_menu_page = static_cast<int>(ui::menu_navigation::Page::FRAME_GENERATION);
      settle();
      check(std::exchange(calls.intervals, 0u) > 0 && calls.mismatches == 0,
            "Home Frame generation renews display intervals for the exact attached frontend, window and generation");
      check_accepted(10.);

      independent_hud_fixture = true;
      runtime::monitor_requested = true;
      settle();
      check(calls.intervals == 0 && calls.mismatches == 0,
            "passive F11 does not read display intervals");
      check_accepted(10.);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation"),
            "an independently accepted base proves a rate but no FG multiplier");

      const auto routed = fixture_rate::RegisterXeFGOutput(0xF11201, fg_runtime->output.device, 0xF11202,
          fg_runtime->output.swapchain);
      check(routed && routed.swapchain != fg_runtime->output.swapchain && runtime::MatchRuntimeOutput(&*fg_runtime) == routed,
            "the same registered application buffer can resolve to a separate SDK view");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        stream.application_output = routed;
      }
      ++calls.generation;
      calls.physical_rate = {};
      publish_batch(1, 0, false);
      settle();
      check(runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner
                && runtime::monitor_snapshot.monitor.summary.fps.empty()
                && runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation"),
            "the SDK view retains independent ownership through a generation change and drops the old rates");
      publish_groups(2);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::INTEL_SDK;
      }
      settle();
      check_accepted(30.);
      {
        const auto& monitor = runtime::monitor_snapshot.monitor;
        check(monitor.summary.fg == ui::Tr("Pending confirmation")
                  && !monitor.output_rates.xefg_applied_multiplier
                  && std::abs(monitor.output_rates.accepted_multiplier - 3.) < .05
                  && monitor.summary.fg_tip.find("Observed ~3.0x") != std::string::npos,
              "the rolling 3x acceptance ratio stays diagnostic until a complete group is confirmed");
      }
      set_live_group(true, 3);
      check(runtime::monitor_snapshot.monitor.summary.fg == "3x"
                && runtime::monitor_snapshot.monitor.output_rates.xefg_applied_multiplier == 3u
                && runtime::monitor_snapshot.monitor.output_rates.accepted_multiplier == 0.,
            "the independent presenter's confirmed B and two I group reaches the production F11 multiplier");
      check(runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::INTEL_SDK,
            "F11 projects the current Intel window's submitted pacing owner");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::UNCONFIRMED;
      }
      settle();
      check(runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "a reset removes the old SDK label on the next F11 draw");

      set_live_group(false, 0);
      ++calls.generation;
      calls.physical_rate = {};
      publish_batch(1, 0, false);
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fps.empty()
                && runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "the same output view cannot keep the prior buffer generation's headline or multiplier");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::NEXUS;
      }
      publish_groups(3);
      settle();
      check_accepted(40.);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation"),
            "accepted 4x cadence alone cannot inherit a previous confirmed multiplier");
      set_live_group(true, 4);
      check(runtime::monitor_snapshot.monitor.summary.fg == "4x"
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::NEXUS,
            "a matching Nexus complete group supplies the 4x F11 pacing owner");
      set_live_group(false, 0);

      const auto set_dynamic_receipt = [&](backend::standalone_xefg::DynamicStatus receipt) {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& observed = *runtime::present_streams.at(owner_key).temporal_xefg_ui;
        observed.pacing_owner = backend::PacingOwner::INTEL_SDK;
        observed.dynamic = receipt;
      };
      const auto saved_dynamic_xefg = runtime::independent_xefg_dynamic.exchange(1);
      set_dynamic_receipt({.intent = 5, .desired = 2, .last_confirmed = 4});
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "F11 does not use the saved 4x or its retained global owner on a new Auto-2x intent");
      set_dynamic_receipt({.intent = 5, .source_epoch = 1, .source_sequence = 8, .desired = 2,
          .last_confirmed = 4, .multiplier_seen = 2, .accepted_mask = 1,
          .delivery = backend::standalone_xefg::DynamicDelivery::BASE_ONLY});
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Base frames only")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "F11 reports the newly accepted B separately until its selected multiplier has its own I");
      set_dynamic_receipt({.intent = 5, .source_epoch = 1, .source_sequence = 9, .desired = 2,
          .applied = 2, .last_confirmed = 2, .multiplier_seen = 2, .accepted_mask = 3,
          .delivery = backend::standalone_xefg::DynamicDelivery::CONFIRMED,
          .first_owner = backend::PacingOwner::NEXUS});
      std::this_thread::sleep_for(std::chrono::nanoseconds(runtime::kIndependentHeadlineRefreshNs));
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == "2x"
                && runtime::monitor_snapshot.monitor.output_rates.accepted_multiplier == 0.
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::NEXUS,
            "F11 uses the current paired physical receipt and matching pacing owner, not the older 4x rate");
      set_dynamic_receipt({.intent = 7, .source_epoch = 1, .source_sequence = 11, .desired = 6,
          .applied = 6, .last_confirmed = 6, .multiplier_seen = 6, .accepted_mask = 3,
          .delivery = backend::standalone_xefg::DynamicDelivery::CONFIRMED,
          .first_owner = backend::PacingOwner::NEXUS});
      set_live_group(true, 0);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "Auto can learn from B and I1 but F11 waits for all five generated phases before displaying 6x");
      set_live_group(true, 6);
      check(runtime::monitor_snapshot.monitor.summary.fg == "6x",
            "F11 displays a complete 6x group rather than a rolling average");
      runtime::independent_xefg_dynamic.store(0);
      set_live_group(true, 1);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Base frames only"),
            "fixed XeFG uses the same group receipt and labels transition bases explicitly");
      runtime::independent_xefg_dynamic.store(saved_dynamic_xefg);
      set_dynamic_receipt({});
      set_live_group(false, 0);
      publish_groups(3);
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation"),
            "returning to fixed XeFG waits for a new complete group");
      set_live_group(true, 4);
      check(runtime::monitor_snapshot.monitor.summary.fg == "4x",
            "a fresh complete group restores the normal fixed XeFG readout");
      std::puts("PASS F11 XeFG Auto pending, base-only and physical confirmation");

      constexpr uintptr_t other_window = 0xF11203;
      constexpr uintptr_t other_native = 0xF11204;
      const std::array<uintptr_t, 1> primary_buffer{fg_runtime->buffers[0].handle};
      constexpr std::array<uintptr_t, 1> unrelated_buffer{0xF11205};
      fixture_rate::RegisterPresentOutput(other_window, routed.device, fg_runtime->output.swapchain, unrelated_buffer);
      check(!fixture_rate::FindPresentColorOwnerForRoute(routed)
                && runtime::MatchRuntimePresentOwner(&*fg_runtime).owner == fg_runtime->output,
            "two registrations can resolve to one SDK view while the current HUD backbuffer identifies just one");
      settle();
      check_accepted(40.);
      fixture_rate::RegisterPresentOutput(other_window, routed.device, fg_runtime->output.swapchain, primary_buffer);
      settle();
      check(!runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner,
            "an ambiguous HUD backbuffer cannot borrow the last independent output sampler");
      // Unlink the secondary registration so its teardown leaves the primary SDK view in place.
      fixture_rate::RegisterPresentOutput(other_window, routed.device, other_native, unrelated_buffer);
      fixture_rate::DestroyPresentOutput(other_window);
      settle();
      check_accepted(40.);

      const auto replacement_view = fixture_rate::RegisterXeFGOutput(routed.swapchain, routed.device, routed.view,
          fg_runtime->output.swapchain);
      settle();
      check(replacement_view != routed && !runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner,
            "reusing an SDK view address cannot read results from its retired generation");
      fixture_rate::ReleaseXeFGOutput(replacement_view);
      const std::array<uintptr_t, 1> other_buffer{fg_runtime->buffers[1].handle};
      fixture_rate::RegisterPresentOutput(fg_runtime->output.swapchain, fg_runtime->output.device,
          fg_runtime->output.swapchain, primary_buffer);
      fixture_rate::RegisterPresentOutput(other_window, fg_runtime->output.device, other_native, other_buffer);
      settle();
      check(!runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner,
            "the new application registration cannot read the retired SDK view's counts");
      fg_runtime->current_buffer = 1;
      settle();
      check(!runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner
                && runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && !runtime::monitor_snapshot.monitor.fg_pacing_owner && calls.mismatches == 0,
            "a same-device window cannot borrow an independent rate or pacing label");
      fg_runtime->current_buffer = 0;
      fixture_rate::DestroyPresentOutput(other_window);
      std::puts("PASS F11 independent output counts and application/SDK identity");

      const auto vfg_output = runtime::MatchRuntimeOutput(&*fg_runtime);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        stream.application_output = vfg_output;
        stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_VFG;
        stream.temporal_fg_ui.installed_engine = fg_panel::Engine::NVIDIA_VFG;
      }
      ++calls.generation;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_vfg_source.buffer_generation = calls.generation;
      }
      calls.physical_rate = {};
      publish_groups(1);
      const backend::VfgStatusDxgi vfg{.availability = backend::VfgAvailability::READY, .multiplier = 3,
                                      .generation = 1, .generated_presents = 7};
      const backend::VfgPacingDxgi vfg_pacing{.generation = vfg.generation, .owner = backend::PacingOwner::NEXUS};
      runtime::PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(calls.frontend), calls.generation,
          {.result = backend::WindowResult::WARMING}, S_OK, {}, 0., -1, 0, nullptr, &vfg, nullptr, nullptr, &vfg_pacing);
      settle();
      check_accepted(20.);
      check(runtime::monitor_snapshot.monitor.summary.fg == "3x"
                && runtime::monitor_snapshot.monitor.output_rates.accepted_multiplier == 0.,
            "the F11 overlay keeps the applied 3x mode and the lower physical output rate separate");
      const auto* vfg_monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      check(vfg_monitor != nullptr && std::ranges::any_of(rendered_text, [&](const auto& text) {
        return text.window == vfg_monitor && text.text == ui::Tr("Nexus pacing");
      }), "passive F11 shows Nexus pacing alongside the applied VFG multiplier");
      check(vfg_monitor != nullptr && std::ranges::any_of(rendered_text, [&](const auto& text) {
        return text.window == vfg_monitor && text.text == ui::Tr("FG");
      }), "the Frame Generation card keeps its own title");

      const fg_panel::DlssMfgChoice mfg_vfg{fg_panel::kDlssMfgVfgModel, 5u};
      const auto saved_mfg = runtime::dlss_mfg_startup.exchange(mfg_vfg);
      const auto saved_dynamic_vfg = runtime::independent_vfg_dynamic.exchange(1);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& active = runtime::present_streams.at(owner_key).temporal_fg_ui;
        active.owner = fg_panel::Owner::NEXUS_DLSS_MFG;
        active.installed_engine = fg_panel::Engine::NVIDIA_DLSS_MFG;
        active.dlss = mfg_vfg;
      }
      const auto publish_vfg_group = [&](uint64_t generation) {
        const backend::VfgPacingDxgi pacing{.generation = generation, .owner = backend::PacingOwner::STREAMLINE};
        runtime::PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(calls.frontend), calls.generation,
            {.result = backend::WindowResult::WARMING}, S_OK, {}, 0., -1, 0, nullptr, &vfg, nullptr, nullptr, &pacing);
        settle();
      };
      publish_vfg_group(vfg.generation + 1);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "a stale Streamline group cannot confirm VFG from its cumulative counter");
      publish_vfg_group(vfg.generation);
      check(runtime::monitor_snapshot.monitor.summary.fg == "3x"
                && runtime::monitor_snapshot.monitor.output_rates.vfg_applied_multiplier == 3u
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::STREAMLINE,
            "F11 uses the current VFG group even with a different DLSS MFG request and standalone Dynamic enabled");
      runtime::independent_vfg_dynamic.store(saved_dynamic_vfg);
      runtime::dlss_mfg_startup.store(saved_mfg);

      runtime::monitor_requested = saved_monitor_requested;
      independent_hud_fixture = saved_hud_fixture;
      runtime::ui_runtime_monitor_state = saved_monitor_state;
      runtime::ui_monitor_view = saved_monitor_view;
      runtime::ui_menu_page = saved_page;
      fg_runtime->window = saved_window;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        stream.temporal_fg_ui = saved_owner;
        stream.temporal_fg_cadence.application_generation = saved_generation;
        stream.temporal_xefg_ui = std::move(saved_diagnostics);
        stream.temporal_vfg_status.reset();
        stream.temporal_vfg_source = saved_vfg_source;
        stream.temporal_vfg_pacing = saved_vfg_pacing;
        stream.temporal_fg_status = saved_fg_status;
        stream.temporal_fg_status_ns = saved_fg_status_ns;
      }
      {
        std::unique_lock lock(temporal_client::modules.mutex);
        temporal_client::modules.current = std::move(saved_module);
      }
    }
    if (scenario.action.starts_with("slot-") || scenario.action == "official-context") {
      profile::state = profile_state_before;
      profile::active = -1;
      profile::observed_snapshot = profile::Snapshot();
    }
    monitor_fixture = nullptr;
    synthetic_monitor_standalone = false;
    synthetic_monitor_independent = false;
    synthetic_monitor_summary_width = 0.f;
    update_fixture = nullptr;
    update_highlights_fixture = nullptr;
    if (draw_scene_report) {
      draw_scene_report = {};
      if (rules_snapshot) {
        report_feed::Forget(report_output->output);
        report_output.reset();
        report_db::view_provider = previous_provider;
        report_feed::enabled = previous_feed;
      } else {
        report_ui::editor = {};
        runtime::issue_report::step = report_ui::Step::kClosed;
      }
    }
    if (carrier_snapshot) {
      carrier_panel.reset();
      carrier_sr_fixture = {};
      ui::driver_settings::state = std::move(*saved_carrier_state);
    }
    hud_fixture = false;
    independent_hud_fixture = false;
    overlay_runtime_fixture = nullptr;
    if (sr_runtime) {
      renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
      runtime::present_streams.erase(reinterpret_cast<const void*>(sr_runtime->output.swapchain));
    }
    if (quality_undo) {
      profile::active = -1;
      std::string error;
      check(profile::undo.edits.empty() || manager::Undo(&error, &profile::undo.edits), "restore pre-Balanced settings after the guide capture");
      settle();
      profile::undo = std::move(*quality_undo);
      profile::state = profile_state_before;
      profile::observed_snapshot = profile::Snapshot();
    }
    if (amd_flow_snapshot) {
      std::unique_lock lock(temporal_client::modules.mutex);
      temporal_client::modules.current = std::move(saved_amd_flow_module);
    }
    if (fg_runtime) {
      check(wait_for_fg_disk(), "settle the settings reader before restoring snapshot inputs");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.erase(reinterpret_cast<const void*>(fg_runtime->output.swapchain));
      }
      if (fg_panel_snapshot) {
        const auto& multiplier = runtime::kSetXeFGInterpolations;
        const auto& high_multiplier_pacing = runtime::kSetXeFGHighMultiplierPacing;
        multiplier.Store(saved_xefg_multiplier);
        check(WritePrivateProfileStringA(runtime::kConfigSection, multiplier.key,
                  saved_xefg_multiplier_ini ? saved_xefg_multiplier_ini->c_str() : nullptr, ".\\ReShade.ini") != FALSE,
              "restored the original multiplier preference in the isolated INI");
        high_multiplier_pacing.Store(saved_xefg_high_multiplier_pacing);
        check(WritePrivateProfileStringA(runtime::kConfigSection, high_multiplier_pacing.key,
                  saved_xefg_high_multiplier_pacing_ini ? saved_xefg_high_multiplier_pacing_ini->c_str() : nullptr,
                  ".\\ReShade.ini") != FALSE, "restored the original high-multiplier pacing preference in the isolated INI");
      }
      for (size_t index = 0; index < fg_setting_count; ++index) {
        const auto* setting = fg_settings[index];
        setting->Store(saved_fg_settings[index]);
        const auto& value = saved_fg_ini[index];
        check(WritePrivateProfileStringA(runtime::kConfigSection, setting->key,
                  value[0] != 0 ? value.data() : nullptr, ".\\ReShade.ini") != FALSE,
              "restored old setting in the isolated fixture configuration");
      }
      // The route writer validates against its loaded INI. Restore that baseline
      // together with the file so the next scenario can use a real FG shortcut.
      runtime::LoadConfiguration();
      std::unique_lock lock(runtime::independent_fg_saved.mutex);
      runtime::independent_fg_saved.values = saved_fg_confirmation;
      runtime::independent_fg_saved.parameters = saved_fg_parameters;
      runtime::independent_fg_saved.expected = saved_fg_disk_expected;
      runtime::independent_fg_saved.initial_disk_observed = saved_fg_disk_observed;
      runtime::independent_fg_saved.next_disk_check_ns.store(saved_fg_disk_check_ns);
      ++runtime::independent_fg_saved.revision;
    }
    if (scenario.action == "status-details" || scenario.action == "monitor-diy-edit") {
      runtime::monitor_layout_runtime::EndEditor();
    }
    runtime::monitor_requested = false;
    runtime::monitor_keep_visible = true;
    runtime::hud_enabled = true;
    runtime::hud_overlay_open = false;
    runtime::profile_feedback_until_ns = 0;
    runtime::stage_edit::pending = false;
    runtime::ui_runtime_monitor_state.open = false;
    if (scenario.action.starts_with("r2-") || scenario.action == "r3-fixed-scale") {
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = 1.f;
    }
    if (scenario.action == "custom-slot-create") {
      click(find("cancel_create_slot"));
      check(!profile::state.slots[3].populated, "creation snapshot must not populate the slot");
    } else if (resolution_confirmation) {
      const auto unchanged = profile::Snapshot();
      click(find("cancel_resolution_change"));
      check(!runtime::resolution_edit::pending && profile::Snapshot() == unchanged,
            "real resolution Cancel leaves every setting unchanged");
      runtime::native_fg_owns = false;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
      runtime::native_fg_public_off = true;
    } else if (scenario.action == "restore-all-confirmation") {
      click(find("cancel_page_reset"));
    } else if (scenario.action == "issue-report-description" || scenario.action == "issue-report-review" || scenario.action == "issue-report-ready") {
      runtime::CloseIssueReport();
      const auto deadline = GetTickCount64() + 10000;
      while (runtime::issue_report::worker_active.load()) {
        check(GetTickCount64() < deadline, "report snapshot cleanup did not complete");
        Sleep(1);
      }
      if (runtime::issue_report::step == runtime::issue_report::Step::kDone) runtime::CloseIssueReport();
      check(runtime::issue_report::step.load() == runtime::issue_report::Step::kClosed
                && !runtime::issue_report::worker_active.load(), "report snapshot did not close");
      runtime::issue_report::test_reason.clear();
    }
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty()) ImGui::ClosePopupToLevel(0, true);
    for (const auto& [setting, value] : round_seven_restore) setting->Store(value);
    if (scene_quality || scene_general || scene_overview || scene_upscale) {
      runtime::dx11_route = saved_dx11_route;
      runtime::d3d11_swapchain_seen = saved_dx11_swapchain;
      runtime::d3d12_swapchain_seen = saved_dx12_swapchain;
      runtime::d3d12_present_seen = saved_dx12_present;
    }
    if (sr_snapshot) {
      renodx::addons::dlss5::sr::Forget(renodx::addons::dlss5::sr::Snapshot());
    }
    if (video_sr_snapshot) {
      runtime::vulkan_present_seen = saved_vulkan_present;
      runtime::temporal_vulkan_present_ready = saved_vulkan_ready;
      std::unique_lock lock(video::output.mutex);
      video::output.latest = saved_video;
    }
    if (sr_snapshot || video_sr_snapshot) {
      for (const auto* setting : runtime::kDlssSrSettings) {
        setting->Persist();
      }
    }
    if (hdr_snapshot) {
      for (const auto* setting : runtime::kHdrSettings) {
        setting->Persist();
      }
      std::unique_lock lock(hdr::published.mutex);
      hdr::published.latest = saved_hdr;
    }
    if (restore_hotkey_fixture) restore_hotkey_fixture();
    if (restore_floating_fixture) restore_floating_fixture();
    runtime::nr_adaptive_enabled = saved_adaptive_enabled;
    runtime::nr_adaptive_target_fps = saved_adaptive_target;
    runtime::nr_adaptive_min_scale = saved_adaptive_minimum;
    runtime::nr_adaptive_selected_levels = saved_adaptive_levels;
    runtime::nr_adaptive_limited_residency = saved_adaptive_limited;
    runtime::adaptive_feature_mode = saved_adaptive_strategy;
    if (motion_snapshot) {
      runtime::control_mask_motion_enabled = saved_motion_enabled;
      runtime::control_mask_motion_start = saved_motion_start;
      runtime::control_mask_motion_end = saved_motion_end;
    }
  }
  drain_workers();
  clipboard_fixture::Empty();
  check(registry["captures"].size() == registry["expected"].size(), "snapshot registry incomplete");
  if (std::getenv("NR_NEXUS_TEST_CAPTURE_FAILURE") != nullptr) check(false, "controlled snapshot capture failure");
  registry["complete"] = true;
  std::ofstream manifest("captures.json");
  manifest << registry.dump(2) << '\n';
  manifest.close();
  check(static_cast<bool>(manifest), "snapshot registry write failed");
  std::printf("UI snapshots=%zu checks=%u shared_atlases=%u; synthetic real-production ImGui fixture\n",
              registry["captures"].size(), checks, atlas_count);
  ImGui::DestroyContext();
  return 0;
}
