/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include "../scene_database_report.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace report = renodx::addons::dlss5::report;
namespace compatibility = report::compatibility;
namespace db = renodx::addons::dlss5::scene_feed::database;
using Json = nlohmann::json;

int main() {
  size_t checks = 0;
  const auto require = [&](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
    ++checks;
  };
  try {
    const report::Redaction privacy{.profile = R"(D:\Users\Example)", .user = "Example"};
    compatibility::Report sample;
    require(sample.NewRevision(), "opaque report ID");
    require(compatibility::Serialize(sample, privacy).empty(), "unknown game requires an ID");
    sample.game_id = "fixture-game";
    sample.api = "dx11";
    sample.route = "native";
    sample.gpu = "Test GPU";
    sample.scene_feed = sample.nr_requested = true;
    sample.results[0] = {.status = compatibility::Status::PASSED, .motion = "reconstructed", .depth = "discovered"};
    sample.display_fps = 60.;
    sample.latency_ms = std::numeric_limits<double>::quiet_NaN();
    sample.p99_ms = -1.;
    sample.notes = "Example\n ghp_fixture-private";
    sample.rules = Json::parse(R"([{
      "rule_id":"test","revision":1,"game_id":"fixture-game","engine":"Synthetic","game_build":null,
      "api":"dx11","route":"native","layout":"1234567890abcdef","match":{},"settings":[],"sources":[],"history":[],
      "fields":[{"field":"motion","method":"motion.decode","format":34,"value":"plain/uv/x-/y-","words":[],
                 "confidence":{"score":20,"state":"learning","source":"local","evidence_ids":[],
                               "verified_sessions":1,"layout":"1234567890abcdef","last_verified_at":null,"contradictions":0}}]
    }])");
    const auto first = compatibility::Serialize(sample, privacy);
    const auto envelope = Json::parse(first);
    const auto& data = envelope.at("report");
    require(envelope.at("schema_version") == 1 && envelope.at("rules").empty(), "rules require explicit inclusion");
    require(data.at("source") == "community" && data.at("report_id") == sample.id, "player report provenance");
    require(data.at("resolution").at("render").is_null() && data.at("resolution").at("output").is_null(), "missing sizes");
    require(data.at("results").at("nr").at("motion") == "reconstructed"
            && data.at("results").at("fg").at("status") == "unknown", "consumer-specific receipts");
    require(data.at("metrics") == Json{{"display_fps", 60.}}, "only measured, finite metrics");
    require(first.find("fixture-private") == first.npos && first.find("Example") == first.npos, "redacted preview");
    const auto draft = compatibility::BuildDraft(sample, privacy, first);
    require(!draft.fallback && draft.url.starts_with(std::string(compatibility::ISSUE_URL) + "?title=")
            && draft.url.ends_with(report::issue::PercentEncodeUtf8(draft.body)), "bounded encoded draft");
    require(draft.body == "```json\n" + envelope.dump() + "\n```", "Issue body roundtrips");
    sample.include_rules = true;
    sample.include_hardware = false;
    const auto directory = std::filesystem::current_path() / "reports";
    require(compatibility::BuildDraft(sample, privacy, first).url.empty()
            && !compatibility::Save(sample, privacy, first, directory), "stale review cannot be exported");
    sample.notes = std::string(1800, 'a');
    sample.render_width = 1280;
    sample.render_height = 720;
    sample.output_width = 1920;
    sample.output_height = 1080;
    const auto second = compatibility::Serialize(sample, privacy);
    const auto updated = Json::parse(second);
    require(updated.at("rules") == sample.rules && updated["report"]["hardware"]["gpu"].is_null(),
            "include rules independently of hardware");
    {
      auto source = sample;
      auto& rule = source.rules[0];
      rule["route"] = "bridge";
      rule["match"]["calibrations"] = Json::array({{
          {"field", "motion"}, {"outcome", "proof"}, {"event_id", "0123456789abcdef0123456789abcdef"},
          {"digest", "f2f9233d6a421f62a15ebe501ab8bf15304a962887dd935fa5a0b3e209d857ae"}}});
      require(compatibility::Serialize(source, privacy).empty(), "native cannot attach a bridge rule");
      source.route = "carrier";
      const auto preview = compatibility::Serialize(source, privacy);
      require(Json::parse(preview).at("rules") == source.rules, "carrier preserves its source route and calibration");
      source.include_rules = false;
      const auto omitted = compatibility::Serialize(source, privacy);
      require(Json::parse(omitted).at("rules").empty() && omitted.find("event_id") == omitted.npos
                  && compatibility::BuildDraft(source, privacy, preview).body.empty(), "deselected calibration omitted");
      source.include_rules = true;
      rule["api"] = "dx12";
      require(compatibility::Serialize(source, privacy).empty(), "carrier source API must match");
      rule["api"] = "dx11";
      rule["game_build"] = "other-build";
      require(compatibility::Serialize(source, privacy).empty(), "carrier source build must match");
    }
    require(updated.at("report").at("resolution").at("render") == Json::array({1280, 720}), "actual sizes");
    const auto large = compatibility::BuildDraft(sample, privacy, second);
    require(large.fallback && large.url.size() <= report::issue::MAX_URL_BYTES
            && large.url.find("&body=") == large.url.npos && large.body.size() > sample.notes.size(), "manual fallback");
    require(!compatibility::Save(sample, privacy, second, {}) &&
                !compatibility::Save(sample, privacy, second, "relative"),
            "missing cache root must not write into the game");
    require(compatibility::Save(sample, privacy, second, directory), "offline export");
    require(!compatibility::Save(sample, privacy, second, directory), "preserve saved report");
    std::ifstream saved(directory / (sample.id + ".json"), std::ios::binary);
    require(std::string(std::istreambuf_iterator<char>(saved), {}) == second, "file matches preview");
    sample.rules[0]["game_id"] = "other-game";
    require(compatibility::Serialize(sample, privacy).empty(), "no unrelated rules");
    sample.rules[0]["game_id"] = sample.game_id;
    sample.rules[0]["match"] = {{"device_id", "private"}};
    require(compatibility::Serialize(sample, privacy).empty(), "private rule fields rejected");
    sample.rules[0]["match"] = {{"path", "E:/Private/file.ini"}};
    require(compatibility::Serialize(sample, privacy).empty(), "rule path rejected");
    sample.include_rules = false;
    for (const auto* unsafe : {"alice@example.invalid", "https://example.invalid/", R"(E:\private\save)",
                               "/home/private/save", "``` ![link]", "file:///C:/Users/Other/demo"}) {
      sample.notes = unsafe;
      require(compatibility::Serialize(sample, privacy).empty(), "private or active content rejected");
    }
    for (const auto* unsafe : {"steam_id=1234", "76561198000000000", "S-1-5-21-1", "GPU-00000001-1234",
                               "01:23:45:67:89:ab", "01234567-1234-1234-1234-abcdef012345", "token=private",
                               "line\xe2\x80\xae", "%APPDATA%", "127.0.0.1", "01-23-45-67-89-ab"}) {
      sample.notes = unsafe;
      require(compatibility::Serialize(sample, privacy).empty(), "private identifiers rejected");
    }
    sample.notes.clear();
    require(!db::ValidId("com1.json", true) && !db::ValidId("nul", true) && db::ValidId("nul")
            && !db::ValidId("game.", true) && !db::ValidId(std::string(161, 'a')), "public ID contract");
    const Json catalog_notices{{"notices", {{"LICENSE", "a\nb"}, {"THIRD_PARTY_NOTICES.md", "fixture"},
                                           {"sources/luma-license.md", "fixture"}}}};
    require(!db::PublicData(catalog_notices) && db::PublicData(catalog_notices, true),
            "only catalogs allow license notices");
    sample.game_id = "../invalid";
    require(compatibility::Serialize(sample, privacy).empty(), "unsafe identifier rejected");
    sample.game_id = "fixture-game";
    sample.id = "../invalid";
    require(!compatibility::Save(sample, privacy, second, directory), "invalid file ID rejected");
    std::cout << "Compatibility report checks passed: " << checks << '\n';
  } catch (const std::exception& error) {
    std::cerr << "Compatibility report checks failed after " << checks << ": " << error.what() << '\n';
    return 1;
  }
}
