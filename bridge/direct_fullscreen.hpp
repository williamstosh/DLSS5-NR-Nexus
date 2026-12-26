/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "../fg_xefg.hpp"
#include "../temporal_dxgi.hpp"
#include "fullscreen.hpp"
#include "identity.hpp"

namespace renodx::addons::dlss5::bridge {

// ReShade exposes the game's swap chain as well as chains created by output
// providers. Only a live, presenting game window may own the HWND policy.
class DirectFullscreen {
  using Event = reshade::addon_event;
  using Api = reshade::api::device_api;
  using Device = reshade::api::device;
  using Chain = reshade::api::swapchain;
  using Rect = reshade::api::rect;

  struct Source {
    Chain* chain;
    HWND window;
    uint32_t samples = 0;
  };
  static inline std::atomic_bool active_{false};
  static inline std::shared_mutex callbacks_;
  static inline std::mutex sources_mutex_;
  static inline std::vector<Source> sources_;
  static inline Chain* selected_ = nullptr;
  static inline HWND window_ = nullptr;
  static inline uint64_t last_seen_ = 0;

  static bool Internal() noexcept {
    return temporal_dxgi::internal_creation || fg::xefg::InProxyPresent();
  }

  static bool GameWindow(HWND window, bool creating_exclusive = false) noexcept {
    return SourcePresentation::SourceWindow(window, creating_exclusive) && GetAncestor(window, GA_ROOTOWNER) == window;
  }

  static bool Foreground(HWND window) noexcept {
    return GetForegroundWindow() == window && IsWindowVisible(window) && !IsIconic(window);
  }

  static bool PhysicalOutput(Chain* chain) noexcept {
    const auto api = chain->get_device()->get_api();
    if (api != Api::d3d11 && api != Api::d3d12) return false;
    // The application frontend forwards private data to the physical
    // output. Its own frame identity distinguishes the two. D3D12 on 7
    // can expose a command queue instead of a DXGI swap chain.
    auto* object = reinterpret_cast<IUnknown*>(chain->get_native());
    Microsoft::WRL::ComPtr<IDXGISwapChain> native;
    if (!object || FAILED(object->QueryInterface(IID_PPV_ARGS(&native)))) return true;
    uint32_t version = 0;
    UINT size = sizeof(version);
    if (FAILED(native->GetPrivateData(temporal_backend::NVIDIA_VFG_PHYSICAL_OUTPUT, &size, &version))
        || version != temporal_backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION) return false;
    temporal_backend::ApplicationFrameIdentityDxgi frame{};
    size = sizeof(frame);
    return FAILED(native->GetPrivateData(temporal_backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &frame))
        || size != sizeof(frame);
  }

  static void InitDevice(Device* device) noexcept {
    std::shared_lock lock(callbacks_);
    if (active_) Fullscreen::Device(device, true);
  }

  static void DestroyDevice(Device* device) noexcept {
    std::shared_lock lock(callbacks_);
    if (active_) Fullscreen::Device(device, false);
  }

  static bool Create(Api type, reshade::api::swapchain_desc& desc, void* hwnd) noexcept {
    if (!fullscreen_mode.load(std::memory_order_relaxed) || Internal()) return false;
    std::shared_lock lock(callbacks_);
    const auto window = static_cast<HWND>(hwnd);
    if (!active_ || !GameWindow(window, desc.fullscreen_state)) return false;
    // ShowWindow often follows CreateSwapChain. Do not require foreground
    // until another game window has actually started presenting.
    {
      std::lock_guard guard(sources_mutex_);
      if (window_ && window_ != window && !Foreground(window)) return false;
    }
    return Fullscreen::Create(type, desc, hwnd);
  }

  static void Init(Chain* chain, bool resize) noexcept {
    if (!chain) return;
    std::shared_lock lock(callbacks_);
    if (!active_ || !chain->get_device()) return;
    const auto window = static_cast<HWND>(chain->get_hwnd());
    if (Internal() || !GameWindow(window) || PhysicalOutput(chain)) {
      if (resize) Fullscreen::Release(chain, false);
      return;
    }
    Fullscreen::Init(chain, resize);
    std::lock_guard guard(sources_mutex_);
    const auto existing = std::ranges::find(sources_, chain, &Source::chain);
    if (existing != sources_.end()) {
      *existing = {chain, window};
      return;
    }
    try {
      sources_.push_back({chain, window});
      if (window_ == window) last_seen_ = GetTickCount64();
    } catch (...) {
      reshade::log::message(reshade::log::level::error, "NR fullscreen could not register a game swap chain.");
    }
  }

  static bool Set(Chain* chain, bool exclusive, void* monitor) noexcept {
    if (!fullscreen_mode.load(std::memory_order_relaxed) || !chain || Internal()) return false;
    std::shared_lock lock(callbacks_);
    if (!active_) return false;
    {
      std::lock_guard guard(sources_mutex_);
      const auto source = std::ranges::find(sources_, chain, &Source::chain);
      if (source == sources_.end() || !source->window || (selected_ && selected_ != chain
          && (source->window == window_ || !Foreground(source->window)))) return false;
    }
    return Fullscreen::Set(chain, exclusive, monitor);
  }

  static HWND Select(Chain* chain) noexcept {
    std::unique_lock lock(sources_mutex_, std::try_to_lock);
    if (!lock) return nullptr;
    const auto source = std::ranges::find(sources_, chain, &Source::chain);
    if (source == sources_.end() || !source->window) return nullptr;
    if (selected_ == chain) {
      if (sources_.size() > 1 && !(++source->samples & 7u)) last_seen_ = GetTickCount64();
      return window_;
    }
    if ((source->samples++ & 7u) || !Foreground(source->window)) return nullptr;
    const auto now = GetTickCount64();
    if (window_ == source->window && now - last_seen_ < 750) return nullptr;
    selected_ = chain;
    last_seen_ = now;
    window_ = source->window;
    return window_;
  }

  static void Present(reshade::api::command_queue* queue, Chain* chain,
                      const Rect*, const Rect*, uint32_t, const Rect*) noexcept {
    if (!fullscreen_mode.load(std::memory_order_relaxed) || !queue || !chain || Internal()) return;
    std::shared_lock lock(callbacks_);
    if (!active_ || queue->get_device() != chain->get_device()) return;
    if (const auto window = Select(chain)) Fullscreen::Present(chain, window);
  }

  static void Destroy(Chain* chain, bool resize) noexcept {
    std::shared_lock lock(callbacks_);
    if (!active_ || !chain) return;
    {
      std::lock_guard guard(sources_mutex_);
      const auto source = std::ranges::find(sources_, chain, &Source::chain);
      if (source == sources_.end()) return;
      // A failed Reset may never reinitialize the chain. Keep the identity
      // for its final Destroy, but do not route frames to the old HWND.
      if (resize) source->window = nullptr;
      else sources_.erase(source);
      if (selected_ == chain) {
        selected_ = nullptr;
        window_ = nullptr;
      }
    }
    Fullscreen::Release(chain, resize);
  }

 public:
  static void Attach(HMODULE host) noexcept {
    if (IsCarrierProcess() || active_) return;
    Fullscreen::Initialize(host);
    active_ = true;
    reshade::register_event<Event::init_device>(InitDevice);
    reshade::register_event<Event::destroy_device>(DestroyDevice);
    reshade::register_event<Event::create_swapchain>(Create);
    reshade::register_event<Event::init_swapchain>(Init);
    reshade::register_event<Event::set_fullscreen_state>(Set);
    reshade::register_event<Event::present>(Present);
    reshade::register_event<Event::destroy_swapchain>(Destroy);
  }

  static void Detach(bool terminating) noexcept {
    // Process termination can enter AddonUninit under the loader lock. The
    // host unregisters the add-on itself, with no waiting or HWND work here.
    if (!active_.exchange(false) || terminating) return;
    reshade::unregister_event<Event::destroy_swapchain>(Destroy);
    reshade::unregister_event<Event::present>(Present);
    reshade::unregister_event<Event::set_fullscreen_state>(Set);
    reshade::unregister_event<Event::init_swapchain>(Init);
    reshade::unregister_event<Event::create_swapchain>(Create);
    reshade::unregister_event<Event::destroy_device>(DestroyDevice);
    reshade::unregister_event<Event::init_device>(InitDevice);
    {
      std::unique_lock lock(callbacks_);
      for (const auto& source : sources_) Fullscreen::Release(source.chain, false);
      sources_.clear();
      selected_ = nullptr;
      window_ = nullptr;
    }
    Fullscreen::Shutdown();
  }
};

}  // namespace renodx::addons::dlss5::bridge
