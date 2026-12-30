/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include <Windows.h>

#include <filesystem>
#include <string>
#include <utility>

namespace renodx::addons::dlss5::dev_artifact_scope {

inline std::filesystem::path directory;
inline bool requested = false;
inline bool redirected_profiles = false;

inline void SelectDirectory(std::filesystem::path path, bool required) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    const auto failure = GetLastError();
    requested = required || (failure != ERROR_FILE_NOT_FOUND && failure != ERROR_PATH_NOT_FOUND);
    return;
  }
  requested = true;
  if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return;
  directory = std::move(path);
}

// Runs on attach before the diagnostics and profile workers. The launcher
// provisions a plain directory beside its test add-on, never a player folder.
inline void Initialize(HMODULE module) {
  directory.clear();
  requested = false;
  redirected_profiles = false;
  std::wstring image(32768, L'\0');
  const DWORD length = GetModuleFileNameW(module, image.data(), static_cast<DWORD>(image.size()));
  if (length == 0 || length >= image.size()) return;
  image.resize(length);
  SelectDirectory(std::filesystem::path(image).parent_path() / L"nr-nexus-dev-isolated-output", false);
}

// A protected game installation may be on a different volume from the
// redirected ReShade INI. Only profiles follow that INI. The crash log
// already belongs to the attach scope. Never fall back to the player store.
inline void IsolateRedirectedProfiles(const std::filesystem::path& base) {
  if (requested) return;
  requested = true;
  if (!base.is_absolute()) return;
  SelectDirectory(base / L"nr-nexus-dev-isolated-output", true);
  redirected_profiles = !directory.empty();
}

}  // namespace renodx::addons::dlss5::dev_artifact_scope
#endif
