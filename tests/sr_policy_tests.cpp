/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <thread>

#include <bridge_params.hpp>
#include <sr/frame_dx11.hpp>
#include <sr/native_resolution.hpp>
#include <sr/ngx_report.hpp>
#include <sr/policy.hpp>
#include <sr/rr_observation.hpp>

#include "sr_query_size_capability_cases.hpp"
#include "sr_runtime_identity_cases.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
using renodx::addons::dlss5::bridge::OwnedParameters;

int failures = 0;

void Check(bool pass, std::string_view detail) {
  if (!pass) {
    std::cerr << "FAIL: " << detail << '\n';
    ++failures;
  }
}

int Value(const NVSDK_NGX_Parameter& parameters, const char* key) {
  int value = -1;
  return (NVSDK_NGX_SUCCEED(parameters.Get(key, &value)) ? value : -1);
}

void CheckSizeOwner() {
  namespace sizes = sr::sizing;
  using enum sr::GameMode;
  OwnedParameters map, create, other_output;
  int host = 0, module = 0, callback = 0;
  constexpr auto api = sr::Api::DX12;
  constexpr auto source = sr::Source::NATIVE;
  constexpr sr::RenderExtent display{1920, 1080};
  constexpr auto bit = 1u << static_cast<unsigned>(QUALITY);
  constexpr uintptr_t device = 9;
  sizes::Device(&host, api, device);
  sizes::Register(source, api, &module, &map, 1, &callback);
  const auto id = sizes::Begin(source, &map, nullptr, &callback);
  Check(id && !sizes::Begin(source, &create, nullptr, &callback), "only a registered map has query ownership");
  sr::enabled = true;
  sr::unified_ratio = true;
  sr::global_ratio = 5000;
  map.Set(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &callback);
  map.Set(NVSDK_NGX_Parameter_PerfQualityValue, 2);
  map.Set(NVSDK_NGX_Parameter_Width, display.width);
  map.Set(NVSDK_NGX_Parameter_Height, display.height);
  const auto native_defaults = [](auto* parameters) {
    parameters->Set(NVSDK_NGX_Parameter_OutWidth, 1280u);
    parameters->Set(NVSDK_NGX_Parameter_OutHeight, 720u);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, 960u);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, 540u);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, 1440u);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, 810u);
    return NVSDK_NGX_Result_Success;
  };
  sr::native_resolution::GetOptimalSettings(&map, native_defaults, id);
  sr::Binding binding{.token = 73, .source = source, .api = api, .render_width = 960, .render_height = 540,
                      .output_width = display.width, .output_height = display.height, .game_mode = QUALITY};
  sr::BindSizeOwner(binding, &module, device, &create);
  Check(binding.sizing.id == id && binding.sizing.separate_map, "an unambiguous separate-map query can be inspected");
  Check(!sizes::Native(api, &module, device, &create, BALANCED, {960, 540}, display).id
            && !sizes::Native(api, &module, device, &create, QUALITY, {960, 0}, display).id
            && !sizes::Native(sr::Api::DX11, &module, device, &create, QUALITY, {960, 540}, display).id,
        "a mode, API or incomplete render pair cannot borrow another query");
  create.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 960u);
  create.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 540u);
  sr::ObserveEvaluation(binding, &create, NVSDK_NGX_Result_Success, 100);
  auto status = sr::Snapshot();
  const auto read = [&] { return sr::SizingFor(status, 73, device, display, 101); };
  const auto diagnostic = read();
  Check(diagnostic.unattributed_query && diagnostic.query.size_basis_points == 5000
            && !diagnostic.modes && !diagnostic.supported_modes && !diagnostic.PreciseRange() && !diagnostic.accepted,
        "a separate-map query can describe SDK evidence without attributing capability or consumption");
  auto other = status;
  other.token = 74;
  sr::BindSizeOwner(other, &module, device, &other_output);
  Check(!sr::SizingFor(other, 74, device, display, 101).modes,
        "a second output token with equal dimensions cannot borrow the separate query");
  sr::BindSizeOwner(status, &module, device, &map);
  const auto size = read();
  Check(size.modes == bit && size.supported_modes == bit && size.accepted && !size.unattributed_query
            && size.ranges[static_cast<size_t>(QUALITY)] && size.query.size_basis_points == 5000,
        "the same SDK map and the successful subrect confirm the changed recommendation and range");
  Check(!sr::SizingFor(status, 74, device, display, 101).modes
            && !sr::SizingFor(status, 73, device + 1, display, 101).modes
            && !sr::SizingFor(status, 73, device, {1920, 1081}, 101).modes
            && !sr::SizingFor(status, 73, device, display, 300000000).modes,
        "only the same token, device, output, and recent evaluation can offer size control");
  other.render_height = 500;
  Check(!sr::SizingFor(other, 74, device, display, 101).query.size_queries,
        "a separate-map diagnostic requires a two-axis match");
  status.render_width = 1100;
  Check(read().modes && !read().accepted, "direct map evidence distinguishes support from applied size");
  sr::global_ratio = 0;
  sr::preset = sr::RECOMMENDED_PRESET;
  for (const auto profile : {BALANCED, QUALITY}) {
    map.Reset();
    map.Set(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &callback);
    map.Set(NVSDK_NGX_Parameter_Width, display.width);
    map.Set(NVSDK_NGX_Parameter_Height, display.height);
    sr::profile_mode = profile;
    // Deliberately differ from the standard fractions. The SDK's own
    // dimensions must reach Create and Evaluate unchanged.
    const auto target = profile == BALANCED ? sr::RenderExtent{1120, 630} : sr::RenderExtent{1296, 729};
    sr::native_resolution::GetOptimalSettings(&map, [&](auto* parameters) {
      Check(Value(*parameters, NVSDK_NGX_Parameter_PerfQualityValue) == static_cast<int>(profile),
            "the SDK receives the profile's native quality when the game supplies none");
      const auto result = native_defaults(parameters);
      parameters->Set(NVSDK_NGX_Parameter_OutWidth, target.width);
      parameters->Set(NVSDK_NGX_Parameter_OutHeight, target.height);
      return result;
    }, id);
    const auto suggestion = sr::SizeQuerySnapshot(source);
    Check(suggestion.native_default && suggestion.size_mode == -1 && suggestion.size_profile == profile
              && suggestion.original == target && suggestion.returned == target
              && sr::SizeQuerySnapshot(source, QUALITY).returned == size.query.returned,
          "a default recommendation does not invent a game mode or overwrite an enumerated mode");
    Check(!sizes::Native(api, &module, device, &create, UNKNOWN, target, display).id,
          "a matching extent cannot attribute a mode-less query to a different map");

    // Swap the query roles at Create just as the NGX client does.
    for (const auto input : {target, sr::RenderExtent{960, 540}}) {
      map.Set(NVSDK_NGX_Parameter_Width, input.width);
      map.Set(NVSDK_NGX_Parameter_Height, input.height);
      map.Set(NVSDK_NGX_Parameter_OutWidth, display.width);
      map.Set(NVSDK_NGX_Parameter_OutHeight, display.height);
      sr::Binding observed;
      auto* handle = reinterpret_cast<NVSDK_NGX_Handle*>(&map);
      sr::CallCreate(api, NVSDK_NGX_Feature_SuperSampling, &map, &handle, &observed, [&] {
        Check(Value(map, NVSDK_NGX_Parameter_PerfQualityValue) == -1
                  && Value(map, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance) == (input == target ? 11 : 13),
              "Recommended uses K for the submitted profile size and M if the game keeps its 1:2 input");
        return NVSDK_NGX_Result_Success;
      });
      sr::BindSizeOwner(observed, &module, device, &map);
      map.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, input.width);
      map.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, input.height);
      sr::ObserveEvaluation(observed, &map, NVSDK_NGX_Result_Success, 200);
      const auto current = sr::Snapshot();
      const auto evidence = sr::SizingFor(current, observed.token, device, display, 201);
      Check(evidence.accepted == (input == target) && evidence.mode == UNKNOWN
                && evidence.Allows(QUALITY, source) && !evidence.Allows(NATIVE_AA, source) && evidence.PreciseRange()
                && current.render_width == input.width && current.render_height == input.height
                && current.output_width == display.width && current.output_height == display.height,
            "only the two evaluated axes prove the recommendation was used within the owned SDK bounds");
      sr::Forget(observed);
    }
  }
  sr::preset = 0;
  sr::profile_mode = UNKNOWN;
  status.size_revision = sizes::state.serial.load();
  Check(read().modes, "a mode-less callback does not displace a separate explicit Quality query");
  sizes::ReleaseGetter(1);
  Check(!read().modes, "unloading the SDK revokes old sizing evidence");
  sizes::Device(&host);
  status.source = sr::Source::XESS;
  auto lease = sizes::Register(status.source, api, &module, &create);
  status.sizing = {lease->id};
  auto query = size.query;
  query.size_mode = 103;
  sizes::Complete(lease->id, query, false);
  Check(!read().supported_modes, "a later query cannot be applied retroactively to a previous evaluation");
  status.size_revision = sizes::state.serial.load();
  Check(read().supported_modes == bit && !read().modes && !read().accepted,
        "the SDK's own bounds probe cannot stand in for a game query");
  sizes::Complete(lease->id, query);
  status.size_revision = sizes::state.serial.load();
  Check(read().modes == bit && !read().accepted, "a game query can establish the entry separately");
  lease.reset();
  Check(!read().modes, "retirement revokes the context even when the output size matches");
  status.source = sr::Source::FFX;
  status.game_mode = UNKNOWN;
  status.render_width = 960;
  auto ffx = sizes::Register(status.source, api, &module, &create, 0, nullptr, {1440, 769});
  status.sizing = {ffx->id};
  Check(!sizes::Begin(status.source, nullptr, &module) && !sizes::Begin(status.source, &create, &callback)
            && !read().modes, "global and foreign FFX queries never authorize the live context");
  query.size_mode = 1;
  sizes::Complete(sizes::Begin(status.source, &create, &module), query);
  status.size_revision = sizes::state.serial.load();
  const auto ffx_mode = read();
  Check(ffx_mode.modes == bit && ffx_mode.accepted && ffx_mode.mode == UNKNOWN
            && ffx_mode.PreciseRange() == sr::QueryRatioRange{3333, 7129},
        "matched FFX exposes an exact-ratio request up to the context capacity, without inferring a dispatch mode");
  Check(sr::FfxRenderSize(sr::TargetUpscaleRatio(7129), display).height == 769
            && sr::FfxRenderSize(sr::TargetUpscaleRatio(7130), display).height == 770,
        "FFX capability uses the same two-axis truncation as the hooked query");
  status.render_height = 600;
  Check(!read().PreciseRange(), "FFX capacity cannot turn an unconfirmed render size into evidence");
  status.render_height = 540;
  query.size_mode = 2;
  sizes::Complete(ffx->id, query);
  status.size_revision = sizes::state.serial.load();
  Check(!read().modes && !read().PreciseRange(), "two modes returning the same FFX extent are ambiguous");
  auto replacement = sizes::Register(status.source, api, &module, &create);
  Check(replacement && replacement->id != ffx->id && !read().supported_modes, "the reused context has fresh evidence");
  status.sizing = {replacement->id};
  sizes::Complete(replacement->id, query);
  status.size_revision = sizes::state.serial.load();
  Check(read().modes && !read().PreciseRange(), "an absent FFX context ceiling offers no exact-ratio interval");
  sr::Forget(binding);
  sr::global_ratio = 0;
  sr::unified_ratio = false;
  sr::enabled = false;
}

void CheckRecommended() {
  using enum sr::GameMode;
  constexpr sr::Settings recommended{.enabled = true, .preset = sr::RECOMMENDED_PRESET};
  static_assert(sr::RECOMMENDED_PRESET == 100 && sr::ValidPreset(100) && !sr::ValidSdkPreset(100));
  constexpr int by_mode[] = {13, 11, 11, 12, 11, 11, 11};
  static_assert(std::size(by_mode) == sr::GAME_MODE_COUNT);
  for (size_t index = 0; index < sr::GAME_MODE_COUNT; ++index) {
    Check(sr::ResolveSettings(recommended, static_cast<sr::GameMode>(index), {600, 300}, {1200, 600}).preset
              == by_mode[index], "a real game mode wins over the render ratio");
  }
  for (int preset : {0, 10, 11, 12, 13}) {
    Check(sr::ResolveSettings({.enabled = true, .preset = preset}, PERFORMANCE).preset == preset,
          "Auto and manual presets retain their existing policy");
  }
  constexpr auto infer = [=](uint32_t width) {
    return sr::ResolveSettings(recommended, UNKNOWN, {width, width}, {1200, 1200}).preset;
  };
  constexpr sr::RenderExtent ffx_output{4096, 2160};
  constexpr auto truncated_third = sr::FfxRenderSize(sr::TargetUpscaleRatio(3333), ffx_output);
  static_assert(truncated_third == sr::RenderExtent{1365, 720});
  static_assert(sr::ResolveSettings(recommended, UNKNOWN, truncated_third, ffx_output).preset == 12);
  static_assert(sr::ResolveSettings(recommended, UNKNOWN, {1364, 1364}, {4096, 4096}).preset == 0);
  static_assert(infer(399) == 0 && infer(400) == 12 && infer(499) == 12 && infer(500) == 13);
  static_assert(sr::QualityFromDimensions(1608, 904, 3840, 2160) == 0);
  static_assert(sr::ResolveSettings(recommended, UNKNOWN, {1608, 904}, {3840, 2160}).preset == 13);
  static_assert(infer(647) == 13 && infer(648) == 11 && infer(1200) == 11 && infer(1201) == 0);
  Check(!sr::ResolveSettings(recommended, UNKNOWN).preset
            && !sr::ResolveSettings(recommended, UNKNOWN, {960, 720}, {1920, 1080}).preset
            && !sr::ResolveSettings(recommended, UNKNOWN, {1200, 800}, {1920, 1080}).preset
            && !sr::ResolveSettings({.preset = 100}, PERFORMANCE).preset,
        "missing, nonuniform and disabled inputs cannot supply a model");
  sr::FrameDx11 frame{.render_width = 960, .render_height = 540, .output_width = 1920, .output_height = 1080};
  Check(sr::ResolveFrameSettings(recommended, frame).preset == 13, "a fixed 1:2 temporal input selects M");
  frame.dynamic_resolution = true;
  Check(!sr::ResolveFrameSettings(recommended, frame).preset, "a dynamic subrect is not a stable ratio");
  frame.game_mode = ULTRA_PERFORMANCE;
  Check(sr::ResolveFrameSettings(recommended, frame).preset == 12, "a dynamic stream can still have a real mode");

  sr::enabled = true;
  sr::preset = sr::RECOMMENDED_PRESET;
  OwnedParameters parameters;
  auto* handle = reinterpret_cast<NVSDK_NGX_Handle*>(&parameters);
  constexpr auto DLSS = NVSDK_NGX_Feature_SuperSampling;
  constexpr auto MODE = NVSDK_NGX_Parameter_PerfQualityValue;
  constexpr auto HINT = NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance;
  sr::Binding binding;
  parameters.Set(HINT, 10u);
  parameters.Set(NVSDK_NGX_Parameter_Width, 640u);
  parameters.Set(NVSDK_NGX_Parameter_Height, 360u);
  parameters.Set(NVSDK_NGX_Parameter_OutWidth, 1920u);
  parameters.Set(NVSDK_NGX_Parameter_OutHeight, 1080u);
  sr::ApplySettings(&parameters, sr::ReadSettings());
  Check(Value(parameters, HINT) == 10, "the raw recommendation is never an SDK preset");
  sr::CallCreate(sr::Api::VULKAN, DLSS, &parameters, &handle, &binding, [&] {
    Check(Value(parameters, MODE) == -1 && Value(parameters, HINT) == 12,
          "a missing mode allows a fixed 1:3 input to suggest L without inventing a mode");
    return NVSDK_NGX_Result_Success;
  });
  Check(binding.create_quality == -1 && binding.create_preset == -1 && Value(parameters, HINT) == 10,
        "the active key is unknown and the original map is restored");
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 1u);
  sr::CallCreate(sr::Api::DX11, DLSS, &parameters, &handle, &binding, [&] {
    Check(Value(parameters, HINT) == 10, "a dynamic capacity cannot decide a missing mode");
    return NVSDK_NGX_Result_Success;
  });
  parameters.Set(MODE, NVSDK_NGX_PerfQuality_Value_MaxPerf);
  sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &binding, [&] {
    Check(Value(parameters, MODE) == 0 && Value(parameters, HINT) == 13
              && Value(parameters, NVSDK_NGX_Parameter_OutWidth) == 1920
              && Value(parameters, NVSDK_NGX_Parameter_Width) == 640,
          "native Performance selects M even with 1:3 dimensions");
    return NVSDK_NGX_Result_Success;
  });
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 500u);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 300u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto status = sr::Snapshot();
  Check(status.active && !status.pending && status.requested == recommended && status.create_preset == 13
            && status.ngx_preset == -1 && status.render_width == 500 && Value(parameters, HINT) == 10,
        "render changes preserve the creation hint, distinct from the request and the SDK report");
  sr::Forget(binding);
  {
    const sr::SourceScope scope(sr::Source::XESS, recommended, UINT32_MAX, {}, frame.game_mode);
    sr::ApplySettings(&parameters, sr::ResolveFrameSettings(recommended, frame));
    sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &binding, [&] {
      Check(Value(parameters, HINT) == 12, "the translated mode owns the hint prepared before scratch");
      return NVSDK_NGX_Result_Success;
    });
    Check(binding.requested == recommended && binding.create_preset == 12 && binding.game_mode == ULTRA_PERFORMANCE,
          "the dimension-derived NGX quality cannot replace the true XeSS mode");
  }
  sr::enabled = false;
  sr::preset = 0;
}
}  // namespace

int main() {
  sr_runtime_identity_cases::Run(Check);
  OwnedParameters parameters;
  parameters.Set(NVSDK_NGX_Parameter_PerfQualityValue, 2);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, 10u);
  parameters.Set(NVSDK_NGX_Parameter_Width, 1280u);
  parameters.Set(NVSDK_NGX_Parameter_Height, 720u);
  parameters.Set(NVSDK_NGX_Parameter_OutWidth, 1920u);
  parameters.Set(NVSDK_NGX_Parameter_OutHeight, 1080u);
  auto* handle = reinterpret_cast<NVSDK_NGX_Handle*>(&parameters);
  using enum sr::Source;
  constexpr auto DLSS = NVSDK_NGX_Feature_SuperSampling;
  constexpr auto HINT = NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality;
  constexpr auto MODE = NVSDK_NGX_Parameter_PerfQualityValue;
  sr::Binding binding;
  int calls = 0;
  const auto original = [&] {
    ++calls;
    Check(Value(parameters, HINT) == 10 && Value(parameters, MODE) == 2, "pass-through preserves game settings");
    return NVSDK_NGX_Result_Success;
  };
  Check(sr::ReadSettings() == sr::Settings{}, "native defaults");
  sr::CallCreate(sr::Api::DX11, DLSS, &parameters, &handle, &binding, original);
  Check(calls == 1 && binding.token != 0 && binding.api == sr::Api::DX11 && !sr::Snapshot().active,
        "successful create is not an evaluation");
  Check(Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == -1,
        "disabled policy never materializes absent hints");
  sr::preset = 8;
  Check(sr::ReadSettings() == sr::Settings{} && !sr::ValidPreset(8), "invalid input cannot become an override");
  sr::enabled = true;
  sr::preset = 11;
  const auto requested = sr::ReadSettings();
  Check(requested == sr::Settings{.enabled = true, .preset = 11}, "only the model hint is requested at creation");
  sr::Binding ignored;
  sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_FrameGeneration, &parameters, &handle, &ignored, original);
  sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_Reserved18, &parameters, &handle, &ignored, original);
  Check(sr::ReadRrRequest(&parameters).preset == -1, "RR never inherits a SuperSampling model hint");
  constexpr auto RR_HINT = NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality;
  parameters.Set(RR_HINT, 5u);
  sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_RayReconstruction, &parameters, &handle, &ignored, original);
  const auto rr = sr::ReadRrRequest(&parameters);
  Check(rr.game_mode == sr::GameMode::QUALITY && rr.preset == 5 && Value(parameters, RR_HINT) == 5,
        "a game RR preset remains read-only and distinct from the SR preset");
  sr::CallCreate(sr::Api::DX12, DLSS, nullptr, &handle, &ignored, original);
  sr::ObserveEvaluation(ignored, &parameters, NVSDK_NGX_Result_Success);
  Check(calls == 5 && ignored.token == 0 && sr::Snapshot().evaluations == 0,
        "unregistered, DirectCall, FG, RR and NR cannot claim SR");

  const auto override_seen = [&] {
    ++calls;
    Check(Value(parameters, MODE) == 2 && Value(parameters, HINT) == 11,
          "real create sees the game's original mode and the selected model hint");
    Check(Value(parameters, NVSDK_NGX_Parameter_OutWidth) == 1920 && Value(parameters, NVSDK_NGX_Parameter_Width) == 1280,
          "the preset does not replace the game's dimensions");
    return NVSDK_NGX_Result_Success;
  };
  sr::CallCreate(sr::Api::VULKAN, DLSS, &parameters, &handle, &ignored, [&] {
    override_seen();
    return NVSDK_NGX_Result_Fail;
  });
  Check(ignored.token == 0 && calls == 6 && Value(parameters, HINT) == 10 && Value(parameters, MODE) == 2,
        "failed create restores overrides without a retry or a new token");
  sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &binding, override_seen);
  Check(calls == 7 && Value(parameters, HINT) == 10 && Value(parameters, MODE) == 2,
        "native SR preserves the game's map on success");
  Check(Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == 0,
        "missing hint returns to SDK Default after the override");
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 1152u);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 648u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto native = sr::Snapshot();
  Check(native.active && !native.pending && native.source == NATIVE && native.create_quality == 2
            && native.game_mode == sr::GameMode::QUALITY && native.render_confirmed
            && native.create_preset == 11 && native.evaluations == 1 && native.successes == 1
            && native.render_width == 1152 && native.render_height == 648
            && native.output_width == 1920 && native.output_height == 1080,
        "actual active rect and creation input belong to the evaluated handle");
  sr::enabled = false;
  const auto pending = sr::Snapshot();
  Check(pending.active && pending.pending && pending.create_preset == 11, "disabling native settings needs a rebuild");

  uint32_t ffx = 0;
  uint32_t xess = 0;
  for (const auto source : {FFX, XESS}) {
    const auto game_mode = (source == FFX ? sr::GameMode::UNKNOWN : sr::GameMode::ULTRA_QUALITY_PLUS);
    const sr::SourceScope scope(source, requested, UINT32_MAX, {}, game_mode);
    sr::ApplySettings(&parameters, requested);
    sr::Binding translated;
    sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &translated, override_seen);
    sr::ObserveEvaluation(translated, &parameters, NVSDK_NGX_Result_Success);
    sr::Forget(binding);
    binding = translated;
    const auto current = sr::Snapshot();
    ffx += current.source == FFX;
    xess += current.source == XESS;
    Check(current.active && current.source == source && current.game_mode == game_mode && current.create_quality == 2
              && current.create_preset == 11 && current.requested == requested,
          "translated dispatch keeps its own snapshot and survives stale release at the same address");
  }
  Check(sr::SourceScope::current == nullptr && calls == 9 && sr::Snapshot().successes == 3,
        "translation ends with one evaluation per dispatch");
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Fail);
  Check(!sr::Snapshot().active && sr::Snapshot().evaluations == 4 && sr::Snapshot().successes == 3,
        "failed evaluation is not an active SR result");
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  sr::Forget(binding);
  const auto released = sr::Snapshot();
  Check(!released.active && !released.pending, "release invalidates runtime and pending state");
  sr::enabled = true;
  parameters.Reset();
  sr::CallCreate(sr::Api::VULKAN, DLSS, &parameters, &handle, &binding, [&] {
    Check(Value(parameters, MODE) == -1 && Value(parameters, HINT) == 11,
          "a missing mode remains absent under an explicit hint");
    return NVSDK_NGX_Result_Success;
  });
  Check(binding.api == sr::Api::VULKAN && binding.game_mode == sr::GameMode::UNKNOWN
            && binding.create_quality == -1 && binding.create_preset == -1
            && Value(parameters, MODE) == -1,
        "missing quality cannot be reported as a confirmed mode or active hint");

  parameters.Set(MODE, 1);
  parameters.Set(NVSDK_NGX_Parameter_Width, 1920u);
  parameters.Set(NVSDK_NGX_Parameter_Height, 1080u);
  parameters.Set(NVSDK_NGX_Parameter_OutWidth, 3840u);
  parameters.Set(NVSDK_NGX_Parameter_OutHeight, 2160u);
  sr::global_ratio = 7500;
  sr::unified_ratio = true;
  sr::CallCreate(sr::Api::DX11, DLSS, &parameters, &handle, &binding, [&] {
    Check(Value(parameters, MODE) == 1 && Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == 11,
          "an explicit unified ratio preserves the game's Balanced mode and permits the model override");
    return NVSDK_NGX_Result_Success;
  });
  Check(binding.create_quality == 1 && binding.game_mode == sr::GameMode::BALANCED && binding.create_preset == 11,
        "Balanced belongs to this creation independently of the menu ratio");
  sr::unified_ratio = false;
  sr::global_ratio = 0;
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 1600u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto partial = sr::Snapshot();
  Check(!partial.render_confirmed && partial.render_width == 1920 && partial.render_height == 1080 && !partial.pending,
        "a partial evaluation rectangle neither confirms nor mixes in a creation dimension");
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 900u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto complete = sr::Snapshot();
  Check(complete.render_confirmed && complete.render_width == 1600 && complete.render_height == 900,
        "both evaluation dimensions confirm the actual frame input");
  sr::Forget(binding);
  parameters.Reset();

  {
    OwnedParameters legacy;
    legacy.Set(NVSDK_NGX_EParameter_PerfQualityValue, 1);
    legacy.Set(NVSDK_NGX_EParameter_Width, 1920u);
    legacy.Set(NVSDK_NGX_EParameter_Height, 1080u);
    legacy.Set(NVSDK_NGX_EParameter_OutWidth, 3840u);
    legacy.Set(NVSDK_NGX_EParameter_OutHeight, 2160u);
    const auto record = [&] {
      sr::Binding result;
      sr::CallCreate(sr::Api::DX12, DLSS, &legacy, &handle, &result, [] { return NVSDK_NGX_Result_Success; });
      return result;
    };
    auto encoded = record();
    Check(encoded.game_mode == sr::GameMode::BALANCED && encoded.render_width == 1920 && encoded.render_height == 1080
              && encoded.output_width == 3840 && encoded.output_height == 2160 && !encoded.render_confirmed
              && Value(legacy, NVSDK_NGX_Parameter_OutWidth) == -1,
          "native encoded creation dimensions are read without writing named keys");
    legacy.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 1600u);
    legacy.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 900u);
    sr::ObserveEvaluation(encoded, &legacy, NVSDK_NGX_Result_Success);
    const auto observed = sr::Snapshot();
    Check(observed.render_confirmed && observed.render_width == 1600 && observed.render_height == 900,
          "an encoded output bounds the evaluated subrect");
    sr::Forget(encoded);
    legacy.Set(NVSDK_NGX_Parameter_Width, 1280u);
    legacy.Set(NVSDK_NGX_Parameter_OutHeight, 1080u);
    const auto mixed = record();
    Check(!mixed.render_width && !mixed.render_height && !mixed.output_width && !mixed.output_height,
          "a partial named pair cannot be filled from encoded dimensions");
    legacy.Set(NVSDK_NGX_Parameter_Height, 720u);
    legacy.Set(NVSDK_NGX_Parameter_OutWidth, 1920u);
    const auto named = record();
    Check(named.render_width == 1280 && named.render_height == 720 && named.output_width == 1920 && named.output_height == 1080,
          "complete named pairs take precedence over older encoded dimensions");
  }

  constexpr auto MODEL_K = "[NGXOverrideStatusCallback:1] Feature [SuperSampling] Override Reported: ModelPreset, "
                           "Value: 11, Requested: Yes, Applied: No, Is Latest: No\r\n";
  constexpr auto MODEL_M = "Feature [SuperSampling] Override Reported: ModelPreset, "
                           "Value: 13, Requested: Yes, Applied: Yes, Is Latest: No";
  const auto log = [](const char* message, NVSDK_NGX_Feature source = NVSDK_NGX_Feature_Reserved_Core) {
    sr::ReceiveNgxLog(message, NVSDK_NGX_LOGGING_LEVEL_ON, source);
  };
  parameters.Set(MODE, 2);
  const auto create = [&](auto emit) {
    sr::Binding response;
    sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &response, [&] {
      emit();
      return NVSDK_NGX_Result_Success;
    });
    return response;
  };
  log(MODEL_M);
  const auto silent = create([&] {
    log(nullptr);
    log(MODEL_K, DLSS);
    log("Feature [RayReconstruction] Override Reported: ModelPreset, Value: 13, Requested: Yes, Applied: Yes");
    log("(Quality) Using App hint Preset K", DLSS);
    std::thread([&] { log(MODEL_M); }).join();
  });
  Check(silent.create_preset == 11 && silent.ngx_preset == -1 && !silent.ngx_preset_override,
        "hints, another thread, wrong component, and earlier reports cannot establish this model");
  const auto confirmed = create([&] {
    log(MODEL_K);
    const auto nested = create([&] { log(MODEL_M); });
    Check(nested.ngx_preset == 13 && nested.ngx_preset_override && nested.create_preset == 11,
          "the nested SR call owns only its explicit override");
    sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_RayReconstruction, &parameters, &handle, &ignored, [&] {
      log(MODEL_M);
      return NVSDK_NGX_Result_Success;
    });
    log(MODEL_K);
  });
  log(MODEL_M);
  sr::ObserveEvaluation(confirmed, &parameters, NVSDK_NGX_Result_Success);
  const auto evaluated = sr::Snapshot();
  Check(evaluated.token == confirmed.token && evaluated.ngx_preset == 11 && !evaluated.ngx_preset_override,
        "a duplicate Core report without an override belongs to the evaluated handle");
  for (const auto* other : {MODEL_M,
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 11, Requested: Yes, Applied: Yes",
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 11, Requested: Yes, Applied: Nonsense",
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 0, Requested: Yes, Applied: No",
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 11, Requested: No, Applied: No"}) {
    const auto ambiguous = create([&] {
      log(MODEL_K);
      log(other);
      log(MODEL_K);
    });
    Check(ambiguous.ngx_preset == -1 && !ambiguous.ngx_preset_override,
          "malformed, conflicting or unconfirmed reports remain unknown");
  }
  sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &ignored, [&] {
    log(MODEL_M);
    return NVSDK_NGX_Result_Fail;
  });
  const auto reused = create([] {});
  sr::ObserveEvaluation(reused, &parameters, NVSDK_NGX_Result_Success);
  Check(ignored.token == 0 && ignored.ngx_preset == -1 && sr::Snapshot().ngx_preset == -1,
        "neither a previous handle generation nor a failed creation leaks into the next result");
  {
    namespace resolution = sr::native_resolution;
    OwnedParameters query;
    void* const address = &parameters;
    constexpr auto SR_CALLBACK_KEY = NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback;
    constexpr auto LEGACY_CALLBACK_KEY = NVSDK_NGX_EParameter_DLSSOptimalSettingsCallback;
    query.Set(SR_CALLBACK_KEY, address);
    Check(resolution::Callback(&query) == address, "discover the public SR callback");
    query.Set(LEGACY_CALLBACK_KEY, static_cast<void*>(&query));
    Check(!resolution::Callback(&query), "conflicting public and encoded callbacks are ambiguous");
    query.Set(LEGACY_CALLBACK_KEY, address);
    Check(resolution::Callback(&query) == address, "the same callback may have two names");
    query.Set(NVSDK_NGX_Parameter_DLSSDOptimalSettingsCallback, address);
    Check(!resolution::Callback(&query), "reject an ambiguous Ray Reconstruction entry point");

    constexpr auto MIN_WIDTH = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width;
    constexpr auto MIN_HEIGHT = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height;
    constexpr auto MAX_WIDTH = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width;
    constexpr auto MAX_HEIGHT = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height;
    struct Query {
      int mode = 0;
      sr::RenderExtent original{1920, 1080};
      sr::RenderExtent minimum{1280, 720};
      sr::RenderExtent maximum{3200, 1800};
      bool legacy = false;
      bool fail = false;
      bool explicit_zero = false;
      bool missing = false;
      bool alternate = false;
      int supplied = -1;
    };
    const auto run_query = [&](const Query& input) {
      query.Reset();
      const auto* width = (input.legacy ? NVSDK_NGX_EParameter_Width : NVSDK_NGX_Parameter_Width);
      const auto* height = (input.legacy ? NVSDK_NGX_EParameter_Height : NVSDK_NGX_Parameter_Height);
      const auto* mode = (input.legacy ? NVSDK_NGX_EParameter_PerfQualityValue : MODE);
      const auto* out_width = (input.legacy ? NVSDK_NGX_EParameter_OutWidth : NVSDK_NGX_Parameter_OutWidth);
      const auto* out_height = (input.legacy ? NVSDK_NGX_EParameter_OutHeight : NVSDK_NGX_Parameter_OutHeight);
      query.Set(input.legacy ? LEGACY_CALLBACK_KEY : SR_CALLBACK_KEY, address);
      query.Set(width, 3840u);
      query.Set(height, 2160u);
      if (!input.missing) query.Set(mode, input.mode);
      if (input.alternate) query.Set(input.legacy ? MODE : NVSDK_NGX_EParameter_PerfQualityValue, input.mode);
      const auto game_mode = input.missing ? -1 : input.mode;
      int queries = 0;
      const auto expected = (input.fail ? NVSDK_NGX_Result_FAIL_InvalidParameter : NVSDK_NGX_Result_Success);
      const auto result = resolution::GetOptimalSettings(&query, [&](NVSDK_NGX_Parameter* map) {
        ++queries;
        const bool view = input.supplied >= 0;
        Check((map != &query) == view && Value(*map, width) == 3840 && Value(*map, height) == 2160
                  && Value(*map, mode) == (view ? input.supplied : game_mode),
              "the SDK receives the original dimensions and only a missing quality uses a call-local view");
        if (view) {
          unsigned encoded = UINT32_MAX;
          Check(NVSDK_NGX_SUCCEED(map->Get(NVSDK_NGX_EParameter_PerfQualityValue, &encoded))
                    && encoded == static_cast<unsigned>(input.supplied) && Value(*map, MODE) == input.supplied
                    && Value(query, MODE) == -1 && Value(query, NVSDK_NGX_EParameter_PerfQualityValue) == -1,
                "both quality names exist only inside the callback");
          map->Set(NVSDK_NGX_Parameter_PerfQualityValue, 0);
          map->Set(NVSDK_NGX_EParameter_PerfQualityValue, 0u);
          map->Set(NVSDK_NGX_EParameter_RTXValue, 1);
          Check(Value(query, NVSDK_NGX_EParameter_RTXValue) == 1,
                "the adjacent encoded key is forwarded to the SDK-owned map");
        }
        map->Set(out_width, input.original.width);
        map->Set(out_height, input.original.height);
        map->Set(NVSDK_NGX_Parameter_Sharpness, .375f);
        const auto set_bound = [&](const char* key, uint32_t value) {
          if (value || input.explicit_zero) {
            map->Set(key, value);
          }
        };
        set_bound(MIN_WIDTH, input.minimum.width);
        set_bound(MIN_HEIGHT, input.minimum.height);
        set_bound(MAX_WIDTH, input.maximum.width);
        set_bound(MAX_HEIGHT, input.maximum.height);
        return expected;
      });
      Check(queries == 1 && result == expected && Value(query, mode) == game_mode
                && Value(query, input.legacy ? MODE : NVSDK_NGX_EParameter_PerfQualityValue) == (input.alternate ? input.mode : -1)
                && resolution::Callback(&query) == address, "one SDK query preserves its result, mode and callback");
      const auto preserved = [&](const char* key, uint32_t value) {
        return Value(query, key) == (value || input.explicit_zero ? static_cast<int>(value) : -1);
      };
      float sharpness = 0.f;
      Check(preserved(MIN_WIDTH, input.minimum.width) && preserved(MIN_HEIGHT, input.minimum.height)
                && preserved(MAX_WIDTH, input.maximum.width) && preserved(MAX_HEIGHT, input.maximum.height)
                && NVSDK_NGX_SUCCEED(query.Get(NVSDK_NGX_Parameter_Sharpness, &sharpness)) && sharpness == .375f,
            "DRS bounds and sharpness stay exactly as returned by the SDK, including absent fields");
      sr::RenderExtent returned{};
      Check(NVSDK_NGX_SUCCEED(query.Get(out_width, &returned.width))
                && NVSDK_NGX_SUCCEED(query.Get(out_height, &returned.height)), "the game can read its recommendation");
      // Mirror the NGX helper: the game first reads the recommendation,
      // then uses that value as the fallback for each absent dynamic axis.
      if (NVSDK_NGX_SUCCEED(result)) {
        auto maximum = returned;
        auto minimum = returned;
        query.Get(MAX_WIDTH, &maximum.width);
        query.Get(MAX_HEIGHT, &maximum.height);
        query.Get(MIN_WIDTH, &minimum.width);
        query.Get(MIN_HEIGHT, &minimum.height);
        const auto expected_range = [&](sr::RenderExtent bound) {
          if (!input.explicit_zero) {
            if (!bound.width) {
              bound.width = input.original.width;
            }
            if (!bound.height) {
              bound.height = input.original.height;
            }
          }
          return bound;
        };
        Check(minimum == expected_range(input.minimum) && maximum == expected_range(input.maximum),
              "the helper exposes the game's original dynamic range without widening or fixing it");
      }
      return returned;
    };

    constexpr sr::RenderExtent PERFORMANCE{1920, 1080};
    constexpr sr::RenderExtent BALANCED{2227, 1253};
    constexpr sr::RenderExtent QUALITY{2560, 1440};
    constexpr sr::RenderExtent UNIFIED{2880, 1620};
    const Query balanced{.mode = 1, .original = BALANCED};
    const Query quality{.mode = 2, .original = QUALITY};
    const auto previous = sr::SizeQuerySnapshot(NATIVE).size_queries;
    sr::game_ratios[static_cast<size_t>(sr::GameMode::PERFORMANCE)] = 6667;
    sr::game_ratios[static_cast<size_t>(sr::GameMode::QUALITY)] = 5000;
    sr::global_ratio = 7500;
    sr::enabled = false;
    Check(run_query({}) == PERFORMANCE && sr::SizeQuerySnapshot(NATIVE).size_queries == previous,
          "disabled policy passes through without recording");
    sr::enabled = true;
    Check(run_query(balanced) == BALANCED, "an unset Balanced ratio keeps the vendor recommendation");
    const auto unmodified = sr::SizeQuerySnapshot(NATIVE);
    Check(unmodified.size_queries == previous + 1 && unmodified.size_mode == 1
              && !unmodified.size_basis_points && unmodified.original == BALANCED && unmodified.returned == BALANCED,
          "enabled observation includes unmodified game queries");
    Check(run_query(quality) == PERFORMANCE && run_query({}) == QUALITY,
          "a menu querying different modes uses each mode's own ratio");
    const auto observed = sr::SizeQuerySnapshot(NATIVE);
    Check(observed.size_mode == 0 && observed.size_basis_points == 6667 && !observed.size_unified
              && observed.output == sr::RenderExtent{3840, 2160}
              && observed.minimum == sr::RenderExtent{1280, 720} && observed.maximum == sr::RenderExtent{3200, 1800}
              && observed.original == PERFORMANCE && observed.returned == QUALITY,
          "the original, recommended and dynamic sizes remain distinct");
    const auto prior_quality = sr::SizeQuerySnapshot(NATIVE, sr::GameMode::QUALITY);
    Check(prior_quality.size_mode == 2 && prior_quality.size_basis_points == 5000
              && prior_quality.original == QUALITY && prior_quality.returned == PERFORMANCE,
          "a later Performance query cannot overwrite the game's Quality record");
    sr::unified_ratio = true;
    Check(run_query(quality) == UNIFIED && run_query(balanced) == UNIFIED && run_query({}) == UNIFIED
              && sr::SizeQuerySnapshot(NATIVE, sr::GameMode::BALANCED).size_unified,
          "only the explicit unified setting applies a single ratio across game modes");
    const auto valid_queries = sr::SizeQuerySnapshot(NATIVE).size_queries;
    Check(run_query({.mode = 99}) == PERFORMANCE && run_query({.fail = true}) == PERFORMANCE
              && run_query({.original = {4096, 1080}}) == sr::RenderExtent{4096, 1080}
              && sr::SizeQuerySnapshot(NATIVE).size_queries == valid_queries,
          "unknown modes, SDK errors and invalid answers cannot report a successful override");
    sr::global_ratio = 0;
    Check(run_query(quality) == QUALITY, "a blank unified ratio leaves the SDK answer intact");
    constexpr sr::RenderExtent DISPLAY{3840, 2160};
    const Query provider_default{.missing = true};
    Check(run_query(provider_default) == PERFORMANCE, "upgrading alone does not arm a recommendation");
    for (const auto profile : {sr::GameMode::BALANCED, sr::GameMode::QUALITY}) {
      sr::profile_mode = profile;
      const auto expected = profile == sr::GameMode::BALANCED ? sr::RenderExtent{2240, 1260} : sr::RenderExtent{2592, 1458};
      const int supplied = static_cast<int>(profile);
      const Query automatic{.original = expected, .missing = true, .supplied = supplied};
      Check(run_query({}) == PERFORMANCE && run_query(quality) == QUALITY
                && run_query({.mode = 5, .original = DISPLAY, .maximum = DISPLAY}) == DISPLAY
                && run_query({.mode = 99}) == PERFORMANCE
                && run_query({.missing = true, .alternate = true}) == PERFORMANCE,
            "game Performance, Quality, DLAA and other explicit keys all beat a profile suggestion");
      Check(run_query(automatic) == expected
                && run_query({.original = expected, .legacy = true, .missing = true, .supplied = supplied}) == expected
                && !sr::requested_mode && !sr::global_ratio && sr::AllowsTemporalInput(false) && sr::AllowPresentDlaa(),
            "a mode-less callback answers the profile inside the SDK range without changing other input requests");
      Check(run_query({.maximum = PERFORMANCE, .missing = true, .supplied = supplied}) == PERFORMANCE
                && run_query({.minimum = {}, .missing = true, .supplied = supplied}) == PERFORMANCE
                && run_query({.fail = true, .missing = true, .supplied = supplied}) == PERFORMANCE,
            "a failed or bounded query cannot be forced to use a profile");
      sr::requested_mode = 1;
      Check(run_query({.missing = true, .supplied = 0}) == PERFORMANCE,
            "an explicit Performance request wins over the profile");
      sr::requested_mode = static_cast<uint32_t>(sr::GameMode::ULTRA_QUALITY_PLUS) + 1;
      Check(run_query(provider_default) == PERFORMANCE, "a XeSS-only request is never passed to NGX");
      sr::requested_mode = 0;
      sr::global_ratio = 7500;
      Check(run_query({.original = QUALITY, .missing = true, .supplied = 2}) == UNIFIED
                && run_query({.original = QUALITY, .maximum = QUALITY, .missing = true, .supplied = 2}) == QUALITY,
            "an exact ratio uses the SDK's quality range without widening it");
      sr::global_ratio = 0;
      Check(run_query(automatic) == expected, "restoring Auto releases the override at the next SDK query");
    }
    sr::profile_mode = sr::GameMode::UNKNOWN;
    sr::unified_ratio = false;
    Check(run_query({.legacy = true}) == QUALITY && Value(query, NVSDK_NGX_Parameter_OutWidth) == -1,
          "legacy encoded fields retain the per-mode setting and do not materialize named outputs");
    for (const auto& incomplete : {Query{.minimum = {}, .maximum = {}}, Query{.maximum = {}}, Query{.minimum = {}},
                                   Query{.minimum = {0, 720}}, Query{.minimum = {1280, 0}},
                                   Query{.maximum = {3200, 0}}, Query{.maximum = {0, 1800}},
                                   Query{.minimum = {}, .maximum = {}, .legacy = true},
                                   Query{.minimum = {1280, 0}, .explicit_zero = true}}) {
      const auto count = sr::SizeQuerySnapshot(NATIVE).size_queries;
      Check(run_query(incomplete) == PERFORMANCE, "missing or zero bounds keep the vendor recommendation");
      const auto unchanged = sr::SizeQuerySnapshot(NATIVE);
      Check(unchanged.size_queries == count + 1 && unchanged.original == PERFORMANCE && unchanged.returned == PERFORMANCE
                && unchanged.minimum == incomplete.minimum && unchanged.maximum == incomplete.maximum,
            "query history reports only supplied axes and no effective size change");
    }
    Check(run_query({.minimum = PERFORMANCE, .maximum = PERFORMANCE}) == PERFORMANCE
              && run_query({.maximum = {3200, 1439}}) == PERFORMANCE
              && run_query({.maximum = {2559, 1800}}) == PERFORMANCE
              && run_query({.maximum = {4096, 2160}}) == PERFORMANCE
              && run_query({.minimum = QUALITY, .maximum = PERFORMANCE}) == PERFORMANCE
              && run_query({.mode = 2, .original = QUALITY, .minimum = {1921, 1080}}) == QUALITY,
          "fixed, malformed or exceeded bounds preserve the entire original recommendation");
    Check(run_query({.maximum = QUALITY}) == QUALITY && run_query(balanced) == BALANCED,
          "inclusive bounds permit their exact endpoint without changing the next mode");

    const auto request = [](sr::GameMode mode) {
      sr::requested_mode = static_cast<uint32_t>(mode) + 1;
      Check(sr::RequestedMode() == mode, "the requested mode is independent of the game mode");
    };
    sr::global_ratio = 5000;
    Check(sr::RequestedMode() == sr::GameMode::UNKNOWN && sr::AllowPresentDlaa(),
          "following the game ignores inactive global and per-mode ratios at Present");
    request(sr::GameMode::QUALITY);
    Check(run_query(balanced) == PERFORMANCE && !sr::AllowPresentDlaa(),
          "an explicit mode selects its own saved ratio, including for a different game mode");
    const auto redirected = sr::SizeQuerySnapshot(NATIVE, sr::GameMode::BALANCED);
    Check(redirected.size_mode == 1 && redirected.size_requested == sr::GameMode::QUALITY
              && redirected.original == BALANCED && redirected.returned == PERFORMANCE && redirected.size_basis_points == 5000,
          "the receipt keeps the actual SDK mode, requested mode and dimensions separate");
    sr::game_ratios[static_cast<size_t>(sr::GameMode::QUALITY)] = 10000;
    Check(sr::AllowPresentDlaa(), "an explicit per-mode 100% overrides a non-native mode at Present");
    sr::game_ratios[static_cast<size_t>(sr::GameMode::QUALITY)] = 0;
    Check(run_query(balanced) == QUALITY && run_query({.legacy = true}) == QUALITY
              && run_query({.maximum = PERFORMANCE}) == PERFORMANCE && run_query({.minimum = {}}) == PERFORMANCE
              && run_query({.fail = true}) == PERFORMANCE && run_query({.mode = 99}) == PERFORMANCE,
          "mode defaults honor both SDK key styles, failures and the original dynamic range");
    constexpr sr::RenderExtent DRIVER_QUALITY{2500, 1400};
    Check(run_query({.mode = 2, .original = DRIVER_QUALITY}) == DRIVER_QUALITY && !sr::AllowPresentDlaa(),
          "an already matching mode retains the exact SDK recommendation");
    request(sr::GameMode::BALANCED);
    Check(run_query(quality) == BALANCED, "Balanced uses the DLSS scale when no explicit ratio is configured");
    request(sr::GameMode::ULTRA_PERFORMANCE);
    Check(run_query(quality) == sr::RenderExtent{1280, 720}, "Ultra Performance uses one third per axis");
    request(sr::GameMode::ULTRA_QUALITY_PLUS);
    Check(run_query(quality) == QUALITY && !sr::AllowPresentDlaa(), "no invented native Ultra Quality+ recommendation");
    request(sr::GameMode::NATIVE_AA);
    Check(sr::AllowPresentDlaa() && run_query({.maximum = {3840, 2160}}) == sr::RenderExtent{3840, 2160}
              && run_query(quality) == QUALITY, "DLAA requires an SDK range that includes native resolution");
    sr::game_ratios[static_cast<size_t>(sr::GameMode::NATIVE_AA)] = 7500;
    Check(!sr::AllowPresentDlaa() && run_query(quality) == UNIFIED, "an explicit lower ratio overrides native AA");
    sr::unified_ratio = true;
    sr::global_ratio = 0;
    Check(sr::AllowPresentDlaa(), "an inactive per-mode ratio cannot veto an explicit DLAA request");
    request(sr::GameMode::PERFORMANCE);
    Check(!sr::AllowPresentDlaa() && run_query(quality) == PERFORMANCE,
          "an empty global override uses the requested mode, not its inactive per-mode ratio");
    sr::global_ratio = 10000;
    Check(sr::AllowPresentDlaa() && run_query({.maximum = {3840, 2160}}) == sr::RenderExtent{3840, 2160},
          "a unified 100% override permits a final native-size pass");
    sr::global_ratio = 3000;
    Check(!sr::AllowPresentDlaa() && run_query(quality) == QUALITY, "an invalid override does not retarget the SDK");
    sr::global_ratio = 5000;
    sr::requested_mode = 8;
    Check(sr::RequestedMode() == sr::GameMode::UNKNOWN && !sr::AllowPresentDlaa() && run_query(quality) == QUALITY,
          "an invalid request cannot select a mode or redirect a size query");
    sr::requested_mode = 0;
    Check(!sr::AllowPresentDlaa(), "following the game respects an active low global ratio");
    sr::global_ratio = 0;
    Check(sr::AllowPresentDlaa() && sr::AllowsTemporalInput(false),
          "following the game accepts either a genuine reduced input or native size");
    sr::global_ratio = 6667;
    Check(!sr::AllowsTemporalInput(true) && sr::AllowsTemporalInput(false), "a global reduction requests a smaller scene");
    sr::global_ratio = 0;
    request(sr::GameMode::NATIVE_AA);
    Check(sr::AllowsTemporalInput(true) && !sr::AllowsTemporalInput(false), "DLAA cannot consume a smaller scene");
    sr::unified_ratio = false;
    Check(!sr::AllowsTemporalInput(true) && sr::AllowsTemporalInput(false), "the selected AA profile still owns its ratio");
    sr::unified_ratio = true;
    sr::enabled = false;
    request(sr::GameMode::QUALITY);
    const auto count = sr::SizeQuerySnapshot(NATIVE).size_queries;
    Check(run_query({}) == PERFORMANCE && sr::SizeQuerySnapshot(NATIVE).size_queries == count,
          "disabled SR leaves the request dormant");
    sr::requested_mode = 0;
  }
  CheckRecommended();
  CheckSizeOwner();
  if (failures != 0) return 1;
  std::cout << "SR policy PASS preset=" << native.create_preset << " quality=" << native.create_quality
            << " native=" << native.successes << " ffx=" << ffx << " xess=" << xess
            << " pending=" << pending.pending << " released=" << !released.active << '\n';
  return 0;
}
