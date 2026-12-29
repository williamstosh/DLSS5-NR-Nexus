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
    store.Run([&](std::string_view wire) {
      ++calls;
      const auto batch = Json::parse(wire);
      Json rows = Json::array();
      for (const auto& row : batch.at("records")) rows.push_back({{"record_id", row.at("record_id")}, {"digest", row.at("digest")}, {"status", "accepted"}});
      Json receipt{{"intake_schema", 1}, {"dataset", "scene-feed"}, {"batch_id", batch["batch_id"]}, {"digest", batch["digest"]},
                   {"status", "received"}, {"receipt_id", c::RandomId()}, {"records", rows}};
      return c::Response{.code = 202, .body = c::Canonical(receipt)};
    }, stop);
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
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
