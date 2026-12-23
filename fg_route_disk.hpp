/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <filesystem>
#include <fstream>

#include "fg_route_config.hpp"

namespace renodx::addons::dlss5::fg_route_config {

struct Disk {
  Raw raw;
  bool writable = false;
};

inline std::optional<Disk> ReadDisk(const std::filesystem::path& path, std::string_view section) {
  std::error_code error;
  const auto status = std::filesystem::status(path, error);
  if (status.type() == std::filesystem::file_type::not_found) return Disk{.writable = true};
  if (error || !std::filesystem::is_regular_file(status)) return {};
  const auto before = std::filesystem::last_write_time(path, error);
  if (error) return {};
  const auto size = std::filesystem::file_size(path, error);
  if (error) return {};
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  Disk disk{.writable = (status.permissions() & std::filesystem::perms::owner_write) != std::filesystem::perms::none};
  std::string line;
  uintmax_t bytes = 0;
  bool inside = false;
  const auto trim = [](std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    return (start == text.npos ? std::string_view{} : text.substr(start, text.find_last_not_of(" \t\r\n") + 1 - start));
  };
  while (std::getline(input, line)) {
    std::string_view text(line);
    if (bytes == 0 && text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    bytes += line.size() + (input.eof() ? 0 : 1);
    text = trim(text);
    if (text.empty() || text.front() == '#' || text.front() == ';' || text.front() == '/') continue;
    if (text.front() == '[') {
      const auto end = text.find(']');
      inside = end != text.npos && trim(text.substr(1, end - 1)) == section;
      continue;
    }
    if (!inside) continue;
    const auto equal = text.find('=');
    const auto name = trim(text.substr(0, equal));
    if (name != "ConfigVersion" && !Groups(name)) continue;
    const auto [item, inserted] = disk.raw.emplace(name, equal == text.npos ? "" : trim(text.substr(equal + 1)));
    if (!inserted) item->second.clear();
  }
  if (!input.eof() || input.bad() || bytes != size
      || std::filesystem::last_write_time(path, error) != before || error
      || std::filesystem::file_size(path, error) != size || error) return {};
  return disk;
}

inline void Overlay(Raw* original, const Changes& changes) {
  for (const auto& [key, value] : changes) {
    if (value) (*original)[key] = *value;
    else original->erase(key);
  }
}

inline bool MayWrite(const Raw& baseline, const Raw& requested, const Disk& actual, uint32_t groups, uint32_t version) {
  if (!actual.writable || (actual.raw.contains("ConfigVersion") && !Number(actual.raw, "ConfigVersion", 0, version))) return false;
  bool matches_disk = true;
  bool matches_requested = true;
  for (const auto& key : keys) {
    if (!(key.groups & groups)) continue;
    const auto value = Value(actual.raw, key.name);
    matches_disk &= value == Value(baseline, key.name);
    matches_requested &= value == Value(requested, key.name);
  }
  return matches_disk || matches_requested;
}

}  // namespace renodx::addons::dlss5::fg_route_config
