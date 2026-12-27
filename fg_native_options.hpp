/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <intrin.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <sl_dlss_g.h>
#include <sl_reflex.h>

#include "../../utils/directx.hpp"
#include "detour_guard.hpp"
#include "driver_game_settings.hpp"
#include "fg_frame.hpp"
#include "fg_input.hpp"
#include "fg_native_delivery.hpp"
#include "fg_native_reflex.hpp"
#include "temporal/dlss_mfg_live_rate.hpp"
#include "temporal/dlss_mfg_reflex_sync.hpp"
#include "temporal/standalone_vfg_display_vrr.hpp"
#include "temporal/streamline_game.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "hdr/config.hpp"
#include "temporal/dev_xefg_stage_timing.hpp"
#endif
#include "lastgasp.hpp"
#include "output_framerate.hpp"
#include "native_fg_frame.hpp"
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
#include "nr_fg_output_probe.hpp"
#endif

namespace renodx::addons::dlss5::fg::native_options {

// These phases describe the SDK's routing decision, not COM completion.
enum class PresentPhase { SDK_BEGIN, SDK_FORWARD, SDK_HANDLED, SDK_FAILED };
// nullopt leaves this swap chain to the game; zero turns an adopted output
// off; any other value is the requested number of physical frames per base.
using GameMfgMultiplier = std::optional<uint32_t> (*)(IDXGISwapChain*) noexcept;
enum class GameMfgPresentPhase { PREPARE, ACCEPTED };
using GameMfgPresent = std::optional<uint32_t> (*)(IDXGISwapChain*,
    const output_framerate::OutputIdentity&, GameMfgPresentPhase) noexcept;

namespace internal {
namespace reflex_sync = temporal_backend::dlss_mfg::reflex_sync;
namespace driver_present = temporal_backend::dlss_mfg::present;
using OptionsChanged = void (*)(bool enabled) noexcept;
using PresentObserved = void (*)(IDXGISwapChain*, UINT, PresentPhase) noexcept;
using Present = HRESULT (*)(IDXGISwapChain*, UINT, UINT, bool&);
using Present1 = HRESULT (*)(IDXGISwapChain*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*, bool&);
static std::atomic<OptionsChanged> options_changed{nullptr};
static std::atomic<PresentObserved> present_observed{nullptr};
static std::atomic<GameMfgMultiplier> game_mfg_multiplier{nullptr};
static std::atomic<GameMfgPresent> game_mfg_present{nullptr};
using ImplicitGameRate = bool (*)() noexcept;
static std::atomic<ImplicitGameRate> implicit_game_rate{nullptr};
static std::atomic<ImplicitGameRate> implicit_game_dynamic{nullptr};
static std::atomic<temporal_backend::dlss_mfg::ReadDynamic> game_mfg_dynamic{nullptr};
static std::atomic<temporal_backend::dlss_mfg::ReadReflexLimit> game_mfg_limit{nullptr};

struct GameMfgRequest {
  uint32_t multiplier = 0;
  temporal_backend::dlss_mfg::DynamicOptions dynamic{};

  bool SameMode(const GameMfgRequest& other) const noexcept {
    // A ceiling changes the next driver request, not the Streamline mode.
    return dynamic.enabled == other.dynamic.enabled
        && (dynamic.enabled ? dynamic.target_fps == other.dynamic.target_fps : multiplier == other.multiplier);
  }
};

struct GameMfgViewport {
  sl::DLSSGOptions requested;
  output_framerate::OutputIdentity output;
  uint32_t forwarded_mode = 0;
  uint64_t history_epoch = 0;
  std::optional<GameMfgRequest> controlled;
  output_framerate::OutputIdentity refused_output;
  GameMfgRequest refused;
  output_framerate::OutputIdentity support_output;
  std::optional<uint32_t> max_generated;
  std::optional<bool> dynamic_supported;
  bool vsync_supported = false;
  bool submitted = false;
  bool owns_pacing = false;
  uint64_t sync_serial = 0;
  reflex_sync::Accepted driver{};
  struct {
    driver_present::Ticket pending;
    uint64_t binding = 0;
    uint8_t submitted = 0;
  } presentation;

  std::optional<bool> DynamicSupport(const output_framerate::OutputIdentity& owner, size_t version) const noexcept {
    if (version < sl::kStructVersion5) return false;
    return (owner && support_output == owner ? dynamic_supported : std::nullopt);
  }

  std::optional<GameMfgRequest> Select(const output_framerate::OutputIdentity& owner,
                                       const sl::DLSSGOptions& original, uint32_t multiplier,
                                       temporal_backend::dlss_mfg::DynamicOptions dynamic) noexcept {
    GameMfgRequest next{.multiplier = (original.mode == sl::DLSSGMode::eOff ? 0u : multiplier)};
    const auto support = DynamicSupport(owner, original.structVersion);
    const bool supported = support.value_or(false);
    // An implicit Auto request keeps a valid fixed Streamline writer when the
    // actual native SDK cannot enter Dynamic. Explicit requests retain their
    // existing rejection/feedback semantics.
    const auto implicit_auto = implicit_game_dynamic.load(std::memory_order_acquire);
    dynamic = temporal_backend::dlss_mfg::ResolveNativeDynamicIntent(dynamic, implicit_auto && implicit_auto(), support);
    if (owner && owner == support_output && max_generated && next.multiplier > 1) {
      const bool rate_denied = (*max_generated == 0 || (next.multiplier - 1 > *max_generated && !(dynamic.enabled && supported)));
      const bool dynamic_denied = dynamic.enabled && support == false;
      if (rate_denied || dynamic_denied) {
        const auto implicit = implicit_game_rate.load(std::memory_order_acquire);
        if (rate_denied && *max_generated > 0 && !dynamic_denied && implicit && implicit()) {
          next.multiplier = (std::min)(5u, *max_generated) + 1u;
        } else {
          refused_output = owner;
          refused = {.multiplier = next.multiplier, .dynamic = dynamic};
          if (output == owner && controlled && !controlled->dynamic.enabled && controlled->multiplier > 1
              && controlled->multiplier - 1 <= *max_generated) return controlled;
          return GameMfgRequest{};  // no previously accepted fixed rate for this output
        }
      }
    }
    if (next.multiplier > 1 && dynamic.enabled && supported) {
      next.dynamic = dynamic;
    }
    if (refused.multiplier != 0 && refused_output == owner && refused.SameMode(next)) {
      if (output == owner && controlled && controlled->multiplier > 1
          && (!controlled->dynamic.enabled || supported)) {
        auto retained = *controlled;
        if (retained.dynamic.enabled) retained.dynamic.maximum = dynamic.enabled ? dynamic.maximum : 0u;
        return retained;
      }
      if (!next.dynamic.enabled) return std::nullopt;
      next.dynamic = {};
    } else {
      refused = {};
    }
    return next;
  }
};
struct GameMfgOptions {
  std::shared_mutex mutex;
  std::unordered_map<uint32_t, GameMfgViewport> viewports;
  uint64_t next_history_epoch = 0;
  uint64_t next_sync_serial = 0;
  // Sleep must not wait for a game's SetOptions/Present call or hold its
  // viewport lock across the Reflex SDK. Reflex itself has no viewport ID.
  std::atomic<output_framerate::OutputIdentity> reflex_output{};
};
static GameMfgOptions game_mfg_options;

// Only the current game's accepted Present can publish this observation.
// Keep Sleep independent of the viewport lock and of display/driver queries.
struct GameVrr {
  struct Sample {
    uint64_t generation = 0, binding = 0;
    int64_t sampled_ns = 0;
    uint32_t preset_fps = 0;
    bool synchronized = false, sl_dynamic = false;
    temporal_backend::standalone_vfg::DriverSleepStatus driver{};
  };
  std::atomic<Sample> sample{};
  bool app_vsync = false;
#if defined(NR_NEXUS_TEST_NATIVE_SDK_CLOCK)
  uint32_t test_hz = 0;
  temporal_backend::standalone_vfg::DriverSleepStatus test_driver{};
#else
  std::once_flag initialize;
  std::optional<temporal_backend::standalone_vfg::DisplayVrrProbe> probe;
#endif
};
static std::atomic<std::shared_ptr<GameVrr>> game_vrr;

inline void PublishGameReflexOutputLocked() {
  output_framerate::OutputIdentity output;
  for (const auto& [_, options] : game_mfg_options.viewports) {
    if (!options.owns_pacing || !output_framerate::IsCurrentOutput(options.output)) continue;
    if (output && output != options.output) {
      output = {};
      break;
    }
    output = options.output;
  }
  if (game_mfg_options.reflex_output.exchange(output, std::memory_order_acq_rel) != output) {
    if (const auto cache = game_vrr.load(std::memory_order_acquire)) {
      cache->sample.store({}, std::memory_order_release);
    }
  }
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct DriverSleepRead {
  const void* device_identity;
  uint64_t source_qpc;
  uint32_t sample;
};
static std::shared_mutex driver_sleep_read_mutex;
static std::optional<DriverSleepRead> pending_driver_sleep_read;
#endif

// Called under the options lock, only after the original SDK accepts the options.
inline void SaveAppliedGameMfgOptions(GameMfgViewport* saved, const output_framerate::OutputIdentity& output,
                                      std::optional<GameMfgRequest> controlled, const sl::DLSSGOptions& forwarded,
                                      bool receipt_pending = false) {
  const auto mode = static_cast<uint32_t>(forwarded.mode);
  const auto off = static_cast<uint32_t>(sl::DLSSGMode::eOff);
  if (!saved->submitted || saved->output != output || saved->controlled.has_value() != controlled.has_value()
      || (saved->forwarded_mode == off) != (mode == off)) {
    saved->history_epoch = ++game_mfg_options.next_history_epoch;
  }
  const bool pacing = output && !receipt_pending && controlled && controlled->multiplier > 1 && mode != off;
  const bool changed = saved->owns_pacing != pacing || saved->output != output;
  if (!changed && pacing && saved->forwarded_mode != mode) {
    if (const auto cache = game_vrr.load(std::memory_order_acquire)) {
      cache->sample.store({}, std::memory_order_release);
    }
  }
  saved->sync_serial = 0;
  if (changed || !pacing || !saved->controlled || saved->controlled->dynamic != controlled->dynamic
      || saved->controlled->multiplier != controlled->multiplier) {
    saved->driver = {};
    saved->presentation = {};
  }
  saved->output = output;
  saved->controlled = controlled;
  saved->forwarded_mode = mode;
  saved->submitted = true;
  saved->owns_pacing = pacing;
  if (changed) PublishGameReflexOutputLocked();
}
static std::atomic_bool stopped{false};
static std::atomic_bool decisions_ready{false};
static std::atomic_uint64_t native_create_generation{0};
static thread_local uint32_t present_depth = 0;
static thread_local std::optional<output_framerate::OutputIdentity> options_output;
#if defined(NR_NEXUS_TEST_NATIVE_SDK_CLOCK)
static thread_local int64_t test_now_ns = 0;
#endif

inline int64_t NowNs() {
#if defined(NR_NEXUS_TEST_NATIVE_SDK_CLOCK)
  if (test_now_ns != 0) return test_now_ns;
#endif
  return output_framerate::NowNs();
}

inline uint32_t GameVrrPreset(const output_framerate::OutputIdentity& output, uint64_t binding,
                              bool dynamic_only = false) noexcept {
  const auto cache = game_vrr.load(std::memory_order_acquire);
  if (!cache || !output || game_mfg_options.reflex_output.load(std::memory_order_acquire) != output
      || temporal_backend::sl_game::output_reflex.load(std::memory_order_acquire)) return 0;
  const auto sample = cache->sample.load(std::memory_order_acquire);
  if (sample.generation != output.generation || sample.binding != binding
      || (dynamic_only && !sample.sl_dynamic && !sample.driver.dynamic)
      || !sample.driver.ReflexVrr(cache->app_vsync && sample.synchronized)) return 0;
  const auto age = NowNs() - sample.sampled_ns;
  return (age >= 0 && age < 750'000'000 ? sample.preset_fps : 0u);
}

struct State {
  std::shared_mutex mutex;
  PFun_slDLSSGSetOptions* real = nullptr;
  PFun_slDLSSGGetState* get_state = nullptr;
  detour_guard::Record record;
  detour_guard::Record get_state_record;
  Present present = nullptr;
  Present1 present1 = nullptr;
  detour_guard::Record present_record;
  detour_guard::Record present1_record;
  uint64_t create_probe_generation = 0;
  int64_t next_options_lookup_ns = 0;
  bool installed = false;
};
static State state;

static reflex_sync::Set set_reflex_sync = nullptr;
static detour_guard::Record sync_record;
static std::atomic_bool sync_attached{false};
static int64_t next_sync_probe_ns = 0;

static int32_t __cdecl HookedSetReflexSync(IUnknown* device, reflex_sync::Parameters* parameters) noexcept {
  if (stopped.load(std::memory_order_acquire)) return set_reflex_sync(device, parameters);
  return reflex_sync::Scope::Forward(set_reflex_sync, device, parameters, renodx::utils::directx::NativeIdentity);
}

static const detour_guard::Hook SYNC_HOOK{
    "NvAPI_D3D_SetReflexSync", reinterpret_cast<void**>(&set_reflex_sync),
    reinterpret_cast<void*>(&HookedSetReflexSync), &sync_record};

using AsyncMarker = int32_t(__cdecl*)(ID3D12CommandQueue*, driver_present::Marker*);
static AsyncMarker async_marker = nullptr;
static detour_guard::Record async_marker_record;
static std::atomic_bool async_marker_attached{false};

static int32_t __cdecl HookedAsyncMarker(ID3D12CommandQueue* queue, driver_present::Marker* marker) noexcept {
  const auto result = async_marker(queue, marker);
  if (stopped.load(std::memory_order_acquire)) return result;
  static thread_local driver_present::Worker worker;
  if (!marker || marker->version != driver_present::VERSION) {
    worker = {};
    return result;
  }
  const auto source = reinterpret_cast<uintptr_t>(queue);
  const auto queue_device = [queue]() noexcept -> uintptr_t {
    Microsoft::WRL::ComPtr<IUnknown> owner;
    if (!queue || FAILED(queue->GetDevice(IID_PPV_ARGS(&owner)))) return 0;
    return reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(owner.Get()));
  };
  if (marker->type == driver_present::START || marker->type == driver_present::END) {
    reflex_sync::Scope::ObserveApplication(source, *marker, result == 0, renodx::utils::directx::NativeIdentity, queue_device);
  } else if (marker->type >= driver_present::RENDER_START && marker->type <= driver_present::PRESENT_END) {
    uintptr_t device = 0;
    if (marker->type == driver_present::RENDER_START && result == 0 && driver_present::Ticket::Pending(marker->frame)) {
      device = queue_device();
    }
    worker.Observe(source, *marker, device, result == 0);
  }
  return result;
}

static const detour_guard::Hook ASYNC_MARKER_HOOK{
    "NvAPI_D3D12_SetAsyncFrameMarker", reinterpret_cast<void**>(&async_marker),
    reinterpret_cast<void*>(&HookedAsyncMarker), &async_marker_record};

inline void DisableDriverHook(const detour_guard::Hook& hook, std::atomic_bool& attached) noexcept {
  if (attached.exchange(false, std::memory_order_acq_rel)) {
    detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
  }
}

// Installation facts are separate from observed calls. These bits never grant
// a frame; the existing bounded source log uses them to explain a missing scope.
enum FrameHook : uint32_t {
  OPTIONS_ATTACHED = 1u << 0,
  REFLEX_ATTACHED = 1u << 1,
  PRESENT_RESOLVED = 1u << 2,
  PRESENT1_RESOLVED = 1u << 3,
  PRESENT_ATTACHED = 1u << 4,
  PRESENT1_ATTACHED = 1u << 5,
  PRESENT_ENTERED = 1u << 6,
  PRESENT_MATCHED = 1u << 7,
  PRESENT_HANDLED = 1u << 8,
  PRESENT_FORWARDED = 1u << 9,
  GET_STATE_ATTACHED = 1u << 10,
  GET_STATE_OBSERVED = 1u << 11,
  CREATE_PROVIDER_SELECTED = 1u << 13,
  CREATE_PROVIDER_AMBIGUOUS = 1u << 14,
  CREATE_STACK_CAPTURED = 1u << 15,
  CREATE_GATEWAY_FOUND = 1u << 16,
  CREATE_IMAGE_REVALIDATED = 1u << 17,
  CREATE_CONFLICTS_WITH_SDK = 1u << 18,
  CHI_BOUNDARIES_ATTACHED = 1u << 19,
  CHI_REQUEST_OBSERVED = 1u << 20,
  CHI_PRESENT_OBSERVED = 1u << 21,
  CHI_BASE_ONLY_OBSERVED = 1u << 22,
};
static std::atomic_uint32_t frame_hooks{0};

inline void NoteFrameHookFacts(uint32_t facts) {
  if ((frame_hooks.load(std::memory_order_relaxed) & facts) != facts) {
    frame_hooks.fetch_or(facts, std::memory_order_relaxed);
  }
}

struct ReflexMarkerHook {
  HMODULE module = nullptr;
  frame_source::SetMarker real = nullptr;
  detour_guard::Record record;
  bool installed = false;
};
static ReflexMarkerHook reflex_marker;
static ReflexMarkerHook pcl_marker;
struct MarkerForwarding {
  frame_source::SetMarker real;
  sl::PCLMarker marker;
  uint32_t frame;
};
static thread_local const MarkerForwarding* forwarding_marker = nullptr;

struct NativeCreateOrigin {
  struct Image {
    HMODULE module;
    uint64_t identity;
  };
  std::array<Image, 24> images{};
  size_t count = 0;
};
static std::mutex native_create_mutex;
static NativeCreateOrigin native_create_origin;

static sl::Result ObserveGameMarker(frame_source::SetMarker real, sl::PCLMarker marker, const sl::FrameToken& frame) {
  if (stopped.load(std::memory_order_acquire)) return real(marker, frame);
  const uint32_t token = static_cast<uint32_t>(frame);
  if (forwarding_marker != nullptr && forwarding_marker->real != real
      && forwarding_marker->marker == marker && forwarding_marker->frame == token) {
    // Reflex can forward the same event through PCL. A distinct reentrant
    // PresentStart still has to invalidate competing frame ownership.
    return real(marker, frame);
  }
  PinRuntimeCallback();
  const MarkerForwarding current{real, marker, token};
  struct Forwarding {
    const MarkerForwarding* previous;
    ~Forwarding() { forwarding_marker = previous; }
  } forwarding{std::exchange(forwarding_marker, &current)};
  const auto result = frame_source::ObserveMarker(real, marker, frame, NowNs);
  if (result == sl::Result::eOk && input::route.Selected() == input::Source::DLSS_G
      && static_cast<uint32_t>(marker) <= static_cast<uint32_t>(sl::PCLMarker::eRenderSubmitEnd)) {
    native_reflex::target.Mark(token, static_cast<uint8_t>(marker));
  }
  return result;
}

static sl::Result HookedReflexMarker(sl::PCLMarker marker, const sl::FrameToken& frame) {
  return ObserveGameMarker(reflex_marker.real, marker, frame);
}

static sl::Result HookedPCLMarker(sl::PCLMarker marker, const sl::FrameToken& frame) {
  return ObserveGameMarker(pcl_marker.real, marker, frame);
}

static const detour_guard::Hook REFLEX_MARKER_HOOK[] = {{
    .name = "slReflexSetMarker", .real = reinterpret_cast<void**>(&reflex_marker.real),
    .detour = reinterpret_cast<void*>(&HookedReflexMarker), .record = &reflex_marker.record,
}};

struct ReflexLimitStatus {
  uint32_t limit_us = 0;
  bool known = false;
  bool refused = false;
};

struct ReflexSleepHook {
  std::mutex mutex;
  PFun_slReflexSetOptions* options = nullptr;
  PFun_slReflexSleep* sleep = nullptr;
  detour_guard::Record options_record, sleep_record;
  // Retain the latest replayable game contract even when a nonzero cap
  // disqualifies the frame from the separate XeLL handoff.
  std::optional<sl::ReflexOptions> requested;
  std::optional<uint32_t> refused_limit;
  std::atomic<ReflexLimitStatus> applied_limit{};
  bool yielded = false;

  sl::Result Apply(const sl::ReflexOptions& value) const noexcept {
    return temporal_backend::sl_game::SleepOptionsUpdate(options).Apply(value);
  }

  bool CanHandOff(bool game_sleep_active) const noexcept {
    // SleepStatus reports a measured interval, not the requested cap. Never
    // silence an existing game wait whose configuration was missed.
    return options && sleep && (!game_sleep_active || applied_limit.load(std::memory_order_acquire).known);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  std::atomic_bool observation_only{false};
#endif
  int64_t next_probe_ns = 0;
};
static ReflexSleepHook reflex_sleep;

inline bool ReplayableReflex(const sl::ReflexOptions& options) noexcept {
  return options.structVersion == sl::kStructVersion1 && options.next == nullptr;
}

inline bool CanTranslateReflex(const sl::ReflexOptions& options) noexcept {
  // A game's explicit Reflex limiter is a separate player choice. Keep it
  // with Reflex rather than introducing a second wait or dropping the cap.
  return ReplayableReflex(options) && options.frameLimitUs == 0
      && (options.mode == sl::ReflexMode::eLowLatency || options.mode == sl::ReflexMode::eLowLatencyWithBoost);
}

inline std::optional<uint32_t> RequestedGameReflexLimit() noexcept {
  const auto read = game_mfg_limit.load(std::memory_order_acquire);
  if (!read || !game_mfg_multiplier.load(std::memory_order_acquire) || stopped.load(std::memory_order_acquire)
      || !reflex_sleep.sleep || reflex_sleep.yielded || temporal_backend::sl_game::output_reflex.load(std::memory_order_acquire)) {
    return std::nullopt;
  }
  const auto limit = read();
  if (!limit || input::route.Current()) return std::nullopt;
  const auto output = game_mfg_options.reflex_output.load(std::memory_order_acquire);
  if (!output) return std::nullopt;
  const auto binding = output_framerate::CurrentNativeBindingGeneration(output);
  if (!binding || temporal_backend::dlss_mfg::PreferNativeVrr(limit, GameVrrPreset(output, *binding, true))) {
    return std::nullopt;
  }
  return limit;
}

// The game setter and our hot changes share the same non-thread-safe SDK
// entry point. Call only under reflex_sleep.mutex, before the game's wait.
inline void ApplyGameReflexLimit(std::optional<uint32_t> limit, bool force_restore = false) noexcept {
  namespace clock = temporal_backend::sl_game;
  if (!reflex_sleep.requested || reflex_sleep.yielded || !reflex_sleep.options) return;
  const clock::SleepOptionsUpdate update(reflex_sleep.options);
  if (clock::output_reflex.load(std::memory_order_acquire)) return;
  auto status = reflex_sleep.applied_limit.load(std::memory_order_acquire);
  if (!status.known) return;
  const auto original = reflex_sleep.requested->frameLimitUs;
  const auto target = temporal_backend::dlss_mfg::AdditionalLimit(original, limit).value_or(original);
  auto options = *reflex_sleep.requested;
  options.frameLimitUs = status.limit_us;
  const bool overwritten = clock::device_sleep.load(std::memory_order_acquire) != clock::DeviceSleepMode::From(options);
  if (status.limit_us == target && !overwritten) {
    if (!status.refused) return;
    status.refused = false;
  } else if (!force_restore && reflex_sleep.refused_limit == target && target != original) {
    // Keep a refused Nexus cap suppressed, but restore the last accepted
    // contract if private off has since cleared the shared device.
    if (overwritten) update.Apply(options);
    return;
  } else {
    options.frameLimitUs = target;
    status.refused = update.Apply(options) != sl::Result::eOk;
    if (!status.refused) status.limit_us = target;
    else if (overwritten && target != original && update.Apply(*reflex_sleep.requested) == sl::Result::eOk) {
      status.limit_us = original;
    }
  }
  reflex_sleep.refused_limit = status.refused ? std::optional(target) : std::nullopt;
  reflex_sleep.applied_limit.store(status, std::memory_order_release);
}

inline void ReleaseInactiveGameReflexLimit() noexcept {
  if (!game_mfg_limit.load(std::memory_order_acquire) || game_mfg_options.reflex_output.load(std::memory_order_acquire)) return;
  // Off may also end the game's Sleep loop. Restore immediately if idle,
  // without blocking Present behind an in-flight game wait.
  std::unique_lock lock(reflex_sleep.mutex, std::try_to_lock);
  if (lock.owns_lock() && !game_mfg_options.reflex_output.load(std::memory_order_acquire)) {
    ApplyGameReflexLimit(std::nullopt);
  }
}

inline bool YieldReflexSleep() noexcept {
  if (reflex_sleep.yielded) return true;
  auto statistics_only = *reflex_sleep.requested;
  statistics_only.mode = sl::ReflexMode::eOff;
  reflex_sleep.yielded = reflex_sleep.Apply(statistics_only) == sl::Result::eOk;
  return reflex_sleep.yielded;
}

inline void RestoreReflexSleep() noexcept {
  if (reflex_sleep.yielded && reflex_sleep.requested
      && reflex_sleep.Apply(*reflex_sleep.requested) == sl::Result::eOk) reflex_sleep.yielded = false;
}

static sl::Result HookedGameReflexOptions(const sl::ReflexOptions& options) {
  if (!stopped.load(std::memory_order_acquire)) PinRuntimeCallback();
  std::lock_guard lock(reflex_sleep.mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (reflex_sleep.observation_only.load(std::memory_order_acquire)) {
    const auto result = reflex_sleep.options(options);
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameOptions", TraceLoggingLevel(5),
          TraceLoggingUInt32(static_cast<uint32_t>(options.mode), "Mode"), TraceLoggingUInt32(options.frameLimitUs, "CapUs"),
          TraceLoggingBool(false, "Transferable"), TraceLoggingInt32(static_cast<int32_t>(result), "Result"));
    }
    return result;
  }
#endif
  const bool known = ReplayableReflex(options);
  const bool transferable = !stopped.load(std::memory_order_acquire) && CanTranslateReflex(options);
  namespace clock = temporal_backend::sl_game;
  const auto requested = known ? RequestedGameReflexLimit() : std::nullopt;
  const clock::SleepOptionsUpdate update(reflex_sleep.options);
  const bool private_wait = clock::output_reflex.load(std::memory_order_acquire);
  const auto contribution = private_wait ? std::optional{update.OutputLimit()} : requested;
  const auto limit = known ? temporal_backend::dlss_mfg::AdditionalLimit(options.frameLimitUs, contribution)
                           : std::nullopt;
  bool refused = false;
  sl::Result result;
  if (transferable && reflex_sleep.yielded && !private_wait) {
    auto statistics_only = options;
    statistics_only.mode = sl::ReflexMode::eOff;
    result = update.Apply(statistics_only);
  } else if (limit && *limit != options.frameLimitUs) {
    // A title may refresh mode and PCL fields every frame. Forward it once
    // with only the limit changed, falling back to the real game call.
    // A mode change gives a refused interval a fresh try. A new PCL
    // receiver by itself does not change the device contract.
    refused = reflex_sleep.refused_limit == limit && reflex_sleep.requested
        && reflex_sleep.requested->mode == options.mode
        && reflex_sleep.requested->useMarkersToOptimize == options.useMarkersToOptimize;
    auto forwarded = options;
    forwarded.frameLimitUs = *limit;
    result = update.Apply(refused ? options : forwarded);
    if (!refused && result != sl::Result::eOk) {
      refused = true;
      result = update.Apply(options);
    }
  } else {
    result = update.Apply(options);
  }
  if (result == sl::Result::eOk) {
    temporal_backend::sl_game::game_limit_us.store(options.frameLimitUs, std::memory_order_release);
    temporal_backend::sl_game::game_boost.store(options.mode == sl::ReflexMode::eLowLatencyWithBoost, std::memory_order_release);
    if (known) reflex_sleep.requested = options;
    else reflex_sleep.requested.reset();
    if (!transferable || private_wait) reflex_sleep.yielded = false;
    reflex_sleep.refused_limit = refused ? limit : std::nullopt;
    reflex_sleep.applied_limit.store({.limit_us = refused ? options.frameLimitUs : limit.value_or(options.frameLimitUs),
        .known = known, .refused = refused}, std::memory_order_release);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    const auto applied = reflex_sleep.applied_limit.load(std::memory_order_acquire);
    TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameOptions", TraceLoggingLevel(5),
        TraceLoggingUInt32(static_cast<uint32_t>(options.mode), "Mode"), TraceLoggingUInt32(options.frameLimitUs, "CapUs"),
        TraceLoggingBool(result == sl::Result::eOk && applied.known && !reflex_sleep.yielded, "LimitKnown"),
        TraceLoggingUInt32(applied.limit_us, "AppliedLimitUs"), TraceLoggingBool(refused, "LimitRefused"),
        TraceLoggingBool(transferable, "Transferable"), TraceLoggingInt32(static_cast<int32_t>(result), "Result"));
  }
#endif
  return result;
}

static sl::Result HookedGameReflexSleep(const sl::FrameToken& frame) {
  using native_reflex::WaitResult;
  if (!stopped.load(std::memory_order_acquire)) PinRuntimeCallback();
  std::unique_lock lock(reflex_sleep.mutex);
  const auto sleep = reflex_sleep.sleep;
  const auto token = static_cast<uint32_t>(frame);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (reflex_sleep.observation_only.load(std::memory_order_acquire)) {
    namespace trace = temporal_backend::xefg_stage_timing;
    const bool observed = trace::Enabled();
    LARGE_INTEGER begin{}, end{};
    lock.unlock();
    if (observed) QueryPerformanceCounter(&begin);
    const auto result = sleep(frame);
    if (observed) {
      QueryPerformanceCounter(&end);
      TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameSleep", TraceLoggingLevel(5),
          TraceLoggingUInt32(token, "FrameToken"), TraceLoggingBool(false, "OptionsKnown"),
          TraceLoggingBool(false, "NativeYielded"), TraceLoggingUInt8(static_cast<uint8_t>(WaitResult::ORIGINAL), "Owner"),
          TraceLoggingInt32(static_cast<int32_t>(result), "ReflexResult"),
          TraceLoggingInt64(begin.QuadPart, "OriginalSleepBeginQpc"), TraceLoggingInt64(end.QuadPart, "OriginalSleepEndQpc"));
    }
    return result;
  }
#endif
  if (reflex_sleep.requested && !temporal_backend::sl_game::output_reflex.load(std::memory_order_acquire)) {
    ApplyGameReflexLimit(RequestedGameReflexLimit());
  }
  if (temporal_backend::sl_game::output_reflex.load(std::memory_order_acquire)) {
    // The physical writer starts the next interval before returning from
    // Present. The game's own PCL markers continue to identify its input.
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "NativeFgOutputReflex", TraceLoggingLevel(5),
          TraceLoggingUInt32(token, "FrameToken"));
    }
#endif
    return sl::Result::eOk;
  }
  const auto wait = !stopped.load(std::memory_order_acquire) && reflex_sleep.options != nullptr && reflex_sleep.requested
                        && CanTranslateReflex(*reflex_sleep.requested)
                        && reflex_sleep.applied_limit.load(std::memory_order_acquire).limit_us == 0
                      ? native_reflex::target.Sleep(token, &YieldReflexSleep) : WaitResult::ORIGINAL;
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool options_known = reflex_sleep.requested.has_value();
  const auto applied = reflex_sleep.applied_limit.load(std::memory_order_acquire);
#endif
  if (wait == WaitResult::ORIGINAL) {
    RestoreReflexSleep();
    // Games can set options on their render thread while simulation waits in
    // the native driver. Only a transferred clock needs an exclusive handoff.
    if (!reflex_sleep.yielded) lock.unlock();
  }
  const auto result = sleep(frame);
  if (wait == WaitResult::FAILED_AFTER_TRANSFER) RestoreReflexSleep();
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    const bool yielded = lock.owns_lock() && reflex_sleep.yielded;
    TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameSleep", TraceLoggingLevel(5),
        TraceLoggingUInt32(token, "FrameToken"), TraceLoggingBool(options_known, "OptionsKnown"),
        TraceLoggingBool(applied.known && !yielded, "LimitKnown"),
        TraceLoggingUInt32(applied.limit_us, "AppliedLimitUs"), TraceLoggingBool(applied.refused, "LimitRefused"),
        TraceLoggingBool(yielded, "NativeYielded"), TraceLoggingUInt8(static_cast<uint8_t>(wait), "Owner"),
        TraceLoggingInt32(static_cast<int32_t>(result), "ReflexResult"));
  }
#endif
  return result;
}

static const detour_guard::Hook REFLEX_SLEEP_HOOKS[] = {
    {.name = "slReflexSetOptions", .real = reinterpret_cast<void**>(&reflex_sleep.options),
     .detour = reinterpret_cast<void*>(&HookedGameReflexOptions), .record = &reflex_sleep.options_record},
    {.name = "slReflexSleep", .real = reinterpret_cast<void**>(&reflex_sleep.sleep),
     .detour = reinterpret_cast<void*>(&HookedGameReflexSleep), .record = &reflex_sleep.sleep_record},
};

static const detour_guard::Hook PCL_MARKER_HOOK[] = {{
    .name = "slPCLSetMarker", .real = reinterpret_cast<void**>(&pcl_marker.real),
    .detour = reinterpret_cast<void*>(&HookedPCLMarker), .record = &pcl_marker.record,
}};

inline uintptr_t CurrentNativeBackbuffer(IUnknown* chain) {
  if (chain == nullptr) return 0;
  Microsoft::WRL::ComPtr<IDXGISwapChain3> swapchain;
  Microsoft::WRL::ComPtr<IUnknown> backbuffer;
  if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&swapchain)))
      || FAILED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)))) return 0;
  return reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer.Get()));
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct ViewDiagnostics {
  std::atomic_uint64_t sdk{0}, registered{0}, buffer{0}, binding{0}, marker{0}, tag{0}, conflict{0};
  std::atomic_uint64_t bb{0}, extent{0}, clear{0}, unregistered{0}, bound{0}, framed{0}, scaling{0};
  std::atomic_uint64_t fg{0}, fg_view{0}, fg_inner{0}, fg_direct{0}, fg_published{0}, ngx_fg{0}, ngx_bb{0};
  std::atomic_uint64_t owner_bb{0}, unbound{0}, invalid{0}, changed{0}, unbound_marker_bb{0};
  std::atomic_uint64_t scaling_framed{0}, scaling_valid{0}, scaling_owner{0};
  std::atomic_uint64_t hudless{0}, hudless_framed{0}, hudless_valid{0}, hudless_owner{0};
  std::atomic_uint64_t ngx_input{0}, ngx_owner{0}, ngx_ok{0}, ngx_replaced{0}, ngx_receipt{0};
  std::atomic_uint64_t ngx_known{0}, ngx_zero{0}, ngx_original_bb{0};

  // GetBuffer and a registered swapchain alone do not prove that the SDK
  // returned a physical buffer of the current output generation.
  void ObserveSdk(const output_framerate::OutputIdentity& output, uintptr_t back_buffer,
                  uint64_t started_binding, bool has_marker) {
    const auto current = output_framerate::CurrentNativeBindingGeneration(output);
    if (!current) {
      ++invalid;
      return;
    }
    if (*current != started_binding) ++changed;
    if (!*current) ++unbound;
    if (!back_buffer || output_framerate::MatchPresentColorOwner(output, back_buffer) != output) return;
    ++owner_bb;
    if (!*current && !started_binding && has_marker) ++unbound_marker_bb;
  }

  void ObserveNgx(bool success, bool replaced, const output_framerate::OutputIdentity& output,
                  const output_framerate::OutputIdentity& receipt, const void* input,
                  std::optional<uint64_t> generation) {
    if (input) ++ngx_input;
    if (output) ++ngx_owner;
    if (success) ++ngx_ok;
    if (replaced) ++ngx_replaced;
    if (receipt) ++ngx_receipt;
    if (generation) {
      ++ngx_known;
      if (!*generation) ++ngx_zero;
    }
    // Same successful, unmodified original as ngx_bb, before its positive binding requirement.
    if (success && !replaced && output && receipt == output && input) ++ngx_original_bb;
  }
};
inline ViewDiagnostics view_diagnostics;
#endif

struct PresentDecisionScope {
  static inline thread_local const PresentDecisionScope* active = nullptr;
  static inline thread_local const PresentDecisionScope* publishing = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  static inline thread_local const PresentDecisionScope* diagnostic_opening = nullptr;
#endif

  IDXGISwapChain* swapchain;
  UINT flags;
  PresentObserved callback = nullptr;
  output_framerate::OutputIdentity output_identity;
  uintptr_t native_swapchain = 0;
  uint64_t binding_generation = 0;
  uint64_t present_call = 0;
  uint64_t physical_call = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  int64_t diagnostic_began_ns = 0;
#endif
  uintptr_t sdk_back_buffer = 0;
  uintptr_t application_back_buffer = 0;
  bool application_tags_conflicting = false;
  std::optional<output_framerate::NativeApplicationFrame> application_frame;
  const PresentDecisionScope* previous = active;
  std::optional<frame_source::SdkScope> frame_scope;

  PresentDecisionScope(IDXGISwapChain* output, UINT present_flags) : swapchain(output), flags(present_flags) {
    const bool observing = !stopped.load(std::memory_order_acquire) && (flags & DXGI_PRESENT_TEST) == 0;
    if (observing) {
      native_swapchain = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(swapchain));
    }
    const bool outermost = present_depth++ == 0;
    if (outermost && observing) {
      output_identity = output_framerate::MatchNativeSwapchain(native_swapchain);
      NoteFrameHookFacts(PRESENT_ENTERED | (output_identity ? PRESENT_MATCHED : 0u));
      const auto call = output_framerate::BeginNativeOutputPresent(output_identity, GetCurrentThreadId(), NowNs());
      binding_generation = call.binding;
      present_call = call.serial;
      physical_call = call.physical_serial;
#if defined(NR_NEXUS_DEV_CONTROL)
      diagnostic_began_ns = output_framerate::NowNs();
#endif
    }
    frame_scope.emplace(native_swapchain, observing && (!outermost || output_identity), NowNs());
    if (outermost && observing) {
      if (output_identity) {
        const bool has_tags = output_framerate::HasNativeApplicationTags(output_identity);
        sdk_back_buffer = CurrentNativeBackbuffer(swapchain);
        if (has_tags && sdk_back_buffer != 0) {
          application_back_buffer = sdk_back_buffer;
          application_frame = output_framerate::TakeNativeApplicationFrame(output_identity, binding_generation,
              application_back_buffer, NowNs(), &application_tags_conflicting);
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      namespace timing = temporal_backend::xefg_stage_timing;
      if (hdr::Requested() && input::route.Selected() == input::Source::DLSS_G && timing::Enabled()) {
        static std::atomic_uint32_t samples{0};
        if (samples.load(std::memory_order_relaxed) < 12 && samples.fetch_add(1, std::memory_order_relaxed) < 12) {
          Microsoft::WRL::ComPtr<IDXGISwapChain3> face;
          Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
          DXGI_SWAP_CHAIN_DESC1 chain{};
          UINT index = UINT_MAX;
          if (SUCCEEDED(swapchain->QueryInterface(IID_PPV_ARGS(&face)))) {
            face->GetDesc1(&chain);
            index = face->GetCurrentBackBufferIndex();
            face->GetBuffer(index, IID_PPV_ARGS(&buffer));
          }
          const auto desc = (buffer ? buffer->GetDesc() : D3D12_RESOURCE_DESC{});
          TraceLoggingWrite(timing::Provider(), "NativeSlHdrSdkPresentColor", TraceLoggingLevel(5),
              TraceLoggingPointer(swapchain, "SdkFace"), TraceLoggingUInt64(native_swapchain, "SdkSwapchain"),
              TraceLoggingUInt64(output_identity.swapchain, "Output"), TraceLoggingUInt64(output_identity.generation, "Generation"),
              TraceLoggingUInt64(present_call, "SdkPresentCall"), TraceLoggingUInt64(physical_call, "PhysicalPresentCall"),
              TraceLoggingUInt32(chain.Format, "ChainFormat"), TraceLoggingUInt32(chain.BufferCount, "BufferCount"),
              TraceLoggingUInt32(index, "Index"), TraceLoggingPointer(buffer.Get(), "Resource"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(buffer.Get())), "NativeResource"),
              TraceLoggingUInt32(desc.Format, "Format"), TraceLoggingUInt64(desc.Width, "Width"),
              TraceLoggingUInt32(desc.Height, "Height"), TraceLoggingUInt32(desc.Flags, "Flags"));
        }
      }
      if (timing::Enabled() && (sdk_back_buffer != 0 || !output_identity)) {
        TraceLoggingWrite(timing::Provider(), "NativeFgXeFGPresentIdentity", TraceLoggingLevel(5),
            TraceLoggingUInt64(native_swapchain, "SdkSwapchain"),
            TraceLoggingUInt64(output_identity.swapchain, "Output"),
            TraceLoggingUInt64(output_identity.device, "Device"),
            TraceLoggingUInt64(output_identity.generation, "OutputGeneration"),
            TraceLoggingUInt64(binding_generation, "BindingGeneration"),
            TraceLoggingUInt64(sdk_back_buffer, "SdkBackbuffer"),
            TraceLoggingUInt64(present_call, "SdkPresentCall"),
            TraceLoggingUInt64(physical_call, "PhysicalPresentCall"));
      }
#endif
      callback = present_observed.load(std::memory_order_acquire);
      if (callback != nullptr) {
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto* opening = std::exchange(diagnostic_opening, this);
#endif
        callback(swapchain, flags, PresentPhase::SDK_BEGIN);
#if defined(NR_NEXUS_DEV_CONTROL)
        diagnostic_opening = opening;
#endif
      }
    }
    active = (!outermost && observing && previous != nullptr && previous->native_swapchain == native_swapchain
        ? previous : this);
  }
  void Publish(HRESULT result, bool skip, reflex_sync::Accepted driver = {}) const {
    const auto now = NowNs();
    std::optional<uint32_t> present_start;
    if (frame_scope && frame_scope->claim && output_identity && sdk_back_buffer && SUCCEEDED(result)) {
      const auto marker = frame_source::CurrentFrame(native_swapchain, now);
      if (marker.available) present_start = marker.frame;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (callback) {
      ++view_diagnostics.sdk;
      if (output_identity) {
        ++view_diagnostics.registered;
        view_diagnostics.ObserveSdk(output_identity, sdk_back_buffer, binding_generation, present_start.has_value());
      }
      if (sdk_back_buffer) ++view_diagnostics.buffer;
      if (binding_generation) ++view_diagnostics.binding;
      if (present_start) ++view_diagnostics.marker;
      if (application_frame) ++view_diagnostics.tag;
      if (application_tags_conflicting || (application_frame && present_start && *present_start != application_frame->index)) {
        ++view_diagnostics.conflict;
      }
    }
#endif
    active = previous;
    if (output_identity && !stopped.load(std::memory_order_acquire)) {
      if (SUCCEEDED(result)) {
        NoteFrameHookFacts(skip ? PRESENT_HANDLED : PRESENT_FORWARDED);
      }
      output_framerate::ObserveNativePresent(output_identity, SUCCEEDED(result), NowNs(),
          skip, binding_generation, application_frame,
          {.call = present_call, .first_backbuffer = sdk_back_buffer, .sdk_thread = GetCurrentThreadId(),
           .registered_scope = physical_call != 0, .physical_call = physical_call,
           .driver_maximum = driver.maximum, .driver_target_fps = driver.target_fps,
           .present_start = present_start, .conflicting_frame = application_tags_conflicting});
    }
    if (callback != nullptr) {
      const auto* outer = std::exchange(publishing, this);
      callback(swapchain, flags, FAILED(result) ? PresentPhase::SDK_FAILED
          : (skip ? PresentPhase::SDK_HANDLED : PresentPhase::SDK_FORWARD));
      publishing = outer;
    }
  }
  ~PresentDecisionScope() {
    active = previous;
    --present_depth;
  }
};

struct ChiDelivery {
  chi::Entrypoints real;
  detour_guard::Record request;
  detour_guard::Record boundary;
  detour_guard::Record present;
  std::atomic_bool ready{false};
};
static ChiDelivery chi_delivery;
static std::atomic_uint64_t pre_colour_serial{0};

struct ChiBoundary {
  void* context = nullptr;
  uint32_t frame = 0;
  int32_t generated = -1;
};
static thread_local ChiBoundary chi_boundary;
static thread_local output_framerate::OutputIdentity base_only_source;

inline bool ObserveChi(void* context) noexcept {
  return context != nullptr && chi_delivery.ready.load(std::memory_order_acquire)
      && !stopped.load(std::memory_order_acquire)
      && *static_cast<void* const**>(context) == chi_delivery.real.table;
}

static void HookedChiRequest(void* context, uint32_t frame, uint32_t interval, uint32_t flags,
                            const void* parameters) {
  if (ObserveChi(context)) {
    PinRuntimeCallback();
    const auto* present = PresentDecisionScope::active;
    if (present != nullptr && (flags & DXGI_PRESENT_TEST) == 0
        && output_framerate::RecordNativeColourRequest(present->output_identity, present->binding_generation,
            present->present_call, frame, pre_colour_serial.load(std::memory_order_acquire))) {
      NoteFrameHookFacts(CHI_REQUEST_OBSERVED);
    }
  }
  chi_delivery.real.request(context, frame, interval, flags, parameters);
}

static void HookedChiBoundary(void* context, uint32_t frame, int32_t generated, bool begin,
                             uint32_t interval, uint32_t flags, const void* parameters) {
  if (ObserveChi(context)) {
    PinRuntimeCallback();
    chi_boundary = (begin && (flags & DXGI_PRESENT_TEST) == 0 ? ChiBoundary{context, frame, generated}
                                                            : ChiBoundary{});
  }
  chi_delivery.real.boundary(context, frame, generated, begin, interval, flags, parameters);
}

static int HookedChiPresent(void* context, void* swapchain, uint32_t interval, uint32_t flags, void* parameters) {
  const auto outer = std::exchange(base_only_source, {});
  if (ObserveChi(context) && swapchain != nullptr && chi_boundary.context == context
      && (flags & DXGI_PRESENT_TEST) == 0) {
    PinRuntimeCallback();
    // A boundary alone has no swapchain. Consume it only inside the actual
    // native presentation of the exact registered physical chain.
    const auto boundary = std::exchange(chi_boundary, {});
    const auto endpoint = reinterpret_cast<uintptr_t>(
        renodx::utils::directx::NativeIdentity(static_cast<IDXGISwapChain*>(swapchain)));
    const auto output = output_framerate::MatchNativeSwapchain(endpoint);
    if (output) {
      NoteFrameHookFacts(CHI_PRESENT_OBSERVED);
      if (output_framerate::ConsumeNativeBaseOnlySource(output, endpoint, boundary.frame,
              boundary.generated >= 0, pre_colour_serial.load(std::memory_order_acquire))) {
        base_only_source = output;
        NoteFrameHookFacts(CHI_BASE_ONLY_OBSERVED);
      }
    }
  }
  const auto result = chi_delivery.real.present(context, swapchain, interval, flags, parameters);
  base_only_source = outer;
  return result;
}

static const detour_guard::Hook CHI_HOOKS[] = {
    {"CHI delimitPresentRequest", reinterpret_cast<void**>(&chi_delivery.real.request),
        reinterpret_cast<void*>(&HookedChiRequest), &chi_delivery.request},
    {"CHI delimitFrame", reinterpret_cast<void**>(&chi_delivery.real.boundary),
        reinterpret_cast<void*>(&HookedChiBoundary), &chi_delivery.boundary},
    {"CHI present", reinterpret_cast<void**>(&chi_delivery.real.present),
        reinterpret_cast<void*>(&HookedChiPresent), &chi_delivery.present},
};

inline size_t ProbeOptionsBytes(uint64_t version) {
  // sl_dlss_g.h labels the last member added by each version. Copy only
  // through that member, never sizeof(the current type) from an older object.
  using Options = sl::DLSSGOptions;
  switch (version) {
    case 1: return offsetof(Options, onErrorCallback) + sizeof(Options::onErrorCallback);
    case 2: return offsetof(Options, bReserved15) + sizeof(Options::bReserved15);
    case 3: return offsetof(Options, queueParallelismMode) + sizeof(Options::queueParallelismMode);
    case 4: return offsetof(Options, enableUserInterfaceRecomposition) + sizeof(Options::enableUserInterfaceRecomposition);
    case 5: return offsetof(Options, dynamicTargetFrameRate) + sizeof(Options::dynamicTargetFrameRate);
    default: return 0;
  }
}

#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
inline sl::Result ProbeSetOptions(PFun_slDLSSGSetOptions* real, const sl::ViewportHandle& viewport,
                                  const sl::DLSSGOptions& options, bool stopped) {
  const auto bytes = ProbeOptionsBytes(options.structVersion);
  fg_output_probe::NativeReceipt receipt{.stopped = stopped, .version_supported = bytes != 0,
      .viewport = static_cast<uint32_t>(viewport), .struct_version = options.structVersion};
  sl::DLSSGOptions copy;
  const auto* forwarded = &options;
  if (bytes != 0) {
    receipt.mode = static_cast<uint32_t>(options.mode);
    receipt.num_frames = options.numFramesToGenerate;
    receipt.original_flags = static_cast<uint32_t>(options.flags);
    receipt.forwarded_flags = receipt.original_flags;
    if (!stopped && options.mode == sl::DLSSGMode::eOn) {
      std::memcpy(&copy, &options, bytes);
      copy.flags |= sl::DLSSGFlags::eShowOnlyInterpolatedFrame;
      forwarded = &copy;
      receipt.flag_forwarded = true;
      receipt.forwarded_flags = static_cast<uint32_t>(copy.flags);
    }
  }
  const auto result = real(viewport, *forwarded);
  receipt.result = static_cast<int32_t>(result);
  receipt.reason = (stopped ? "stopped" : bytes == 0 ? "struct_version_not_supported"
      : !receipt.flag_forwarded ? "mode_not_on" : result != sl::Result::eOk ? "sdk_failed" : "show_only_forwarded");
  fg_output_probe::RecordNative(receipt, result == sl::Result::eOk);
  return result;
}
#endif

#if defined(NR_NEXUS_DEV_CONTROL)
struct OptionObservation {
  std::atomic_uint32_t calls{}, viewport{}, version{}, requested{}, forwarded{}, result{};
  std::atomic_uintptr_t frontend{};
};
static OptionObservation sl_options;
#endif

inline sl::DLSSGOptions ControlledGameMfgOptions(const sl::DLSSGOptions& original, const GameMfgRequest& request) noexcept {
  auto options = original;
  if (request.multiplier == 0 || original.mode == sl::DLSSGMode::eOff) {
    options.mode = sl::DLSSGMode::eOff;
  } else if (request.dynamic.enabled) {
    options.mode = sl::DLSSGMode::eDynamic;
    options.dynamicTargetFrameRate = static_cast<float>(request.dynamic.target_fps);
  } else {
    options.mode = sl::DLSSGMode::eOn;
    options.numFramesToGenerate = request.multiplier - 1;
  }
  return options;
}

inline bool RejectedGameMfgRate(sl::Result result) noexcept {
  return result == sl::Result::eErrorInvalidParameter || result == sl::Result::eErrorFeatureNotSupported;
}

inline void PublishNativeMfgOptions(uint32_t view, const sl::DLSSGOptions& options,
                                    const output_framerate::OutputIdentity& entered_output) {
  const bool dynamic = options.mode == sl::DLSSGMode::eDynamic;
  output_framerate::ObserveNativeOptions(view, options.structVersion, static_cast<uint32_t>(options.mode),
      !dynamic && options.numFramesToGenerate < UINT32_MAX ? options.numFramesToGenerate + 1 : 0, entered_output,
      dynamic && options.structVersion >= sl::kStructVersion5 ? options.dynamicTargetFrameRate : 0.f);
  if (const auto callback = options_changed.load(std::memory_order_acquire);
      callback != nullptr && output_framerate::NativeViewportOutput(view) == entered_output) {
    const auto previous_output = std::exchange(options_output, entered_output);
    callback(options.mode != sl::DLSSGMode::eOff);
    options_output = previous_output;
  }
}

static sl::Result HookedSetOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  const bool observing = !stopped.load(std::memory_order_acquire);
  if (observing) PinRuntimeCallback();
  const auto view = static_cast<uint32_t>(viewport);
  uintptr_t native_output = 0;
  const auto entered_output = output_framerate::NativeViewportOutput(view, &native_output);
  // Known viewports are associated with their own registered native output.
  const auto ticket = !observing || (entered_output && !native_output)
                          ? input::Lease{}
                          : input::route.Begin(input::Source::DLSS_G, view, 0, native_output);
  const auto control = (observing ? game_mfg_multiplier.load(std::memory_order_acquire) : nullptr);
  const auto read_dynamic = (control ? game_mfg_dynamic.load(std::memory_order_acquire) : nullptr);
  const auto dynamic = (read_dynamic ? read_dynamic() : temporal_backend::dlss_mfg::DynamicOptions{});
  std::unique_lock cache(game_mfg_options.mutex, std::defer_lock);
  const bool keep_options = observing
      && (control || game_mfg_present.load(std::memory_order_acquire) != nullptr);
  if (keep_options) cache.lock();
  auto controlled_output = entered_output;
  if (control && !controlled_output) {
    if (const auto previous = game_mfg_options.viewports.find(view); previous != game_mfg_options.viewports.end()) {
      controlled_output = previous->second.output;
      native_output = output_framerate::NativeSwapchain(controlled_output);
    }
  }
  Microsoft::WRL::ComPtr<IDXGISwapChain> native_chain;
  const auto requested = (control && native_output != 0
      && SUCCEEDED(reinterpret_cast<IUnknown*>(native_output)->QueryInterface(IID_PPV_ARGS(&native_chain)))
          ? control(native_chain.Get()) : std::nullopt);
  const auto bytes = (keep_options || ticket ? ProbeOptionsBytes(options.structVersion) : 0);
  // A game may submit its options before the first output can be adopted.
  const bool cacheable = keep_options && !ticket && bytes != 0 && options.next == nullptr;
  sl::DLSSGOptions copy;
  if (bytes != 0) {
    std::memcpy(&copy, &options, bytes);
  }
  auto* forwarded = &options;
  if (ticket && bytes != 0) {
    copy.mode = sl::DLSSGMode::eOff;
    forwarded = &copy;
  }
  std::optional<GameMfgRequest> selected;
  if (requested && cacheable) {
    selected = game_mfg_options.viewports[view].Select(controlled_output, copy, *requested, dynamic);
    if (selected) {
      copy = ControlledGameMfgOptions(copy, *selected);
      forwarded = &copy;
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  auto result = ProbeSetOptions(state.real, viewport, *forwarded, !observing);
#else
  auto result = state.real(viewport, *forwarded);
#endif
  if (selected && result != sl::Result::eOk) {
    if (selected->multiplier > 1 && controlled_output && RejectedGameMfgRate(result)) {
      auto& saved = game_mfg_options.viewports[view];
      saved.refused_output = controlled_output;
      saved.refused = *selected;
      if (selected->dynamic.enabled && selected->dynamic == dynamic) {
        // A game can call SetOptions every frame. Keep its current flags and
        // resource descriptions even when retaining the previous rate.
        std::memcpy(&copy, &options, bytes);
        selected = saved.Select(controlled_output, copy, *requested, dynamic);
        if (selected && !selected->SameMode(saved.refused)) {
          copy = ControlledGameMfgOptions(copy, *selected);
          result = state.real(viewport, copy);
        }
      }
    }
    if (result != sl::Result::eOk) {
      // Unsupported requests must not disable the game's existing feature.
      result = state.real(viewport, options);
      forwarded = &options;
      selected.reset();
    }
  }
  if (cacheable && result == sl::Result::eOk) {
    auto& saved = game_mfg_options.viewports[view];
    saved.requested = {};
    std::memcpy(&saved.requested, &options, bytes);
    SaveAppliedGameMfgOptions(&saved, native_output != 0 ? controlled_output : output_framerate::OutputIdentity{},
                              selected, *forwarded);
  } else if (cache.owns_lock()) {
    if (game_mfg_options.viewports.erase(view) != 0) PublishGameReflexOutputLocked();
  }
  if (cache.owns_lock()) {
    cache.unlock();
    if (!selected || !selected->multiplier) ReleaseInactiveGameReflexLimit();
  }
  input::route.Complete(ticket, bytes != 0 && options.mode != sl::DLSSGMode::eOff,
                        bytes != 0 && result == sl::Result::eOk);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (input::route.Selected() == input::Source::DLSS_G) {
    sl_options.viewport = view;
    sl_options.version = static_cast<uint32_t>(options.structVersion);
    sl_options.requested = static_cast<uint32_t>(options.mode);
    sl_options.forwarded = static_cast<uint32_t>(forwarded->mode);
    sl_options.result = static_cast<uint32_t>(result);
    sl_options.frontend = ticket.frontend;
    ++sl_options.calls;
  }
#endif
  if (result == sl::Result::eOk && observing && options.structVersion >= sl::kStructVersion1) {
    PublishNativeMfgOptions(view, *forwarded, entered_output);
  }
  return result;
}

struct GameMfgSync {
  output_framerate::OutputIdentity output;
  uint32_t view = 0, maximum = 0;
  uint64_t serial = 0;
  reflex_sync::Accepted previous, accepted;
  bool vsync_supported = false, sl_dynamic = false;

  // Reuse the exact viewport and accepted options selected for this call.
  // No viewport lock or reference into the map crosses the SDK Present.
  void Bind(GameMfgViewport& saved, uint32_t viewport, bool dynamic) noexcept {
    if (!saved.owns_pacing || !saved.controlled || !saved.output.device || present_depth != 0) return;
    output = saved.output;
    vsync_supported = saved.support_output == output && saved.vsync_supported;
    view = viewport;
    serial = saved.sync_serial = ++game_mfg_options.next_sync_serial;
    previous = saved.driver;
    const auto last = std::exchange(saved.presentation.pending, {});
    saved.presentation.submitted = static_cast<uint8_t>(last.Read());
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (last.generation && trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "NativeGameMfgSubmission", TraceLoggingLevel(5),
          TraceLoggingUInt64(output.generation, "OutputGeneration"), TraceLoggingUInt32(view, "Viewport"),
          TraceLoggingUInt64(last.frame, "SubmittedToken"), TraceLoggingUInt8(saved.presentation.submitted, "SubmittedMultiplier"));
    }
#endif
    sl_dynamic = saved.controlled->dynamic.enabled
        && saved.forwarded_mode == static_cast<uint32_t>(sl::DLSSGMode::eDynamic);
    if (dynamic && sl_dynamic) maximum = saved.controlled->dynamic.maximum;
  }

  template <typename Call>
  HRESULT Present(const PresentDecisionScope& decision, UINT interval, const bool& skip, Call call, bool partial) {
    const auto binding = serial && (!decision.output_identity || decision.output_identity == output)
        && game_mfg_dynamic.load(std::memory_order_acquire)
        && !temporal_backend::sl_game::output_reflex.load(std::memory_order_acquire)
        && game_mfg_options.reflex_output.load(std::memory_order_acquire) == output
        ? output_framerate::CurrentNativeBindingGeneration(output) : std::nullopt;
    const auto cache = (binding ? game_vrr.load(std::memory_order_acquire) : nullptr);
    const bool request_vsync = temporal_backend::dlss_mfg::RequestVsync(
        cache && cache->app_vsync && vsync_supported && !partial && decision.output_identity == output
            && !skip && !stopped.load(std::memory_order_acquire),
        interval, decision.flags);
    const reflex_sync::Scope scope(binding ? output.device : uintptr_t{}, maximum, previous);
    const HRESULT result = call(request_vsync ? 1u : interval,
                                request_vsync ? (decision.flags & ~DXGI_PRESENT_ALLOW_TEARING) : decision.flags);
    const auto ticket = scope.PresentTicket();
    std::optional<GameVrr::Sample> observation;
    if (cache) {
      // If the plugin forwards, the interposer calls its base with the
      // original arguments. Only a handled Present consumes our override.
      const bool synchronized = interval == 1 || (request_vsync && skip);
      auto sample = cache->sample.load(std::memory_order_acquire);
      const auto now = NowNs();
      if (result != S_OK) {
        if (sample.generation == output.generation) {
          observation.emplace();
        }
      } else if (sample.generation != output.generation || sample.binding != *binding
                 || now < sample.sampled_ns || now - sample.sampled_ns >= 250'000'000) {
        sample = {.generation = output.generation, .binding = *binding,
                  .sampled_ns = now, .synchronized = synchronized, .sl_dynamic = sl_dynamic};
#if defined(NR_NEXUS_TEST_NATIVE_SDK_CLOCK)
        sample.driver = cache->test_driver;
        sample.preset_fps = temporal_backend::dlss_mfg::VrrPresetFps(cache->test_hz);
#else
        DXGI_SWAP_CHAIN_DESC desc{};
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (SUCCEEDED(decision.swapchain->GetDesc(&desc)) && desc.OutputWindow && GetForegroundWindow() == desc.OutputWindow
            && SUCCEEDED(decision.swapchain->GetDevice(IID_PPV_ARGS(&device)))) {
          auto* identity = renodx::utils::directx::NativeIdentity(device.Get());
          Microsoft::WRL::ComPtr<ID3D12Device> native;
          if (identity && reinterpret_cast<uintptr_t>(identity) == output.device
              && SUCCEEDED(identity->QueryInterface(IID_PPV_ARGS(&native)))) {
            std::call_once(cache->initialize, [&] { cache->probe.emplace(); });
            sample.driver = cache->probe->ReadSleepStatus(native.Get());
            // The fixed-rate UI needs the same VRR evidence, even though
            // only Dynamic may relinquish an explicit matching preset.
            if (sample.driver.result == 0 && sample.driver.interval_us
                && sample.driver.low_latency && sample.driver.fullscreen_vrr) {
              const auto hz = temporal_backend::standalone_vfg::NominalRefreshHz(desc.OutputWindow);
              sample.preset_fps = temporal_backend::dlss_mfg::VrrPresetFps(hz);
            }
          }
        }
#endif
        observation = sample;
      } else if (sample.synchronized != synchronized) {
        sample.synchronized = synchronized;
        observation = sample;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (observation && trace::Enabled()) {
      const auto& value = *observation;
      const auto applied = reflex_sleep.applied_limit.load(std::memory_order_acquire);
      TraceLoggingWrite(trace::Provider(), "NativeGameMfgVSync", TraceLoggingLevel(5),
          TraceLoggingUInt64(output.generation, "OutputGeneration"), TraceLoggingUInt32(view, "Viewport"),
          TraceLoggingBool(vsync_supported, "VSyncSupported"), TraceLoggingBool(cache->app_vsync, "AppVSync"),
          TraceLoggingUInt32(interval, "SourceSync"), TraceLoggingUInt32(decision.flags, "SourceFlags"),
          TraceLoggingBool(request_vsync, "RequestVSync"), TraceLoggingBool(skip, "Handled"),
          TraceLoggingInt32(result, "PresentResult"), TraceLoggingBool(value.synchronized, "Synchronized"),
          TraceLoggingInt32(value.driver.result, "DriverStatus"), TraceLoggingBool(value.driver.dynamic, "DriverDynamic"),
          TraceLoggingBool(value.driver.driver_vsync, "DriverVSync"), TraceLoggingBool(value.driver.fullscreen_vrr, "DriverVRR"),
          TraceLoggingUInt32(value.driver.interval_us, "DriverIntervalUs"), TraceLoggingUInt32(value.preset_fps, "PresetFps"),
          TraceLoggingBool(applied.known, "LimitKnown"), TraceLoggingUInt32(applied.limit_us, "ReflexLimitUs"));
    }
#endif
    const bool update_sync = scope.Result() != previous || (ticket.generation && result == S_OK);
    if (serial && (observation || update_sync)) {
      std::unique_lock lock(game_mfg_options.mutex, std::defer_lock);
      if (scope.Result() != previous) lock.lock();
      else if (!lock.try_lock()) return result;
      const auto entry = game_mfg_options.viewports.find(view);
      if (entry != game_mfg_options.viewports.end() && entry->second.sync_serial == serial) {
        if (observation && game_mfg_options.reflex_output.load(std::memory_order_acquire) == output) {
          cache->sample.store(*observation, std::memory_order_release);
        }
        if (!update_sync) return result;
        entry->second.driver = scope.Result();
        if (result == S_OK) accepted = scope.Result();
        if (binding && ticket.generation && result == S_OK) {
          auto& group = entry->second.presentation;
          if (group.binding != *binding || accepted.RateChanged(previous)) group.submitted = 0;
          group.binding = *binding;
          group.pending = ticket;
        }
      }
    }
    return result;
  }
};

inline void UpdateGameMfgBeforePresent(IDXGISwapChain* swapchain, UINT flags, GameMfgSync* sync = nullptr) noexcept {
  const auto control = game_mfg_multiplier.load(std::memory_order_acquire);
  const auto late = game_mfg_present.load(std::memory_order_acquire);
  if ((!control && !late) || stopped.load(std::memory_order_acquire) || (flags & DXGI_PRESENT_TEST) != 0) return;
  auto desired = control ? control(swapchain) : std::nullopt;
  auto output = output_framerate::MatchNativeSwapchain(
      reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(swapchain)));
  const bool matched_swapchain = static_cast<bool>(output);
  if (!output && desired) {
    output = output_framerate::FindPresentOutput(0, CurrentNativeBackbuffer(swapchain));
  }
  if (!output || (!desired && !late)) return;
  const auto read_dynamic = game_mfg_dynamic.load(std::memory_order_acquire);
  const auto dynamic = (read_dynamic ? read_dynamic() : temporal_backend::dlss_mfg::DynamicOptions{});
  const auto official_view = output_framerate::NativeViewport(output);
  uint32_t selected_view = 0;
  sl::DLSSGOptions applied;
  bool adopted = false;
  {
    std::unique_lock lock(game_mfg_options.mutex);
    const auto find_options = [&] {
      auto entry = game_mfg_options.viewports.end();
      if (official_view) return game_mfg_options.viewports.find(*official_view);
      // An authenticated game Present identifies the swapchain, not the
      // viewport. Untagged options may be used only if there is one live view.
      for (auto candidate = game_mfg_options.viewports.begin(); candidate != game_mfg_options.viewports.end(); ++candidate) {
        if (!candidate->second.submitted || candidate->second.requested.mode == sl::DLSSGMode::eOff) continue;
        if (entry != game_mfg_options.viewports.end()) return game_mfg_options.viewports.end();
        entry = candidate;
      }
      return entry;
    };
    auto entry = find_options();
    if (entry == game_mfg_options.viewports.end()) return;
    selected_view = entry->first;
    if (!desired) {
      const auto tagged_output = output_framerate::NativeViewportOutput(selected_view);
      if (tagged_output && tagged_output != output) return;
      if (!matched_swapchain || entry->second.requested.mode == sl::DLSSGMode::eOff
          || (entry->second.output && entry->second.output != output)) return;
      lock.unlock();
      desired = late(swapchain, output, GameMfgPresentPhase::PREPARE);
      if (!desired || *desired == 1 || !output_framerate::IsCurrentOutput(output)
          || output_framerate::NativeViewport(output) != official_view) return;
      lock.lock();
      entry = find_options();
      const auto current_tag = output_framerate::NativeViewportOutput(selected_view);
      if (current_tag && current_tag != output) return;
      if (entry == game_mfg_options.viewports.end() || entry->first != selected_view
          || entry->second.requested.mode == sl::DLSSGMode::eOff
          || (entry->second.output && entry->second.output != output)) return;
      if (*desired == 0 && (entry->second.output != output || !entry->second.controlled)) return;
      adopted = *desired != 0;
    }
    auto& saved = entry->second;
    if (saved.output && (saved.output.swapchain != output.swapchain || saved.output.device != output.device)) return;
    if (saved.requested.mode == sl::DLSSGMode::eOff) return;
    // The driver ceiling is independent of whether SL accepts a new target.
    if (saved.output == output && saved.controlled && saved.controlled->dynamic.enabled) {
      const auto maximum = *desired > 1 && dynamic.enabled ? dynamic.maximum : 0u;
      if (saved.controlled->dynamic.maximum != maximum) {
        saved.controlled->dynamic.maximum = maximum;
        saved.driver = {};
        saved.presentation = {};
        saved.sync_serial = 0;
      }
    }
    const auto selected = saved.Select(output, saved.requested, *desired, dynamic);
    if (!selected) return;
    // An app may set its mode before the first tag establishes the viewport
    // binding. Apply that preserved request on its first known Present.
    applied = ControlledGameMfgOptions(saved.requested, *selected);
    if (saved.output == output && saved.controlled && saved.controlled->SameMode(*selected) && saved.submitted) {
      // Options may have been applied while the swapchain receipt was not.
      // Retry only the missing receipt; don't reset the game SDK's state.
      if (!adopted) {
        if (sync) sync->Bind(saved, selected_view, dynamic.enabled);
        return;
      }
    } else {
      const auto result = state.real(sl::ViewportHandle(selected_view), applied);
      if (result != sl::Result::eOk) {
        if (selected->multiplier > 1 && RejectedGameMfgRate(result)) {
          saved.refused_output = output;
          saved.refused = *selected;
        }
        if (sync && !adopted && saved.output == output && *desired > 1) {
          sync->Bind(saved, selected_view, dynamic.enabled);
          sync->vsync_supported = false;
        }
        return;
      }
      SaveAppliedGameMfgOptions(&saved, output, selected, applied, adopted);
      if (sync && !adopted) sync->Bind(saved, selected_view, dynamic.enabled);
    }
  }
  if (adopted) {
    if (!late(swapchain, output, GameMfgPresentPhase::ACCEPTED)) return;
    std::unique_lock lock(game_mfg_options.mutex);
    const auto entry = game_mfg_options.viewports.find(selected_view);
    if (entry == game_mfg_options.viewports.end()) return;
    auto& saved = entry->second;
    if (saved.output != output || !saved.controlled || saved.controlled->multiplier < 2) return;
    saved.owns_pacing = true;
    PublishGameReflexOutputLocked();
    if (sync) sync->Bind(saved, selected_view, dynamic.enabled);
  }
  if (applied.mode == sl::DLSSGMode::eOff) ReleaseInactiveGameReflexLimit();
  // The game's Present proves which swapchain may receive options, not
  // which resources its viewport tagged. Use the saved control association
  // for the UI, without enrolling unbound HUDless tags in NR ownership.
  PublishNativeMfgOptions(selected_view, applied, official_view ? output : output_framerate::OutputIdentity{});
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeGameMfgControl", TraceLoggingLevel(5),
        TraceLoggingUInt64(output.swapchain, "SwapChain"), TraceLoggingUInt64(output.generation, "OutputGeneration"),
        TraceLoggingUInt32(selected_view, "Viewport"), TraceLoggingUInt32(*desired, "Requested"),
        TraceLoggingUInt32(static_cast<uint32_t>(applied.mode), "Mode"),
        TraceLoggingFloat32(applied.mode == sl::DLSSGMode::eDynamic ? applied.dynamicTargetFrameRate : 0.f, "DynamicTargetFps"),
        TraceLoggingUInt32(applied.numFramesToGenerate, "Interpolations"), TraceLoggingBool(official_view.has_value(), "TaggedViewport"));
  }
#endif
}

static sl::Result HookedGetState(const sl::ViewportHandle& viewport, sl::DLSSGState& output,
                                 const sl::DLSSGOptions* options) {
  if (!stopped.load(std::memory_order_acquire)) PinRuntimeCallback();
  const auto view = static_cast<uint32_t>(viewport);
  const auto version = output.structVersion;
  const auto query = (!stopped.load(std::memory_order_acquire)
      ? output_framerate::BeginNativeState(view) : output_framerate::NativeStateQuery{});
  const auto result = state.get_state(viewport, output, options);
  // Observe the application's existing call. An extra call would consume the
  // SDK's since-last-call counter and violate its non-thread-safe contract.
  if (!stopped.load(std::memory_order_acquire)) {
    const bool valid = result == sl::Result::eOk && output.structVersion >= sl::kStructVersion1;
    const bool usable = valid && output.status == sl::DLSSGStatus::eOk;
    if (usable) {
      NoteFrameHookFacts(GET_STATE_OBSERVED);
    }
    if (game_mfg_dynamic.load(std::memory_order_acquire)) {
      // A game can present an untagged viewport. Its confirmed owner can
      // supply capability attribution, but cannot authorize frame counts.
      std::unique_lock lock(game_mfg_options.mutex, std::try_to_lock);
      if (lock.owns_lock()) {
        if (auto it = game_mfg_options.viewports.find(view); it != game_mfg_options.viewports.end()) {
          auto& saved = it->second;
          const auto owner = (query.output ? query.output : saved.output);
          if (owner && output_framerate::IsCurrentOutput(owner)) {
            if (saved.support_output != owner) {
              saved.support_output = owner;
              saved.max_generated.reset();
              saved.dynamic_supported.reset();
            }
            const auto previous_max = saved.max_generated;
            const auto previous_dynamic = saved.dynamic_supported;
            if (usable && version >= sl::kStructVersion2 && output.structVersion >= sl::kStructVersion2)
              saved.max_generated = output.numFramesToGenerateMax;
            saved.vsync_supported = usable && version >= sl::kStructVersion2 && output.structVersion >= sl::kStructVersion2
                && output.bIsVsyncSupportAvailable == sl::eTrue;
            if (usable && version >= sl::kStructVersion4 && output.structVersion >= sl::kStructVersion4
                && (output.bIsDynamicMFGSupported == sl::eTrue || output.bIsDynamicMFGSupported == sl::eFalse)) {
              saved.dynamic_supported = output.bIsDynamicMFGSupported == sl::eTrue;
            }
            if (saved.refused_output == owner && (saved.max_generated != previous_max || saved.dynamic_supported != previous_dynamic)) {
              saved.refused = {};
              saved.refused_output = {};
            }
          }
        }
      }
    }
    output_framerate::ObserveNativeState(query, usable, valid ? output.numFramesActuallyPresented : 0, NowNs());
  }
  return result;
}

template <typename Call>
static HRESULT InvokeGamePresent(IDXGISwapChain* swapchain, UINT interval, UINT flags, bool& skip, Call call,
                                 const DXGI_PRESENT_PARAMETERS* parameters = nullptr) {
  // A plugin may implement one Present entry point through the other.
  // Keep the outer request and its receipt for that same physical call.
  const auto* parent = PresentDecisionScope::active;
  if (parent && parent->native_swapchain && !(flags & DXGI_PRESENT_TEST)
      && (parent->swapchain == swapchain
          || parent->native_swapchain == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(swapchain)))) {
    const PresentDecisionScope nested(swapchain, flags);
    return call(interval, flags);
  }
  const reflex_sync::Scope inactive;
  if (!stopped.load(std::memory_order_acquire)) PinRuntimeCallback();
  GameMfgSync sync;
  UpdateGameMfgBeforePresent(swapchain, flags, &sync);
  const PresentDecisionScope scope(swapchain, flags);
  const bool partial = parameters && (parameters->DirtyRectsCount || parameters->pScrollRect || parameters->pScrollOffset);
  const HRESULT result = sync.Present(scope, interval, skip, call, partial);
  scope.Publish(result, skip, sync.accepted);
  return result;
}

static HRESULT HookedPresent(IDXGISwapChain* swapchain, UINT interval, UINT flags, bool& skip) {
  return InvokeGamePresent(swapchain, interval, flags, skip,
      [&](UINT sync, UINT options) { return state.present(swapchain, sync, options, skip); });
}

static HRESULT HookedPresent1(IDXGISwapChain* swapchain, UINT interval, UINT flags,
                              const DXGI_PRESENT_PARAMETERS* parameters, bool& skip) {
  return InvokeGamePresent(swapchain, interval, flags, skip,
      [&](UINT sync, UINT options) { return state.present1(swapchain, sync, options, parameters, skip); }, parameters);
}

static const detour_guard::Hook PRESENT_HOOKS[] = {
    {"slHookPresent", reinterpret_cast<void**>(&state.present),
        reinterpret_cast<void*>(&HookedPresent), &state.present_record},
    {"slHookPresent1", reinterpret_cast<void**>(&state.present1),
        reinterpret_cast<void*>(&HookedPresent1), &state.present1_record},
};
inline void PollReflexTranslation(bool output = false);
}  // namespace internal

inline void ConfigureGameMfg(GameMfgMultiplier control, GameMfgPresent present = nullptr,
                             temporal_backend::dlss_mfg::ReadDynamic read_dynamic = nullptr,
                             temporal_backend::dlss_mfg::ReadReflexLimit read_limit = nullptr,
                             bool app_vsync = false, internal::ImplicitGameRate implicit = nullptr,
                             internal::ImplicitGameRate implicit_auto = nullptr) noexcept {
  internal::implicit_game_rate.store(control ? implicit : nullptr, std::memory_order_release);
  internal::implicit_game_dynamic.store(control ? implicit_auto : nullptr, std::memory_order_release);
  if (control && read_dynamic && read_limit) {
    const auto current = internal::game_vrr.load(std::memory_order_acquire);
    if (!current || current->app_vsync != app_vsync) {
      try {
        auto cache = std::make_shared<internal::GameVrr>();
        cache->app_vsync = app_vsync;
        internal::game_vrr.store(std::move(cache), std::memory_order_release);
      } catch (const std::bad_alloc&) {
        internal::game_vrr.store(nullptr, std::memory_order_release);
      }
    }
  } else {
    internal::game_vrr.store(nullptr, std::memory_order_release);
  }
  internal::game_mfg_dynamic.store(read_dynamic, std::memory_order_release);
  internal::game_mfg_present.store(present, std::memory_order_release);
  internal::game_mfg_multiplier.store(control, std::memory_order_release);
  const auto previous = internal::game_mfg_limit.exchange(control ? read_limit : nullptr, std::memory_order_acq_rel);
  if (control && read_limit) {
    // A game can set Reflex once between creating its swapchain and the
    // first Present. Keep polling later if the plugin is not loaded yet.
    std::unique_lock lock(internal::state.mutex, std::try_to_lock);
    if (lock.owns_lock()) internal::PollReflexTranslation();
  } else if (previous) {
    std::lock_guard lock(internal::reflex_sleep.mutex);
    internal::ApplyGameReflexLimit(std::nullopt, true);
  }
}

struct AppliedGameMfgOptions {
  // In dynamic mode this is the fixed fallback, never an observed output.
  uint32_t multiplier;
  uint64_t history_epoch;
  std::optional<uint32_t> max_generated;
  uint32_t refused_multiplier = 0;
  temporal_backend::dlss_mfg::DynamicOptions dynamic{};
  std::optional<bool> dynamic_supported;
  bool dynamic_refused = false;
  uint32_t driver_maximum = 0;
  uint32_t driver_target_fps = 0;
  std::optional<uint32_t> reflex_limit_us;
  bool reflex_limit_refused = false;
  uint32_t native_vrr_fps = 0;
  uint8_t submitted = 0;
};

inline std::optional<AppliedGameMfgOptions> ReadGameMfgAppliedOptions(const output_framerate::OutputIdentity& output) {
  const auto binding = output ? output_framerate::CurrentNativeBindingGeneration(output) : std::nullopt;
  if (!binding) return std::nullopt;
  const auto view = output_framerate::NativeViewport(output);
  std::shared_lock lock(internal::game_mfg_options.mutex);
  const auto& viewports = internal::game_mfg_options.viewports;
  const auto entry = (view ? viewports.find(*view) : std::ranges::find_if(viewports, [&](const auto& pair) {
    return pair.second.output == output && pair.second.controlled.has_value();
  }));
  if (entry == viewports.end() || entry->second.output != output || !entry->second.controlled) return std::nullopt;
  const auto& saved = entry->second;
  const auto reflex = internal::game_mfg_options.reflex_output.load(std::memory_order_acquire) == output
      ? internal::reflex_sleep.applied_limit.load(std::memory_order_acquire) : internal::ReflexLimitStatus{};
  return AppliedGameMfgOptions{
    .multiplier = saved.controlled->multiplier,
    .history_epoch = saved.history_epoch,
    .max_generated = saved.support_output == output ? saved.max_generated : std::nullopt,
    .refused_multiplier = (saved.refused_output == output && !saved.refused.dynamic.enabled ? saved.refused.multiplier : 0u),
    .dynamic = saved.controlled->dynamic,
    .dynamic_supported = saved.DynamicSupport(output, saved.requested.structVersion),
    .dynamic_refused = saved.refused_output == output && saved.refused.dynamic.enabled,
    .driver_maximum = saved.driver.maximum,
    .driver_target_fps = saved.driver.target_fps,
    .reflex_limit_us = reflex.known ? std::optional(reflex.limit_us) : std::nullopt,
    .reflex_limit_refused = reflex.refused,
    .native_vrr_fps = internal::GameVrrPreset(output, *binding),
    .submitted = saved.presentation.binding == *binding ? saved.presentation.submitted : uint8_t{},
  };
}

inline uint32_t GameMfgRejectedMultiplier(const output_framerate::OutputIdentity& output) {
  if (!output_framerate::IsCurrentOutput(output)) return 0;
  const auto view = output_framerate::NativeViewport(output);
  std::shared_lock lock(internal::game_mfg_options.mutex);
  const auto& viewports = internal::game_mfg_options.viewports;
  const auto entry = (view ? viewports.find(*view) : std::ranges::find_if(viewports, [&](const auto& pair) {
    return pair.second.refused_output == output && pair.second.refused.multiplier != 0 && !pair.second.refused.dynamic.enabled;
  }));
  return (entry != viewports.end() && entry->second.refused_output == output && !entry->second.refused.dynamic.enabled
              ? entry->second.refused.multiplier : 0u);
}

inline std::optional<uint32_t> GameMfgAppliedMultiplier(const output_framerate::OutputIdentity& output) {
  const auto applied = ReadGameMfgAppliedOptions(output);
  return applied ? std::optional(applied->multiplier) : std::nullopt;
}

inline std::optional<output_framerate::OutputIdentity> ChangedOutput() noexcept {
  return internal::options_output;
}

inline void Configure(void (*callback)(bool enabled) noexcept,
    void (*present)(IDXGISwapChain*, UINT, PresentPhase) noexcept = nullptr) {
  internal::options_changed.store(callback, std::memory_order_release);
  internal::present_observed.store(present, std::memory_order_release);
}

inline void ObserveNativeFeatureCreated() noexcept {
  // Capture the caller's image identity while it is still on the NGX stack.
  // Taking loader references or calling a plug-in gateway must wait for Poll.
  internal::NativeCreateOrigin origin;
  std::array<void*, origin.images.size()> stack{};
  const auto count = CaptureStackBackTrace(1, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
  for (uint16_t frame = 0; frame < count; ++frame) {
    MEMORY_BASIC_INFORMATION mapping{};
    if (VirtualQuery(stack[frame], &mapping, sizeof(mapping)) == 0 || mapping.Type != MEM_IMAGE) continue;
    const auto module = static_cast<HMODULE>(mapping.AllocationBase);
    const auto end = origin.images.begin() + origin.count;
    if (std::find_if(origin.images.begin(), end, [module](const auto& image) { return image.module == module; })
        != end) continue;
    if (const auto identity = detour_guard::ImageIdentity(module); identity != 0) {
      origin.images[origin.count++] = {.module = module, .identity = identity};
    }
  }
  if (origin.count != 0) {
    internal::NoteFrameHookFacts(internal::CREATE_STACK_CAPTURED);
  }
  std::scoped_lock lock(internal::native_create_mutex);
  internal::native_create_origin = origin;
  internal::native_create_generation.fetch_add(1, std::memory_order_release);
}

inline internal::NativeCreateOrigin ReadNativeCreateOrigin() noexcept {
  std::scoped_lock lock(internal::native_create_mutex);
  return internal::native_create_origin;
}

inline std::optional<bool> NativeCreateFromGameMfg(const internal::NativeCreateOrigin& origin) noexcept {
  const auto provider = temporal_backend::sl_game::Lookup(temporal_backend::sl_game::GENERATION);
  const auto identity = provider ? detour_guard::ImageIdentity(provider) : 0;
  if (identity == 0) return {};
  return std::any_of(origin.images.begin(), origin.images.begin() + origin.count,
      [&](const auto& entry) { return entry.module == provider && entry.identity == identity; });
}

inline output_framerate::OutputIdentity UniqueControlledGameMfgOutput(uintptr_t device) {
  std::shared_lock lock(internal::game_mfg_options.mutex);
  output_framerate::OutputIdentity output;
  for (const auto& [_, options] : internal::game_mfg_options.viewports) {
    if (!options.submitted || !options.controlled || !options.controlled->multiplier
        || options.forwarded_mode == static_cast<uint32_t>(sl::DLSSGMode::eOff)
        || options.output.device != device || !output_framerate::IsCurrentOutput(options.output)) continue;
    if (output && output != options.output) return {};
    output = options.output;
  }
  return output;
}

inline bool HasNativeFeatureCreate() noexcept {
  return internal::native_create_generation.load(std::memory_order_acquire) != 0;
}

inline bool ObservesPresentDecisions() noexcept {
  return internal::decisions_ready.load(std::memory_order_acquire)
      && !internal::stopped.load(std::memory_order_acquire);
}

inline output_framerate::OutputIdentity ActivePresentOutput() {
  const auto* present = internal::PresentDecisionScope::active;
  if (!present || !present->output_identity || !present->present_call
      || internal::stopped.load(std::memory_order_acquire)) return {};
  if (output_framerate::MatchNativeSwapchain(present->native_swapchain) != present->output_identity
      || output_framerate::NativeBindingGeneration(present->output_identity) != present->binding_generation) return {};
  return present->output_identity;
}

// A successful frame-tagged backbuffer can already have been consumed by
// this SDK Present. Inspect that same scope without claiming another marker.
inline output_framerate::NativeFrameMatch ActiveApplicationTag(const output_framerate::OutputIdentity& owner,
                                                              uintptr_t buffer, uint32_t frame) {
  using Match = output_framerate::NativeFrameMatch;
  const auto* present = internal::PresentDecisionScope::active;
  if (!present || ActivePresentOutput() != owner || present->application_back_buffer != buffer) return Match::NONE;
  if (present->application_tags_conflicting) return Match::CONFLICT;
  if (!present->application_frame) return Match::NONE;
  const auto marker = frame_source::CurrentFrame(present->native_swapchain, internal::NowNs());
  if (marker.available && marker.frame != frame) return Match::CONFLICT;
  return present->application_frame->index == frame ? Match::EXACT : Match::CONFLICT;
}

inline frame_source::Frame CurrentPresentFrame(const void* output, ID3D12Resource* back_buffer) {
  const auto* present = internal::PresentDecisionScope::active;
  if (present == nullptr || !present->output_identity || present->sdk_back_buffer == 0
      || internal::stopped.load(std::memory_order_acquire)) {
    return {.reason = "sdk_present_frame_unavailable"};
  }
  if (reinterpret_cast<uintptr_t>(output) != present->native_swapchain
      || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(back_buffer))
          != present->sdk_back_buffer
      || output_framerate::MatchPresentOutput(present->output_identity.swapchain,
             present->sdk_back_buffer) != present->output_identity
      || output_framerate::NativeBindingGeneration(present->output_identity) != present->binding_generation) {
    return {.reason = "sdk_present_frame_changed"};
  }
  auto marker = frame_source::CurrentFrame(present->native_swapchain, internal::NowNs());
  if (!marker.available) return marker;
  if (present->application_tags_conflicting
      || (present->application_frame && present->application_frame->index != marker.frame)) {
    return {.reason = "sdk_present_start_conflicts_with_backbuffer_tag"};
  }
  // A game can reach the registered rotating backbuffer without a Streamline
  // viewport tag. The live output generation then identifies this lifetime.
  marker.generation = (present->binding_generation != 0 ? present->binding_generation : present->output_identity.generation);
  return marker;
}

inline bool InSdkPresent() noexcept { return internal::present_depth != 0; }

inline void BeginNativePreColour() noexcept {
  if (internal::chi_delivery.ready.load(std::memory_order_acquire)) {
    internal::pre_colour_serial.fetch_add(1, std::memory_order_acq_rel);
  }
}

inline bool IsNativeBaseOnlySource(const output_framerate::OutputIdentity& output) noexcept {
  return output && output == internal::base_only_source;
}

// The successful Streamline tag call is the viewport-to-output evidence.
// Look up the tagged native pointer as a recorded backbuffer before using it.
inline void ObserveBackBufferTags(uint32_t viewport, const sl::ResourceTag* tags, uint32_t count,
                                   std::optional<uint32_t> frame = std::nullopt,
                                   uint64_t resource_generation = 0) {
  if (tags == nullptr) return;
  output_framerate::OutputIdentity output;
  uintptr_t tagged_source = 0;
  uintptr_t tagged_back_buffer = 0;
  bool source_ambiguous = false;
  bool back_buffer_ambiguous = false;
  bool valid_until_present = true;
  bool scaling_output_tagged = false;
  bool back_buffer_has_no_resource = false;
  bool legacy_back_buffer_valid = true;
  const auto valid_persistent_resource = [](sl::ResourceLifecycle lifetime) {
    return lifetime == sl::ResourceLifecycle::eValidUntilPresent
        || lifetime == sl::ResourceLifecycle::eValidUntilEvaluate;
  };
  for (uint32_t index = 0; index < count; ++index) {
    const auto& tag = tags[index];
#if defined(NR_NEXUS_DEV_CONTROL)
    // The caller has already accepted these tags. Emit at most one concrete
    // and one null/extent-only observation per color role when the HDR trace
    // is requested. Declared dimensions and format may be absent in DXGI.
    if (hdr::Requested() && input::route.Selected() == input::Source::DLSS_G) {
      uint32_t role = 0;
      if (tag.type == sl::kBufferTypeBackbuffer) role = 1;
      else if (tag.type == sl::kBufferTypeHUDLessColor) role = 2;
      else if (tag.type == sl::kBufferTypeUIColorAndAlpha) role = 3;
      else if (tag.type == sl::kBufferTypeScalingOutputColor) role = 4;
      else if (tag.type == sl::kBufferTypeUIAlpha) role = 5;
      if (role) {
        namespace trace = temporal_backend::xefg_stage_timing;
        static std::atomic_uint32_t traced_roles{0};
        const auto* resource = tag.resource;
        const uint32_t bit = 1u << ((role - 1) * 2 + (resource && resource->native ? 0 : 1));
        if (!(traced_roles.load(std::memory_order_relaxed) & bit) && trace::Enabled()
            && !(traced_roles.fetch_or(bit, std::memory_order_relaxed) & bit)) {
          TraceLoggingWrite(trace::Provider(), "NativeStreamlineHdrColorTag", TraceLoggingLevel(5),
              TraceLoggingUInt32(viewport, "Viewport"), TraceLoggingUInt32(frame.value_or(0), "Frame"),
              TraceLoggingBool(frame.has_value(), "HasFrame"), TraceLoggingUInt32(tag.type, "BufferType"),
              TraceLoggingUInt32(static_cast<uint32_t>(tag.lifecycle), "Lifecycle"),
              TraceLoggingPointer(resource ? resource->native : nullptr, "Resource"),
              TraceLoggingUInt32(resource ? resource->nativeFormat : 0, "DeclaredFormat"),
              TraceLoggingUInt32(resource ? resource->width : 0, "DeclaredWidth"),
              TraceLoggingUInt32(resource ? resource->height : 0, "DeclaredHeight"),
              TraceLoggingUInt32(resource ? resource->state : UINT32_MAX, "DeclaredState"));
        }
      }
    }
#endif
    if (tag.type == sl::kBufferTypeScalingOutputColor) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++internal::view_diagnostics.scaling;
      if (frame) ++internal::view_diagnostics.scaling_framed;
#endif
      scaling_output_tagged = true;
      if (valid_persistent_resource(tag.lifecycle) && resource_generation != 0
          && tag.resource != nullptr && tag.resource->native != nullptr
          && tag.resource->type == sl::ResourceType::eTex2d) {
        const auto resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
            reinterpret_cast<IUnknown*>(tag.resource->native)));
#if defined(NR_NEXUS_DEV_CONTROL)
        if (resource && frame) {
          ++internal::view_diagnostics.scaling_valid;
          if (output_framerate::FindPresentOwner(0, resource)) ++internal::view_diagnostics.scaling_owner;
        }
#endif
        source_ambiguous |= tagged_source != 0 && tagged_source != resource;
        tagged_source = resource;
      } else {
        source_ambiguous = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    // A HUD-less texture may be offscreen. Check its real identity only
    // for a persistent, frame-specific tag. Never bind a viewport here.
    if (tag.type == sl::kBufferTypeHUDLessColor) {
      ++internal::view_diagnostics.hudless;
      if (frame) ++internal::view_diagnostics.hudless_framed;
      if (frame && tag.lifecycle == sl::ResourceLifecycle::eValidUntilPresent && tag.resource
          && tag.resource->native && tag.resource->type == sl::ResourceType::eTex2d) {
        const auto resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
            reinterpret_cast<IUnknown*>(tag.resource->native)));
        if (resource) {
          ++internal::view_diagnostics.hudless_valid;
          if (output_framerate::FindPresentOwner(0, resource)) ++internal::view_diagnostics.hudless_owner;
        }
      }
    }
#endif
    if (tag.type != sl::kBufferTypeBackbuffer) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
    ++internal::view_diagnostics.bb;
#endif
    // Streamline accepts extent-only BB tags. Only exact resources can
    // establish a new owner or supply an application's frame token.
    if ((tag.resource != nullptr && tag.resource->native == nullptr)
        || (tag.resource == nullptr && tag.extent)) {
      back_buffer_has_no_resource = true;
#if defined(NR_NEXUS_DEV_CONTROL)
      ++internal::view_diagnostics.extent;
#endif
      continue;
    }
    if (tag.resource == nullptr || tag.resource->type != sl::ResourceType::eTex2d) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++internal::view_diagnostics.clear;
#endif
      output_framerate::ReleaseNativeViewport(viewport, false);
      return;
    }
    const auto back_buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(tag.resource->native)));
    const auto tagged = output_framerate::FindPresentOutput(0, back_buffer);
    if (!tagged || (output && output != tagged)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++internal::view_diagnostics.unregistered;
#endif
      output_framerate::ReleaseNativeViewport(viewport, false);
      return;
    }
    output = tagged;
    back_buffer_ambiguous |= tagged_back_buffer != 0 && tagged_back_buffer != back_buffer;
    tagged_back_buffer = back_buffer;
    valid_until_present &= tag.lifecycle == sl::ResourceLifecycle::eValidUntilPresent;
    legacy_back_buffer_valid &= valid_persistent_resource(tag.lifecycle);
  }
  if (back_buffer_has_no_resource && frame) output_framerate::WithdrawNativeApplicationTag(viewport, *frame);
  if (output) {
#if defined(NR_NEXUS_DEV_CONTROL)
    ++internal::view_diagnostics.bound;
    if (frame && valid_until_present && !back_buffer_has_no_resource && !back_buffer_ambiguous) {
      ++internal::view_diagnostics.framed;
    }
#endif
    output_framerate::BindNativeOutput(output, viewport, frame && !source_ambiguous ? tagged_source : 0, frame,
        {.back_buffer = (back_buffer_ambiguous ? 0 : tagged_back_buffer),
         .index = (valid_until_present && !back_buffer_has_no_resource ? frame : std::nullopt),
         .observed_ns = internal::NowNs()}, resource_generation);
  }
  if (!frame) {
    std::optional<output_framerate::OutputIdentity> legacy_back_buffer;
    if (output) legacy_back_buffer = (legacy_back_buffer_valid && !back_buffer_ambiguous
        ? output : output_framerate::OutputIdentity{});
    output_framerate::ObserveNativeLegacySourceTag(viewport, legacy_back_buffer, scaling_output_tagged,
        source_ambiguous ? 0 : tagged_source, resource_generation);
  }
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline frame_source::Frame CurrentFrame(uintptr_t output_identity) {
  return frame_source::CurrentFrame(output_identity, internal::NowNs());
}
#endif

inline uint32_t FrameHookFacts() {
  return internal::frame_hooks.load(std::memory_order_relaxed);
}

struct ActiveOptions {
  const void* function = nullptr;
  const void* present = nullptr;
  const void* present1 = nullptr;
  const void* state = nullptr;
  const void* common = nullptr;
};

// Hold the chosen image while checking its gateway and installing the hooks.
inline HMODULE ReferenceOptionsImage(const void* entry) noexcept {
  HMODULE module = nullptr;
  return entry != nullptr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
      reinterpret_cast<LPCWSTR>(entry), &module) ? module : nullptr;
}

namespace internal {
using PluginGateway = void* (*)(const char*);
using ImageReference = std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>;

inline bool InPluginImage(HMODULE module, uint64_t size, const void* address) {
  return address != nullptr && reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module) < size;
}

// Newer drivers split the System32 NVAPI dispatcher from the implementation
// in the NVIDIA display driver's package. Do not accept a name-only match.
inline bool IsDriverStoreNvapi(HMODULE module, std::wstring_view system) noexcept {
  wchar_t path[MAX_PATH]{};
  const auto length = GetModuleFileNameW(module, path, MAX_PATH);
  if (!length || length >= MAX_PATH) return false;
  std::wstring_view remaining(path, length);
  const auto consume = [&](std::wstring_view prefix) {
    const auto count = static_cast<int>(prefix.size());
    if (remaining.size() < prefix.size()
        || CompareStringOrdinal(remaining.data(), count, prefix.data(), count, TRUE) != CSTR_EQUAL) return false;
    remaining.remove_prefix(prefix.size());
    return true;
  };
  if (!consume(system) || !consume(L"\\DriverStore\\FileRepository\\") || !consume(L"nv")) return false;
  const auto separator = remaining.find(L'\\');
  if (separator == std::wstring_view::npos || separator == 0) return false;
  remaining.remove_prefix(separator);
  return consume(L"\\nvapi64_impl.dll") && remaining.empty();
}

// Streamline owns NVAPI initialization. Resolve only the loaded system
// runtime and leave an entry redirected into another plugin alone.
inline void AttachDriverHook(const detour_guard::Hook& hook, std::atomic_bool& attached, uint32_t function) {
  if (attached.load(std::memory_order_acquire) || stopped.load(std::memory_order_acquire)) return;
  wchar_t path[MAX_PATH]{};
  constexpr wchar_t dll[] = L"\\nvapi64.dll";
  const auto length = GetSystemDirectoryW(path, MAX_PATH);
  if (!length || length > std::size(path) - std::size(dll)) return;
  std::copy_n(dll, std::size(dll), path + length);
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(0, path, &module)) return;
  const ImageReference reference(module, FreeLibrary);
  const auto size = detour_guard::ImageIdentity(module) & 0xFFFFFFFFu;
  using Query = void*(__cdecl*)(uint32_t);
  const auto query = std::bit_cast<Query>(GetProcAddress(module, "nvapi_QueryInterface"));
  if (!InPluginImage(module, size, reinterpret_cast<const void*>(query))
      || !InPluginImage(module, size, DetourCodeFromPointer(reinterpret_cast<void*>(query), nullptr))) return;
  auto* entry = query(function);
  const ImageReference implementation(ReferenceOptionsImage(entry), FreeLibrary);
  const auto owner = implementation.get();
  if (!owner || (owner != module && !IsDriverStoreNvapi(owner, {path, length}))) return;
  const auto owner_size = detour_guard::ImageIdentity(owner) & 0xFFFFFFFFu;
  if (!InPluginImage(owner, owner_size, entry)
      || !InPluginImage(owner, owner_size, DetourCodeFromPointer(entry, nullptr))) return;
  HMODULE pinned = nullptr;
  if (!PinRuntimeCallback() || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
          reinterpret_cast<LPCWSTR>(entry), &pinned) || pinned != owner) return;
  *hook.real = entry;
  size_t failed = 0;
  if (detour_guard::AttachAll({&hook, 1}, &failed) == 1) {
    attached.store(true, std::memory_order_release);
    if (stopped.load(std::memory_order_acquire)) DisableDriverHook(hook, attached);
  }
}

inline void PollDynamicMfgLimit(bool private_host = false) {
  if (stopped.load(std::memory_order_acquire)
      || (sync_attached.load(std::memory_order_acquire) && async_marker_attached.load(std::memory_order_acquire))) return;
  const auto now = NowNs();
  if (!private_host && now < next_sync_probe_ns) return;
  next_sync_probe_ns = now + 1'000'000'000;
  AttachDriverHook(SYNC_HOOK, sync_attached, reflex_sync::SET_REFLEX_SYNC);
  AttachDriverHook(ASYNC_MARKER_HOOK, async_marker_attached, driver_present::SET_ASYNC_FRAME_MARKER);
}

inline void* ResolvePluginFunction(PluginGateway gateway, const char* name) {
  // Keep SEH in a scope without C++ objects requiring unwinding (MSVC C2712).
  ++lastgasp::expected_fault_depth;
  __try {
    __try {
      return gateway(name);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                    ? EXCEPTION_EXECUTE_HANDLER
                    : EXCEPTION_CONTINUE_SEARCH) {
      return nullptr;
    }
  } __finally {
    --lastgasp::expected_fault_depth;
  }
}

inline void* FindPluginEntry(HMODULE plugin, const char* name) {
  if (plugin == nullptr) return nullptr;
  const auto size = detour_guard::ImageIdentity(plugin) & 0xFFFFFFFFu;
  const auto gateway = reinterpret_cast<PluginGateway>(GetProcAddress(plugin, "slGetPluginFunction"));
  if (!InPluginImage(plugin, size, reinterpret_cast<const void*>(gateway))) return nullptr;
  auto* entry = ResolvePluginFunction(gateway, name);
  return InPluginImage(plugin, size, entry) ? entry : nullptr;
}

inline void PollReflexTranslation(bool output) {
  if (stopped.load(std::memory_order_acquire)) return;
  const bool native_translation = native_reflex::active.load(std::memory_order_acquire)
                                  && input::route.Selected() == input::Source::DLSS_G;
  const bool game_limit = game_mfg_limit.load(std::memory_order_acquire) != nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool observe_sleep = temporal_backend::xefg_stage_timing::Enabled()
                             && temporal_backend::xefg_stage_timing::GameReflexObservationEnabled();
#else
  constexpr bool observe_sleep = false;
#endif
  if (!output && !native_translation && !game_limit && !observe_sleep) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (output || native_translation || game_limit) {
    reflex_sleep.observation_only.store(false, std::memory_order_release);
  }
#endif
  if (reflex_sleep.options != nullptr && reflex_sleep.sleep != nullptr
      && (pcl_marker.installed || (!output && !native_translation))) return;
  const auto now = NowNs();
  if (!output && now < reflex_sleep.next_probe_ns) return;
  reflex_sleep.next_probe_ns = now + 1'000'000'000;
  if (reflex_sleep.options == nullptr && reflex_sleep.sleep == nullptr) {
    HMODULE module = nullptr;
    if (temporal_backend::sl_game::Reference(temporal_backend::sl_game::REFLEX, GET_MODULE_HANDLE_EX_FLAG_PIN, &module)) {
      const auto options = FindPluginEntry(module, "slReflexSetOptions");
      const auto sleep = FindPluginEntry(module, "slReflexSleep");
      if (options != nullptr && sleep != nullptr) {
        reflex_sleep.options = reinterpret_cast<PFun_slReflexSetOptions*>(options);
        reflex_sleep.sleep = reinterpret_cast<PFun_slReflexSleep*>(sleep);
#if defined(NR_NEXUS_DEV_CONTROL)
        reflex_sleep.observation_only.store(!output && !native_translation && !game_limit, std::memory_order_release);
#endif
        size_t failed = 0;
        [[maybe_unused]] const auto attached = detour_guard::AttachAll(REFLEX_SLEEP_HOOKS, &failed);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (observe_sleep && !output && !native_translation && !game_limit) {
          namespace trace = temporal_backend::xefg_stage_timing;
          TraceLoggingWrite(trace::Provider(), "NativeFgReflexObservationAttached", TraceLoggingLevel(5),
              TraceLoggingUInt32(static_cast<uint32_t>(attached), "HooksAttached"),
              TraceLoggingUInt32(static_cast<uint32_t>(failed), "HooksFailed"),
              TraceLoggingUInt64(trace::Qpc(), "AttachedQpc"));
        }
#endif
      }
    }
  }
  if ((output || native_translation) && !pcl_marker.installed) {
    HMODULE module = nullptr;
    if (temporal_backend::sl_game::Reference(temporal_backend::sl_game::PCL, GET_MODULE_HANDLE_EX_FLAG_PIN, &module)) {
      if (auto* entry = FindPluginEntry(module, "slPCLSetMarker")) {
        pcl_marker.real = reinterpret_cast<frame_source::SetMarker>(entry);
        size_t failed = 0;
        pcl_marker.installed = detour_guard::AttachAll(PCL_MARKER_HOOK, &failed) == 1;
        if (pcl_marker.installed) frame_source::Activate();
      }
    }
  }
}

struct OptionsImage {
  ImageReference module{nullptr, FreeLibrary};
  void* options = nullptr;
  void* state = nullptr;
  void* present = nullptr;
  void* present1 = nullptr;
  void* advertised_state = nullptr;
  bool exposes_dlssg_options = false;

  [[nodiscard]] bool HasPresentPair() const noexcept { return present != nullptr && present1 != nullptr; }
};

inline OptionsImage ReadOptionsImage(ImageReference module) {
  const auto plugin = module.get();
  if (plugin == nullptr) return {};
  const auto size = detour_guard::ImageIdentity(plugin) & 0xFFFFFFFFu;
  const auto gateway = reinterpret_cast<PluginGateway>(GetProcAddress(plugin, "slGetPluginFunction"));
  if (!InPluginImage(plugin, size, reinterpret_cast<const void*>(gateway))) return {};
  const auto options = ResolvePluginFunction(gateway, "slDLSSGSetOptions");
  const auto get_state = ResolvePluginFunction(gateway, "slDLSSGGetState");
  const auto present = ResolvePluginFunction(gateway, "slHookPresent");
  const auto present1 = ResolvePluginFunction(gateway, "slHookPresent1");
  OptionsImage image{.module = std::move(module),
      .options = (InPluginImage(plugin, size, options) ? options : nullptr),
      .state = (InPluginImage(plugin, size, get_state) ? get_state : nullptr),
      .present = (InPluginImage(plugin, size, present) ? present : nullptr),
      .present1 = (InPluginImage(plugin, size, present1) ? present1 : nullptr),
      .advertised_state = get_state,
      .exposes_dlssg_options = options != nullptr && get_state != nullptr};
  // Wrapping options does not change which plug-in owns the active Present
  // pair. Never adopt a wrapped SetOptions as the vendor's control endpoint.
  if (image.options == nullptr && (!image.exposes_dlssg_options || !image.HasPresentPair())) return {};
  return image;
}

// OTA plugins use opaque filenames. Before slGetFeatureFunction is ready,
// authenticate the caller by its own state, options and Present endpoints.
inline const void* GenerationState(ImageReference module) noexcept {
  if (!module || module.get() == temporal_backend::sl_game::Lookup(temporal_backend::sl_game::GENERATION)) return nullptr;
  const auto image = ReadOptionsImage(std::move(module));
  return image.options && image.HasPresentPair() ? image.state : nullptr;
}

inline const void* CommonGenerationCaller(HMODULE common, const void* caller, std::span<const void* const> stack) noexcept {
  auto frame = std::ranges::find(stack, caller);
  if (frame == stack.end()) return nullptr;
  // Only cross contiguous frames in sl.common. A deeper DLSS-G frame
  // cannot authorize a read by an intervening plugin or wrapper.
  while (++frame != stack.end()) {
    ImageReference owner(ReferenceOptionsImage(*frame), FreeLibrary);
    if (owner.get() != common) return GenerationState(std::move(owner));
  }
  return nullptr;
}

inline const void* StartupGenerationState(const void* caller) noexcept {
  ImageReference module(ReferenceOptionsImage(caller), FreeLibrary);
  if (!module || module.get() == temporal_backend::sl_game::Lookup(temporal_backend::sl_game::COMMON)) return nullptr;
  if (!FindPluginEntry(module.get(), "slEvaluateFeature")) return GenerationState(std::move(module));
  // SL 2.14 delegates its DRS queries to sl.common during slSetD3DDevice.
  std::array<void*, 16> stack{};
  const auto count = CaptureStackBackTrace(0, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
  return CommonGenerationCaller(module.get(), caller, {stack.data(), count});
}

using StartupSettings = driver_game_settings::StreamlineStartupScope;
static StartupSettings::Entry get_drs_setting = nullptr;
static detour_guard::Record drs_record;
static std::atomic_bool drs_attached{false};

static int32_t __cdecl HookedGetDrsSetting(void* session, void* profile, uint32_t id,
                                          StartupSettings::Data* setting) noexcept {
  if (stopped.load(std::memory_order_acquire)) return get_drs_setting(session, profile, id, setting);
  return StartupSettings::Forward(get_drs_setting, _ReturnAddress(), StartupGenerationState, session, profile, id, setting);
}

static const detour_guard::Hook DRS_HOOK{
    "NvAPI_DRS_GetSetting", reinterpret_cast<void**>(&get_drs_setting),
    reinterpret_cast<void*>(&HookedGetDrsSetting), &drs_record};

inline OptionsImage ResolveOptionsImage(ActiveOptions active) {
  // The host's actual Present pair owns physical delivery. An options
  // wrapper may itself expose a different, otherwise valid plug-in gateway.
  if (active.present != nullptr && active.present1 != nullptr) {
    auto paired = ReadOptionsImage(ImageReference(ReferenceOptionsImage(active.present), FreeLibrary));
    if (active.present != paired.present || active.present1 != paired.present1) return {};
    return paired;
  }

  auto direct = ReadOptionsImage(ImageReference(ReferenceOptionsImage(active.function), FreeLibrary));
  if (direct.module == nullptr || direct.options != active.function
      || (active.present != nullptr && active.present != direct.present)
      || (active.present1 != nullptr && active.present1 != direct.present1)) return {};
  return direct;
}

inline const void* StateObservationEntry(const OptionsImage& image, const ActiveOptions& active) {
  if (image.state != nullptr) return image.state;
  // A wrapper can delegate state without owning Present. Observe its existing
  // query only if both the authenticated provider and host publish this ABI.
  if (image.HasPresentPair() && active.state != nullptr && active.state == image.advertised_state
      && active.state != active.function && active.state != image.present && active.state != image.present1) {
    return active.state;
  }
  return nullptr;
}

inline OptionsImage FindCreateProvider(uint64_t generation) {
  NativeCreateOrigin origin;
  {
    std::scoped_lock lock(native_create_mutex);
    if (generation != native_create_generation.load(std::memory_order_relaxed)) return {};
    origin = native_create_origin;
  }
  OptionsImage selected;
  for (size_t index = 0; index < origin.count; ++index) {
    const auto& caller = origin.images[index];
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(caller.module), &module)) continue;
    ImageReference image(module, FreeLibrary);
    if (module != caller.module || detour_guard::ImageIdentity(module) != caller.identity) continue;
    NoteFrameHookFacts(CREATE_IMAGE_REVALIDATED);
    if (GetProcAddress(module, "slGetPluginFunction") == nullptr) continue;
    NoteFrameHookFacts(CREATE_GATEWAY_FOUND);
    auto candidate = ReadOptionsImage(std::move(image));
    if (!candidate.exposes_dlssg_options || !candidate.HasPresentPair()) continue;
    if (selected.module != nullptr) {
      NoteFrameHookFacts(CREATE_PROVIDER_AMBIGUOUS);
      return {};
    }
    selected = std::move(candidate);
  }
  if (selected.module != nullptr) {
    NoteFrameHookFacts(CREATE_PROVIDER_SELECTED);
  }
  return selected;
}
}  // namespace internal

// Terminal logical disable; it does not drain an already executing callback.
// Both images remain pinned and the installed hook continues to pass through.
inline void Stop() noexcept {
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  fg_output_probe::StopNative();
#endif
  internal::stopped.store(true, std::memory_order_release);
  // A pending driver read holds only an identity and scalars. Detach must
  // abandon it without taking the observation mutex under the loader lock.
  input::Expose(input::Source::DLSS_G, false);
  output_framerate::ReleaseNative();
  frame_source::Stop();
  internal::options_changed.store(nullptr, std::memory_order_release);
  internal::present_observed.store(nullptr, std::memory_order_release);
  ConfigureGameMfg(nullptr);
  {
    std::unique_lock lock(internal::game_mfg_options.mutex);
    internal::game_mfg_options.viewports.clear();
    internal::game_mfg_options.reflex_output.store({}, std::memory_order_release);
  }
  internal::decisions_ready.store(false, std::memory_order_release);
  internal::chi_delivery.ready.store(false, std::memory_order_release);
  internal::DisableDriverHook(internal::SYNC_HOOK, internal::sync_attached);
  internal::DisableDriverHook(internal::ASYNC_MARKER_HOOK, internal::async_marker_attached);
  internal::DisableDriverHook(internal::DRS_HOOK, internal::drs_attached);
  for (const auto& hook : internal::CHI_HOOKS) {
    if (hook.record->target != nullptr) {
      detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
    }
  }
  if (internal::state.installed) {
    detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.real),
        reinterpret_cast<void*>(&internal::HookedSetOptions), internal::state.record);
    if (internal::state.get_state != nullptr) {
      detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.get_state),
          reinterpret_cast<void*>(&internal::HookedGetState), internal::state.get_state_record);
    }
    if (internal::state.present != nullptr) {
      detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.present),
          reinterpret_cast<void*>(&internal::HookedPresent), internal::state.present_record);
    }
    if (internal::state.present1 != nullptr) {
      detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.present1),
          reinterpret_cast<void*>(&internal::HookedPresent1), internal::state.present1_record);
    }
  }
  {
    std::lock_guard lock(internal::reflex_sleep.mutex);
    internal::RestoreReflexSleep();
  }
  for (const auto& hook : internal::REFLEX_SLEEP_HOOKS) {
    if (hook.record->target != nullptr) detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
  }
  if (internal::pcl_marker.installed) {
    const auto& hook = internal::PCL_MARKER_HOOK[0];
    detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
  }
  if (internal::reflex_marker.installed) {
    detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::reflex_marker.real),
        reinterpret_cast<void*>(&internal::HookedReflexMarker), internal::reflex_marker.record);
  }
}

inline bool GameHasMfgProvider(const void* origin, std::span<const void* const> stack,
                               bool require_provider_caller = false) noexcept {
  // A driver update can load several Streamline plugins under the same
  // opaque filename. Authenticate the actual DXGI caller by its own gateway.
  const auto is_provider = [](const void* address) {
    const auto image = internal::ReadOptionsImage(internal::ImageReference(ReferenceOptionsImage(address), FreeLibrary));
    return image.options != nullptr && image.HasPresentPair();
  };
  if (is_provider(origin) || std::ranges::any_of(stack, is_provider)) return true;
  if (require_provider_caller) return false;

  // Some games enter DXGI through the interposer alone.
  HMODULE module = nullptr;
  if (!temporal_backend::sl_game::Reference(temporal_backend::sl_game::GENERATION, 0, &module)) return false;
  const auto game = internal::ReadOptionsImage(internal::ImageReference(module, FreeLibrary));
  return game.options != nullptr && game.HasPresentPair();
}

inline bool PrepareOutputReflex(bool game_sleep_active) {
  if (!temporal_backend::sl_game::Lookup(temporal_backend::sl_game::REFLEX)) return true;
  std::lock_guard lock(internal::state.mutex);
  internal::PollReflexTranslation(true);
  return internal::reflex_sleep.CanHandOff(game_sleep_active);
}

inline bool PrepareStreamlineSettings() noexcept {
  try {
    std::lock_guard lock(internal::state.mutex);
    internal::AttachDriverHook(internal::DRS_HOOK, internal::drs_attached, driver_game_settings::kGetSetting);
    return internal::drs_attached.load(std::memory_order_acquire);
  } catch (...) {
    return false;
  }
}

inline void PrepareDynamicMfgLimit() noexcept {
  try {
    std::lock_guard lock(internal::state.mutex);
    internal::PollDynamicMfgLimit(true);
  } catch (...) {
    // The driver's original selection is still available without a ceiling.
  }
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void QueueDriverSleepRead(const void* device_identity, uint32_t sample) noexcept {
  std::unique_lock lock(internal::driver_sleep_read_mutex);
  if (device_identity && !internal::stopped.load(std::memory_order_acquire) && !internal::pending_driver_sleep_read) {
    internal::pending_driver_sleep_read = internal::DriverSleepRead{.device_identity = device_identity,
        .source_qpc = temporal_backend::xefg_stage_timing::Qpc(), .sample = sample};
  }
}

// The caller is the live ReShade DX12 Present callback, outside runtime and
// options locks. The queued identity is only compared, never dereferenced.
inline void ObserveDriverSleepOnPresent(IUnknown* device) noexcept {
  namespace reflex_timing = temporal_backend::xefg_stage_timing;
  if (!device || internal::stopped.load(std::memory_order_acquire)
      || !reflex_timing::Enabled() || !reflex_timing::GameReflexObservationEnabled()) return;
  {
    std::shared_lock lock(internal::driver_sleep_read_mutex);
    if (!internal::pending_driver_sleep_read) return;
  }
  const auto identity = renodx::utils::directx::NativeIdentity(device);
  std::optional<internal::DriverSleepRead> request;
  {
    std::unique_lock lock(internal::driver_sleep_read_mutex);
    if (internal::pending_driver_sleep_read && internal::pending_driver_sleep_read->device_identity == identity) {
      request.swap(internal::pending_driver_sleep_read);
    }
  }
  if (!request || internal::stopped.load(std::memory_order_acquire)) return;
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  Microsoft::WRL::ComPtr<ID3D12Device> native_device;
  if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&native_device)))) return;
  const temporal_backend::standalone_vfg::DisplayVrrProbe probe;
  const auto state = probe.ReadSleepStatus(native_device.Get());
  const auto luid = native_device->GetAdapterLuid();
  DWORD foreground = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
  TraceLoggingWrite(reflex_timing::Provider(), "NativeFgReflexDriverSleepStatus", TraceLoggingLevel(5),
      TraceLoggingInt32(state.result, "NvapiResult"), TraceLoggingBool(state.low_latency, "DriverLowLatency"),
      TraceLoggingBool(state.game_sleep, "GameSleepObserved"), TraceLoggingBool(state.driver_vsync, "DriverVsync"),
      TraceLoggingUInt32(state.interval_us, "IntervalUs"),
      TraceLoggingUInt32(luid.LowPart, "AdapterLow"), TraceLoggingInt32(luid.HighPart, "AdapterHigh"),
      TraceLoggingBool(foreground == GetCurrentProcessId(), "ForegroundProcess"),
      TraceLoggingUInt64(request->source_qpc, "SourceQpc"), TraceLoggingUInt32(request->sample, "Sample"));
}
#endif

// Call outside DllMain and without the host's runtime lock: discovery takes
// the loader lock, and AttachAll owns the existing Detours transaction lock.
// Only a real Present can choose a DLSS-G image after Streamline initialization.
// The separately identified Reflex marker may already be visible at device birth.
inline void Poll(ActiveOptions (*active_options_lookup)() noexcept = nullptr) {
  if (internal::stopped.load(std::memory_order_acquire)
      || internal::options_changed.load(std::memory_order_acquire) == nullptr) return;
  // The borrowed reference can be released only after dropping state.mutex.
  internal::OptionsImage active_image;
  internal::ImageReference common_image(nullptr, FreeLibrary);
  chi::Entrypoints common_entrypoints;
  ActiveOptions sdk;
  std::unique_lock lock(internal::state.mutex, std::try_to_lock);
  if (!lock.owns_lock() || internal::stopped.load(std::memory_order_acquire)) return;
  internal::PollReflexTranslation();
  if (internal::state.installed && internal::game_mfg_dynamic.load(std::memory_order_acquire)) {
    internal::PollDynamicMfgLimit();
  }
  if (internal::state.installed && internal::reflex_marker.installed) return;

  if (!internal::state.installed && active_options_lookup != nullptr) {
    // The packaged image can coexist with a driver-selected OTA module. The
    // Streamline host identifies the image and must be called outside our lock.
    const auto generation = internal::native_create_generation.load(std::memory_order_acquire);
    const bool new_generation = generation != 0 && internal::state.create_probe_generation != generation;
    const auto now = internal::NowNs();
    if (!new_generation && now < internal::state.next_options_lookup_ns) return;
    // Inspect this actual caller once. If the SDK was still starting, its own
    // lookup can succeed later without repeating the stack verification.
    if (new_generation) {
      internal::state.create_probe_generation = generation;
    }
    internal::state.next_options_lookup_ns = now + 1'000'000'000;
    lock.unlock();
    sdk = active_options_lookup();
    active_image = internal::ResolveOptionsImage(sdk);
    if (active_image.module == nullptr && new_generation) {
      active_image = internal::FindCreateProvider(generation);
      if (active_image.module != nullptr) {
        // A single active SDK entry may already identify a different real
        // gateway. An opaque wrapper alone does not contradict Create.
        const auto conflicts = [&](const void* entry, void* internal::OptionsImage::* method) {
          if (entry == nullptr || entry == active_image.*method) return false;
          const auto source = internal::ReadOptionsImage(
              internal::ImageReference(ReferenceOptionsImage(entry), FreeLibrary));
          return source.module != nullptr && entry == source.*method;
        };
        if (conflicts(sdk.present, &internal::OptionsImage::present)
            || conflicts(sdk.present1, &internal::OptionsImage::present1)) {
          internal::NoteFrameHookFacts(internal::CREATE_CONFLICTS_WITH_SDK);
          return;
        }
      }
    }
    if (active_image.module == nullptr) return;
    if (active_image.HasPresentPair() && sdk.common != nullptr) {
      common_image.reset(ReferenceOptionsImage(sdk.common));
      common_entrypoints = chi::ResolveEntryPoints(common_image.get());
    }
    lock.lock();
    if (internal::stopped.load(std::memory_order_acquire)
        || generation != internal::native_create_generation.load(std::memory_order_acquire)) return;
  }
  const HMODULE plugin = active_image.module.get();
  if (!internal::reflex_marker.installed
      && (internal::state.installed || plugin != nullptr
          || (active_options_lookup == nullptr && temporal_backend::sl_game::Lookup(temporal_backend::sl_game::GENERATION) != nullptr))) {
    HMODULE reflex = nullptr;
    if (temporal_backend::sl_game::Reference(temporal_backend::sl_game::REFLEX, GET_MODULE_HANDLE_EX_FLAG_PIN, &reflex)) {
      const auto reflex_size = detour_guard::ImageIdentity(reflex) & 0xFFFFFFFFu;
      const auto reflex_gateway = reinterpret_cast<internal::PluginGateway>(GetProcAddress(reflex, "slGetPluginFunction"));
      if (internal::InPluginImage(reflex, reflex_size, reinterpret_cast<const void*>(reflex_gateway))) {
        void* const marker = internal::ResolvePluginFunction(reflex_gateway, "slReflexSetMarker");
        if (internal::InPluginImage(reflex, reflex_size, marker)
            && !internal::stopped.load(std::memory_order_acquire)) {
          internal::reflex_marker.module = reflex;
          internal::reflex_marker.real = reinterpret_cast<frame_source::SetMarker>(marker);
          size_t failed = 0;
          internal::reflex_marker.installed = detour_guard::AttachAll(internal::REFLEX_MARKER_HOOK, &failed) == 1;
          if (internal::reflex_marker.installed) {
            internal::NoteFrameHookFacts(internal::REFLEX_ATTACHED);
            frame_source::Activate();
            if (internal::stopped.load(std::memory_order_acquire)) {
              detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::reflex_marker.real),
                  reinterpret_cast<void*>(&internal::HookedReflexMarker), internal::reflex_marker.record);
            }
          }
        }
      }
    }
  }
  if (internal::state.installed || plugin == nullptr) return;
  const bool has_decisions = active_image.HasPresentPair();
  const auto anchor = (has_decisions ? active_image.present : active_image.options);
  HMODULE pinned = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                          reinterpret_cast<LPCWSTR>(anchor), &pinned) || pinned != plugin) return;

  if (internal::stopped.load(std::memory_order_acquire)) return;

  internal::state.real = reinterpret_cast<PFun_slDLSSGSetOptions*>(active_image.options);
  if (active_image.present != nullptr) {
    internal::NoteFrameHookFacts(internal::PRESENT_RESOLVED);
  }
  if (active_image.present1 != nullptr) {
    internal::NoteFrameHookFacts(internal::PRESENT1_RESOLVED);
  }
  internal::state.present = has_decisions ? reinterpret_cast<internal::Present>(active_image.present) : nullptr;
  internal::state.present1 = has_decisions ? reinterpret_cast<internal::Present1>(active_image.present1) : nullptr;
  const detour_guard::Hook hooks[] = {{
      .name = "slDLSSGSetOptions",
      .real = reinterpret_cast<void**>(&internal::state.real),
      .detour = reinterpret_cast<void*>(&internal::HookedSetOptions),
      .record = &internal::state.record,
  }};
  size_t failed = 0;
  internal::state.installed = detour_guard::AttachAll(hooks, &failed) == 1;
  if (internal::state.installed) {
    internal::NoteFrameHookFacts(internal::OPTIONS_ATTACHED);
    input::Expose(input::Source::DLSS_G);
  }
  if (has_decisions) {
    const auto attached = detour_guard::AttachAll(internal::PRESENT_HOOKS, &failed);
    internal::state.installed = internal::state.installed || attached != 0;
    internal::decisions_ready.store(attached == 2, std::memory_order_release);
    if (attached != 0 && internal::state.present_record.target != nullptr) {
      internal::NoteFrameHookFacts(internal::PRESENT_ATTACHED);
    }
    if (attached != 0 && internal::state.present1_record.target != nullptr) {
      internal::NoteFrameHookFacts(internal::PRESENT1_ATTACHED);
    }
  }
  if (internal::decisions_ready.load(std::memory_order_acquire) && common_entrypoints.table != nullptr) {
    HMODULE pinned_common = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                          reinterpret_cast<LPCWSTR>(sdk.common), &pinned_common)
        && pinned_common == common_image.get()) {
      auto& delivery = internal::chi_delivery;
      delivery.real = common_entrypoints;
      const auto attached = detour_guard::AttachAll(internal::CHI_HOOKS, &failed);
      if (attached == std::size(internal::CHI_HOOKS) && !internal::stopped.load(std::memory_order_acquire)) {
        delivery.ready.store(true, std::memory_order_release);
        internal::NoteFrameHookFacts(internal::CHI_BOUNDARIES_ATTACHED);
      } else if (attached != 0) {
        for (const auto& hook : internal::CHI_HOOKS) {
          if (hook.record->target != nullptr) {
            detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
          }
        }
      }
    }
  }
  const auto state_entry = internal::StateObservationEntry(active_image, sdk);
  HMODULE state_module = nullptr;
  if (internal::state.installed && state_entry != nullptr
      && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
          reinterpret_cast<LPCWSTR>(state_entry), &state_module)) {
    internal::state.get_state = reinterpret_cast<PFun_slDLSSGGetState*>(const_cast<void*>(state_entry));
    const detour_guard::Hook state_hooks[] = {{
        .name = "slDLSSGGetState", .real = reinterpret_cast<void**>(&internal::state.get_state),
        .detour = reinterpret_cast<void*>(&internal::HookedGetState), .record = &internal::state.get_state_record,
    }};
    if (detour_guard::AttachAll(state_hooks, &failed) == 1) {
      internal::NoteFrameHookFacts(internal::GET_STATE_ATTACHED);
    }
  }
}

}  // namespace renodx::addons::dlss5::fg::native_options
