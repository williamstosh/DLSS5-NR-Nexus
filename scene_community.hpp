/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "scene_database_public.hpp"
#include "scene_database_update.hpp"
#include "report_bundle.hpp"

namespace renodx::addons::dlss5::scene_feed::database::community {

using Json = nlohmann::json;
using Path = std::filesystem::path;
inline constexpr size_t MAX_BATCH_BYTES = 256u << 10;
inline constexpr size_t MAX_BATCH_RECORDS = 16;
inline constexpr std::wstring_view ENDPOINT = L"https://nr-nexus-community-intake.nr-nexus-community.workers.dev/v1/contributions";

inline void Require(bool ok) {
  if (!ok) throw std::runtime_error("Invalid contribution data");
}

// Python catalog canonical JSON: sorted UTF-8 keys, shortest roundtrip float,
// Python's fixed/scientific threshold, and one terminal LF.
inline std::string Canonical(const Json& value) {
  std::string out;
  const auto append = [&](const auto& self, const Json& node) -> void {
    if (node.is_object() || node.is_array()) {
      out += node.is_object() ? '{' : '[';
      bool first = true;
      for (auto it = node.begin(); it != node.end(); ++it) {
        if (!first) out += ',';
        first = false;
        if (node.is_object()) out += Json(it.key()).dump() + ":";
        self(self, *it);
      }
      out += node.is_object() ? '}' : ']';
    } else if (node.is_number_float()) {
      const auto number = node.get<double>();
      Require(std::isfinite(number));
      char buffer[64];
      const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), number, std::chars_format::scientific);
      Require(converted.ec == std::errc{});
      std::string s(buffer, converted.ptr);
      const auto e = s.find('e');
      const auto exponent = std::stoi(s.substr(e + 1));
      if (exponent < -4 || exponent >= 16) {
        out += s;
      } else {
        const auto first = (s.front() == '-' ? 1u : 0u);
        if (first) out += '-';
        auto digits = s.substr(first, e - first);
        const auto point = digits.find('.');
        if (point != digits.npos) digits.erase(point, 1);
        const auto pos = exponent + 1;
        if (pos <= 0) {
          out += "0.";
          out.append(static_cast<size_t>(-pos), '0');
          out += digits;
        } else if (static_cast<size_t>(pos) >= digits.size()) {
          out += digits;
          out.append(pos - digits.size(), '0');
          out += ".0";
        } else {
          out += digits.substr(0, pos) + "." + digits.substr(pos);
        }
      }
    } else {
      out += node.dump();
    }
  };
  append(append, value);
  return out + '\n';
}

inline std::string Hash(std::string_view bytes) {
  auto digest = profiles::internal::ManifestDigest(bytes);
  Require(digest.size() == 64);
  return digest;
}

inline std::string RandomId() {
  std::array<UCHAR, 16> bytes{};
  Require(BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG)));
  constexpr char hex[] = "0123456789abcdef";
  std::string id;
  for (const auto b : bytes) {
    id += hex[b >> 4];
    id += hex[b & 15];
  }
  return id;
}

inline bool Hex(std::string_view value, size_t size) {
  return value.size() == size && value.find_first_not_of("0123456789abcdef") == value.npos;
}

inline Path Root() {
  const auto path = DatabasePaths({}).cache;
  return path.is_absolute() ? path.parent_path() / L"Contribution" : Path{};
}

// The add-on runs inside games that may not be longPathAware. Keep existing
// local-drive/component checks and use extended names for the actual IO.
inline Path LongFileName(Path path) {
  Require(path.is_absolute() && path.root_name().native().size() == 2 && path.root_name().native()[1] == L':');
  for (const auto& part : path.relative_path()) Require(presets::internal::IsComponent(part.native()));
  path.make_preferred();
  return Path(L"\\\\?\\" + path.native());
}

inline bool Exists(const Path& path) {
  const auto attributes = GetFileAttributesW(LongFileName(path).c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES) return true;
  const auto error = GetLastError();
  Require(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
  return false;
}

inline bool OpenDirectories(const Path& path, std::vector<presets::internal::Handle>* ancestors) {
  if (path.native().size() < 248) return presets::internal::OpenDirectory(path, true, ancestors, nullptr);
  try {
    LongFileName(path); // Validate all components before touching the disk.
    const auto type = GetDriveTypeW(path.root_path().c_str());
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK) return false;
    auto current = path.root_path();
    const auto open = [&] {
      presets::internal::Handle handle(CreateFileW(LongFileName(current).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
          nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
      BY_HANDLE_FILE_INFORMATION info{};
      if (handle.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle.value, &info)
          || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
          || GetFileType(handle.value) != FILE_TYPE_DISK) return false;
      ancestors->push_back(std::move(handle));
      return true;
    };
    if (!open()) return false;
    for (const auto& part : path.relative_path()) {
      current /= part;
      if (!CreateDirectoryW(LongFileName(current).c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
      if (!open()) return false;
    }
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

struct Lock {
  std::vector<presets::internal::Handle> ancestors;
  presets::internal::Handle handle;
  explicit Lock(const Path& root) {
    Require(root.is_absolute() && OpenDirectories(root, &ancestors));
    Require(AcquireFileLock(LongFileName(root / L"contribution.lock"), handle) == ERROR_SUCCESS);
  }
};

inline Json Read(const Path& path, size_t max = internal::MAX_SNAPSHOT_BYTES) {
  const auto file = internal::ReadDisk(LongFileName(path), max);
  if (file.error == ERROR_FILE_NOT_FOUND || file.error == ERROR_PATH_NOT_FOUND || (!file.error && file.bytes.empty() && !Exists(path))) return nullptr;
  Require(!file.error);
  return Json::parse(file.bytes);
}

inline void Write(const Path& path, const Json& value) {
  std::vector<presets::internal::Handle> ancestors;
  Require(OpenDirectories(path.parent_path(), &ancestors));
  const auto bytes = Canonical(value);
  Require(bytes.size() <= UINT32_MAX);
  const std::atomic<UpdateStop> keep{UpdateStop::NONE};
  Require(internal::PublishFile(LongFileName(path), bytes, keep) == ERROR_SUCCESS);
}

inline bool PublicLogical(const Json& value, const report::Redaction& redaction, bool rule_only = false, bool calibrations_only = false) {
  if (!PublicData(value)) return false;
  const auto shape = [](const Json& row, std::string_view fields) {
    if (!row.is_object()) return false;
    for (const auto& [key, child] : row.items()) {
      if (fields.find(" " + key + " ") == fields.npos) return false;
    }
    return true;
  };
  try {
    if (!rule_only && !calibrations_only) {
    if (value.size() != 4 || !shape(value, " report identity observations rules ")
        || !shape(value.at("identity"), " platform app_id executable exe_version store_build source_api source_route source_bits carrier_bits nexus_version reshade_version os_version catalog_revision matched_by ")
        || !shape(value.at("report"), " report_id game_id date game_build nexus_build hardware api route settings resolution hdr results metrics evidence_ids source ")
        || !value.at("observations").is_array() || !value.at("rules").is_array()) return false;
    const auto& summary = value.at("report");
    if (!shape(summary.at("hardware"), " gpu driver ")
        || !shape(summary.at("settings"), " scene_feed nr_requested sr_requested fg_requested ")
        || !shape(summary.at("resolution"), " render output ")
        || !shape(summary.at("results"), " nr sr fg ")
        || !shape(summary.at("metrics"), " base_fps display_fps latency_ms p99_ms board_power_w ")
        || !summary.at("evidence_ids").empty() || summary.at("source") != "community") return false;
    for (const auto& result : summary.at("results")) {
      if (!shape(result, " status motion depth algorithm path ")) return false;
    }
    for (const auto& row : value.at("observations")) {
      if (!shape(row, " consumer field requested actual source status method ")) return false;
    }
        const auto& identity = value.at("identity");
    auto exe = identity.value("executable", Json());
    auto app = identity.value("app_id", Json());
    if (!exe.is_null() && exe.get<std::string>().find_first_of("/\\:*?\"<>|") != std::string::npos) return false;
    if (!app.is_null()) {
      const auto s = app.get<std::string>();
      if (s.empty() || s.size() > 20 || s.find_first_not_of("0123456789") != s.npos) return false;
    }
    if (summary.at("game_id").is_null() && exe.is_null() && app.is_null()) return false;
    }
    if (!calibrations_only) {
    for (const auto& rule : value.at("rules")) {
      if (!shape(rule, " rule_id revision game_id engine game_build api route layout match fields settings sources history ")
          || !rule.at("sources").empty() || !rule.at("history").empty() || !shape(rule.at("match"), " calibrations ")) return false;
      for (const auto& row : rule.at("fields")) {
        if (!shape(row, " field method format value words confidence ")
            || !shape(row.at("confidence"), " score state source evidence_ids verified_sessions layout last_verified_at contradictions ")
            || row.at("confidence").at("score") != 0 || !row.at("confidence").at("evidence_ids").empty()) return false;
      }
      if (rule.at("match").contains("calibrations")) {
        for (const auto& row : rule.at("match").at("calibrations")) {
          if (!shape(row, " event_id digest field outcome ")) return false;
        }
      }
    }
    }
    if (calibrations_only) {
      for (const auto& row : value.at("events")) {
        if (!shape(row, " event_id digest field outcome ")) return false;
      }
    }
    std::string clean;
    if (!report::RedactJson(value.dump(), redaction, &clean) || Json::parse(clean) != value) return false;
    wchar_t machine[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD count = static_cast<DWORD>(std::size(machine));
    return !GetComputerNameW(machine, &count) || report::RedactText(clean, {.user = report::Utf8(machine)}) == clean;
  } catch (const std::exception&) {
    return false;
  }
}

inline Json ValidatedPart(const Json& record) {
  Require(record.is_object() && record.size() == 3);
  const auto id = record.at("record_id").get<std::string>();
  const auto payload = record.at("payload").get<std::string>();
  Require(Hex(id, 32) && Hash(payload) == record.at("digest").get<std::string>());
  const auto part = Json::parse(payload);
  Require(part.is_object() && part.size() == 6 && PublicData(part) && Canonical(part) == payload
          && ValidId(part.at("report_id").get<std::string>()) && Hex(part.at("object_digest").get<std::string>(), 64)
          && part.at("part_index").is_number_unsigned() && part.at("part_count").is_number_unsigned()
          && part.at("part_index") < part.at("part_count"));
  const auto redaction = report::SystemRedaction();
  const auto& value = part.at("value");
  const auto& kind = part.at("kind");
  if (kind == "summary") {
    Require(value.is_object() && value.size() == 3 && value.at("report").at("report_id") == part.at("report_id"));
    auto logical = value;
    logical["rules"] = Json::array();
    Require(PublicLogical(logical, redaction));
  } else if (kind == "rule") {
    Require(value.is_object() && value.size() == 2 && value.at("index").is_number_unsigned()
            && PublicLogical(Json{{"rules", Json::array({value.at("rule")})}}, redaction, true));
  } else if (kind == "calibrations") {
    Require(value.is_object() && value.size() == 3 && value.at("index").is_number_unsigned()
            && value.at("offset").is_number_unsigned() && value.at("events").is_array()
            && PublicLogical(value, redaction, false, true));
  } else {
    Require(false);
  }
  return part;
}

inline Json Batch(const Json& records, std::string id) {
  Json index = Json::array();
  for (const auto& row : records) index.push_back(Json::array({row.at("record_id"), row.at("digest")}));
  return {{"intake_schema", 1}, {"dataset", "scene-feed"}, {"batch_id", std::move(id)},
          {"digest", Hash(Canonical(index))}, {"records", records}};
}

inline Json Fragment(const Json& logical) {
  std::vector<std::pair<std::string, Json>> parts;
  parts.emplace_back("summary", Json{{"report", logical.at("report")}, {"identity", logical.at("identity")},
                                    {"observations", logical.at("observations")}});
  size_t index = 0;
  for (Json rule : logical.at("rules")) {
    Json events = Json::array();
    if (rule.at("match").contains("calibrations")) {
      events = std::move(rule["match"]["calibrations"]);
      rule["match"]["calibrations"] = Json::array();
    }
    parts.emplace_back("rule", Json{{"index", index}, {"rule", std::move(rule)}});
    for (size_t offset = 0; offset < events.size(); offset += 128) {
      Json chunk = Json::array();
      for (size_t j = offset; j < (std::min)(offset + 128, events.size()); ++j) chunk.push_back(events[j]);
      parts.emplace_back("calibrations", Json{{"index", index}, {"offset", offset}, {"events", std::move(chunk)}});
    }
    ++index;
  }
  const auto digest = Hash(Canonical(logical));
  Json records = Json::array();
  for (size_t i = 0; i < parts.size(); ++i) {
    const auto& [kind, value] = parts[i];
    const auto payload = Canonical(Json{{"report_id", logical["report"]["report_id"]}, {"object_digest", digest},
                                        {"part_index", i}, {"part_count", parts.size()}, {"kind", kind}, {"value", value}});
    Json record{{"record_id", RandomId()}, {"digest", Hash(payload)}, {"payload", payload}};
    Require(Canonical(Batch(Json::array({record}), std::string(32, '0'))).size() <= MAX_BATCH_BYTES);
    records.push_back(std::move(record));
  }
  return records;
}

// Event identity itself is unchanged. Scope + original digest preserve
// independent contradictions and avoid merging the same ID in another game.
inline std::string EventKey(const Json& rule, const Json& event) {
  return Hash(Canonical(Json::array({rule.at("rule_id"), rule.at("game_id"), rule.at("game_build"),
                                    rule.at("api"), rule.at("route"), rule.at("layout"),
                                    event.at("event_id"), event.at("digest")})));
}

inline bool CompleteSnapshot(const Path& root, std::string_view key,
                             std::set<std::string>* evidence = nullptr) noexcept {
  try {
    if (!Hex(key, 64)) return false;
    const auto manifest = Read(root / L"observations" / (std::string(key) + ".json"));
    if (manifest.at("schema") != 1 || !manifest.at("parts").is_array() || manifest.at("parts").empty()) return false;
    Json scope;
    size_t index = 0;
    std::set<std::string> ids;
    std::map<size_t, Json> rules;
    std::set<std::string> actual_events;
    for (const auto& id : manifest.at("parts")) {
      const auto name = id.get<std::string>();
      if (!Hex(name, 32) || !ids.insert(name).second) return false;
      const auto part = Read(root / L"parts" / (name + ".json"), MAX_BATCH_BYTES);
      if (part.at("record_id") != id) return false;
      const auto data = ValidatedPart(part);
      const auto identity = Json::array({data.at("report_id"), data.at("object_digest"), data.at("part_count")});
      if (index == 0) scope = identity;
      if (scope != identity || data.at("part_index") != index++ || data.at("part_count") != manifest.at("parts").size()) return false;
      if (evidence && data.at("kind") == "rule") {
        const auto& value = data.at("value");
        if (!rules.emplace(value.at("index").get<size_t>(), value.at("rule")).second) return false;
      }
      if (evidence && data.at("kind") == "calibrations") {
        const auto& value = data.at("value");
        const auto& rule = rules.at(value.at("index").get<size_t>());
        for (const auto& event : value.at("events")) actual_events.insert(EventKey(rule, event));
      }
    }
    if (evidence) *evidence = std::move(actual_events);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

// Persist only on natural actual observation changes, in the existing worker.
inline bool Persist(const Path& root, Json logical, const report::Redaction& redaction = report::SystemRedaction()) noexcept {
  try {
    logical.at("report")["report_id"] = nullptr;
    logical.at("report")["date"] = nullptr;
    if (!logical.at("rules").is_array()) return false;
    size_t omitted = 0;
    auto candidates = std::move(logical["rules"]);
    logical["rules"] = Json::array();
    // An unsafe candidate cannot suppress otherwise valid compatibility data
    // or unrelated field evidence. The local manifest retains the count only.
    if (!PublicLogical(logical, redaction)) return false;
    for (auto& rule : candidates) {
      if (rule.is_object() && rule.contains("match") && rule.at("match").is_object()
          && rule.at("match").contains("calibrations") && rule.at("match").at("calibrations").is_array()) {
        Json events = Json::array();
        for (auto& event : rule["match"]["calibrations"]) {
          if (PublicLogical(Json{{"events", Json::array({event})}}, redaction, false, true)) {
            events.push_back(std::move(event));
          } else {
            ++omitted;
          }
        }
        rule["match"]["calibrations"] = std::move(events);
      }
      if (PublicLogical(Json{{"rules", Json::array({rule})}}, redaction, true)) {
        logical["rules"].push_back(std::move(rule));
      } else {
        ++omitted;
      }
    }
    const auto semantic = Hash(Canonical(logical));
    const auto& original_report = logical.at("report");
    const auto scope = Hash(Canonical(Json::array({original_report.at("game_id"), original_report.at("game_build")})));
    const auto index_path = root / L"event-index" / (scope + ".json");
    const auto load_index = [&] {
      try {
        auto index = Read(index_path);
        if (index.is_object() && index.at("schema") == 1 && index.at("events").is_object()) return index;
      } catch (const std::exception&) { }
      // An absent or damaged derived index must never suppress real evidence.
      return Json{{"schema", 1}, {"events", Json::object()}};
    };
    std::set<std::string> required_events;
    for (const auto& rule : logical.at("rules")) {
      for (const auto& event : rule.at("match").value("calibrations", Json::array())) {
        required_events.insert(EventKey(rule, event));
      }
    }
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
      const auto prior = load_index();
      auto next = prior;
      auto revision = logical;
      std::map<std::string, std::set<std::string>> prior_evidence;
      const auto preserved_event = [&](const std::string& event_key) {
        if (!prior.at("events").contains(event_key)) return false;
        const auto& source = prior.at("events").at(event_key);
        if (!source.is_string()) return false;
        const auto manifest = source.get<std::string>();
        auto [it, inserted] = prior_evidence.emplace(manifest, std::set<std::string>{});
        if (inserted) CompleteSnapshot(root, manifest, &it->second);
        return it->second.contains(event_key);
      };
      // A valid revision may refer to older snapshots for already persisted
      // events. Check their coverage too; if those bytes disappeared, recover
      // the missing evidence instead of treating this revision as complete.
      auto key = semantic;
      for (unsigned recovery = 0; Exists(root / L"observations" / (key + ".json")); ++recovery) {
        std::set<std::string> current_events;
        if (CompleteSnapshot(root, key, &current_events)
            && std::ranges::all_of(required_events, [&](const auto& event_key) {
                 return current_events.contains(event_key) || preserved_event(event_key);
               })) return true;
        key = Hash(semantic + "|recovery|" + std::to_string(recovery));
      }
      for (auto& rule : revision.at("rules")) {
        if (!rule.at("match").contains("calibrations")) continue;
        auto& events = rule["match"]["calibrations"];
        auto fresh = Json::array();
        for (const auto& event : events) {
          const auto event_key = EventKey(rule, event);
          if (!preserved_event(event_key)) {
            fresh.push_back(event);
            next["events"][event_key] = key;
          }
        }
        events = std::move(fresh);
      }
      revision["report"]["report_id"] = "community-" + RandomId();
      SYSTEMTIME now{};
      GetSystemTime(&now);
      char date[16]{};
      std::snprintf(date, sizeof(date), "%04u-%02u-%02u", now.wYear, now.wMonth, now.wDay);
      revision["report"]["date"] = date;
      if (!PublicLogical(revision, redaction)) return false;
      Json ids = Json::array();
      for (const auto& record : Fragment(revision)) {
        const auto id = record.at("record_id").get<std::string>();
        Write(root / L"parts" / (id + ".json"), record);
        ids.push_back(id);
      }
      const auto file = root / L"observations" / (key + ".json");
      Lock lock(root);
      if (Exists(file) || load_index() != prior) continue;
      Write(file, Json{{"schema", 1}, {"parts", ids}, {"omitted", omitted}});
      // The manifest, not the derivative index, owns the evidence. If the
      // index write fails recovery may resend a candidate, never lose it.
      if (next != prior) {
        try { Write(index_path, next); } catch (const std::exception&) { }
      }
      return true;
    }
    return false;
  } catch (const std::exception&) {
    return false;
  }
}

struct Response {
  unsigned code = 0;
  std::string body;
  unsigned retry_after = 0;
};

inline Response Post(std::wstring_view endpoint, std::string_view body, bool allow_loopback = false) {
  http::Url url;
  if (!http::ParseUrl(endpoint, &url) || (!url.secure && !(allow_loopback && url.loopback))
      || (url.loopback && !allow_loopback) || url.path != L"/v1/contributions" || body.size() > MAX_BATCH_BYTES) return {};
  DWORD error = 0;
  auto session = http::OpenSession(L"NR-Nexus", url.loopback, &error);
  if (!session || !WinHttpSetTimeouts(session.get(), 5000, 10000, 15000, 15000)) return {};
  http::Handle connection(WinHttpConnect(session.get(), url.host.c_str(), url.port, 0));
  if (!connection) return {};
  http::Handle request(WinHttpOpenRequest(connection.get(), L"POST", url.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, url.secure ? WINHTTP_FLAG_SECURE : 0));
  constexpr wchar_t headers[] = L"Content-Type: application/json\r\nAccept: application/json\r\n";
  const auto bytes = static_cast<DWORD>(body.size());
  if (!request || !http::DisableAmbientFeatures(request.get())
      || !WinHttpSendRequest(request.get(), headers, static_cast<DWORD>(std::size(headers) - 1),
                            const_cast<char*>(body.data()), bytes, bytes, 0)
      || !WinHttpReceiveResponse(request.get(), nullptr)) return {};
  DWORD status = 0;
  if (!http::QueryStatus(request.get(), &status)) return {};
  Response response{.code = status};
  wchar_t retry[64]{};
  DWORD length = sizeof(retry);
  if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RETRY_AFTER, WINHTTP_HEADER_NAME_BY_INDEX,
                          retry, &length, WINHTTP_NO_HEADER_INDEX)) {
    wchar_t* end = nullptr;
    const auto seconds = std::wcstoul(retry, &end, 10);
    if (end != retry && *end == L'\0') {
      response.retry_after = seconds;
    } else {
      SYSTEMTIME calendar{};
      FILETIME deadline{}, current{};
      if (WinHttpTimeToSystemTime(retry, &calendar) && SystemTimeToFileTime(&calendar, &deadline)) {
        GetSystemTimeAsFileTime(&current);
        const uint64_t due = (static_cast<uint64_t>(deadline.dwHighDateTime) << 32) | deadline.dwLowDateTime;
        const uint64_t now = (static_cast<uint64_t>(current.dwHighDateTime) << 32) | current.dwLowDateTime;
        if (due > now) {
          response.retry_after = static_cast<unsigned>((std::min)((due - now + 9999999ull) / 10000000ull,
                                                                  static_cast<unsigned long long>(UINT32_MAX)));
        }
      }
    }
  }
  char buffer[4096];
  for (;;) {
    DWORD read = 0;
    if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &read)) return {};
    if (!read) break;
    if (response.body.size() + read > MAX_BATCH_BYTES) return {};
    response.body.append(buffer, read);
  }
  return response;
}

inline bool MatchesReceipt(const Json& batch, const Json& receipt) {
  try {
    for (const auto* key : {"intake_schema", "dataset", "batch_id", "digest"}) {
      if (receipt.at(key) != batch.at(key)) return false;
    }
    if (receipt.at("status") != "received" || !Hex(receipt.at("receipt_id").get<std::string>(), 32)
        || !receipt.at("records").is_array() || receipt.at("records").size() != batch.at("records").size()) return false;
    std::map<std::string, std::string> expected;
    for (const auto& row : batch.at("records")) expected.emplace(row.at("record_id").get<std::string>(), row.at("digest").get<std::string>());
    for (const auto& row : receipt.at("records")) {
      const auto found = expected.find(row.at("record_id").get<std::string>());
      if (found == expected.end() || found->second != row.at("digest").get<std::string>()
          || (row.at("status") != "accepted" && row.at("status") != "duplicate")) return false;
      expected.erase(found);
    }
    return expected.empty();
  } catch (const std::exception&) {
    return false;
  }
}

struct PreviewData {
  size_t games = 0, records = 0, pending = 0, received = 0, invalid = 0;
  size_t rule_count = 0, calibration_count = 0, observation_count = 0, unassociated = 0;
  bool configured = !ENDPOINT.empty();
  std::string state = "empty";
  Json summaries = Json::array();
};

struct Store {
  Path root;
  explicit Store(Path directory) : root(std::move(directory)) {}

  Path BatchFile(std::string_view id) const {
    Require(Hex(id, 32));
    return root / L"batches" / (std::string(id) + ".json");
  }

  Path ReceiptFile(std::string_view id) const {
    Require(Hex(id, 32));
    return root / L"receipts" / (std::string(id) + ".json");
  }

  Json State() const {
    auto state = Read(root / L"active.json");
    if (state.is_null()) return {{"schema", 1}, {"generation", ""}, {"status", "empty"}, {"batches", Json::array()}, {"digests", Json::object()}};
    Require(state.at("schema") == 1 && state.at("batches").is_array() && state.at("digests").is_object());
    return state;
  }

  template<class Visit>
  void Files(const Path& directory, Visit visit) const {
    if (!Exists(directory)) return;
    std::vector<Path> paths;
    for (const auto& entry : std::filesystem::directory_iterator(LongFileName(directory))) {
      if (entry.is_regular_file() && entry.path().extension() == L".json") paths.push_back(directory / entry.path().filename());
    }
    std::ranges::sort(paths);
    for (const auto& path : paths) visit(path);
  }

  bool Received(const Json& batch) const {
    return MatchesReceipt(batch, Read(ReceiptFile(batch.at("batch_id").get<std::string>())));
  }

  std::set<std::string> Accepted() const {
    std::set<std::string> result;
    Files(root / L"receipts", [&](const Path& path) {
      try {
        auto receipt = Read(path, MAX_BATCH_BYTES);
        auto batch = Read(BatchFile(receipt.at("batch_id").get<std::string>()), MAX_BATCH_BYTES);
        if (MatchesReceipt(batch, receipt)) {
          for (const auto& row : receipt.at("records")) {
            result.insert(row.at("record_id").get<std::string>() + ":" + row.at("digest").get<std::string>());
          }
        }
      } catch (const std::exception&) { }
    });
    return result;
  }

  std::vector<Path> Available(PreviewData* preview, const std::set<std::string>& exclude = {}) const {
    const auto accepted = Accepted();
    std::vector<Path> output;
    std::set<std::string> games;
    if (preview) preview->received = accepted.size();
    Files(root / L"observations", [&](const Path& path) {
      try {
        auto snapshot = Read(path);
        Require(snapshot.at("schema") == 1 && snapshot.at("parts").is_array());
        if (preview) preview->invalid += snapshot.value("omitted", size_t{0});
        std::vector<Path> selected;
        Json summary;
        size_t rules = 0, calibrations = 0, expected_index = 0;
        Json logical_scope;
        std::set<std::string> seen_parts;
        for (const auto& part_id : snapshot.at("parts")) {
          const auto name = part_id.get<std::string>();
          Require(Hex(name, 32) && seen_parts.insert(name).second);
          const auto part_path = root / L"parts" / (name + ".json");
          const auto record = Read(part_path, MAX_BATCH_BYTES);
          const auto id = record.at("record_id").get<std::string>();
          const auto digest = record.at("digest").get<std::string>();
          const auto payload = record.at("payload").get<std::string>();
          Require(id == name && Hex(id, 32) && Hash(payload) == digest);
          const auto part = ValidatedPart(record);
          const auto identity = Json::array({part.at("report_id"), part.at("object_digest"), part.at("part_count")});
          if (expected_index == 0) logical_scope = identity;
          Require(logical_scope == identity && part.at("part_index") == expected_index++
                  && part.at("part_count") == snapshot.at("parts").size());
          if (part.at("kind") == "summary") summary = part.at("value");
          if (part.at("kind") == "rule") ++rules;
          if (part.at("kind") == "calibrations") calibrations += part.at("value").at("events").size();
          if (!accepted.contains(id + ":" + digest) && !exclude.contains(id)) selected.push_back(part_path);
        }
        if (!selected.empty()) {
          Require(summary.is_object());
          if (preview) {
            const auto& report = summary.at("report");
            const auto& identity = summary.at("identity");
            games.insert(report.at("game_id").is_null()
                ? Canonical(Json::array({identity.value("platform", Json()), identity.value("app_id", Json()),
                                         identity.value("executable", Json())}))
                : report.at("game_id").dump());
            summary["rule_count"] = rules;
            summary["calibration_count"] = calibrations;
            preview->rule_count += rules;
            preview->calibration_count += calibrations;
            preview->observation_count += summary.at("observations").size();
            preview->summaries.push_back(std::move(summary));
            preview->records += selected.size();
          }
          for (auto& row : selected) output.push_back(std::move(row));
        }
      } catch (const std::exception&) {
        if (preview) ++preview->invalid;
      }
    });
    if (preview) preview->games = games.size();
    return output;
  }

  PreviewData Preview() const noexcept {
    PreviewData result;
    try {
      Json active;
      {
        Lock lock(root);
        active = State();
      }
      result.state = active.at("status").get<std::string>();
      const auto historical = Read(root / L"history-pending.json", MAX_BATCH_BYTES);
      if (historical.is_object() && historical.contains("unassociated")) result.unassociated = historical.at("unassociated").get<size_t>();
      Available(&result);
      for (const auto& id : active.at("batches")) {
        const auto batch = Read(BatchFile(id.get<std::string>()), MAX_BATCH_BYTES);
        if (!Received(batch)) result.pending += batch.at("records").size();
      }
    } catch (const std::exception&) {
      result.state = "failed";
    }
    return result;
  }

  bool Freeze() noexcept {
    try {
      Json current;
      {
        Lock lock(root);
        current = State();
      }
      Json pending = Json::array();
      Json digests = Json::object();
      std::set<std::string> queued;
      for (const auto& id : current.at("batches")) {
        const auto batch = Read(BatchFile(id.get<std::string>()), MAX_BATCH_BYTES);
        Require(batch.at("digest") == current.at("digests").at(id.get<std::string>()));
        if (Received(batch)) continue;
        pending.push_back(id);
        digests[id.get<std::string>()] = batch.at("digest");
        for (const auto& record : batch.at("records")) queued.insert(record.at("record_id").get<std::string>());
      }
      if (current.at("status") == "active" && !pending.empty()) return true;
      auto available = Available(nullptr, queued);
      Json records = Json::array();
      const auto flush = [&] {
        if (records.empty()) return;
        const auto id = RandomId();
        const auto batch = Batch(records, id);
        Write(BatchFile(id), batch);
        digests[id] = batch.at("digest");
        pending.push_back(id);
        records.clear();
      };
      for (const auto& path : available) {
        auto row = Read(path, MAX_BATCH_BYTES);
        ValidatedPart(row);
        records.push_back(row);
        if (records.size() > MAX_BATCH_RECORDS || Canonical(Batch(records, std::string(32, '0'))).size() > MAX_BATCH_BYTES) {
          records.erase(records.end() - 1);
          flush();
          records.push_back(row);
        }
      }
      flush();
      if (!pending.empty()) {
        Lock lock(root);
        if (State() != current) return State().at("status") == "active";
        Write(root / L"active.json", Json{{"schema", 1}, {"generation", RandomId()}, {"status", "active"}, {"batches", pending}, {"digests", digests}});
      }
      return true;
    } catch (const std::exception&) {
      return false;
    }
  }

  bool Retry() noexcept {
    try {
      Lock lock(root);
      auto state = State();
      if (!state.at("batches").empty()) {
        state["status"] = "active";
        state["generation"] = RandomId();
        Write(root / L"active.json", state);
      }
      return true;
    } catch (const std::exception&) {
      return false;
    }
  }

  bool Cancel() noexcept {
    try {
      Lock lock(root);
      auto state = State();
      state["status"] = "cancelled";
      Write(root / L"active.json", state);
      return true;
    } catch (const std::exception&) {
      return false;
    }
  }

  template<class Send>
  void Run(Send send, const std::atomic_bool& stop, std::function<void(size_t)> progress = {}) noexcept {
    Json authorization;
    try {
      {
        Lock lock(root);
        authorization = State();
      }
      if (authorization.at("status") != "active") return;
      size_t confirmed = 0;
      for (const auto& id : authorization.at("batches")) {
        if (stop.load()) return;
        const auto batch = Read(BatchFile(id.get<std::string>()), MAX_BATCH_BYTES);
        for (const auto& record : batch.at("records")) ValidatedPart(record);
        Require(batch == Batch(batch.at("records"), id.get<std::string>())
                && batch.at("digest") == authorization.at("digests").at(id.get<std::string>()));
        const auto wire = Canonical(batch);
        Require(wire.size() <= MAX_BATCH_BYTES);
        bool complete = false;
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
          {
            Lock lock(root);
            const auto active = State();
            if (active.at("status") != "active" || active.at("generation") != authorization.at("generation") || stop.load()) return;
            if (Received(batch)) {
              complete = true;
              break;
            }
          }
          const auto response = send(wire);
          if (response.code == 200 || response.code == 202) {
            const auto receipt = Json::parse(response.body, nullptr, false);
            if (MatchesReceipt(batch, receipt)) {
              Lock lock(root);
              if (!Received(batch)) Write(ReceiptFile(id.get<std::string>()), receipt);
              complete = true;
              break;
            }
          }
          if (!(response.code == 0 || response.code == 429 || response.code >= 500)) break;
          if (attempt == 2 || response.retry_after > 60) break;
          const auto seconds = (std::max)(response.retry_after, 1u << attempt);
          for (unsigned ticks = 0; ticks < seconds * 10; ++ticks) {
            if (stop.load()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
          }
        }
        if (!complete) {
          Lock lock(root);
          complete = Received(batch);
          if (!complete) {
            auto current = State();
            if (current.at("generation") == authorization.at("generation") && current.at("status") == "active") {
              current["status"] = "paused";
              Write(root / L"active.json", current);
            }
            return;
          }
        }
        confirmed += batch.at("records").size();
        if (progress) progress(confirmed);
      }
      Lock lock(root);
      auto current = State();
      if (current.at("generation") == authorization.at("generation") && current.at("status") == "active") {
        current["status"] = "received";
        Write(root / L"active.json", current);
      }
    } catch (const std::exception&) {
      try {
        Lock lock(root);
        auto current = State();
        if (!authorization.is_null() && current.at("generation") == authorization.at("generation")
            && current.at("status") == "active") {
          current["status"] = "failed";
          Write(root / L"active.json", current);
        }
      } catch (const std::exception&) { }
    }
  }

  bool Export(const Path& directory) const noexcept {
    try {
      Require(directory.is_absolute());
      Lock lock(root);
      const auto state = State();
      for (const auto& id : state.at("batches")) {
        const auto batch = Read(BatchFile(id.get<std::string>()), MAX_BATCH_BYTES);
        if (!Received(batch)) {
          for (const auto& record : batch.at("records")) ValidatedPart(record);
          Require(batch == Batch(batch.at("records"), id.get<std::string>())
                  && batch.at("digest") == state.at("digests").at(id.get<std::string>()));
          Write(directory / (id.get<std::string>() + ".json"), batch);
        }
      }
      return true;
    } catch (const std::exception&) {
      return false;
    }
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::database::community
