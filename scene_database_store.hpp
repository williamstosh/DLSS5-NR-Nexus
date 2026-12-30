/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "scene_database_catalog.hpp"
#include "scene_database_update.hpp"

namespace renodx::addons::dlss5::scene_feed::database::catalog {

// Local files contain methods and evidence, never the shared score, bindings
// for a live resource, or the contents of a constant buffer.
inline Json Describe(const Locator& key, const Recipe& recipe) {
  return {{"field", FIELD_NAMES.at(static_cast<size_t>(key.field))}, {"method", key.method},
          {"format", key.format}, {"value", recipe.value},
          {"words", std::vector<uint32_t>(recipe.words.begin(), recipe.words.begin() + recipe.count)}};
}

inline Json ProducerBuild(std::string_view build) {
  return build.empty() ? Json(nullptr) : Json(build);
}

inline Json Serialize(const Records& records, std::string_view producer_build = {}) {
  Json rows = Json::array();
  for (const auto& [key, group] : records) {
    for (const auto& [recipe, local] : group) {
      const auto score = local.Score();
      const auto layout = Hex(key.layout);
      auto row = Describe(key, recipe);
      row["api"] = API_NAMES.at(static_cast<size_t>(key.api));
      row["route"] = ROUTE_NAMES.at(static_cast<size_t>(key.route));
      row["layout"] = layout;
      if (!local.calibrations.empty()) row["calibrations"] = local.calibrations;
      row["confidence"] = {{"score", score}, {"state", score >= DIRECT_SCORE ? "confirmed" : "learning"},
                           {"source", "local"}, {"layout", layout}, {"evidence_ids", local.evidence_ids},
                           {"last_verified_at", local.last_verified_at.empty() ? Json(nullptr) : Json(local.last_verified_at)},
                           {"verified_sessions", local.verified_sessions}, {"contradictions", local.contradictions}};
      rows.push_back(std::move(row));
    }
  }
  return {{"schema_version", 1}, {"producer_build", ProducerBuild(producer_build)}, {"records", std::move(rows)}};
}

// Reconstruct the score from evidence in observation order. A value in a
// player-editable score or state field does not promote a candidate.
inline bool RestoreRecords(const Json& data, Records* records) {
  if (!data.is_object() || !data.contains("schema_version") || data["schema_version"] != 1
      || !data.contains("records") || !data["records"].is_array()) return false;
  for (const auto& row : data.at("records")) {
    try {
      if (!row.at("format").is_number_unsigned() || row.at("format").get<uint64_t>() > UINT32_MAX) continue;
      const auto key = ReadKey(row, row);
      const auto recipe = ReadRecipe(row);
      const auto& proof = row.at("confidence");
      if (!key.Valid() || !Usable(recipe) || proof.at("layout") != row.at("layout")
          || !proof.at("evidence_ids").is_array()) continue;
      Local local;
      Session session;
      const auto& date = proof.at("last_verified_at");
      if (date.is_string()) session.date = date.get<std::string>();
      for (const auto& id : proof.at("evidence_ids")) {
        const auto text = id.get<std::string_view>();
        if (text == "located") {
          local.Apply(Evidence::LOCATED, session);
          continue;
        }
        const auto prefix = text.starts_with("proof-") ? 6u : text.starts_with("conflict-") ? 9u : 0u;
        if (!prefix || !Fingerprint(text.substr(prefix))) continue;
        session.id = text.substr(prefix);
        local.Apply(prefix == 6 ? Evidence::PROVEN : Evidence::CONTRADICTION, session);
      }
      // Missing or damaged public IDs do not affect the old learning record.
      const auto events = row.find("calibrations");
      if (events != row.end() && events->is_object()) {
        for (const auto& id : local.evidence_ids) {
          if (id == "located") continue;
          const auto found = events->find(id);
          if (found == events->end() || !found->is_string()) continue;
          const auto& value = found->get_ref<const std::string&>();
          if (value.size() == 32 && value.find_first_not_of("0123456789abcdef") == value.npos) {
            local.calibrations.emplace(id, value);
          }
        }
      }
      if (!local.evidence_ids.empty()) (*records)[key].emplace(recipe, std::move(local));
    } catch (const Json::exception&) {
      continue;
    } catch (const std::invalid_argument&) {
      continue;
    }
  }
  return true;
}

inline bool ReadRecords(const std::filesystem::path& path, Records* records, bool recover = false) {
  const auto file = internal::ReadDisk(path, internal::MAX_SNAPSHOT_BYTES);
  if (file.error) return false;
  if (file.bytes.empty()) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
      return recover && !info.nFileSizeHigh && !info.nFileSizeLow;
    }
    const auto error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
  }
  const auto data = Json::parse(file.bytes, nullptr, false);
  if (RestoreRecords(data, records)) return true;
  // A torn cache cannot permanently prevent learning. Preserve its bytes
  // under the writer lock and leave future schemas to a newer add-on.
  if (!recover || (data.is_object() && data.contains("schema_version") && data["schema_version"] != 1)) return false;
  const std::atomic<UpdateStop> keep{UpdateStop::NONE};
  return internal::PublishFile(path.native() + L".invalid", file.bytes, keep) == ERROR_SUCCESS;
}

// Two different processes can finish learning different fields of the same
// layout. Reapply just this session's changes to the latest file under lock.
inline DWORD Merge(const std::filesystem::path& path, const Session& session, std::span<const Event> changed,
                   std::string_view producer_build = {}) {
  if (changed.empty()) return ERROR_SUCCESS;
  if (!path.is_absolute()) return ERROR_PATH_NOT_FOUND;
  std::vector<presets::internal::Handle> ancestors;
  if (!presets::internal::OpenDirectory(path.parent_path(), true, &ancestors, nullptr)) return ERROR_PATH_NOT_FOUND;
  presets::internal::Handle lock;
  const DWORD locked = AcquireFileLock(path.native() + L".lock", lock);
  if (locked) return locked;
  Records current;
  if (!ReadRecords(path, &current, true)) return ERROR_INVALID_DATA;
  bool dirty = false;
  for (const auto& event : changed) {
    auto& local = current[event.key][event.recipe];
    if (!local.Apply(event.evidence, session)) continue;
    dirty = true;
    // The Bridge and Carrier can finish the same observation concurrently.
    // Only the first accepted writer assigns it an anonymous ID, under lock.
    if (event.evidence == Evidence::PROVEN || event.evidence == Evidence::CONTRADICTION) {
      std::array<uint64_t, 2> nonce;
      // An unavailable nonce leaves the private observation in its legacy
      // form. A retry of the same observation must never backfill an ID.
      if (BCRYPT_SUCCESS(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(nonce.data()), sizeof(nonce),
                                         BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        local.calibrations.emplace(local.evidence_ids.back(), Hex(nonce[0]) + Hex(nonce[1]));
      }
    }
  }
  if (!dirty) return ERROR_SUCCESS;
  const auto bytes = Serialize(current, producer_build).dump();
  if (bytes.size() > internal::MAX_SNAPSHOT_BYTES) return ERROR_FILE_TOO_LARGE;
  const std::atomic<UpdateStop> keep{UpdateStop::NONE};
  return internal::PublishFile(path, bytes, keep);
}

// The data repo reviews both proofs and contradictions, with no inherited
// score, private launch key, or association between different fields.
inline Json Proposals(const Catalog& catalog, Api api, Route route, size_t limit = 64, bool active_only = true) {
  Json result = Json::array();
  if (catalog.game_id.empty()) return result;
  const auto build = ProducerBuild(catalog.game_build);
  for (const auto& [key, entry] : catalog.entries) {
    if ((active_only && !entry.active) || key.api != api || (key.route != route && !(route == Route::CARRIER && key.route == Route::BRIDGE))) continue;
    for (const auto& [recipe, local] : entry.learned) {
      if (!local.proofs_since_conflict
          && (local.evidence_ids.empty() || !local.calibrations.contains(local.evidence_ids.back()))) continue;
      auto row = Describe(key, recipe);
      const auto layout = Hex(key.layout);
      const auto route_name = ROUTE_NAMES.at(static_cast<size_t>(key.route));
      const auto api_name = API_NAMES.at(static_cast<size_t>(api));
      auto match = Json::object();
      for (const auto& private_id : local.evidence_ids) {
        const auto item = local.calibrations.find(private_id);
        if (item == local.calibrations.end()) continue;
        const auto& event_id = item->second;
        const auto outcome = private_id.starts_with("proof-") ? "proof" : "conflict";
        const auto payload = Json::array({"nr-calibration-v1", event_id, outcome, catalog.game_id, build,
                                          api_name, route_name, layout, row.at("field"), key.method, key.format,
                                          row.at("value"), row.at("words")});
        const auto digest = profiles::internal::ManifestDigest(payload.dump());
        if (digest.empty()) throw std::runtime_error("calibration digest failed");
        match["calibrations"].push_back({{"event_id", event_id}, {"digest", digest},
                                          {"field", row.at("field")}, {"outcome", outcome}});
      }
      const auto id = "suggested-" + profiles::internal::ManifestDigest(
          catalog.game_id + "|" + catalog.game_build + "|" + api_name + "|" + route_name + "|" + layout + row.dump()).substr(0, 32);
      row["confidence"] = {{"score", 0}, {"state", "learning"}, {"source", "community"},
                           {"evidence_ids", Json::array()}, {"verified_sessions", 0}, {"layout", layout},
                           {"last_verified_at", nullptr}, {"contradictions", 0}};
      result.push_back({{"rule_id", id}, {"revision", 1}, {"game_id", catalog.game_id},
                        {"game_build", build},
                        {"engine", catalog.engine.empty() ? "unknown" : catalog.engine},
                        {"api", api_name}, {"route", route_name},
                        {"layout", layout}, {"match", std::move(match)}, {"fields", Json::array({std::move(row)})},
                        {"settings", Json::array()}, {"sources", Json::array()}, {"history", Json::array()}});
      if (limit && result.size() == limit) return result;  // The manual v1 envelope keeps its existing limit.
    }
  }
  return result;
}

}  // namespace renodx::addons::dlss5::scene_feed::database::catalog
