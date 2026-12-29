/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <atomic>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <optional>
#include <type_traits>

#include "../host_shutdown.hpp"
#include "imports.hpp"

namespace renodx::addons::dlss5::bridge::wgl_host {

inline HMODULE host = nullptr;
inline HMODULE owners[3]{};
inline Imports imports;
inline std::atomic_bool configured{false};
inline void ReadPolicy() noexcept;

// Adapt the common WGL display policy to the source's imported calls. This
// component neither links ReShade internals nor installs a USER32 detour.
inline void* entries[4]{};
inline size_t entry_count = 0;
inline bool attached = false;

}  // namespace renodx::addons::dlss5::bridge::wgl_host

namespace renodx::addons::dlss5::bridge::wgl::reshade {
namespace hooks {

inline bool is_hooked(void* target) noexcept {
  for (const auto& entry : wgl_host::entries) {
    if (entry == target) return true;
  }
  return false;
}

inline bool install(const char* name, void* original, void* adapter, bool) noexcept {
  if (wgl_host::entry_count >= std::size(wgl_host::entries)) return false;
  wgl_host::entries[wgl_host::entry_count++] = original;
  for (const auto owner : wgl_host::owners) {
    if (owner && wgl_host::imports.Attach(owner, "USER32.dll", name, original, adapter)) {
      wgl_host::attached = true;
    }
  }
  return true;
}

template <typename Function>
Function call(Function) noexcept {
  const auto error = GetLastError();
  wgl_host::ReadPolicy();
  SetLastError(error);
  // Only the source import was changed. Our USER32 imports are still the
  // original functions and are valid even while the source is unloading.
  if constexpr (std::is_same_v<Function, decltype(&ChangeDisplaySettingsA)>) {
    return &ChangeDisplaySettingsA;
  } else if constexpr (std::is_same_v<Function, decltype(&ChangeDisplaySettingsW)>) {
    return &ChangeDisplaySettingsW;
  } else if constexpr (std::is_same_v<Function, decltype(&ChangeDisplaySettingsExA)>) {
    return &ChangeDisplaySettingsExA;
  } else {
    static_assert(std::is_same_v<Function, decltype(&ChangeDisplaySettingsExW)>);
    return &ChangeDisplaySettingsExW;
  }
}
}  // namespace hooks

namespace hook {
inline bool apply_queued_actions() noexcept { return wgl_host::attached; }
}  // namespace hook

namespace log {
enum class level { info = 3 };

inline void message(level priority, const char* format, ...) noexcept {
  if (HostTerminating() || !wgl_host::host) return;
  HMODULE loaded = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                          reinterpret_cast<LPCWSTR>(wgl_host::host), &loaded)) return;
  using Log = void (*)(void*, int, const char*);
  const auto write = std::bit_cast<Log>(GetProcAddress(loaded, "ReShadeLogMessage"));
  if (write) {
    char text[384]{};
    va_list values;
    va_start(values, format);
    std::vsnprintf(text, sizeof(text), format, values);
    va_end(values);
    write(nullptr, static_cast<int>(priority), text);
  }
  FreeLibrary(loaded);
}
}  // namespace log
}  // namespace renodx::addons::dlss5::bridge::wgl::reshade

#define NR_NEXUS_WGL_FULLSCREEN_HOST 1
#include "../wgl_fullscreen.hpp"
#undef NR_NEXUS_WGL_FULLSCREEN_HOST
#include "../engine_display.hpp"

namespace renodx::addons::dlss5::bridge::wgl_host {

using wgl::reshade::log::level;
using wgl::reshade::log::message;

inline bool Official(HMODULE module) noexcept {
  return module && GetProcAddress(module, "ReShadeRegisterAddon") &&
         GetProcAddress(module, "ReShadeGetConfigValue") &&
         !GetProcAddress(module, "ReShadeNexusDelegateWglSwap");
}

// Loader-lock phase. Only inspect already mapped imports/resources and attach
// matching source calls. The first source call reads the initialized config.
inline void AttachDisplay() noexcept {
  const auto game = GetModuleHandleW(nullptr);
  if (!game || GetProcAddress(game, "NexusReadSourceIdentityV1")) return;
  const auto d3d9 = GetModuleHandleW(L"d3d9.dll");
  if (Official(d3d9) && engine_display::Attach(imports, d3d9, true, &ReadPolicy)) {
    host = d3d9;
    return;
  }
  const auto gl = GetModuleHandleW(L"opengl32.dll");
  if (Official(gl)) {
    host = gl;
    owners[0] = game;
    const auto sdl = GetModuleHandleW(L"SDL2.dll");
    if (sdl && GetProcAddress(sdl, "SDL_CreateWindow") && GetProcAddress(sdl, "SDL_GL_LoadLibrary")) owners[1] = sdl;
  } else {
    const auto layer = GetModuleHandleW(sizeof(void*) == 8 ? L"ReShade64.dll" : L"ReShade32.dll");
    if (!Official(layer)) return;
    const auto dxgi = GetModuleHandleW(L"dxgi.dll");
    const auto embedded = GetModuleHandleW(L"dxvk_d3d9.dll");
    if (wgl::DxvkModule(d3d9)) owners[0] = d3d9;
    if (wgl::DxvkModule(dxgi)) owners[1] = dxgi;
    if (wgl::DxvkModule(embedded)) {
      owners[2] = embedded;
      engine_display::Attach(imports, embedded, false, &ReadPolicy);
    }
    if (!owners[0] && !owners[1] && !owners[2]) return;
    host = layer;
    wgl::dxvk_host.store(true);
  }
  wgl::Install();
}

inline void Configure(bool enabled, uint32_t mode) noexcept {
  const bool forced = mode != 0;
  wgl::automatic.store(mode == 2);
  wgl::bridge_enabled.store(enabled);
  if (engine_display::owner) {
    engine_display::ledger.Configure(enabled && forced);
    message(level::info, "NR-ENGINE-FSE/1 policy=%u import=%u direct=%u normalize=%u rejected=%s",
            unsigned(enabled && forced), unsigned(engine_display::desktop), unsigned(engine_display::direct),
            unsigned(engine_display::normalized), imports.Rejection());
    if (engine_display::direct) return;
  }
  wgl::ledger.Configure(forced, enabled && !wgl::dxvk_host.load());
  message(level::info, "%s policy=%u installed=%u component=proxy rejected=%s", wgl::Win32::Tag(),
          unsigned(forced), unsigned(wgl::installed.load()), imports.Rejection());
}

inline void ReadPolicy() noexcept {
  if (!host || configured.load() || HostTerminating() || configured.exchange(true)) return;
  using Read = bool (*)(void*, void*, const char*, const char*, char*, size_t*);
  const auto read = std::bit_cast<Read>(GetProcAddress(host, "ReShadeGetConfigValue"));
  if (!read) return;
  const auto flag = [read](const char* section, const char* key) -> std::optional<uint32_t> {
    char value[8]{};
    size_t bytes = sizeof(value);
    if (!read(nullptr, nullptr, section, key, value, &bytes)) return std::nullopt;
    return bytes == 2 && value[1] == 0 && (value[0] == '1' || value[0] == '2') ? unsigned(value[0] - '0') : 0u;
  };
  // The display request can precede AddonInit. Honor the same legacy
  // borderless opt-in without promoting the old windowed-only preference.
  auto force = flag(WglFullscreen::SECTION, WglFullscreen::KEY);
  if (!force) {
    const auto legacy = flag("NR-Nexus-Bridge", "SourceBorderless");
    if (legacy) force = *legacy == 1 ? 1u : 0u;
    else if (flag("NR-Nexus-Bridge", "SourceWindowed")) force = 0u;
  }
  Configure(flag("NR-Nexus-Bridge", "Enabled").value_or(1) == 1, force.value_or(2));
}

}  // namespace renodx::addons::dlss5::bridge::wgl_host
