/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "bridge/identity.hpp"
#include "bridge/source_tuning.hpp"
#include "scene_database_program.hpp"
#include "scene_community_history.hpp"
#include "scene_database_store.hpp"
#include "scene_database_validate.hpp"
#include "update_notice.hpp"
#include "temporal/scene_engine.hpp"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "version.lib")

namespace renodx::addons::dlss5::scene_feed::database {
namespace host {

using Binding = void (*)(HMODULE owner, bool ready) noexcept;
using SourceFolder = std::filesystem::path (*)(const std::filesystem::path&, const std::filesystem::path&);

struct Game {
  catalog::Application app;
  catalog::Session session;
  Api source_api = Api::SOURCE;
  Route route = Route::NATIVE;
  Locations paths;
  std::filesystem::path learned;
  uint32_t source_bits = 0;
  std::string steam_app_id, store_build;
};

inline std::wstring ModulePath(HMODULE module) {
  std::wstring path(32768, L'\0');
  const auto size = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
  if (size == 0 || size >= path.size()) return {};
  path.resize(size);
  return path;
}

inline Game IdentifyGame(HMODULE module, Route route, SourceFolder resolve = nullptr) {
  Game game;
  game.route = route;
  const auto addon = std::filesystem::path(ModulePath(module));
  game.paths = DatabasePaths(resolve ? resolve(addon, ModulePath(nullptr)) : addon.parent_path());
  std::filesystem::path binary;
  presets::internal::Handle source;
  HANDLE process = GetCurrentProcess();
  if (route == Route::CARRIER) {
    bridge::SourceTuningSnapshot tuning;
    if (bridge::SourceTuningExchange(&tuning)) game.source_api = SourceApi(tuning.api);
    const auto identity = bridge::ReadSourceIdentity();
    if (!identity) return game;
    process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, identity->source_pid);
    if (!process) return game;
    source.value = process;
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) return game;
    path.resize(length);
    binary = std::move(path);
    DWORD ignored = 0;
    std::vector<uint8_t> info(GetFileVersionInfoSizeW(binary.c_str(), &ignored));
    if (!info.empty() && GetFileVersionInfoW(binary.c_str(), 0, static_cast<DWORD>(info.size()), info.data())) {
      game.app.build = engine::internal::FileVersion(info);
    }
  } else {
    binary = ModulePath(nullptr);
    game.app.build = engine::internal::ExecutableVersion();
  }
  const auto name = binary.filename().u8string();
  game.app.executable.assign(name.begin(), name.end());
  char steam[32]{};
  const auto digits = GetEnvironmentVariableA("SteamAppId", steam, sizeof(steam));
  if (digits && digits < sizeof(steam) && std::string_view(steam).find_first_not_of("0123456789") == std::string_view::npos) {
    game.app.app_id = steam;
  }
  USHORT process_machine = 0, native_machine = 0;
  if (IsWow64Process2(process, &process_machine, &native_machine)) {
    const auto machine = process_machine ? process_machine : native_machine;
    if (machine == IMAGE_FILE_MACHINE_I386 || machine == IMAGE_FILE_MACHINE_ARMNT) game.source_bits = 32;
    if (machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64) game.source_bits = 64;
  }
  // Carrier process environment alone does not identify its source game.
  // Confirm the Steam manifest against both the actual source folder and app id.
  if (!game.app.app_id.empty() && game.app.app_id.size() <= 20) {
    for (auto dir = binary.parent_path(); !dir.empty() && dir != dir.root_path(); dir = dir.parent_path()) {
      const auto common = dir.parent_path();
      if (_wcsicmp(common.filename().c_str(), L"common") ||
          _wcsicmp(common.parent_path().filename().c_str(), L"steamapps")) continue;
      const auto acf = internal::ReadDisk(common.parent_path() / ("appmanifest_" + game.app.app_id + ".acf"), 2u << 20);
      if (!acf.error && !acf.bytes.empty()) {
        const auto prop = [&](const std::string& name) {
          std::smatch m;
          const std::regex entry("\"" + name + "\"\\s*\"([^\"\\r\\n]{1,255})\"", std::regex_constants::icase);
          return std::regex_search(acf.bytes, m, entry) ? m[1].str() : std::string{};
        };
        if (prop("appid") == game.app.app_id && catalog::Fold(prop("installdir")) == catalog::Fold(
                [&] { const auto s = dir.filename().u8string(); return std::string(s.begin(), s.end()); }())) {
          game.steam_app_id = game.app.app_id;
          const auto build = prop("buildid");
          if (!build.empty() && build.size() <= 20 && build.find_first_not_of("0123456789") == build.npos) {
            game.store_build = build;
          }
        }
      }
      break;
    }
  }
  FILETIME created{}, exit{}, kernel{}, user{};
  if (GetProcessTimes(process, &created, &exit, &kernel, &user)) {
    game.session.id = catalog::Hex(Layout({created.dwLowDateTime, created.dwHighDateTime}));
  }
  SYSTEMTIME date{};
  GetSystemTime(&date);
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u", unsigned(date.wYear), unsigned(date.wMonth), unsigned(date.wDay));
  game.session.date = buffer;
  if (!game.paths.cache.empty() && !name.empty() && !game.session.id.empty()) {
    const auto key = catalog::Fold(game.app.executable) + "|" + game.app.app_id + "|" + game.app.build;
    const auto digest = profiles::internal::ManifestDigest(key);
    if (!digest.empty()) game.learned = game.paths.cache.parent_path() / L"Learned" / (digest + ".json");
  }
  return game;
}

class Runtime;
inline std::atomic<std::shared_ptr<Runtime>> current;
// Stop never joins a disk worker on the render thread. A new host in this
// process must nevertheless see contradictions while that worker is saving.
struct Unwritten {
  std::filesystem::path file;
  std::string session;
  std::vector<catalog::Event> events;
};
inline std::atomic<std::shared_ptr<const Unwritten>> suspended;
inline void WINAPI Dispatch(uint32_t size, const Key* request, Evidence evidence,
                            const Recipe* recipe, Reading* result) noexcept;

class Runtime : public std::enable_shared_from_this<Runtime> {
  enum class Job { LOAD, MERGE, REFRESH, RESUME_CONTRIBUTION };
  struct Work {
    std::shared_ptr<Runtime> owner;
    HMODULE module;
    Job job;
  };

  HMODULE module_;
  const Route route_;
  Binding binding_;
  SourceFolder resolve_;
  std::atomic<UpdateStop> stop_{UpdateStop::NONE};
  std::atomic_bool stop_contribution_{false};
  std::mutex mutex_;
  Game game_;
  catalog::Catalog catalog_;
  nlohmann::json contribution_binding_;
  std::vector<catalog::Event> pending_, writing_;
  std::shared_ptr<const View> view_;
  uint64_t data_version_ = 0, learned_revision_ = 0;
  bool ready_ = false, scheduled_ = false, checking_ = false;
  bool startup_check_seen_ = false, automatic_check_ = false, checked_ = false;
  Api active_api_ = Api::SOURCE;
  DWORD save_error_ = ERROR_SUCCESS;
  UpdateResult update_{UpdateState::CURRENT};

  Api SourceDevice() const noexcept {
    if (game_.source_api != Api::SOURCE) return game_.source_api;
    return device_api.load(std::memory_order_relaxed);
  }

  static void CALLBACK Run(PTP_CALLBACK_INSTANCE caller, void* raw) noexcept {
    std::unique_ptr<Work> work(static_cast<Work*>(raw));
    FreeLibraryWhenCallbackReturns(caller, work->module);
    auto& owner = *work->owner;
    try {
      switch (work->job) {
        case Job::LOAD: owner.Load(); break;
        case Job::MERGE: owner.Flush(); break;
        case Job::REFRESH: owner.Refresh(); break;
        case Job::RESUME_CONTRIBUTION: {
          const auto root = community::Root();
          if (root.is_absolute() && std::filesystem::is_regular_file(root / L"active.json")) {
            community::Store(root).Run([](std::string_view wire) { return community::Post(community::ENDPOINT, wire); },
                                       owner.stop_contribution_);
          }
          break;
        }
      }
    } catch (...) {
      if (work->job == Job::RESUME_CONTRIBUTION) return;
      // A failed update or cache operation cannot stop scene discovery.
      std::lock_guard lock(owner.mutex_);
      if (work->job == Job::LOAD && owner.stop_.load() == UpdateStop::NONE) program::Publish(nullptr);
      if (work->job == Job::REFRESH) {
        owner.checking_ = false;
        owner.checked_ = true;
        owner.update_.state = UpdateState::FAILED;
      } else {
        owner.scheduled_ = false;
        owner.save_error_ = ERROR_GEN_FAILURE;
      }
      owner.view_.reset();
    }
  }

  bool Submit(Job job) {
    auto work = std::make_unique<Work>(Work{shared_from_this(), nullptr, job});
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Run),
                            &work->module)) return false;
    auto* task = work.release();
    if (!TrySubmitThreadpoolCallback(Run, task, nullptr)) {
      work.reset(task);
      FreeLibrary(work->module);
      return false;
    }
    return true;
  }

  void Load() {
    auto game = IdentifyGame(module_, route_, resolve_);
    auto data = LoadSnapshot(game.paths, &Validate);
    catalog::Catalog book;
    book.Import(data.document, game.app, route_);
    catalog::Records learned;
    if (!game.learned.empty()) catalog::ReadRecords(game.learned, &learned);
    nlohmann::json contribution_binding;
    try {
      if (!game.learned.empty()) {
        const auto empty_games = nlohmann::json::array();
        const auto& games = (data.document.is_object() && data.document.contains("games") ? data.document.at("games") : empty_games);
        contribution_binding = history::Binding(game.learned, game.app, game.steam_app_id,
            game.store_build, games, data.version, game.source_bits);
        history::Observe(game.paths.cache.parent_path() / L"Contribution", game.learned, contribution_binding);
      }
    } catch (...) {
      // Contribution metadata never controls the original learning path.
    }
    auto previous = suspended.load();
    std::vector<catalog::Event> retry;
    if (previous && previous->file == game.learned && previous->session == game.session.id) {
      for (const auto& event : previous->events) {
        if (learned[event.key][event.recipe].Apply(event.evidence, game.session)) retry.push_back(event);
      }
    }
    book.Restore(std::move(learned));
    auto programs = program::Compile(data.document, book, route_);

    std::lock_guard lock(mutex_);
    if (stop_.load() != UpdateStop::NONE) return;
    game_ = std::move(game);
    contribution_binding_ = std::move(contribution_binding);
    catalog_ = std::move(book);
    data_version_ = data.version;
    view_.reset();
    if (previous) suspended.compare_exchange_strong(previous, nullptr);
    pending_ = std::move(retry);
    if (!pending_.empty()) scheduled_ = Submit(Job::MERGE);
    ready_ = true;
    // Starting a game only resumes previously authorized batches; it never freezes fresh observations.
    if (!community::ENDPOINT.empty()) Submit(Job::RESUME_CONTRIBUTION);
    program::Publish(std::move(programs));
    BindHost(Dispatch);
    if (binding_) binding_(module_, true);
    if (checking_ && !(checking_ = Submit(Job::REFRESH))) {
      checked_ = true;
      update_.state = UpdateState::FAILED;
    }
  }

  void Refresh() {
    bool automatic;
    {
      std::lock_guard lock(mutex_);
      automatic = automatic_check_;
    }
    const auto result = CheckSnapshot(game_.paths, &Validate, stop_, automatic);
    {
      std::lock_guard lock(mutex_);
      if (result) {
        update_ = *result;
        checked_ = true;
      }
      checking_ = false;
      view_.reset();
    }
    if (automatic && result && result->state == UpdateState::UPDATED)
      update::PublishNotice(update::NoticeKind::DATABASE, std::to_string(result->version));
  }

  void Flush() {
    // Coalesce fields proved together. Only this worker touches the file.
    for (;;) {
      {
        std::lock_guard lock(mutex_);
        if (pending_.empty()) {
          scheduled_ = false;
          return;
        }
        writing_.swap(pending_);
      }
      DWORD error = ERROR_SUCCESS;
      try {
        error = catalog::Merge(game_.learned, game_.session, writing_, game_.app.build);
      } catch (...) {
        error = ERROR_WRITE_FAULT;
      }
      std::lock_guard lock(mutex_);
      if (!error || save_error_ != error) view_.reset();
      save_error_ = error;
      if (!error) ++learned_revision_;
      if (error) {
        pending_.insert(pending_.begin(), std::make_move_iterator(writing_.begin()), std::make_move_iterator(writing_.end()));
        writing_.clear();
        scheduled_ = false;
        return;
      }
      writing_.clear();
    }
  }

 public:
  Runtime(HMODULE module, Route route, Binding binding, SourceFolder resolve)
      : module_(module), route_(route), binding_(binding), resolve_(resolve) {}

  bool Start() { return Submit(Job::LOAD); }

  void Close() {
    stop_contribution_.store(true);
    stop_.store(UpdateStop::DETACH);
    std::lock_guard lock(mutex_);
    BindHost(nullptr);
    program::Publish(nullptr);
    if (binding_) binding_(module_, false);
    ready_ = false;
    if (!pending_.empty() || !writing_.empty()) {
      auto remaining = std::make_shared<Unwritten>(game_.learned, game_.session.id, writing_);
      remaining->events.insert(remaining->events.end(), pending_.begin(), pending_.end());
      suspended.store(std::move(remaining));
    }
    if (!scheduled_ && !pending_.empty()) scheduled_ = Submit(Job::MERGE);
  }

  void Check(bool automatic) {
    std::lock_guard lock(mutex_);
    if (automatic && std::exchange(startup_check_seen_, true)) return;
    if (checking_ && !ready_ && !automatic) automatic_check_ = false;
    if (checking_ || stop_.load() != UpdateStop::NONE) return;
    automatic_check_ = automatic;
    checking_ = !ready_ || Submit(Job::REFRESH);
    if (!checking_) {
      checked_ = true;
      update_.state = UpdateState::FAILED;
    }
    view_.reset();
  }

  void Handle(const Key& key, Evidence evidence, const Recipe* recipe, Reading* result) {
    if (!key.method || !key.layout) return;
    std::lock_guard lock(mutex_);
    if (!ready_) return;
    const auto api = key.api == Api::SOURCE ? SourceDevice() : key.api;
    const auto route = key.route == Route::PROCESS ? route_ : key.route;
    catalog::Locator locator{api, route, key.field, key.format, key.layout, key.method};
    if (!locator.Valid()) return;
    if (catalog_.NeedsEngine() && route_ != Route::CARRIER) {
      const auto id = engine::observed_engine_id.load(std::memory_order_relaxed);
      if (id != engine::Id::UNKNOWN) {
        catalog_.AssociateEngine(id == engine::Id::UNREAL ? "Unreal Engine" : engine::Name(id));
        view_.reset();
      }
    }
    if (api != active_api_) {
      active_api_ = api;
      view_.reset();
    }
    if (evidence == Evidence::LOOKUP) {
      if (result) {
        bool activated = false;
        *result = catalog_.Find(locator, &activated);
        if (activated) view_.reset();
      }
      return;
    }
    if (!recipe) return;
    catalog::Event event{std::move(locator), *recipe, evidence};
    view_.reset();
    if (catalog_.Record(event, game_.session) && !game_.learned.empty()) {
      pending_.push_back(std::move(event));
      if (!scheduled_) scheduled_ = Submit(Job::MERGE);
    }
  }

  std::shared_ptr<const View> Describe() {
    std::lock_guard lock(mutex_);
    const auto api = active_api_ == Api::SOURCE ? SourceDevice() : active_api_;
    const auto name = catalog::API_NAMES.at(static_cast<size_t>(api));
    if (view_ && view_->api == name) return view_;
    auto result = std::make_shared<View>();
    result->game_id = catalog_.game_id;
    result->game_build = catalog_.game_build;
    result->game_name_en = catalog_.game_name_en;
    result->game_name_zh = catalog_.game_name_zh;
    result->api = name;
    result->route = catalog::ROUTE_NAMES.at(static_cast<size_t>(route_));
    result->data_version = data_version_;
    result->learned_revision = learned_revision_;
    result->learned_key = game_.learned.stem().string();
    auto& identity = result->public_identity;
    identity = nlohmann::json::object();
    if (!game_.app.executable.empty()) identity["executable"] = game_.app.executable;
    if (!game_.app.build.empty()) identity["exe_version"] = game_.app.build;
    if (!game_.steam_app_id.empty()) {
      identity["platform"] = "steam";
      identity["app_id"] = game_.steam_app_id;
    }
    if (!game_.store_build.empty()) identity["store_build"] = game_.store_build;
    if (!result->api.empty()) identity["source_api"] = result->api;
    if (!result->route.empty()) identity["source_route"] = result->route;
    if (game_.source_bits) identity["source_bits"] = game_.source_bits;
    if (route_ == Route::CARRIER) identity["carrier_bits"] = 8u * sizeof(void*);
    identity["nexus_version"] = NR_NEXUS_VERSION;
    if (data_version_) identity["catalog_revision"] = data_version_;
    if (contribution_binding_.is_object() && contribution_binding_.at("game_id").is_string()) {
      result->contribution_game_id = contribution_binding_.at("game_id").get<std::string>();
      identity["matched_by"] = contribution_binding_.at("identity").at("matched_by");
    } else {
      identity["matched_by"] = "unmapped";
    }
    result->pending_version = update_.version > data_version_ ? update_.version : 0;
    result->save_error = save_error_;
    result->update_failed = update_.state == UpdateState::REJECTED || update_.state == UpdateState::FAILED;
    result->update_checking = checking_;
    result->update_checked = checked_;
    for (const auto& [key, entry] : catalog_.entries) {
      if (!entry.active || key.api != api) continue;
      const auto& selected = entry.selection;
      const auto& field = selected.result;
      result->fields.push_back({catalog::FIELD_NAMES.at(static_cast<size_t>(key.field)), key.method,
                                catalog::STATE_NAMES.at(static_cast<size_t>(field.state)),
                                catalog::SOURCE_NAMES.at(static_cast<size_t>(field.source)), field.score,
                                selected.en, selected.zh, selected.missing,
                                catalog::ROUTE_NAMES.at(static_cast<size_t>(key.route)), catalog::Hex(key.layout)});
    }
    view_ = std::move(result);
    return view_;
  }

  nlohmann::json Export() {
    catalog::Catalog copy;
    std::filesystem::path file;
    Api api;
    {
      std::lock_guard lock(mutex_);
      api = active_api_;
      file = game_.learned;
      copy.game_id = catalog_.game_id;
      copy.game_build = catalog_.game_build;
      copy.engine = catalog_.engine;
      for (const auto& [key, entry] : catalog_.entries) {
        if (entry.active && key.api == api && !entry.learned.empty()) copy.entries.emplace(key, entry);
      }
    }
    // The report worker snapshots the committed IDs, including a companion's
    // corrections. Never add a new field or recipe to the active selection.
    catalog::Records saved;
    if (copy.entries.empty() || file.empty() || !catalog::ReadRecords(file, &saved)) return nlohmann::json::array();
    for (auto& [key, entry] : copy.entries) {
      auto& committed = saved[key];
      std::erase_if(committed, [&](const auto& row) {
        const auto local_recipe = entry.learned.find(row.first);
        // Do not revive a proof while this host is saving its correction.
        return local_recipe == entry.learned.end() || row.second.contradictions < local_recipe->second.contradictions;
      });
      entry.learned = std::move(committed);
    }
    // JSON encoding and proposal IDs must never serialize a producer lookup.
    return catalog::Proposals(copy, api, route_);
  }

  nlohmann::json Contribution(std::string_view key, std::string_view api_name, std::string_view route_name) {
    catalog::Catalog copy;
    std::filesystem::path path;
    nlohmann::json binding;
    Api api;
    {
      std::lock_guard lock(mutex_);
      if (!ready_ || key.empty() || game_.learned.stem().string() != key ||
          route_name != catalog::ROUTE_NAMES.at(static_cast<size_t>(route_))) return nlohmann::json::array();
      const auto found = std::ranges::find(catalog::API_NAMES, api_name);
      if (found == catalog::API_NAMES.end() || found == catalog::API_NAMES.begin()) return nlohmann::json::array();
      api = static_cast<Api>(std::distance(catalog::API_NAMES.begin(), found));
      binding = contribution_binding_;
      if (!binding.is_object() || !binding.at("game_id").is_string()) return nlohmann::json::array();
      copy.game_id = binding.at("game_id").get<std::string>();
      copy.game_build = game_.app.build;
      if (binding.at("engine").is_string()) copy.engine = binding.at("engine").get<std::string>();
      path = game_.learned;
    }
    catalog::Records saved;
    try {
      binding = history::Register(path.parent_path().parent_path() / L"Contribution", binding);
      if (history::ReadBoundRecords(path, binding, &saved) != history::Result::ASSOCIATED) return nlohmann::json::array();
    } catch (...) {
      // An unavailable history sidecar does not invalidate the independently observed compatibility facts.
      return nlohmann::json::array();
    }
    copy.Restore(std::move(saved));
    // History need not have been active again in this run. Only committed,
    // exactly scoped readings are considered, never the private session IDs.
    return catalog::Proposals(copy, api, route_, 0, false);
  }

  std::filesystem::path Directory() {
    std::lock_guard lock(mutex_);
    if (game_.paths.cache.empty()) return {};
    return game_.paths.cache.parent_path() / L"Reports";
  }
};

inline void WINAPI Dispatch(uint32_t size, const Key* request, Evidence evidence,
                            const Recipe* recipe, Reading* result) noexcept {
  if (size != sizeof(Reading) || !request) return;
  try {
    if (const auto runtime = current.load(std::memory_order_acquire)) runtime->Handle(*request, evidence, recipe, result);
  } catch (...) {
    // Lookup is optional. The caller still has its regular discovery path.
  }
}

inline const ViewProvider provider{
    [] { const auto self = current.load(); return self ? *self->Describe() : View{}; },
    [] { const auto self = current.load(); return self ? self->Export() : nlohmann::json::array(); },
    [] { const auto self = current.load(); return self ? self->Directory() : std::filesystem::path{}; },
    [](bool automatic) noexcept {
      try {
        if (const auto self = current.load()) self->Check(automatic);
      } catch (...) {}
    },
    [] { const auto self = current.load(); return self ? self->Describe() : std::make_shared<const View>(); },
    [](std::string_view key, std::string_view api, std::string_view route) {
      const auto self = current.load();
      return self ? self->Contribution(key, api, route) : nlohmann::json::array();
    }};

inline void Start(HMODULE module, Route route, Binding binding = nullptr, SourceFolder resolve = nullptr) noexcept {
  try {
    if (current.load()) return;
    auto runtime = std::make_shared<Runtime>(module, route, binding, resolve);
    current.store(runtime);
    view_provider.store(&provider);
    if (route != Route::CARRIER) program::BeginLoad();
    if (runtime->Start()) {
      if (startup_update_pending.exchange(false, std::memory_order_acq_rel)) runtime->Check(true);
      return;
    }
  } catch (...) {}
  program::Publish(nullptr);
  view_provider.store(nullptr);
  current.store(nullptr);
}

inline void Stop() noexcept {
  view_provider.store(nullptr);
  try {
    if (auto runtime = current.exchange(nullptr)) runtime->Close();
  } catch (...) {}
  device_api.store(Api::SOURCE);
}

}  // namespace host
}  // namespace renodx::addons::dlss5::scene_feed::database
