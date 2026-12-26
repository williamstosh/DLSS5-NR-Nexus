/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace renodx::addons::dlss5::bridge {

// Filter a copy for CreateProcess only. The game's bitness-specific Vulkan
// layers have no part in the D3D12 carrier. Keep other overlays and user
// selections, including entries that precede or follow the local layers.
inline std::wstring CarrierVariable(std::wstring_view variable, std::wstring_view implicit, std::wstring_view explicit_path) {
  const auto split = variable.find(L'=');
  if (!split || split == variable.npos) return std::wstring(variable);
  const auto name = variable.substr(0, split);
  const auto equal = [](std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() && CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                                        static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
  };
  std::wstring_view remove;
  wchar_t separator = L';';
  if (equal(name, L"VK_ADD_IMPLICIT_LAYER_PATH")) remove = implicit;
  if (equal(name, L"VK_ADD_LAYER_PATH")) remove = explicit_path;
  if (!explicit_path.empty() && equal(name, L"VK_LOADER_LAYERS_ENABLE")) {
    separator = L',';
    remove = L"VK_LAYER_NR_Nexus_WSI";
  }
  if (remove.empty()) return std::wstring(variable);
  auto value = variable.substr(split + 1);
  std::wstring filtered;
  while (!value.empty()) {
    const auto end = value.find(separator);
    const auto item = value.substr(0, end);
    if (!item.empty() && !equal(item, remove)) {
      if (filtered.empty()) filtered.assign(variable.substr(0, split + 1));
      else filtered.push_back(separator);
      filtered.append(item);
    }
    if (end == value.npos) break;
    value.remove_prefix(end + 1);
  }
  return filtered;
}

inline std::wstring CarrierEnvironment() {
  const auto directory = [](const wchar_t* name) -> std::filesystem::path {
    const auto module = GetModuleHandleW(name);
    if (!module) return {};
    std::wstring image(32768, L'\0');
    const auto size = GetModuleFileNameW(module, image.data(), static_cast<DWORD>(image.size()));
    if (!size || size >= image.size()) return {};
    image.resize(size);
    return std::filesystem::path(image).parent_path();
  };
  const auto implicit = directory(sizeof(void*) == 8 ? L"ReShade64.dll" : L"ReShade32.dll");
  const auto explicit_path = directory(sizeof(void*) == 8 ? L"nexus-vulkan-wsi64.dll" : L"nexus-vulkan-wsi32.dll");
  if (implicit.empty() && explicit_path.empty()) return {};
  std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)> block(GetEnvironmentStringsW(), FreeEnvironmentStringsW);
  if (!block) throw std::bad_alloc();
  std::wstring result;
  for (const auto* line = block.get(); *line;) {
    const std::wstring_view variable(line);
    auto filtered = CarrierVariable(variable, implicit.native(), explicit_path.native());
    if (!filtered.empty()) {
      result.append(filtered);
      result.push_back(L'\0');
    }
    line += variable.size() + 1;
  }
  result.push_back(L'\0');
  return result;
}

}  // namespace renodx::addons::dlss5::bridge
