/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "report_bundle.hpp"
#include "report_issue.hpp"
#include "scene_database_public.hpp"
#include "scene_community_history.hpp"
#include "version.h"

namespace renodx::addons::dlss5::report::compatibility {

inline constexpr std::string_view ISSUE_URL = "https://github.com/williamstosh/NR-Nexus-Database/issues/new";
inline constexpr size_t MAX_BYTES = 256u << 10;
namespace db = scene_feed::database;

enum class Status { UNKNOWN, OFF, PASSED, PARTIAL, FAILED };
inline constexpr std::array STATUS_NAMES{"unknown", "off", "passed", "partial", "failed"};
inline constexpr std::array READERS{"nr", "sr", "fg"};

struct Result {
  Status status = Status::UNKNOWN;
  std::string motion, depth;
};

// A value snapshot of the selected output. Neither the log bundle nor the
// process/device identities used to resolve it belong in a public report.
struct Report {
  std::string id, date;
  std::string game_id, game_build, api, route;
  std::string gpu, driver, hdr;
  bool scene_feed = false, nr_requested = false, sr_requested = false, fg_requested = false;
  uint32_t render_width = 0, render_height = 0, output_width = 0, output_height = 0;
  std::array<Result, READERS.size()> results;
  std::optional<double> base_fps, display_fps, latency_ms, p99_ms, board_power_w;
  std::string notes;
  bool include_hardware = true, include_rules = false;
  nlohmann::json rules = nlohmann::json::array();

  bool NewRevision() {
    SYSTEMTIME today{};
    GetSystemTime(&today);
    char stamp[16]{};
    std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02u", today.wYear, today.wMonth, today.wDay);
    date = stamp;
    // Independent reports must not correlate the same player or machine.
    std::array<UCHAR, 12> nonce{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, nonce.data(), static_cast<ULONG>(nonce.size()),
                                      BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return false;
    id = "community-" + date + "-";
    constexpr char HEX[] = "0123456789abcdef";
    for (auto byte : nonce) {
      id += HEX[byte >> 4];
      id += HEX[byte & 15];
    }
    return true;
  }
};

// Both the manual v1 export and the private collector use these measured values.
inline nlohmann::json ObservedReport(const Report& input) {
  using Json = nlohmann::json;
  const auto text = [](const std::string& value) -> Json { return value.empty() ? Json(nullptr) : Json(value); };
  Json report{
      {"report_id", input.id}, {"date", input.date}, {"source", "community"},
      {"game_id", text(input.game_id)}, {"game_build", text(input.game_build)}, {"nexus_build", NR_NEXUS_VERSION},
      {"api", text(input.api)}, {"route", text(input.route)}, {"hdr", text(input.hdr)},
      {"hardware", {{"gpu", input.include_hardware ? text(input.gpu) : Json(nullptr)},
                    {"driver", input.include_hardware ? text(input.driver) : Json(nullptr)}}},
      {"settings", {{"scene_feed", input.scene_feed}, {"nr_requested", input.nr_requested},
                    {"sr_requested", input.sr_requested}, {"fg_requested", input.fg_requested}}},
      {"resolution", {{"render", nullptr}, {"output", nullptr}}},
      {"metrics", Json::object()}, {"evidence_ids", Json::array()}};
  if (input.render_width && input.render_height && input.output_width && input.output_height) {
    report["resolution"] = {{"render", {input.render_width, input.render_height}},
                            {"output", {input.output_width, input.output_height}}};
  }
  for (size_t index = 0; index < READERS.size(); ++index) {
    const auto& result = input.results[index];
    report["results"][READERS[index]] = {{"status", STATUS_NAMES.at(static_cast<size_t>(result.status))},
                                          {"motion", text(result.motion)}, {"depth", text(result.depth)}};
  }
  const auto metric = [&](const char* key, std::optional<double> value) {
    if (value && std::isfinite(*value) && *value >= 0.) {
      report["metrics"][key] = *value;
    }
  };
  metric("base_fps", input.base_fps);
  metric("display_fps", input.display_fps);
  metric("p99_ms", input.p99_ms);
  metric("latency_ms", input.latency_ms);
  metric("board_power_w", input.board_power_w);
  return report;
}

// Rebuild from the typed selections at the export boundary.
inline std::string Serialize(const Report& input, const Redaction& redaction) {
  using Json = nlohmann::json;
  if (!db::ValidId(input.id, true) || !db::ValidId(input.game_id, true) || RedactText(input.game_id, redaction) != input.game_id
      || RedactText(input.id, redaction) != input.id) return {};
  auto report = ObservedReport(input);
  if (!input.notes.empty()) {
    auto notes = RedactText(input.notes, redaction);
    for (auto& c : notes) {
      if (c == '\r' || c == '\n' || c == '\t') {
        c = ' ';
      }
    }
    report["notes"] = std::move(notes);
  }
  if (input.include_rules) {
    if (!input.rules.is_array() || input.rules.size() > 64) return {};
    for (const auto& rule : input.rules) {
      for (const auto* key : {"game_id", "game_build", "api"}) {
        if (!rule.contains(key) || rule[key] != report[key]) return {};
      }
      // The Carrier can report a binding learned by its own Bridge source.
      if (!rule.contains("route") || (rule["route"] != report["route"]
          && !(input.route == "carrier" && rule["route"] == "bridge"))) return {};
    }
  }
  const Json envelope{{"schema_version", 1}, {"report", std::move(report)},
                      {"rules", input.include_rules ? input.rules : Json::array()}};
  std::string output;
  if (!RedactJson(envelope.dump(), redaction, &output) || output.size() > MAX_BYTES) return {};
  if (!db::PublicData(Json::parse(output)) || output.find_first_of("@`") != output.npos) return {};
  // A free-text note can contain a host name or an address even without a
  // field label. Keep dotted versions valid in the measured driver/build.
  wchar_t machine[MAX_COMPUTERNAME_LENGTH + 1]{};
  DWORD count = static_cast<DWORD>(std::size(machine));
  if (GetComputerNameW(machine, &count) && RedactText(output, {.user = Utf8(machine)}) != output) return {};
  static const std::regex private_text(
      R"(\b(?:\d{1,3}\.){3}\d{1,3}\b|\b(?:[a-f0-9]{2}-){5}[a-f0-9]{2}\b|)"
      R"(\b(?:hostname|computername|luid|uuid|ipaddress|sessionid)\s*[:=]|(?:^|[\s:=~.])/)",
      std::regex::icase | std::regex::optimize);
  if (std::regex_search(input.notes, private_text) || std::regex_search(input.game_id, private_text)) return {};
  return output;
}

// A changed selection or a changed redaction result requires another review.
// The draft compacts whitespace only after comparing the reviewed bytes.
inline issue::Draft BuildDraft(const Report& input, const Redaction& redaction, std::string_view preview) {
  issue::Draft draft;
  if (preview.empty() || Serialize(input, redaction) != preview) return draft;
  draft.body = "```json\n" + nlohmann::json::parse(preview).dump() + "\n```";
  const auto title = RedactText("[Compatibility] " + input.game_id, redaction);
  draft.url = std::string(ISSUE_URL) + "?title=" + issue::PercentEncodeUtf8(title);
  const auto body = "&body=" + issue::PercentEncodeUtf8(draft.body);
  if (draft.url.size() + body.size() <= issue::MAX_URL_BYTES) {
    draft.url += body;
  } else {
    draft.fallback = true;
  }
  return draft;
}

inline bool Save(const Report& input, const Redaction& redaction, std::string_view preview,
                 const std::filesystem::path& directory) {
  if (!directory.is_absolute() || preview.empty() || Serialize(input, redaction) != preview) return false;
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) return false;
  const auto file = directory / (input.id + ".json");
  const auto staging = directory / (input.id + ".tmp");
  HANDLE handle = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const auto bytes = static_cast<DWORD>(preview.size());
  const bool complete = WriteFile(handle, preview.data(), bytes, &written, nullptr) && written == bytes;
  const bool closed = CloseHandle(handle) != FALSE;
  if (complete && closed && MoveFileExW(staging.c_str(), file.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
  DeleteFileW(staging.c_str());
  return false;
}

}  // namespace renodx::addons::dlss5::report::compatibility
