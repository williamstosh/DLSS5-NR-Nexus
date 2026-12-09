/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <bit>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

enum class DisplayVrrStatus {
  OK,
  OUTPUT_UNAVAILABLE,
  NVAPI_UNAVAILABLE,
  DISPLAY_LOOKUP_FAILED,
  QUERY_FAILED,
};

struct DisplayVrrSample {
  DisplayVrrStatus status = DisplayVrrStatus::OUTPUT_UNAVAILABLE;
  int32_t nvapi_status = 0;
  uint32_t display_id = 0;
  bool possible = false;
  bool enabled = false;
  bool requested = false;
  bool indicator_enabled = false;
  bool in_vrr_mode = false;
};

class DisplayVrrProbe {
 public:
  DisplayVrrProbe() noexcept {
    module_ = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module_ == nullptr) {
      load_status_ = -2;  // NVAPI_LIBRARY_NOT_FOUND
      return;
    }

    using QueryInterface = void*(__cdecl*)(uint32_t);
    const auto query = std::bit_cast<QueryInterface>(GetProcAddress(module_, "nvapi_QueryInterface"));
    if (query == nullptr) return;

    const auto initialize = reinterpret_cast<LibraryCall>(query(0x0150E828));
    const auto unload = reinterpret_cast<LibraryCall>(query(0xD22BDD7E));
    const auto display_id = reinterpret_cast<GetDisplayIdCall>(query(0xAE457190));
    const auto get_vrr_info = reinterpret_cast<GetVrrInfoCall>(query(0xDF8FDA57));
    if (initialize == nullptr || unload == nullptr || display_id == nullptr || get_vrr_info == nullptr) return;

    load_status_ = initialize();
    if (load_status_ != 0) return;
    unload_ = unload;
    get_display_id_ = display_id;
    get_vrr_info_ = get_vrr_info;
  }

  ~DisplayVrrProbe() {
    if (unload_ != nullptr) {
      unload_();
    }
    if (module_ != nullptr) {
      FreeLibrary(module_);
    }
  }

  DisplayVrrProbe(const DisplayVrrProbe&) = delete;
  DisplayVrrProbe& operator=(const DisplayVrrProbe&) = delete;

  [[nodiscard]] DisplayVrrSample Read(const wchar_t* output_name) const noexcept {
    if (output_name == nullptr || *output_name == L'\0') return {};
    if (get_vrr_info_ == nullptr) {
      return {.status = DisplayVrrStatus::NVAPI_UNAVAILABLE, .nvapi_status = load_status_};
    }

    // DXGI and MONITORINFOEXW supply GDI device names such as \\.\DISPLAY1.
    char name[CCHDEVICENAME]{};
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, output_name, -1,
                            name, CCHDEVICENAME, nullptr, nullptr) == 0) return {};

    uint32_t display_id = 0;
    const auto lookup_status = get_display_id_(name, &display_id);
    if (lookup_status != 0) {
      return {.status = DisplayVrrStatus::DISPLAY_LOOKUP_FAILED, .nvapi_status = lookup_status};
    }

    VrrInfoV1 info{.version = sizeof(VrrInfoV1) | (1u << 16)};
    const auto query_status = get_vrr_info_(display_id, &info);
    if (query_status != 0) {
      return {.status = DisplayVrrStatus::QUERY_FAILED, .nvapi_status = query_status, .display_id = display_id};
    }

    return {
        .status = DisplayVrrStatus::OK,
        .display_id = display_id,
        .possible = (info.flags & (1u << 1)) != 0,
        .enabled = (info.flags & (1u << 0)) != 0,
        .requested = (info.flags & (1u << 2)) != 0,
        .indicator_enabled = (info.flags & (1u << 3)) != 0,
        .in_vrr_mode = (info.flags & (1u << 4)) != 0,
    };
  }

  [[nodiscard]] DisplayVrrSample Read(HWND hwnd) const noexcept {
    if (hwnd == nullptr) return {};
    const auto monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    if (monitor == nullptr) return {};

    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return {};
    return Read(info.szDevice);
  }

 private:
  // NV_GET_VRR_INFO_V1 wire layout from NVIDIA's public nvapi.h.
  struct VrrInfoV1 {
    uint32_t version;
    uint32_t flags = 0;
    uint32_t reserved[4]{};
  };
  static_assert(sizeof(VrrInfoV1) == 24 && alignof(VrrInfoV1) == 4);

  using LibraryCall = int32_t(__cdecl*)();
  using GetDisplayIdCall = int32_t(__cdecl*)(const char*, uint32_t*);
  using GetVrrInfoCall = int32_t(__cdecl*)(uint32_t, VrrInfoV1*);

  HMODULE module_ = nullptr;
  LibraryCall unload_ = nullptr;
  GetDisplayIdCall get_display_id_ = nullptr;
  GetVrrInfoCall get_vrr_info_ = nullptr;
  int32_t load_status_ = -3;  // NVAPI_NO_IMPLEMENTATION
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
