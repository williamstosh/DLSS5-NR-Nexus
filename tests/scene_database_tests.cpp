/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <bcrypt.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
thread_local bool fail_next_calibration_id = false;

NTSTATUS WINAPI FixtureRandom(BCRYPT_ALG_HANDLE provider, PUCHAR data, ULONG size, ULONG flags) {
  if (fail_next_calibration_id && size == 16) {
    fail_next_calibration_id = false;
    return -1;
  }
  return BCryptGenRandom(provider, data, size, flags);
}
}  // namespace

#define BCryptGenRandom FixtureRandom
#include "scene_database.hpp"
#undef BCryptGenRandom
#include "temporal/scene_constants_dx11.hpp"
#include "temporal/scene_graph_dx11.hpp"
#include "temporal/scene_taa_dx12.hpp"

namespace {
namespace db = renodx::addons::dlss5::scene_feed::database;
namespace model = db::catalog;
namespace pr = db::program;
namespace fs = std::filesystem;
using renodx::addons::dlss5::scene_feed::MotionEncoding;
using Json = nlohmann::json;

void Check(bool condition, const char* name) {
  if (!condition) throw std::runtime_error(name);
}

constexpr uint64_t FOREST = 0x3d9e8eea2a948e84ull;
const model::Locator FIELD{db::Api::DX11, db::Route::NATIVE, db::Field::MOTION, 34, FOREST, "motion.decode"};
const model::Session FIRST{"22ab22662cd83e12", "2026-12-21"};
const model::Session SECOND{"61ad92398df8433b", "2026-12-22"};
const model::Application APP{"THEFOREST.EXE", "242760", "fixture", "Unity"};

db::Recipe Read(std::string_view value) {
  db::Recipe result;
  Check(result.Set(value), "recipe size");
  return result;
}

void Evidence(const Json& baseline) {
  const auto& games = baseline.at("games");
  Check(!model::Identify(games, {"TheForest.exe", "999999"}) && !model::Identify(games, {"other.exe", "242760"}),
        "explicit store and executable conflicts");
  Check(model::Identify(games, {"theforest.EXE"}) && model::Identify(games, {"", "242760"}),
        "absent store or executable");
  model::Catalog catalog;
  catalog.Import(baseline, APP);
  catalog.Restore({});
  auto here = FIELD;
  const auto motion = catalog.Find(here);
  Check(catalog.game_id == "the-forest" && motion.Direct() && motion.score == 98
            && motion.source == db::Source::SHARED && motion.recipe.value == std::string_view("plain/uv/x-/y-"),
        "known game and real signed UV convention");
  Check(!catalog.Record({here, motion.recipe, db::Evidence::PROVEN}, FIRST)
            && !catalog.Record({here, motion.recipe, db::Evidence::LOCATED}, FIRST)
            && catalog.entries.at(here).learned.empty(), "confirmed lookup never writes a shared copy");
  Check(!catalog.Record({here, {}, db::Evidence::MISSING}, FIRST)
            && catalog.entries.at(here).selection.missing && !catalog.entries.at(here).selection.zh.empty()
            && catalog.Find(here).Direct(), "reported stable absence only suggests settings");
  catalog.Record({here, {}, db::Evidence::AVAILABLE}, FIRST);
  Check(!catalog.entries.at(here).selection.missing, "advice cleared without changing score");

  ++here.layout;
  Check(!catalog.Find(here).Known(), "different layout");
  here = FIELD;
  here.route = db::Route::CARRIER;
  Check(!catalog.Find(here).Known(), "different route");
  here = FIELD;
  here.api = db::Api::VULKAN;
  Check(!catalog.Find(here).Known(), "different API");
  here = FIELD;
  here.format = 16;
  Check(!catalog.Find(here).Known(), "different format");
  here = FIELD;
  here.field = db::Field::DEPTH;
  here.method = "depth.attachment";
  Check(!catalog.Find(here).Known(), "other field still discovers");
  auto depth = Read("attachment");
  depth.words[0] = 2;
  depth.count = 1;
  Check(catalog.Record({here, depth, db::Evidence::LOCATED}, FIRST) && catalog.Find(here).score == 55,
        "a stable position is a hint");
  Check(!catalog.Record({here, depth, db::Evidence::LOCATED}, SECOND), "elapsed time cannot promote a hint");
  Check(catalog.Record({here, depth, db::Evidence::PROVEN}, FIRST), "first real proof");
  for (unsigned i = 0; i < 100; ++i) {
    Check(!catalog.Record({here, depth, db::Evidence::PROVEN}, FIRST), "repeat cannot add evidence");
  }
  Check(catalog.Find(here).score == 88 && !catalog.Find(here).Direct(), "one launch");
  Check(catalog.Record({here, depth, db::Evidence::PROVEN}, SECOND)
            && catalog.Find(here).Direct() && catalog.Find(here).source == db::Source::LOCAL, "two launches");
  Check(catalog.Record({FIELD, motion.recipe, db::Evidence::CONTRADICTION}, SECOND), "contradicted shared field");
  Check(!catalog.Find(FIELD).Known() && catalog.Find(here).Direct(), "field-specific correction");
  Check(!catalog.Record({FIELD, motion.recipe, db::Evidence::CONTRADICTION}, SECOND), "loss deduplicated");
  for (const bool contrary_first : {false, true}) {
    model::Local candidate;
    if (contrary_first) candidate.Apply(db::Evidence::CONTRADICTION, FIRST);
    candidate.Apply(db::Evidence::PROVEN, FIRST);
    candidate.Apply(db::Evidence::CONTRADICTION, FIRST);
    candidate.Apply(db::Evidence::PROVEN, SECOND);
    Check(candidate.Score() == 88 && candidate.verified_sessions == 1 && candidate.contradictions == 1,
          "companion ordering cannot turn same-session conflict into independent confirmation");
  }
  Check(catalog.Record({FIELD, Read("plain/uv/x+/y-"), db::Evidence::PROVEN}, SECOND)
            && catalog.Find(FIELD).state == db::State::LEARNING, "alternate proof");
  auto export_rules = model::Proposals(catalog, db::Api::DX11, db::Route::NATIVE);
  Check(export_rules.size() == 2 && export_rules.dump().find(FIRST.id) == std::string::npos
            && export_rules[0]["fields"][0]["confidence"]["verified_sessions"] == 0
            && export_rules[0]["fields"][0]["confidence"]["source"] == "community", "neutral export");
  Check(model::Proposals(catalog, db::Api::DX11, db::Route::CARRIER).empty(), "route-specific report");
  here.route = db::Route::BRIDGE;
  Check(catalog.Record({here, Read("plain/pixels/x+/y-"), db::Evidence::PROVEN}, FIRST), "source learned");
  const auto from_carrier = model::Proposals(catalog, db::Api::DX11, db::Route::CARRIER);
  Check(from_carrier.size() == 1 && from_carrier[0].at("route") == "bridge"
            && model::Proposals(catalog, db::Api::DX11, db::Route::NATIVE).size() == 2,
        "carrier exports the source's own binding, not a native or carrier binding");
}

void MultiLayout(const Json& baseline) {
  auto fixture = baseline;
  auto rule = *std::find_if(fixture.at("rules").begin(), fixture.at("rules").end(), [](const Json& value) {
    return value.at("rule_id") == "nexus-the-forest-dx11-motion";
  });
  auto& rules = fixture["rules"] = Json::array();
  rule["game_id"] = nullptr;
  rule["game_build"] = "other";
  rules.push_back(rule);
  auto load = [&] {
    model::Catalog book;
    book.Import(fixture, APP);
    book.Restore({});
    return book;
  };
  Check(!load().Find(FIELD).Known(), "build-specific match");
  rules[0]["game_build"] = APP.build;
  Check(load().Find(FIELD).Direct(), "engine match");
  model::Catalog delayed;
  delayed.Import(fixture, {"other.exe", "", APP.build});
  delayed.Restore({});
  Check(delayed.NeedsEngine() && !delayed.Find(FIELD).Known(), "engine pending");
  delayed.AssociateEngine("unity");
  Check(!delayed.NeedsEngine() && delayed.Find(FIELD).Direct(), "existing engine observer supplies family");
  {
    auto versioned = fixture;
    auto& engine_rule = versioned["rules"][0];
    engine_rule["game_build"] = nullptr;
    engine_rule["match"] = {{"scope", "engine"}, {"engine_version", "5.6"}};
    auto& game = *std::find_if(versioned["games"].begin(), versioned["games"].end(), [](const Json& item) {
      return item["game_id"] == "the-forest";
    });
    auto lookup = [&](const model::Application& app) {
      model::Catalog book;
      book.Import(versioned, app);
      book.Restore({});
      book.AssociateEngine("Unity");
      return book.Find(FIELD);
    };
    game["engine_version"] = "5.6";
    Check(lookup(APP).Direct(), "matching engine field inherits reviewed evidence");
    game["engine_version"] = "5.7";
    Check(lookup(APP).Known() && !lookup(APP).Direct(), "other engine release keeps the binding for learning");
    const auto unknown = lookup({"unlisted.exe", "", APP.build});
    Check(unknown.Known() && !unknown.Direct(), "an unlisted game can still learn the versioned recipe");
  }
  auto identical = rules[0];
  identical["fields"][0]["confidence"]["state"] = "learning";
  rules.push_back(identical);
  Check(load().Find(FIELD).Direct(), "equivalent learning hint cannot downgrade reading");
  std::swap(rules[0], rules[1]);
  Check(load().Find(FIELD).Direct(), "equivalent confirmation independent of insertion order");
  rules.erase(rules.begin());
  auto& prior = rules[0]["fields"][0]["confidence"];
  prior["state"] = "learning";
  prior["score"] = 86;
  auto warm = load();
  Check(!warm.Find(FIELD).Direct() && warm.Find(FIELD).Known(), "warm recipe first");
  warm.Record({FIELD, Read("plain/uv/x-/y-"), db::Evidence::PROVEN}, FIRST);
  Check(warm.Find(FIELD).Direct() && warm.Find(FIELD).source == db::Source::COMBINED, "matching independent proof");
  rules.push_back(rule);
  rules.back()["game_build"] = APP.build;
  rules.back()["fields"][0]["value"] = "plain/uv/x+/y-";
  rules[0]["fields"][0]["confidence"] = rules[1]["fields"][0]["confidence"];
  Check(load().Find(FIELD).state == db::State::LEARNING, "equal conflicts require learning");
  const auto conflict = load().Find(FIELD);
  std::swap(rules[0], rules[1]);
  Check(std::string_view(load().Find(FIELD).recipe.value) == conflict.recipe.value,
        "submission order does not pick the winner");
  rules[1]["fields"][0]["confidence"]["score"] = 99;
  Check(load().Find(FIELD).Direct(), "stronger evidence resolves conflict");
  rules.clear();
  Check(!load().Find(FIELD).Known(), "withdrawn shared reading absent on next launch");
}

void Files(const fs::path& path) {
  auto key = FIELD;
  key.layout = db::Layout({FOREST, 2});
  const auto recipe = Read("plain/pixels/x+/y+");
  const std::array first{model::Event{FIELD, recipe, db::Evidence::PROVEN}};
  const std::array other{model::Event{key, recipe, db::Evidence::PROVEN}};
  DWORD a = 1, b = 1;
  std::thread worker([&] { a = model::Merge(path, FIRST, first); });
  std::thread companion([&] { b = model::Merge(path, FIRST, other); });
  worker.join();
  companion.join();
  Check(!a && !b && !model::Merge(path, FIRST, first), "concurrent merge");
  model::Records records;
  Check(model::ReadRecords(path, &records) && records.size() == 2
            && records.at(FIELD).at(recipe).verified_sessions == 1, "replay once");
  Check(!model::Merge(path, SECOND, first), "new game launch");
  records.clear();
  Check(model::ReadRecords(path, &records) && records.at(FIELD).at(recipe).Score() == 96
            && records.at(key).at(recipe).Score() == 88, "separate launch, separate layouts");
  auto local = model::Serialize(records);
  for (auto& row : local["records"]) {
    row["confidence"]["state"] = "confirmed";
    row["confidence"]["score"] = 100;
  }
  auto broken = local["records"][0];
  broken["words"] = Json::array({-1});
  local["records"].push_back(broken);
  records.clear();
  Check(model::RestoreRecords(local, &records) && records.at(key).at(recipe).Score() == 88,
        "ignore edited score and invalid word");
  const std::array challenge{model::Event{FIELD, recipe, db::Evidence::CONTRADICTION}};
  Check(!model::Merge(path, SECOND, challenge), "contradiction stored");
  records.clear();
  Check(model::ReadRecords(path, &records) && !records.at(FIELD).at(recipe).Score()
            && records.at(key).at(recipe).Score() == 88, "persisted correction only on affected layout");
  const auto truncated = path.parent_path() / "truncated.json";
  std::ofstream(truncated) << "{";
  records.clear();
  Check(!model::ReadRecords(truncated, &records) && !model::Merge(truncated, FIRST, first)
            && model::ReadRecords(truncated, &records) && records.size() == 1
            && fs::file_size(truncated.native() + L".invalid") == 1, "corrupt cache relearns with backup");
  const auto future = path.parent_path() / "future.json";
  std::ofstream(future) << R"({"schema_version":2})";
  Check(model::Merge(future, FIRST, first) == ERROR_INVALID_DATA && fs::file_size(future) == 20, "newer cache retained");
}

void Calibrations(const fs::path& path) {
  const auto recipe = Read("plain/uv/x-/y-");
  std::string_view build;
  const auto load = [&]() {
    model::Records records;
    Check(model::ReadRecords(path, &records), "read persisted calibrations");
    return records;
  };
  const auto export_rule = [&](model::Records records) {
    model::Catalog book;
    book.game_id = "the-forest";
    book.game_build = build;
    book.Restore(std::move(records));
    Check(model::Proposals(book, FIELD.api, FIELD.route).empty(), "inactive events are private");
    book.Find(FIELD);
    const auto rules = model::Proposals(book, FIELD.api, FIELD.route);
    Check(rules.size() == 1 && rules.dump().find(FIRST.id) == std::string::npos
              && rules.dump().find(SECOND.id) == std::string::npos, "no launch identifiers in proposals");
    return rules[0];
  };
  const std::array proof{model::Event{FIELD, recipe, db::Evidence::PROVEN}};
  const std::array conflict{model::Event{FIELD, recipe, db::Evidence::CONTRADICTION}};
  const std::array located{model::Event{FIELD, recipe, db::Evidence::LOCATED}};
  Check(!model::Merge(path, FIRST, located) && load().at(FIELD).at(recipe).calibrations.empty(), "location has no ID");
  DWORD a = 1, b = 1;
  std::thread source([&] { a = model::Merge(path, FIRST, proof); });
  std::thread companion([&] { b = model::Merge(path, FIRST, proof); });
  source.join();
  companion.join();
  Check(!a && !b, "concurrent proof writers");
  auto saved = load();
  const auto& ids = saved.at(FIELD).at(recipe).calibrations;
  Check(ids.size() == 1 && ids.contains("proof-" + FIRST.id), "one committed public ID");
  const auto first = export_rule(saved);
  const auto event = first.at("match").at("calibrations").at(0);
  Check(event.size() == 4 && event.at("event_id") == ids.begin()->second && event.at("outcome") == "proof"
            && event.at("field") == "motion" && event.at("digest").get<std::string>().size() == 64,
        "export only the bound public event");
  Check(!model::Merge(path, FIRST, proof) && export_rule(load()) == first, "repeated export and merge retain identity");

  // Same compact UTF-8 array as the data repository, including the null build.
  auto sample = saved;
  sample.at(FIELD).at(recipe).calibrations.begin()->second = "0123456789abcdef0123456789abcdef";
  const auto python = export_rule(std::move(sample));
  Check(python.at("match").at("calibrations").at(0).at("digest")
            == "1b19e4ff1b98063561489a22be92324fb49ba0337f23f4ed6ee3474468d46177"
            && python.at("rule_id") == first.at("rule_id"), "portable calibration digest, stable rule ID");

  // Two learners start with one proof. One flushes after the other has
  // already confirmed the reading on disk.
  const model::Session delayed{"507c5a4bd7816f33", "2026-12-23"};
  model::Catalog learner;
  learner.Restore(saved);
  Check(learner.Record(proof.front(), delayed), "independent calibration queued before confirmation");
  Check(!model::Merge(path, SECOND, proof), "second launch stores separate event");
  const auto independent = export_rule(load()).at("match").at("calibrations");
  Check(independent.size() == 2 && independent[0] == event && independent[1]["event_id"] != event["event_id"],
        "independent proof retains its own ID");
  model::Catalog confirmed;
  confirmed.Restore(load());
  Check(confirmed.Find(FIELD).Direct() && !confirmed.Record(proof.front(), delayed),
        "using a confirmed reading does not schedule another proof");
  Check(!model::Merge(path, delayed, proof), "flush the queued calibration");
  const auto after = load();
  const auto merged = export_rule(after).at("match").at("calibrations");
  Check(after.at(FIELD).at(recipe).verified_sessions == 3 && merged.size() == 3
            && merged[0] == independent[0] && merged[1] == independent[1]
            && !model::Merge(path, delayed, proof) && export_rule(load()).at("match").at("calibrations") == merged,
        "late independent calibration survives reload and repeated export once");
  Check(!model::Merge(path, SECOND, conflict) && !model::Merge(path, SECOND, proof), "same-launch dispute dominates");
  const auto disputed = export_rule(load()).at("match").at("calibrations");
  Check(disputed.size() == 3 && disputed[0] == event && disputed[1] == merged[2] && disputed[2]["outcome"] == "conflict"
            && disputed[2]["event_id"] != independent[1]["event_id"] && !model::Merge(path, SECOND, conflict)
            && export_rule(load()).at("match").at("calibrations") == disputed, "one conflict replaces its own proof");

  auto old = model::Serialize(saved);
  old.erase("producer_build");
  auto& row = old["records"][0];
  row.erase("calibrations");
  std::ofstream(path, std::ios::binary) << old.dump();
  build = "1.2.3";
  Check(!model::Merge(path, FIRST, proof, build) && export_rule(load()).at("match").empty()
            && load().at(FIELD).at(recipe).Score() == 88 && Json::parse(std::ifstream(path, std::ios::binary)) == old,
        "a repeated legacy proof neither rewrites the cache nor invents an event");
  Check(!model::Merge(path, SECOND, proof, build) && load().at(FIELD).at(recipe).calibrations.size() == 1
            && load().at(FIELD).at(recipe).Score() == 96, "only genuine new evidence gets an ID");
  const auto mixed = export_rule(load()).at("match").at("calibrations");
  Check(mixed.size() == 1 && mixed[0].at("event_id") == load().at(FIELD).at(recipe).calibrations.at("proof-" + SECOND.id),
        "a legacy proof and a new event export only the new calibration");
  row["calibrations"] = {{"located", "0123456789abcdef0123456789abcdef"},
                          {"proof-" + FIRST.id, "BAD"}, {"proof-" + SECOND.id, "0123456789abcdef0123456789abcdef"}};
  model::Records invalid;
  Check(model::RestoreRecords(old, &invalid) && invalid.at(FIELD).at(recipe).calibrations.empty()
            && invalid.at(FIELD).at(recipe).Score() == 88, "ignore malformed or unrelated calibration metadata");

  auto bridge = FIELD;
  bridge.route = db::Route::BRIDGE;
  auto binding = recipe;
  binding.count = 2;
  binding.words[0] = 2;
  binding.words[1] = 19;
  const std::array disputed_binding{model::Event{bridge, binding, db::Evidence::CONTRADICTION}};
  std::thread producer([&] { a = model::Merge(path, FIRST, disputed_binding, build); });
  std::thread carrier([&] { b = model::Merge(path, FIRST, disputed_binding, build); });
  producer.join();
  carrier.join();
  auto shared = load();
  auto& bridge_ids = shared.at(bridge).at(binding).calibrations;
  Check(!a && !b && bridge_ids.size() == 1 && bridge_ids.contains("conflict-" + FIRST.id),
        "Bridge and Carrier share a single conflict event without a prior proof");
  bridge_ids.begin()->second = "abcdef0123456789abcdef0123456789";
  model::Catalog book;
  book.game_id = "the-forest";
  book.game_build = build;
  book.Restore(std::move(shared));
  book.Find(bridge);
  const auto from_source = model::Proposals(book, bridge.api, db::Route::BRIDGE);
  Check(from_source == model::Proposals(book, bridge.api, db::Route::CARRIER)
            && Json::parse(std::ifstream(path, std::ios::binary)).at("producer_build") == from_source.at(0).at("game_build")
            && from_source.at(0).at("match").at("calibrations").at(0).at("digest")
                == "a3b67af5633813885340d85c954a78e8f0add85a677d0cc6160ce99ddc62be34",
        "conflict digest binds the source route, game build and recipe words");

  auto sink = bridge;
  sink.route = db::Route::CARRIER;
  const std::array batch{conflict.front(), model::Event{bridge, recipe, db::Evidence::PROVEN},
                         model::Event{sink, recipe, db::Evidence::PROVEN}};
  fail_next_calibration_id = true;
  Check(!model::Merge(path, SECOND, batch, build) && !fail_next_calibration_id,
        "optional random ID failure cannot block a correction or the rest of the batch");
  Check(!model::Merge(path, SECOND, batch, build), "retry without manufacturing a missing ID");
  auto recovered = load();
  const auto& corrected = recovered.at(FIELD).at(recipe);
  Check(corrected.contradictions == 1 && !corrected.Score() && corrected.verified_sessions == 1
            && corrected.calibrations.empty() && corrected.evidence_ids.back() == "conflict-" + SECOND.id,
        "the disputed proof is removed even when the correction has no public ID");
  const auto& producer_ids = recovered.at(bridge).at(recipe).calibrations;
  const auto& receiver_ids = recovered.at(sink).at(recipe).calibrations;
  Check(producer_ids.size() == 1 && receiver_ids.size() == 1 && producer_ids != receiver_ids,
        "an independent Carrier observation never inherits the source event ID");
  book.Restore(std::move(recovered));
  book.Find(FIELD);
  book.Find(sink);
  Check(model::Proposals(book, FIELD.api, FIELD.route).empty()
            && model::Proposals(book, bridge.api, db::Route::BRIDGE).size() == 2
            && model::Proposals(book, sink.api, db::Route::CARRIER).size() == 3,
        "unnumbered conflict cannot revive an earlier proof or hide independent observations");
  const model::Session later{"bc588ef0bf2d4208", "2026-12-23"};
  fail_next_calibration_id = true;
  Check(!model::Merge(path, later, proof, build) && !fail_next_calibration_id && !model::Merge(path, later, proof, build)
            && load().at(FIELD).at(recipe).Score() == 88 && export_rule(load()).at("match").empty(),
        "an unnumbered later proof keeps the private result and the legacy proposal on replay");
}

template <typename CheckReady>
void Await(CheckReady check, const char* what) {
  const auto start = GetTickCount64();
  while (!check()) {
    if (GetTickCount64() - start > 10000) throw std::runtime_error(what);
    Sleep(5);
  }
}

// A missing t4 must leave ordinary velocity discovery available without
// discarding the shader's independent depth binding.
void ReplayDx11(pr::Tag tag, bool moved) {
  using namespace renodx::addons::dlss5::scene_feed::dx11;
  auto tracker = std::make_unique<discovery::Tracker>();
  const auto image = [](uintptr_t id, uint32_t slot, DXGI_FORMAT format, Kind kind) {
    return Surface{.id = id, .slot = slot, .width = 320, .height = 192, .format = format, .storage = format, .kind = kind};
  };
  for (uint32_t n = 1; n <= 5; ++n) {
    Pass pass{.frame = {n, 1, 320, 192}, .index = 2,
              .shader = {.reflected = true, .generation = 123, .program = tag},
              .viewport = {.Width = 320, .Height = 192, .MaxDepth = 1}, .input_count = 4, .output_count = 1};
    pass.inputs[0] = image(1, 1, DXGI_FORMAT_R32_FLOAT, Kind::DEPTH);
    pass.inputs[0].depth_stencil = true;
    pass.inputs[0].storage = DXGI_FORMAT_R32_TYPELESS;
    pass.inputs[1] = image(2, 2, DXGI_FORMAT_R11G11B10_FLOAT, Kind::COLOR);
    pass.inputs[2] = image(10 + (n & 1), 3, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
    pass.inputs[3] = image(3, moved ? 7 : 4, DXGI_FORMAT_R16G16B16A16_SNORM, Kind::MOTION);
    pass.outputs[0] = image(11 - (n & 1), 0, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
    tracker->Begin(pass.frame, true, false, true);
    discovery::Geometry draw{.colors = {pass.inputs[1], pass.inputs[3]}, .depth = pass.inputs[0],
                             .viewport = pass.viewport, .depth_reversed = true, .depth_writable = true};
    draw.depth.format = DXGI_FORMAT_D32_FLOAT;
    tracker->Draw(draw, 24);
    tracker->Record(&pass);
    const auto proof = tracker->Finish(pass.outputs[0].id);
    if (n != 5) continue;
    const auto& last = tracker->scene.last;
    Check(proof.confirmed && proof.motion == 3 && pass.graph.depth == 0 && pass.graph.color == 1
              && pass.graph.history == 2 && pass.graph.motion == 3 && last.directedDepth == 1,
          "DX11 shared PS: displayed history, depth and velocity");
    constexpr MotionEncoding yz{MotionEncoding::Basis::NDC_CURRENT, true};
    Check(last.directedMotion == (moved ? 0u : 3u) && pass.inputs[3].motion_encoding == (moved ? MotionEncoding{} : yz),
          "DX11 shared PS: YZ current jitter or independently discovered motion");
  }
}

void ReplayDx12(pr::Tag tag, bool moved) {
  namespace taa = renodx::addons::dlss5::scene_feed::taa_dx12;
  namespace shader = renodx::addons::dlss5::scene_feed::shader_dx12;
  // Opaque CPU identities, in descriptor visit order rather than register order.
  std::array<uintptr_t, 5> ids{};
  const auto image = [&](size_t id, DXGI_FORMAT format) {
    return taa::Binding{reinterpret_cast<ID3D12Resource*>(&ids[id]), 320, 192, format};
  };
  auto reads = std::array{image(0, DXGI_FORMAT_R16G16_FLOAT), image(1, DXGI_FORMAT_R32_FLOAT),
                          image(2, DXGI_FORMAT_R11G11B10_FLOAT), image(3, DXGI_FORMAT_R16G16B16A16_FLOAT)};
  auto output = image(4, DXGI_FORMAT_R16G16B16A16_FLOAT);
  shader::Targets slots{.program = pr::Read(tag)};
  slots.View(moved ? 7 : 4, 0, reads[0].format, false);
  for (uint32_t i = 1; i < reads.size(); ++i) slots.View(i, i, reads[i].format, false);
  slots.View(0, 0, output.format, true, true);
  Check(slots.Temporal() && slots.color == 2 && slots.depth == 1 && slots.history == 3 && slots.output == 0
            && slots.motion == (moved ? UINT32_MAX : 0u), "DX12 shared PS: compact descriptor roles");
  taa::DisplayPath path;
  path.Begin(1);
  for (unsigned n = 1; n <= 5; ++n) {
    taa::Batch batch;
    for (unsigned i = 0; i < 3; ++i) batch.Write(taa::Identity(reads[i].resource));
    auto offer = path.Observe(batch, 123, {.reads = reads, .writes = {&output, 1}, .targets = &slots, .pixel = true});
    path.Submit(batch);
    path.Finish(taa::Identity(output.resource));
    if (n == 5) {
      constexpr MotionEncoding xy{MotionEncoding::Basis::NDC_CURRENT};
      Check(offer && !offer->replaceable && offer->motion.resource == reads[0].resource
                && offer->depth.resource == reads[1].resource && offer->color.resource == reads[2].resource
                && offer->output.resource == output.resource && offer->motion_encoding == (moved ? MotionEncoding{} : xy),
            "DX12 shared PS: XY current jitter or independently discovered motion");
    }
    std::swap(reads[3], output);
  }
}

void SharedReaders(const Json& data) {
  constexpr auto route = db::Route::NATIVE;
  struct Title {
    model::Application app;
    std::string_view id;
  };
  const Title titles[] = {{{"re2.exe", "883710"}, "resident-evil-2"}, {{"re3.exe", "952060"}, "resident-evil-3"},
                          {{"unlisted.exe", "", "", "unrelated name"}, ""}};
  uint64_t layout11 = 0, layout12 = 0;
  for (const auto& [app, id] : titles) {
    model::Catalog book;
    book.Import(data, app, route);
    book.Restore({});
    const auto* game = model::Identify(data.at("games"), app);
    Check(book.game_id == id && (game != nullptr) == !id.empty(), "shared reader game identity");
    pr::Publish(pr::Compile(data, book, route));
    const auto identify = [&](db::Api api, uint32_t fnv, const char* prefix, uint64_t& layout) {
      const auto tag = pr::Identify(api, false, nullptr, 0, 0, fnv);
      const auto binding = pr::Read(tag);
      Check(binding && binding->Get(db::Field::MOTION).source == db::Source::SHARED
                && binding->Get(db::Field::DEPTH).source == db::Source::SHARED,
            "shared program selected by shader");
      if (!layout) layout = binding->layout;
      Check(layout && binding->Get(db::Field::MOTION).layout == layout && binding->Get(db::Field::DEPTH).layout == layout,
            "shared fields retain the same layout across titles");
      if (game) {
        const auto& links = game->at("rule_ids");
        Check(std::find(links.begin(), links.end(), prefix + model::Hex(binding->layout)) != links.end(),
              "title links the consumed layout");
      }
      return tag;
    };
    const auto dx11 = identify(db::Api::DX11, 0xddfad309u, "program-dx11-ps-", layout11);
    const auto dx12 = identify(db::Api::DX12, 0x89b84994u, "program-dx12-ps-", layout12);
    for (bool moved : {false, true}) {
      ReplayDx11(dx11, moved);
      ReplayDx12(dx12, moved);
    }
    pr::Publish(nullptr);
    std::printf("PASS CPU %s shared readers and changed-slot discovery DX11=%s DX12=%s\n",
                app.executable.c_str(), model::Hex(layout11).c_str(), model::Hex(layout12).c_str());
  }
}

void Programs(const Json& data) {
  using enum db::Field;
  using enum db::Api;
  const auto table = std::make_shared<pr::Index>();
  auto& crc = table->Add(DX11, true, pr::Hash::CRC32, 101);
  auto& fnv = table->Add(DX11, true, pr::Hash::FNV32, 102);
  crc.Get(MOTION) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.srv", .score = 96, .layout = 301};
  fnv.Get(DEPTH) = {.state = db::State::CONFIRMED, .slot = 4, .method = "shader.srv", .score = 95, .layout = 302};
  fnv.GetWrite(MOTION) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.uav", .score = 95};
  pr::BeginLoad();
  const auto early = pr::Identify(DX11, true, nullptr, 0, 101, 102);
  pr::Publish(table);
  const auto tag = pr::Identify(DX11, true, nullptr, 0, 101, 102);
  const auto combined = pr::Read(tag);
  Check(combined && pr::Read(early) == combined && combined->Get(MOTION).layout == 301
            && combined->Get(DEPTH).layout == 302 && combined->GetWrite(MOTION).Direct()
            && pr::Read(pr::Identify(DX11, true, nullptr, 0, 101, 102)) == combined, "independent signature fields");
  const auto single = pr::Read(pr::Identify(DX11, true, nullptr, 0, 101));
  Check(single && single->Get(MOTION).Direct() && !single->Get(DEPTH).Known(), "other shader retains only own fields");
  pr::Publish(nullptr);
  Check(!pr::Read(early) && !pr::Read(tag), "unloaded combined bindings");
  if (!std::ranges::any_of(data.at("rules"), [](const Json& row) {
        return row.at("match").value("scope", "") == "shader";
      })) return;  // The previous offline baseline had only reviewed full layouts.
  SharedReaders(data);

  constexpr char temporal[] = "PostProcess\\TempAA";
  constexpr char vertex[] = "Model_Velo";
  for (const auto route : {db::Route::NATIVE, db::Route::BRIDGE}) {
    model::Catalog book;
    book.Import(data, {"unlisted.exe", "", "", "unrelated name"}, route);
    book.Restore({});
    pr::BeginLoad();
    const auto boot = pr::Identify(DX12, false, temporal, sizeof(temporal));
    pr::Publish(pr::Compile(data, book, route));
    const auto late = pr::Identify(DX12, false, temporal, sizeof(temporal));
    const auto taa = pr::Read(boot);
    Check(taa && taa == pr::Read(late) && taa->Get(MOTION).value == "srv.xy.height--", "late and early program names");
    const auto vs = pr::Read(pr::Identify(DX12, false, vertex, sizeof(vertex), 0, 0, true));
    Check(vs && vs->Get(CAMERA).Direct() && vs->Get(JITTER).words[2] == 280, "vertex-specific camera");
    const auto read = [](db::Api api, bool cs, uint32_t code) {
      return pr::Read(pr::Identify(api, cs, nullptr, 0, 0, code));
    };
    const auto resident = read(DX11, false, 0xddfad309u);
    Check(resident && resident->Get(MOTION).Srv(4, 10) && resident->Get(MOTION).value == "srv.yz.ndc+-.current"
              && resident->Get(DEPTH).slot == 1 && resident->Get(JITTER).Direct(), "shared RE engine slots");
    const auto native = read(DX12, false, 0x89b84994u);
    Check(native && native->Get(MOTION).value == "srv.xy.ndc+-.current", "separate RE bindings by API");
    const auto dx11 = read(DX11, true, 0x37876d91);
    const auto dx12 = read(DX12, true, 0x37876d91);
    Check(dx11 && dx12 && dx11->Get(MOTION).value == "srv.xy.ue4"
              && dx11->Get(CAMERA).slot == 1 && dx12->Get(CAMERA).slot == 4, "same pass, different constant registers");
    const auto reconstruct = read(DX12, true, 0x7bfbae60);
    Check(reconstruct && reconstruct->pass == "fsr2-reconstruct" && reconstruct->Get(RESET).words[1] == 28
              && reconstruct->Get(MOTION).slot == 0 && reconstruct->Get(DEPTH).slot == 1,
          "embedded reconstruction phase");
    const auto update = read(DX12, true, 0x1bf8ea52);
    Check(update && update->Get(HISTORY).slot == 5 && update->GetWrite(HISTORY).slot == 0
              && update->Get(PASS).slot == 3, "history in, history out and scene out stay independent");
    renodx::addons::dlss5::scene_feed::enabled = false;
    Check(!pr::Read(boot) && !pr::Read(late), "discovery off");
    renodx::addons::dlss5::scene_feed::enabled = true;
    pr::Publish(nullptr);
  }
  std::puts("PASS source shader bindings, startup, read/write and API separation");
}

void Host(Json data, int stage, const fs::path& directory) {
  Check(SetEnvironmentVariableW(L"LOCALAPPDATA", directory.c_str()) && SetEnvironmentVariableW(L"SteamAppId", L"242760"),
        "fixture isolated");
  const auto paths = db::DatabasePaths({});
  Check(paths.cache.is_absolute() && paths.cache.lexically_relative(directory).native().find(L"..") != 0, "cache root");
  if (stage == 1) {
    // This private, writable test catalog advertises the test executable.
    for (auto& game : data.at("games")) {
      if (game.at("game_id") == "the-forest") game["executables"] = {"scene_database_tests.exe"};
    }
    fs::create_directories(paths.cache.parent_path());
    std::ofstream out(paths.cache, std::ios::binary);
    out << data.dump();
    Check(out.good(), "fixture published");
  }
  // In the add-on, each work item holds the DLL until its callback returns.
  // The test host is the EXE itself, so drain retired owners before CRT exit.
  std::vector<std::weak_ptr<db::host::Runtime>> retired;
  const auto detach = [&] {
    retired.emplace_back(db::host::current.load());
    db::host::Stop();
  };
  db::host::Start(GetModuleHandleW(nullptr), db::Route::NATIVE);
  db::device_api.store(db::SourceApi(0xb000));
  Await(db::Ready, "background initialization");
  db::Key req{db::Api::SOURCE, db::Route::PROCESS, FIELD.field, FIELD.format, FIELD.layout, "motion.decode"};
  const auto hit = db::Lookup(req);
  Check(hit.Direct() && hit.source == db::Source::SHARED, "shared discovery");
  const auto view = db::Snapshot();
  Check(view.game_id == "the-forest" && view.route == "native" && view.api == "dx11"
            && view.fields.size() == 1 && !view.fields.front().en.empty() && view.fields.front().route == "native"
            && view.fields.front().layout == model::Hex(FOREST) && view.data_version == data.at("data_version")
            && !view.pending_version && !view.update_failed && !view.save_error, "active field diagnostic");
  const auto published = db::SharedSnapshot();
  db::Lookup(req);
  Check(db::SharedSnapshot() == published, "stable snapshot retained");
  db::Record(req, hit.recipe, db::Evidence::MISSING);
  Check(db::SharedSnapshot()->fields.front().missing && !published->fields.front().missing, "missing observed");
  db::Record(req, hit.recipe, db::Evidence::AVAILABLE);
  Check(!db::SharedSnapshot()->fields.front().missing, "recovered");
  Check(db::ReportsDirectory() == paths.cache.parent_path() / L"Reports", "report path");
  req.layout = db::Layout({FOREST, 4});
  const auto before = db::Lookup(req);
  Check(stage == 1 ? !before.Known() : stage == 2 ? before.Known() && !before.Direct() : before.Direct(), "restart state");
  const auto file = db::host::IdentifyGame(GetModuleHandleW(nullptr), db::Route::NATIVE).learned;
  if (stage != 3) {
    fs::create_directories(file.parent_path());
    renodx::addons::dlss5::presets::internal::Handle lock;
    Check(!db::AcquireFileLock(file.native() + L".lock", lock), "hold proof writer");
    db::Record(req, Read("plain/pixels/x+/y-"), db::Evidence::PROVEN);
    const auto prior = db::ExportRules();
    Check(stage == 1 ? prior.empty() : prior.at(0).at("match").at("calibrations").size() == 1,
          "a pending proof cannot be submitted as an old eventless record");
  }
  Check(db::Lookup(req).Direct() == (stage != 1), "in-session promotion");
  Json events;
  Await([&] {
    const auto rules = db::ExportRules();
    if (rules.size() != 1 || !rules[0].at("match").contains("calibrations")) return false;
    events = rules[0].at("match").at("calibrations");
    return events.size() == (stage == 1 ? 1u : 2u);
  }, "selected local proposal with committed calibrations");
  const auto exported = db::ExportRules().at(0);
  Check(exported.at("match").at("calibrations") == events, "stable repeated export");
  Check(exported.at("game_build").is_null()
            && Json::parse(std::ifstream(file, std::ios::binary)).at("producer_build") == exported.at("game_build"),
        "an unversioned executable persists the same null build as the exported proposal");
  const auto previous_export = directory / "last-export.json";
  if (stage != 1) {
    std::ifstream input(previous_export, std::ios::binary);
    const auto previous = Json::parse(input);
    Check(previous[0] == events[0] && (stage != 3 || previous == events), "preserved across separate game processes");
  }
  std::ofstream(previous_export, std::ios::binary) << events.dump();
  detach();
  Check(!db::Ready() && !db::Lookup(req).Known() && db::Snapshot().fields.empty(), "unloaded");
  Await([&] {
    model::Records records;
    return model::ReadRecords(file, &records) && records.size() == 1
        && records.begin()->second.begin()->second.verified_sessions == (stage == 1 ? 1u : 2u);
  }, "background merge completion");
  if (stage == 3) {
    const auto start = [] {
      db::host::Start(GetModuleHandleW(nullptr), db::Route::NATIVE);
      db::device_api.store(db::Api::DX11);
      Await(db::Ready, "restart");
    };
    start();
    {
      renodx::addons::dlss5::presets::internal::Handle lock;
      Check(!db::AcquireFileLock(file.native() + L".lock", lock), "hold writer");
      db::Record(req, before.recipe, db::Evidence::CONTRADICTION);
      detach();
      start();
      Check(!db::Lookup(req).Direct() && db::ExportRules().empty(), "pending correction cannot export a stale proof");
    }
    detach();
    Await([&] {
      model::Records records;
      return model::ReadRecords(file, &records) && records.size() == 1
          && records.begin()->second.begin()->second.contradictions == 1
          && records.begin()->second.begin()->second.calibrations.size() == 3;
    }, "pending contradiction saved once");
    start();
    db::Lookup(req);
    const auto corrected = db::ExportRules().at(0).at("match").at("calibrations");
    Check(corrected.size() == 3 && corrected[0] == events[0] && corrected[1] == events[1]
              && corrected[2].at("outcome") == "conflict", "export actual conflict after pending write and reload");
    detach();
  }
  for (unsigned i = 0; i < 4; ++i) {
    db::host::Start(GetModuleHandleW(nullptr), db::Route::BRIDGE);
    detach();
  }
  Await([&] {
    return std::all_of(retired.begin(), retired.end(), [](const auto& owner) { return owner.expired(); });
  }, "retired callbacks");
  Check(!db::Ready(), "no stale publication after unload");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 3, "expected a reviewed catalog and a session number");
    const auto data = db::LoadSnapshot({fs::path(argv[1]), {}}, &db::Validate);
    Check(data.version != 0, "actual offline catalog");
    const auto stage = _wtoi(argv[2]);
    if (stage == 1) {
      Evidence(data.document);
      MultiLayout(data.document);
      Programs(data.document);
      Files(fs::current_path() / "multi" / "learned.json");
      Calibrations(fs::current_path() / "multi" / "calibrations.json");
    }
    Host(data.document, stage, fs::current_path() / "local");
    std::puts("PASS scene database");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
}
