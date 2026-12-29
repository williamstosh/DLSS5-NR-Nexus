/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../scene_community.hpp"

#include <iostream>

namespace c = renodx::addons::dlss5::scene_feed::database::community;
using Json = c::Json;

int main(int argc, char** argv) {
  try {
    c::Require(argc >= 2);
    const auto root = std::filesystem::absolute(argv[1]);
    if (argc == 3 && std::string_view(argv[2]) == "--verify-manager") {
      const auto preview = c::Store(root).Preview();
      c::Require(preview.received == 3 && preview.records == 0 && preview.state == "received");
      std::cout << "PASS C++ reads actual NNM receipt after restart\n";
      return 0;
    }
    if (argc == 4 && std::string_view(argv[2]) == "--post") {
      const auto endpoint = std::filesystem::path(argv[3]).wstring();
      const std::atomic_bool stop{false};
      c::Store store(root);
      store.Run([&](std::string_view wire) { return c::Post(endpoint, wire, true); }, stop);
      const auto state = store.Preview();
      c::Require(state.state == "received" && state.pending == 0);
      std::cout << "PASS real WinHTTP loopback matching receipt\n";
      return 0;
    }
    const auto check = [](bool ok, const char* name) {
      if (!ok) throw std::runtime_error(name);
      std::cout << "PASS " << name << '\n';
    };
    check(c::Canonical(Json::array({1., -0., 1e-05, 1e-04, 1e15, 1e16, "样例"}))
          == "[1.0,-0.0,1e-05,0.0001,1000000000000000.0,1e+16,\"样例\"]\n", "canonical numbers and UTF8");
    const auto fixture = [](std::string id) {
      const Json unknown{{"status", "unknown"}, {"motion", nullptr}, {"depth", nullptr}};
      return Json{{"report", {{"game_id", id}, {"game_build", "1.2.3.4"}, {"nexus_build", "3.0.0"}, {"api", "dx11"}, {"route", "native"},
                              {"hdr", nullptr}, {"hardware", {{"gpu", "合成 GPU"}, {"driver", "1.0"}}},
                              {"settings", {{"scene_feed", true}, {"sr_requested", true}}},
                              {"resolution", {{"render", {1920, 1080}}, {"output", {3840, 2160}}}},
                              {"results", {{"nr", unknown}, {"sr", {{"status", "passed"}, {"motion", "native"}, {"depth", "discovered"}}}, {"fg", unknown}}},
                              {"metrics", {{"display_fps", 59.75}, {"base_fps", 60.0}, {"latency_ms", 1e-5}}}, {"source", "community"}, {"evidence_ids", Json::array()}}},
                  {"identity", {{"platform", "steam"}, {"executable", "Synthetic.exe"}, {"app_id", "123"}, {"exe_version", "1.2.3.4"}}},
                  {"observations", Json::array({{{"consumer", "sr"}, {"field", "motion"}, {"requested", true}, {"actual", true}, {"source", "native"}, {"status", "passed"}}})},
                  {"rules", Json::array()}};
    };
    const auto long_root = root / std::wstring(70, L'a') / std::wstring(70, L'b') / std::wstring(70, L'c');
    check(long_root.native().size() > 260 && c::Persist(long_root, fixture("long-path")), "long local root real durable observation");
    c::Store long_store(long_root);
    check(long_store.Freeze() && long_store.Preview().pending == 1, "long root real batch and preview");

    const auto first = fixture("first");
    check(c::Persist(root, first) && c::Persist(root, first), "stable first observation");
    check(c::Persist(root, fixture("second")), "second game");
    auto invalid = fixture("private");
    invalid["identity"]["device_id"] = "private-id";
    check(!c::Persist(root, invalid), "reject private fields");
    c::Store store(root);
    check(store.Preview().games == 2 && store.Preview().records == 2, "cross-game dedup preview");
    check(store.Freeze(), "freeze explicit authorization");
    const auto frozen = store.State();
    check(c::Persist(root, fixture("third")) && store.Freeze() && store.State() == frozen, "later records not authorized on duplicate click");
    const std::atomic_bool stop{false};
    auto calls = 0;
    size_t progress = 0;
    store.Run([&](std::string_view wire) {
      ++calls;
      const auto batch = Json::parse(wire);
      Json rows = Json::array();
      for (const auto& row : batch.at("records")) rows.push_back({{"record_id", row.at("record_id")}, {"digest", row.at("digest")}, {"status", "accepted"}});
      Json receipt{{"intake_schema", 1}, {"dataset", "scene-feed"}, {"batch_id", batch["batch_id"]}, {"digest", batch["digest"]},
                   {"status", "received"}, {"receipt_id", c::RandomId()}, {"records", rows}};
      return c::Response{.code = 202, .body = c::Canonical(receipt)};
    }, stop, [&](size_t count) { progress = count; });
    check(progress == 2, "progress reports durable confirmed records");
    check(calls == 1 && store.Preview().received == 2 && store.Preview().records == 1, "receipt only marks frozen records");
    check(store.Freeze() && store.Cancel(), "cancel next authorization");
    store.Run([&](std::string_view) { ++calls; return c::Response{}; }, stop);
    check(calls == 1 && store.Preview().pending == 1, "no send after cancellation");
    check(store.Retry(), "explicit retry");
    auto retry = store.State();
    check(retry["batches"].size() == 1 && retry["status"] == "active", "stable retry identity");
    const auto failure_root = root / L"failures";
    check(c::Persist(failure_root, fixture("failure")), "failure scenario saved");
    c::Store failure(failure_root);
    check(failure.Freeze(), "failure scenario frozen");
    const auto initial = failure.State();
    failure.Run([](std::string_view) { return c::Response{.code = 429, .retry_after = 90}; }, stop);
    check(failure.Preview().state == "paused" && failure.Preview().pending == 1, "long Retry-After retained without hot loop");
    check(failure.Retry(), "retry paused batch");
    failure.Run([](std::string_view) { return c::Response{.code = 202, .body = "{}"}; }, stop);
    check(failure.Preview().state == "paused" && failure.Preview().received == 0, "HTTP success without matching receipt not accepted");
    check(failure.Retry(), "retry malformed receipt");
    const auto pending_export = root / L"export";
    check(failure.Export(pending_export), "offline export pending batch");
    const auto batch_id = initial.at("batches").at(0).get<std::string>();
    const auto original = c::Read(failure.BatchFile(batch_id));
    auto changed = original.at("records");
    changed[0]["record_id"] = c::RandomId();
    c::Write(failure.BatchFile(batch_id), c::Batch(changed, batch_id));
    auto tampered_called = false;
    failure.Run([&](std::string_view) { tampered_called = true; return c::Response{}; }, stop);
    check(!tampered_called && failure.Preview().state == "failed", "changed local batch cannot expand frozen authorization");

    const auto large_root = root / L"large";
    auto large = fixture("large");
    for (unsigned index = 0; index < 70; ++index) {
      Json rule{{"rule_id", "rule-" + std::to_string(index)}, {"revision", 1}, {"game_id", "large"},
                {"engine", "synthetic"}, {"game_build", "1.2.3.4"}, {"api", "dx11"}, {"route", "native"},
                {"layout", "123456789abcdef0"}, {"settings", Json::array()}, {"sources", Json::array()}, {"history", Json::array()},
                {"match", {{"calibrations", Json::array()}}},
                {"fields", Json::array({{{"field", "motion"}, {"method", "motion.decode"}, {"format", 34},
                    {"value", "plain/uv/x-/y-"}, {"words", Json::array()}, {"confidence", {
                      {"score", 0}, {"state", "learning"}, {"source", "community"}, {"layout", "123456789abcdef0"},
                      {"evidence_ids", Json::array()}, {"verified_sessions", 0}, {"last_verified_at", nullptr}, {"contradictions", 0}}}}})}};
      for (unsigned event = 0; event < 32; ++event) {
        const auto id = c::RandomId();
        const auto digest = c::Hash(Json::array({"nr-calibration-v1", id, "proof", "large", "1.2.3.4", "dx11",
            "native", "123456789abcdef0", "motion", "motion.decode", 34, "plain/uv/x-/y-", Json::array()}).dump());
        rule["match"]["calibrations"].push_back({{"event_id", id}, {"digest", digest}, {"field", "motion"}, {"outcome", "proof"}});
      }
      large["rules"].push_back(std::move(rule));
    }
    check(c::Canonical(large).size() > c::MAX_BATCH_BYTES && c::Persist(large_root, large), "over 64 rules and 256 KiB retained");
    c::Store large_store(large_root);
    const auto large_preview = large_store.Preview();
    check(large_preview.rule_count == 70 && large_preview.calibration_count == 2240 && large_preview.records == 141, "all independent calibration events retained");
    check(large_store.Freeze(), "large logical report split into fixed batches");
    const auto large_state = large_store.State();
    for (const auto& id : large_state["batches"]) {
      const auto batch = c::Read(large_store.BatchFile(id.get<std::string>()));
      check(c::Canonical(batch).size() <= c::MAX_BATCH_BYTES && batch["records"].size() <= c::MAX_BATCH_RECORDS, "batch size measured");
    }

    const auto delta_root = root / L"delta";
    auto delta = large;
    delta["rules"] = Json::array({large["rules"][0]});
    auto mixed = delta;
    auto private_rule = delta["rules"][0];
    private_rule["rule_id"] = "unsafe";
    private_rule["fields"][0]["value"] = "C:/Users/private/account.txt";
    mixed["rules"].push_back(private_rule);
    auto& mixed_events = mixed["rules"][0]["match"]["calibrations"];
    auto private_event = mixed_events.at(0);
    private_event["private_token"] = "secret";
    mixed_events.push_back(private_event);
    const auto mixed_root = root / L"mixed-privacy";
    check(c::Persist(mixed_root, mixed), "private field does not suppress unrelated valid compatibility report");
    const auto mixed_preview = c::Store(mixed_root).Preview();
    check(mixed_preview.games == 1 && mixed_preview.rule_count == 1 && mixed_preview.calibration_count == 32 &&
          mixed_preview.invalid == 2, "only actual unsafe rule/event excluded and counted");
    c::Store delta_store(delta_root);
    check(c::Persist(delta_root, delta) && c::Persist(delta_root, delta)
          && delta_store.Preview().calibration_count == 32, "identical evidence keeps first logical identity");
    auto evolved = delta;
    evolved["report"]["metrics"]["latency_ms"] = 1.25;
    auto& events = evolved["rules"][0]["match"]["calibrations"];
    auto conflict = events.at(0);
    conflict["outcome"] = "conflict";
    conflict["digest"] = c::Hash(Json::array({"nr-calibration-v1", conflict["event_id"], "conflict", "large", "1.2.3.4", "dx11",
            "native", "123456789abcdef0", "motion", "motion.decode", 34, "plain/uv/x-/y-", Json::array()}).dump());
    events.push_back(conflict);
    auto next = events.at(0);
    next["event_id"] = c::RandomId();
    next["digest"] = c::Hash(Json::array({"nr-calibration-v1", next["event_id"], "proof", "large", "1.2.3.4", "dx11",
            "native", "123456789abcdef0", "motion", "motion.decode", 34, "plain/uv/x-/y-", Json::array()}).dump());
    events.push_back(next);
    check(c::Persist(delta_root, evolved) && c::Persist(delta_root, evolved)
          && delta_store.Preview().calibration_count == 34, "new summary contains only new event and real contradiction");
    auto cross_game = delta;
    cross_game["report"]["game_id"] = "second-scope";
    cross_game["rules"][0]["game_id"] = "second-scope";
    auto cross_event = cross_game["rules"][0]["match"]["calibrations"][0];
    cross_event["digest"] = c::Hash(Json::array({"nr-calibration-v1", cross_event["event_id"], "proof", "second-scope", "1.2.3.4", "dx11",
            "native", "123456789abcdef0", "motion", "motion.decode", 34, "plain/uv/x-/y-", Json::array()}).dump());
    cross_game["rules"][0]["match"]["calibrations"] = Json::array({cross_event});
    check(c::Persist(delta_root, cross_game) && delta_store.Preview().calibration_count == 35,
          "same event ID in different scope not silently suppressed");

    auto original_delta = delta;
    original_delta["report"]["report_id"] = nullptr;
    original_delta["report"]["date"] = nullptr;
    const auto original_key = c::Hash(c::Canonical(original_delta));
    const auto prior_manifest = c::Read(delta_root / L"observations" / (original_key + ".json"));
    const auto prior_part = delta_root / L"parts" / (prior_manifest["parts"].back().get<std::string>() + ".json");
    std::filesystem::rename(prior_part, prior_part.native() + L".simulated-loss");
    check(c::Persist(delta_root, evolved) && c::Persist(delta_root, evolved)
          && delta_store.Preview().calibration_count == 35 && delta_store.Preview().invalid == 1,
          "same delta repairs missing predecessor evidence without generating repeated recovery");

    const auto recovery_root = root / L"recovery";
    check(c::Persist(recovery_root, delta), "recovery seed");
    const auto manifests = recovery_root / L"observations";
    const auto manifest = c::Read(std::filesystem::directory_iterator(manifests)->path());
    const auto missing = recovery_root / L"parts" / (manifest["parts"].back().get<std::string>() + ".json");
    std::filesystem::rename(missing, missing.native() + L".simulated-loss");
    check(c::Persist(recovery_root, delta), "rebuild coverage after missing persisted part without overwriting frozen history");
    const auto recovered = c::Store(recovery_root).Preview();
    check(recovered.invalid == 1 && recovered.calibration_count == 32,
          "damaged prior snapshot not used to omit any evidence");
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
