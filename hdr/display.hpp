/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_6.h>
#include <icm.h>
#include <wrl/client.h>

#include <cmath>
#include <mutex>
#include <optional>
#include <vector>

#include "config.hpp"

namespace renodx::addons::dlss5::hdr {

using Microsoft::WRL::ComPtr;

// GetDesc1 reports the OS's effective color characteristics (including the
// active calibration when Windows applies it), not the raw calibration
// profile or a guarantee of measured panel luminance.
inline DisplayBrightness QueryDisplayBrightness(HWND window, IDXGIFactory1* factory) noexcept {
  DisplayBrightness brightness;
  try {
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    brightness.monitor = reinterpret_cast<uintptr_t>(monitor);
    if (!monitor) return brightness;
    DXGI_OUTPUT_DESC1 display{};
    if (factory != nullptr) {
      for (UINT adapter_index = 0; !display.Monitor; ++adapter_index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(adapter_index, &adapter))) break;
        for (UINT index = 0; ; ++index) {
          ComPtr<IDXGIOutput> candidate;
          if (FAILED(adapter->EnumOutputs(index, &candidate))) break;
          ComPtr<IDXGIOutput6> current;
          DXGI_OUTPUT_DESC1 desc{};
          if (SUCCEEDED(candidate.As(&current)) && SUCCEEDED(current->GetDesc1(&desc))
              && desc.AttachedToDesktop && desc.Monitor == monitor) {
            display = desc;
            break;
          }
        }
      }
    }
    brightness.hdr_active = display.Monitor && (display.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                               || display.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
    if (!brightness.hdr_active) return brightness;
    if (std::isfinite(display.MaxLuminance) && display.MaxLuminance > 0.f && display.MaxLuminance <= 10000.f) {
      brightness.peak_nits = static_cast<uint32_t>(std::lround(display.MaxLuminance));
    }
    if (std::isfinite(display.MaxFullFrameLuminance) && display.MaxFullFrameLuminance > 0.f) {
      brightness.fullscreen_nits = display.MaxFullFrameLuminance;
    }
    if (std::isfinite(display.MinLuminance) && display.MinLuminance >= 0.f) {
      brightness.minimum_nits = display.MinLuminance;
    }
    // Use the exact target path rather than the maximum across the desktop.
    // A cloned source can have ambiguous targets; leave white unavailable.
    for (unsigned retry = 0; retry < 2; ++retry) {
      UINT32 path_count = 0, mode_count = 0;
      if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) break;
      std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
      std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
      const auto result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                                             &mode_count, modes.data(), nullptr);
      if (result == ERROR_INSUFFICIENT_BUFFER) continue;
      if (result != ERROR_SUCCESS) break;
      unsigned matches = 0;
      DISPLAYCONFIG_PATH_INFO matched_path{};
      for (UINT32 i = 0; i < path_count; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                         paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS
            || wcscmp(source.viewGdiDeviceName, display.DeviceName) != 0) continue;
        ++matches;
        matched_path = paths[i];
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white),
                        paths[i].targetInfo.adapterId, paths[i].targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS) {
          brightness.sdr_white_nits = white.SDRWhiteLevel * .08f;
        }
      }
      if (matches != 1) {
        brightness.sdr_white_nits = 0.f;
      } else if (const HMODULE wcs = LoadLibraryExW(L"mscms.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        // Report an actual EXTENDED profile association, not its private
        // filename or an inferred claim that the player calibrated their panel.
        // The effective metadata above remains authoritative for rendering.
        const auto get_scope = reinterpret_cast<decltype(&ColorProfileGetDisplayUserScope)>(
            GetProcAddress(wcs, "ColorProfileGetDisplayUserScope"));
        const auto get_default = reinterpret_cast<decltype(&ColorProfileGetDisplayDefault)>(
            GetProcAddress(wcs, "ColorProfileGetDisplayDefault"));
        WCS_PROFILE_MANAGEMENT_SCOPE scope{};
        LPWSTR profile = nullptr;
        if (get_scope && get_default
            && SUCCEEDED(get_scope(matched_path.targetInfo.adapterId, matched_path.sourceInfo.id, &scope))
            && SUCCEEDED(get_default(scope, matched_path.targetInfo.adapterId, matched_path.sourceInfo.id,
                                     CPT_ICC, CPST_EXTENDED_DISPLAY_COLOR_MODE, &profile))
            && profile && *profile) {
          brightness.advanced_profile = scope == WCS_PROFILE_MANAGEMENT_SCOPE_CURRENT_USER
                                        ? ProfileScope::USER : ProfileScope::SYSTEM;
        }
        if (profile) LocalFree(profile);
        FreeLibrary(wcs);
      }
      break;
    }
  } catch (...) {
    // The display query is informational; retain the usable measurements.
  }
  return brightness;
}

// Match the existing dynamic FG display probe's one-second cadence, but
// query the OS exclusively on a worker after initial swapchain admission.
// The render path never waits for the worker or the display API.
class BrightnessProbe {
 public:
  BrightnessProbe(HWND window, const DisplayBrightness& initial) noexcept
      : window_(window), cached_(initial), next_ms_(GetTickCount64() + 1000) {}
  ~BrightnessProbe() {
    if (work_) {
      WaitForThreadpoolWorkCallbacks(work_, TRUE);
      CloseThreadpoolWork(work_);
    }
  }
  DisplayBrightness Read() noexcept {
    const auto now = GetTickCount64();
    if (window_ && now >= next_ms_) {
      next_ms_ = now + 1000;
      if (!queued_.exchange(true, std::memory_order_acq_rel)) {
        if (!work_) {
          work_ = CreateThreadpoolWork(+[](PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept {
            auto* probe = static_cast<BrightnessProbe*>(context);
            const auto monitor = MonitorFromWindow(probe->window_, MONITOR_DEFAULTTONULL);
            const bool invalidated = !probe->factory_ || !probe->factory_->IsCurrent();
            const auto now = GetTickCount64();
            if (invalidated || monitor != probe->monitor_ || now >= probe->refresh_white_ms_) {
              if (invalidated) {
                probe->factory_.Reset();
                CreateDXGIFactory1(IID_PPV_ARGS(&probe->factory_));
              }
              const auto sample = QueryDisplayBrightness(probe->window_, probe->factory_.Get());
              probe->monitor_ = monitor;
              // Windows may change the SDR white slider without invalidating
              // the factory; refresh it infrequently in that case.
              probe->refresh_white_ms_ = now + 30000;
              std::unique_lock lock(probe->mutex_);
              probe->sample_ = sample;
            }
            probe->queued_.store(false, std::memory_order_release);
          }, this, nullptr);
        }
        if (work_) SubmitThreadpoolWork(work_);
        else queued_.store(false, std::memory_order_release);
      }
    }
    if (std::shared_lock lock(mutex_, std::try_to_lock); lock.owns_lock() && sample_) cached_ = *sample_;
    return cached_;
  }
 private:
  HWND window_ = nullptr;
  DisplayBrightness cached_;
  uint64_t next_ms_ = 0;
  PTP_WORK work_ = nullptr;
  std::atomic_bool queued_{false};
  std::shared_mutex mutex_;
  std::optional<DisplayBrightness> sample_;
  ComPtr<IDXGIFactory1> factory_;
  HMONITOR monitor_ = nullptr;
  uint64_t refresh_white_ms_ = 0;
};

}  // namespace renodx::addons::dlss5::hdr
