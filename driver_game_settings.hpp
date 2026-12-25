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
#include <optional>
#include <iterator>
#include <utility>
#include <filesystem>
#include <string>
#include <vector>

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
inline constexpr std::array kGsyncFields{
    GsyncField{0x1094F157, 0}, kGsyncRequestedState,
    GsyncField{0x10A879CF, 1}, kGsyncApplicationMode, GsyncField{0x1094F1F7, 0}};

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
    const auto length = GetModuleFileNameW(nullptr, path_, static_cast<DWORD>(std::size(path_)));
    if (!length || length >= std::size(path_)) {
      status = -5;
      return;
    }
    std::replace(path_, path_ + length, L'\\', L'/');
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

  int32_t Find(Application* output = nullptr) {
    const auto find = Get<int32_t(__cdecl*)(void*, wchar_t*, void**, Application*)>(0xEEE566B2);
    if (!find) return -3;
    Application app{.version = sizeof(Application) | (4u << 16)};
    const auto result = find(session_, path_, &profile_, &app);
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

  int32_t Create() {
    const auto create_profile = Get<int32_t(__cdecl*)(void*, Profile*, void**)>(0xCC176068);
    const auto create_application = Get<int32_t(__cdecl*)(void*, void*, Application*)>(0x4347A9DE);
    if (!create_profile || !create_application) return -3;

    // A path-qualified application association is recommended by NVAPI.
    // Use the full path as the unique profile name rather than reusing a
    // similarly named profile belonging to another executable.
    Profile profile{.version = sizeof(Profile) | (1u << 16)};
    std::copy_n(path_, std::size(path_), profile.name);
    auto result = create_profile(session_, &profile, &profile_);
    if (result != 0) return result;
    Application app{.version = sizeof(Application) | (4u << 16)};
    std::copy_n(path_, std::size(path_), app.names[0]);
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

  int32_t Set(Kind kind, std::optional<uint32_t> value) {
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
    if (profile_ == global_profile || profile_ == base_profile) return -5;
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

// Read-only. Query on output setup or settings refresh, never per frame.
inline Snapshot Read() {
  internal::Session session;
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
  return snapshot;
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
