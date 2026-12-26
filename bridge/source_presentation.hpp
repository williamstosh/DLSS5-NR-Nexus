/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d9.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>
#include <string_view>

#if __has_include(<include/reshade_api.hpp>)
#include <include/reshade_api.hpp>
#else
#include <reshade_api.hpp>
#endif

namespace renodx::addons::dlss5::bridge {

// Source-side requests only. Carrier pacing and the game's HWND styles are
// independent. ReShade shares a mutable descriptor between all add-ons.
struct SourcePresentation {
  using Api = reshade::api::device_api;

  bool windowed = false;
  UINT sync_interval = UINT32_MAX;

  static UINT ParseSwitch(std::string_view value) noexcept {
    if (!value.empty() && value.back() == '\0') value.remove_suffix(1);
    if (value == "0") return 0;
    if (value == "1") return 1;
    return UINT32_MAX;
  }

  static bool Dxgi(Api api) noexcept {
    return api == Api::d3d10 || api == Api::d3d11 || api == Api::d3d12;
  }

  bool Enabled() const noexcept { return windowed || sync_interval <= 1; }

  static bool SourceWindow(HWND window, bool creating_exclusive = false) noexcept {
    DWORD pid = 0;
    // Creation can precede ShowWindow. Do not use foreground or visibility
    // to choose a chain, or bind another chain to the first HWND seen.
    if (!window || !GetWindowThreadProcessId(window, &pid) || pid != GetCurrentProcessId()
        || GetAncestor(window, GA_ROOT) != window) return false;
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    const auto extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((style & WS_CHILD) || (extended & WS_EX_NOACTIVATE)) return false;
    // Some UE3 games temporarily set TOOLWINDOW alongside APPWINDOW on
    // their primary popup until CreateDevice returns. Only accept that
    // transition for an explicit exclusive request. Selection stays strict.
    return !(extended & WS_EX_TOOLWINDOW)
        || (creating_exclusive && (extended & WS_EX_APPWINDOW) && (style & WS_POPUP) && (style & WS_VISIBLE));
  }

  bool Modify(Api api, reshade::api::swapchain_desc& desc) const noexcept {
    constexpr auto target = reshade::api::resource_usage::render_target;
    if ((!Dxgi(api) && api != Api::d3d9) || (desc.back_buffer.usage & target) != target) return false;
    // Windowed D3D9 only permits DEFAULT, IMMEDIATE and ONE. ReShade also
    // exposes the game's explicit interval here, indistinguishable from an
    // earlier add-on override. Never silently replace either.
    if (api == Api::d3d9 && desc.sync_interval != UINT32_MAX && desc.sync_interval > 1) return false;
    bool changed = false;
    if (windowed && desc.fullscreen_state) {
      desc.fullscreen_state = false;
      desc.fullscreen_refresh_rate = 0;
      changed = true;
    }
    if (sync_interval <= 1 && desc.sync_interval == UINT32_MAX) {
      desc.sync_interval = sync_interval;
      changed = true;
    }
    return changed;
  }

  struct State {
    HRESULT result = E_NOINTERFACE;
    bool windowed = false;
    const char* interval = "unknown";
    SIZE back_buffer{};
  };

  template <class Swapchain>
  static State Observe9(Swapchain& chain) noexcept {
    D3DPRESENT_PARAMETERS parameters{};
    const auto result = chain.GetPresentParameters(&parameters);
    if (result != S_OK) return {result};
    const char* interval = "unknown";
    switch (parameters.PresentationInterval) {
      case D3DPRESENT_INTERVAL_DEFAULT: interval = "default"; break;
      case D3DPRESENT_INTERVAL_IMMEDIATE: interval = "0"; break;
      case D3DPRESENT_INTERVAL_ONE: interval = "1"; break;
      case D3DPRESENT_INTERVAL_TWO: interval = "2"; break;
      case D3DPRESENT_INTERVAL_THREE: interval = "3"; break;
      case D3DPRESENT_INTERVAL_FOUR: interval = "4"; break;
    }
    return {result, parameters.Windowed != FALSE, interval};
  }

  template <class Swapchain>
  static State ObserveDxgi(Swapchain& chain, HWND size_window = nullptr) noexcept {
    // The ReShade proxy can report the application's requested exclusive
    // mode. Only the underlying chain can attest to the actual mode. DXGI
    // supplies SyncInterval at Present, outside this descriptor.
    BOOL fullscreen = FALSE;
    const auto result = chain.GetFullscreenState(&fullscreen, nullptr);
    State state{result, result == S_OK && !fullscreen};
    if (state.windowed && size_window) {
      DXGI_SWAP_CHAIN_DESC desc{};
      if (chain.GetDesc(&desc) == S_OK && desc.Windowed && desc.OutputWindow == size_window
          && desc.BufferDesc.Width && desc.BufferDesc.Width <= UINT16_MAX
          && desc.BufferDesc.Height && desc.BufferDesc.Height <= UINT16_MAX) {
        state.back_buffer = {static_cast<LONG>(desc.BufferDesc.Width), static_cast<LONG>(desc.BufferDesc.Height)};
      }
    }
    return state;
  }

  static State Observe(Api api, uint64_t native, HWND size_window = nullptr) noexcept {
    if (!native) return {};
    if (api == Api::d3d9) {
      return Observe9(*reinterpret_cast<IDirect3DSwapChain9*>(static_cast<uintptr_t>(native)));
    }
    if (!Dxgi(api)) return {};
    // D3D12-on-7 can expose a downlevel command queue instead.
    auto* object = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(native));
    Microsoft::WRL::ComPtr<IDXGISwapChain> chain;
    const auto hr = object->QueryInterface(IID_PPV_ARGS(&chain));
    if (hr != S_OK) return {hr};
    return ObserveDxgi(*chain.Get(), size_window);
  }

  bool KeepWindowed(Api api, bool exclusive, State current) const noexcept {
    return windowed && exclusive && Dxgi(api) && current.result == S_OK && current.windowed;
  }
};

}  // namespace renodx::addons::dlss5::bridge
