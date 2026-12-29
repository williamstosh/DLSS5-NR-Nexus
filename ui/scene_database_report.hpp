/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Included by report_flow.hpp inside dlss5::internal. The existing report
// worker owns the editor exclusively between StartReportThread and publishing
// worker_active=false. Only value snapshots cross that boundary.
namespace compatibility_report {

namespace db = scene_feed::database;
namespace submission = report::compatibility;
using Step = issue_report::Step;
enum class Action { COLLECT, PREVIEW, SAVE, DRAFT };

struct Editor {
  Action action = Action::COLLECT;
  submission::Report report;
  ReportRenderAdapter adapter;
  char game_id[db::MAX_ID_BYTES + 1]{};
  char notes[2048]{};
  std::string preview;
  std::string identified_game_id, game_name_en, game_name_zh;
  const char* notice = nullptr;
  bool fallback = false;
  bool saved = false;
  bool scroll_to_preview = false;
};
inline Editor editor;

inline constexpr auto PREVIEW_FAILED = "Check the game ID and remove links, paths or personal details. Try again without rules.";
inline constexpr auto EXPORT_FAILED = "Could not export the report. Check the save folder or try again.";
inline constexpr auto DRAFT_FAILED = "Could not open the draft or copy the report. Save the JSON instead.";

inline DWORD WINAPI Worker(void* module) {
  auto& input = editor.report;
  editor.notice = nullptr;
  try {
    const auto redaction = report::SystemRedaction();
    switch (editor.action) {
      case Action::COLLECT:
        if (editor.adapter.available) {
          const auto hardware = ResolveReportAdapter(editor.adapter.luid);
          if (hardware.resolved) {
            input.gpu = hardware.gpu;
            input.driver = hardware.driver;
          }
        }
        input.rules = db::ExportRules();
        if (input.game_id.empty()) break;
        [[fallthrough]];
      case Action::PREVIEW: {
        editor.saved = false;
        editor.preview.clear();
        if (input.NewRevision()) {
          editor.preview = submission::Serialize(input, redaction);
        }
        if (editor.preview.empty()) {
          editor.notice = PREVIEW_FAILED;
        } else {
          editor.fallback = submission::BuildDraft(input, redaction, editor.preview).fallback;
        }
        break;
      }
      case Action::SAVE:
        editor.saved = submission::Save(input, redaction, editor.preview, db::ReportsDirectory());
        if (!editor.saved) {
          editor.notice = EXPORT_FAILED;
        }
        break;
      case Action::DRAFT: {
        const auto draft = submission::BuildDraft(input, redaction, editor.preview);
        editor.notice = DRAFT_FAILED;
        if (draft.url.empty() || draft.fallback != editor.fallback || !issue_report::test_reason.empty()) break;
        if (draft.fallback && !issue_report::copy_draft(draft.body)) break;
        const std::wstring url(draft.url.begin(), draft.url.end());  // ASCII percent-encoded URL
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const bool opened = reinterpret_cast<INT_PTR>(issue_report::open_browser(
            nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
        if (SUCCEEDED(com)) {
          CoUninitialize();
        }
        if (opened) {
          editor.notice = (draft.fallback ? "Paste the copied report into the draft and review it before submitting."
                                          : ui::text::kReportDraftReady);
        }
        break;
      }
    }
  } catch (const std::exception&) {
    editor.notice = (editor.action == Action::DRAFT ? DRAFT_FAILED
        : editor.action == Action::SAVE ? EXPORT_FAILED : PREVIEW_FAILED);
  }
  issue_report::worker_active = false;
  FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
}

inline void Start(Action action) {
  editor.action = action;
  if (!StartReportThread(Worker)) {
    editor.notice = EXPORT_FAILED;
  }
}

// A missing receipt, an estimated field or a brief tracking loss alone
// does not say that a game setting should be changed.
inline bool CheckSetting(const db::FieldView& field, const scene_feed::Snapshot& scene, int64_t now) {
  if (!field.missing || (field.en.empty() && field.zh.empty()) || !scene_feed::Enabled()
      || (field.state != "learning" && field.state != "confirmed")
      || !scene.frame.output || scene.frame.content != temporal_guides::Content::APPLICATION
      || scene.frame.discontinuity || scene.observed_ns <= 0 || now < scene.observed_ns
      || now - scene.observed_ns > scene_feed::MAX_AGE_NS) return false;
  const bool motion = field.field == "motion";
  if (!motion && field.field != "depth") return false;
  const auto& demand = scene.plan.demand;
  if (motion ? (!demand.WantsGameMotion() || scene.plan.native_motion) : scene.plan.native_depth) return false;
  const std::array active{demand.nr, demand.sr, demand.fg};
  bool used_fallback = false;
  for (size_t index = 0; index < active.size(); ++index) {
    if (!active[index]) continue;
    const auto* used = SceneReaderReceipt(scene, static_cast<scene_feed::Consumer>(index), now);
    if (!used) continue;
    const auto source = (motion ? used->motion : used->depth);
    if (scene_feed::Native(source)) return false;
    used_fallback |= used->sequence == scene.frame.source.sequence && source != scene_feed::Source::NONE;
  }
  return used_fallback;
}

inline void CaptureScene(submission::Report* input, const scene_feed::Snapshot& scene,
                         const SrOutputStatus& sr_output, int64_t now) {
  for (size_t i = 0; i < input->results.size(); ++i) {
    if (const auto* used = SceneReaderReceipt(scene, static_cast<scene_feed::Consumer>(i), now)) {
      if (used->motion != scene_feed::Source::NONE) {
        input->results[i].motion = scene_feed::Name(used->motion);
      }
      if (used->depth != scene_feed::Source::NONE) {
        input->results[i].depth = scene_feed::Name(used->depth);
      }
    }
  }
  // Only the selected application's color is attributable here. The HDR
  // converter's session-wide last output may belong to another swapchain.
  if (scene.frame.output && scene.observed_ns > 0 && now >= scene.observed_ns
      && now - scene.observed_ns <= scene_feed::MAX_AGE_NS) {
    switch (scene.frame.encoding) {
      case temporal_guides::Encoding::PQ: input->hdr = "hdr10"; break;
      case temporal_guides::Encoding::SCRGB: input->hdr = "scrgb"; break;
      case temporal_guides::Encoding::SDR: input->hdr = "sdr"; break;
    }
  }
  const bool current_writer = !sr_output.last_call && (sr_output.in_game_write || sr_output.sr_token);
  const bool delivered = scene.Recent(scene_feed::Consumer::SR, now) && !scene.LatestGameTaa();
  if (!current_writer && !delivered) return;
  input->results[1].status = submission::Status::PASSED;
  const auto& size = (current_writer ? sr_output.size : scene.sr_size);
  if (size.Valid()) {
    input->render_width = size.render_width;
    input->render_height = size.render_height;
    input->output_width = size.output_width;
    input->output_height = size.output_height;
  }
}

inline const char* RuleRoute(const db::FieldView& field) {
  if (field.route == "bridge") return "Bridge";
  if (field.route == "carrier") return "Carrier";
  return field.route == "native" ? "Native path" : "Unknown";
}

inline void DrawRules(const db::View& view) {
  if (view.fields.empty() && !view.data_version && !view.pending_version && !view.save_error && !view.update_failed) return;
  if (!ui::TreeNode("scene_feed_rules", ui::Tr("Scene Feed rules"))) return;
  ImGui::TextWrapped(ui::Tr(ui::text::kUpdateCurrentVersion),
                     view.data_version ? std::to_string(view.data_version).c_str() : ui::Tr("Unknown"));
  if (view.pending_version) {
    ImGui::TextWrapped(ui::Tr("Version %s takes effect on the next launch."), std::to_string(view.pending_version).c_str());
  }
  if (view.update_failed) {
    ImGui::TextWrapped("%s", ui::Tr("Could not check for rule updates."));
  }
  if (view.save_error) {
    ImGui::TextWrapped("%s", ui::Tr("Could not save local rules."));
    ImGui::TextWrapped(ui::Tr(ui::text::kUpdateWindowsError), static_cast<unsigned>(view.save_error));
  }
  for (const auto& field : view.fields) {
    const auto* state = (field.state == "confirmed" ? "Direct read available"
        : field.state == "learning" ? "Learning" : "Unknown");
    const auto* source = (field.source == "shared" ? "Shared rules" : field.source == "local" ? "Local rules"
        : field.source == "combined" ? "Shared and local rules" : "Unknown");
    const auto* name = (field.field == "motion" ? "Motion" : field.field == "depth" ? "Depth"
        : field.field == "camera" ? "Camera" : field.field == "dimensions" ? "Dimensions" : field.field.c_str());
    ImGui::TextWrapped("%s · %s · %s · %s · %s (%.0f)", ui::Tr(name), ui::Tr(RuleRoute(field)),
                       ui::Tr(state), ui::Tr(source), field.method.c_str(), field.score);
    if (!field.layout.empty()) {
      ui::ItemTooltip("%s · %s", ui::Tr("Layout"), field.layout.c_str());
    }
  }
  ImGui::TreePop();
}

inline bool Begin(reshade::api::effect_runtime* runtime) {
  if (issue_report::worker_active.load()) return false;
  const auto snapshot = db::SharedSnapshot();
  const auto& view = *snapshot;
  Step expected = Step::kClosed;
  if (!issue_report::step.compare_exchange_strong(expected, Step::kCompatibility)) return false;
  editor = {};
  const auto diagnostic = CaptureReportDiagnostics(runtime);
  editor.adapter = diagnostic.render_adapter;
  auto& input = editor.report;
  if (db::ValidId(view.game_id, true)) {
    input.game_id = view.game_id;
    std::memcpy(editor.game_id, input.game_id.c_str(), input.game_id.size() + 1);
    editor.identified_game_id = view.game_id;
    editor.game_name_en = view.game_name_en;
    editor.game_name_zh = view.game_name_zh;
  }
  input.game_build = view.game_build;
  input.api = view.api;
  input.route = view.route;
  input.scene_feed = scene_feed::Enabled();
  input.nr_requested = enabled.load();
  input.sr_requested = sr::enabled.load();
  input.fg_requested = RequestedIndependentFgEnabled();
  const auto output = SceneOutput(runtime);
  const auto scene = (output ? scene_feed::Read(output) : scene_feed::Snapshot{});
  const auto now = SteadyNowNs();
  CaptureScene(&input, scene, ReadSrOutput(runtime), now);
  using submission::Status;
  if (!input.nr_requested) {
    input.results[0].status = Status::OFF;
  } else if (diagnostic.output.selected) {
    switch (ui::ComputeStatusCard(diagnostic.card).id) {
      case ui::CardId::kActive: input.results[0].status = Status::PASSED; break;
      case ui::CardId::kActiveWithIssues:
      case ui::CardId::kPartlyActive: input.results[0].status = Status::PARTIAL; break;
      case ui::CardId::kRuntimeFailed: input.results[0].status = Status::FAILED; break;
      default: break;
    }
  }
  const auto fg = ReadFrameGenerationMenuWindow(runtime, output, now);
  if (fg.actual.generated_displayed) {
    input.results[2].status = Status::PASSED;
  } else if (fg.actual.generated_submitted) {
    input.results[2].status = Status::PARTIAL;
  } else if (fg.actual.enabled == false && !input.fg_requested) {
    input.results[2].status = Status::OFF;
  }
  if (const auto publication = presentmon::client::Published(); publication && output) {
    const auto& metrics = publication->reading.metrics;
    if (metrics.fresh && metrics.attributed && !metrics.ambiguous && metrics.chain
        && metrics.chain == output_framerate::NativeSwapchain(output, true)) {
      input.base_fps = metrics.displayed_base_fps;
      input.display_fps = metrics.fps;
      input.latency_ms = metrics.pcl_ms;
      input.p99_ms = metrics.interval_p99_ms;
    }
  }
  Start(Action::COLLECT);
  return true;
}

inline void Draw(reshade::api::effect_runtime* runtime, Step step, bool show_entry = true) {
  if (issue_report::worker_active.load()) {
    ImGui::TextWrapped("%s", ui::Tr("Preparing report..."));
    return;
  }
  if (step == Step::kClosed) {
    const auto snapshot = db::SharedSnapshot();
    const auto& view = *snapshot;
    if (scene_feed::Enabled()) {
      DrawRules(view);
      if (std::ranges::any_of(view.fields, [](const auto& field) { return field.missing; })) {
        const bool chinese = std::string_view(ui::kLanguages[ui::CurrentLanguage()].code).starts_with("zh");
        const auto output = SceneOutput(runtime);
        const auto scene = (output ? scene_feed::Read(output) : scene_feed::Snapshot{});
        const auto now = SteadyNowNs();
        for (const auto& field : view.fields) {
          if (!CheckSetting(field, scene, now)) continue;
          const auto& advice = (chinese && !field.zh.empty() ? field.zh : field.en);
          if (!advice.empty()) {
            ImGui::TextWrapped("%s · %s", ui::Tr("Check game settings"), advice.c_str());
          }
        }
      }
    }
    if(show_entry && ui::ActionButton(ui::Tr("Contribute my game results"), "community_contribute")) {
      Begin(runtime);
    }
    return;
  }

  auto& input = editor.report;
  ui::SectionCaption("Contribute my game results", nullptr, false);
  // Keep the actual preview action above the longer description and fields.
  // An existing preview is reviewed in place; it is never submitted here.
  const bool valid = db::ValidId(editor.game_id, true);
  ImGui::BeginDisabled(!valid);
  const bool preview_requested = ui::ActionButton(ui::Tr("Contribute my game results"), "community_preview");
  ui::ItemTooltip("%s", ui::Tr("Preview report"));
  ImGui::EndDisabled();
  if (preview_requested) {
    editor.scroll_to_preview = true;
    if (editor.preview.empty()) {
      input.game_id = editor.game_id;
      input.notes = editor.notes;
      Start(Action::PREVIEW);
      return;
    }
  }
  {
    ui::StyleScope introduction;
    introduction.FontSize(ui::BaseFontSize() * 1.12f).Color(ImGuiCol_Text, ui::CurrentTheme().text_primary);
    ImGui::TextWrapped("%s", ui::Tr("The games you play can become a shortcut for the next player."));
  }
  ImGui::TextWrapped("%s", ui::Tr("Nexus is building a game knowledge base with the community. Every time you play, you can contribute."));
  ImGui::Bullet();
  ImGui::TextWrapped("%s", ui::Tr("Game compatibility reports: help other players understand which features and settings work, and help Nexus identify and improve compatibility problems."));
  ImGui::Bullet();
  ImGui::TextWrapped("%s", ui::Tr("Scene Feed results: help Nexus retrieve game rendering data faster and more accurately, improve NR, SR and FG quality and stability, and reduce repeated learning overhead."));
  ImGui::TextWrapped("%s", ui::Tr("You are more than a Nexus player: you help build it."));
  ImGui::Spacing();
  {
    ui::StyleScope privacy;
    privacy.Color(ImGuiCol_Text, ui::CurrentTheme().text_secondary);
    ImGui::TextWrapped("%s", ui::Tr("You can preview exactly what is shared and decide whether to submit."));
  }
  const bool chinese = std::string_view(ui::kLanguages[ui::CurrentLanguage()].code).starts_with("zh");
  const auto& name = (chinese && !editor.game_name_zh.empty() ? editor.game_name_zh : editor.game_name_en);
  const bool identified = !name.empty() && editor.identified_game_id == editor.game_id;
  bool changed = false;
  const auto draw_id = [&] {
    ImGui::SetNextItemWidth(-FLT_MIN);
    return ui::text_input::Draw("##compatibility_game", editor.game_id, sizeof(editor.game_id),
                               false, ImVec2(), ui::Tr("Game ID (e.g. the-forest)"));
  };
  if (identified) {
    {
      ui::StyleScope game;
      game.Color(ImGuiCol_Text, ui::CurrentTheme().accent);
      ImGui::TextWrapped("%s", name.c_str());
    }
    // Keep a correction path, without asking a correctly identified player
    // to interpret or type the catalogue identifier.
    if (ui::TreeNode("community_edit_id", ui::Tr("Edit game ID"))) {
      changed = draw_id();
      ImGui::TreePop();
    }
  } else {
    if (editor.game_id[0] == '\0') {
      ImGui::TextWrapped("%s", ui::Tr("Game not identified. Enter its public game ID."));
    }
    changed = draw_id();
  }
  constexpr std::array options{"Unknown", "Off", "Works", "Partly works", "Does not work"};
  constexpr std::array labels{"NR", "SR", "FG"};
  for (size_t index = 0; index < input.results.size(); ++index) {
    auto& result = input.results[index];
    ImGui::PushID(submission::READERS[index]);
    ui::RowLabel(labels[index]);
    const int choice = ui::Segmented("##compatibility_status", options.data(), static_cast<int>(options.size()),
                                     static_cast<int>(result.status), nullptr);
    ImGui::PopID();
    if (choice >= 0 && choice != static_cast<int>(result.status)) {
      result.status = static_cast<submission::Status>(choice);
      changed = true;
    }
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  changed |= ui::text_input::Draw("##compatibility_notes", editor.notes, sizeof(editor.notes), true,
      ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 3.f), ui::Tr("Notes (optional, no personal details)"));
  if (!input.gpu.empty() || !input.driver.empty()) {
    changed |= ui::Checkbox(ui::Tr("Include GPU and driver"), &input.include_hardware);
  }
  if (!input.rules.empty()) {
    changed |= ui::Checkbox(ui::Tr("Include local rules"), &input.include_rules);
  }
  if (changed) {
    editor.preview.clear();
    editor.notice = nullptr;
    editor.saved = false;
  }
  if (editor.notice) {
    ImGui::TextWrapped("%s", ui::Tr(editor.notice));
  }
  if (editor.saved) {
    const auto location = "%LOCALAPPDATA%/" NR_NEXUS_NAME "/Database/Reports/" + input.id + ".json";
    ImGui::TextWrapped(ui::Tr("Saved: %s"), location.c_str());
  }
  if (editor.preview.empty()) {
    if (!db::ValidId(editor.game_id, true) && editor.game_id[0] != '\0') {
      ImGui::TextWrapped("%s", ui::Tr("Use a public game ID with lowercase letters, digits, dots, hyphens or underscores."));
    }
  } else {
    ImGui::TextWrapped("%s", ui::Tr(ui::text::kReportPreview));
    if (editor.scroll_to_preview) {
      ImGui::SetScrollHereY(0.f);
      editor.scroll_to_preview = false;
    }
    ImGui::InputTextMultiline("##compatibility_preview", editor.preview.data(), editor.preview.size() + 1,
        ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 8.f), ImGuiInputTextFlags_ReadOnly);
    ImGui::TextWrapped("%s", ui::Tr(ui::text::kReportPublicNotice));
    if (!editor.saved && ui::ActionButton(ui::Tr("Save JSON locally"))) {
      Start(Action::SAVE);
      return;
    }
    if (ui::ActionButton(ui::Tr(editor.fallback ? ui::text::kReportPlainIssue : "Open GitHub draft"))) {
      Start(Action::DRAFT);
      return;
    }
  }
  if (ui::ActionButton(ui::Tr("Close"))) {
    editor = {};
    issue_report::step = Step::kClosed;
  }
}

}  // namespace compatibility_report
