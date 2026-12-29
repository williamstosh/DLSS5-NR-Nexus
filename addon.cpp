/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#if defined(RENODX_DLSS5_DEBUG)
// Debug variant: enable ReShade-side utils debug logging alongside the
// addon's own trace log + crash dumps (see debug.hpp).
#define DEBUG_LEVEL_2
#else
#define DEBUG_LEVEL_0
#endif

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <vector>

#include "brand.h"
#include "dlssnr.hpp"

#include "bridge/direct_fullscreen.hpp"
#include "bridge/host_shutdown.hpp"
#include "lastgasp.hpp"
#include "output_framerate.hpp"
#include "scene_database.hpp"

namespace {
namespace nr = renodx::addons::dlss5;

bool addon_registered = false;

void BindCarrierRules(HMODULE, bool ready) noexcept {
  namespace rules = nr::scene_feed::database;
  using Bind = void(WINAPI*)(rules::Exchange) noexcept;
  const auto bind = std::bit_cast<Bind>(GetProcAddress(GetModuleHandleW(nullptr), "NexusBindCarrierSceneRulesV1"));
  if (bind) bind(ready ? rules::host::Dispatch : nullptr);
}

void WINAPI ExchangeReading(uint32_t size, nr::scene_feed::MotionReading* read,
                            const nr::scene_feed::MotionReading* proven) noexcept {
  if (size == sizeof(*read) && !nr::internal::shutting_down.load(std::memory_order_acquire)) {
    nr::scene_feed::motion_config.Exchange(read, proven);
  }
}

void ObserveOutputInit(reshade::api::swapchain* swapchain, bool resize) {
  if (swapchain == nullptr) return;
  auto* device = swapchain->get_device();
  if (device == nullptr || (device->get_api() != reshade::api::device_api::d3d12
      && device->get_api() != reshade::api::device_api::d3d11)) return;
  nr::internal::GuardHook([&] {
    std::vector<uintptr_t> back_buffers;
    const auto count = swapchain->get_back_buffer_count();
    back_buffers.reserve(count);
    for (uint32_t index = 0; index < count; ++index) {
      const auto resource = swapchain->get_back_buffer(index);
      const auto buffer = static_cast<uintptr_t>(resource.handle);
      if (resize && index == 0 && buffer && device->get_api() == reshade::api::device_api::d3d11
          && nr::internal::video::SceneSrAttached(reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()))) {
        const auto desc = device->get_resource_desc(resource);
        nr::scene_feed::engine::NativeSourceResized(reinterpret_cast<uintptr_t>(swapchain), desc.texture.width, desc.texture.height);
      }
      back_buffers.push_back(buffer);
      const auto canonical = reinterpret_cast<uintptr_t>(
          renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(buffer)));
      if (canonical != 0 && canonical != buffer) {
        back_buffers.push_back(canonical);
      }
    }
    const auto native_swapchain = renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(swapchain->get_native()));
    const auto native_device = renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(device->get_native()));
    nr::output_framerate::RegisterPresentOutput(reinterpret_cast<uintptr_t>(swapchain),
        reinterpret_cast<uintptr_t>(native_device), reinterpret_cast<uintptr_t>(native_swapchain), back_buffers,
        reinterpret_cast<uintptr_t>(swapchain->get_hwnd()));
  });
}

void ObserveOutputPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
    const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  if (queue == nullptr || swapchain == nullptr || queue->get_device() != swapchain->get_device()
      || swapchain->get_back_buffer_count() == 0 || nr::fg::xefg::InProxyPresent()) return;
  const auto identity = nr::output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain),
      static_cast<uintptr_t>(swapchain->get_current_back_buffer().handle));
  // A Native SDK can forward ordinary Presents while Off. The observer
  // rejects this output only once its actual Native route owns the cadence.
  nr::output_framerate::ObservePresent(identity, nr::output_framerate::NowNs());
}

void ObserveOutputDestroy(reshade::api::swapchain* swapchain, bool resize) {
  // The actual Scene Feed frontend keeps physical output ownership through
  // its application-buffer resize, just as the source Bridge does.
  if (!resize || !nr::internal::video::SceneSrAttached(reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()))) {
    nr::scene_feed::engine::Release(reinterpret_cast<uintptr_t>(swapchain));
  }
  nr::output_framerate::DestroyPresentOutput(reinterpret_cast<uintptr_t>(swapchain));
}

bool RegisterAddon(HMODULE module, HMODULE reshade_module = nullptr) {
  if (!reshade::register_addon(module, reshade_module)) {
    // The SDK can fail ImGui setup after ReShade has accepted the registration.
    reshade::unregister_addon(module, reshade_module);
    return false;
  }
  nr::scene_feed::motion_config.Load();
  nr::scene_feed::exchange_motion_reading = ExchangeReading;
  reshade::register_event<reshade::addon_event::init_swapchain>(ObserveOutputInit);
  reshade::register_event<reshade::addon_event::present>(ObserveOutputPresent);
  reshade::register_event<reshade::addon_event::destroy_swapchain>(ObserveOutputDestroy);
  nr::presentmon::client::Attach(module);
  addon_registered = true;
  return true;
}
}  // namespace

#if defined(NR_NEXUS_IME_DIAGNOSTICS)
#include "tests/ime_trace.hpp"
#endif

extern "C" __declspec(dllexport) constexpr const char* NAME = NR_NEXUS_ADDON_NAME;
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = NR_NEXUS_DESCRIPTION;

extern "C" __declspec(dllexport) void WINAPI NexusCarrierMotionReadingV1(
    uint32_t size, nr::scene_feed::MotionReading* read, const nr::scene_feed::MotionReading* proven) noexcept {
  if (nr::bridge::IsCarrierProcess()) ExchangeReading(size, read, proven);
}
static_assert(std::is_same_v<decltype(&NexusCarrierMotionReadingV1), nr::scene_feed::ExchangeMotionReading>);

extern "C" __declspec(dllexport) BOOL WINAPI NexusQueryCarrierOutputV1(
    uint32_t size, uint32_t width, uint32_t height, nr::bridge::OutputRequest* output) noexcept {
  if (!output || size != sizeof(*output) || !width || !height || !nr::bridge::IsCarrierProcess()
      || nr::internal::shutting_down.load(std::memory_order_acquire)) return FALSE;
  const auto frame = nr::bridge::ReadSourceIdentity();
  if (!frame || frame->publisher_thread != GetCurrentThreadId()) return FALSE;
  RECT client{};
  if (!GetClientRect(reinterpret_cast<HWND>(frame->output_window), &client) || client.right <= 0 || client.bottom <= 0) {
    return FALSE;
  }
  nr::bridge::OutputRequest value;
  if (nr::internal::hooks_enabled.load(std::memory_order_acquire)) {
    value.video = nr::sr::video::mode.load(std::memory_order_relaxed);
    if (nr::internal::video::CarrierSrRequested()
        && nr::sr::video::CanPresentSr(width, height, client.right, client.bottom, nr::sr::AllowPresentDlaa())) value.video = 3;
    value.hdr = nr::hdr::Requested();
    if (nr::internal::RequestedIndependentFgEnabled()) {
      const auto pending = nr::internal::pending_fg_startup_algorithm.load(std::memory_order_acquire);
      const auto engine = pending == UINT32_MAX ? nr::internal::independent_dxgi_backend.load(std::memory_order_acquire)
                                               : nr::internal::independent_fg_startup_engine.load(std::memory_order_acquire);
      value.fg = engine + 1;
      if (engine == nr::internal::kDlssMfgEngine) {
        const auto model = pending == UINT32_MAX ? nr::internal::dlss_mfg_model.load(std::memory_order_acquire)
                                                 : nr::internal::dlss_mfg_startup.load(std::memory_order_acquire).model;
        value.model = static_cast<uint16_t>(model);
        if (model == nr::ui::independent_fg_panel::kDlssMfgFrayxelModel) {
          value.quality = static_cast<uint16_t>(nr::internal::independent_frayxel_quality.load(std::memory_order_acquire));
        }
      }
    }
  }
  *output = value;
  return TRUE;
}
static_assert(std::is_same_v<decltype(&NexusQueryCarrierOutputV1), nr::bridge::QueryOutput>);

extern "C" __declspec(dllexport) UINT WINAPI NexusQueryCarrierQueueLimitV1() noexcept {
  if (!nr::bridge::IsCarrierProcess() || nr::internal::shutting_down.load(std::memory_order_acquire)) return 0;
  const auto frame = nr::bridge::ReadSourceIdentity();
  if (!frame || frame->publisher_thread != GetCurrentThreadId()) return 0;
  return nr::internal::carrier_queue_limit.load(std::memory_order_relaxed);
}
static_assert(std::is_same_v<decltype(&NexusQueryCarrierQueueLimitV1), nr::bridge::QueryQueueLimit>);

extern "C" __declspec(dllexport) nr::bridge::CarrierMenuState WINAPI NexusExchangeCarrierMenuV1(
    nr::bridge::CarrierMenuCommand command) noexcept {
  if (!nr::bridge::IsCarrierProcess() || nr::internal::shutting_down.load(std::memory_order_acquire)) {
    return nr::bridge::CarrierMenuState::CLOSED;
  }
  const auto frame = nr::bridge::ReadSourceIdentity();
  if (!frame || frame->publisher_thread != GetCurrentThreadId()) return nr::bridge::CarrierMenuState::CLOSED;
  return nr::internal::ExchangeCarrierMenu(command);
}
static_assert(std::is_same_v<decltype(&NexusExchangeCarrierMenuV1), nr::bridge::ExchangeCarrierMenu>);

extern "C" __declspec(dllexport) BOOL WINAPI NexusBeginCarrierOutputV1(
    uint32_t size, const nr::bridge::OutputRequest* request, IDXGISwapChain3* previous, ID3D12CommandQueue* queue) noexcept {
  if (size != sizeof(*request) || !request || !nr::bridge::IsCarrierProcess()) return FALSE;
  const bool accepted = nr::internal::BeginCarrierOutputRebind(previous, queue, request->fg, request->model);
#if defined(NR_NEXUS_DEV_CONTROL)
  char text[128];
  std::snprintf(text, sizeof(text), "Carrier output rebind begin fg=%u model=%u accepted=%u",
                request->fg, unsigned(request->model), unsigned(accepted));
  reshade::log::message(reshade::log::level::info, text);
#endif
  return accepted;
}

extern "C" __declspec(dllexport) BOOL WINAPI NexusEndCarrierOutputV1(IDXGISwapChain3* created) noexcept {
  if (!nr::bridge::IsCarrierProcess()) return FALSE;
  const bool installed = nr::internal::EndCarrierOutputRebind(created);
#if defined(NR_NEXUS_DEV_CONTROL)
  char text[96];
  std::snprintf(text, sizeof(text), "Carrier output rebind end created=%u installed=%u",
                unsigned(created != nullptr), unsigned(installed));
  reshade::log::message(reshade::log::level::info, text);
#endif
  return installed;
}
static_assert(std::is_same_v<decltype(&NexusBeginCarrierOutputV1), nr::bridge::BeginOutput>);
static_assert(std::is_same_v<decltype(&NexusEndCarrierOutputV1), nr::bridge::EndOutput>);

extern "C" __declspec(dllexport) BOOL WINAPI NexusQueryCarrierDirectV1(
    uint32_t size, IDXGISwapChain3* application, nr::bridge::DirectStamp* stamp) noexcept {
  if (!application || !stamp || size != sizeof(*stamp) || !nr::bridge::IsCarrierProcess()
      || nr::internal::shutting_down.load(std::memory_order_acquire) || nr::fg::xefg::InProxyPresent()) return FALSE;
  // ReShade calls Present on this exact interface. The canonical IUnknown
  // used for registration may have a different ETW address.
  auto* physical = application;
  return renodx::utils::directx::NativeFromReShadeProxy(&physical)
      && nr::internal::video::ReadCarrierStamp(physical, 0, nr::internal::kIndependentFrontendEngine, stamp);
}
static_assert(std::is_same_v<decltype(&NexusQueryCarrierDirectV1), nr::bridge::QueryCarrierDirect>);

extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE reshade_module) {
  if (!addon_registered) {  // DllMain may already have registered this load.
    if (!RegisterAddon(module, reshade_module)) return false;
    nr::RegisterReShadeCallbacks();
    // Device teardown can remove these hooks before the next Vulkan device is created.
    nr::internal::vk::InstallContextHooks(reshade_module);
#if defined(NR_NEXUS_IME_DIAGNOSTICS)
    reshade::register_overlay(NR_NEXUS_NAME " IME diagnostics", nr_ime_trace::Draw);
#endif
  }
  // Host configuration and fullscreen exports are ready after LoadLibrary,
  // with the original fullscreen observers already registered.
  nr::bridge::DirectFullscreen::Attach(reshade_module);
  // This optional lane cannot make the add-on fail to initialize.
  nr::internal::RefreshNvidiaStreamlineUnlock(true);
  nr::internal::frame_contract_writer.Start(reshade_module);
  namespace rules = nr::scene_feed::database;
  const bool carrier = nr::bridge::IsCarrierProcess();
  rules::host::Start(module, carrier ? rules::Route::CARRIER : rules::Route::NATIVE,
                     carrier ? BindCarrierRules : nullptr);
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE reshade_module) {
#if defined(NR_NEXUS_DEV_CONTROL)
  nr::internal::dx11_lifetime::HostUnload();
#endif
  nr::internal::frame_contract_writer.Stop();
  if (!addon_registered) return;
  // ReShade still owns its callbacks during termination, but the dynamically
  // loaded companion may already have destroyed both frontend registries.
  const bool terminating = nr::bridge::HostTerminating();
  if (!terminating) nr::scene_feed::database::host::Stop();
  nr::ui::controller::xinput::Shutdown(terminating, nr::internal::NoteDetourRemoval);
  reshade::unregister_event<reshade::addon_event::init_pipeline>(nr::scene_feed::dx11::OnInitPipeline);
  nr::internal::scene_layers::Events(false);
  nr::internal::embedded_fsr2::Events(false);
  nr::scene_feed::dx11::UninstallConstantEvents();
  reshade::unregister_event<reshade::addon_event::dispatch>(nr::scene_feed::dx11::OnDispatch);
  nr::scene_feed::render::Events(false);
  nr::scene_feed::dx11::UninstallGraphEvents();
  if (!terminating) {
    nr::scene_feed::engine::Release();
    nr::scene_feed::dx11::SetObserver(nullptr);
    nr::scene_feed::dx11::Reset();
    nr::sr::scene_dx11::Reset();
  }
  nr::bridge::DirectFullscreen::Detach(terminating);
  if (terminating) {
    nr::temporal_backend::client::BeginProcessTermination();
    nr::temporal_backend::standalone_camera_source::UnregisterEvents();
  } else {
    nr::presentmon::client::Stop(true);
    nr::internal::OnTemporalHostUnload();
    nr::internal::vk::StopPresentWindowAcceptedOutputSampling();
    nr::update::OnHostUnload();
    nr::internal::ShutdownNvidiaStreamlineUnlock();
  }
  nr::internal::vk::UnregisterDeviceEvents();
  if (!terminating) nr::internal::vk::UninstallContextHooks();
  // Removing the entry makes the next device load acquire its own DLL reference.
  reshade::unregister_addon(module, reshade_module);
  addon_registered = false;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) {
    // Before register_addon: the last-gasp reporter covers even a death in
    // the registration path.  The CRT and static initializers are already up.
    nr::lastgasp::Install(module, nr::internal::kAddonVersion);
    if (!RegisterAddon(module)) {
      // No ReShade to register with: the loader unmaps this image next, and
      // the reporter's handlers must not outlive it.
      nr::lastgasp::Exit(false);
      nr::lastgasp::Uninstall();
      return FALSE;
    }
  }

  nr::Use(reason, module, reserved);

#if defined(NR_NEXUS_IME_DIAGNOSTICS)
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_overlay(NR_NEXUS_NAME " IME diagnostics", nr_ime_trace::Draw);
  } else if (reason == DLL_PROCESS_DETACH) {
    nr_ime_trace::Stop();
  }
#endif

  if (reason == DLL_PROCESS_DETACH) {
    if (addon_registered) {
      reshade::unregister_addon(module);
      addon_registered = false;
    }
    // `reserved` is null for FreeLibrary and non-null at process exit.
    // [exit] (lastgasp.hpp): the session ended here, not in a silent death.
    nr::lastgasp::Exit(reserved != nullptr);
    if (reserved == nullptr) nr::lastgasp::Uninstall();
  }
  return TRUE;
}
