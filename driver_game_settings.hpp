/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cwchar>
#include <optional>
#include <iterator>
#include <utility>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "bridge/identity.hpp"

namespace renodx::addons::dlss5::driver_game_settings {

enum class Kind { VSYNC, FPS_LIMIT, GSYNC };
inline std::atomic_uint32_t saved_limit{UINT32_MAX};
inline constexpr uint32_t kGsyncDisabled = 0;
inline constexpr uint32_t kGsyncEnabled = 1;
inline constexpr uint32_t kVsyncApp = 0x60925292;
inline constexpr uint32_t kVsyncOff = 0x08416747;
inline constexpr uint32_t kVsyncOn = 0x47814940;
inline constexpr uint32_t kVsyncFast = 0x18888888;
inline constexpr std::array kVsyncValues{kVsyncApp, kVsyncOff, kVsyncOn, kVsyncFast};
inline constexpr uint32_t kMaxFps = 1023;
inline constexpr uint32_t kDynamicMaxCount = 0x10562D0F;
inline constexpr uint32_t kStreamlineOverride = 0x10E41E06;
inline constexpr uint32_t kGetSetting = 0x73BF8338;

struct Setting {
  uint32_t value = 0;
  bool inherited = true;  // No user override in the application profile.
  int32_t status = -3;
  bool operator==(const Setting&) const = default;
};

enum class Endpoint { SOURCE, OUTPUT };
enum class Access { UNAVAILABLE, SHARED, DEDICATED, CREATABLE };

// DRS binds an executable, not an individual process. PID and creation time
// identify the live pair authorizing an edit, never the scope of the setting.
struct EndpointProfile {
  Access access = Access::UNAVAILABLE;
  uint32_t pid = 0;
  uint64_t generation = 0, creation = 0, window = 0;
  std::wstring executable, identity;
  // Driver policy only. None of these readings implies active VRR scan-out.
  Setting vrr_mode, vrr_override, vrr_request, vrr_state;
  bool operator==(const EndpointProfile&) const = default;
};

constexpr bool Editable(Access access) noexcept {
  return access == Access::DEDICATED || access == Access::CREATABLE;
}

struct FpsProfile {
  int32_t status = -3;
  Setting fps;
  bool registered = false;
  bool game_only = false;
  std::wstring executable;
  std::wstring name;
  std::vector<std::wstring> applications;
  std::wstring identity;
  bool operator==(const FpsProfile&) const = default;
};

// NVAPI NvApiDriverSettings.h, NGX_DLSSG_* overrides. DRS modes have
// different numeric values from sl::DLSSGMode. A profile describes intent;
// only the runtime knows the number of phases requested for a particular pair.
struct MfgProfile {
  int32_t status = -3;
  Setting mode;
  Setting fixed_count;
  Setting max_count;
  Setting target;

  constexpr bool Dynamic() const { return status == 0 && mode.status == 0 && mode.value == 4; }

  constexpr uint32_t FixedMultiplier() const {
    return (status == 0 && fixed_count.status == 0 && fixed_count.value >= 1 && fixed_count.value <= 15
                ? fixed_count.value + 1 : 0);
  }

  constexpr uint32_t MaxMultiplier() const {
    return (status == 0 && max_count.status == 0 && max_count.value >= 1 && max_count.value <= 0x00FFFFFF
                ? max_count.value + 1 : 0);
  }

  constexpr bool HasOverride() const {
    return (status == 0 && mode.status == 0 && mode.value >= 1 && mode.value <= 4) || FixedMultiplier() != 0;
  }

  constexpr bool AutoTarget() const { return status == 0 && target.status == 0 && target.value == 0x01000000; }

  constexpr uint32_t TargetFps() const {
    return (status == 0 && target.status == 0 && target.value <= 0x00FFFFFF ? target.value : 0);
  }
};

struct Snapshot {
  int32_t status = -3;
  Setting vsync;
  Setting fps;
  uint32_t app_count = 0;
  Setting gsync;
  MfgProfile mfg;
  Setting global_fps;
  // Separate source intent. The fields above describe the
  // process that calls DXGI Present, including the carrier's own profile.
  uint32_t source_pid = 0;
  int32_t source_status = -3;
  Setting source_fps, source_vsync, source_gsync;
  EndpointProfile source_profile, output_profile;
};

constexpr bool ValidValue(Kind kind, uint32_t value) {
  if (kind == Kind::GSYNC) return value <= kGsyncEnabled;
  return kind == Kind::FPS_LIMIT ? value <= kMaxFps
                                : std::find(kVsyncValues.begin(), kVsyncValues.end(), value) != kVsyncValues.end();
}

namespace internal {

constexpr uint32_t SettingId(Kind kind) {
  return kind == Kind::VSYNC ? 0x00A879CF : 0x10835002;
}

struct GsyncField {
  uint32_t id;
  uint32_t disabled_value;
};
inline constexpr GsyncField kGsyncRequestedState{0x10A879AC, 1};
inline constexpr GsyncField kGsyncApplicationMode{0x1194F158, 0};
inline constexpr GsyncField kGsyncAppOverride{0x10A879CF, 1};
inline constexpr GsyncField kGsyncRequestState{0x1094F1F7, 0};
inline constexpr std::array kGsyncFields{
    GsyncField{0x1094F157, 0}, kGsyncRequestedState,
    kGsyncAppOverride, kGsyncApplicationMode, kGsyncRequestState};

constexpr int32_t kNotFound = -166;  // NVAPI_EXECUTABLE_NOT_FOUND
constexpr int32_t kSettingNotFound = -160;

// Public NVAPI DRS wire layouts. See NVIDIA/nvapi nvapi.h and nvapi_interface.h.
struct Application {
  uint32_t version, predefined;
  wchar_t names[4][2048];
  uint32_t flags;
  wchar_t command_line[2048];
};
struct DrsSetting {
  uint32_t version;
  wchar_t name[2048];
  uint32_t id, type, location, current_predefined, predefined_valid;
  uint32_t predefined[1025], current[1025];
};
struct Profile {
  uint32_t version;
  wchar_t name[2048];
  uint32_t gpu_support, predefined, app_count, setting_count;
};
static_assert(sizeof(Application) == 20492 && sizeof(DrsSetting) == 12320 && sizeof(Profile) == 4116);

inline bool SameImage(std::wstring_view left, std::wstring_view right) noexcept {
  if (left.size() != right.size() || left.empty() || left.size() >= 2048) return false;
  return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                              static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

inline bool LocalImage(std::wstring_view image) noexcept {
  if (image.size() < 8 || image.size() >= 2048 || image[1] != L':' || image[2] != L'/'
      || !((image[0] >= L'A' && image[0] <= L'Z') || (image[0] >= L'a' && image[0] <= L'z'))
      || image.find_first_of(L":*?\\", 2) != image.npos || image.find(L"//") != image.npos
      || image.find(L"/../") != image.npos || image.find(L"/./") != image.npos) return false;
  return SameImage(image.substr(image.size() - 4), L".exe");
}

inline bool DedicatedApplication(const Application& app, std::wstring_view image) {
  if (app.predefined || app.flags || app.names[2][0] || app.names[3][0] || app.command_line[0]) return false;
  std::wstring name(app.names[0], wcsnlen(app.names[0], std::size(app.names[0])));
  std::replace(name.begin(), name.end(), L'\\', L'/');
  return LocalImage(image) && SameImage(name, image);
}

inline bool LocalCarrier(std::wstring_view game, std::wstring_view output) {
  // The launcher also supports an AddonPath shared across games. Even a
  // single full-path association in that directory would affect all of them.
  return LocalImage(game) && SameImage(output, std::wstring(game.substr(0, game.rfind(L'/') + 1))
      + L"NR-Nexus-Carrier/nexus-carrier.exe");
}

inline EndpointProfile ResolveEndpoint(const bridge::SourceIdentity& frame, Endpoint endpoint) {
  const bool source = endpoint == Endpoint::SOURCE;
  EndpointProfile result{.pid = source ? frame.source_pid : GetCurrentProcessId(),
                         .generation = frame.generation, .window = source ? frame.source_window : frame.output_window};
  const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, result.pid);
  if (!process) return result;
  FILETIME created{}, ended{}, kernel{}, user{};
  wchar_t image[2048]{};
  const bool valid = GetProcessTimes(process, &created, &ended, &kernel, &user)
      && bridge::DriverImagePath(result.pid, image, static_cast<DWORD>(std::size(image)))
      && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
  CloseHandle(process);
  if (valid) {
    result.creation = (uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
    result.executable = image;
  }
  return result;
}

struct Controls {
  Setting global, base, sibling;
  std::wstring sibling_profile;
  bool operator==(const Controls&) const = default;
};

class Session {
 public:
  Session() {
    wchar_t system_path[MAX_PATH]{};
    constexpr wchar_t dll_name[] = L"\\nvapi64.dll";
    const auto size = GetSystemDirectoryW(system_path, MAX_PATH);
    if (size == 0 || size > std::size(system_path) - std::size(dll_name)) return;
    std::copy_n(dll_name, std::size(dll_name), system_path + size);
    module_ = LoadLibraryExW(system_path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module_) return;
    query_ = std::bit_cast<Query>(GetProcAddress(module_, "nvapi_QueryInterface"));
    if (!query_) return;
    const auto initialize = Get<int32_t(__cdecl*)()>(0x0150E828);
    if (!initialize || !Get<int32_t(__cdecl*)()>(0xD22BDD7E)) return;
    status = initialize();
    if (status != 0) return;
    initialized_ = true;
    const auto create = Get<int32_t(__cdecl*)(void**)>(0x0694D52E);
    const auto load = Get<int32_t(__cdecl*)(void*)>(0x375DBD6B);
    if (!create || !load || !Get<int32_t(__cdecl*)(void*)>(0xDAD9CFF8)) {
      status = -3;
      return;
    }
    status = create(&session_);
    if (status == 0) {
      status = load(session_);
    }
    if (!bridge::DriverImagePath(GetCurrentProcessId(), path_, static_cast<DWORD>(std::size(path_)))) {
      status = -5;
      return;
    }
  }

  ~Session() {
    if (session_) {
      Get<int32_t(__cdecl*)(void*)>(0xDAD9CFF8)(session_);
    }
    if (initialized_) {
      Get<int32_t(__cdecl*)()>(0xD22BDD7E)();
    }
    if (module_) {
      FreeLibrary(module_);
    }
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  int32_t Find(Application* output = nullptr, wchar_t* image = nullptr) {
    const auto find = Get<int32_t(__cdecl*)(void*, wchar_t*, void**, Application*)>(0xEEE566B2);
    if (!find) return -3;
    Application app{.version = sizeof(Application) | (4u << 16)};
    const auto result = find(session_, (image ? image : path_), &profile_, &app);
    if (result == 0 && output) *output = app;
    return result;
  }

  int32_t ProfileInfo(Profile* profile) {
    const auto info = Get<int32_t(__cdecl*)(void*, void*, Profile*)>(0x61CD6FD6);
    if (!info) return -3;
    *profile = {.version = sizeof(Profile) | (1u << 16)};
    return info(session_, profile_, profile);
  }
  FpsProfile FpsProfileInfo() {
    FpsProfile result{.status = status, .executable = path_};
    if (status != 0) return result;
    auto found = Find();
    if (found == kNotFound) {
      result.status = Global();
      if (result.status == 0) {
        result.fps = Read(Kind::FPS_LIMIT, true);
        result.game_only = true;
      }
      return result;
    }
    result.status = found;
    if (found != 0) return result;
    Profile profile{};
    result.status = ProfileInfo(&profile);
    if (result.status != 0) return result;
    result.name = profile.name;
    result.registered = true;
    result.fps = Read(Kind::FPS_LIMIT);
    const auto enumerate = Get<int32_t(__cdecl*)(void*, void*, uint32_t, uint32_t*, Application*)>(0x7FA2173A);
    if (!enumerate || !profile.app_count) {
      result.status = -3;
      return result;
    }
    std::vector<std::wstring> associations;
    const auto parent = std::filesystem::path(path_).parent_path();
    bool colocated = true;
    for (uint32_t i = 0; i < profile.app_count; ++i) {
      Application app{.version = sizeof(Application) | (4u << 16)};
      uint32_t count = 1;
      result.status = enumerate(session_, profile_, i, &count, &app);
      if (result.status != 0 || count != 1) {
        if (result.status == 0) result.status = -5;
        return result;
      }
      result.applications.emplace_back(app.names[0]);
      std::wstring signature;
      const auto append = [&](std::wstring_view field) {
        signature += std::to_wstring(field.size()) + L":" + std::wstring(field);
      };
      for (auto& field : app.names) append(field);
      append(app.command_line);
      append(std::to_wstring(app.flags));
      append(std::to_wstring(app.predefined));
      associations.push_back(std::move(signature));
      const std::filesystem::path associated(app.names[0]);
      std::error_code ec;
      // A bare executable name can be associated with an unrelated installation.
      // A path-qualified sibling confirmed on disk shares this game's directory.
      colocated &= associated.is_absolute()
          && _wcsicmp(associated.parent_path().lexically_normal().make_preferred().native().c_str(),
                      parent.lexically_normal().make_preferred().native().c_str()) == 0
          && std::filesystem::is_regular_file(associated, ec) && !ec;
    }
    std::sort(associations.begin(), associations.end());
    result.identity = std::to_wstring(profile.predefined) + L":" + result.name + L"\n";
    for (const auto& app : associations) result.identity += std::to_wstring(app.size()) + L":" + app;
    result.game_only = profile.app_count == 1 || colocated;
    return result;
  }

  int32_t Global() {
    const auto global = Get<int32_t(__cdecl*)(void*, void**)>(0x617BFF9F);
    if (!global) return -3;
    return global(session_, &profile_);
  }

  int32_t Create(const wchar_t* image = nullptr) {
    const auto create_profile = Get<int32_t(__cdecl*)(void*, Profile*, void**)>(0xCC176068);
    const auto create_application = Get<int32_t(__cdecl*)(void*, void*, Application*)>(0x4347A9DE);
    if (!create_profile || !create_application) return -3;

    // A path-qualified application association is recommended by NVAPI.
    // Use the full path as the unique profile name rather than reusing a
    // similarly named profile belonging to another executable.
    Profile profile{.version = sizeof(Profile) | (1u << 16)};
    if (!image) {
      image = path_;
    }
    const auto length = std::wcslen(image);
    if (!length || length >= std::size(profile.name)) return -5;
    std::copy_n(image, length + 1, profile.name);
    auto result = create_profile(session_, &profile, &profile_);
    if (result != 0) return result;
    Application app{.version = sizeof(Application) | (4u << 16)};
    std::copy_n(image, length + 1, app.names[0]);
    return create_application(session_, profile_, &app);
  }

  Setting ReadRaw(uint32_t id, bool global = false) {
    const auto read = Get<int32_t(__cdecl*)(void*, void*, uint32_t, DrsSetting*)>(kGetSetting);
    if (!read) return {};
    DrsSetting setting{.version = sizeof(DrsSetting) | (1u << 16)};
    const auto result = read(session_, profile_, id, &setting);
    if (result != 0) return {.status = result};
    if (setting.type != 0) return {.status = -5};
    return {.value = setting.current[0],
            .inherited = global || setting.location != 0 || setting.current_predefined != 0,
            .status = 0};
  }

  Setting Read(Kind kind, bool global = false) {
    if (kind != Kind::GSYNC) return ReadRaw(SettingId(kind), global);
    const auto app_mode = ReadRaw(kGsyncApplicationMode.id, global);
    const auto requested = ReadRaw(kGsyncRequestedState.id, global);
    if (app_mode.status != 0 && app_mode.status != kSettingNotFound) return app_mode;
    if (requested.status != 0 && requested.status != kSettingNotFound) return requested;
    const bool disabled = requested.status == 0 && requested.value == kGsyncRequestedState.disabled_value
        && app_mode.status == 0 && !app_mode.inherited && app_mode.value == kGsyncApplicationMode.disabled_value;
    return {.value = disabled ? kGsyncDisabled : kGsyncEnabled, .inherited = !disabled, .status = 0};
  }

  int32_t RequireApplication() {
    // Only write an application profile, never the global or base profile.
    const auto global = Get<int32_t(__cdecl*)(void*, void**)>(0x617BFF9F);
    const auto base = Get<int32_t(__cdecl*)(void*, void**)>(0xDA8466A0);
    if (!global || !base || !profile_) return -3;
    void* global_profile = nullptr;
    void* base_profile = nullptr;
    auto result = global(session_, &global_profile);
    if (result != 0) return result;
    result = base(session_, &base_profile);
    if (result != 0) return result;
    return profile_ == global_profile || profile_ == base_profile ? -5 : 0;
  }

  int32_t Inspect(EndpointProfile& endpoint, bool allow, Setting* fps = nullptr,
                  Setting* vsync = nullptr, Setting* gsync = nullptr) {
    wchar_t image[2048]{};
    if (endpoint.executable.empty() || endpoint.executable.size() >= std::size(image)) return -5;
    std::copy(endpoint.executable.begin(), endpoint.executable.end(), image);
    Application app{};
    auto result = Find(&app, image);
    const bool missing = result == kNotFound;
    if (missing) {
      result = Global();
    }
    if (result != 0) return result;
    if (fps && vsync && gsync) {
      *fps = Read(Kind::FPS_LIMIT, missing);
      *vsync = Read(Kind::VSYNC, missing);
      *gsync = Read(Kind::GSYNC, missing);
    }
    endpoint.vrr_mode = ReadRaw(kGsyncApplicationMode.id, missing);
    endpoint.vrr_override = ReadRaw(kGsyncAppOverride.id, missing);
    endpoint.vrr_request = ReadRaw(kGsyncRequestedState.id, missing);
    endpoint.vrr_state = ReadRaw(kGsyncRequestState.id, missing);
    const bool eligible = allow && endpoint.creation && LocalImage(endpoint.executable);
    if (missing) {
      if (eligible) {
        const auto lookup = Get<int32_t(__cdecl*)(void*, wchar_t*, void**)>(0x7E4A9A0B);
        void* existing = nullptr;
        if (lookup && lookup(session_, image, &existing) == -163) {  // NVAPI_PROFILE_NOT_FOUND
          endpoint.access = Access::CREATABLE;
        }
      } else {
        endpoint.access = Access::SHARED;
      }
      return 0;
    }
    Profile profile{};
    if (ProfileInfo(&profile) != 0 || !profile.name[0]) return 0;
    endpoint.identity = profile.name;
    if (!eligible || profile.predefined || profile.app_count != 1 || !DedicatedApplication(app, endpoint.executable)) {
      endpoint.access = Access::SHARED;
      return 0;
    }
    const auto enumerate = Get<int32_t(__cdecl*)(void*, void*, uint32_t, uint32_t*, Application*)>(0x7FA2173A);
    Application entry{.version = sizeof(Application) | (4u << 16)};
    uint32_t count = 1;
    if (enumerate && RequireApplication() == 0 && enumerate(session_, profile_, 0, &count, &entry) == 0
        && count == 1 && DedicatedApplication(entry, endpoint.executable)) {
      endpoint.access = Access::DEDICATED;
    }
    return 0;
  }

  std::optional<Controls> ReadControls(const std::wstring& image, Kind kind) {
    // A driver that normalizes a full path to a basename must not silently
    // create an override for every copy of nexus-carrier.exe.
    const auto base = Get<int32_t(__cdecl*)(void*, void**)>(0xDA8466A0);
    if (!base || Global() != 0) return {};
    Controls controls{.global = Read(kind, true)};
    if (base(session_, &profile_) != 0) return {};
    controls.base = Read(kind, true);
    auto probe = image.substr(0, 3) + L"NR-Nexus-DRS-Control" + image.substr(image.rfind(L'/'));
    wchar_t path[2048]{};
    if (probe.size() >= std::size(path) || SameImage(probe, image)) return {};
    std::copy(probe.begin(), probe.end(), path);
    const auto match = Find(nullptr, path);
    if (match == 0) {
      Profile profile{};
      if (ProfileInfo(&profile) != 0 || !profile.name[0]) return {};
      controls.sibling_profile = profile.name;
      controls.sibling = Read(kind);
    } else if (match == kNotFound) {
      controls.sibling.status = kSettingNotFound;
    } else {
      return {};
    }
    for (const auto& setting : {controls.global, controls.base, controls.sibling}) {
      if (setting.status != 0 && setting.status != kSettingNotFound) return {};
    }
    return controls;
  }

  int32_t Set(Kind kind, std::optional<uint32_t> value) {
    auto result = RequireApplication();
    if (result != 0) return result;
    if (kind == Kind::GSYNC) {
      // RHI leaves global and monitor G-SYNC policy untouched. Only the
      // current application's five correlated profile fields are updated.
      for (const auto& field : kGsyncFields) {
        const bool disable = value && *value == kGsyncDisabled;
        const auto current = ReadRaw(field.id);
        if (!disable && (current.status == kSettingNotFound || (current.status == 0 && current.inherited))) continue;
        if (current.status != 0 && current.status != kSettingNotFound) return current.status;
        result = SetRaw(field.id, disable ? std::optional<uint32_t>{field.disabled_value} : std::nullopt);
        if (result != 0) return result;
      }
      return 0;
    }
    return SetRaw(SettingId(kind), value);
  }

  int32_t VerifyGsync(bool disable) {
    for (const auto& field : kGsyncFields) {
      const auto setting = ReadRaw(field.id);
      if (!disable && setting.status == kSettingNotFound) continue;
      if (setting.status != 0) return setting.status;
      if (disable ? (setting.inherited || setting.value != field.disabled_value) : !setting.inherited) return -1;
    }
    return 0;
  }

 private:
  int32_t SetRaw(uint32_t id, std::optional<uint32_t> value) {
    if (!value) {
      const auto restore = Get<int32_t(__cdecl*)(void*, void*, uint32_t)>(0x53F0381E);
      if (!restore) return -3;
      return restore(session_, profile_, id);
    }
    const auto set = Get<int32_t(__cdecl*)(void*, void*, DrsSetting*)>(0x577DD202);
    if (!set) return -3;
    DrsSetting setting{.version = sizeof(DrsSetting) | (1u << 16), .id = id};
    setting.current[0] = *value;
    return set(session_, profile_, &setting);
  }

 public:
  int32_t Save() {
    const auto save = Get<int32_t(__cdecl*)(void*)>(0xFCBC7E14);
    return save ? save(session_) : -3;
  }

  int32_t status = -3;

 private:
  friend struct TestAccess;
  template <typename T>
  T Get(uint32_t id) const {
    return reinterpret_cast<T>(query_(id));
  }
  using Query = void*(__cdecl*)(uint32_t);
  HMODULE module_ = nullptr;
  Query query_ = nullptr;
  void* session_ = nullptr;
  void* profile_ = nullptr;
  bool initialized_ = false;
  wchar_t path_[2048]{};
};

}  // namespace internal

constexpr bool IsMissing(const Setting& setting) noexcept {
  return setting.status == internal::kSettingNotFound;
}

constexpr bool HasFpsValue(const Snapshot& snapshot) noexcept {
  return snapshot.status == 0 && snapshot.fps.status == 0 && snapshot.fps.value <= kMaxFps;
}

// Scope two independent reads to their owning initialization call. slInit
// selects plugin images. slSetD3DDevice reads the generated-frame ceiling
// for Streamline's fallback selector. Neither writes a DRS session or profile.
class StreamlineStartupScope {
 public:
  using Data = internal::DrsSetting;
  using Entry = int32_t(__cdecl*)(void*, void*, uint32_t, Data*);

  static constexpr uint32_t Request(const Snapshot& profile, bool reflex_limit, uint32_t maximum) noexcept {
    // A working driver controller already accepts the live ceiling. Do not
    // pin it below future hot edits, or replace an external startup choice.
    const auto& mfg = profile.mfg;
    if (!HasFpsValue(profile) || profile.fps.value || reflex_limit || mfg.status != 0
        || mfg.mode.status != 0 || mfg.mode.value || mfg.fixed_count.status != 0 || mfg.fixed_count.value
        || mfg.max_count.status != 0 || mfg.max_count.value) return 0;
    return maximum >= 2 && maximum < 6 ? maximum : 0;
  }

  explicit StreamlineStartupScope(uint32_t maximum, HMODULE interposer = nullptr) noexcept
      : maximum_(maximum), interposer_(interposer),
        previous_(std::exchange(current_, interposer || (maximum >= 2 && maximum < 6) ? this : nullptr)) {}
  StreamlineStartupScope(const StreamlineStartupScope&) = delete;
  StreamlineStartupScope& operator=(const StreamlineStartupScope&) = delete;
  ~StreamlineStartupScope() { current_ = previous_; }

  const void* Consumer() const noexcept { return consumer_; }
  bool Isolated() const noexcept { return isolated_; }

  using ResolveState = const void* (*)(const void*) noexcept;
  static int32_t Forward(Entry original, const void* caller, ResolveState resolve, void* session,
                         void* profile, uint32_t id, Data* setting) noexcept {
    auto* scope = current_;
    if (!scope || id != (scope->interposer_ ? kStreamlineOverride : kDynamicMaxCount)) {
      return original(session, profile, id, setting);
    }
    const StreamlineStartupScope suspend(0);
    const auto result = original(session, profile, id, setting);
    if (result != 0 || !setting || setting->version != (sizeof(*setting) | (1u << 16))
        || setting->id != id || setting->type != 0) return result;
    if (scope->interposer_) {
      // An OTA plugin shared with the game keeps the first interposer's
      // parameter table. Replacing the local sl.common then unloads callbacks
      // still referenced by the second interposer. Honor its local plugin path.
      MEMORY_BASIC_INFORMATION mapping{};
      if (setting->current[0] == 1 && caller && VirtualQuery(caller, &mapping, sizeof(mapping))
          && mapping.AllocationBase == scope->interposer_) {
        setting->current[0] = 0;
        scope->isolated_ = true;
      }
    } else if (setting->current[0] == 0) {
      const auto* state = resolve(caller);
      if (state && (!scope->consumer_ || scope->consumer_ == state)) {
        setting->current[0] = scope->maximum_ - 1;
        scope->consumer_ = state;
      }
    }
    return result;
  }

 private:
  static inline thread_local StreamlineStartupScope* current_ = nullptr;
  const uint32_t maximum_;
  const HMODULE interposer_;
  StreamlineStartupScope* const previous_;
  const void* consumer_ = nullptr;
  bool isolated_ = false;
};

// Only needed when the scoped read could not be installed. Match sl.ota's
// application lookup and fallback before declining a conflicting startup.
inline bool StreamlineOverrideEnabled() {
  internal::Session session;
  if (session.status != 0) return false;
  if (session.Find() == 0) {
    const auto application = session.ReadRaw(kStreamlineOverride, false);
    if (application.status == 0) return application.value == 1;
  }
  if (session.Global() != 0) return false;
  const auto global = session.ReadRaw(kStreamlineOverride, true);
  return global.status == 0 && global.value == 1;
}

constexpr bool CanEditFps(const Snapshot& snapshot) noexcept {
  return HasFpsValue(snapshot) || (snapshot.status == 0 && IsMissing(snapshot.fps));
}

namespace internal {
inline Snapshot ReadSnapshot(Session& session) {
  if (session.status != 0) return {.status = session.status, .mfg = {.status = session.status}};
  auto result = session.Find();
  const bool unregistered = result == internal::kNotFound;
  if (unregistered) {
    result = session.Global();
  }
  if (result != 0) return {.status = result, .mfg = {.status = result}};
  internal::Profile profile{};
  if (!unregistered) {
    result = session.ProfileInfo(&profile);
    if (result != 0) return {.status = result, .mfg = {.status = result}};
  }
  // Preserve missing fields and explicit zeros. Neither should be replaced by
  // another lookup of the global profile.
  Snapshot snapshot{.status = 0, .vsync = session.Read(Kind::VSYNC, unregistered),
          .fps = session.Read(Kind::FPS_LIMIT, unregistered), .app_count = profile.app_count,
          .gsync = session.Read(Kind::GSYNC, unregistered),
          .mfg = {.status = 0,
                  .mode = session.ReadRaw(0x10308298, unregistered),
                  .fixed_count = session.ReadRaw(0x104D6667, unregistered),
                  .max_count = session.ReadRaw(kDynamicMaxCount, unregistered),
                  .target = session.ReadRaw(0x10CF4125, unregistered)}};
  // The dropdown previews what clearing the application override would select.
  // A missing global value cannot replace the application's actual reading.
  if (unregistered || session.Global() == 0) snapshot.global_fps = session.Read(Kind::FPS_LIMIT, true);
  if (const auto source = bridge::ReadSourceIdentity()) {
    snapshot.source_pid = source->source_pid;
    snapshot.source_profile = ResolveEndpoint(*source, Endpoint::SOURCE);
    snapshot.output_profile = ResolveEndpoint(*source, Endpoint::OUTPUT);
    snapshot.source_status = session.Inspect(snapshot.source_profile, true, &snapshot.source_fps,
                                             &snapshot.source_vsync, &snapshot.source_gsync);
    session.Inspect(snapshot.output_profile, LocalCarrier(snapshot.source_profile.executable,
                                                         snapshot.output_profile.executable));
  }
  return snapshot;
}
}  // namespace internal

// Read-only. Query on output setup or settings refresh, never per frame.
inline Snapshot Read() {
  internal::Session session;
  return internal::ReadSnapshot(session);
}

namespace internal {
inline bool CanonicalImage(const std::wstring& path) {
  if (!LocalImage(path)) return false;
  auto name = path;
  std::replace(name.begin(), name.end(), L'/', L'\\');
  const auto file = CreateFileW(name.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  wchar_t resolved[2052]{};
  const auto size = GetFinalPathNameByHandleW(file, resolved, static_cast<DWORD>(std::size(resolved)), FILE_NAME_NORMALIZED);
  CloseHandle(file);
  return size > 4 && size < std::size(resolved) && std::wstring_view(resolved, 4) == L"\\\\?\\"
      && SameImage(name, std::wstring_view(resolved + 4, size - 4));
}

struct EndpointEdit {
  Endpoint endpoint;
  const Snapshot& expected;
  Kind kind;
  std::optional<uint32_t> value;

  const EndpointProfile& Target(const Snapshot& state) const noexcept {
    return endpoint == Endpoint::SOURCE ? state.source_profile : state.output_profile;
  }

  const Setting& Field(const Snapshot& state) const noexcept {
    if (endpoint == Endpoint::SOURCE) return kind == Kind::VSYNC ? state.source_vsync : state.source_fps;
    return kind == Kind::VSYNC ? state.vsync : state.fps;
  }

  bool Valid() const noexcept {
    const auto& field = Field(expected);
    return (endpoint == Endpoint::SOURCE || endpoint == Endpoint::OUTPUT)
        && (kind == Kind::VSYNC || kind == Kind::FPS_LIMIT) && (!value || ValidValue(kind, *value))
        && Editable(Target(expected).access) && (field.status == 0 || IsMissing(field));
  }

  bool Applied(const Setting& field) const noexcept {
    return value ? field.status == 0 && !field.inherited && field.value == *value
                 : IsMissing(field) || (field.status == 0 && field.inherited);
  }

  // Never infer which application was edited from the setting's value.
  // Verify both identities, the other application's readings and the new
  // association, including when the two processes have equal limits.
  bool Matches(const Snapshot& state, bool associated, bool changed) const {
    if (expected.status || expected.source_status || state.status || state.source_status
        || !state.source_pid || state.source_pid != expected.source_pid
        || state.global_fps != expected.global_fps) return false;
    const auto& target = Target(state);
    const auto& original = Target(expected);
    const auto& other = endpoint == Endpoint::SOURCE ? state.output_profile : state.source_profile;
    const auto& prior = endpoint == Endpoint::SOURCE ? expected.output_profile : expected.source_profile;
    if (other != prior || !other.creation || !other.window || other.access == Access::UNAVAILABLE
        || !target.creation || !target.window || target.pid == other.pid || !target.generation
        || target.generation != other.generation || SameImage(target.executable, other.executable)) return false;
    if (endpoint == Endpoint::SOURCE) {
      if (state.fps != expected.fps || state.vsync != expected.vsync) return false;
    } else if (state.source_fps != expected.source_fps || state.source_vsync != expected.source_vsync) {
      return false;
    }
    if (associated && original.access == Access::CREATABLE) {
      auto created = original;
      created.access = Access::DEDICATED;
      created.identity = target.identity;
      if (target != created || !SameImage(target.identity, target.executable)) return false;
    } else if (target != original) {
      return false;
    }
    return changed ? Applied(Field(state)) : Field(state) == Field(expected);
  }
};

struct EndpointWriter {
  const HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\NRNexus.DriverEndpoint");
  const DWORD status = mutex ? WaitForSingleObject(mutex, 0) : WAIT_FAILED;
  EndpointWriter() = default;
  EndpointWriter(const EndpointWriter&) = delete;
  EndpointWriter& operator=(const EndpointWriter&) = delete;
  bool Owns() const noexcept { return status == WAIT_OBJECT_0 || status == WAIT_ABANDONED; }
  ~EndpointWriter() {
    if (Owns()) {
      ReleaseMutex(mutex);
    }
    if (mutex) {
      CloseHandle(mutex);
    }
  }
};
}  // namespace internal

// Only the explicit edit worker calls this. The takeover journal and the
// ordinary game Write paths remain unavailable to the Carrier.
inline int32_t WriteEndpoint(Endpoint endpoint, const Snapshot& expected, Kind kind, std::optional<uint32_t> value) {
  const internal::EndpointEdit edit{endpoint, expected, kind, value};
  if (!bridge::IsCarrierProcess() || !edit.Valid()) return -5;
  const internal::EndpointWriter writer;
  if (!writer.Owns()) return -1;
  std::optional<internal::Controls> controls;
  const auto& target = edit.Target(expected);
  {
    internal::Session session;
    if (session.status != 0) return session.status;
    const auto current = internal::ReadSnapshot(session);
    if (!edit.Matches(current, false, false)) return -5;
    if (edit.Applied(edit.Field(current))) return 0;
    if (!internal::CanonicalImage(current.source_profile.executable)
        || !internal::CanonicalImage(current.output_profile.executable)) return -5;
    controls = session.ReadControls(target.executable, kind);
    if (!controls) return -5;
    if (target.access == Access::CREATABLE) {
      const auto status = session.Create(target.executable.c_str());
      if (status != 0) return status;
      if (!edit.Matches(internal::ReadSnapshot(session), true, false)) return -5;
    }
    // Reading the pair and the control paths changes the selected handle.
    // Select this exact image again before Set, never the last lookup.
    auto selected = target;
    selected.access = Access::UNAVAILABLE;
    if (session.Inspect(selected, true) != 0 || selected.access != Access::DEDICATED) return -5;
    const auto status = session.Set(kind, value);
    if (status != 0) return status;
    if (session.ReadControls(target.executable, kind) != controls
        || !edit.Matches(internal::ReadSnapshot(session), true, true)) return -5;
    // Another settings application can edit the database while this worker
    // validates a staged route. DRS has no compare-and-swap at SaveSettings.
    {
      internal::Session baseline;
      if (baseline.status != 0 || baseline.ReadControls(target.executable, kind) != controls
          || !edit.Matches(internal::ReadSnapshot(baseline), false, false)) return -5;
    }
    const auto saved = session.Save();
    if (saved != 0) return saved;
  }
  internal::Session verify;
  if (verify.status != 0) return verify.status;
  return verify.ReadControls(target.executable, kind) == controls
      && edit.Matches(internal::ReadSnapshot(verify), true, true) ? 0 : -1;
}

inline FpsProfile ReadFpsProfile() {
  internal::Session session;
  return session.FpsProfileInfo();
}

inline bool SameFpsProfile(const FpsProfile& left, const FpsProfile& right) {
  return left.status == 0 && right.status == 0 && left.registered == right.registered
      && _wcsicmp(left.executable.c_str(), right.executable.c_str()) == 0 && left.identity == right.identity;
}

struct FpsWriteReceipt {
  int32_t status = -3;
  FpsProfile current;
};

// The expected profile and cap are checked in the DRS session that saves the
// app-only override. No global setting or application association is changed.
inline FpsWriteReceipt WriteFpsProfile(const FpsProfile& expected, std::optional<uint32_t> value) {
  if (bridge::IsCarrierProcess()) return {.status = -3};
  if (value && !ValidValue(Kind::FPS_LIMIT, *value)) return {.status = -5};
  {
    internal::Session session;
    auto current = session.FpsProfileInfo();
    if (!SameFpsProfile(expected, current) || current.fps != expected.fps) return {.status = -5, .current = std::move(current)};
    if (!current.registered) {
      if (!value) return {.status = 0, .current = std::move(current)};
      const auto status = session.Create();
      if (status != 0) return {.status = status};
    }
    auto status = session.Set(Kind::FPS_LIMIT, value);
    if (status == 0) status = session.Save();
    if (status != 0) return {.status = status};
  }
  auto current = ReadFpsProfile();
  const bool matched = current.status == 0 && current.registered
      && (expected.registered ? SameFpsProfile(expected, current)
                              : current.game_only && _wcsicmp(current.name.c_str(), current.executable.c_str()) == 0)
      && (value ? current.fps.status == 0 && !current.fps.inherited && current.fps.value == *value
                : current.fps.status == internal::kSettingNotFound || (current.fps.status == 0 && current.fps.inherited));
  return {.status = matched ? 0 : -1, .current = std::move(current)};
}

inline int32_t Write(Kind kind, std::optional<uint32_t> value) {
  if (bridge::IsCarrierProcess()) return -3;
  if (value && !ValidValue(kind, *value)) return -5;
  {
    internal::Session session;
    if (session.status != 0) return session.status;
    auto result = session.Find();
    if (result == internal::kNotFound) {
      if (!value || (kind == Kind::GSYNC && *value == kGsyncEnabled)) return 0;  // No application override exists.
      result = session.Create();
    }
    if (result != 0) return result;
    if (!value && kind != Kind::GSYNC) {
      const auto current = session.Read(kind);
      if (current.status == internal::kSettingNotFound || (current.status == 0 && current.inherited)) return 0;
      if (current.status != 0) return current.status;
    } else if (value && kind == Kind::FPS_LIMIT) {
      const auto current = session.Read(kind);
      if (current.status == 0 && !current.inherited && current.value == *value) return 0;
    }
    result = session.Set(kind, value);
    if (result != 0) return result;
    result = session.Save();
    if (result != 0) return result;
  }

  // A fresh session confirms the persisted setting, not the stale write buffer.
  if (kind == Kind::GSYNC) {
    internal::Session session;
    if (session.status != 0) return session.status;
    const auto result = session.Find();
    if (result != 0) return result;
    return session.VerifyGsync(value && *value == kGsyncDisabled);
  }
  const auto snapshot = Read();
  if (snapshot.status != 0) return snapshot.status;
  const auto setting = (kind == Kind::VSYNC ? snapshot.vsync : snapshot.fps);
  if (!value && setting.status == internal::kSettingNotFound) return 0;
  if (setting.status != 0) return setting.status;
  return (value ? (!setting.inherited && setting.value == *value) : setting.inherited) ? 0 : -1;
}

}  // namespace renodx::addons::dlss5::driver_game_settings
