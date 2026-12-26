/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <filesystem>
#include <fstream>
#include <cwctype>
#include <iomanip>
#include <sstream>
#include <string>

#include "driver_game_settings.hpp"
#include "temporal/dlss_mfg_live_rate.hpp"

namespace renodx::addons::dlss5::streamline_driver_takeover {

namespace drs = driver_game_settings;
enum class Phase : uint32_t { EMPTY, PREPARED, MANAGED, OBSERVED_OFF, DISABLED, CONFLICT, REFLEX_FAILED, RESTORED };
enum class Status { UNKNOWN, WAITING, READY, RESTART, SHARED, UNSUPPORTED_CAP, CONFLICT, FAILED, DISABLED, REFLEX_FAILED };
enum class Action { TICK, ENABLE, DISABLE, APPROVE_SHARED, EDIT_REFLEX, RELEASE };
struct Request {
  bool route_selected = false;
  bool active = false;
  // The actual writer can still own presentation after a route edit, or
  // temporarily deliver only base frames. It is distinct from the next selection.
  bool owns_output = false;
  bool reflex_refused = false;
  uint32_t startup_cap = UINT32_MAX;
  uint32_t explicit_reflex = 0;
  uint32_t configured_limiter = 0;
  Action action = Action::TICK;
  std::wstring approved_identity;
};
struct Journal {
  Phase phase = Phase::EMPTY;
  drs::FpsProfile original;
  std::wstring managed_identity;
  uint32_t migrated_fps = 0;
  uint32_t original_reflex_fps = 0;
  uint32_t original_limiter = 0;
  // Last confirmed restored profile value, until the startup cap catches up.
  uint32_t restored_cap = UINT32_MAX;
  // Time at which the restored profile was actually confirmed on disk.
  uint64_t restored_at = 0;
};
struct Result {
  Status status = Status::UNKNOWN;
  uint32_t migrated_fps = 0, driver_cap = UINT32_MAX;
  drs::Setting driver_setting;
  bool enabled = true;
  bool owned = false;
  bool manages_reflex = false;
  bool restart_required = false;
  bool restoring = false;
  bool restore_reflex_unavailable = false;
  int32_t error = 0;
  std::vector<std::wstring> applications;
  std::wstring profile_identity;
};

constexpr bool ValidReflexFps(uint32_t cap) noexcept { return cap >= 20 && cap <= 1000; }
constexpr uint32_t EffectiveReflexFps(uint32_t migrated, uint32_t explicit_limit) noexcept {
  if (!migrated) return explicit_limit;
  if (!explicit_limit) return migrated;
  return (std::min)(migrated, explicit_limit);
}

// This is the same interval selection used by the existing single Reflex
// Sleep owner. The saved DRS value is not treated as active until startup.
constexpr std::optional<uint32_t> RequestedReflexLimit(bool driver, uint32_t configured, bool managed,
                                                       uint32_t migrated, uint32_t initial, uint32_t saved) noexcept {
  const auto cap = managed ? EffectiveReflexFps(migrated, driver ? 0u : configured) : configured;
  return temporal_backend::dlss_mfg::ReflexLimit(driver && !managed, cap,
      (initial == UINT32_MAX ? 0u : initial),
      (saved == UINT32_MAX ? std::nullopt : std::optional(saved)));
}

constexpr uint32_t RestoredReflexFps(uint32_t migrated, uint32_t restored_cap) noexcept {
  if (!restored_cap) return 0;
  // Preserve the accepted migrated intent; where the restored cap is
  // representable by Reflex, also honour a newer, stricter inherited limit.
  return ValidReflexFps(restored_cap) ? EffectiveReflexFps(migrated, restored_cap) : migrated;
}

constexpr uint32_t ProfileCap(const drs::FpsProfile& profile) noexcept {
  return profile.status == 0 && profile.fps.status == 0 && profile.fps.value <= drs::kMaxFps
      ? profile.fps.value : UINT32_MAX;
}

constexpr bool ShouldReadProfile(const Journal& record, const Request& request) noexcept {
  return record.phase != Phase::EMPTY || record.restored_cap != UINT32_MAX
      || (request.route_selected && request.active) || request.action != Action::TICK;
}

constexpr uint64_t FileTimeTicks(FILETIME time) noexcept {
  return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

inline uint64_t CurrentTime() noexcept {
  FILETIME time{};
  GetSystemTimePreciseAsFileTime(&time);
  return FileTimeTicks(time);
}

inline uint64_t ProcessStartedAt() noexcept {
  FILETIME creation{}, exit{}, kernel{}, user{};
  return GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user) ? FileTimeTicks(creation) : 0;
}

inline std::filesystem::path JournalPath(const std::filesystem::path& base) {
  wchar_t path[2048]{};
  const auto len = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
  if (!len || len >= std::size(path) || !base.is_absolute()) return {};
  uint64_t hash = 14695981039346656037ull;
  for (auto c : std::wstring_view(path, len)) {
    hash ^= static_cast<uint16_t>(towlower(c));
    hash *= 1099511628211ull;
  }
  return base / (L"NR-Nexus-Streamline-Limiter-" + std::to_wstring(hash) + L".state");
}

// The journal is independent of packaged settings; it records local driver
// ownership even if the host's INI serializer rewrites unrelated settings.
inline bool Save(const std::filesystem::path& path, const Journal& state) {
  if (path.empty()) return false;
  std::wostringstream text;
  text << L"NRNexusLimiter/1 " << static_cast<uint32_t>(state.phase) << L' '
       << state.original.registered << L' ' << state.original.fps.status << L' '
       << state.original.fps.inherited << L' ' << state.original.fps.value << L' '
       << state.migrated_fps << L' ' << state.original_reflex_fps << L' ' << state.original_limiter << L' '
       << std::quoted(state.original.executable) << L' ' << std::quoted(state.original.name) << L' '
       << std::quoted(state.original.identity) << L' ' << std::quoted(state.managed_identity)
       << L' ' << state.restored_cap << L' ' << state.restored_at;
  const auto contents = text.str();
  const auto temp = path.native() + L".tmp-" + std::to_wstring(GetCurrentProcessId());
  const auto handle = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const auto bytes = static_cast<DWORD>(contents.size() * sizeof(wchar_t));
  const bool complete = WriteFile(handle, contents.data(), bytes, &written, nullptr) && written == bytes && FlushFileBuffers(handle);
  CloseHandle(handle);
  const bool installed = complete && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  if (!installed) DeleteFileW(temp.c_str());
  return installed;
}

inline std::optional<Journal> Load(const std::filesystem::path& path) {
  if (path.empty()) return {};
  std::error_code error;
  if (!std::filesystem::exists(path, error)) return error ? std::nullopt : std::optional<Journal>{Journal{}};
  const auto bytes = std::filesystem::file_size(path, error);
  if (error || bytes % sizeof(wchar_t) != 0 || bytes > 1024 * 1024) return {};
  std::wstring buffer(static_cast<size_t>(bytes / sizeof(wchar_t)), L'\0');
  std::ifstream input(path, std::ios::binary);
  if (!input.read(reinterpret_cast<char*>(buffer.data()), bytes)) return {};
  std::wistringstream text(buffer);
  std::wstring version;
  uint32_t phase = 0;
  Journal record;
  if (!(text >> version >> phase >> record.original.registered >> record.original.fps.status
        >> record.original.fps.inherited >> record.original.fps.value >> record.migrated_fps
        >> record.original_reflex_fps >> record.original_limiter
        >> std::quoted(record.original.executable) >> std::quoted(record.original.name)
        >> std::quoted(record.original.identity) >> std::quoted(record.managed_identity))
      || version != L"NRNexusLimiter/1" || phase > static_cast<uint32_t>(Phase::RESTORED)
      || record.original.fps.value > drs::kMaxFps
      || (record.migrated_fps && !ValidReflexFps(record.migrated_fps))) return {};
  // Version 1 records created before the restore transition have no final field.
  text >> std::ws;
  if (!text.eof()) {
    if (!(text >> record.restored_cap)
        || (record.restored_cap != UINT32_MAX && record.restored_cap > drs::kMaxFps)) return {};
    text >> std::ws;
    if (!text.eof()) {
      if (!(text >> record.restored_at)) return {};
      text >> std::ws;
      if (!text.eof()) return {};
    }
    // Older pending records have no confirmation timestamp. Their last saved
    // journal still establishes that the recorded cap predates a new process.
    if (record.restored_cap != UINT32_MAX && !record.restored_at) {
      WIN32_FILE_ATTRIBUTE_DATA attributes{};
      if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes))
        record.restored_at = FileTimeTicks(attributes.ftLastWriteTime);
    }
  }
  record.phase = static_cast<Phase>(phase);
  record.original.status = 0;
  return record;
}

inline bool ManagedOff(const Journal& journal, const drs::FpsProfile& current) {
  if (current.status != 0 || !current.registered || current.fps.status != 0 || current.fps.inherited
      || current.fps.value || _wcsicmp(journal.original.executable.c_str(), current.executable.c_str()) != 0) return false;
  if (!journal.managed_identity.empty()) return journal.managed_identity == current.identity;
  // Recover a crash between a successful driver save and the journal update.
  if (journal.original.registered) return journal.original.identity == current.identity;
  return current.game_only && _wcsicmp(current.name.c_str(), current.executable.c_str()) == 0;
}

template<class Store, class Writer>
Result Step(Journal record, const drs::FpsProfile& current, Request request, Store store, Writer write) {
  const uint32_t actual = ProfileCap(current);
  const bool owns_output = request.owns_output || request.active;
  const auto response = [&](Status status, int error = 0, const drs::FpsProfile* readback = nullptr) {
    const auto& observed = readback ? *readback : current;
    const auto confirmed_cap = ProfileCap(observed);
    const bool owned = record.phase == Phase::MANAGED || record.phase == Phase::PREPARED;
    const bool current_route = request.route_selected || owns_output;
    const auto restored_cap = confirmed_cap == UINT32_MAX ? record.restored_cap : confirmed_cap;
    const bool restoring = record.restored_cap != UINT32_MAX
        && (request.startup_cap == UINT32_MAX || restored_cap != request.startup_cap);
    const auto transition_cap = restoring ? RestoredReflexFps(record.migrated_fps, restored_cap) : 0u;
    const bool transition = restoring && owns_output && transition_cap != 0;
    return Result{.status = status, .migrated_fps = transition ? transition_cap : owned && current_route ? record.migrated_fps : 0u,
                  .driver_cap = confirmed_cap, .driver_setting = observed.fps, .enabled = record.phase != Phase::DISABLED,
                  .owned = owned,
                  .manages_reflex = transition || (current_route && (record.phase == Phase::MANAGED || record.phase == Phase::OBSERVED_OFF)),
                  .restart_required = restoring || (confirmed_cap != UINT32_MAX && request.startup_cap != UINT32_MAX && confirmed_cap != request.startup_cap),
                  .restoring = restoring,
                  .restore_reflex_unavailable = restoring && restored_cap != 0
                      && (!transition || request.reflex_refused || transition_cap > restored_cap),
                  .error = error, .applications = observed.applications, .profile_identity = observed.identity};
  };
  const auto fail = [&](int code = -1) { return response(Status::FAILED, code); };
  if (request.action == Action::RELEASE) {
    // A later write of the exact same Off value is indistinguishable from our
    // receipt. A player can explicitly relinquish ownership without restoring.
    record.phase = Phase::DISABLED;
    record.migrated_fps = 0;
    record.restored_cap = UINT32_MAX;
    record.restored_at = 0;
    return store(record) ? response(Status::DISABLED) : fail();
  }
  const bool retry = request.action == Action::ENABLE || request.action == Action::APPROVE_SHARED;
  if (record.restored_cap != UINT32_MAX) {
    if (actual == UINT32_MAX) return fail(current.status ? current.status : current.fps.status);
    bool changed = false;
    if (actual != record.restored_cap || (record.phase == Phase::RESTORED && record.managed_identity != current.identity)) {
      // A subsequently edited profile remains the player's setting. Retain
      // only the interim cap and notice; never overwrite the new profile.
      if (record.phase == Phase::RESTORED) record.phase = Phase::CONFLICT;
      record.restored_cap = actual;
      record.restored_at = CurrentTime();
      record.migrated_fps = RestoredReflexFps(record.migrated_fps, actual);
      changed = true;
    }
    if (request.startup_cap != UINT32_MAX && actual == request.startup_cap) {
      record.restored_cap = UINT32_MAX;
      record.restored_at = 0;
      record.migrated_fps = 0;
      if (record.phase == Phase::RESTORED) record.phase = Phase::EMPTY;
      changed = true;
    }
    if (changed && !store(record)) return fail();
    if (record.phase == Phase::RESTORED && !retry && request.action != Action::DISABLE
        && (!request.route_selected || !request.active)) {
      return response(Status::WAITING);
    }
  }
  const bool same_owner = ManagedOff(record, current);
  const bool pending = record.phase == Phase::PREPARED;
  if (record.phase == Phase::MANAGED || pending) {
    if (current.status != 0 || actual == UINT32_MAX) return fail(current.status ? current.status : current.fps.status);
    if (!same_owner) {
      // A prepared record may have been saved but not yet applied. Only an
      // explicit retry is allowed to repeat a failed transaction.
      if (!(pending && drs::SameFpsProfile(record.original, current) && current.fps == record.original.fps)) {
        record.phase = Phase::CONFLICT;
        if (!store(record)) return fail();
        return response(Status::CONFLICT);
      }
      if (!retry && request.action != Action::DISABLE && request.route_selected) return fail();
      record.phase = Phase::EMPTY;
      record.migrated_fps = 0;
      if (!store(record)) return fail();
    } else if (pending) {
      record.phase = Phase::MANAGED;
      record.managed_identity = current.identity;
      if (!store(record)) return fail();
    }
    const bool refusal = request.reflex_refused && request.route_selected && record.migrated_fps != 0
        && request.startup_cap == 0;
    if (same_owner && (!request.route_selected || request.action == Action::DISABLE || refusal)) {
      const bool explicitly_disabled = request.action == Action::DISABLE;
      const std::optional<uint32_t> original = record.original.fps.inherited ? std::nullopt : std::optional(record.original.fps.value);
      auto receipt = write(current, original);
      if (receipt.status != 0) return fail(receipt.status);
      const auto restored_cap = ProfileCap(receipt.current);
      const bool pending_restart = restored_cap != UINT32_MAX && restored_cap != request.startup_cap;
      record.phase = explicitly_disabled ? Phase::DISABLED : refusal ? Phase::REFLEX_FAILED
          : pending_restart ? Phase::RESTORED : Phase::EMPTY;
      record.restored_cap = pending_restart ? restored_cap : UINT32_MAX;
      record.restored_at = pending_restart ? CurrentTime() : 0;
      record.migrated_fps = pending_restart ? RestoredReflexFps(record.migrated_fps, restored_cap) : 0u;
      if (!store(record)) return fail();
      return response(refusal ? Status::REFLEX_FAILED : explicitly_disabled ? Status::DISABLED : Status::WAITING,
                      0, &receipt.current);
    }
    if (same_owner) {
      if (request.action == Action::EDIT_REFLEX) {
        record.migrated_fps = 0;
        if (!store(record)) return fail();
      }
      return response(request.startup_cap == 0 ? Status::READY : Status::RESTART);
    }
  }
  if (request.action == Action::DISABLE) {
    record.phase = Phase::DISABLED;
    if (record.restored_cap == UINT32_MAX) record.migrated_fps = 0;
    return store(record) ? response(Status::DISABLED) : fail();
  }
  if (record.phase == Phase::DISABLED && !retry) return response(Status::DISABLED);
  if (record.phase == Phase::CONFLICT && !retry) return response(Status::CONFLICT);
  if (record.phase == Phase::REFLEX_FAILED && !retry) return response(Status::REFLEX_FAILED);
  if (!request.route_selected) {
    if (record.phase == Phase::OBSERVED_OFF) {
      record.phase = Phase::EMPTY;
      if (!store(record)) return fail();
    }
    return response(Status::WAITING);
  }
  if (!request.active || request.startup_cap == UINT32_MAX) {
    if (retry && record.phase != Phase::EMPTY) {
      record.phase = record.restored_cap != UINT32_MAX ? Phase::RESTORED : Phase::EMPTY;
      if (!store(record)) return fail();
    }
    return response(Status::WAITING);
  }
  if (current.status != 0 || actual == UINT32_MAX) return fail(current.status ? current.status : current.fps.status);
  if (record.phase == Phase::OBSERVED_OFF && !retry && actual != 0) {
    record.phase = Phase::CONFLICT;
    if (!store(record)) return fail();
    return response(Status::CONFLICT);
  }
  if (actual == 0) {
    if (record.phase != Phase::OBSERVED_OFF) {
      record = {.phase = Phase::OBSERVED_OFF, .original = current};
      if (!store(record)) return fail();
    }
    return response(request.startup_cap == 0 ? Status::READY : Status::RESTART);
  }
  if (!current.game_only && (request.action != Action::APPROVE_SHARED || request.approved_identity != current.identity))
    return response(Status::SHARED);
  if (!ValidReflexFps(actual) || request.reflex_refused) return response(Status::UNSUPPORTED_CAP);
  record = {.phase = Phase::PREPARED, .original = current, .migrated_fps = actual,
            .original_reflex_fps = request.explicit_reflex, .original_limiter = request.configured_limiter};
  if (!store(record)) return fail();
  auto receipt = write(current, 0u);
  if (receipt.status != 0) return fail(receipt.status);
  record.phase = Phase::MANAGED;
  record.managed_identity = receipt.current.identity;
  if (!store(record)) return fail();
  auto result = response(request.startup_cap == 0 ? Status::READY : Status::RESTART);
  result.driver_cap = 0;
  result.driver_setting = receipt.current.fps;
  result.restart_required = request.startup_cap != UINT32_MAX && request.startup_cap != 0;
  return result;
}

// In a process that never opens Streamline, its output-setup snapshot will
// remain unknown. Only a receipt confirmed before this process started, still
// matching the actual DRS profile, can establish that a restart occurred.
// A later read of a new/changed value is not a startup measurement.
inline bool PriorRestoreConfirmed(const Journal& record, const drs::FpsProfile& current, uint64_t process_started) {
  return record.restored_cap != UINT32_MAX && record.restored_at != 0
      && process_started > record.restored_at && ProfileCap(current) == record.restored_cap
      && _wcsicmp(record.original.executable.c_str(), current.executable.c_str()) == 0
      && (record.phase != Phase::RESTORED || record.managed_identity == current.identity);
}

template<class Reader, class Writer>
Result Update(const std::filesystem::path& path, Request request, Reader read, Writer write) {
  const auto record = Load(path);
  if (!record) return {.status = Status::FAILED, .error = -1};
  if (!ShouldReadProfile(*record, request)) return {.status = Status::WAITING};
  const auto current = read();
  if (request.startup_cap == UINT32_MAX && !request.owns_output && !request.active
      && PriorRestoreConfirmed(*record, current, ProcessStartedAt())) {
    request.startup_cap = record->restored_cap;
  }
  return Step(*record, current, request, [&](const Journal& journal) { return Save(path, journal); }, write);
}

inline Result Update(const std::filesystem::path& path, Request request) {
  // The carrier executable can represent many games. Its profile and the
  // source's independent cap are not a single game's migration journal.
  if (bridge::IsCarrierProcess()) return {.status = Status::DISABLED, .enabled = false};
  return Update(path, std::move(request), drs::ReadFpsProfile, drs::WriteFpsProfile);
}
}  // namespace renodx::addons::dlss5::streamline_driver_takeover
