/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

#include "../reshade_config.hpp"
#include "../temporal_fg_api.hpp"
#include "fullscreen_mode.hpp"
#include "official_dxgi/compat.hpp"
#include "source_borderless.hpp"
#include "source_presentation.hpp"
#include "vk_fullscreen.hpp"

namespace renodx::addons::dlss5::bridge {

// Both the direct add-on and the small source front end arbitrate their own
// game chains. Neither applies this policy to the carrier's output window.
class Fullscreen {
  using Type = reshade::api::device_api;
  using Chain = reshade::api::swapchain;
  using Mark = BOOL(WINAPI*)(const void*);
  using Read = BOOL(WINAPI*)(Chain*);
  using ReadD3D9 = std::optional<bool> (*)(Chain*) noexcept;
  using Policy = void(WINAPI*)(BOOL);
  using Select = BOOL(WINAPI*)(Chain*, HWND);
  using Level = reshade::log::level;
  static inline Mark mark_ = nullptr;
  using ReadWgl = BOOL(WINAPI*)(HWND);
  static inline ReadWgl read_wgl_ = nullptr;
  static inline Read read_ = nullptr;
  static inline Policy policy_ = nullptr;
  static inline Select select_ = nullptr;
  static inline bool frontend_ = false;
  static inline bool preserve_source_size_ = false;
  static inline bool configured_ = false;
  static inline bool official_ = false;
  static inline std::mutex devices_mutex_;
  static inline std::vector<reshade::api::device*> devices_;
  static inline std::atomic_uint32_t revision_{0};
  static inline constexpr char SECTION[] = "RenoDX.DLSS5";

  struct Observation {
    Chain* chain = nullptr;
    HWND window = nullptr;
    uint32_t revision = 0;
    bool eligible = false;
    bool recheck = false;
    bool scene_sr_fullscreen = false;
    uint64_t retry_display_at = 0;
    SIZE back_buffer{};
  };

  static bool Windowed(Observation& state, bool changed, ReadD3D9 read_d3d9, uint32_t mode) noexcept {
    auto* chain = state.chain;
    const auto window = state.window;
    if (!SourcePresentation::SourceWindow(window) || !chain->get_device()) return false;
    const auto type = chain->get_device()->get_api();
    if (type == Type::opengl) {
      if (mode == 1) return true;
      // Display-mode requests live in the WGL host, not in the swapchain.
      // Refresh this one receipt without sampling desktop modes every Present.
      if (read_wgl_) state.retry_display_at = GetTickCount64() + 250;
      return read_wgl_ && read_wgl_(window);
    }
    char message[300];
    if (type == Type::vulkan) {
      const auto vk = VulkanFullscreen::Read(chain);
      // A driver can revoke an application-controlled acquisition without
      // a set_fullscreen_state callback; Auto also observes actual WSI acquire receipts.
      if (vk.acquired || (mode == FULLSCREEN_AUTO && (vk.available || read_wgl_)) || (!changed && !vk.available)) {
        state.retry_display_at = GetTickCount64() + 250;
        if (!changed && vk.acquired) return false;
      }
      if (changed || mode != FULLSCREEN_AUTO) {
        std::snprintf(message, sizeof(message),
                      "NR-BRIDGE source_hwnd=%llu VulkanFullscreen available=%u requested=%u effective=%u "
                      "applied=%u acquired=%u blocked=%u result=%d",
                      static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)), unsigned(vk.available), vk.requested,
                      vk.effective, unsigned(vk.applied), unsigned(vk.acquired), unsigned(vk.blocked), vk.result);
        reshade::log::message(vk.acquired ? Level::warning : Level::info, message);
      }
      // A capability hint alone is not an exclusive transition.
      return !vk.acquired && (mode == 1 || (vk.available && vk.blocked && vk.intent)
                              || (read_wgl_ && read_wgl_(window)));
    }
    if (type != Type::d3d9 && !SourcePresentation::Dxgi(type)) return false;
    if (type == Type::d3d11) {
      auto* native = reinterpret_cast<IDXGISwapChain*>(static_cast<uintptr_t>(chain->get_native()));
      uint32_t marker = 0;
      UINT bytes = sizeof(marker);
      state.scene_sr_fullscreen = native && SUCCEEDED(native->GetPrivateData(
          temporal_backend::SCENE_SR_OUTPUT_FULLSCREEN_DXGI, &bytes, &marker)) && marker == 1;
    }
    const auto actual = SourcePresentation::Observe(type, chain->get_native(),
        (preserve_source_size_ || state.scene_sr_fullscreen) ? window : nullptr);
    state.back_buffer = actual.back_buffer;
    std::optional<bool> exclusive;
    if (read_) exclusive = read_(chain) != FALSE;
    if (official_ && SourcePresentation::Dxgi(type) && official_dxgi::Attached(chain)) {
      exclusive = official_dxgi::Read(chain);
    } else if (type == Type::d3d9 && read_d3d9) {
      if (const auto value = read_d3d9(chain)) exclusive = value;
    }
    if (state.scene_sr_fullscreen) {
      auto* native = reinterpret_cast<IDXGISwapChain*>(static_cast<uintptr_t>(chain->get_native()));
      uint32_t accepted = 0;
      UINT bytes = sizeof(accepted);
      if (native && native->GetPrivateData(temporal_backend::SCENE_SR_VIRTUAL_FULLSCREEN_DXGI, &bytes, &accepted) == S_OK) {
        exclusive = accepted != 0;
      }
    }
    std::snprintf(message, sizeof(message),
                  "NR-BRIDGE source_hwnd=%llu NRFullscreenMode=%u native_windowed=%s virtual_exclusive=%s hr=%08lx",
                  static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)),
                  mode, actual.result != S_OK ? "unknown" : actual.windowed ? "1" : "0",
                  exclusive ? (*exclusive ? "1" : "0") : "unavailable", actual.result);
    const bool eligible = actual.result == S_OK && actual.windowed && (mode == 1 || exclusive.value_or(false) || state.scene_sr_fullscreen);
    reshade::log::message(actual.result == S_OK ? Level::info : Level::warning, message);
    // This callback runs under ReShade's graphics lock. Only identify the
    // selected chain here. The host decides whether this Present can safely
    // leave exclusive mode after all callbacks return.
    if (changed && actual.result == S_OK && !actual.windowed && SourcePresentation::Dxgi(type)) {
      state.recheck = select_ ? select_(chain, window) != FALSE : (official_ && official_dxgi::Select(chain, window));
    }
    return eligible;
  }

 public:
  static void Initialize(HMODULE host, bool frontend = false, bool preserve_source_size = false) noexcept {
    frontend_ = frontend;
    preserve_source_size_ = frontend && preserve_source_size;
    mark_ = std::bit_cast<Mark>(GetProcAddress(host, "ReShadeNexusVirtualFullscreenV1"));
    read_wgl_ = std::bit_cast<ReadWgl>(GetProcAddress(host, "ReShadeNexusWglExclusiveV1"));
    read_ = std::bit_cast<Read>(GetProcAddress(host, "ReShadeNexusReadVirtualFullscreenV1"));
    policy_ = std::bit_cast<Policy>(GetProcAddress(host, "ReShadeNexusSetFullscreenPolicyV1"));
    vulkan_wsi::UseOfficialHost(host);
    official_ = official_dxgi::Initialize(host);
    select_ = std::bit_cast<Select>(GetProcAddress(host, "ReShadeNexusSelectFullscreenV1"));
    char value[32]{};
    size_t length = sizeof(value);
    configured_ = configuration::Get(nullptr, SECTION, FULLSCREEN_KEY, value, &length);
    std::string_view text(value, (std::min)(length, sizeof(value)));
    if (!text.empty() && text.back() == '\0') text.remove_suffix(1);
    Mode(!configured_ || text == "2" ? FULLSCREEN_AUTO : text == "1" ? 1u : 0u);
  }

  static bool Configured() noexcept { return configured_; }
  static void BindWgl(ReadWgl read) noexcept { if (read) read_wgl_ = read; }
  static bool ConvertsExclusive() noexcept { return fullscreen_mode.load(std::memory_order_acquire) != 0; }
  static bool Forced() noexcept { return fullscreen_mode.load(std::memory_order_acquire) == 1; }
  static void MarkD3D9Upgrade(uint32_t& version) noexcept {
    if (mark_) mark_(&version);
  }

  static void Device(reshade::api::device* device, bool init) noexcept {
    if (!device || device->get_api() != Type::vulkan) return;
    std::lock_guard lock(devices_mutex_);
    if (init) {
      if (std::find(devices_.begin(), devices_.end(), device) != devices_.end()) return;
      try {
        devices_.push_back(device);
      } catch (...) {
        return;
      }
      VulkanFullscreen::SetPolicy(device, frontend_, fullscreen_mode.load());
    } else if (std::erase(devices_, device)) {
      VulkanFullscreen::SetPolicy(device, frontend_, 0);
    }
  }

  static void Mode(uint32_t mode) noexcept {
    if (mode > FULLSCREEN_AUTO) return;
    std::lock_guard lock(devices_mutex_);
    if (policy_) policy_(mode != 0);
    if (official_) official_dxgi::Mode(mode != 0);
    fullscreen_mode.store(mode, std::memory_order_release);
    for (auto* device : devices_) VulkanFullscreen::SetPolicy(device, frontend_, mode);
    revision_.fetch_add(1, std::memory_order_release);
    if (!mode) SourceBorderless::Select(nullptr, nullptr);
  }

  static bool Create(Type type, reshade::api::swapchain_desc& desc, void* window) noexcept {
    if (official_) official_dxgi::Create(type, desc, window, false);
    if (!ConvertsExclusive() || !desc.fullscreen_state || (type != Type::d3d9 && !SourcePresentation::Dxgi(type))
        || !SourcePresentation::SourceWindow(static_cast<HWND>(window), true)) return false;
    auto request = desc;
    // D3D9 has no windowed TWO/THREE/FOUR. Preserve synchronized presentation
    // and disclose this fallback rather than submit invalid parameters.
    const bool adjust = type == Type::d3d9 && request.sync_interval >= 2 && request.sync_interval <= 4;
    if (adjust) request.sync_interval = 1;
    if (!SourcePresentation{.windowed = true}.Modify(type, request)) return false;
    if (official_) official_dxgi::Create(type, desc, window, true);
    desc = request;
    if (adjust) reshade::log::message(Level::warning, "NR-BRIDGE windowed D3D9 requires interval ONE for synchronized Present.");
    if (mark_) mark_(&desc);
    return true;
  }

  static void Init(Chain* chain, bool resize) noexcept {
    if (official_ && SourcePresentation::Dxgi(chain->get_device()->get_api())) {
      const bool attached = official_dxgi::Init(chain, resize);
      reshade::log::message(attached ? Level::info : Level::warning,
                            attached ? "NR-BRIDGE DXGI proxy attached" : "NR-BRIDGE DXGI proxy unavailable");
    }
  }

  static bool Set(Chain* chain, bool exclusive, void*) noexcept {
    if (!ConvertsExclusive() || !chain || !chain->get_device()) return false;
    const auto type = chain->get_device()->get_api();
    if (type == Type::vulkan) {
      // Only WSI knows the VkResult. A notification invalidates the last
      // observation but cannot confirm or consume the driver's request.
      revision_.fetch_add(1, std::memory_order_release);
      return false;
    }
    if (!SourcePresentation::Dxgi(type) || !SourcePresentation::SourceWindow(static_cast<HWND>(chain->get_hwnd()))) return false;
    revision_.fetch_add(1, std::memory_order_release);
    IDXGISwapChain* scene_frontend = nullptr;
    if (type == Type::d3d11) {
      auto* native = reinterpret_cast<IDXGISwapChain*>(static_cast<uintptr_t>(chain->get_native()));
      uint32_t marker = 0;
      UINT bytes = sizeof(marker);
      if (native && SUCCEEDED(native->GetPrivateData(temporal_backend::SCENE_SR_FRONTEND_DXGI, &bytes, &marker))
          && marker == 1) {
        scene_frontend = native;
        const uint32_t original_fullscreen = exclusive;
        native->SetPrivateData(temporal_backend::SCENE_SR_OUTPUT_FULLSCREEN_DXGI, sizeof(original_fullscreen), &original_fullscreen);
      }
    }
    // The official host reports the consumed game's request through
    // GetFullscreenState and GetDesc. Its GetFullscreenDesc forwards directly
    // to our independent physical frontend, which needs the same receipt.
    // Keep the physical observation separate from that virtual description.
    bool scene_virtual = false;
    if (scene_frontend) {
      const auto actual = SourcePresentation::Observe(type, chain->get_native());
      scene_virtual = exclusive && actual.result == S_OK && actual.windowed;
      const uint32_t virtual_fullscreen = scene_virtual;
      scene_frontend->SetPrivateData(temporal_backend::SCENE_SR_VIRTUAL_FULLSCREEN_DXGI,
                                     sizeof(virtual_fullscreen), &virtual_fullscreen);
    }
    // ReShade also emits notifications on initialization. Only a matching
    // live dispatch can mark a request and verify the native state change.
    if (!exclusive) return false;
    if (mark_ && mark_(chain)) return true;
    if (official_ && official_dxgi::Set(chain, exclusive)) return true;
    if (scene_virtual) return true;
    return SourcePresentation{.windowed = true}.KeepWindowed(type, true, SourcePresentation::Observe(type, chain->get_native()));
  }

  static void Present(Chain* chain, HWND window, ReadD3D9 read_d3d9 = nullptr) noexcept {
    const auto mode = fullscreen_mode.load(std::memory_order_acquire);
    if (!mode || !chain || !window) return;
    // A native GetFullscreenState on every frame serializes some DXGI
    // drivers. Refresh after a real request, reset, window or mode change.
    static thread_local Observation last;
    const auto revision = revision_.load(std::memory_order_acquire);
    const bool changed = last.chain != chain || last.window != window || last.revision != revision;
    const bool refresh = changed || last.recheck || (last.retry_display_at && GetTickCount64() >= last.retry_display_at);
    if (refresh) {
      last = {.chain = chain, .window = window, .revision = revision};
      last.eligible = Windowed(last, changed, read_d3d9, mode);
    }
    if (!last.eligible) {
      // An ordinary Auto window has no pending style work between observations.
      if (refresh) SourceBorderless::Select(nullptr, nullptr);
      return;
    }
    if (!ConvertsExclusive()) return;
    const bool preserve_size = (preserve_source_size_ || last.scene_sr_fullscreen)
        && SourcePresentation::Dxgi(chain->get_device()->get_api());
    if (const auto change = SourceBorderless::Select(chain, window, preserve_size, last.back_buffer)) {
      const auto& r = *change;
      char message[576];
      std::snprintf(message, sizeof(message),
                    "NR-BRIDGE source_hwnd=%llu SourceBorderless=1 original=%ld,%ld,%ld,%ld "
                    "target=%ld,%ld,%ld,%ld client=%ld,%ld,%ld,%ld hr=%08lx action=%s dpi=%u "
                    "positioned=%u cursor=%s clip=%ld,%ld,%ld,%ld step=%s constrained=%u "
                    "styles=%08lx/%08lx attempted_client=%ld,%ld,%ld,%ld size_scoped=%u size_observed=%u size_filtered=%u",
                    static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r.window)),
                    r.original.left, r.original.top, r.original.right, r.original.bottom,
                    r.target.left, r.target.top, r.target.right, r.target.bottom,
                    r.client.left, r.client.top, r.client.right, r.client.bottom, r.result, r.reason, r.dpi,
                    unsigned(r.positioned), r.clip, r.cursor_clip.left, r.cursor_clip.top, r.cursor_clip.right, r.cursor_clip.bottom,
                    r.step, unsigned(r.constrained), r.observed_style, r.observed_extended,
                    r.observed_client.left, r.observed_client.top, r.observed_client.right, r.observed_client.bottom,
                    unsigned(r.size_scoped), unsigned(r.size_observed), unsigned(r.size_filtered));
      reshade::log::message(r.result == S_OK ? Level::info : Level::warning, message);
    }
    if (!ConvertsExclusive()) SourceBorderless::Select(nullptr, nullptr);
  }

  static void Release(Chain* chain, bool resize) noexcept {
    if (official_) official_dxgi::Release(chain, resize);
    revision_.fetch_add(1, std::memory_order_release);
    SourceBorderless::Release(chain, resize);
  }

  static void Shutdown() noexcept {
    {
      std::lock_guard lock(devices_mutex_);
      if (policy_) policy_(FALSE);
      policy_ = nullptr;
      for (auto* device : devices_) VulkanFullscreen::SetPolicy(device, frontend_, 0);
      devices_.clear();
    }
    SourceBorderless::Shutdown();
    if (official_) official_dxgi::Shutdown();
    official_ = false;
    mark_ = nullptr;
    read_ = nullptr;
    read_wgl_ = nullptr;
    select_ = nullptr;
  }
};

}  // namespace renodx::addons::dlss5::bridge
