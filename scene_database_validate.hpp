/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "scene_database_catalog.hpp"
#include "scene_database_public.hpp"

namespace renodx::addons::dlss5::scene_feed::database {

// Shared v1 validation for the installed baseline, cache and downloaded snapshot.
inline bool Validate(const nlohmann::json& document) noexcept {
  try {
    using Json = nlohmann::json;
    using Names = std::initializer_list<std::string_view>;
    using Ids = std::set<std::string_view>;
    using Index = std::map<std::string_view, const Json*>;

    // These views borrow the immutable snapshot for the duration of validation.
    const auto text_of = [](const Json& value) -> std::string_view {
      return value.get_ref<const std::string&>();
    };

    const auto shape = [](const Json& value, Names required, Names optional = {}) {
      if (!value.is_object() || value.size() < required.size() || value.size() > required.size() + optional.size()) return false;
      const auto has = [&](std::string_view name) { return value.contains(name); };
      return std::ranges::all_of(required, has)
          && value.size() == required.size() + static_cast<size_t>(std::ranges::count_if(optional, has));
    };

    const auto one_of = [](std::string_view value, Names options) {
      return std::ranges::find(options, value) != options.end();
    };

    const auto uint_value = [](const Json& value, uint32_t minimum = 0, uint32_t maximum = UINT32_MAX) {
      return value.is_number_integer() && value >= minimum && value <= maximum;
    };

    const auto hex = [](std::string_view text, size_t length) {
      return text.size() == length && text.find_first_not_of("0123456789abcdef") == text.npos;
    };

    const auto date = [](std::string_view text) {
      if (text.size() != 10 || text[4] != '-' || text[7] != '-') return false;
      const auto decimal = [](std::string_view digits) {
        unsigned value = 0;
        for (const auto c : digits) {
          if (c < '0' || c > '9') return 0u;
          value = value * 10 + (c - '0');
        }
        return value;
      };
      const int year = static_cast<int>(decimal(text.substr(0, 4)));
      return year && (std::chrono::year{year} / decimal(text.substr(5, 2)) / decimal(text.substr(8, 2))).ok();
    };

    const auto optional_text = [&](const Json& value) {
      return value.is_null() || FitsPublicText(text_of(value), 160);
    };

    const auto translation = [&](const Json& value) {
      return shape(value, {"en", "zh"}) && !text_of(value.at("en")).empty() && !text_of(value.at("zh")).empty();
    };

    const auto unique = [&](const Json& array, auto predicate, Ids* index = nullptr) {
      if (!array.is_array()) return false;
      Ids scratch;
      auto& seen = index ? *index : scratch;
      for (const auto& item : array) {
        const auto name = text_of(item);
        if (!predicate(name) || !seen.insert(name).second) return false;
      }
      return true;
    };

    const auto identifiers = [&](const Json& array, Ids* index = nullptr) {
      return unique(array, [&](std::string_view value) { return ValidId(value); }, index);
    };

    const auto api = [](std::string_view name) {
      return !name.empty() && std::ranges::find(catalog::API_NAMES, name) != catalog::API_NAMES.end();
    };
    const auto route = [](std::string_view name) {
      return !name.empty() && std::ranges::find(catalog::ROUTE_NAMES, name) != catalog::ROUTE_NAMES.end();
    };
    const auto field = [](std::string_view name) {
      return std::ranges::find(catalog::FIELD_NAMES, name) != catalog::FIELD_NAMES.end();
    };

    if (!shape(document, {"schema_version", "data_version", "games", "reports", "rules", "revocations"}, {"notices"})
        || !uint_value(document.at("schema_version"), 1, 1) || !uint_value(document.at("data_version"), 1)
        || !document.at("games").is_array() || !document.at("reports").is_array() || !document.at("rules").is_array()
        || !document.at("revocations").is_array() || !PublicData(document, true)) return false;

    std::map<std::string_view, uint32_t> withdrawn;
    for (const auto& row : document.at("revocations")) {
      if (!shape(row, {"rule_id", "revision", "reason"}) || !ValidId(text_of(row.at("rule_id")), true)
          || !uint_value(row.at("revision"), 1) || text_of(row.at("reason")).empty()) return false;
      auto& highest = withdrawn[text_of(row.at("rule_id"))];
      const auto revision = row.at("revision").get<uint32_t>();
      if (revision <= highest) return false;
      highest = revision;
    }
    struct Game {
      const Json* entry;
      Ids settings, rules;
    };
    std::map<std::string_view, Game> games;
    for (const auto& game : document.at("games")) {
      const auto id = text_of(game.at("game_id"));
      const auto [entry, inserted] = games.emplace(id, Game{.entry = &game});
      if (!inserted || !ValidId(id, true)) return false;
      auto& links = entry->second;
      if (!shape(game, {"game_id", "name", "app_id", "platforms", "executables", "engine", "engine_version", "apis",
                        "routes", "settings", "rule_ids"})
          || !translation(game.at("name")) || !identifiers(game.at("platforms")) || !optional_text(game.at("engine"))
          || !optional_text(game.at("engine_version")) || !unique(game.at("apis"), api) || !unique(game.at("routes"), route)
          || !identifiers(game.at("rule_ids"), &links.rules) || !game.at("settings").is_array()) return false;
      if (!game.at("app_id").is_null()) {
        const auto app = text_of(game.at("app_id"));
        if (app.empty() || app.size() > 20 || app.find_first_not_of("0123456789") != app.npos) return false;
      }
      const auto executable = [&](std::string_view exe) {
        if (!FitsPublicText(exe, 255) || exe.size() <= 4 || exe.find_first_of("/\\:*?\"<>|") != exe.npos) return false;
        const auto end = exe.substr(exe.size() - 4);
        return end[0] == '.' && (end[1] == 'e' || end[1] == 'E') && (end[2] == 'x' || end[2] == 'X')
            && (end[3] == 'e' || end[3] == 'E');
      };
      if (!unique(game.at("executables"), executable)) return false;
      for (const auto& setting : game.at("settings")) {
        if (!shape(setting, {"id", "fields", "en", "zh", "evidence_ids"}) || !ValidId(text_of(setting.at("id")))
            || !links.settings.insert(text_of(setting.at("id"))).second || !unique(setting.at("fields"), field)
            || text_of(setting.at("en")).empty() || text_of(setting.at("zh")).empty()
            || !identifiers(setting.at("evidence_ids"))) return false;
      }
    }
    Index reports, rules;
    for (const auto& report : document.at("reports")) {
      const auto id = text_of(report.at("report_id"));
      if (!ValidId(id, true) || !reports.emplace(id, &report).second || !games.contains(text_of(report.at("game_id")))) return false;
      if (!shape(report, {"report_id", "game_id", "date", "game_build", "nexus_build", "hardware", "api", "route",
                          "settings", "resolution", "hdr", "results", "metrics", "evidence_ids", "source"}, {"notes"})
          || !date(text_of(report.at("date"))) || !optional_text(report.at("game_build")) || !optional_text(report.at("nexus_build"))
          || !optional_text(report.at("hdr")) || (!report.at("api").is_null() && !api(text_of(report.at("api"))))
          || (!report.at("route").is_null() && !route(text_of(report.at("route"))))
          || !identifiers(report.at("evidence_ids")) || !one_of(text_of(report.at("source")), {"nexus", "community", "upstream"})
          || !report.at("settings").is_object() || !report.at("metrics").is_object()) return false;
      const auto& hardware = report.at("hardware");
      if (!shape(hardware, {"gpu", "driver"}) || !optional_text(hardware.at("gpu")) || !optional_text(hardware.at("driver"))) return false;
      const auto& resolution = report.at("resolution");
      if (!shape(resolution, {"render", "output"})) return false;
      for (const auto& size : resolution) {
        if (size.is_null()) continue;
        if (!size.is_array() || size.size() != 2 || !uint_value(size.at(0), 1) || !uint_value(size.at(1), 1)) return false;
      }
      const auto& results = report.at("results");
      if (!shape(results, {"nr", "sr", "fg"})) return false;
      for (const auto& stage : results) {
        if (!shape(stage, {"status", "motion", "depth"}, {"algorithm", "path"})
            || !one_of(text_of(stage.at("status")), {"passed", "failed", "unknown", "off", "partial"})
            || !optional_text(stage.at("motion")) || !optional_text(stage.at("depth"))
            || (stage.contains("algorithm") && !optional_text(stage.at("algorithm")))
            || (stage.contains("path") && !optional_text(stage.at("path")))) return false;
      }
      for (const auto& setting : report.at("settings")) {
        if (setting.is_structured() || (setting.is_string() && !text_of(setting).empty() && !FitsPublicText(text_of(setting), 256))) return false;
      }
      for (const auto& metric : report.at("metrics")) {
        if (!metric.is_null() && (!metric.is_number() || metric < 0)) return false;
      }
      if (report.contains("notes")) {
        const auto& notes = report.at("notes");
        if (!notes.is_null() && !(notes.is_string() ? !text_of(notes).empty() : translation(notes))) return false;
      }
    }
    for (const auto& rule : document.at("rules")) {
      const auto id = text_of(rule.at("rule_id"));
      if (!ValidId(id, true) || !rules.emplace(id, &rule).second) return false;
      if (!shape(rule, {"rule_id", "revision", "game_id", "engine", "game_build", "api", "route", "layout", "match",
                        "fields", "settings", "sources", "history"})
          || !uint_value(rule.at("revision"), 1) || !FitsPublicText(text_of(rule.at("engine")), 160) || !optional_text(rule.at("game_build"))
          || !api(text_of(rule.at("api"))) || !route(text_of(rule.at("route"))) || !hex(text_of(rule.at("layout")), 16)
          || rule.at("layout") == "0000000000000000" || !rule.at("match").is_object() || !identifiers(rule.at("settings"))
          || !rule.at("sources").is_array() || !rule.at("history").is_array()
          || rule.at("history").size() != rule.at("revision").get<uint32_t>() - 1u
          || !rule.at("fields").is_array() || rule.at("fields").empty()
          || rule.at("fields").size() > catalog::FIELD_NAMES.size()) return false;
      uint32_t revision = 1;
      for (const auto& change : rule.at("history")) {
        if (!shape(change, {"revision", "reason"}, {"commit", "digest"}) || !uint_value(change.at("revision"), 1)
            || change.at("revision") != revision++ || text_of(change.at("reason")).empty()
            || (change.contains("commit") && !hex(text_of(change.at("commit")), 40))
            || (change.contains("digest") && !hex(text_of(change.at("digest")), 64))) return false;
      }
      for (const auto& source : rule.at("sources")) {
        if (!shape(source, {"project", "commit", "path", "license", "extractor", "version"})
            || !FitsPublicText(text_of(source.at("project")), 160) || !hex(text_of(source.at("commit")), 40)
            || !FitsPublicText(text_of(source.at("license")), 160) || !FitsPublicText(text_of(source.at("extractor")), 160)
            || !uint_value(source.at("version"), 1)) return false;
        auto path = text_of(source.at("path"));
        if (path.find(':') != path.npos) return false;
        for (;;) {
          const auto slash = path.find('/');
          if (one_of(path.substr(0, slash), {"", ".", ".."})) return false;
          if (slash == path.npos) break;
          path.remove_prefix(slash + 1);
        }
      }
      Ids fields;
      for (const auto& reading : rule.at("fields")) {
        if (!fields.insert(text_of(reading.at("field"))).second) return false;
        if (!shape(reading, {"field", "method", "format", "value", "words", "confidence"})
            || !field(text_of(reading.at("field"))) || !uint_value(reading.at("format"))) return false;
        // Reader support and method-specific parameter bounds belong to each
        // consumer. Unknown methods in a valid catalog must not disable other games.
        const auto method = text_of(reading.at("method"));
        const auto value = text_of(reading.at("value"));
        const auto& words = reading.at("words");
        if (method.empty() || method.size() > 47 || method.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") != method.npos
            || value.size() > 159 || !std::ranges::all_of(value, [](unsigned char c) { return c >= 32 && c <= 126; })
            || !words.is_array() || words.size() > 16) return false;
        for (const auto& word : words) {
          if (!uint_value(word)) return false;
        }
        const auto& confidence = reading.at("confidence");
        if (!shape(confidence, {"score", "state", "source", "evidence_ids", "verified_sessions", "layout",
                                "last_verified_at", "contradictions"})
            || !uint_value(confidence.at("score"), 0, 100) || !uint_value(confidence.at("verified_sessions"))
            || !uint_value(confidence.at("contradictions")) || confidence.at("layout") != rule.at("layout")
            || !identifiers(confidence.at("evidence_ids"))) return false;
        const auto source = text_of(confidence.at("source"));
        const auto state = text_of(confidence.at("state"));
        const auto& verified = confidence.at("last_verified_at");
        if (!one_of(source, {"nexus", "mod", "upstream", "engine", "hint", "local", "community"})
            || !one_of(state, {"learning", "confirmed"}) || (!verified.is_null() && !date(text_of(verified)))) return false;

        bool measured = false, independent = false, reviewed = false, community = false;
        for (const auto& evidence : confidence.at("evidence_ids")) {
          const auto reference = text_of(evidence);
          const auto found = reports.find(reference);
          if (found == reports.end()) {
            // Only the offline reviewer publishes this summary. It refers
            // to this field's calibrations, never to a Mod source reading.
            constexpr std::string_view prefix = "verified-calibration-";
            if (reference.starts_with(prefix) && hex(reference.substr(prefix.size()), 64)) {
              reviewed = true;
            } else {
              independent = true;
            }
            continue;
          }
          const auto& report = *found->second;
          for (const auto* key : {"game_id", "game_build", "api"}) {
            if (!rule.at(key).is_null() && !report.at(key).is_null() && rule.at(key) != report.at(key)) return false;
          }
          // A Carrier reports the source layer it received from the Bridge.
          // Keep its association without treating it as a Bridge measurement.
          bool bridge = false;
          if (report.at("route") == "carrier" && rule.at("route") == "bridge" && report.at("api") == rule.at("api")) {
            bridge = report.at("game_id") == rule.at("game_id") && report.at("game_build") == rule.at("game_build");
            if (report.at("source") == "community" && catalog::VersionedEngine(rule)) {
              const auto& game = *games.at(text_of(report.at("game_id"))).entry;
              bridge = game.at("engine_version") == rule.at("match").at("engine_version")
                    && game.at("engine").is_string()
                    && catalog::Fold(game.at("engine").get<std::string>()) == catalog::Fold(rule.at("engine").get<std::string>());
            }
          }
          if (!report.at("route").is_null() && report.at("route") != rule.at("route") && !bridge) return false;
          independent |= report.at("source") != "community";
          const bool same = report.at("api") == rule.at("api") && report.at("route") == rule.at("route")
                         && (rule.at("game_build").is_null() || rule.at("game_build") == report.at("game_build"));
          measured |= report.at("source") == "nexus" && same;
          community |= report.at("source") == "community" && (same || bridge);
        }
        measured |= source == "nexus" && reviewed && community;
        if (source == "community" && (state != "learning" || confidence.at("score") >= catalog::DIRECT_SCORE
                                      || confidence.at("verified_sessions") != 0)) return false;
        if (state == "learning") continue;
        const bool equivalent = one_of(source, {"mod", "upstream", "engine"}) && !rule.at("sources").empty() && independent;
        if (source == "local" || source == "hint" || confidence.at("score") < catalog::DIRECT_SCORE || verified.is_null()
            || confidence.at("contradictions") != 0 || (!equivalent && (!measured || confidence.at("verified_sessions") == 0))) return false;
      }
      if (rule.at("revision").get<uint32_t>() <= withdrawn[id]) return false;
      if (rule.at("game_id").is_null()) continue;
      const auto found = games.find(text_of(rule.at("game_id")));
      if (found == games.end() || !found->second.rules.contains(id)) return false;
      const auto& game = found->second;
      const auto& engine = game.entry->at("engine");
      if (!engine.is_null() && engine != rule.at("engine")) return false;
      for (const auto& setting : rule.at("settings")) {
        if (!game.settings.contains(text_of(setting))) return false;
      }
    }
    for (const auto& [id, game] : games) {
      for (const auto& rule_id : game.rules) {
        const auto found = rules.find(rule_id);
        if (found == rules.end()) return false;
        const auto& rule = *found->second;
        if (rule.at("game_id").is_null() ? (rule.at("engine") != game.entry->at("engine")
                                            && rule.at("match").value("scope", "") != "shader")
                                         : text_of(rule.at("game_id")) != id) return false;
      }
    }
    return document.dump().size() < 16u * 1024 * 1024;
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace renodx::addons::dlss5::scene_feed::database
