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
namespace community = db::community;
enum class Action { COLLECT, PREVIEW, SAVE, DRAFT, INVENTORY, CONTRIBUTE, RETRY, CANCEL, EXPORT_PENDING };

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
  bool scroll_to_preview = false, manual = false;
  community::PreviewData inventory;
};
inline Editor editor;
inline std::atomic_bool cancel_send{false};
inline std::atomic_size_t confirmed_in_batch{0};
inline constexpr auto default_private_send = +[](std::string_view wire) { return community::Post(community::ENDPOINT, wire); };
inline auto private_send = default_private_send;
inline auto contribution_root = +[] { return community::Root(); };

inline constexpr auto PREVIEW_FAILED = "Check the game ID and remove links, paths or personal details. Try again without rules.";
inline constexpr auto EXPORT_FAILED = "Could not export the report. Check the save folder or try again.";
inline constexpr auto DRAFT_FAILED = "Could not open the draft or copy the report. Save the JSON instead.";

inline DWORD WINAPI Worker(void* module) {
  auto& input = editor.report;
  editor.notice = nullptr;
  try {
    const auto redaction = report::SystemRedaction();
    switch (editor.action) {
      case Action::INVENTORY:
      case Action::CONTRIBUTE:
      case Action::RETRY:
      case Action::CANCEL:
      case Action::EXPORT_PENDING: {
        const auto root = contribution_root();
        if (editor.action == Action::INVENTORY || editor.action == Action::CONTRIBUTE) db::history::Synchronize(root);
        community::Store store(root);
        if (editor.action == Action::CONTRIBUTE || editor.action == Action::RETRY) {
          const bool authorized = editor.action == Action::CONTRIBUTE ? store.Freeze() : store.Retry();
          if (!authorized) editor.notice = "Could not prepare the contribution. Try again.";
          if (authorized && (!community::ENDPOINT.empty() || private_send != default_private_send)) {
            store.Run(private_send, cancel_send, [](size_t records) { confirmed_in_batch.store(records); });
            if (cancel_send.load()) store.Cancel();
          }
        } else if (editor.action == Action::CANCEL) {
          store.Cancel();
        } else if (editor.action == Action::EXPORT_PENDING) {
          auto directory = db::ReportsDirectory();
          if (directory.empty() && store.root.is_absolute()) directory = store.root.parent_path() / L"Reports";
          if (!store.Export(directory)) editor.notice = "Could not export pending results. Check the save folder or try again.";
          else editor.saved = true;
        }
        editor.inventory = store.Preview();
        break;
      }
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

struct Observation {
  submission::Report report;
  ReportRenderAdapter adapter;
  nlohmann::json identity, evidence;
  std::string learned_key;
  uint64_t learned_revision = 0;
};

inline bool Capture(reshade::api::effect_runtime* runtime, const db::View& view, Observation* captured) {
  const auto diagnostic = CaptureReportDiagnostics(runtime);
  auto& input = captured->report;
  captured->adapter = diagnostic.render_adapter;
  input.game_id = view.game_id;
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
  if (!input.sr_requested && input.results[1].status == Status::UNKNOWN) input.results[1].status = Status::OFF;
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
  // Consume the existing owner receipt; do not run the menu-only rate query while playing.
  const auto fg = ReadFrameGenerationWindow(runtime, output, now);
  if (fg.actual.generated_displayed) {
    input.results[2].status = Status::PASSED;
  } else if (fg.actual.generated_submitted) {
    input.results[2].status = Status::PARTIAL;
  } else if (fg.actual.enabled == false && !input.fg_requested) {
    input.results[2].status = Status::OFF;
  }
  if (const auto publication = presentmon::client::Published(); publication && output) {
    const auto& power = publication->reading.board_power;
    const uint64_t luid = (static_cast<uint64_t>(static_cast<uint32_t>(diagnostic.render_adapter.luid.HighPart)) << 32)
        | diagnostic.render_adapter.luid.LowPart;
    if (diagnostic.render_adapter.available && power.luid == luid && presentmon::hardware::CurrentBoardPower(power)) {
      input.board_power_w = static_cast<double>(power.milliwatts) / 1000.;
    }
    const auto& metrics = publication->reading.metrics;
    if (metrics.fresh && metrics.attributed && !metrics.ambiguous && metrics.chain
        && metrics.chain == output_framerate::NativeSwapchain(output, true)) {
      input.base_fps = metrics.displayed_base_fps;
      input.display_fps = metrics.fps;
      input.latency_ms = metrics.pcl_ms;
      input.p99_ms = metrics.interval_p99_ms;
    }
  }
  captured->identity = view.public_identity;
  captured->learned_key = view.learned_key;
  captured->learned_revision = view.learned_revision;
  captured->evidence = nlohmann::json::array();
  const std::array requests{input.nr_requested, input.sr_requested, input.fg_requested};
  for (size_t i = 0; i < input.results.size(); ++i) {
    const auto& observed = input.results[i];
    const auto add = [&](const char* field, const char* status, nlohmann::json actual, nlohmann::json source) {
      captured->evidence.push_back({{"consumer", submission::READERS[i]}, {"field", field},
          {"requested", requests[i]}, {"actual", std::move(actual)}, {"source", std::move(source)}, {"status", status}});
    };
    using Json = nlohmann::json;
    const bool verified = observed.status == Status::PASSED;
    const auto actual = verified ? Json(true) : observed.status == Status::OFF ? Json(false) : Json(nullptr);
    add(i == 2 ? "display" : "execution", i == 2 && observed.status == Status::PARTIAL ? "submitted"
        : submission::STATUS_NAMES.at(static_cast<size_t>(observed.status)), actual, nullptr);
    const auto field = [&](const char* name, const char* state, Json actual_value, Json source) {
      // A feature toggle is not proof that its SDK requested this specific optional input.
      captured->evidence.push_back({{"consumer", submission::READERS[i]}, {"field", name},
          {"requested", nullptr}, {"actual", std::move(actual_value)}, {"source", std::move(source)}, {"status", state}});
    };
    for (const auto& [name, source] : {std::pair{"motion", &observed.motion}, std::pair{"depth", &observed.depth}}) {
      if (!source->empty()) field(name, "consumed", true, *source);
      else field(name, "unknown", nullptr, nullptr);
    }
    const auto* used = i == 2 ? SceneReaderReceipt(scene, scene_feed::Consumer::FG, now) : nullptr;
    const auto* receipt = used && fg.intel ? &fg.intel->submission : nullptr;
    const bool same_frame = receipt && receipt->source_epoch == scene.frame.source.generation
        && receipt->source_sequence == used->sequence && receipt->GeneratedOutputWasQueued();
    const bool constants = same_frame && receipt->constants_result == XEFG_SWAPCHAIN_RESULT_SUCCESS;
    const bool hudless = same_frame && receipt->tag_results[XEFG_SWAPCHAIN_RES_HUDLESS_COLOR] == XEFG_SWAPCHAIN_RESULT_SUCCESS;
    for (const char* name : {"jitter", "camera", "hudless"}) {
      const bool supplied = std::string_view(name) == "hudless" ? hudless : constants;
      field(name, supplied ? "tagged_for_generated_frame" : "unknown", nullptr,
            supplied ? Json("xefg-sdk-input") : Json(nullptr));
    }
  }
  return diagnostic.output.selected;
}

struct SaveWork {
  Observation snapshot;
  HMODULE module = nullptr;
};
inline std::atomic_bool save_active{false};
inline std::atomic_uint64_t failed_saves{0};

inline void CALLBACK SaveObservation(PTP_CALLBACK_INSTANCE instance, void* pointer) noexcept {
  std::unique_ptr<SaveWork> work(static_cast<SaveWork*>(pointer));
  FreeLibraryWhenCallbackReturns(instance, work->module);
  bool saved = false;
  try {
    auto& item = work->snapshot;
    if (item.adapter.available) {
      const auto hardware = ResolveReportAdapter(item.adapter.luid);
      if (hardware.resolved) {
        item.report.gpu = hardware.gpu;
        item.report.driver = hardware.driver;
      }
    }
    auto rules = db::ContributionRules(item.learned_key, item.report.api, item.report.route);
    saved = community::Persist(contribution_root(), {{"report", submission::ObservedReport(item.report)},
        {"identity", std::move(item.identity)}, {"observations", std::move(item.evidence)}, {"rules", std::move(rules)}});
  } catch (...) {}
  if (!saved) ++failed_saves;
  save_active.store(false);
}

// The existing selected-output present owner supplies live receipts even when
// the menu was never opened. Only semantic transitions enqueue disk work.
inline void Observe(reshade::api::effect_runtime* runtime) noexcept {
  static std::atomic_uint64_t next_ms{0};
  static std::string previous;
  static uint64_t seen_failures = 0;
  static std::mutex capture_mutex;
  const uint64_t now = GetTickCount64();
  uint64_t next = next_ms.load(std::memory_order_relaxed);
  if (!runtime || now < next || save_active.load() || !next_ms.compare_exchange_strong(next, now + 2000)) return;
  try {
    std::unique_lock guard(capture_mutex, std::try_to_lock);
    if (!guard.owns_lock()) return;
    const auto view = db::SharedSnapshot();
    if (view->learned_key.empty() || !view->public_identity.is_object() || view->api.empty()) return;
    auto work = std::make_unique<SaveWork>();
    auto& snapshot = work->snapshot;
    if (!Capture(runtime, *view, &snapshot)) return;
    snapshot.report.game_id = view->contribution_game_id;
    // Continuous FPS/power changes within one semantic state are a metric
    // sample, not thousands of independent compatibility reports.
    auto signature = submission::ObservedReport(snapshot.report);
    signature.erase("metrics");
    const auto key = nlohmann::json::array({view->learned_key, view->learned_revision, view->public_identity,
        std::move(signature), snapshot.evidence}).dump();
    if (key == previous && seen_failures == failed_saves.load()) return;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&SaveObservation), &work->module)) return;
    save_active.store(true);
    auto* job = work.release();
    if (!TrySubmitThreadpoolCallback(SaveObservation, job, nullptr)) {
      work.reset(job);
      FreeLibrary(work->module);
      save_active.store(false);
      return;
    }
    seen_failures = failed_saves.load();
    previous = key;
  } catch (...) {}
}

inline bool Begin(reshade::api::effect_runtime*) {
  if (issue_report::worker_active.load()) return false;
  Step expected = Step::kClosed;
  if (!issue_report::step.compare_exchange_strong(expected, Step::kCompatibility)) return false;
  editor = {};
  Start(Action::INVENTORY);
  return true;
}

inline void BeginManual(reshade::api::effect_runtime* runtime) {
  const auto snapshot = db::SharedSnapshot();
  const auto& view = *snapshot;
  Observation current;
  Capture(runtime, view, &current);
  editor.manual = true;
  editor.adapter = current.adapter;
  editor.report = std::move(current.report);
  if (db::ValidId(view.game_id, true)) {
    std::memcpy(editor.game_id, view.game_id.c_str(), view.game_id.size() + 1);
    editor.identified_game_id = view.game_id;
    editor.game_name_en = view.game_name_en;
    editor.game_name_zh = view.game_name_zh;
  }
  Start(Action::COLLECT);
}

inline void Draw(reshade::api::effect_runtime* runtime, Step step, bool show_entry = true) {
  if (issue_report::worker_active.load()) {
    ImGui::TextWrapped("%s", ui::Tr("Preparing contribution..."));
    if (editor.action == Action::CONTRIBUTE || editor.action == Action::RETRY) {
      ImGui::TextWrapped("%s: %zu", ui::Tr("Received"), confirmed_in_batch.load());
      if (ui::ActionButton(ui::Tr("Cancel pending upload"), "community_cancel_busy")) cancel_send.store(true);
    }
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
    if(show_entry && ui::ActionButton(ui::Tr("You can make Nexus smarter, too!"), "community_contribute")) {
      Begin(runtime);
    }
    return;
  }

  ui::SectionCaption("You can make Nexus smarter, too!", nullptr, false);
  if (!editor.manual) {
    const auto& info = editor.inventory;
    ImGui::TextWrapped("%s", ui::Tr("Submit new results from this and previously played games. Results stay private pending review. No account, logs or screenshots."));
    ImGui::TextWrapped("%s: %zu   %s: %zu", ui::Tr("Games"), info.games, ui::Tr("Observations and candidates"), info.records);
    ImGui::BeginDisabled(info.records == 0 && info.pending == 0);
    const bool send = ui::ActionButton(ui::Tr("Contribute my game results"), "community_send_all");
    ImGui::EndDisabled();
    if (send) {
      confirmed_in_batch.store(0);
      cancel_send.store(false);
      Start(Action::CONTRIBUTE);
      return;
    }
    if (info.pending) {
      ImGui::TextWrapped("%s: %zu   %s: %zu", ui::Tr("Pending"), info.pending, ui::Tr("Received"), info.received);
      ImGui::TextWrapped("%s", ui::Tr(community::ENDPOINT.empty() && private_send == default_private_send
              ? "Saved locally. Online intake is not configured."
              : "Some results are still pending. You can retry or export them."));
      if (info.state == "cancelled") ImGui::TextWrapped("%s", ui::Tr("Upload cancelled. Unreceived results are kept locally."));
      if ((info.state == "paused" || info.state == "cancelled") && (!community::ENDPOINT.empty() || private_send != default_private_send)
          && ui::ActionButton(ui::Tr("Retry pending results"), "community_retry")) {
        confirmed_in_batch.store(0);
        cancel_send.store(false);
        Start(Action::RETRY);
        return;
      }
      if (ui::ActionButton(ui::Tr("Export pending results"), "community_export")) { Start(Action::EXPORT_PENDING); return; }
      if (ui::ActionButton(ui::Tr("Cancel pending upload"), "community_cancel")) { Start(Action::CANCEL); return; }
    } else if (info.state == "received") {
      ImGui::TextWrapped("%s", ui::Tr("Results received. Awaiting review."));
    } else if (info.state == "failed") {
      ImGui::TextWrapped("%s", ui::Tr("Could not prepare the contribution. Try again."));
    } else if (!info.records) {
      ImGui::TextWrapped("%s", ui::Tr("No new results to contribute."));
    }
    if (ui::TreeNode("community_details", ui::Tr("Contribution details"))) {
      ImGui::TextWrapped("%s", ui::Tr("The submission includes technical data such as game and graphics hardware versions, but not textures, paths or device identifiers. New results require another click."));
      for (const auto& summary : info.summaries) {
        const auto& row = summary.at("report");
        const auto exe = summary.at("identity").value("executable", nlohmann::json(nullptr));
        const auto label = row.at("game_id").is_string() ? row.at("game_id").get<std::string>() :
            exe.is_string() ? exe.get<std::string>() : std::string(ui::Tr("Unknown"));
        const auto api = row.at("api").is_string() ? row.at("api").get<std::string>() : std::string{};
        ImGui::TextWrapped("%s · %s", label.c_str(), api.c_str());
        ImGui::TextWrapped("%s: %zu", ui::Tr("Calibration events"), summary.value("calibration_count", size_t{}));
        ImGui::Indent();
        for (const auto& [consumer, result] : row.at("results").items()) {
          ImGui::TextWrapped("%s: %s", consumer.c_str(), result.at("status").get_ref<const std::string&>().c_str());
        }
        ImGui::Unindent();
      }
      if (info.unassociated) ImGui::TextWrapped("%s: %zu", ui::Tr("Historical results waiting for game identity"), info.unassociated);
      if (info.invalid) ImGui::TextWrapped("%s: %zu", ui::Tr("Results excluded locally"), info.invalid);
      ImGui::TreePop();
    }
    if (editor.notice) ImGui::TextWrapped("%s", ui::Tr(editor.notice));
    if (editor.saved) ImGui::TextWrapped(ui::Tr("Saved: %s"), "%LOCALAPPDATA%/" NR_NEXUS_NAME "/Database/Reports/");
    if (ui::ActionButton(ui::Tr("Manual report options"), "community_manual")) { BeginManual(runtime); return; }
    if (ui::ActionButton(ui::Tr("Close"))) { editor = {}; issue_report::step = Step::kClosed; }
    return;
  }
  auto& input = editor.report;
  // Keep the actual preview action above the longer description and fields.
  // An existing preview is reviewed in place; it is never submitted here.
  const bool valid = db::ValidId(editor.game_id, true);
  ImGui::BeginDisabled(!valid);
  const bool preview_requested = ui::ActionButton(ui::Tr("Preview report"), "community_preview");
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
