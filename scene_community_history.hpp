/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include "scene_community.hpp"
#include "scene_database_store.hpp"
#include "scene_database_validate.hpp"

namespace renodx::addons::dlss5::scene_feed::database::history {

using community::Json;
using community::Path;
enum class Result { UNASSOCIATED, ASSOCIATED, EMPTY, FAILED };

inline std::string LearnedKey(const Json& tuple) {
  const auto exe = tuple.at("executable").get<std::string>();
  const auto app_id = tuple.at("app_id").get<std::string>();
  const auto build = tuple.at("exe_version").get<std::string>();
  return community::Hash(catalog::Fold(exe) + "|" + app_id + "|" + build);
}

// Only the actual host's tuple supplies a candidate preimage for the old
// key. A confirmed store manifest, rather than the inherited environment
// value alone, supplies the public platform identity.
inline Json Binding(const Path& learned, const catalog::Application& app,
                    std::string_view confirmed_steam, std::string_view store_build,
                    const Json& games, uint64_t catalog_revision, uint32_t source_bits) {
  if (learned.empty() || app.executable.empty()) return nullptr;
  const Json tuple{{"executable", app.executable}, {"app_id", app.app_id}, {"exe_version", app.build}};
  const auto key = LearnedKey(tuple);
  if (learned.stem().string() != key || !PublicData(tuple)) return nullptr;
  Json identity{{"executable", app.executable}};
  if (!app.build.empty()) {
    identity["exe_version"] = app.build;
  }
  if (source_bits) {
    identity["source_bits"] = source_bits;
  }
  if (catalog_revision) {
    identity["catalog_revision"] = catalog_revision;
  }
  auto verified = app;
  verified.app_id.clear();
  if (!confirmed_steam.empty() && confirmed_steam == app.app_id) {
    verified.app_id = confirmed_steam;
    identity["platform"] = "steam";
    identity["app_id"] = confirmed_steam;
    if (!store_build.empty()) {
      identity["store_build"] = store_build;
    }
  }
  const auto* game = games.is_array() ? catalog::Identify(games, verified) : nullptr;
  identity["matched_by"] = (game ? (!verified.app_id.empty() && game->at("app_id") == verified.app_id
      ? "catalog-and-manifest" : "catalog-executable") : "unmapped");
  if (!PublicData(identity)) return nullptr;
  const Json id = game ? game->at("game_id") : Json(nullptr);
  return {{"schema", 1}, {"key", key}, {"tuple", tuple}, {"identity", std::move(identity)}, {"game_id", id},
          {"engine", game ? game->at("engine") : Json(nullptr)}, {"conflict", false}};
}

inline bool Exact(const Json& binding, std::string_view key) {
  try {
    return binding.is_object() && binding.at("schema") == 1 && binding.at("key").get<std::string>() == key
        && community::Hex(key, 64) && LearnedKey(binding.at("tuple")) == key
        && PublicData(binding.at("identity")) && !binding.at("conflict").get<bool>()
        && binding.at("identity").at("executable") == binding.at("tuple").at("executable")
        && binding.at("identity").value("exe_version", std::string{}) == binding.at("tuple").at("exe_version").get<std::string>()
        && binding.at("game_id").is_string() && ValidId(binding.at("game_id").get<std::string>());
  } catch (...) {
    return false;
  }
}

inline Json Register(const Path& root, const Json& binding) {
  if (binding.is_null()) return nullptr;
  const auto key = binding.at("key").get<std::string>();
  const auto path = root / L"history" / (key + ".json");
  community::Lock lock(root);
  auto prior = community::Read(path);
  if (prior.is_null()) {
    community::Write(path, binding);
    return binding;
  }
  // The old format did not distinguish two producers with an identical
  // basename/version/key. Preserve the inconsistency instead of replacing
  // the old association and attributing both producers' observations to one.
  const bool same_tuple = prior.at("tuple").at("app_id") == binding.at("tuple").at("app_id")
      && prior.at("tuple").at("exe_version") == binding.at("tuple").at("exe_version")
      && catalog::Fold(prior["tuple"]["executable"].get<std::string>())
          == catalog::Fold(binding["tuple"]["executable"].get<std::string>());
  const auto& previous_id = prior.at("game_id");
  const auto& current_id = binding.at("game_id");
  if (!same_tuple || (!previous_id.is_null() && !current_id.is_null() && previous_id != current_id)) {
    if (!prior.at("conflict").get<bool>()) {
      prior["conflict"] = true;
      prior["competing_identity"] = binding;
      community::Write(path, prior);
    }
    return prior;
  }
  if (!prior.at("conflict").get<bool>() && previous_id.is_null() && !current_id.is_null()) {
    community::Write(path, binding);
    return binding;
  }
  return prior;
}

inline Result ReadBoundRecords(const Path& learned, const Json& binding, catalog::Records* records) {
  if (!std::filesystem::exists(learned)) return Result::EMPTY;
  if (!Exact(binding, learned.stem().string())) return Result::UNASSOCIATED;
  const auto file = internal::ReadDisk(learned, internal::MAX_SNAPSHOT_BYTES);
  if (file.error || file.bytes.empty()) return Result::FAILED;
  const auto document = Json::parse(file.bytes, nullptr, false);
  const auto version = binding.at("tuple").at("exe_version").get<std::string>();
  // Old v1 files without the supplementary producer field are still
  // attributable by the exact independently observed key. A recorded
  // producer that disagrees is a real conflict and is not projected.
  if (document.contains("producer_build") && document.at("producer_build") != catalog::ProducerBuild(version)) {
    return Result::UNASSOCIATED;
  }
  return catalog::RestoreRecords(document, records) ? Result::ASSOCIATED : Result::FAILED;
}

inline Result Project(const Path& root, const Path& learned, const Json& binding) noexcept {
  try {
    catalog::Records learned_rows;
    const auto input = ReadBoundRecords(learned, binding, &learned_rows);
    if (input != Result::ASSOCIATED) return input;
    const auto version = binding.at("tuple").at("exe_version").get<std::string>();
    std::map<std::pair<Api, Route>, catalog::Records> by_scope;
    for (const auto& [key, group] : learned_rows) {
      by_scope[{key.api, key.route}].emplace(key, group);
    }
    bool any = false;
    for (auto& [scope, records] : by_scope) {
      const auto [api, route] = scope;
      catalog::Catalog copy;
      copy.game_id = binding.at("game_id").get<std::string>();
      copy.game_build = version;
      if (binding.at("engine").is_string()) {
        copy.engine = binding.at("engine").get<std::string>();
      }
      copy.Restore(std::move(records));
      auto rules = catalog::Proposals(copy, api, route, 0, false);
      if (rules.empty()) continue;
      // A historical learned recipe is not a historical successful NR/SR/FG
      // consumer. There is no fabricated hardware, FPS, request, or output.
      const Json unknown{{"status", "unknown"}, {"motion", nullptr}, {"depth", nullptr}};
      const auto api_name = catalog::API_NAMES.at(static_cast<size_t>(api));
      const auto route_name = catalog::ROUTE_NAMES.at(static_cast<size_t>(route));
      auto identity = binding.at("identity");
      identity["source_api"] = api_name;
      identity["source_route"] = route_name;
      Json report{{"game_id", copy.game_id}, {"game_build", catalog::ProducerBuild(version)}, {"nexus_build", nullptr},
                  {"api", api_name}, {"route", route_name}, {"hdr", nullptr},
                  {"hardware", {{"gpu", nullptr}, {"driver", nullptr}}},
                  {"settings", Json::object()}, {"resolution", {{"render", nullptr}, {"output", nullptr}}},
                  {"results", {{"nr", unknown}, {"sr", unknown}, {"fg", unknown}}},
                  {"metrics", Json::object()}, {"source", "community"}, {"evidence_ids", Json::array()}};
      if (!community::Persist(root, {{"report", std::move(report)}, {"identity", std::move(identity)},
                                    {"observations", Json::array()}, {"rules", std::move(rules)}})) return Result::FAILED;
      any = true;
    }
    return any ? Result::ASSOCIATED : Result::EMPTY;
  } catch (...) {
    return Result::FAILED;
  }
}

struct Observation {
  Path root, learned;
  Json binding;
  HMODULE module = nullptr;
};

inline void CALLBACK ObserveWorker(PTP_CALLBACK_INSTANCE instance, void* pointer) noexcept {
  const std::unique_ptr<Observation> work(static_cast<Observation*>(pointer));
  FreeLibraryWhenCallbackReturns(instance, work->module);
  try {
    const auto current = Register(work->root, work->binding);
    Project(work->root, work->learned, current);
  } catch (...) {}
}

// No scan of old caches at startup. Capture only this exact current identity,
// then write it and project this one learned file off the ready path.
inline void Observe(const Path& root, const Path& learned, Json binding) noexcept {
  try {
    if (!root.is_absolute()) return;
    if (binding.is_null()) return;
    auto work = std::make_unique<Observation>(Observation{.root = root, .learned = learned, .binding = std::move(binding)});
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&ObserveWorker), &work->module)) return;
    auto* raw = work.release();
    if (!TrySubmitThreadpoolCallback(ObserveWorker, raw, nullptr)) {
      work.reset(raw);
      FreeLibrary(work->module);
    }
  } catch (...) {}
}

inline Json FindHistoricalBinding(const Path& path, const Json& games, uint64_t revision) {
  if (!games.is_array()) return nullptr;
  const auto file = internal::ReadDisk(path, internal::MAX_SNAPSHOT_BYTES);
  if (file.error || file.bytes.empty()) return nullptr;
  const auto raw = Json::parse(file.bytes, nullptr, false);
  if (!raw.is_object() || !raw.contains("schema_version") || raw["schema_version"] != 1
      || !raw.contains("producer_build") || !raw["producer_build"].is_string()) return nullptr;
  const auto build = raw.at("producer_build").get<std::string>();
  if (build.empty()) return nullptr;
  Json match;
  for (const auto& game : games) {
    // Only explicit catalog facts plus the actual stored producer version can
    // reconstruct a key. No guessed empty app IDs or alternate versions.
    if (!game.at("app_id").is_string()) continue;
    const auto id = game.at("app_id").get<std::string>();
    if (id.empty()) continue;
    for (const auto& exe_row : game.at("executables")) {
      const auto exe = exe_row.get<std::string>();
      catalog::Application app{.executable = exe, .app_id = id, .build = build};
      const Json tuple{{"executable", exe}, {"app_id", id}, {"exe_version", build}};
      if (!PublicData(tuple) || LearnedKey(tuple) != path.stem().string()) continue;
      // An old process could inherit its Steam environment. A shared basename
      // cannot establish its producer from that value alone; wait for an actual
      // manifest-bound observation instead.
      auto executable_only = app;
      executable_only.app_id.clear();
      if (catalog::Identify(games, executable_only) != &game) continue;
      auto found = Binding(path, app, "", "", games, revision, 0);
      if (found.is_null() || found.at("game_id") != game.at("game_id")) continue;
      found["identity"]["matched_by"] = "catalog-and-legacy-key";
      if (!match.is_null() && match.at("game_id") != found.at("game_id")) return nullptr;
      match = std::move(found);
    }
  }
  return match;
}
// Menu/NNM inventory is outside the rendering path. Only known key sidecars
// are tried, never other game directories, fabricated versions or hash search.
inline void Synchronize(const Path& root) noexcept {
  try {
    if (!root.is_absolute()) return;
    size_t unassociated = 0, invalid = 0;
    std::optional<LocalSnapshot> catalog_snapshot;
    const auto directory = root.parent_path() / L"Learned";
    if (std::filesystem::exists(directory)) {
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto path = entry.path();
        if (!entry.is_regular_file() || path.extension() != L".json") continue;
        const auto key = path.stem().string();
        if (!community::Hex(key, 64)) continue;
        try {
          auto binding = community::Read(root / L"history" / (key + ".json"));
          if (binding.is_null() || (binding.at("game_id").is_null() && !binding.at("conflict").get<bool>())) {
            if (!catalog_snapshot) {
              catalog_snapshot = LoadSnapshot(DatabasePaths({}, root.parent_path()), &Validate);
            }
            if (catalog_snapshot->document.is_object()) {
              const auto candidate = FindHistoricalBinding(path, catalog_snapshot->document.at("games"), catalog_snapshot->version);
              if (!candidate.is_null()) {
                binding = Register(root, candidate);
              }
            }
          }
          const auto status = Project(root, path, binding);
          if (status == Result::UNASSOCIATED) ++unassociated;
          if (status == Result::FAILED) ++invalid;
        } catch (...) {
          ++invalid;
        }
      }
    }
    community::Lock lock(root);
    const auto file = root / L"history-pending.json";
    const Json summary{{"schema", 1}, {"unassociated", unassociated}, {"invalid", invalid}};
    if (community::Read(file) != summary) {
      community::Write(file, summary);
    }
  } catch (...) {}
}

}  // namespace renodx::addons::dlss5::scene_feed::database::history
