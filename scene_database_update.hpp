/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "brand.h"
#include "http_winhttp.hpp"
#include "preset_store.hpp"
#include "profile_store.hpp"
#include "update_release.hpp"
#include "version.h"

namespace renodx::addons::dlss5::scene_feed::database {

struct Locations {
  std::filesystem::path installed;
  std::filesystem::path cache;
};

inline Locations DatabasePaths(const std::filesystem::path& addon_directory,
                               const std::filesystem::path& cache_root = {}) {
  Locations paths;
  if (addon_directory.is_absolute()) {
    paths.installed = addon_directory / L"NR-Nexus" / L"Database" / L"scene-feed.json";
  }
  if (cache_root.empty()) {
    std::filesystem::path profiles_path;
    if (profiles::ProfileRoot(profiles_path)) {
      paths.cache = profiles_path.parent_path() / L"Database" / L"scene-feed.json";
    }
  } else if (cache_root.is_absolute()) {
    paths.cache = cache_root / L"scene-feed.json";
  }
  return paths;
}

// Pure v1 schema and semantic validation, also used when rechecking the cache
// before publication. It must not call the updater or perform external I/O.
using ValidateSnapshot = bool (*)(const nlohmann::json&);
using UpdateStop = update::internal::StopReason;

// Writers keep the lock file in place. Closing the handle, including at
// process exit, releases ownership without racing another client's open.
inline DWORD AcquireFileLock(const std::filesystem::path& path, presets::internal::Handle& lock,
                             const std::atomic<UpdateStop>* stop = nullptr) noexcept {
  if (lock.value != INVALID_HANDLE_VALUE || !path.is_absolute()) return ERROR_INVALID_PARAMETER;
  using update::internal::TransferClock;
  const auto until = TransferClock::now() + std::chrono::seconds(1);
  for (;;) {
    if (stop && update::internal::IsStopping(*stop)) return ERROR_CANCELLED;
    lock.value = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (lock.value != INVALID_HANDLE_VALUE) return ERROR_SUCCESS;
    const auto code = GetLastError();
    if (code != ERROR_SHARING_VIOLATION || TransferClock::now() >= until) return code;
    Sleep(20);
  }
}

struct LocalSnapshot {
  nlohmann::json document;
  uint64_t version = 0;
  bool cached = false;
};

enum class UpdateState { CURRENT, UPDATED, REJECTED, FAILED, CANCELLED };
struct UpdateResult {
  UpdateState state = UpdateState::FAILED;
  uint64_t version = 0;
  update::Failure error;
};

namespace internal {

inline constexpr size_t MAX_SNAPSHOT_BYTES = 16 * 1024 * 1024;
using Json = nlohmann::json;

inline LocalSnapshot DecodeSnapshot(std::string_view text, ValidateSnapshot validate, bool* future_schema = nullptr) {
  if (!validate || text.empty() || text.size() > MAX_SNAPSHOT_BYTES || text.starts_with("\xef\xbb\xbf")
      || text.find('\0') != text.npos) return {};
  try {
    // Like the preset parser, reject duplicate members before the DOM can
    // collapse them. The manager and the add-on must see the same object.
    std::vector<std::set<std::string>> keys;
    const auto inspect = [&](int depth, Json::parse_event_t event, Json& value) {
      if (depth >= 64) throw std::invalid_argument("Snapshot nesting limit");
      if (event == Json::parse_event_t::object_start) {
        keys.emplace_back();
      } else if (event == Json::parse_event_t::key) {
        if (!keys.back().insert(value.get_ref<const std::string&>()).second) {
          throw std::invalid_argument("Duplicate snapshot key");
        }
      } else if (event == Json::parse_event_t::object_end) {
        keys.pop_back();
      }
      return true;
    };
    auto doc = Json::parse(text, inspect, false);
    if (!doc.is_object() || !doc.at("schema_version").is_number_unsigned()
        || !doc.at("data_version").is_number_unsigned()) return {};
    const auto schema = doc.at("schema_version").get<uint64_t>();
    const auto version = doc.at("data_version").get<uint64_t>();
    if (schema > 1 && version && future_schema) *future_schema = true;
    if (schema != 1 || version == 0 || version > UINT32_MAX || !validate(doc)) return {};
    return {.document = std::move(doc), .version = version};
  } catch (const std::exception&) {
    return {};
  }
}

// Compare complete validated snapshots. A larger data version alone cannot
// authorize deleting a report, reusing a revision, or losing a withdrawal.
inline bool Preserves(const LocalSnapshot& next, const LocalSnapshot& prior) {
  if (!prior.version) return true;
  // The catalog publisher compares canonical JSON. Numeric equality alone
  // would silently accept a report changing 1 to 1.0 or a rounded integer.
  const auto unchanged = [](const Json& a, const Json& b) { return a.dump() == b.dump(); };
  if (next.version <= prior.version) return next.version == prior.version && unchanged(next.document, prior.document);
  if (prior.document.contains("notices") && !next.document.contains("notices")) return false;
  const auto index = [&](const char* array, const char* id) {
    std::map<std::string_view, const Json*> entries;
    for (const auto& entry : next.document.at(array)) {
      entries.emplace(entry.at(id).get_ref<const std::string&>(), &entry);
    }
    return entries;
  };
  const auto reports = index("reports", "report_id");
  for (const auto& entry : prior.document.at("reports")) {
    const auto found = reports.find(entry.at("report_id").get_ref<const std::string&>());
    if (found == reports.end() || !unchanged(*found->second, entry)) return false;
  }
  using Revision = std::pair<std::string_view, uint32_t>;
  const auto revision = [](const Json& entry) -> Revision {
    return {entry.at("rule_id").get_ref<const std::string&>(), entry.at("revision").get<uint32_t>()};
  };
  std::map<Revision, const Json*> revoked;
  for (const auto& entry : next.document.at("revocations")) {
    revoked.emplace(revision(entry), &entry);
  }
  for (const auto& entry : prior.document.at("revocations")) {
    const auto found = revoked.find(revision(entry));
    if (found == revoked.end() || *found->second != entry) return false;
  }
  const auto rules = index("rules", "rule_id");
  for (const auto& entry : prior.document.at("rules")) {
    const auto key = revision(entry);
    const auto found = rules.find(key.first);
    if (found == rules.end()) {
      // Clients can skip releases. Withdrawing a later revision also
      // withdraws every earlier revision of the same rule.
      const auto withdrawal = revoked.lower_bound(key);
      if (withdrawal == revoked.end() || withdrawal->first.first != key.first) return false;
    } else if (!unchanged(*found->second, entry)) {
      const auto& old = entry.at("history");
      const auto& history = found->second->at("history");
      if (revision(*found->second).second <= key.second || history.size() <= old.size()
          || !std::equal(old.begin(), old.end(), history.begin())) return false;
      const auto& change = history.at(old.size());
      if (change.contains("digest") && change.at("digest") != profiles::internal::ManifestDigest(entry.dump() + "\n")) {
        return false;
      }
    }
  }
  return true;
}

struct DiskFile {
  std::string bytes;
  DWORD error = ERROR_SUCCESS;
};

inline DiskFile ReadDisk(const std::filesystem::path& path, size_t maximum) {
  if (path.empty()) return {};
  presets::internal::Handle file;
  for (int attempt = 0;; ++attempt) {
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file.value != INVALID_HANDLE_VALUE) break;
    const auto code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return {};
    // A writer's exclusive handle survives the rename until CloseHandle.
    if (code != ERROR_SHARING_VIOLATION || attempt == 3) return {.error = code};
    Sleep(5);
  }
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(file.value, &size)) return {.error = GetLastError()};
  if (size.QuadPart <= 0 || size.QuadPart > static_cast<LONGLONG>(maximum)) return {};
  std::string text(static_cast<size_t>(size.QuadPart), '\0');
  DWORD count = 0;
  if (!ReadFile(file.value, text.data(), static_cast<DWORD>(text.size()), &count, nullptr)) return {.error = GetLastError()};
  if (count != text.size()) return {.error = ERROR_HANDLE_EOF};
  return {.bytes = std::move(text)};
}

struct Copies {
  LocalSnapshot installed;
  LocalSnapshot cache;
  std::string digest;
  DWORD error = ERROR_SUCCESS;
  bool future_schema = false;

  LocalSnapshot* Current() {
    auto* newer = (cache.version >= installed.version ? &cache : &installed);
    const auto& older = (newer == &cache ? installed : cache);
    return newer->version && Preserves(*newer, older) ? newer : nullptr;
  }
};

inline Copies ReadCopies(const Locations& paths, ValidateSnapshot validate) {
  Copies files;
  {
    auto package = ReadDisk(paths.installed, MAX_SNAPSHOT_BYTES);
    files.installed = DecodeSnapshot(package.bytes, validate, &files.future_schema);
    files.error = package.error;
  }
  auto cache = ReadDisk(paths.cache, MAX_SNAPSHOT_BYTES);
  files.cache = DecodeSnapshot(cache.bytes, validate, &files.future_schema);
  if (files.cache.version) {
    files.cache.cached = true;
    files.digest = profiles::internal::ManifestDigest(cache.bytes);
  }
  if (cache.error) {
    files.error = cache.error;
  }
  return files;
}

inline bool ValidTag(std::wstring_view tag) {
  if (tag.starts_with(L"W/")) {
    tag.remove_prefix(2);
  }
  return tag.size() >= 3 && tag.size() <= 256 && tag.front() == L'"' && tag.back() == L'"'
      && std::ranges::all_of(tag.substr(1, tag.size() - 2), [](wchar_t c) {
           return c >= L'!' && c <= L'~' && c != L'"';
         });
}

inline DWORD PublishFile(const std::filesystem::path& path, std::string_view bytes, const std::atomic<UpdateStop>& stop) {
  // The cache lock serializes both writers. CREATE_NEW and handle-based
  // rename keep cleanup and publication scoped to this exact temporary file.
  presets::internal::TemporaryFile temporary;
  const auto name = path.native() + L"." + std::to_wstring(GetCurrentProcessId()) + L"."
      + std::to_wstring(GetTickCount64()) + L".tmp";
  temporary.file.value = CreateFileW(name.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (temporary.file.value == INVALID_HANDLE_VALUE) return GetLastError();
  DWORD written = 0;
  if (!WriteFile(temporary.file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)) return GetLastError();
  if (written != bytes.size()) return ERROR_WRITE_FAULT;
  if (!FlushFileBuffers(temporary.file.value)) return GetLastError();
  const auto& destination = path.native();
  const auto length = sizeof(FILE_RENAME_INFO) + destination.size() * sizeof(wchar_t);
  std::vector<uint64_t> storage((length + sizeof(uint64_t) - 1) / sizeof(uint64_t));
  auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
  rename->ReplaceIfExists = TRUE;
  rename->FileNameLength = static_cast<DWORD>(destination.size() * sizeof(wchar_t));
  std::memcpy(rename->FileName, destination.data(), rename->FileNameLength);
  if (update::internal::IsStopping(stop)) return ERROR_CANCELLED;
  if (!SetFileInformationByHandle(temporary.file.value, FileRenameInfo, rename, static_cast<DWORD>(length))) return GetLastError();
  temporary.published = true;
  return ERROR_SUCCESS;
}

}  // namespace internal

inline LocalSnapshot LoadSnapshot(const Locations& paths, ValidateSnapshot validate) noexcept {
  try {
    auto files = internal::ReadCopies(paths, validate);
    if (auto* current = files.Current()) return std::move(*current);
  } catch (const std::exception&) {
    return {};
  }
  return {};
}

namespace internal {

// The only substitute origin is 127.0.0.1 with an explicit test port. The
// release API has a separate host policy; do not widen it for raw snapshots.
inline UpdateResult Refresh(const Locations& paths, ValidateSnapshot validate, const std::atomic<UpdateStop>& stop,
                            INTERNET_PORT loopback_port) noexcept {
  using update::Error;
  using update::internal::IsStopping;
  using update::internal::TransferClock;
  uint64_t version = 0;
  const auto fail = [&](Error error, DWORD code = 0, DWORD status = 0) -> UpdateResult {
    return {.state = (error == Error::CANCELLED ? UpdateState::CANCELLED : UpdateState::FAILED),
            .version = version, .error = {.code = error, .os_code = code, .http_status = status}};
  };
  try {
    if (IsStopping(stop)) return fail(Error::CANCELLED);
    if (!paths.cache.is_absolute() || !validate) return fail(Error::DIRECTORY_UNAVAILABLE);
    const auto directory = paths.cache.parent_path();
    const auto stamp_path = directory / L"scene-feed.etag";
    auto before = ReadCopies(paths, validate);
    std::wstring tag;
    if (const auto* active = before.Current()) {
      version = active->version;
      if (active->cached && !before.digest.empty()) {
        const auto stamp = ReadDisk(stamp_path, 512).bytes;
        const auto prefix = std::to_string(version) + "\n" + before.digest + "\n";
        if (stamp.starts_with(prefix)) {
          const auto suffix = std::string_view(stamp).substr(prefix.size());
          tag.assign(suffix.begin(), suffix.end());
          if (!ValidTag(tag)) tag.clear();
        }
      }
    }
    if (before.error) return fail(Error::FILE_IO, before.error);
    if (before.future_schema) return {.state = UpdateState::REJECTED, .version = version};
    if (IsStopping(stop)) return fail(Error::CANCELLED);
    std::string bytes;
    {
      const auto deadline = TransferClock::now() + update::internal::TransferTimeouts{}.check;
      const bool loopback = loopback_port != 0;
      update::internal::Response response;
      DWORD error = 0;
      response.session = http::OpenSession(L"" NR_NEXUS_NAME L"/" NR_NEXUS_VERSION, loopback, &error);
      if (!response.session) return fail(Error::NETWORK, error);
      if (!WinHttpSetTimeouts(response.session.get(), 5'000, 10'000, 15'000, 15'000)) return fail(Error::NETWORK, GetLastError());
      response.connection.reset(WinHttpConnect(response.session.get(), loopback ? L"127.0.0.1" : L"raw.githubusercontent.com",
                                                loopback ? loopback_port : INTERNET_DEFAULT_HTTPS_PORT, 0));
      if (!response.connection) return fail(Error::NETWORK, GetLastError());
      response.request.reset(WinHttpOpenRequest(response.connection.get(), L"GET",
          L"/williamstosh/NR-Nexus-Database/main/dist/scene-feed.json", nullptr, WINHTTP_NO_REFERER,
          WINHTTP_DEFAULT_ACCEPT_TYPES, loopback ? 0 : WINHTTP_FLAG_SECURE));
      std::wstring headers = L"Accept: application/json\r\n";
      if (!tag.empty()) {
        headers += L"If-None-Match: " + tag + L"\r\n";
      }
      if (IsStopping(stop)) return fail(Error::CANCELLED);
      if (!response.request || !http::DisableAmbientFeatures(response.request.get())
          || !WinHttpSendRequest(response.request.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
          || !WinHttpReceiveResponse(response.request.get(), nullptr)
          || !http::QueryStatus(response.request.get(), &response.status)) return fail(Error::NETWORK, GetLastError());
      if (IsStopping(stop)) return fail(Error::CANCELLED);
      if (response.status == 304 && !tag.empty()) {
        // The response describes the previous request, not necessarily the
        // file left by another client while the network call was in flight.
        auto local = ReadCopies(paths, validate);
        if (local.error) return fail(Error::FILE_IO, local.error);
        const auto* current = local.Current();
        if (!current || local.future_schema || !Preserves(*current, before.cache)) {
          return {.state = UpdateState::REJECTED, .version = current ? current->version : 0};
        }
        return {.state = UpdateState::CURRENT, .version = current->version};
      }
      if (response.status != 200) return fail(Error::HTTP_STATUS, 0, response.status);
      const auto length = response.Header(WINHTTP_QUERY_CONTENT_LENGTH);
      uint64_t expected = 0;
      if (!length.empty()) {
        if (!update::internal::Decimal(std::wstring_view(length), &expected)) return fail(Error::SIZE_MISMATCH);
        if (expected > MAX_SNAPSHOT_BYTES) return fail(Error::RESPONSE_TOO_LARGE);
        bytes.reserve(static_cast<size_t>(expected));
      }
      const auto transfer = update::internal::ReadBody(response, MAX_SNAPSHOT_BYTES, Error::RESPONSE_TOO_LARGE, stop, deadline,
          [&](const char* data, DWORD count) -> update::Failure {
            bytes.append(data, count);
            return {};
          });
      if (transfer.code != Error::NONE) return fail(transfer.code, transfer.os_code, transfer.http_status);
      if (!length.empty() && expected != bytes.size()) return fail(Error::SIZE_MISMATCH);
      tag = response.Header(WINHTTP_QUERY_ETAG);
      DWORD second = 1;
      DWORD size = 0;
      if (!ValidTag(tag) || WinHttpQueryHeaders(response.request.get(), WINHTTP_QUERY_ETAG, WINHTTP_HEADER_NAME_BY_INDEX,
                                                nullptr, &size, &second)
          || GetLastError() != ERROR_WINHTTP_HEADER_NOT_FOUND) {
        tag.clear();
      }
    }

    const auto incoming = DecodeSnapshot(bytes, validate);
    if (IsStopping(stop)) return fail(Error::CANCELLED);
    if (!incoming.version || !Preserves(incoming, before.installed) || !Preserves(incoming, before.cache)) {
      return {.state = UpdateState::REJECTED, .version = version};
    }
    const auto digest = profiles::internal::ManifestDigest(bytes);
    if (digest.empty()) return fail(Error::INTERNAL);
    before = {};

    // The manager and all game instances share this short publication lock.
    // A newer snapshot may have arrived during the GET. Never replace it
    // based only on the version that was used to make the conditional request.
    std::vector<presets::internal::Handle> ancestors;
    if (!presets::internal::OpenDirectory(directory, true, &ancestors, nullptr)) return fail(Error::DIRECTORY_UNAVAILABLE);
    presets::internal::Handle lock;
    const auto acquired = AcquireFileLock(directory / L"scene-feed.lock", lock, &stop);
    if (acquired == ERROR_CANCELLED) return fail(Error::CANCELLED);
    if (acquired != ERROR_SUCCESS) return fail(Error::FILE_CONFLICT, acquired);
    auto local = ReadCopies(paths, validate);
    if (local.error) return fail(Error::FILE_IO, local.error);
    const auto* current = local.Current();
    version = current ? current->version : 0;
    if (local.future_schema || !Preserves(incoming, local.installed) || !Preserves(incoming, local.cache)) {
      return {.state = UpdateState::REJECTED, .version = version};
    }
    if (IsStopping(stop)) return fail(Error::CANCELLED);
    if (local.digest != digest) {
      const auto code = PublishFile(paths.cache, bytes, stop);
      if (code == ERROR_CANCELLED) return fail(Error::CANCELLED);
      if (code != ERROR_SUCCESS) return fail(Error::FILE_IO, code);
    }
    UpdateResult result{.state = (incoming.version > version ? UpdateState::UPDATED : UpdateState::CURRENT),
                        .version = incoming.version};
    // The snapshot is committed. A missing or stale ETag only costs another
    // full GET; it must never revert the successfully published data.
    if (!tag.empty()) {
      auto stamp = std::to_string(incoming.version) + "\n" + digest + "\n";
      for (const auto c : tag) stamp += static_cast<char>(c);
      if (const auto code = PublishFile(stamp_path, stamp, stop); code != ERROR_SUCCESS) {
        result.error = {.code = Error::FILE_IO, .os_code = code};
      }
    }
    return result;
  } catch (const std::exception&) {
    return fail(Error::INTERNAL);
  }
}

}  // namespace internal

// The caller owns the background worker and its module lifetime. Only a
// future LoadSnapshot observes a newly published file.
inline UpdateResult RefreshSnapshot(const Locations& paths, ValidateSnapshot validate,
                                    const std::atomic<UpdateStop>& stop) noexcept {
  return internal::Refresh(paths, validate, stop, 0);
}

// Startup cadence belongs to the shared cache, not a plugin release check or
// any one game's INI. Reserve the failure interval before a startup GET so
// other processes do not repeat it; manual checks bypass only this cadence.
inline constexpr int64_t kDatabaseCheckInterval = 6 * update::internal::HOUR;
inline constexpr int64_t kDatabaseRetryInterval = update::internal::HOUR;

namespace internal {
inline bool ReserveDatabaseCheck(const Locations& paths, const std::atomic<UpdateStop>& stop,
                                 int64_t now) {
  if (!paths.cache.is_absolute()) return true;
  const auto directory = paths.cache.parent_path();
  std::vector<presets::internal::Handle> ancestors;
  if (!presets::internal::OpenDirectory(directory, true, &ancestors, nullptr)) return true;
  presets::internal::Handle lock;
  const auto acquired = AcquireFileLock(directory / L"scene-feed-check.lock", lock, &stop);
  if (acquired == ERROR_SHARING_VIOLATION || acquired == ERROR_CANCELLED) return false;
  if (acquired != ERROR_SUCCESS) return true;
  const auto stamp = directory / L"scene-feed.next-check";
  const auto text = ReadDisk(stamp, 32).bytes;
  uint64_t due = 0;
  if (update::internal::Decimal(std::string_view(text), &due)
      && due > static_cast<uint64_t>(now)
      && due - static_cast<uint64_t>(now) <= static_cast<uint64_t>(kDatabaseCheckInterval)) return false;
  // A small metadata write failure is never an admission gate for the update.
  PublishFile(stamp, std::to_string(now + kDatabaseRetryInterval), stop);
  return true;
}

inline void RecordDatabaseCheck(const Locations& paths, const std::atomic<UpdateStop>& stop,
                                const UpdateResult& result, int64_t now) {
  if (!paths.cache.is_absolute() || result.state == UpdateState::CANCELLED) return;
  const auto directory = paths.cache.parent_path();
  std::vector<presets::internal::Handle> ancestors;
  if (!presets::internal::OpenDirectory(directory, true, &ancestors, nullptr)) return;
  presets::internal::Handle lock;
  if (AcquireFileLock(directory / L"scene-feed-check.lock", lock, &stop) != ERROR_SUCCESS) return;
  const bool success = result.state == UpdateState::CURRENT || result.state == UpdateState::UPDATED;
  PublishFile(directory / L"scene-feed.next-check",
              std::to_string(now + (success ? kDatabaseCheckInterval : kDatabaseRetryInterval)), stop);
}
}  // namespace internal

inline std::optional<UpdateResult> CheckSnapshot(const Locations& paths, ValidateSnapshot validate,
                                                const std::atomic<UpdateStop>& stop, bool automatic) {
  try {
    if (automatic && !internal::ReserveDatabaseCheck(paths, stop, update::UtcNow())) return {};
  } catch (...) {}
  const auto result = RefreshSnapshot(paths, validate, stop);
  try { internal::RecordDatabaseCheck(paths, stop, result, update::UtcNow()); } catch (...) {}
  return result;
}

}  // namespace renodx::addons::dlss5::scene_feed::database
