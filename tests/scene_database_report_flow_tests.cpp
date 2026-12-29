/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#define DEBUG_LEVEL_0
#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include <dlssnr.hpp>

namespace runtime = renodx::addons::dlss5::internal;
namespace flow = runtime::compatibility_report;
namespace issue = runtime::issue_report;
namespace scene = renodx::addons::dlss5::scene_feed;
namespace guides = renodx::addons::dlss5::temporal_guides;
namespace db = scene::database;
using Json = nlohmann::json;

namespace {
unsigned opened = 0, copied = 0;
std::wstring url;
std::string clipboard;
bool can_copy = true;

HINSTANCE WINAPI Browser(HWND, LPCWSTR, LPCWSTR file, LPCWSTR, LPCWSTR, INT) {
  ++opened;
  url = file;
  return reinterpret_cast<HINSTANCE>(33);
}
bool Copy(std::string_view text) {
  ++copied;
  clipboard = text;
  return can_copy;
}
}  // namespace

int main() {
  unsigned checks = 0;
  const auto require = [&](bool condition, const char* label) {
    ++checks;
    if (!condition) throw std::runtime_error(label);
  };
  try {
    scene::Snapshot sample;
    constexpr int64_t now = 1'000'000'000;
    sample.observed_ns = now;
    sample.frame.output.generation = sample.epoch = 1;
    sample.frame.source.sequence = 2;
    sample.frame.encoding = guides::Encoding::PQ;
    sample.plan.demand = {.nr = true, .sr = true};
    sample.active_since = {1, 1, 0, 1, 1};
    sample.bases[1] = {.sequence = 1, .observed_ns = now - 1};
    sample.bases[2] = {.sequence = 2, .observed_ns = now};
    sample.consumers[0] = {.sequence = 2, .count = 1, .motion = scene::Source::NVOF, .depth = scene::Source::DISCOVERED};
    sample.consumers[1] = {.sequence = 1, .count = 1, .motion = scene::Source::AMD, .depth = scene::Source::PLANE};
    sample.sr_size = {1280, 720, 1920, 1080};
    db::FieldView field{.field = "motion", .state = "confirmed", .source = "shared", .en = "Check TAA"};
    require(!flow::CheckSetting(field, sample, now), "estimation alone is inconclusive");
    field.missing = true;
    require(flow::CheckSetting(field, sample, now), "owner confirmed missing with active fallback");
    require(!flow::CheckSetting(field, sample, now + scene::MAX_AGE_NS + 1), "stale output");
    sample.frame.discontinuity = true;
    require(!flow::CheckSetting(field, sample, now), "reset");
    sample.frame.discontinuity = false;
    sample.frame.content = guides::Content::MEDIA;
    require(!flow::CheckSetting(field, sample, now), "cutscene");
    sample.frame.content = guides::Content::APPLICATION;
    scene::enabled = false;
    require(!flow::CheckSetting(field, sample, now), "disabled");
    scene::enabled = true;
    field.field = "depth";
    require(!flow::CheckSetting(field, sample, now), "native depth suppresses hint");
    field.field = "motion";
    sample.plan.demand.nr = false;
    require(!flow::CheckSetting(field, sample, now), "old reader does not qualify");
    sample.plan.demand.nr = true;
    sample.consumers[1].motion = scene::Source::GAME;
    require(!flow::CheckSetting(field, sample, now), "native consumer");
    flow::submission::Report captured;
    flow::CaptureScene(&captured, sample, {}, now);
    require(captured.results[0].motion == "nvof" && captured.results[0].depth == "discovered"
        && captured.results[1].motion == "game" && captured.results[2].motion.empty(), "separate actual receipts");
    require(captured.hdr == "hdr10" && captured.render_width == 1280 && captured.output_width == 1920, "SR delivery");
    sample.consumers[4] = {.sequence = 2, .count = 1};
    captured = {};
    flow::CaptureScene(&captured, sample, {}, now);
    require(!captured.render_width && captured.results[1].motion.empty(), "game TAA supersedes older SR");
    flow::CaptureScene(&captured, sample, {.size = {640, 360, 1920, 1080}, .sr_token = 2, .last_call = true}, now);
    require(!captured.render_width, "historical SDK call");
    flow::CaptureScene(&captured, sample, {.size = {640, 360, 1920, 1080}, .sr_token = 2}, now);
    require(captured.render_width == 640, "confirmed output dimensions");

    // Substitute both OS boundaries before exercising the production worker.
    issue::copy_draft = Copy;
    issue::open_browser = Browser;
    issue::step = flow::Step::kCompatibility;
    require(!runtime::BeginIssueReport("test"), "legacy flow cannot take over the editor");
    const db::ViewProvider provider{
        .snapshot = [] { return db::View{}; },
        .export_rules = [] { return Json::array(); },
        .directory = [] { return std::filesystem::current_path() / "reports"; },
        .share = [] {
          static const auto snapshot = std::make_shared<const db::View>(db::View{
              .game_id = "test-game", .route = "carrier",
              .fields = {{.field = "depth", .method = "surface", .route = "bridge", .layout = "0123456789abcdef"},
                         {.field = "depth", .method = "surface", .route = "carrier", .layout = "fedcba9876543210"}},
              .data_version = 12, .pending_version = 13, .save_error = ERROR_WRITE_FAULT, .update_failed = true});
          return snapshot;
        }};
    db::view_provider = &provider;
    const auto view = db::SharedSnapshot();
    require(view == db::SharedSnapshot() && view->game_id == "test-game", "reuse the immutable view");
    require(std::string_view(flow::RuleRoute(view->fields[0])) == "Bridge"
            && std::string_view(flow::RuleRoute(view->fields[1])) == "Carrier", "field routes override the process route");
    require(std::string_view(flow::RuleRoute({.route = "native"})) == "Native path"
            && std::string_view(flow::RuleRoute({})) == "Unknown", "missing routes stay unknown");
    auto& editor = flow::editor;
    editor.report.game_id = view->game_id;
    editor.report.notes = "Synthetic ghp_fixture123";
    const auto run = [&](flow::Action action) {
      flow::Start(action);
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (issue::worker_active.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      require(!issue::worker_active.load(), "worker completed");
    };
    run(flow::Action::COLLECT);
    require(!editor.preview.empty() && !editor.fallback && !opened && !copied
            && !std::filesystem::exists(db::ReportsDirectory()), "collection stays in memory");
    require(editor.preview.find("fixture123") == std::string::npos, "preview is redacted");
    run(flow::Action::SAVE);
    require(editor.saved && !opened && !copied && std::filesystem::exists(db::ReportsDirectory() / (editor.report.id + ".json")),
            "save stays offline");
    run(flow::Action::DRAFT);
    require(opened == 1 && !copied && url.starts_with(L"https://github.com/williamstosh/NR-Nexus-Database/issues/new?")
            && url.find(L"&body=") != url.npos && url.find(L"fixture123") == url.npos, "short draft");
    editor.report.notes = std::string(1600, 'a');
    run(flow::Action::DRAFT);
    require(opened == 1 && !copied, "unreviewed edit blocks export");
    run(flow::Action::PREVIEW);
    require(editor.fallback && !editor.saved && opened == 1 && !copied, "reviewed fallback");
    can_copy = false;
    run(flow::Action::DRAFT);
    require(opened == 1 && copied == 1 && editor.notice == flow::DRAFT_FAILED, "clipboard failure stays local");
    can_copy = true;
    run(flow::Action::DRAFT);
    require(opened == 2 && copied == 2 && url.find(L"&body=") == url.npos
            && clipboard == "```json\n" + Json::parse(editor.preview).dump() + "\n```", "explicit manual fallback");
    db::view_provider = nullptr;
    require(db::SharedSnapshot()->game_id.empty() && view->data_version == 12 && view->pending_version == 13
            && view->save_error == ERROR_WRITE_FAULT && view->update_failed, "held view survives provider removal");
    run(flow::Action::SAVE);
    require(!editor.saved && editor.notice == flow::EXPORT_FAILED, "missing directory does not claim success");
    std::cout << "Compatibility report flow checks passed: " << checks << '\n';
  } catch (const std::exception& error) {
    std::cerr << "Compatibility report flow failed at " << checks << ": " << error.what() << '\n';
    return 1;
  }
}
