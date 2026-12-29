/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_6.h>
#include <icm.h>
#include <wrl/client.h>

#include <cmath>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <vector>

#include "config.hpp"

namespace renodx::addons::dlss5::hdr {

using Microsoft::WRL::ComPtr;

// The physical swapchain's DXGI output is authoritative after creation.
// A window-only lookup before creation is provisional and cannot distinguish
// conflicting output descriptions for the same desktop monitor.
inline bool SameDisplayDescription(const DXGI_OUTPUT_DESC1& a, const DXGI_OUTPUT_DESC1& b) noexcept {
  return a.Monitor == b.Monitor && wcscmp(a.DeviceName, b.DeviceName) == 0
      && a.ColorSpace == b.ColorSpace && a.AttachedToDesktop == b.AttachedToDesktop
      && a.MaxLuminance == b.MaxLuminance && a.MaxFullFrameLuminance == b.MaxFullFrameLuminance
      && a.MinLuminance == b.MinLuminance;
}

inline std::optional<DXGI_OUTPUT_DESC1> DescribeDisplayOutput(IDXGIOutput* output) noexcept {
  ComPtr<IDXGIOutput6> current;
  DXGI_OUTPUT_DESC1 desc{};
  if (!output || FAILED(output->QueryInterface(IID_PPV_ARGS(&current)))
      || FAILED(current->GetDesc1(&desc)) || !desc.Monitor) return {};
  return desc;
}

inline std::optional<DXGI_OUTPUT_DESC1> DescribeWindowOutput(HWND window, IDXGIFactory1* factory) noexcept {
  const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
  if (!monitor || !factory) return {};
  std::optional<DXGI_OUTPUT_DESC1> selected;
  for (UINT adapter_index = 0; ; ++adapter_index) {
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapters1(adapter_index, &adapter))) break;
    for (UINT index = 0; ; ++index) {
      ComPtr<IDXGIOutput> candidate;
      if (FAILED(adapter->EnumOutputs(index, &candidate))) break;
      const auto desc = DescribeDisplayOutput(candidate.Get());
      if (!desc || !desc->AttachedToDesktop || desc->Monitor != monitor) continue;
      if (selected && !SameDisplayDescription(*selected, *desc)) return {};
      selected = desc;
    }
  }
  return selected;
}

inline std::optional<DXGI_OUTPUT_DESC1> InitialDisplayDescription(
    const std::optional<DXGI_OUTPUT_DESC1>& window, const std::optional<DXGI_OUTPUT_DESC1>& restriction) noexcept {
  // RestrictToOutput is a conditional presentation restriction, not proof
  // the game is currently scanning out there. Prefer agreement with the
  // current window, and revalidate when the real swapchain exists.
  if (restriction && (!window || restriction->Monitor == window->Monitor)) return restriction;
  return window;
}

inline ComPtr<IDXGIOutput> SwapchainDisplayOutput(IDXGISwapChain* application) noexcept {
  if (!application) return {};
  ComPtr<IDXGIOutput> output;
  BOOL fullscreen = FALSE;
  if (SUCCEEDED(application->GetFullscreenState(&fullscreen, &output)) && fullscreen && output) return output;
  output.Reset();
  if (FAILED(application->GetContainingOutput(&output))) return {};
  return output;
}

// GetDesc1 reports the OS's effective color characteristics (including the
// active calibration when Windows applies it), not raw measured panel luminance.
inline DisplayBrightness QueryDisplayBrightness(const DXGI_OUTPUT_DESC1& display) noexcept {
  DisplayBrightness brightness{.monitor = reinterpret_cast<uintptr_t>(display.Monitor)};
  try {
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

inline DisplayBrightness QueryDisplayBrightness(HWND window, IDXGIFactory1* factory) noexcept {
  const auto display = DescribeWindowOutput(window, factory);
  return display ? QueryDisplayBrightness(*display) : DisplayBrightness{};
}

// This belongs to the output's existing Record/generation and RetireBuffers
// lifecycle. A move or Windows HDR settings change need not recreate buffers,
// so keep a low-frequency actual-output observation while the output is used.
// Callback state outlives retirement; no callback join or DXGI display query
// is needed on the render/resize/destruction thread.
class BrightnessProbe {
  struct State {
    std::atomic_bool pending{false}, rebind{false};
    std::atomic_uint64_t epoch{0}, version{0};
    std::mutex mutex;
    DisplayBrightness sample;
    std::optional<DXGI_OUTPUT_DESC1> description;
    ComPtr<IDXGIFactory1> factory;
    uint64_t refresh_ms = 0, sampled_epoch = 0, published_epoch = 0;
  };

  struct Request {
    std::shared_ptr<State> state;
    HWND window;
    HMONITOR bound_monitor;
    ComPtr<IDXGIOutput> output;
    bool physical;
    uint64_t epoch;
  };

 public:
  BrightnessProbe(HWND window, const DisplayBrightness& initial)
      : window_(window), cached_(initial), state_(std::make_shared<State>()) {}

  bool HasSample() const noexcept { return state_->version.load(std::memory_order_acquire) != 0; }

  void Invalidate() noexcept {
    state_->epoch.fetch_add(1, std::memory_order_acq_rel);
    next_ms_ = 0;
    needs_output_ = true;
  }

  DisplayBrightness Read(IDXGISwapChain* application = nullptr, uint64_t generation = 0) noexcept {
    if (application != application_ || generation != generation_) {
      application_ = application;
      generation_ = generation;
      Invalidate();
    }
    if (state_->rebind.load(std::memory_order_acquire)
        && state_->rebind.exchange(false, std::memory_order_acq_rel)) {
      Invalidate();
    }
    const auto now = GetTickCount64();
    if (application && !output_ && now >= next_rebind_ms_) needs_output_ = true;
    if (needs_output_) {
      // Existing source/resize generation or the worker's observed display
      // change. Query the owning physical chain at this boundary only; an
      // output reference, unlike a swapchain reference, cannot defer replacing
      // the application's flip chain while the worker is still running.
      bound_monitor_ = MonitorFromWindow(window_, MONITOR_DEFAULTTONULL);
      output_ = SwapchainDisplayOutput(application);
      next_rebind_ms_ = now + 1000;
      needs_output_ = false;
    }
    if (window_ && now >= next_ms_ && !state_->pending.exchange(true, std::memory_order_acq_rel)) {
      auto* request = new (std::nothrow) Request{
          .state = state_, .window = window_, .bound_monitor = bound_monitor_,
          .output = output_, .physical = application != nullptr,
          .epoch = state_->epoch.load(std::memory_order_acquire)};
      if (request && TrySubmitThreadpoolCallback(+[](PTP_CALLBACK_INSTANCE, void* context) noexcept {
            std::unique_ptr<Request> request(static_cast<Request*>(context));
            auto& state = *request->state;
            std::optional<DXGI_OUTPUT_DESC1> description;
            const auto monitor = MonitorFromWindow(request->window, MONITOR_DEFAULTTONULL);
            const bool changed_window = request->physical && monitor != request->bound_monitor;
            const bool changed_adapters = state.factory && !state.factory->IsCurrent();
            if (!state.factory || changed_adapters) {
              state.factory.Reset();
              CreateDXGIFactory1(IID_PPV_ARGS(&state.factory));
            }
            if (request->physical) {
              description = DescribeDisplayOutput(request->output.Get());
              // Window moves and adapter topology changes are not necessarily
              // buffer-generation changes. Rebind at the next owner event.
              if (changed_window || changed_adapters) {
                if (request->epoch == state.epoch.load(std::memory_order_acquire)) {
                  state.rebind.store(true, std::memory_order_release);
                }
                state.pending.store(false, std::memory_order_release);
                return;
              }
            }
            // GetContainingOutput is limited to the swapchain's adapter.
            // A hybrid-GPU bridge can render on an adapter with no attached
            // desktop output while the original HWND scans out elsewhere.
            if (!description) {
              description = DescribeWindowOutput(request->window, state.factory.Get());
            }
            const auto now = GetTickCount64();
            const bool changed = bool(description) != bool(state.description)
                || (description && !SameDisplayDescription(*description, *state.description));
            if (changed || request->epoch != state.sampled_epoch || now >= state.refresh_ms) {
              const auto sample = description ? QueryDisplayBrightness(*description) : DisplayBrightness{};
              if (request->epoch == state.epoch.load(std::memory_order_acquire)) {
                state.description = description;
                state.sampled_epoch = request->epoch;
                state.refresh_ms = now + 30000;
                std::unique_lock lock(state.mutex);
                state.sample = sample;
                state.published_epoch = request->epoch;
                state.version.fetch_add(1, std::memory_order_release);
              }
            }
            state.pending.store(false, std::memory_order_release);
          }, request, nullptr)) {
        next_ms_ = now + 1000;
      } else {
        delete request;
        next_ms_ = now + 1000;
        state_->pending.store(false, std::memory_order_release);
      }
    }
    const auto version = state_->version.load(std::memory_order_acquire);
    if (version != version_) {
      if (std::unique_lock lock(state_->mutex, std::try_to_lock); lock.owns_lock()) {
        if (state_->published_epoch == state_->epoch.load(std::memory_order_acquire)) {
          cached_ = state_->sample;
        }
        version_ = state_->version.load(std::memory_order_acquire);
      }
    }
    return cached_;
  }

 private:
  HWND window_ = nullptr;
  DisplayBrightness cached_;
  std::shared_ptr<State> state_;
  IDXGISwapChain* application_ = nullptr;  // Identity only, never retained or dereferenced after Record.
  ComPtr<IDXGIOutput> output_;
  HMONITOR bound_monitor_ = nullptr;
  bool needs_output_ = false;
  uint64_t next_ms_ = 0, next_rebind_ms_ = 0, generation_ = 0, version_ = 0;
};

}  // namespace renodx::addons::dlss5::hdr
