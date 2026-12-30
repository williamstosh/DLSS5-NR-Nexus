/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <reshade.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <vector>

#include <embed/bridge_depth_sm3_ps.h>
#include <embed/vk_bridge_depth.h>

#include "../brand.h"
#include "color.hpp"
#include "depth_events_dx9.hpp"
#include "depth_events_gl.hpp"
#include "depth_send_dx11.hpp"
#include "scene_source_dx11.hpp"
#include "depth_send_dx12.hpp"
#include "depth_source_dx12.hpp"
#include "depth_source_dx10.hpp"
#include "dx9.hpp"
#include "dx10.hpp"
#include "gl.hpp"
#include "host_shutdown.hpp"
#include "producer.hpp"
#include "scene_legacy_source.hpp"
#include "fullscreen.hpp"
#include "official_dx9/compat.hpp"
#include "official_dx11/depth_events.hpp"
#include "source_latency.hpp"
#include "vulkan.hpp"
#include "depth_source_vk.hpp"
#include "wgl_presentation.hpp"
#include "../scene_database.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include <utils/path.hpp>
#endif

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
namespace engine = renodx::addons::dlss5::scene_feed::engine;
namespace rules = renodx::addons::dlss5::scene_feed::database;
HMODULE rule_owner = nullptr;
namespace api = reshade::api;
using Event = reshade::addon_event;
using Level = reshade::log::level;

bool prefer_9ex = false;
bool enabled = true;
UINT source_max_frame_latency = 0;
UINT source_depth_dx9 = 0;
UINT source_depth_dx10 = 0;
UINT source_depth_gl = 0;
UINT source_depth_dx11 = 0;
HMODULE depth_host = nullptr;
bridge::SourcePresentation source_presentation;
bridge::WglPresentation::Delegate delegate_wgl = nullptr;
std::atomic_bool legacy_windowed{false};
bridge::SourceTuningValues source_active{}, source_saved{};
std::mutex tuning_mutex;

void InitializeSourceTuning(bridge::SourceTuningControl& control, bridge::Api source) {
  std::lock_guard lock(tuning_mutex);
  control.Initialize(static_cast<uint32_t>(source), source_active, source_saved);
}

bool SaveSourceTuning(bridge::SourceTuningField field, uint32_t value) {
  const auto* key = bridge::SourceTuningKey(field);
  if (!key || !bridge::SourceTuningValueAllowed(field, value)) return false;
  const std::lock_guard lock(tuning_mutex);
  reshade::set_config_value(nullptr, "NR-Nexus-Bridge", key, value);
  uint32_t actual = 0;
  if (!reshade::get_config_value(nullptr, "NR-Nexus-Bridge", key, actual) || actual != value) return false;
  source_saved[static_cast<size_t>(field)] = actual;
  return true;
}

struct __declspec(uuid("7509c2cc-48cc-4207-9bdf-7cd3d114bef2")) Output {
  std::shared_mutex mutex;
  bridge::Producer producer;
  std::unique_ptr<bridge::legacy::Source> legacy;
  bridge::Dx9Source dx9;
  bridge::Dx10Source dx10;
  bridge::GlSource gl;
  bridge::WglPresentation wgl;
  bridge::VulkanSource vk;
  bridge::VulkanHdrMetadata vk_hdr;
  bridge::SourceLatency latency;  // Serialized by registry, including peer creation.
  HWND window = nullptr;
  uint64_t last_source = 0;
  ULONGLONG depth_retry = 0;
  bridge::depth11::Retry depth_transfer;
  uint64_t announced = 0;
  uint32_t attempts = 0;
  bool finish_vk = false, requested_vk = false;
  bridge::camera_vs::Sample11 camera11;
  bool relearn_camera = false;

#if defined(NR_NEXUS_DEV_CONTROL)
  struct {
    uint32_t direct = 0, finish = 0, busy = 0, claimed = 0, invalid = 0;
  } poses;
#endif

  void ReadCamera11(ID3D11DeviceContext* context, bridge::SceneProjection* posting = nullptr) noexcept {
    if (!camera11.values) return;
    if (!producer.RequestedCamera()) {
      camera11 = {};
      relearn_camera = false;
      return;
    }
    bridge::SceneProjection camera;
    auto result = camera11.Read(context, camera);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
      if (posting) return;
      // A nonblocking Map may only initiate the CPU transfer, including
      // after the draw itself has completed. One final attempt, never wait.
      result = camera11.Read(context, camera);
    }
    if (result == S_OK) {
      if (posting) *posting = camera;
      else if (!producer.CompleteCamera11(camera)) result = S_FALSE;
    } else if (result == S_FALSE) {
      relearn_camera = true;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (result == S_OK) ++(posting ? poses.direct : poses.finish);
    else if (result == DXGI_ERROR_WAS_STILL_DRAWING) ++poses.busy;
    else if (camera) ++poses.claimed;
    else ++poses.invalid;
#endif
    camera11 = {};
  }

  HRESULT error = S_OK;
#if defined(NR_NEXUS_DEV_CONTROL)
  bridge::depth11::Window depth;
  struct {
    using Reason = bridge::depth9::SelectionResult;
    bridge::depth9::FailureReport failures;
    std::array<uint32_t, static_cast<size_t>(Reason::COUNT)> reasons{};
    uint64_t since = 0, generation = 0, first = 0;
    uint64_t forwarded = 0, color_accepted = 0, busy = 0;
    uint32_t requested = 0, converted = 0, idle = 0, no_ticket = 0;
  } depth9;
  uint64_t depth_gl_report = 0;
  uint32_t depth_gl_finish_calls = 0, depth_gl_armed = 0;
#endif
};

// Only touch another chain's producer under both locks. The graphics API
// objects (notably GL contexts) stay on their own swap chain and thread.
std::shared_mutex registry;
Output* selected = nullptr;
std::atomic_bool scene11_installed{false}, legacy_installed{false};
bool accepting = false;
std::vector<api::swapchain*> active_chains;
std::vector<api::device*> active_devices;

bool ClearDepth11(api::command_list* list, api::resource_view view, const float* depth, const uint8_t*,
                  uint32_t count, const api::rect* rects) noexcept {
  if (!depth) return false;
  auto saved = bridge::depth11::SnapshotClear(list, view, depth, count, rects);
  bridge::scene11::feed::discovery::ClearDepth(list, view, depth, count, saved.Get());
  return false;
}

void Discard11(api::command_queue* queue, ID3D11Resource* resource, ID3D11View* view) noexcept {
  bridge::depth11::Invalidate(queue, resource);
  bridge::scene11::feed::discovery::OnDiscard(queue, resource, view);
}

void InitDevice(api::device* device) {
  if (!device) return;
  rules::device_api.store(rules::SourceApi(static_cast<uint32_t>(device->get_api())));
  if (bridge::legacy::Supported(device->get_api()) && !legacy_installed.exchange(true)) {
    bridge::legacy::Events(true);
    return;
  }
  if (device->get_api() == api::device_api::d3d11 && !scene11_installed.exchange(true)) {
    bridge::scene11::Events(true, ClearDepth11);
    return;
  }
  if (device->get_api() == api::device_api::d3d12) return bridge::depth12::InitDevice(device);
  if (device->get_api() != api::device_api::vulkan) return;
  if (rules::Ready()) bridge::vulkan_wsi::BindSceneRules(rule_owner, true);
  try {
    std::unique_lock gate(registry);
    if (!accepting || std::find(active_devices.begin(), active_devices.end(), device) != active_devices.end()) return;
    active_devices.push_back(device);
    bridge::Fullscreen::Device(device, true);
    bridge::VulkanSource::InitDevice(device);
  } catch (...) {
    // The Vulkan source also works without a device-level cache.
  }
}

void DestroyDevice(api::device* device) {
  if (!device || device->get_api() != api::device_api::vulkan) return;
  {
    std::unique_lock gate(registry);
    std::erase(active_devices, device);
  }
  bridge::Fullscreen::Device(device, false);
  bridge::VulkanSource::DestroyDevice(device);
}

bool Select(Output& next, HWND window) {
  if (selected == &next) return true;
  const auto now = GetTickCount64();
  if (selected) {
    std::unique_lock previous(selected->mutex, std::try_to_lock);
    if (!previous || selected->finish_vk) return false;
    const auto current = selected->window;
    const auto root = GetAncestor(current, GA_ROOT);
    const auto foreground = GetForegroundWindow();
    if (IsWindowVisible(current) && !IsIconic(root) && now - selected->last_source < 750
        && (root == foreground || GetAncestor(window, GA_ROOT) != foreground)) return false;
    if (selected->legacy) selected->legacy->Detach();
    selected->producer.Reset();
  }
  next.window = window;
  next.last_source = now;
  selected = &next;
  return true;
}

bool CreateDevice(api::device_api api, uint32_t& version) {
  if (!enabled || !prefer_9ex || api != api::device_api::d3d9 || version != 0x9000) return false;
  version = 0x9001;
  bridge::Fullscreen::MarkD3D9Upgrade(version);
  return true;
}

bool CreateSourceChain(api::device_api type, api::swapchain_desc& desc, void* window) {
  if (type != api::device_api::d3d9 && !bridge::SourcePresentation::Dxgi(type)) return false;
  const auto original = desc;
  const bool changed = bridge::Fullscreen::Create(type, desc, window);
  if (type == api::device_api::d3d9) bridge::official_dx9::Create(original, window, changed);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (original.fullscreen_state && bridge::Fullscreen::ConvertsExclusive()) {
    const auto hwnd = static_cast<HWND>(window);
    char message[320];
    std::snprintf(message, sizeof(message),
                  "NR-BRIDGE exclusive request hwnd=%p style=%08lx exstyle=%08lx source=%d "
                  "size=%ux%u interval=%u windowed_request=%d",
                  window, GetWindowLongW(hwnd, GWL_STYLE), GetWindowLongW(hwnd, GWL_EXSTYLE),
                  int(bridge::SourcePresentation::SourceWindow(hwnd, true)), desc.back_buffer.texture.width,
                  desc.back_buffer.texture.height, desc.sync_interval, int(!desc.fullscreen_state));
    reshade::log::message(changed ? Level::info : Level::warning, message);
  }
#endif
  auto policy = source_presentation;
  policy.windowed = legacy_windowed.load(std::memory_order_relaxed);
  if (policy.Enabled() && bridge::SourcePresentation::SourceWindow(static_cast<HWND>(window))) {
    return policy.Modify(type, desc) || changed;
  }
  return changed;
}

bool SetSourceFullscreen(api::swapchain* chain, bool fullscreen, void* monitor) {
  if (bridge::Fullscreen::Set(chain, fullscreen, monitor)) return true;
  if (!legacy_windowed.load(std::memory_order_relaxed)) return false;
  if (!fullscreen || !chain || !chain->get_device()) return false;
  const auto type = chain->get_device()->get_api();
  if (!bridge::SourcePresentation::Dxgi(type)
      || !bridge::SourcePresentation::SourceWindow(static_cast<HWND>(chain->get_hwnd()))) return false;
  return source_presentation.KeepWindowed(type, fullscreen, bridge::SourcePresentation::Observe(type, chain->get_native()));
}

void ReportSourcePresentation(api::swapchain* chain, const char* stage) {
  const auto type = chain->get_device()->get_api();
  if (type != api::device_api::d3d9 && !bridge::SourcePresentation::Dxgi(type)) return;
  const auto window = static_cast<HWND>(chain->get_hwnd());
  if (!bridge::SourcePresentation::SourceWindow(window)) return;
  const auto actual = bridge::SourcePresentation::Observe(type, chain->get_native());
  const auto requested = source_presentation.sync_interval;
  const bool windowed = bridge::Fullscreen::Forced() || legacy_windowed.load();
  char text[256];
  std::snprintf(text, sizeof(text),
                "NR-BRIDGE source_hwnd=%llu SourceWindowed=%u SourceSyncInterval=%s "
                "native_windowed=%s native_sync_interval=%s hr=%08lx stage=%s",
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)), static_cast<UINT>(windowed),
                requested == 0 ? "0" : requested == 1 ? "1" : "inherit",
                actual.result != S_OK ? "unknown" : actual.windowed ? "1" : "0", actual.interval, actual.result, stage);
  const bool verified = actual.result == S_OK && (!windowed || actual.windowed);
  reshade::log::message(verified ? Level::info : Level::warning, text);
}

void InitMetadata(api::swapchain* chain, Output& output) noexcept {
  const auto api = static_cast<bridge::Api>(chain->get_device()->get_api());
  if (api == bridge::Api::VULKAN) output.vk_hdr.Attach(chain);
  else bridge::SetSourceMetadataRole(api, chain->get_native(), true);
}

void DestroyMetadata(api::swapchain* chain, Output& output) noexcept {
  output.vk_hdr.Detach(chain);
  if (chain->get_device()) {
    bridge::SetSourceMetadataRole(static_cast<bridge::Api>(chain->get_device()->get_api()), chain->get_native(), false);
  }
}

bool ControlsLatency(api::device_api type) {
  return source_max_frame_latency && (type == api::device_api::d3d10 || type == api::device_api::d3d11);
}

void Init(api::swapchain* chain, bool resize) {
  if (!enabled || !chain || !chain->get_device()) return;
  try {
    std::unique_lock gate(registry);
    if (!accepting || chain->get_private_data<Output>()) return;
    // Include hidden and secondary windows. An adapter LUID alone cannot
    // tell whether two swap chains share the same device policy.
    bool shared = false;
    if (ControlsLatency(chain->get_device()->get_api())) {
      for (auto* peer : active_chains) {
        if (peer->get_device() != chain->get_device()) continue;
        shared = true;
        if (auto* owner = peer->get_private_data<Output>()) owner->latency.SharedDevice();
      }
    }
    auto state = std::make_unique<Output>();
    state->producer.SetTuningInitializer(InitializeSourceTuning);
    const auto api_type = chain->get_device()->get_api();
    state->producer.SetLegacyRecorders(bridge::DepthSend11::RecordLegacy, bridge::DepthSend11::ConvertMotion,
        (api_type == api::device_api::d3d9 && source_depth_dx9 == 2)
        || (api_type == api::device_api::d3d10 && source_depth_dx10 == 2));
    if (shared) state->latency.SharedDevice();
    active_chains.push_back(chain);
    try {
      chain->set_private_data(reinterpret_cast<const uint8_t*>(&__uuidof(Output)), reinterpret_cast<uintptr_t>(state.get()));
    } catch (...) {
      active_chains.pop_back();
      throw;
    }
    auto* output = state.release();
    std::unique_lock lock(output->mutex);
    gate.unlock();
    InitMetadata(chain, *output);
    if (chain->get_device()->get_api() == api::device_api::d3d9 && bridge::official_dx9::Init(chain)) {
      reshade::log::message(Level::info, "NR-BRIDGE D3D9 proxy attached");
    }
    bridge::Fullscreen::Init(chain, resize);
    if (source_presentation.Enabled() || bridge::Fullscreen::Forced()) ReportSourcePresentation(chain, "init");
  } catch (...) {
    reshade::log::message(Level::error, "NR-BRIDGE could not allocate source state.");
  }
}

void Destroy(api::swapchain* chain, bool resize) {
  if (!chain) return;
  std::unique_ptr<Output> output;
  {
    std::unique_lock gate(registry);
    std::erase(active_chains, chain);
    auto* current = chain->get_private_data<Output>();
    if (!current) return;
    chain->set_private_data(reinterpret_cast<const uint8_t*>(&__uuidof(Output)), 0);
    if (chain->get_device()->get_api() == api::device_api::d3d9) bridge::official_dx9::Release(chain);
    bridge::Fullscreen::Release(chain, resize);
    if (selected == current) selected = nullptr;
    output.reset(current);
  }
  // No new callback can borrow this output. A displaced Vulkan copy can
  // require a queue submission on retirement. ReShade holds that same queue
  // lock while other chains enter Finish, so neither wait may hold registry.
  std::unique_lock lock(output->mutex);
  if (output->legacy) output->legacy->Reset();
  output->producer.ReleaseScreen(resize);
  if (!resize) engine::Release(reinterpret_cast<uintptr_t>(chain));
  DestroyMetadata(chain, *output);
  lock.unlock();
  bridge::depth11::Retire(chain);
  bridge::scene11::Retire(chain);
  bridge::depth12::Forget(chain);
}

// Called on the game's clearing thread, outside the depth observer lock.
// The converter owns the private target until the matching Present copies
// it into the normal color slot. No game texture crosses the callback.
bool CaptureBeforeClear9(api::swapchain* chain, IDirect3DDevice9* device, IDirect3DTexture9* texture,
                         bool reversed, uint64_t ticket) noexcept {
  std::shared_lock gate(registry, std::try_to_lock);
  if (!gate || !accepting || !selected || std::ranges::find(active_chains, chain) == active_chains.end()) return false;
  auto* output = chain->get_private_data<Output>();
  if (output != selected) return false;
  std::unique_lock lock(output->mutex, std::try_to_lock);
  if (!lock) return false;
  gate.unlock();
  const auto demand = output->producer.RequestedDepth();
  if (demand == bridge::DepthDemand::NONE) return false;
  return output->dx9.Depth().Capture(device, texture, reversed, ticket,
      source_depth_dx9 == 2 || demand == bridge::DepthDemand::FLOAT32, __bridge_depth_sm3_ps);
}

void Present(api::command_queue* queue, api::swapchain* chain, const api::rect*, const api::rect*, uint32_t,
             const api::rect*) {
  if (!chain || !queue || !chain->get_device() || queue->get_device() != chain->get_device()
      || !chain->get_back_buffer_count()) return;
  // Even a skipped Present ends the scope of this immediate context's draws.
  bridge::scene11::Interval scene_interval(queue, chain);
  std::optional<bridge::depth11::Sample> depth;
  bridge::depth9::PresentScope depth9_scope;
  bridge::depth10::PresentScope depth10_scope;
  bridge::depth11::PresentScope depth11_scope;
  bridge::depth_gl::Source gl_depth;
  if (bridge::depth9::enabled && chain->get_device()->get_api() == api::device_api::d3d9) {
    depth9_scope.Begin(queue, chain);
  } else if (bridge::depth_gl::enabled && chain->get_device()->get_api() == api::device_api::opengl) {
    gl_depth = bridge::depth_gl::Seal(queue, chain);
  }
  if (bridge::depth11::enabled && chain->get_device()->get_api() == api::device_api::d3d11) {
    depth = bridge::depth11::Seal(queue, chain);
    depth11_scope.sample = &*depth;
  } else if (bridge::depth10::enabled && chain->get_device()->get_api() == api::device_api::d3d10) {
    depth = depth10_scope.Seal(queue, chain);
  }
  const auto missed = [&] {
    if (bridge::legacy::events::attached.load(std::memory_order_acquire)) {
      bridge::legacy::events::Skip(queue->get_immediate_command_list(), chain);
    }
  };
  std::unique_lock gate(registry, std::try_to_lock);
  if (!gate || !accepting) return missed();
  auto* output = chain->get_private_data<Output>();
  if (!output) return missed();
  std::unique_lock lock(output->mutex, std::try_to_lock);
  if (!lock.owns_lock()) return missed();
  output->finish_vk = false;
  output->camera11 = {};
  const auto api = chain->get_device()->get_api();
  // Release on the source's own callback, never via another device's Select.
  if (selected != output) output->latency.Restore();
  // D3D10's get_hwnd() already calls GetDesc. Read the format and HWND together.
  IDXGISwapChain* dx10 = nullptr;
  DXGI_SWAP_CHAIN_DESC desc10{};
  if (api == api::device_api::d3d10) {
    dx10 = reinterpret_cast<IDXGISwapChain*>(static_cast<uintptr_t>(chain->get_native()));
    if (!dx10 || FAILED(dx10->GetDesc(&desc10))) return missed();
  }
  // Only withdraw a request this output made. A busy callback or a
  // temporary visibility change must not reset the selected output's census.
  const auto skip = [&] {
    if (output->legacy) output->legacy->Reset();
    if (!output->requested_vk || (selected == output && output->producer.RequestedScene())) return;
    output->requested_vk = false;
    gate.unlock();
    bridge::depth_vk::SealScene(queue, chain, false, false);
  };
  const auto window = dx10 ? desc10.OutputWindow : static_cast<HWND>(chain->get_hwnd());
  DWORD pid = 0;
  RECT client{};
  if (!window || !GetWindowThreadProcessId(window, &pid) || pid != GetCurrentProcessId()
      || !IsWindowVisible(window) || IsIconic(GetAncestor(window, GA_ROOT))
      || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) {
    output->latency.Restore();
    return skip();
  }
  try {
    const auto reported = chain->get_color_space();
    const auto color = dx10 ? bridge::Dx10Color(*dx10, desc10.BufferDesc.Format, reported)
                            : bridge::SourceColor(static_cast<bridge::Api>(api), reported);
    if (color == DXGI_COLOR_SPACE_CUSTOM) {
      output->latency.Restore();
      if (output->producer.State()) output->producer.Reset();
      return skip();
    }
    if (!Select(*output, window)) return skip();
    if (depth) {
      depth->shared |= std::ranges::any_of(active_chains, [&](auto* peer) {
        return peer != chain && peer->get_device() == chain->get_device();
      });
    }
    output->window = window;
    output->producer.ReceiveSourceTuning(SaveSourceTuning);
    output->producer.ReceiveFullscreen([](uint32_t mode) {
      renodx::addons::dlss5::configuration::Set(nullptr, "RenoDX.DLSS5", bridge::FULLSCREEN_KEY, mode);
      legacy_windowed.store(false);
      bridge::Fullscreen::Mode(mode);
      bridge::official_dx9::Mode(mode != 0);
      bridge::WglPresentation::Policy(mode);
      return true;
    });
    bridge::Fullscreen::Present(chain, window, bridge::official_dx9::VirtualExclusive);
    if (ControlsLatency(api)) {
      const auto* session = output->producer.State();
      if (!session || session->status != static_cast<LONG>(bridge::Status::RUNNING)) {
        output->latency.Restore();
      } else if (const auto result = output->latency.Apply(
                     dx10 ? dx10 : reinterpret_cast<IDXGISwapChain*>(static_cast<uintptr_t>(chain->get_native())),
                     source_max_frame_latency)) {
        char text[192];
        std::snprintf(text, sizeof(text), "NR-BRIDGE SourceMaxFrameLatency=%u original=%u observed=%u hr=%08lx",
                      source_max_frame_latency, result->original, result->observed, result->result);
        reshade::log::message(FAILED(result->result) ? Level::warning : Level::info, text);
      }
    }
    gate.unlock();
    auto& sink = output->producer;
    const auto source_api = static_cast<bridge::Api>(api);
    const auto metadata = source_api == bridge::Api::VULKAN ? output->vk_hdr.Read(color)
                                                           : bridge::SourceMetadata(source_api, color, chain->get_native());
    if (source_api != bridge::Api::D3D10 && source_api != bridge::Api::D3D9 && source_api != bridge::Api::OPENGL) {
      sink.BeginFrame(window, source_api, color, metadata, bridge::SourceDepthApi(source_api), 0,
                      source_api == bridge::Api::D3D12);
    }
    auto submit_current = [&](ID3D11DeviceContext* immediate, ID3D11Texture2D* image,
                              const bridge::depth11::Candidate& candidate, UINT mode,
                              const bridge::scene11::Fields* fields = nullptr,
                              const bridge::legacy::Relay11* relay = nullptr) {
      return sink.Submit11(immediate, image, 0,
          [&](std::shared_ptr<bridge::DepthSend11>& writer, const bridge::Channel& channel, uint32_t index,
              ID3D11Device* device, bridge::DepthDemand demand, bridge::SceneFrame& scene,
              bridge::SceneSample* supplement) noexcept -> bridge::DepthFrame {
            const bool decoded = fields && sink.RequestedScene()
                && fields->frame.epoch == channel.session->route.generation;
            if (decoded && supplement) supplement->facts.reset |= fields->game_reset;
            if (!decoded && (!candidate || demand == bridge::DepthDemand::NONE)) {
              if (writer) writer->Idle();
              return {};
            }
            if (!bridge::DepthSend11::Acquire(writer)) {
              output->depth_transfer.Failed(channel.session->route.generation);
              return {};
            }
            if (decoded) {
              scene.width = fields->width;
              scene.height = fields->height;
              scene.reference = fields->frame.sequence - 1;
              if (fields->jitter_known) {
                scene.jitter_u = fields->jitter_x / fields->width;
                scene.jitter_v = fields->jitter_y / fields->height;
                scene.jitter_known = 1;
              }
              if (fields->camera_known) {
                scene.camera_known = 1;
                scene.view_to_clip = fields->view_to_clip;
                scene.clip_to_previous = fields->clip_to_previous;
              }
              if (sink.RequestedMotion() && fields->motion) {
                scene.motion = writer->RecordMotion(channel, index, device, immediate, fields->motion.Get(),
                                                    fields->coverage.Get(), supplement ? &supplement->coverage : nullptr);
                if (scene.motion) scene.kind = fields->discovered_motion
                    ? bridge::MotionKind::DISCOVERED : bridge::MotionKind::RECONSTRUCTED;
              }
              if (demand == bridge::DepthDemand::NONE) return {};
            }
            if (source_api == bridge::Api::D3D10) {
              // An unsupported MSAA mode can change on the next frame. Do not
              // allocate shared planes or back off the whole depth channel.
              const auto hr = writer->CheckDx10Samples(device, depth->representative.samples);
              if (FAILED(hr)) {
                writer->Idle();
                if (hr != DXGI_ERROR_UNSUPPORTED) output->depth_transfer.Failed(channel.session->route.generation);
                return {};
              }
            }
            const auto sample_camera = [&](bridge::DepthFrame& target, const bridge::camera_vs::Sample11& sample) {
              if (!sample.values || target.camera || scene.motion || !sink.RequestedCamera()) return;
              output->camera11 = sample;
            };
            // A decoded temporal input or a depth linked to this output wins
            // over an unlinked attachment. A failed export can still use the
            // other valid candidate without losing already recorded motion.
            if (decoded && fields->depth) {
              auto frame = writer->RecordNormalized(channel, index, device, immediate, fields->depth.Get(), fields->depth_id);
              if (frame.texture) {
                scene.has_depth = 1;
                frame.camera = scene_interval.projection.camera;
                frame.reversed = scene_interval.projection.reversed;
                sample_camera(frame, scene_interval.projection.sample);
                return frame;
              }
            }
            if (!candidate) return {};
            auto frame = writer->Record(channel, index, device, immediate, candidate, mode, demand);
            if (frame.texture) {
              frame.camera = candidate.camera;
              sample_camera(frame, candidate.sample);
            } else {
              output->depth_transfer.Failed(channel.session->route.generation);
            }
            return frame;
          }, {}, [&](bridge::SceneProjection& projection) { output->ReadCamera11(immediate, &projection); },
          scene_interval.before_ui.Get(), relay,
          relay && candidate ? relay->depth == candidate.texture.Get() ? relay->fields.depth.key
              : relay->alternate_depth == candidate.texture.Get() ? relay->fields.alternate_depth.key
                                                                  : candidate.generation
                             : 0);
    };
    const auto buffer = chain->get_current_back_buffer();
    auto legacy_frame = output->legacy ? output->legacy->Close(queue, buffer, sink) : bridge::legacy::Frame{};
    const char* name = nullptr;
    const char* route = "direct";
    bool accepted = false;
    HDC gl_dc = nullptr;
    LONG previous_busy = 0;
    switch (api) {
      case api::device_api::d3d9: {
        name = "dx9";
        auto* resource = reinterpret_cast<IDirect3DResource9*>(static_cast<uintptr_t>(buffer.handle));
        bridge::Producer::DepthTicket ticket;
        bridge::depth9::Candidate candidate, graph, other;
        accepted = output->dx9.Present(static_cast<IDirect3DSurface9*>(resource), &sink,
            [&](bridge::Dx9Source::Path path, int64_t qpc) {
              const bool shared = path == bridge::Dx9Source::Path::SHARED || path == bridge::Dx9Source::Path::ON12;
              sink.BeginFrame(window, source_api, color, metadata, shared, qpc,
                              shared || path == bridge::Dx9Source::Path::READBACK);
              sink.NothingOver(legacy_frame.nothing_over, legacy_frame.layer_rule);
              ticket = sink.GetDepthTicket(qpc);
              if (!ticket.sequence) {
#if defined(NR_NEXUS_DEV_CONTROL)
                if (sink.RequestedDepth() == bridge::DepthDemand::NONE) ++output->depth9.idle;
                else ++output->depth9.no_ticket;
#endif
                return;
              }
              // This also arms the next interval. A busy relay may drop
              // this frame's color, but the game still renders the next frame.
              const auto* page = sink.State();
              candidate = depth9_scope.GetCandidate(page->route.width, page->route.height, sink.RequestedCamera());
              const auto intz = [&](const bridge::legacy::Image& image) -> bridge::depth9::Candidate {
                auto surface = bridge::legacy::Surface9(image);
                D3DSURFACE_DESC desc{};
                Microsoft::WRL::ComPtr<IDirect3DTexture9> texture;
                if (!surface || FAILED(surface->GetDesc(&desc))
                    || !bridge::depth9::internal::Supported(desc, page->route.width, page->route.height)
                    || FAILED(surface->GetContainer(IID_PPV_ARGS(&texture)))) return {};
                return {.texture = std::move(texture), .generation = image.key, .reversed = image.reversed};
              };
              if (candidate.camera && !legacy_frame.camera) {
                legacy_frame.camera = bridge::SceneProjection::From(*candidate.camera);
              }
              if (path == bridge::Dx9Source::Path::ON12) {
                auto* native = reinterpret_cast<IDirect3DDevice9*>(static_cast<uintptr_t>(chain->get_device()->get_native()));
                auto* saved = candidate.snapshot_ticket ? output->dx9.Depth().TakeSnapshot9(native, candidate) : nullptr;
                auto* source = saved ? static_cast<IDirect3DResource9*>(saved)
                                     : static_cast<IDirect3DResource9*>(candidate.texture.Get());
                if (!source) return;
                bridge::legacy::Image attachment{
                    .handle = reinterpret_cast<uintptr_t>(source), .key = candidate.generation,
                    .width = page->route.width, .height = page->route.height,
                    .reversed = candidate.reversed, .reversed_known = true};
                const auto match = [&](bridge::legacy::Image& image) {
                  const auto texture = saved ? output->dx9.Depth().SnapshotTexture9()
                                             : reinterpret_cast<uintptr_t>(candidate.texture.Get());
                  if (!texture || !image) return false;
                  if (image.handle != texture && !bridge::depth9::internal::SameIntz(
                          candidate, intz(image), saved ? candidate.snapshot_ticket : 0, texture)) return false;
                  if (saved) {
                    attachment.key = image.key;
                    image = attachment;
                  } else {
                    image.reversed = candidate.reversed;
                    image.reversed_known = true;
                  }
                  return true;
                };
                if (match(legacy_frame.depth) || match(legacy_frame.alternate_depth)) return;
                if (!legacy_frame.depth || !legacy_frame.linked_depth) {
                  if (legacy_frame.depth) legacy_frame.alternate_depth = legacy_frame.depth;
                  legacy_frame.depth = attachment;
                } else if (!legacy_frame.alternate_depth) {
                  legacy_frame.alternate_depth = attachment;
                }
                return;
              }
              graph = intz(legacy_frame.depth);
              if (!bridge::legacy::SameRegion(legacy_frame.depth, legacy_frame.alternate_depth)) {
                other = intz(legacy_frame.alternate_depth);
              }
#if defined(NR_NEXUS_DEV_CONTROL)
              auto& stats = output->depth9;
              ++stats.requested;
              ++stats.reasons[static_cast<size_t>(depth9_scope.Selection())];
              depth9_scope.ReportFailure(stats.failures);
#endif
            },
            [&](IDirect3DDevice9* device, ID3D11Device* relay, bridge::depth9::Plane& plane,
                bridge::depth9::Alternate& spare) -> bridge::depth9::Ready {
              if (!ticket.sequence || sink.RequestedDepth() == bridge::DepthDemand::NONE) return {};
              auto result = output->dx9.Depth().Convert(device, relay, plane, candidate,
                  source_depth_dx9 == 2 || sink.RequestedDepth() == bridge::DepthDemand::FLOAT32,
                  __bridge_depth_sm3_ps, graph, legacy_frame.linked_depth || legacy_frame.alternate_linked_depth,
                  other, &spare);
#if defined(NR_NEXUS_DEV_CONTROL)
              if (result.texture || spare.depth.texture) ++output->depth9.converted;
#endif
              result.route_generation = ticket.generation;
              result.sequence = ticket.sequence;
              return result;
            }, legacy_frame);
        if (!legacy_frame.depth && candidate.texture) {
          const auto* page = sink.State();
          if (page) legacy_frame.depth = {.handle = reinterpret_cast<uintptr_t>(candidate.texture.Get()),
                                    .width = page->route.width, .height = page->route.height};
        }
        if (sink.RequestedDepth() == bridge::DepthDemand::NONE) output->dx9.Depth().DropSnapshot();
        switch (output->dx9.GetStatus().path) {
          case bridge::Dx9Source::Path::ON12: route = "9on12"; break;
          case bridge::Dx9Source::Path::SHARED: route = "9ex"; break;
          case bridge::Dx9Source::Path::READBACK: route = "readback"; break;
          default: route = "unknown"; break;
        }
        break;
      }
      case api::device_api::d3d10: {
        name = "dx10";
        auto* resource = reinterpret_cast<ID3D10Resource*>(static_cast<uintptr_t>(buffer.handle));
        accepted = output->dx10.Present(static_cast<ID3D10Texture2D*>(resource), &sink,
            [&](bridge::Dx10Source::Route path, int64_t qpc) {
              const bool scene = path != bridge::Dx10Source::Route::NONE;
              sink.BeginFrame(window, source_api, color, metadata, scene, qpc, scene);
              sink.NothingOver(legacy_frame.nothing_over, legacy_frame.layer_rule);
            },
            [&](ID3D11DeviceContext* immediate, ID3D11Texture2D* image, const bridge::legacy::Relay11& staged) {
              auto relay = staged;
              bridge::depth11::Candidate candidate;
              if (depth && sink.RequestedDepth() != bridge::DepthDemand::NONE
                  && output->depth_transfer.Ready(sink.State()->route.generation, depth->plan)) {
                candidate = bridge::depth10::GetCandidate(queue, chain, *depth, sink.RequestedCamera());
              }
              if (candidate) {
                if (candidate.jitter_known && !relay.fields.jitter_known) {
                  relay.fields.jitter = candidate.jitter;
                  relay.fields.jitter_known = true;
                }
                if (!legacy_frame.depth) {
                  legacy_frame.depth = {.handle = depth->receipt.resource, .width = depth->receipt.width, .height = depth->receipt.height};
                }
                const auto identify = [&](bridge::legacy::Image& field, ID3D11Texture2D* texture) {
                  if (texture != candidate.texture.Get()) return;
                  if (!field.reversed_known) {
                    field.reversed = candidate.reversed;
                    field.reversed_known = true;
                  }
                  if (!relay.fields.camera) relay.fields.camera = candidate.camera;
                };
                identify(relay.fields.depth, relay.depth);
                identify(relay.fields.alternate_depth, relay.alternate_depth);
              }
              return submit_current(immediate, image, candidate, source_depth_dx10, nullptr, &relay);
            }, legacy_frame);
        switch (output->dx10.Stats().route) {
          case bridge::Dx10Source::Route::CONTEXT: route = "context"; break;
          case bridge::Dx10Source::Route::KEYED_MUTEX: route = "keyed"; break;
          case bridge::Dx10Source::Route::EVENT_QUERY: route = "query"; break;
          default: route = "unknown"; break;
        }
        break;
      }
      case api::device_api::d3d11: {
        name = "dx11";
        auto* resource = reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(buffer.handle));
        auto* immediate = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(queue->get_native()));
        // Keep demand warm even when the color slot is busy. A new session
        // must receive its own request before it can export anything.
        bridge::depth11::Candidate candidate;
        if (depth && sink.RequestedDepth() != bridge::DepthDemand::NONE
            && output->depth_transfer.Ready(sink.State()->route.generation, depth->plan)) {
          bool observing = bridge::official_dx11::Attached(queue);
          if (!observing && (!output->depth_retry || GetTickCount64() >= output->depth_retry)) {
            // Calls made before the first attachment have no discard evidence.
            // Renew the request, but never consume that preceding interval.
            ++depth->missing;
            observing = bridge::official_dx11::Attach(depth_host, queue, Discard11);
            if (!observing && !output->depth_retry) {
              reshade::log::message(Level::warning,
                  "NR-BRIDGE SourceDepthDX11 discard events unavailable, skipping game depth until attached");
            }
            output->depth_retry = observing ? 0 : GetTickCount64() + 2000;
            if (observing) reshade::log::message(Level::info, "NR-BRIDGE SourceDepthDX11 discard events attached");
          }
          if (observing) {
            candidate = bridge::depth11::GetCandidate(queue, chain, *depth, bridge::DepthSend11::Capture,
                                                       sink.State()->route.generation, sink.RequestedCamera(), output->relearn_camera);
          }
        }
        auto* displayed = static_cast<ID3D11Texture2D*>(resource);
        const auto* state = sink.State();
        const bool discover = sink.RequestedScene();
        const auto fields = scene_interval.Take(displayed, window, state ? state->route.generation : 0,
            sink.CurrentSequence(), discover && sink.RequestedMotion(),
            discover && sink.RequestedDepth() != bridge::DepthDemand::NONE,
            sink.RequestedCamera(), output->relearn_camera,
            {candidate.texture.Get(), sink.RequestedCamera() ? &candidate.camera : nullptr,
             &candidate.sample, output->relearn_camera}, sink.RequestedHudless());
        sink.NothingOver(scene_interval.nothing_over, scene_interval.layer_rule);
        output->relearn_camera = false;
        accepted = submit_current(immediate, displayed, candidate, source_depth_dx11, fields ? &*fields : nullptr);
        if (!accepted) output->camera11 = {};
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto& trace = scene_interval.trace;
        // Rotate across source phases when Carrier keeps every second or third frame.
        if (trace.observation ? trace.observation % 61 == 1 : output->attempts % 240 == 0) {
          const auto& d = trace.depth;
          const auto& vs = d.camera;
          char text[768];
          std::snprintf(text, sizeof(text),
              "NR-BRIDGE scene11 sequence=%llu demand=%u discover=%u source=%u observation=%llu "
              "targets=%u bound=%u draws=%u picked=%u invalid=%u copied=%u visible=%u visited=%u "
              "partial=%u tied=%u graph=%s matched=%u normalized=%u posted=%u "
              "preclear=%u vs_armed=%u vs_bound=%x vs_map=%x vs_read=%x vs_bytes=%u vs_saved=%u vs_pick=%u vs_slot=%u vs_offset=%u "
              "vs_gpu=%x vs_pending=%x pose_direct=%u pose_finish=%u pose_busy=%u pose_claimed=%u pose_invalid=%u",
              sink.CurrentSequence(), unsigned(sink.RequestedDepth()), unsigned(discover), unsigned(bool(candidate)),
              trace.observation, d.targets, unsigned(d.bound), d.draws, unsigned(d.picked), unsigned(d.invalid),
              unsigned(d.copied), unsigned(d.visible), trace.visited, unsigned(trace.partial), unsigned(trace.tied),
              !trace.observation ? "idle" : *trace.reason ? trace.reason : "complete",
              unsigned(trace.matched), unsigned(fields && fields->depth), unsigned(accepted),
              unsigned(d.pre_clear), unsigned(vs.armed), vs.bound_slots, vs.mapped_slots, vs.readable_slots,
              vs.max_bytes, unsigned(vs.from_saved), unsigned(vs.selected), vs.slot, vs.offset,
              vs.gpu_slots, vs.pending_slots, output->poses.direct, output->poses.finish,
              output->poses.busy, output->poses.claimed, output->poses.invalid);
          reshade::log::message(Level::info, text);
        }
#endif
        break;
      }
      case api::device_api::d3d12: {
        name = "dx12";
        const auto* page = sink.State();
        if (page && sink.RequestedScene()) {
          const auto feedback = sink.TakeMotionFeedback();
          if (feedback.sequence) bridge::depth12::Feedback(chain, page->route.generation, feedback);
        }
        const auto candidate = bridge::depth12::Present(queue, chain, sink.RequestedDepth() != bridge::DepthDemand::NONE,
                                                       page ? page->route.generation : 0, sink.RequestedCamera(),
                                                       sink.RequestedMotion(), sink.RequestedHudless(),
                                                       sink.RequestedHudlessRedraw());
        sink.NothingOver(candidate.nothing_over, candidate.layer_rule);
        accepted = sink.Submit12(reinterpret_cast<ID3D12CommandQueue*>(static_cast<uintptr_t>(queue->get_native())),
            reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(buffer.handle)), D3D12_RESOURCE_STATE_PRESENT, 0,
            [&](bridge::Channel& channel, bridge::ScenePlaneExports& planes, auto& velocities, ID3D12Device* device,
                ID3D12GraphicsCommandList* list, uint32_t slot, bridge::DepthDemand demand,
                bridge::MotionCandidate& motion, bridge::SceneFrame& scene, bridge::ScenePlaneExports& layers,
                uint64_t& before_ui, bridge::ScenePlaneExports& other_planes, auto& other_velocities,
                bridge::SceneSample& other, bridge::SceneLayout* layout) noexcept -> bridge::DepthFrame {
              auto& writer = channel.depth12;
              if (writer) writer->Release(slot, demand == bridge::DepthDemand::NONE);
              if (!sink.RequestedScene()) return {};
              auto& facts = other.facts;
              facts.reference = candidate.reference ? candidate.reference : sink.CurrentSequence() - 1;
              facts.reset = candidate.reset;
              facts.jitter_declared = candidate.jitter_declared;
              facts.jitter_mixed = candidate.jitter_mixed;
              facts.jitter_known = candidate.jitter_known;
              if (candidate.jitter_known) {
                scene.jitter_known = 1;
                scene.jitter_u = candidate.jitter[0];
                scene.jitter_v = candidate.jitter[1];
                scene.width = candidate.jitter_width ? candidate.jitter_width : (candidate.width ? candidate.width : channel.session->route.width);
                scene.height = candidate.jitter_height ? candidate.jitter_height : (candidate.height ? candidate.height : channel.session->route.height);
              }
              if (candidate.camera && candidate.camera_direction_known) {
                facts.camera_direction_known = true;
                facts.camera_reversed = candidate.camera_reversed;
              }
              const bool copy_depth = demand != bridge::DepthDemand::NONE && (candidate || candidate.other_depth.texture);
              const bool copy_motion = sink.RequestedMotion() && (candidate.motion || candidate.other_motion.texture);
              bridge::DepthFrame frame{.camera = candidate.camera};
              const bool copy_layer = sink.RequestedHudless() && candidate.layer;
              if (!copy_depth && !copy_motion && !copy_layer) return frame;
              if (!writer) {
                try {
                  writer = std::make_shared<bridge::DepthSend12>();
                } catch (...) {
                  return frame;
                }
              }
              if (copy_layer) {
                before_ui = writer->RecordHudless(channel, layers, device, list, slot, candidate.layer->image.Get(),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, {}, candidate.layer);
              }
              if (copy_motion) {
                // A confirmed raw scale and cancellation are sufficient;
                // only unknown raw candidates need the color audit.
                const bool same_depth_extent = (!candidate || (candidate.width == candidate.motion_width
                    && candidate.height == candidate.motion_height)) && (!candidate.other_depth.texture
                    || (candidate.other_depth.width == candidate.motion_width && candidate.other_depth.height == candidate.motion_height));
                if (candidate.motion && candidate.motion_encoding_known && (!copy_depth || channel.extra || same_depth_extent)) {
                  scene.motion = writer->RecordKnownMotion(channel, device, list, slot, candidate.motion.Get(),
                      candidate.motion_state, candidate.motion_format, candidate.motion_width, candidate.motion_height,
                      candidate.motion_scale, candidate.motion_cancellation, candidate.motion_key, facts.reference,
                      {.x = candidate.motion_x, .y = candidate.motion_y}, candidate.motion_yz);
                  if (scene.motion) {
                    scene.kind = bridge::MotionKind::DISCOVERED;
                    scene.reference = facts.reference;
                    scene.width = candidate.motion_width;
                    scene.height = candidate.motion_height;
                  }
                }
                const auto plane = bridge::MotionFormatIndex(candidate.motion_format);
                // Raw transport implies XY. A packed YZ view still needs its
                // source conversion if a descriptor or shared slot was unavailable.
                if (!scene.motion && candidate.motion && !candidate.motion_yz && plane < velocities.size()) {
                  motion = writer->RecordMotion(channel, velocities[plane], device, list, slot, candidate.motion.Get(),
                      candidate.motion_state, candidate.motion_format, candidate.motion_width, candidate.motion_height,
                      candidate.motion_key, facts.reference, {.x = candidate.motion_x, .y = candidate.motion_y});
                  layout->motion_layout = candidate.motion_layout;
                }
                const auto& spare = candidate.other_motion;
                const auto index = bridge::MotionFormatIndex(spare.format);
                if (!scene.motion && spare.texture && index < velocities.size() && (channel.extra || !motion.texture)) {
                  const bool secondary = motion.texture != 0;
                  auto& sent = secondary ? other.motion : motion;
                  sent = writer->RecordMotion(channel, secondary ? other_velocities[index] : velocities[index],
                      device, list, slot, spare.texture.Get(), spare.state, spare.format, spare.width, spare.height,
                      spare.key, facts.reference, {.x = spare.x, .y = spare.y, .secondary = secondary});
                  if (secondary && sent.texture) {
                    layout->other_motion_layout = candidate.other_motion_layout;
                    facts.other_motion_key = sent.key;
                    facts.other_width = sent.width;
                    facts.other_height = sent.height;
                    facts.other_motion_format = sent.format;
                    facts.other_reference = sent.reference;
                  } else if (sent.texture) {
                    layout->motion_layout = candidate.other_motion_layout;
                  }
                }
              }
              if (copy_depth) {
                if (candidate) {
                  const bool separate = scene.motion && (candidate.width != scene.width || candidate.height != scene.height);
                  auto sent = writer->Record(channel, separate ? other_planes : planes, device, list, slot, demand,
                      candidate.texture.Get(), candidate.generation, candidate.reversed, {.state = candidate.state,
                      .x = candidate.x, .y = candidate.y, .width = candidate.width, .height = candidate.height,
                      .secondary = separate, .view = candidate.format});
                  if (sent.texture && separate) {
                    other.depth = sent;
                    facts.other_depth_key = candidate.generation;
                    facts.other_depth_width = candidate.width;
                    facts.other_depth_height = candidate.height;
                    facts.other_reversed = candidate.reversed;
                    facts.other_reversed_known = candidate.direction_known;
                  } else if (sent.texture) {
                    frame = sent;
                    frame.camera = candidate.camera;
                    facts.depth_key = candidate.generation;
                    facts.reversed_known = candidate.direction_known;
                    scene.width = candidate.width;
                    scene.height = candidate.height;
                    scene.has_depth = scene.width && scene.height;
                  }
                }
                const auto& spare = candidate.other_depth;
                const bool spare_primary = !frame.texture && (!scene.motion || (spare.width == scene.width && spare.height == scene.height));
                if (spare.texture && (spare_primary || (channel.extra && !other.depth.texture))) {
                  const bool secondary = !spare_primary;
                  auto sent = writer->Record(channel, secondary ? other_planes : planes, device, list, slot, demand,
                      spare.texture.Get(), spare.key, spare.reversed, {.state = spare.state, .x = spare.x,
                      .y = spare.y, .width = spare.width, .height = spare.height, .secondary = secondary, .view = spare.format});
                  if (sent.texture && secondary) {
                    other.depth = sent;
                    facts.other_depth_key = spare.key;
                    facts.other_depth_width = spare.width;
                    facts.other_depth_height = spare.height;
                    facts.other_reversed = spare.reversed;
                    facts.other_reversed_known = spare.direction_known;
                  } else if (sent.texture) {
                    frame = sent;
                    frame.camera = candidate.camera;
                    facts.depth_key = spare.key;
                    facts.reversed_known = spare.direction_known;
                    scene.width = spare.width;
                    scene.height = spare.height;
                    scene.has_depth = scene.width && scene.height;
                  }
                }
              }
              return frame;
            });
        break;
      }
      case api::device_api::opengl: {
        name = "opengl";
        gl_dc = wglGetCurrentDC();
        if (!gl_dc || (!bridge::depth_gl::NativeEquals(gl_dc, chain->get_native()) && WindowFromDC(gl_dc) != window)) return;
        if (const auto* previous = sink.State()) previous_busy = previous->busy;
        const auto desc = chain->get_device()->get_resource_desc(buffer);
        bridge::depth_gl::ScopedIgnore ignore;
        accepted = output->gl.Present(desc.texture.width, desc.texture.height, &sink, gl_depth, source_depth_gl,
            [&](bridge::GlSource::Route path, bool can_export_depth, int64_t qpc) {
              sink.BeginFrame(window, source_api, color, metadata, can_export_depth, qpc,
                              path != bridge::GlSource::Route::NONE);
              sink.NothingOver(legacy_frame.nothing_over, legacy_frame.layer_rule);
            }, legacy_frame);
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto tick = GetTickCount64();
        if (tick >= output->depth_gl_report) {
          output->depth_gl_report = tick + 1000;
          const auto* page = sink.State();
          char text[320]{};
          std::snprintf(text, sizeof(text),
              "NR-BRIDGE depth_gl evidence=source_export mode=%u supported=%u route_enabled=%u demand=%u "
              "sealed=%llu export_stage=%u finishes=%u armed=%u accepted=%u",
              source_depth_gl, static_cast<unsigned>(output->gl.DepthSupported()), page ? page->route.depth_enabled : 0,
              static_cast<unsigned>(sink.RequestedDepth()), gl_depth.generation,
              static_cast<unsigned>(output->gl.LastDepthResult()), output->depth_gl_finish_calls,
              output->depth_gl_armed, static_cast<unsigned>(accepted));
          reshade::log::message(Level::info, text);
          output->depth_gl_finish_calls = output->depth_gl_armed = 0;
        }
#endif
        switch (output->gl.GetRoute()) {
          case bridge::GlSource::Route::EXTERNAL_D3D12: route = "external12"; break;
          case bridge::GlSource::Route::KEYED_D3D11: route = "keyed11"; break;
          case bridge::GlSource::Route::NV_D3D11: route = "interop11"; break;
          default: route = "unknown"; break;
        }
        break;
      }
      case api::device_api::vulkan: {
        name = "vulkan";
        const bool need_depth = sink.RequestedDepth() != bridge::DepthDemand::NONE;
        const bool need_motion = sink.RequestedMotion();
        output->requested_vk = need_depth || need_motion;
        const auto scene = bridge::depth_vk::SealScene(queue, chain, need_depth, need_motion,
                                                       sink.RequestedCamera(), sink.RequestedRaster(), sink.TakeMotionFeedback());
        accepted = output->vk.Present(queue, chain, &sink, scene.depth, __vk_bridge_depth, scene.motion,
                                      scene.other_depth, scene.other_motion, scene.raster);
        output->finish_vk = accepted;
        switch (output->vk.GetRoute()) {
          case bridge::VulkanSource::Route::D3D12_FENCE: route = "semaphore"; break;
          case bridge::VulkanSource::Route::LOCAL_FENCE: route = "local_fence"; break;
          case bridge::VulkanSource::Route::POLLED_FENCE: route = "polled_fence"; break;
          default: route = "pending"; break;
        }
        break;
      }
      default: return;
    }

    ++output->attempts;
    const auto* page = sink.State();
    engine::ScreenFrame screen{.owner = reinterpret_cast<uintptr_t>(chain), .window = window};
    if (api == api::device_api::d3d11 && sink.RequestedScene() && scene_interval.recognized) {
      screen.scene = &bridge::scene11::feed::UnityScene;
    }
    if (output->legacy) output->legacy->Describe(screen, legacy_frame);
    const auto family = sink.UpdateScreen(screen, scene_interval.recognized);
    if (bridge::legacy::Supported(api) && sink.RequestedScene()) {
      if (!output->legacy) output->legacy.reset(new (std::nothrow) bridge::legacy::Source);
      if (output->legacy) output->legacy->Open(queue, chain, sink, window, legacy_frame, family);
    } else if (output->legacy) {
      output->legacy->Reset();
      output->legacy.reset();
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (api == api::device_api::d3d9 && page) {
      auto& stats = output->depth9;
      const auto& route_status = output->dx9.GetStatus();
      const auto now = GetTickCount64();
      const auto source_seq = static_cast<uint64_t>(page->source_sequence);
      if (!stats.since || stats.generation != page->route.generation) {
        stats = {.since = now, .generation = page->route.generation, .first = source_seq,
                 .forwarded = route_status.depth_pairs_forwarded, .color_accepted = route_status.depth_pairs_color_accepted,
                 .busy = route_status.no_free_slot};
      } else if (now - stats.since >= 1000) {
        const auto n = [&](auto reason) { return stats.reasons[static_cast<size_t>(reason)]; };
        using R = bridge::depth9::SelectionResult;
        // 'accepted' refers to the accompanying color, not to depth use by the Carrier.
        char text[640];
        std::snprintf(text, sizeof(text),
          "NR-BRIDGE depth9 evidence=cpu_events generation=%llu first=%llu last=%llu requested=%u "
          "borrowed=%u converted=%u paired_forwarded=%llu paired_color_accepted=%llu "
          "no_scope=%u unsupported=%u unarmed=%u no_clear=%u clear_mismatch=%u conflict=%u no_write=%u "
          "wrong_thread=%u source_changed=%u borrow_failed=%u converter_hr=%08lx "
          "relay_busy=%llu idle=%u no_ticket=%u",
          stats.generation, stats.first, source_seq, stats.requested, n(R::BORROWED), stats.converted,
          route_status.depth_pairs_forwarded - stats.forwarded, route_status.depth_pairs_color_accepted - stats.color_accepted,
          n(R::NO_SCOPE), n(R::UNSUPPORTED_DEVICE), n(R::UNARMED), n(R::NO_CLEAR), n(R::UNMATCHED_CLEAR),
          n(R::CONFLICT), n(R::NO_WRITE), n(R::WRONG_THREAD), n(R::SOURCE_CHANGED), n(R::BORROW_FAILED),
          output->dx9.Depth().Error(), route_status.no_free_slot - stats.busy, stats.idle, stats.no_ticket);
        reshade::log::message(Level::info, text);
        stats.failures.Report(stats.generation, stats.first, source_seq);
        stats = {.since = now, .generation = page->route.generation, .first = source_seq + 1,
                 .forwarded = route_status.depth_pairs_forwarded, .color_accepted = route_status.depth_pairs_color_accepted,
                 .busy = route_status.no_free_slot};
      }
    }
    if (bridge::depth10::cpu_enabled && api == api::device_api::d3d10 && page) {
      bridge::depth10::Associate(queue, chain, *page, output->dx10.Stats(), accepted);
    }
    if (bridge::depth11::cpu_enabled && api == api::device_api::d3d11 && depth && depth->claimed && page) {
      const auto now = GetTickCount64();
      auto& stats = output->depth;
      if (stats.generation != page->route.generation) {
        stats = {.generation = page->route.generation, .since = now};
        ++depth->missing;
      }
      stats.Add(*depth, static_cast<uint64_t>(page->source_sequence), accepted);
      bridge::depth11::Associate(queue, chain, *depth, page->route.source_window, page->route.generation,
                                 static_cast<uint64_t>(page->source_sequence), accepted);
      stats.Report(page->route.source_window, page->route.width, page->route.height, now);
    }
#endif
    if (accepted) output->last_source = GetTickCount64();
    if (page && page->processor_pid && page->route.generation != output->announced
        && page->status == static_cast<LONG>(bridge::Status::RUNNING)) {
      output->announced = page->route.generation;
      // DXGI games can request exclusive mode after creation. Observe the
      // native chain again when this output actually starts presenting.
      ReportSourcePresentation(chain, "running");
      char text[384];
      std::snprintf(text, sizeof(text),
                    "NR-BRIDGE source_pid=%lu source_hwnd=%llu api=%s carrier_pid=%lu generation=%llu route=%s "
                    "bits=%u size=%ux%u format=%u space=%u adapter=%08lx:%08lx",
                    pid, page->route.source_window, name, static_cast<DWORD>(page->processor_pid),
                    page->route.generation, route, static_cast<unsigned>(page->route.source_space.pointer_bits),
                    page->route.width, page->route.height, static_cast<unsigned>(page->route.format),
                    static_cast<unsigned>(page->route.color), page->route.luid.HighPart, page->route.luid.LowPart);
      reshade::log::message(Level::info, text);
    } else if (!accepted && (sink.Error() != output->error || (!page && output->attempts == 120))) {
      output->error = sink.Error();
      char text[256];
      std::snprintf(text, sizeof(text), "NR-BRIDGE source retained api=%s route=%s hr=%08lx dx9=%08lx dx10=%08lx",
                    name, route, output->error, output->dx9.GetStatus().error, output->dx10.Stats().last_result);
      reshade::log::message(Level::warning, text);
    }
    if (gl_dc && delegate_wgl) {
      const bool previous = output->wgl.Delegated();
      const auto flags = output->gl.PixelFlags();
      const auto interval = output->gl.SwapInterval();
      const auto delay = output->wgl.Handoff(delegate_wgl, chain, gl_dc, window, client, page, accepted,
                                             previous_busy, flags, interval);
      if (output->wgl.Delegated() != previous || output->attempts == 1) {
        char text[224];
        std::snprintf(text, sizeof(text), "NR-BRIDGE WGL delegated=%u flags=%08lx interval=%d refresh=%lu "
                                         "generation=%llu presented=%ld visible=%ld",
                      unsigned(output->wgl.Delegated()), flags, interval, output->wgl.Refresh(),
                      page ? page->route.generation : 0ull, page ? page->presented : 0L, page ? page->visible : 0L);
        reshade::log::message(Level::info, text);
      }
      lock.unlock();
      delay.Wait();
    }
  } catch (...) {
    if (output->legacy) output->legacy->Reset();
    output->producer.Reset();
    reshade::log::message(Level::error, "NR-BRIDGE capture failed. The source owns presentation.");
  }
}

void Finish(api::command_queue* queue, api::swapchain* chain) {
  if (!chain || !queue || !chain->get_device()) return;
  const auto api = chain->get_device()->get_api();
  if (api == api::device_api::d3d12) return bridge::depth12::Finish(queue, chain);
  if (api != api::device_api::d3d11 && api != api::device_api::vulkan && api != api::device_api::d3d9
      && !(api == api::device_api::opengl && bridge::depth_gl::enabled)) return;
  std::shared_lock gate(registry);
  if (!accepting) return;
  if (auto* output = chain->get_private_data<Output>(); output && selected == output) {
    std::unique_lock lock(output->mutex, std::defer_lock);
    if (api == api::device_api::d3d11) {
      if (!lock.try_lock() || !output->camera11.values) return;
    } else {
      lock.lock();
    }
    gate.unlock();
    try {
      if (api == api::device_api::d3d11) {
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(queue->get_native()));
        output->ReadCamera11(native);
      } else if (api == api::device_api::d3d9) {
        if (output->dx9.FinishPresent(&output->producer)) output->last_source = GetTickCount64();
      } else if (api == api::device_api::opengl) {
        [[maybe_unused]] const bool armed = output->gl.DepthSupported()
            && output->producer.RequestedDepth() != bridge::DepthDemand::NONE
            && bridge::depth_gl::Request(queue, chain);
#if defined(NR_NEXUS_DEV_CONTROL)
        ++output->depth_gl_finish_calls;
        output->depth_gl_armed += armed;
#endif
      } else if (std::exchange(output->finish_vk, false)) {
        output->vk.FinishPresent(queue, chain, &output->producer);
      }
    } catch (...) {
      output->producer.Reset();
      reshade::log::message(Level::error, "NR-BRIDGE capture completion failed.");
    }
  }
}
template <class Parser>
UINT SourceOption(const char* key, Parser parse) {
  char value[32]{};
  size_t bytes = sizeof(value);
  if (!reshade::get_config_value(nullptr, "NR-Nexus-Bridge", key, value, &bytes) || bytes >= sizeof(value) - 1) {
    return parse({});
  }
  return parse({value, bytes});
}
}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = NR_NEXUS_ADDON_NAME " Bridge";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = NR_NEXUS_DESCRIPTION;

extern "C" __declspec(dllexport) void WINAPI NexusSceneRulesV1(
    uint32_t size, const rules::Key* key, rules::Evidence evidence, const rules::Recipe* recipe, rules::Reading* result) noexcept {
  rules::host::Dispatch(size, key, evidence, recipe, result);
}
#if !defined(_WIN64)
#pragma comment(linker, "/EXPORT:NexusSceneRulesV1=_NexusSceneRulesV1@20")
#endif

extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE host) {
  if (!reshade::register_addon(module, host)) return false;
  // A draining carrier thread may still retain the module on a later load.
  enabled = true;
  prefer_9ex = false;
  reshade::get_config_value(nullptr, "NR-Nexus-Bridge", "Enabled", enabled);
  reshade::get_config_value(nullptr, "NR-Nexus-Bridge", "UpgradeD3D9", prefer_9ex);
  source_max_frame_latency = SourceOption("SourceMaxFrameLatency", bridge::SourceLatency::Parse);
  constexpr auto depth_mode = [](std::string_view text) -> UINT {
    if (!text.empty() && text.back() == '\0') text.remove_suffix(1);
    return text == "2" ? 2u : 1u;
  };
  source_depth_dx9 = SourceOption("SourceDepthDX9", depth_mode);
  source_depth_gl = SourceOption("SourceDepthGL", depth_mode);
  source_depth_dx10 = SourceOption("SourceDepthDX10", depth_mode);
  source_depth_dx11 = SourceOption("SourceDepthDX11", depth_mode);
  const bool preserve_size = SourceOption("SourcePreserveSize", bridge::SourcePresentation::ParseSwitch) == 1;
  bridge::Fullscreen::Initialize(host, true, preserve_size);
  const auto old_borderless = SourceOption("SourceBorderless", bridge::SourcePresentation::ParseSwitch);
  const auto old_windowed = SourceOption("SourceWindowed", bridge::SourcePresentation::ParseSwitch);
  if (!bridge::Fullscreen::Configured() && (old_borderless <= 1 || old_windowed <= 1)) {
    bridge::Fullscreen::Mode(old_borderless == 1 ? 1u : 0u);
  }
  delegate_wgl = bridge::WglPresentation::Bind(module, host, enabled, bridge::fullscreen_mode.load());
  bridge::Fullscreen::BindWgl(bridge::WglPresentation::Reader());
  if (enabled && bridge::official_dx9::Initialize(host)) bridge::official_dx9::Mode(bridge::Fullscreen::ConvertsExclusive());
  source_presentation.windowed = !bridge::Fullscreen::Configured() && !bridge::Fullscreen::Forced()
      && old_windowed == 1;
  legacy_windowed.store(source_presentation.windowed);
  source_presentation.sync_interval = SourceOption("SourceSyncInterval", bridge::SourcePresentation::ParseSwitch);
  {
    const std::lock_guard lock(tuning_mutex);
    source_active = source_saved = {source_depth_dx9, source_depth_dx10, source_depth_dx11, source_depth_gl,
                                   uint32_t(preserve_size), source_max_frame_latency, source_presentation.sync_interval,
                                   uint32_t(prefer_9ex)};
  }
  {
    std::unique_lock gate(registry);
    accepting = enabled;
  }
  reshade::register_event<Event::create_device>(CreateDevice);
  if (enabled) {
    depth_host = host;
    rule_owner = module;
#if defined(NR_NEXUS_DEV_CONTROL)
    renodx::addons::dlss5::dev_artifact_scope::Initialize(module);
    bool isolate = false;
    if (reshade::get_config_value(nullptr, "NR.Nexus.Development", "IsolateProfiles", isolate) && isolate) {
      renodx::addons::dlss5::dev_artifact_scope::IsolateRedirectedProfiles(renodx::utils::path::GetReShadeBasePath());
    }
#endif
    rules::host::Start(module, rules::Route::BRIDGE, bridge::vulkan_wsi::BindSceneRules, bridge::CarrierDirectory);
    reshade::register_event<Event::destroy_command_queue>(bridge::official_dx11::Detach);
    bool observe10 = false, observe = false, sample = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    observe10 = SourceOption("DevDepthDX10", bridge::SourcePresentation::ParseSwitch) == 1;
    observe = SourceOption("DevDepthDX11", bridge::SourcePresentation::ParseSwitch) == 1;
    sample = observe && SourceOption("DevDepthDX11Gpu", bridge::SourcePresentation::ParseSwitch) == 1;
#endif
    // Register for resource lifetimes before the first carrier request.
    // Each selected producer renews observation only while Scene Feed asks.
    bridge::depth9::Events(true, CaptureBeforeClear9);
    bridge::depth_gl::Events(true, true);
    bridge::depth10::Events(true, true, observe10);
    bridge::depth11::Events(true, sample, observe, true);
    reshade::register_event<Event::init_device>(InitDevice);
    reshade::register_event<Event::destroy_device>(DestroyDevice);
    reshade::register_event<Event::create_swapchain>(CreateSourceChain);
    reshade::register_event<Event::set_fullscreen_state>(SetSourceFullscreen);
  }
  reshade::register_event<Event::init_swapchain>(Init);
  reshade::register_event<Event::present>(Present);
  reshade::register_event<Event::finish_present>(Finish);
  reshade::register_event<Event::destroy_swapchain>(Destroy);
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE host) {
  // At process exit another source thread may have died holding the registry
  // or a graphics lock. ReShade removes the callbacks. The process handle
  // signals the carrier independently of the source's per-chain retirement.
  if (bridge::HostTerminating()) {
    reshade::unregister_addon(module, host);
    return;
  }
  rules::host::Stop();
  rule_owner = nullptr;
  // ReShade unloads after its final manager reference, with event dispatch
  // quiescent. An external host detaching earlier must keep its objects alive
  // through this call. Retire swapchains before their Vulkan device caches.
  std::vector<api::swapchain*> chains;
  std::vector<api::device*> devices;
  {
    std::unique_lock gate(registry);
    accepting = false;
    chains.swap(active_chains);
    devices.swap(active_devices);
  }
  reshade::unregister_event<Event::create_device>(CreateDevice);
  if (enabled) {
    bridge::official_dx11::Shutdown();
    reshade::unregister_event<Event::destroy_command_queue>(bridge::official_dx11::Detach);
    depth_host = nullptr;
    if (legacy_installed.exchange(false)) bridge::legacy::Events(false);
    if (scene11_installed.exchange(false)) bridge::scene11::Events(false, ClearDepth11);
    bridge::depth12::Shutdown();
    if (bridge::depth11::enabled) bridge::depth11::Events(false);
    if (bridge::depth10::enabled) bridge::depth10::Events(false);
    if (bridge::depth9::enabled) bridge::depth9::Events(false);
    if (bridge::depth_gl::enabled) bridge::depth_gl::Events(false);
    reshade::unregister_event<Event::init_device>(InitDevice);
    reshade::unregister_event<Event::destroy_device>(DestroyDevice);
    reshade::unregister_event<Event::create_swapchain>(CreateSourceChain);
    reshade::unregister_event<Event::set_fullscreen_state>(SetSourceFullscreen);
  }
  reshade::unregister_event<Event::init_swapchain>(Init);
  reshade::unregister_event<Event::present>(Present);
  reshade::unregister_event<Event::finish_present>(Finish);
  reshade::unregister_event<Event::destroy_swapchain>(Destroy);
  for (auto* chain : chains) Destroy(chain, false);
  engine::Release();
  for (auto* device : devices) DestroyDevice(device);
  bridge::WglPresentation::Unbind();
  bridge::official_dx9::Shutdown();
  delegate_wgl = nullptr;
  bridge::Fullscreen::Shutdown();
  reshade::unregister_addon(module, host);
}
