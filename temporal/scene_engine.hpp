/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <tlhelp32.h>
#include <winver.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_fingerprint.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"

namespace renodx::addons::dlss5::scene_feed::engine {

namespace fingerprint = ::scene_feed::engine_fingerprint;
namespace motion = ::scene_feed::engine_motion;
using fingerprint::Confidence;
using fingerprint::ConfidenceName;
using motion::Family;
using motion::FamilyName;

// Keep the public tokens independent of the order of the signature table.
enum class Id : uint8_t {
  UNKNOWN, UNITY, UNREAL, FROM_SOFTWARE, REDENGINE4, REDENGINE3, FROSTBITE, SOURCE2, SOURCE,
  RE, GODOT, GAME_MAKER, LOVE, CREATION, DUNIA, RAGE, ELECTRON, PYTHON
};

inline constexpr const char* Name(Id id) noexcept {
  constexpr const char* NAMES[]{"unknown", "unity", "unreal", "fromsoftware", "redengine4", "redengine3",
                               "frostbite", "source2", "source", "re", "godot", "gamemaker", "love", "creation",
                               "dunia", "rage", "electron", "python"};
  const auto index = static_cast<size_t>(id);
  return index < std::size(NAMES) ? NAMES[index] : NAMES[0];
}

struct Result {
  Id id = Id::UNKNOWN, runner_up = Id::UNKNOWN;
  Family family = Family::eNone;
  Confidence confidence = Confidence::eNone;
  int score = 0, runner_up_score = 0;
  uint32_t strong = 0, weak = 0;
  uint16_t major = 0, minor = 0;
  bool ambiguous = false, modules_complete = false;

  // A contradiction can veto a candidate. Even a known UE4 classification
  // cannot establish resource identity, motion encoding or pass ownership.
  bool ContradictsUe4() const noexcept {
    return modules_complete && !ambiguous && confidence == Confidence::eKnown && id != Id::UNKNOWN
        && (id != Id::UNREAL || family == Family::eUnreal5);
  }
  Family VerifiedFamily() const noexcept {
    return modules_complete && !ambiguous && confidence == Confidence::eKnown ? family : Family::eNone;
  }
  bool operator==(const Result&) const = default;
};

namespace internal {

using fingerprint::Observation;
using fingerprint::Place;

inline Id Token(std::string_view key) noexcept {
  for (unsigned i = 1; i <= static_cast<unsigned>(Id::PYTHON); ++i) {
    if (key == Name(static_cast<Id>(i))) return static_cast<Id>(i);
  }
  return Id::UNKNOWN;
}

inline Result Classify(const Observation& observation, bool modules_complete) {
  const auto verdict = fingerprint::Identify(observation);
  Result result;
  result.id = Token(verdict.engine);
  result.runner_up = Token(verdict.runnerUp);
  result.family = motion::FamilyOf(verdict.engine, verdict.flavour, verdict.pipeline);
  result.confidence = verdict.confidence;
  result.score = verdict.score;
  result.runner_up_score = verdict.runnerUpScore;
  result.strong = verdict.strong;
  result.weak = verdict.weak;
  result.ambiguous = !verdict.runnerUp.empty();
  result.modules_complete = modules_complete;
  // Only UnrealFileVersion's validated engine release can reach this
  // observation. Never publish an arbitrary application version string.
  if (result.family == Family::eUnreal4 || result.family == Family::eUnreal5) {
    const auto* first = verdict.version.data();
    const auto* end = first + verdict.version.size();
    uint16_t major = 0, minor = 0;
    const auto left = std::from_chars(first, end, major);
    if (left.ec == std::errc{} && left.ptr < end && *left.ptr == '.') {
      const auto right = std::from_chars(left.ptr + 1, end, minor);
      if (right.ec == std::errc{} && right.ptr == end) {
        result.major = major;
        result.minor = minor;
      }
    }
  }
  return result;
}

// Every pattern in the upstream table is ASCII. Preserve the length of
// non-ASCII components without folding an unrelated name into a signature.
inline std::string LowerName(std::wstring_view text) {
  std::string result;
  result.reserve(text.size());
  for (const wchar_t c : text) result += c <= 127 ? fingerprint::Lower(static_cast<char>(c)) : '?';
  return result;
}

inline void AddExecutable(Observation& observation, std::wstring_view path) {
  const auto pop = [&] {
    const auto slash = path.find_last_of(L"\\/");
    const auto tail = slash == path.npos ? path : path.substr(slash + 1);
    path = slash == path.npos ? std::wstring_view{} : path.substr(0, slash);
    return tail;
  };
  const auto file = pop();
  if (file.empty()) return;
  observation[Place::eExe].push_back(LowerName(file));
  const auto platform = pop();
  if (!platform.empty() && LowerName(pop()) == "binaries") observation[Place::eLayout].push_back("binaries");
}

inline std::string FileVersion(std::span<const uint8_t> bytes) {
  constexpr wchar_t KEY[] = L"VS_VERSION_INFO";
  constexpr size_t OFFSET = (3 * sizeof(WORD) + sizeof(KEY) + 3) & ~size_t{3};
  constexpr size_t MINIMUM = OFFSET + sizeof(VS_FIXEDFILEINFO);
  if (bytes.size() < MINIMUM) return {};
  WORD header[3]{};
  std::memcpy(header, bytes.data(), sizeof(header));
  if (header[0] < MINIMUM || header[0] > bytes.size() || header[1] != sizeof(VS_FIXEDFILEINFO) || header[2] != 0
      || std::memcmp(bytes.data() + sizeof(header), KEY, sizeof(KEY)) != 0) return {};
  VS_FIXEDFILEINFO fixed{};
  std::memcpy(&fixed, bytes.data() + OFFSET, sizeof(fixed));
  if (fixed.dwSignature != VS_FFI_SIGNATURE) return {};
  return std::to_string(HIWORD(fixed.dwFileVersionMS)) + "." + std::to_string(LOWORD(fixed.dwFileVersionMS))
      + "." + std::to_string(HIWORD(fixed.dwFileVersionLS)) + "." + std::to_string(LOWORD(fixed.dwFileVersionLS));
}

inline std::string ExecutableVersion() {
  const auto image = GetModuleHandleW(nullptr);
  if (!image) return {};
  const auto resource = FindResourceW(image, MAKEINTRESOURCEW(VS_VERSION_INFO), MAKEINTRESOURCEW(16));
  if (!resource) return {};
  const auto size = SizeofResource(image, resource);
  const auto data = LoadResource(image, resource);
  const auto* bytes = data ? static_cast<const uint8_t*>(LockResource(data)) : nullptr;
  return bytes ? FileVersion({bytes, size}) : std::string{};
}

inline void AddWindow(Observation& observation, HWND window) {
  if (!window) return;
  DWORD owner = 0;
  const auto thread = GetWindowThreadProcessId(window, &owner);
  if (!thread || owner != GetCurrentProcessId()) return;
  std::array<wchar_t, 257> name{};
  const auto length = GetClassNameW(window, name.data(), static_cast<int>(name.size()));
  DWORD current = 0;
  if (length <= 0 || GetWindowThreadProcessId(window, &current) != thread || current != owner) return;
  observation[Place::eWindow].push_back(LowerName({name.data(), static_cast<size_t>(length)}));
}

inline bool AddModules(Observation& observation) {
  // Toolhelp returns copied names. No borrowed HMODULE survives a concurrent
  // unload, and no reference is released from the presentation thread.
  const auto handle = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (handle == INVALID_HANDLE_VALUE) return false;
  const std::unique_ptr<void, decltype(&CloseHandle)> snapshot(handle, &CloseHandle);
  MODULEENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (!Module32FirstW(handle, &entry)) return false;
  do {
    observation[Place::eModule].push_back(LowerName(entry.szModule));
  } while (Module32NextW(handle, &entry));
  return GetLastError() == ERROR_NO_MORE_FILES;
}

namespace layout {
namespace fp = fingerprint;
struct Folder {
  bool read = false;
  std::vector<std::string> names;
};

inline std::string LowerNarrow(std::wstring_view name) { return LowerName(name); }

// Compile the upstream path and GatherCard logic without linking its logger,
// settings writers, probe thread or the unrelated host.
#include "../third_party/mfg-unlocker/source/native/scene_feed/discovery_layout.inl"

// Adapted from MFG Unlocker v1.8.2 discovery.cpp (MIT, Michael Robles).
// Directory entries are short-lived evidence. Do not inspect file contents,
// follow child junctions, log names or publish an incomplete directory.
inline Folder List(const std::wstring& path) {
  constexpr size_t LIST_CAP = 400;
  if (path.size() <= 3 || path[1] != L':') return {};
  const auto attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
      || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileExW((path + L"\\*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                 FIND_FIRST_EX_LARGE_FETCH);
  if (find == INVALID_HANDLE_VALUE) return {};
  const std::unique_ptr<void, decltype(&FindClose)> close_find(find, &FindClose);
  Folder folder;
  do {
    if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..") || (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
    if (folder.names.size() == LIST_CAP) return {};
    auto name = LowerNarrow(data.cFileName);
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) name.push_back('\\');
    folder.names.push_back(std::move(name));
  } while (FindNextFileW(find, &data));
  if (GetLastError() != ERROR_NO_MORE_FILES) return {};
  std::sort(folder.names.begin(), folder.names.end());
  folder.read = true;
  return folder;
}

struct Evidence {
  std::atomic<bool> ready = false;
  Result result;
};

struct Request {
  HMODULE module = nullptr;
  std::wstring path;
  Observation observation;
  std::weak_ptr<Evidence> target;

  static void CALLBACK Inspect(PTP_CALLBACK_INSTANCE caller, void* context) noexcept {
    std::unique_ptr<Request> request(static_cast<Request*>(context));
    FreeLibraryWhenCallbackReturns(caller, request->module);
    if (request->target.expired()) return;
    try {
      const auto& path = request->path;
      if (path.size() < 4 || path[1] != L':' || GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED) return;
      GatherLayout(request->observation, path, List);
      if (const auto target = request->target.lock()) {
        target->result = Classify(request->observation, true);
        target->ready.store(true, std::memory_order_release);
      }
    } catch (...) {
      // Retain the immediate window and module evidence.
    }
  }
};

inline std::shared_ptr<Evidence> Query(std::wstring path, Observation observation) {
  auto result = std::make_shared<Evidence>();
  auto request = std::make_unique<Request>();
  request->path = std::move(path);
  request->observation = std::move(observation);
  request->target = result;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Request::Inspect),
                          &request->module)) return {};
  auto* raw = request.release();
  if (!TrySubmitThreadpoolCallback(&Request::Inspect, raw, nullptr)) {
    request.reset(raw);
    FreeLibrary(request->module);
    return {};
  }
  return result;
}
}  // namespace layout

inline Result Inspect(HWND window, std::shared_ptr<layout::Evidence>& pending) {
  Observation observation;
  std::wstring path(32768, L'\0');
  const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (length && length < path.size()) {
    path.resize(length);
    AddExecutable(observation, path);
  } else {
    path.clear();
  }
  AddWindow(observation, window);
  const bool complete = AddModules(observation);
  observation.fileVersion = ExecutableVersion();
  const Result initial = Classify(observation, complete);
  if (!path.empty() && complete && !initial.ambiguous
      && (initial.confidence != Confidence::eKnown || initial.id == Id::UNITY)) {
    try {
      pending = layout::Query(std::move(path), std::move(observation));
    } catch (...) {
      // A missing worker must not discard known engine evidence.
    }
  }
  return initial;
}

}  // namespace internal

// Published only when the normal engine probe resolves. Consumers needing
// a family hint do not inspect modules, windows or files a second time.
inline std::atomic<Id> observed_engine_id{Id::UNKNOWN};

// Owned by the serialized presentation stream. Query once on demand outside
// loader callbacks, reset with the output lifecycle even on address reuse.
class Cache {
 public:
  Result Get(uintptr_t device, HWND window) noexcept {
    if (!device) return {};
    if (device != device_ || window != window_) {
      device_ = device;
      window_ = window;
      pending_.reset();
      try {
        result_ = internal::Inspect(window, pending_);
      } catch (...) {
        result_ = {};
      }
    } else if (pending_ && pending_->ready.load(std::memory_order_acquire)) {
      result_ = pending_->result;
      pending_.reset();
    } else {
      return result_;
    }
    if (!result_.ambiguous && result_.confidence == Confidence::eKnown && result_.id != Id::UNKNOWN) {
      observed_engine_id.store(result_.id, std::memory_order_relaxed);
    }
    return result_;
  }

  void Reset() noexcept { *this = {}; }

 private:
  uintptr_t device_ = 0;
  HWND window_ = nullptr;
  Result result_;
  std::shared_ptr<internal::layout::Evidence> pending_;
};

}  // namespace renodx::addons::dlss5::scene_feed::engine
