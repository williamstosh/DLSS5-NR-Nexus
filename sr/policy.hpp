/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include <nvsdk_ngx.h>

#include "driver.hpp"
#include "native_resolution.hpp"
#include "ngx_report.hpp"
#include "render_size.hpp"
#include "runtime_identity.hpp"
#include "sizing_owner.hpp"
#include "source.hpp"

namespace renodx::addons::dlss5::sr {

struct FrameDx11;

inline std::atomic_uint32_t preset{0};

struct Settings {
  bool enabled = false;
  int preset = 0;
  bool operator==(const Settings&) const = default;
};

// Request-only. NGX and Streamline only receive resolved SDK hints.
inline constexpr int RECOMMENDED_PRESET = 100;
inline constexpr bool ValidSdkPreset(uint32_t value) { return value == 0 || (value >= 10 && value <= 13); }
inline constexpr bool ValidPreset(uint32_t value) { return value == RECOMMENDED_PRESET || ValidSdkPreset(value); }

inline constexpr Settings ResolveSettings(Settings requested, GameMode mode, RenderExtent render = {},
                                          RenderExtent output = {}) noexcept {
  if (!requested.enabled) return {};
  if (requested.preset != RECOMMENDED_PRESET) {
    return ValidSdkPreset(static_cast<uint32_t>(requested.preset)) ? requested : Settings{.enabled = true};
  }
  if (mode < GameMode::COUNT) {
    return {.enabled = true, .preset = mode == GameMode::PERFORMANCE ? 13 : mode == GameMode::ULTRA_PERFORMANCE ? 12 : 11};
  }
  // Only fixed, proportional inputs may substitute for a missing game mode.
  // Both axes must select the same model, allowing a pixel of aspect rounding.
  const auto classify = [](uint64_t input, uint64_t target) {
    // The provider may truncate the 1:3 recommendation on either axis.
    if (!input || input > target || input < target / 3) return 0;
    if (input * 12 < target * 5) return 12;
    return input * 50 < target * 27 ? 13 : 11;
  };
  const auto hint = classify(render.width, output.width);
  const auto x = uint64_t{render.width} * output.height;
  const auto y = uint64_t{render.height} * output.width;
  const bool proportional = (x > y ? x - y : y - x) <= (output.width > output.height ? output.width : output.height);
  return {.enabled = true, .preset = proportional && hint == classify(render.height, output.height) ? hint : 0};
}

template <typename Frame>
inline constexpr Settings ResolveFrameSettings(Settings requested, const Frame& frame) noexcept {
  // A dynamic subrect is not the feature's fixed input. Resolve once when
  // preparing scratch and keep the original request in the feature key.
  return ResolveSettings(requested, frame.game_mode,
                         frame.dynamic_resolution ? RenderExtent{} : RenderExtent{frame.render_width, frame.render_height},
                         {frame.output_width, frame.output_height});
}

inline Settings ReadSettings() {
  const auto hint = preset.load();
  return {.enabled = enabled.load(), .preset = (ValidPreset(hint) ? static_cast<int>(hint) : 0)};
}

// The translated dispatch owns this snapshot from scratch sizing through
// creation. A concurrent menu edit must only affect its next dispatch.
struct SourceScope {
  Source source;
  Settings settings;
  // State returned to the upscaler client, distinct from NGX's own UAV.
  uint32_t output_state;
  RuntimeIdentity runtime;
  GameMode game_mode;
  // Borrowed only for this translated call, never part of the saved binding.
  const FrameDx11* temporal_dx11;
  uint64_t size_owner;
  const SourceScope* previous;
  static inline thread_local const SourceScope* current = nullptr;

  SourceScope(Source origin, const Settings& requested, uint32_t output = UINT32_MAX, RuntimeIdentity identity = {},
              GameMode mode = GameMode::UNKNOWN, const FrameDx11* temporal = nullptr, uint64_t owner = 0)
      : source(origin), settings(requested), output_state(output), runtime(identity), game_mode(mode),
        temporal_dx11(origin == Source::TEMPORAL ? temporal : nullptr), size_owner(owner),
        previous(std::exchange(current, this)) {}
  ~SourceScope() { current = previous; }
  SourceScope(const SourceScope&) = delete;
  SourceScope& operator=(const SourceScope&) = delete;
};

inline constexpr std::array PRESET_KEYS = {
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
};

inline void ApplySettings(NVSDK_NGX_Parameter* parameters, const Settings& settings) {
  if (parameters == nullptr || !settings.enabled) return;
  if (settings.preset != 0 && ValidSdkPreset(static_cast<uint32_t>(settings.preset))) {
    for (const auto* key : PRESET_KEYS) {
      parameters->Set(key, static_cast<unsigned int>(settings.preset));
    }
  }
}

// Owned by the same create record as the game's handle, never inferred
// from DLSS-like evaluation inputs. A reused handle receives a fresh token.
struct Binding {
  uint64_t token = 0;
  Source source = Source::NATIVE;
  Api api = Api::DX12;
  Settings requested;
  int create_preset = -1;
  int create_quality = -1;
  int ngx_preset = -1;
  bool ngx_preset_override = false;
  uint32_t render_width = 0;
  uint32_t render_height = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  RuntimeIdentity runtime{};
  GameMode game_mode = GameMode::UNKNOWN;
  bool render_confirmed = false;
  uintptr_t device = 0;
  sizing::Link sizing;
};

struct Status : Binding {
  bool active = false;
  bool pending = false;
  uint64_t creates = 0;
  uint64_t evaluations = 0;
  uint64_t successes = 0;
  uint32_t last_result = 0;
  int64_t evaluated_ns = 0;
  uint64_t size_revision = 0;
};

struct Observation {
  std::shared_mutex mutex;
  Status status;
};
inline Observation observation;

inline Status WithPendingSettings(Status result) {
  const auto current = ReadSettings();
  const auto applied = [](const Settings& settings) { return settings.enabled ? settings.preset : 0; };
  result.pending = result.active && applied(current) != applied(result.requested);
  return result;
}

inline Status Snapshot() {
  std::shared_lock lock(observation.mutex);
  return WithPendingSettings(observation.status);
}

inline RenderExtent ReadExtent(const NVSDK_NGX_Parameter* parameters, const char* width, const char* height,
                               const char* encoded_width = nullptr, const char* encoded_height = nullptr) {
  if (!parameters) return {};
  RenderExtent extent{};
  bool has_width = NVSDK_NGX_SUCCEED(parameters->Get(width, &extent.width));
  bool has_height = NVSDK_NGX_SUCCEED(parameters->Get(height, &extent.height));
  // A partial or zero-valued named pair must not borrow stale encoded axes.
  if (!has_width && !has_height && encoded_width && encoded_height) {
    has_width = NVSDK_NGX_SUCCEED(parameters->Get(encoded_width, &extent.width));
    has_height = NVSDK_NGX_SUCCEED(parameters->Get(encoded_height, &extent.height));
  }
  return has_width && has_height && extent.width && extent.height ? extent : RenderExtent{};
}

template <typename Create>
inline NVSDK_NGX_Result CallCreate(Api api, NVSDK_NGX_Feature feature, NVSDK_NGX_Parameter* parameters,
                                   NVSDK_NGX_Handle** output_handle, Binding* binding, Create&& real,
                                   HMODULE feature_module = nullptr) {
  const auto invoke = [&](Binding* request) {
    internal::NgxCreateReport report(request != nullptr);
    const auto result = real();
    if (request != nullptr && NVSDK_NGX_SUCCEED(result) && *output_handle != nullptr) {
      request->runtime = ResolveRuntime(parameters, MergeRuntime(report.runtime, request->runtime), feature_module);
    }
    if (request != nullptr && !report.ambiguous && report.preset > 0) {
      request->ngx_preset = report.preset;
      request->ngx_preset_override = report.applied;
    }
    return result;
  };
  if (feature != NVSDK_NGX_Feature_SuperSampling || parameters == nullptr || output_handle == nullptr) return invoke(nullptr);
  const auto* scope = SourceScope::current;
  const auto settings = (scope != nullptr ? scope->settings : ReadSettings());
  // Preserve the SDK-owned map's identity. NGX has no per-key erase API.
  // An absent hint is restored to the documented Default (0). The caller's
  // PerfQuality and dimensions are never rewritten during creation.
  struct Restore {
    NVSDK_NGX_Parameter* parameters;
    std::array<uint32_t, PRESET_KEYS.size()> hints{};
    std::array<bool, PRESET_KEYS.size()> changed{};
    ~Restore() {
      for (size_t index = 0; index < PRESET_KEYS.size(); ++index) {
        if (changed[index]) parameters->Set(PRESET_KEYS[index], hints[index]);
      }
    }
  } restore{.parameters = parameters};
  const auto source = (scope != nullptr ? scope->source : Source::NATIVE);
  const bool native = source == Source::NATIVE;
  const auto render = ReadExtent(parameters, NVSDK_NGX_Parameter_Width, NVSDK_NGX_Parameter_Height,
                                 native ? NVSDK_NGX_EParameter_Width : nullptr, native ? NVSDK_NGX_EParameter_Height : nullptr);
  const auto output = ReadExtent(parameters, NVSDK_NGX_Parameter_OutWidth, NVSDK_NGX_Parameter_OutHeight,
                                 native ? NVSDK_NGX_EParameter_OutWidth : nullptr, native ? NVSDK_NGX_EParameter_OutHeight : nullptr);
  Binding request{
      .source = source,
      .api = api,
      .requested = settings,
      .render_width = render.width, .render_height = render.height,
      .output_width = output.width, .output_height = output.height,
      .runtime = scope != nullptr ? scope->runtime : RuntimeIdentity{},
      .game_mode = (scope != nullptr ? scope->game_mode : GameMode::UNKNOWN),
      .sizing = {.id = scope ? scope->size_owner : 0},
  };
  int quality = -1;
  auto mode_result = parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &quality);
  if (native && NVSDK_NGX_FAILED(mode_result)) {
    mode_result = parameters->Get(NVSDK_NGX_EParameter_PerfQualityValue, &quality);
  }
  if (NVSDK_NGX_SUCCEED(mode_result) && quality >= 0 && quality < static_cast<int>(PRESET_KEYS.size())) {
    request.create_quality = quality;
    if (native) {
      request.game_mode = GameModeFor(Source::NATIVE, static_cast<uint32_t>(quality));
    }
  }
  if (scope == nullptr && settings.enabled && settings.preset != 0) {
    // With no known mode, a subrect-capable creation extent can be a
    // capacity rather than the input that will actually be rendered.
    uint32_t subrects = 0;
    if (settings.preset == RECOMMENDED_PRESET && request.create_quality < 0) {
      parameters->Get(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, &subrects);
    }
    const auto selected = ResolveSettings(settings, request.game_mode, subrects ? RenderExtent{} : render, output);
    if (selected.preset != 0) {
      const auto hint = static_cast<uint32_t>(selected.preset);
      for (size_t index = 0; index < PRESET_KEYS.size(); ++index) {
        if (settings.preset == RECOMMENDED_PRESET && request.create_quality >= 0
            && index != static_cast<size_t>(request.create_quality)) continue;
        if (NVSDK_NGX_FAILED(parameters->Get(PRESET_KEYS[index], &restore.hints[index]))) {
          restore.hints[index] = NVSDK_NGX_DLSS_Hint_Render_Preset_Default;
        }
        if (restore.hints[index] == hint) continue;  // Already supplied by the game or Streamline.
        restore.changed[index] = true;
        parameters->Set(PRESET_KEYS[index], hint);
      }
    }
  }
  if (request.create_quality >= 0) {
    uint32_t hint = 0;
    if (NVSDK_NGX_SUCCEED(parameters->Get(PRESET_KEYS[quality], &hint)) && hint <= INT32_MAX) {
      request.create_preset = static_cast<int>(hint);
    }
  }
  const auto result = invoke(&request);
  if (NVSDK_NGX_SUCCEED(result) && *output_handle != nullptr) {
    std::unique_lock lock(observation.mutex);
    request.token = ++observation.status.creates;
    *binding = request;
  }
  return result;
}

inline void BindSizeOwner(Binding& binding, const void* module, uintptr_t device,
                          const NVSDK_NGX_Parameter* parameters) noexcept {
  if (!binding.token) return;
  binding.device = device;
  if (binding.source == Source::NATIVE) {
    binding.sizing = sizing::Native(binding.api, module, device, parameters, binding.game_mode,
        {binding.render_width, binding.render_height}, {binding.output_width, binding.output_height},
        native_resolution::Callback(parameters));
  }
}

inline SizeCapability SizingFor(const Status& status, uint64_t token, uintptr_t device, RenderExtent output,
                                int64_t now_ns, int64_t max_age_ns = 250'000'000) noexcept {
  if (!token || token != status.token || !device || status.device != device || !status.active || !status.render_confirmed
      || !status.sizing.id || status.evaluated_ns <= 0 || status.evaluated_ns > now_ns || now_ns - status.evaluated_ns > max_age_ns
      || status.output_width != output.width || status.output_height != output.height) return {};
  const RenderExtent render{status.render_width, status.render_height};
  if (!render.width || !render.height || render.width > output.width || render.height > output.height) return {};
  std::lock_guard lock(sizing::state.mutex);
  for (const auto& entry : sizing::state.entries) {
    if (entry.id != status.sizing.id || entry.source != status.source || entry.api != status.api || !entry.Live()
        || (entry.device && entry.device != device)) continue;
    if (entry.revision > status.size_revision) return {};
    if (status.sizing.separate_map) {
      // A matching size on this device is useful diagnostics. Without the
      // same SDK map, it cannot establish who requested or applied it.
      const auto index = static_cast<size_t>(status.game_mode);
      if (index >= GAME_MODE_COUNT || entry.revision != status.sizing.revision) return {};
      const auto& query = entry.modes[index];
      if (!sizing::ValidQuery(query, output) || !MatchesRenderSize(render, query.returned)) return {};
      return {.mode = status.game_mode, .query = query, .unattributed_query = true};
    }
    SizeCapability result{.mode = status.game_mode};
    if (entry.source == Source::NATIVE && status.game_mode == GameMode::UNKNOWN) {
      if (!sizing::ValidQuery(entry.native_default, output)) return {};
      result.query = entry.native_default;
      // A missing quality is supplied before the SDK query. Its answer
      // can reach the game unchanged and still match the submitted input.
      const bool requested = result.query.size_profile <= GameMode::NATIVE_AA || result.query.size_requested <= GameMode::NATIVE_AA
          || result.query.original != result.query.returned;
      result.accepted = requested && MatchesRenderSize(render, result.query.returned);
      return result;
    }
    // FFX does not declare a game mode during Dispatch. A size match can
    // identify one query, but cannot prove which menu mode the game chose.
    size_t matches = 0;
    for (size_t index = 0; index < GAME_MODE_COUNT; ++index) {
      const auto& query = entry.modes[index];
      if (!sizing::ValidQuery(query, output)) continue;
      const auto bit = 1u << index;
      result.supported_modes |= bit;
      result.targets[index] = query.original;
      result.ranges[index] = ProjectQueryRatioRange(entry.source, query, output, true);
      const bool application = (entry.application_queries & bit) != 0;
      if (application && (entry.source == Source::FFX || result.ranges[index])) result.modes |= bit;
      const bool actual = MatchesRenderSize(render, query.returned);
      if (entry.source == Source::FFX ? !actual : index != static_cast<size_t>(status.game_mode)) continue;
      ++matches;
      result.query = query;
      result.accepted = application && actual && query.original != query.returned;
      if (entry.source == Source::FFX && application && actual) {
        result.ffx_range = ProjectFfxRatioRange(output, entry.ffx_maximum);
      }
    }
    return matches == 1 ? result : SizeCapability{};
  }
  return {};
}

inline void ObserveEvaluation(const Binding& binding, const NVSDK_NGX_Parameter* parameters,
                              NVSDK_NGX_Result result, int64_t evaluated_ns = 0) {
  if (binding.token == 0) return;
  auto current = binding;
  // A creation extent may be a dynamic upper bound. Never combine one
  // evaluation axis with the other axis from the create record.
  const auto render = ReadExtent(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,
                                NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height);
  current.render_confirmed = NVSDK_NGX_SUCCEED(result) && render.width && render.height
      && render.width <= binding.output_width && render.height <= binding.output_height;
  if (current.render_confirmed) {
    current.render_width = render.width;
    current.render_height = render.height;
  }
  bool changed = false;
  {
    std::unique_lock lock(observation.mutex);
    auto& status = observation.status;
    changed = status.token != current.token || status.active != NVSDK_NGX_SUCCEED(result);
    static_cast<Binding&>(status) = current;
    ++status.evaluations;
    status.last_result = static_cast<uint32_t>(result);
    status.active = NVSDK_NGX_SUCCEED(result);
    status.evaluated_ns = status.active ? evaluated_ns : 0;
    status.size_revision = sizing::state.serial.load(std::memory_order_relaxed);
    if (status.active) {
      ++status.successes;
    }
  }
  if (changed) {
    InvalidateDriverStatus();
  }
  if (NVSDK_NGX_SUCCEED(result) && (binding.requested.enabled || enabled.load())) {
    RequestDriverRefresh();
  }
}

inline void Forget(const Binding& binding) {
  if (binding.token == 0) return;
  {
    std::unique_lock lock(observation.mutex);
    if (binding.token != observation.status.token) return;
    observation.status.active = false;
  }
  InvalidateDriverStatus();
}

}  // namespace renodx::addons::dlss5::sr
