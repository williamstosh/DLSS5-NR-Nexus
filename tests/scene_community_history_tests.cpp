/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../scene_database.hpp"

#include <iostream>

namespace db = renodx::addons::dlss5::scene_feed::database;
namespace h = db::history;
namespace c = db::community;
namespace k = db::catalog;
using c::Json;
using c::Path;

int main(int argc, char** argv) {
  try {
    c::Require(argc == 2 || argc == 3);
    const auto root = std::filesystem::absolute(argv[1]) / L"Contribution";
    if (argc == 3 && std::string_view(argv[2]) == "--sync-only") {
      h::Synchronize(root);
      const auto preview = c::Store(root).Preview();
      std::cout << preview.games << " games, " << preview.rule_count << " rules, "
                << preview.calibration_count << " calibrations, " << preview.records << " parts\n";
      c::Require(preview.games == 2 && preview.rule_count == 2 && preview.calibration_count == 2);
      return 0;
    }
    const auto learned = root.parent_path() / L"Learned";
    const auto check = [](bool ok, const char* name) {
      if (!ok) throw std::runtime_error(name);
      std::cout << "PASS " << name << '\n';
    };
    const auto app_path = [&](const k::Application& app) {
      const Json tuple{{"executable", app.executable}, {"app_id", app.app_id}, {"exe_version", app.build}};
      return learned / (h::LearnedKey(tuple) + ".json");
    };
    const auto profile = [](const char* id, const char* app, const char* filename) {
      return Json{{"game_id", id}, {"app_id", app}, {"executables", Json::array({filename})}, {"engine", "Unity"}};
    };
    const Json games = Json::array({profile("one", "123", "Shared.exe"), profile("two", "456", "Shared.exe"),
                                   profile("third", "789", "Other.exe")});
    const k::Application first{"Shared.exe", "123", "1.2.3.4", "Unity"};
    const k::Application second{"Shared.exe", "456", "1.2.3.4", "Unity"};
    const k::Application old_build{"Shared.exe", "123", "1.2.3.3", "Unity"};
    const k::Application legacy{"Other.exe", "789", "1.0", "Unity"};
    const auto first_path = app_path(first);
    const auto second_path = app_path(second);
    const auto old_path = app_path(old_build);
    const auto legacy_path = app_path(legacy);
    check(first_path != second_path && first_path != old_path, "same executable separate verified app/build keys");
    const auto f = h::Binding(first_path, first, "123", "1000", games, 8, 64);
    const auto s = h::Binding(second_path, second, "456", "2000", games, 8, 32);
    check(f["game_id"] == "one" && s["game_id"] == "two" && f["identity"]["store_build"] == "1000"
          && h::Exact(f, first_path.stem().string()) && h::Exact(s, second_path.stem().string()),
          "manifest-bound identity and exact old key");
    const auto ambiguous = h::Binding(first_path, first, "", "", games, 8, 64);
    check(ambiguous["game_id"].is_null() && !h::Exact(ambiguous, first_path.stem().string()),
          "inherited app id cannot choose between identical executable names");
    check(h::Binding(first_path, second, "456", "", games, 8, 64).is_null(),
          "no invented basename/version preimage");

    db::Recipe recipe;
    check(recipe.Set("plain/uv/x-/y-"), "real reader recipe");
    const k::Locator m{db::Api::DX11, db::Route::NATIVE, db::Field::MOTION, 34,
                       0x3d9e8eea2a948e84ull, "motion.decode"};
    auto bridge = m;
    bridge.route = db::Route::BRIDGE;
    auto carrier = m;
    carrier.route = db::Route::CARRIER;
    auto d = m;
    d.api = db::Api::DX12;
    const k::Session a{"22ab22662cd83e12", "2026-12-21"};
    const k::Session b{"61ad92398df8433b", "2026-12-22"};
    const std::array proofs{k::Event{m, recipe, db::Evidence::PROVEN},
                            k::Event{bridge, recipe, db::Evidence::PROVEN},
                            k::Event{carrier, recipe, db::Evidence::PROVEN},
                            k::Event{d, recipe, db::Evidence::PROVEN}};
    check(k::Merge(first_path, a, proofs, first.build) == ERROR_SUCCESS, "committed historical multi-route/API");
    const std::array conflict{k::Event{m, recipe, db::Evidence::CONTRADICTION}};
    check(k::Merge(first_path, b, conflict, first.build) == ERROR_SUCCESS, "real historical contradiction");
    check(k::Merge(second_path, a, std::span(proofs).first(1), second.build) == ERROR_SUCCESS,
          "second game's historical record");
    check(k::Merge(old_path, a, std::span(proofs).first(1), old_build.build) == ERROR_SUCCESS,
          "historical build still unknown");
    k::Records no_public_id;
    k::Local old;
    old.Apply(db::Evidence::PROVEN, a);
    no_public_id[m][recipe] = old;
    auto legacy_data = k::Serialize(no_public_id, legacy.build);
    legacy_data.erase("producer_build");
    c::Write(legacy_path, legacy_data);
    const auto original = c::Read(first_path);
    check(c::Store(root).Preview().games == 0, "no invented history before actual identity");
    check(h::Register(root, ambiguous)["game_id"].is_null(), "retain provisional identity without promotion");
    h::Synchronize(root);
    check(c::Read(root / L"history-pending.json")["unassociated"] == 4, "unassociated historic count");

    const auto resolved = h::Register(root, f);
    check(resolved["game_id"] == "one" && h::Project(root, first_path, resolved) == h::Result::ASSOCIATED,
          "exact later identity closes original historical record");
    h::Register(root, s);
    const auto legacy_binding = h::Binding(legacy_path, legacy, "789", "", games, 8, 64);
    check(h::FindHistoricalBinding(legacy_path, games, 8).is_null(), "no guessed producer version for original v1");
    check(h::FindHistoricalBinding(old_path, games, 8).is_null(), "shared executable needs real producer attribution");
    const k::Application offline{"Other.exe", "789", "2.0", "Unity"};
    const auto offline_path = app_path(offline);
    check(k::Merge(offline_path, a, std::span(proofs).first(1), offline.build) == ERROR_SUCCESS,
          "old untouched unique executable record with actual producer build");
    const auto recovered = h::FindHistoricalBinding(offline_path, games, 8);
    check(h::Exact(recovered, offline_path.stem().string()) && recovered["game_id"] == "third" &&
          recovered["identity"]["matched_by"] == "catalog-and-legacy-key" &&
          !recovered["identity"].contains("app_id"), "exact catalog/producer key recovery without replaying game or claiming manifest");
    h::Register(root, recovered);
    h::Register(root, legacy_binding);
    h::Synchronize(root);
    const auto preview = c::Store(root).Preview();
    check(c::Read(root / L"history-pending.json")["unassociated"] == 1 &&
          preview.games == 3 && preview.rule_count == 7 && preview.calibration_count == 7,
          "cross-game scope aggregation, no duplicate Bridge/Carrier or invented legacy event");
    std::set<std::string> expected_ids, actual_ids;
    for (const auto& row : original.at("records")) {
      if (row.contains("calibrations")) {
        for (const auto& [private_id, event_id] : row.at("calibrations").items()) {
          expected_ids.insert(event_id.get<std::string>());
        }
      }
    }
    for (const auto& entry : std::filesystem::directory_iterator(root / L"parts")) {
      const auto record = c::Read(entry.path());
      const auto payload = c::ValidatedPart(record);
      const auto& value = payload.at("value");
      if (payload["kind"] == "summary") {
        const auto& report = value["report"];
        check(report["nexus_build"].is_null() && report["results"]["nr"]["status"] == "unknown"
              && report["results"]["sr"]["status"] == "unknown" && report["results"]["fg"]["status"] == "unknown"
              && value["observations"].empty() && report["hardware"]["gpu"].is_null(), "no fabricated historical consumer or producer facts");
        check(!value.contains("tuple") && !value["identity"].contains("key"), "private tuple never in transport");
      } else if (payload["kind"] == "calibrations") {
        for (const auto& event : value.at("events")) {
          actual_ids.insert(event["event_id"].get<std::string>());
        }
      }
      check(record["payload"].get<std::string>().find(a.id) == std::string::npos, "private launch identity stays local");
    }
    check(std::includes(actual_ids.begin(), actual_ids.end(), expected_ids.begin(), expected_ids.end()),
          "anonymous calibration IDs intact");
    h::Synchronize(root);
    check(c::Store(root).Preview().records == preview.records && c::Read(first_path) == original,
          "repeat projection idempotent; original learned file unchanged");
    auto mismatched = original;
    mismatched["producer_build"] = "different-exe-build";
    c::Write(first_path, mismatched);
    check(h::Project(root, first_path, resolved) == h::Result::UNASSOCIATED,
          "real producer mismatch stays local");
    c::Write(first_path, original);
    auto disputed = f;
    disputed["game_id"] = "second-title";
    const auto competing = h::Register(root, disputed);
    check(competing["conflict"] == true && competing["game_id"] == "one" &&
          h::Project(root, first_path, competing) == h::Result::UNASSOCIATED,
          "same key conflicting mapped producer not reassigned");
    check(k::ReadRecords(first_path, &no_public_id), "normal legacy learning remains readable");

    const k::Application late{"Shared.exe", "123", "1.2.3.2", "Unity"};
    const auto late_path = app_path(late);
    h::Observe(root, late_path, h::Binding(late_path, late, "123", "999", games, 8, 64));
    const auto late_sidecar = root / L"history" / (late_path.stem().string() + ".json");
    for (int i = 0; i < 100 && !std::filesystem::exists(late_sidecar); ++i) Sleep(20);
    check(h::Exact(c::Read(late_sidecar), late_path.stem().string()),
          "actual Load entry schedules durable first identity on background worker");
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
