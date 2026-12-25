/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string_view>

namespace renodx::addons::dlss5::ngx_module {

// The scanner normalizes the module basename before classification. Keep
// renamed NGX cores and future plugins eligible, except independently owned
// feature pipelines which must not re-enter the DLSS detours.
inline constexpr bool ScanCandidate(std::wstring_view lower_name) noexcept {
  return lower_name.find(L"nvngx") != std::wstring_view::npos
      && lower_name.find(L"dlssnr") == std::wstring_view::npos
      && lower_name != L"nvngx_vsr.dll" && lower_name != L"nvngx_truehdr.dll"
      && lower_name.find(L"dlssg") == std::wstring_view::npos
      && lower_name.find(L"deepdvc") == std::wstring_view::npos;
}

}  // namespace renodx::addons::dlss5::ngx_module
