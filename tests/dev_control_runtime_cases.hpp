/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Included in the existing real-ImGui fixture. ReShade interfaces and execution
// observations are CPU substitutes, with no GPU allocation or model execution.
#define NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY
#include "adaptive_ui_cases.hpp"
#undef NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY
// Keep the DEV-only fixtures out of the stack frame shared by the menu tests.
[&]() __declspec(noinline) {
  OutputRuntimeFixture output_runtime;
  check(static_cast<bool>(output_runtime.output), "DEV diagnostics resolve their registered runtime backbuffer");
  namespace control = runtime::dev_control;
  namespace xefg = renodx::addons::dlss5::fg::xefg;
  using Json = control::Json;
  configuration_fixture::use_cache = true;
  configuration_fixture::cache.clear();
  runtime::LoadConfiguration();
  runtime::enabled = true;
  runtime::hooks_enabled = true;
  runtime::shutting_down = false;
  runtime::d3d12_present_seen = true;
  runtime::direct_load_state = runtime::DirectLoadState::Ready;
  runtime::direct_runtime_requirements.dual_models = true;
  runtime::native_fg_declaration = runtime::NativeFgDeclaration::kUnknown;
  runtime::native_fg_owns = false;
  runtime::auto_fg_fallback_active = false;
  runtime::experimental_present_chain = false;
  runtime::experimental_native_prefg_resolution = false;
  runtime::stage_source_rr = false;
  runtime::present_unusable = false;
  runtime::present_restore_configuration.global_writable = true;
  runtime::slider_pending = nullptr;
  runtime::stage_edit::Cancel();
  runtime::resolution_edit::Cancel();
  xefg::internal::stopped = false;
  xefg::internal::owns_stream = true;
  xefg::internal::requested = runtime::fg_service::Requested;
  runtime::kSetPresentBlockHudless.Store(1.f);
  runtime::last_input_width = 2560;
  runtime::last_input_height = 1440;
  runtime::last_output_width = 3840;
  runtime::last_output_height = 2160;
  for (auto& observed : runtime::stage_telemetry) {
    observed = {};
    observed.width = 3840;
    observed.height = 2160;
  }
  for (const runtime::SettingGroup& group : runtime::kSettingSections) {
    for (const auto* setting : group) setting->Persist();
  }
  auto fixture = runtime::profile_ui::Snapshot(true);
  fixture.update({{"NRHookPoint", 0u}, {"NRPasses", 2u}, {"NRPass2Stage", 2u},
      {"NRPreset", 1u}, {"NRPass2Preset", 2u}, {"NRFollowInputRes", false},
      {"NRResolutionScale", 1.f}, {"NRPass2ResolutionMode", 2u}, {"NRPass2ResolutionScale", 1.f}});
  std::string error;
  check(runtime::profile_ui::ApplySnapshot(fixture, &error), "control fixture uses verified production configuration application");
  unsigned serial = 0;
  const auto set = [&](const char* key, Json value, const Json& confirmation = nullptr) {
    Json request{{"id", "control-" + std::to_string(++serial)}, {"op", "set"}, {"key", key}, {"value", std::move(value)}};
    if (!confirmation.is_null()) request["confirm"] = confirmation;
    return control::Execute(request);
  };
  const auto confirm = [&](const char* key, Json value) {
    auto reply = set(key, value);
    if (reply["status"] == "confirmation_required") {
      reply = set(key, value, {{"identity", reply["identity"]}, {"changes", reply["changes"]}});
    }
    return reply;
  };
  {
    const auto& hud = runtime::kSetFrayxelHudProtection;
    const auto saved = static_cast<uint32_t>(hud.Get());
    const auto quality = runtime::kSetFrayxelQuality.Get();
    const auto changed = set(hud.key, 1u - saved);
    check(changed["ok"] && changed["state"]["settings"][hud.key] == 1u - saved
              && hud.Get() == static_cast<float>(1u - saved) && runtime::kSetFrayxelQuality.Get() == quality,
          "DEV commits the live Frayxel HUD preference without changing startup quality");
    check(!control::Snapshot()["settings"].contains(hud.key) && set(hud.key, 2u)["reason"] == "invalid_value"
              && hud.Get() == static_cast<float>(1u - saved),
          "the HUD setting receipt is separate from SDK evidence and rejects invalid values");
    check(set(hud.key, saved)["ok"] && hud.Get() == static_cast<float>(saved),
          "the live Frayxel HUD command restores the initial preference");
  }
  if (std::getenv("NR_NEXUS_VFG_CONTROL_ONLY") != nullptr) {
    const auto& multiplier = runtime::kSetIndependentVfgMultiplier;
    const auto previous = static_cast<uint32_t>(multiplier.Get());
    const auto reply = set(multiplier.key, 4u);
    check(reply["ok"] && reply["state"]["settings"][multiplier.key] == 4u && multiplier.Get() == 4.f,
          "the VFG live command uses the player's multiplier setting");
    check(!control::Snapshot()["settings"].contains(multiplier.key),
          "plain status does not duplicate the multiplier from its setting receipt");
    check(set(multiplier.key, 9u)["reason"] == "invalid_value" && multiplier.Get() == 4.f,
          "the VFG live command rejects an unsupported multiplier");
    check(set(multiplier.key, previous)["ok"] && multiplier.Get() == static_cast<float>(previous),
          "the VFG live command restores the initial multiplier");
    const auto& output_fps = runtime::kSetIndependentFgOutputFps;
    check(control::Snapshot()["settings"].contains(output_fps.key),
          "VFG capture sees the common output cap in ordinary DEV status");
    for (const auto fps : {0u, 80u, 0u}) {
      const auto cap_reply = set(output_fps.key, fps);
      check(cap_reply["ok"] && control::Snapshot()["settings"][output_fps.key] == fps
                && runtime::SavedIndependentFgOutputFps() == fps,
            "the DEV cap command commits the same explicit VFG output FPS as the player's setting");
    }
    for (const auto* retired : {"NRIndependentVFGPreferDriverPacing", "NRIndependentXeFGStreamline"}) {
      check(!control::Allowed(retired) && !set(retired, true)["ok"].get<bool>()
                && !control::Snapshot()["settings"].contains(retired),
            "retired output choices cannot execute through DEV or its settings snapshot");
    }
    const auto& dynamic = runtime::kSetIndependentVfgDynamic;
    const auto& maximum = runtime::kSetIndependentVfgDynamicMaximum;
    const auto& target = runtime::kSetIndependentFgDynamicTarget;
    check(set(dynamic.key, 1u)["ok"] && set(maximum.key, 4u)["ok"] && set(target.key, 116u)["ok"],
          "DEV changes VFG mode, maximum and target through the real setters");
    runtime::LoadConfiguration();
    check(dynamic.Get() == 1.f && maximum.Get() == 4.f && target.Get() == 116.f
              && multiplier.Get() == static_cast<float>(previous) && runtime::SavedIndependentFgOutputFps() == 0u,
          "the soft target and the applied mode reload independently from fixed settings and explicit zero cap");
    check(set(maximum.key, 1u)["reason"] == "invalid_value" && set(dynamic.key, 0u)["ok"],
          "DEV rejects an invalid maximum and restores the player's fixed choice");
    const auto& vfg_limit = runtime::kSetIndependentVfgTargetLimit;
    const auto& xe_limit = runtime::kSetIndependentXeFGTargetLimit;
    check(vfg_limit.Get() == 0.f && xe_limit.Get() == 0.f && set(vfg_limit.key, 2u)["reason"] == "invalid_value"
              && set(vfg_limit.key, 1u)["state"]["settings"][vfg_limit.key] == 1u,
          "independent output target links default off and the VFG link uses the actual constrained production setter");
    runtime::LoadConfiguration();
    check(vfg_limit.Get() == 1.f && xe_limit.Get() == 0.f && runtime::SavedIndependentFgOutputFps() == 0u
              && set(vfg_limit.key, 0u)["ok"] && set(xe_limit.key, 1u)["ok"],
          "the VFG and XeFG links persist separately without writing the saved cap");
    const auto& xe_mode = runtime::kSetIndependentXeFGDynamic;
    const auto& xe_max = runtime::kSetIndependentXeFGDynamicMaximum;
    const auto& xe_fixed = runtime::kSetXeFGInterpolations;
    check(set(xe_mode.key, 1u)["ok"] && set(xe_max.key, 6u)["state"]["settings"][xe_max.key] == 6u
              && set(xe_max.key, 1u)["reason"] == "invalid_value" && set(xe_max.key, 7u)["reason"] == "invalid_value",
          "DEV applies the XeFG Auto controls using the production range and receipt");
    runtime::LoadConfiguration();
    check(xe_mode.Get() == 1.f && xe_max.Get() == 6.f && xe_fixed.Get() == 1.f && dynamic.Get() == 0.f
              && target.Get() == 116.f && runtime::SavedIndependentFgOutputFps() == 0u
              && vfg_limit.Get() == 0.f && xe_limit.Get() == 1.f
              && runtime::ConfiguredXeFGDynamic().target_as_limit && set(xe_mode.key, 0u)["ok"]
              && !runtime::ConfiguredXeFGDynamic().enabled && runtime::RequestedStandaloneXeFGSettings().output_fps == 0u,
          "XeFG Auto reloads separately from VFG and neither changes the hard cap nor the saved 2x");
    const auto& fg_engine = runtime::kSetIndependentDxgiBackend;
    const auto mfg = runtime::kDlssMfgEngine;
    const auto& mfg_dynamic = runtime::kSetDlssMfgDynamic;
    const auto& mfg_max = runtime::kSetDlssMfgDynamicMaximum;
    const auto& mfg_target = runtime::kSetDlssMfgDynamicTarget;
    const auto& limiter = runtime::kSetStreamlineLimiter;
    const auto& limit_fps = runtime::kSetStreamlineLimitFps;
    check(mfg_max.Get() == 0.f && set(mfg_max.key, 2u)["ok"]
              && set(mfg_max.key, 6u)["state"]["settings"][mfg_max.key] == 6u
              && set(mfg_max.key, 1u)["reason"] == "invalid_value"
              && set(mfg_max.key, 7u)["reason"] == "invalid_value"
              && set(mfg_max.key, 3.5)["reason"] == "invalid_value" && mfg_max.Get() == 6.f,
          "Dynamic MFG maximum defaults to Auto and accepts only Auto or integer multipliers from 2x to 6x");
    for (const auto* option : {&mfg_dynamic, &limiter}) {
      check(option->Get() == 0.f && set(option->key, true)["reason"] == "invalid_value"
                && set(option->key, 2u)["reason"] == "invalid_value"
                && set(option->key, 1u)["state"]["settings"][option->key] == 1u,
            "Streamline mode selectors accept only numeric 0 or 1 via the player setting");
    }
    for (const auto* option : {&mfg_target, &limit_fps}) {
      check(option->Get() == 0.f && set(option->key, 20u)["ok"] && set(option->key, 1000u)["ok"],
            "Streamline FPS entries start at zero and accept both custom endpoints");
      for (unsigned fps = 1; fps < 20; ++fps) {
        check(set(option->key, fps)["reason"] == "invalid_value" && option->Get() == 1000.f,
              "Streamline FPS rejects the reserved range without changing the persisted selection");
      }
      check(set(option->key, 1001u)["reason"] == "invalid_value"
                && set(option->key, 20.0000001)["reason"] == "invalid_value" && set(option->key, 0u)["ok"],
            "Streamline FPS rejects overflow and fractional values before float conversion and accepts zero");
    }
    check(set(mfg_target.key, 144u)["ok"] && set(limit_fps.key, 138u)["ok"], "independent target and limiter");
    runtime::LoadConfiguration();
    check(mfg_dynamic.Get() == 1.f && mfg_max.Get() == 6.f && mfg_target.Get() == 144.f
              && limiter.Get() == 1.f && limit_fps.Get() == 138.f
              && target.Get() == 116.f && runtime::SavedIndependentFgOutputFps() == 0u,
          "Streamline options reload without touching the independent XeFG and VFG controls");
    namespace presets = renodx::addons::dlss5::presets;
    const presets::Document fixed_only{.scope = presets::Scope::FULL,
                                       .settings = {{runtime::kSetDlssMfgMultiplier.key, 4u}}};
    check(runtime::preset_ui::Apply(fixed_only, true, false, &error) && mfg_dynamic.Get() == 0.f
              && runtime::kSetDlssMfgMultiplier.Get() == 4.f && mfg_max.Get() == 6.f
              && mfg_target.Get() == 144.f && limit_fps.Get() == 138.f,
          "an older fixed DLSS MFG preset leaves the saved maximum, target and limiter intact");
    check(set(limiter.key, 0u)["ok"] && set(limit_fps.key, 0u)["ok"] && set(mfg_target.key, 0u)["ok"]
              && set(mfg_max.key, 0u)["ok"],
          "restore the default Streamline controls through the same setting path");
    check(set(fg_engine.key, mfg)["ok"] && set(fg_engine.key, 4u)["reason"] == "invalid_value",
          "FG engine uses the same persisted selection and range as the menu");
    runtime::LoadConfiguration();
    check(runtime::independent_fg_startup_engine.load() == mfg && set(fg_engine.key, 0u)["ok"]
              && fg_engine.Get() == 0.f && runtime::ReadPresentRestoreRaw(fg_engine.key) == "0"
              && runtime::independent_fg_startup_engine.load() == mfg,
          "selecting AMD FSR for restart must not replace the current Vulkan DLSS MFG engine");
    runtime::LoadConfiguration();
    check(runtime::independent_fg_startup_engine.load() == 0u, "a new Vulkan launch adopts the newly saved engine");
    configuration_fixture::use_cache = false;
    configuration_fixture::cache.clear();
    std::puts("PASS VFG development control setting");
    return;
  }
  auto status = control::Execute({{"id", "status-1"}, {"op", "status"}});
  check(status["ok"] && status["state"]["available"] && status["state"]["pid"] == GetCurrentProcessId(),
      "status captures configuration without Home or a device");
  check(status["state"]["process_created"].is_string() && status["identity"].is_object(),
      "status identifies the actual process lifetime and configuration");
  check(!status["state"]["stages"][1]["completion"]["current"].get<bool>(), "settings and a valid plan do not invent GPU proof");
  runtime::stage_telemetry[1].last_evaluate = {.sequence = 123, .observed_ns = runtime::SteadyNowNs(),
      .result = NVSDK_NGX_Result_Success, .api_returned = true};
  status = control::Execute({{"id", "status-api"}, {"op", "status"}});
  check(status["state"]["stages"][1]["last_evaluate"]["api_returned"]
          && !status["state"]["stages"][1]["completion"]["current"].get<bool>(),
      "successful Evaluate API observation remains separate from GPU completion");
  check(status["state"]["experiments"]["adaptive_feature_mode"] == 0
          && status["identity"]["experiments"]["adaptive_feature_mode"] == 0
          && !status["state"]["experiments"]["bridge_adaptive_experiment"].get<bool>()
          && !status["identity"]["experiments"]["bridge_adaptive_experiment"].get<bool>()
          && !status["state"]["experiments"]["edit_reuse_adaptive_experiment"].get<bool>()
          && !status["identity"]["experiments"]["edit_reuse_adaptive_experiment"].get<bool>()
          && !status["state"]["experiments"]["edit_reuse_fg_experiment"].get<bool>()
          && !status["identity"]["experiments"]["edit_reuse_fg_experiment"].get<bool>()
          && status["identity"]["experiments"]["edit_reuse_adaptive_evidence"] == "requested_enabled_not_activation"
          && status["state"]["experiments"]["edit_reuse_adaptive_evidence"] == "requested_enabled_not_activation"
          && status["state"]["experiments"]["bridge_adaptive_evidence"] == "requested_enabled_not_activation"
          && status["state"]["experiments"]["evidence"] == "requested_mode_not_activation"
          && status["state"]["adaptive_caches"].is_array(),
      "the experiment defaults to OFF and reports its request separately from execution");
  check(status["state"]["edit_reuse"]["xefg_off_sources"].is_array()
          && status["state"]["edit_reuse"]["xefg_off_sources"].empty(),
      "status reports an empty XeFG Off source list when this CPU fixture has no recorded D3D12 sources");
  check(status["state"]["edit_reuse"]["xefg_device_observation"].is_null(),
      "the disabled experiment leaves independent SDK device diagnostics null");
  check(status["state"]["edit_reuse"]["xefg_off_events"].is_null(),
      "the disabled experiment leaves bounded Off event diagnostics null");
  check(status["state"]["edit_reuse"]["sources"].is_array()
          && status["state"]["edit_reuse"]["sources"].empty(),
      "an empty runtime exposes no invented per-source edit cache");
  check(!status["state"]["edit_reuse"].contains("native_evaluate"),
      "the disabled FG experiment leaves the existing status envelope free of gateway diagnostics");
  {
    struct RestoreSdkContexts {
      decltype(xefg::internal::state.contexts) contexts;
      decltype(runtime::create_contracts) contracts;
      decltype(runtime::created_feature_ids) handles;
      renodx::addons::dlss5::capability::Api source_api = runtime::stage_source_api.exchange(renodx::addons::dlss5::capability::Api::UNKNOWN);
      bool source_rr = runtime::stage_source_rr.exchange(false);
      bool experiment = runtime::edit_reuse_adaptive_experiment.exchange(true);
      bool stopped = xefg::internal::stopped.exchange(false);
      bool sdk_enabled = xefg::internal::sdk_detours_enabled.exchange(true);
      RestoreSdkContexts() {
        {
          std::unique_lock lock(xefg::internal::state.mutex);
          contexts.swap(xefg::internal::state.contexts);
        }
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        contracts.swap(runtime::create_contracts);
        handles.swap(runtime::created_feature_ids);
      }
      ~RestoreSdkContexts() {
        {
          std::unique_lock lock(xefg::internal::state.mutex);
          contexts.swap(xefg::internal::state.contexts);
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          contracts.swap(runtime::create_contracts);
          handles.swap(runtime::created_feature_ids);
          runtime::stage_source_api = source_api;
          runtime::stage_source_rr = source_rr;
        }
        runtime::edit_reuse_adaptive_experiment = experiment;
        xefg::internal::stopped = stopped;
        xefg::internal::sdk_detours_enabled = sdk_enabled;
      }
    } restore;
    constexpr uintptr_t SDK_HANDLE = 0xD3C100;
    constexpr uintptr_t SDK_PROXY = 0xD3C200;
    constexpr uintptr_t DEVICE_IDENTITY = 0xD3C300;
    auto context = std::make_shared<xefg::internal::Context>();
    context->proxy_identity = SDK_PROXY;
    context->epoch = 9;
    context->bridge_init_kind = "InitDesc";
    context->bridge_context_ready = context->bridge_proxy_ready = true;
    context->bridge_proxy_observation = {.object_present = true, .swapchain_result = S_OK,
        .device11_result = S_OK, .device12_result = S_OK, .returned_device_identity = DEVICE_IDENTITY,
        .device11_interface_result = E_NOINTERFACE, .device12_interface_result = S_OK,
        .device12_interface_identity = DEVICE_IDENTITY};
    context->bridge_proxy_observation.returned_device_request = 11;
    {
      std::unique_lock lock(xefg::internal::state.mutex);
      xefg::internal::state.contexts.emplace(reinterpret_cast<void*>(SDK_HANDLE), context);
    }
    check(runtime::create_contracts.empty(), "SDK device diagnostics are tested without any recorded source contract");
    const auto observed = control::Snapshot();
    const auto& device = observed["edit_reuse"]["xefg_device_observation"];
    check(observed["edit_reuse"]["xefg_off_sources"].empty() && device.is_object() && device.size() == 10
            && device["sdk_context"] == SDK_HANDLE && device["sdk_proxy"] == SDK_PROXY
            && device["context_identity"] == reinterpret_cast<uintptr_t>(context.get())
            && device["context_epoch"] == 9 && device["init_kind"] == "InitDesc"
            && device["query_reason"] == "disable_unobserved",
        "a unique SDK context exposes its device metadata independently of missing SR source records");
    const auto& proxy_device = device["proxy_device_observation"];
    check(proxy_device["object_present"] && proxy_device["device11_result"] == S_OK
            && proxy_device["device12_result"] == S_OK && proxy_device["returned_device_request"] == 11
            && proxy_device["returned_device_identity"] == DEVICE_IDENTITY
            && proxy_device["device11_interface_result"] == E_NOINTERFACE
            && proxy_device["device12_interface_result"] == S_OK && proxy_device["device11_interface_identity"] == 0
            && proxy_device["device12_interface_identity"] == DEVICE_IDENTITY,
        "source-independent status preserves the queried getter, returned-device identity and interface capabilities");
    check(!device.contains("available") && !device.contains("uses_source_link") && !device.contains("source")
            && !device.contains("source_swapchain") && !xefg::QueryBridgeOff({}).available
            && context->bridge_source_swapchain == 0 && context->bridge_link_generation == 0
            && runtime::create_contracts.empty(),
        "context metadata exports neither source authority nor an Off receipt and cannot create a source link");
    {
      std::unique_lock lock(xefg::internal::state.mutex);
      for (uint32_t index = 0; index < 32; ++index) {
        context->bridge_source_swapchain = SDK_PROXY + 1;
        context->bridge_source_generation = 2;
        context->bridge_link_source = {.handle = 0xD3C400, .generation = 3, .device12 = DEVICE_IDENTITY};
        xefg::internal::RevokeBridgeSourceLinkLocked(context.get(), "source_swapchain_removed");
      }
    }
    const auto traced = control::Snapshot();
    const auto& trace = traced["edit_reuse"]["xefg_off_events"];
    const auto& event = trace["events"].back();
    check(trace["events"].size() == 32 && trace["last_sequence"] == event["sequence"]
            && event["kind"] == "link_revoked" && event["observed_ns"].get<int64_t>() > 0
            && event["thread_id"] == GetCurrentThreadId()
            && event["context_identity"] == reinterpret_cast<uintptr_t>(context.get())
            && event["source_swapchain"] == SDK_PROXY + 1 && event["source_swapchain_generation"] == 2
            && event["source"]["handle"] == 0xD3C400 && event["source"]["generation"] == 3
            && event["source"]["device12"] == DEVICE_IDENTITY
            && event["reason"] == "source_swapchain_removed" && !event["off_observed"].get<bool>()
            && event["source_entry"]["method"] == "unobserved"
            && event["source_entry"]["return_address"] == 0,
        "bounded Off diagnostics retain the revoked identity, event ordering and explicit missing Present origin");
    check(!xefg::QueryBridgeOff({}).available && context->bridge_source_swapchain == 0
            && control::Snapshot()["edit_reuse"]["xefg_off_events"] == trace,
        "reading Off events neither consumes them nor grants a receipt or restores the source link");
    check(control::Execute({{"id", "off-events-bound"}, {"op", "status"}}).dump().size() < 64 * 1024,
        "a full bounded Off event window fits the unchanged control-pipe frame limit with the real status envelope");
    runtime::edit_reuse_adaptive_experiment = false;
    check(control::Snapshot()["edit_reuse"]["xefg_device_observation"].is_null(),
        "disabling the experiment hides device diagnostics even while a captured SDK context remains");
    check(control::Snapshot()["edit_reuse"]["xefg_off_events"].is_null(),
        "disabling the experiment hides retained Off events without clearing their sequence");
    runtime::edit_reuse_adaptive_experiment = true;
    auto second_context = std::make_shared<xefg::internal::Context>();
    {
      std::unique_lock lock(xefg::internal::state.mutex);
      xefg::internal::state.contexts.emplace(reinterpret_cast<void*>(SDK_HANDLE + 1), second_context);
    }
    const auto ambiguous = control::Snapshot()["edit_reuse"]["xefg_device_observation"];
    check(ambiguous["query_reason"] == "multiple_contexts" && ambiguous["sdk_context"] == 0
            && ambiguous["sdk_proxy"] == 0 && ambiguous["context_identity"] == 0,
        "multiple SDK contexts report ambiguity without guessing a device observation owner");
    {
      std::unique_lock lock(xefg::internal::state.mutex);
      xefg::internal::state.contexts.clear();
    }
    const auto missing = control::Snapshot()["edit_reuse"]["xefg_device_observation"];
    check(missing["query_reason"] == "context_unobserved" && missing["sdk_context"] == 0
            && missing["sdk_proxy"] == 0 && missing["context_identity"] == 0,
        "missing SDK contexts retain an explicit reason and zero identities");
  }
  namespace rate = renodx::addons::dlss5::output_framerate;
  namespace adaptive = renodx::addons::dlss5::adaptive_resolution;
  {
    const auto* source_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xD3C044});
    auto [source, inserted] = runtime::features.try_emplace(source_handle);
    check(inserted, "the CPU sampling observation owns a distinct synthetic source");
    source->second.sr_sequence = 44;
    source->second.source_generation = 3;
    source->second.source_type_confirmed = true;
    auto& edit = source->second.slots[0].edit_reuse;
    edit = std::make_shared<renodx::addons::dlss5::edit_reuse::State>();
    edit->width = edit->output_width = 16;
    edit->height = edit->output_height = 12;
    edit->anchor_generation = 7;
    edit->source_sequence = 44;
    edit->reuse_count = 8;
    edit->valid = edit->reused = true;
    const auto edited = control::Snapshot()["edit_reuse"]["sources"];
    check(edited.size() == 1 && edited[0]["source_handle"] == reinterpret_cast<uintptr_t>(source_handle)
            && edited[0]["source_generation"] == 3 && edited[0]["source_frame"] == 44
            && edited[0]["source_type_confirmed"] && edited[0]["pass"] == 1
            && edited[0]["anchor_generation"] == 7 && edited[0]["source_sequence"] == 44
            && edited[0]["reuse_count"] == 8 && edited[0]["valid"] && edited[0]["reused"]
            && edited[0]["working_size"] == Json::array({16, 12})
            && edited[0]["output_size"] == Json::array({16, 12})
            && edited[0]["evidence"] == "recorded_edit_cache_state_not_gpu_completion",
        "per-source cache status preserves source and anchor generations without claiming GPU completion");
    edit.reset();
    check(control::Snapshot()["edit_reuse"]["sources"].empty(),
        "retiring an edit cache removes it from the current status snapshot");
    source->second.adaptive_cache = std::make_shared<runtime::AdaptiveFeatureCache>();
    source->second.adaptive_cache->count = 1;
    const auto cache_status = [&]() {
      const auto state = control::Snapshot();
      for (const auto& cache : state["adaptive_caches"]) {
        if (cache["source_handle"] == reinterpret_cast<uintptr_t>(source_handle)) return cache;
      }
      return Json(nullptr);
    };
    check(cache_status()["source_frame"] == 44 && cache_status()["sampling"].is_null() && cache_status()["trial"].is_null(),
        "an existing cache reports its source clock without inventing a missing Session");
    source->second.adaptive_session = std::make_shared<adaptive::Session>();
    auto& session = *source->second.adaptive_session;
    session.paired_sampling = true;
    session.sampling_generation = 7;
    session.trial = true;
    session.pending_pair.frame = 44;
    session.pending_pair.total_us = 8000.;
    auto cache = cache_status();
    check(cache["trial"] && cache["sampling"]["paired_sampling"] && cache["sampling"]["sampling_generation"] == 7
            && cache["sampling"]["gpu_count"] == 0 && cache["sampling"]["latest_recorded_ns"].is_null()
            && !cache["sampling"]["statistics_valid"].get<bool>() && cache["sampling"]["median_us"].is_null()
            && cache["sampling"]["mad_us"].is_null(),
        "a synthetic half pair is not a completed controller sample or a valid cost window");
    // These CPU observations test serialization, not GPU completion or actual pair production.
    const auto recorded_ns = runtime::SteadyNowNs();
    session.gpu_us = {1900., 2100., 2000., 1800., 2200.};
    for (size_t index = 0; index < session.gpu_recorded_ns.size(); ++index) {
      session.gpu_recorded_ns[index] = recorded_ns - adaptive::WARMUP_NS
          + static_cast<int64_t>(index) * adaptive::SAMPLE_INTERVAL_NS;
    }
    session.trial = false;
    session.gpu_count = session.gpu_us.size() - 1;
    cache = cache_status();
    check(!cache["trial"].get<bool>() && !cache["sampling"]["statistics_valid"].get<bool>()
            && cache["sampling"]["median_us"].is_null(),
        "an incomplete five-sample window publishes no valid median");
    session.gpu_count = session.gpu_us.size();
    cache = cache_status();
    check(cache["sampling"]["statistics_valid"] && cache["sampling"]["gpu_count"] == 5
            && cache["sampling"]["latest_recorded_ns"] == recorded_ns
            && cache["sampling"]["median_us"] == 2000. && cache["sampling"]["mad_us"] == 100.
            && cache["sampling"]["evidence"] == "controller_per_source_gpu_chain",
        "status uses the actual Session statistics and identifies the per-source GPU-chain scope");
    for (auto& timestamp : session.gpu_recorded_ns) {
      timestamp -= adaptive::SAMPLE_MAX_AGE_NS + 1;
    }
    cache = cache_status();
    check(!cache["sampling"]["statistics_valid"].get<bool>() && cache["sampling"]["median_us"].is_null()
            && cache["sampling"]["mad_us"].is_null() && !cache["sampling"]["latest_recorded_ns"].is_null(),
        "expired statistics retain their last observation time but expose no current cost");
    const auto saved_counters = std::tuple{runtime::edit_reuse_enabled.load(), runtime::edit_reuse_refreshes.load(),
        runtime::edit_reuse_reuses.load(), runtime::edit_reuse_fallbacks.load()};
    runtime::edit_reuse_enabled = true;
    runtime::edit_reuse_refreshes = 3;
    runtime::edit_reuse_reuses = 5;
    runtime::edit_reuse_fallbacks = 7;
    status = control::Snapshot();
    check(status["edit_reuse"]["requested"] && status["edit_reuse"]["refreshes"] == 3
            && status["edit_reuse"]["reuses"] == 5 && status["edit_reuse"]["fallbacks"] == 7
            && status["edit_reuse"]["evidence"] == "process_counters_not_activation_or_gpu_completion"
            && !status["experiments"]["edit_reuse_adaptive_experiment"].get<bool>()
            && !status["adaptive_caches"].empty() && !cache["slots"][0]["ready"].get<bool>(),
        "process counters and the NREditReuse request do not assert experiment activation or a ready tier");
    runtime::edit_reuse_enabled = std::get<0>(saved_counters);
    runtime::edit_reuse_refreshes = std::get<1>(saved_counters);
    runtime::edit_reuse_reuses = std::get<2>(saved_counters);
    runtime::edit_reuse_fallbacks = std::get<3>(saved_counters);
    runtime::features.erase(source);
  }
  status = control::Snapshot();
  check(!status["output_framerate"]["available"].get<bool>() && status["output_framerate"]["fps"].is_null()
          && status["output_framerate"]["fps_mad"].is_null() && status["output_framerate"]["observed_multiplier"].is_null()
          && status.at("output_framerate").at("sdk_group_multiplier").is_null()
          && status["output_framerate"]["identity"] == 0 && !status["output_framerate"]["fg_off"].get<bool>(),
      "an unavailable output source cannot publish valid frame rate or observed multiplier values");
  {
    namespace panel = renodx::addons::dlss5::ui::independent_fg_panel;
    namespace backend = renodx::addons::dlss5::temporal_backend;
    const auto previous = runtime::independent_fg_enabled.exchange(2);
    const auto key = reinterpret_cast<const void*>(output_runtime.output.swapchain);
    const auto [entry, inserted] = runtime::present_streams.try_emplace(key);
    check(inserted, "phase status owns its isolated application stream");
    auto& stream = entry->second;
    stream.application_output = output_runtime.output;
    stream.temporal_fg_owner = true;
    stream.temporal_registered_frontend = output_runtime.output.swapchain;
    stream.temporal_fg_status = backend::WindowResult::WARMING;
    stream.temporal_fg_status_ns = runtime::SteadyNowNs();
    auto& actual = stream.temporal_fg_ui;
    actual.owner = panel::Owner::NEXUS_DLSS_MFG;
    actual.first_color_read_submitted = actual.generation_scheduled = true;
    actual.dlss_rate = backend::dlss_mfg::LiveRateStatus{
        .delivered = 3, .driver_status_valid = true, .driver_dynamic = true, .reflex_limit_us = 10204,
        .tensor_requested = true, .tensor_active = true, .submitted = 2};
    const auto snapshot = control::Snapshot();
    check(snapshot.at("independent_fg").at("generation_scheduled") == true
            && snapshot.at("independent_fg").at("first_color_read_submitted") == true,
        "a scheduled group reports both frontend receipts");
    check(snapshot.at("streamline").at("sdk_group_multiplier") == 3
            && snapshot.at("streamline").at("submitted_multiplier") == 2
            && snapshot.at("streamline").at("dynamic") == true && snapshot.at("streamline").at("driver_dynamic") == true
            && snapshot.at("streamline").at("reflex_limit_us") == 10204
            && snapshot.at("streamline").at("tensor_requested") == true
            && snapshot.at("streamline").at("tensor_active") == true
            && snapshot.at("output_framerate").at("observed_multiplier").is_null(),
        "SDK groups and Reflex configuration remain independent of measured FPS");
    actual.generation_scheduled = false;
    actual.dlss_rate->submitted = 0;
    actual.dlss_rate->driver_status_valid = actual.dlss_rate->driver_dynamic = false;
    actual.dlss_rate->reflex_limit_refused = true;
    const auto pending = control::Snapshot().at("streamline");
    check(pending.at("sdk_group_multiplier").is_null() && pending.at("submitted_multiplier").is_null()
            && pending.at("driver_dynamic").is_null()
            && pending.at("reflex_limit_refused") == true && pending.at("tensor_active") == false,
        "an unconfirmed group retains the separate limit refusal");
    actual.dlss_rate->delivered = 1;
    const auto base = control::Snapshot();
    check(base.at("streamline").at("sdk_group_multiplier") == 1 && base.at("independent_fg").at("disabled") == false
            && base.at("independent_fg").at("generation_scheduled") == false,
        "a confirmed base-only group is explicit and distinct from a disabled frontend");
    stream.temporal_fg_status = backend::WindowResult::DISABLED;
    actual.first_color_read_submitted = false;
    const auto disabled = control::Snapshot();
    check(disabled.at("streamline").is_null() && disabled.at("independent_fg").at("disabled") == true
            && disabled.at("independent_fg").at("first_color_read_submitted") == false,
        "a disabled frontend is visible even though it has no Streamline group");
    stream.temporal_fg_status = backend::WindowResult::WARMING;
    ++stream.application_output.generation;
    const auto other = control::Snapshot();
    check(other.at("streamline").is_null() && other.at("independent_fg").is_null(),
        "a different output generation is not a fallback");
    stream.application_output = output_runtime.output;
    stream.temporal_fg_status_ns = runtime::SteadyNowNs() - rate::PresenterCadence::STALE_NS - 1;
    const auto stale = control::Snapshot();
    check(stale.at("streamline").is_null() && stale.at("independent_fg").is_null(),
        "a stale group does not survive in the DEV receipt");
    runtime::present_streams.erase(key);
    runtime::independent_fg_enabled = previous;
  }
  const auto sampled_ns = runtime::SteadyNowNs();
  constexpr uint64_t output_context = 0xCEF0;
  const auto sdk_output = rate::RegisterXeFGOutput(0xCEF1, output_runtime.device.get_native(), output_context,
      reinterpret_cast<uintptr_t>(&output_runtime));
  rate::ObserveXeFGOutputLink(sdk_output, reinterpret_cast<uintptr_t>(&output_runtime),
      reinterpret_cast<uintptr_t>(&output_runtime));
  rate::ObserveXeFGMetadata(sdk_output, 4, 4);
  check(runtime::MatchRuntimeOutput(&output_runtime) == sdk_output
          && rate::Read(sdk_output, sampled_ns).output == sdk_output,
      "DEV output ownership follows the runtime backbuffer and observed SDK link");
  {
    std::unique_lock lock(rate::internal::state.mutex);
    auto& stream = rate::internal::state.xefg.at(sdk_output.view).stream;
    stream.previous_ns = sampled_ns;
    stream.identity = output_context;
    stream.snapshot = {.available = true, .reason = rate::Reason::kREADY, .source = rate::Source::XEFG_STATUS,
        .source_generation = 9, .configuration_generation = 11, .window_serial = 4,
        .window_begin_ns = sampled_ns - 2'000'000'000, .window_end_ns = sampled_ns,
        .fps = 144., .fps_mad = 2., .requested_multiplier = 4, .observed_multiplier = 3.6};
  }
  constexpr uintptr_t secondary_swapchain = 0xCEF2;
  const std::array<uintptr_t, 1> secondary_buffers{0xCEF3};
  rate::RegisterPresentOutput(secondary_swapchain, output_runtime.device.get_native(), 0, secondary_buffers);
  const auto secondary_output = rate::FindPresentOutput(output_runtime.device.get_native(), secondary_buffers[0]);
  for (int tick = 0; tick <= 240; ++tick) {
    rate::ObservePresent(secondary_output, sampled_ns - 2'400'000'000LL + tick * 10'000'000LL);
  }
  check(rate::Read(secondary_output, sampled_ns).available
          && rate::Read(sampled_ns).reason == rate::Reason::kAMBIGUOUS,
      "two valid outputs require the diagnostics consumer's exact runtime owner");
  const auto output_plan = runtime::RequestedStagePlan();
  check(output_plan.valid && output_plan.pass_count != 0, "the diagnostic output fixture has an effective stage");
  runtime::PublishAdaptiveStatus({.reason = adaptive::Reason::OBSERVING,
      .generation = 7, .output_fps = 144., .gpu_ms = 2., .prepared_levels = 3,
      .preparation_cpu_ms = 5., .preparation_vram_delta_bytes = 4096, .peak_process_vram_bytes = 8192,
      .display_output_generation = sdk_output.generation, .display_source_generation = 3,
      .display_stage = static_cast<uint32_t>(output_plan.effective[0])});
  status = control::Snapshot();
  check(status["output_framerate"]["available"] && status["output_framerate"]["source"] == rate::SourceText(rate::Source::XEFG_STATUS)
          && status["output_framerate"]["source_generation"] == 9 && status["output_framerate"]["configuration_generation"] == 11
          && status["output_framerate"]["identity"] == output_context && !status["output_framerate"]["fg_off"].get<bool>()
          && status["output_framerate"]["window_serial"] == 4 && status["output_framerate"]["window_end_ns"] == sampled_ns
          && status["output_framerate"]["fps"] == 144. && status["output_framerate"]["fps_mad"] == 2.
          && status.at("output_framerate").at("sdk_group_multiplier").is_null()
          && status["output_framerate"]["requested_multiplier"] == 4 && status["output_framerate"]["observed_multiplier"] == 3.6,
      "status carries the synthetic SDK observation identity, complete window and separate multiplier values");
  check(status["adaptive"]["output_fps"] == 144. && status["adaptive"]["gpu_ms"] == 2.
          && status["adaptive"]["measurement_scope"] == "last_controller_observation"
          && status["adaptive"]["preparation_cpu_ms"] == 5. && status["adaptive"]["preparation_vram_delta_bytes"] == 4096
          && status["adaptive"]["peak_process_vram_bytes"] == 8192,
      "controller observations and preparation counters remain distinct from current GPU completion proof");
  {
    namespace timers = renodx::addons::dlss5::gpu_timers;
    const auto group = output_plan.At(output_plan.effective[0]);
    const auto stage = static_cast<size_t>(group.stage);
    const runtime::AdaptiveCompletionKey selected{sdk_output.generation, 3};
    const runtime::AdaptiveCompletionKey other_output{secondary_output.generation, 3};
    const runtime::AdaptiveCompletionKey other_source{sdk_output.generation, 4};
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    const auto saved_telemetry = runtime::stage_telemetry;
    const auto saved_epochs = runtime::comparison_stable_epochs;
    const auto saved_stable_after = runtime::comparison_stable_after_ns;
    const auto saved_sequence = timers::internal::next_sequence;
    timers::Stats proof{.valid = true, .state = timers::SampleState::VALID,
        .sequence = ++timers::internal::next_sequence, .measured_ns = runtime::SteadyNowNs()};
    proof.recorded_ns = proof.measured_ns;
    const std::array<const char*, 3> paths{"preSR", "after", "present"};
    std::strcpy(proof.path, paths[stage]);
    runtime::comparison_ui::CaptureSettings(&proof.identity);
    proof.identity.device_session = timers::device_session;
    proof.identity.stable_epoch = runtime::comparison_stable_epochs[stage];
    proof.identity.display_output_generation = sdk_output.generation;
    proof.identity.source_generation = 3;
    runtime::stage_telemetry[stage].last_evaluate = {.source_generation = 3};
    for (uint32_t pass = 0; pass < group.count; ++pass) {
      proof.passes[pass] = {.id = group.begin + pass, .state = timers::SampleState::VALID};
    }
    const auto current = [&] {
      return runtime::CurrentCompletedGroup(proof, group, runtime::SteadyNowNs(), nullptr, &selected);
    };
    const auto evaluate = [&](const runtime::AdaptiveCompletionKey& key, NVSDK_NGX_Result result) {
      const auto& [output, source] = key;
      auto session = std::make_shared<adaptive::Session>();
      session->status.display_output_generation = output;
      session->status.display_source_generation = source;
      session->status.display_stage = static_cast<uint32_t>(stage);
      const adaptive::Frame frame{.session = session};
      const runtime::AdaptiveFrameScope scope(&frame);
      runtime::FeatureState feature;
      feature.source_generation = source;
      runtime::ObserveNrEvaluation(group.stage, nullptr, feature, {}, group.begin, result, output_plan);
    };
    check(current(), "a completion receipt matches the selected output, source and Stage");
    const auto checked_ns = runtime::SteadyNowNs();
    check(runtime::CurrentGpuSample(proof, checked_ns, &proof.identity), "the matching receipt is also current for GPU cost");
    using ComparisonIdentity = renodx::addons::dlss5::gpu_comparison::Identity;
    for (const auto field : {&ComparisonIdentity::fg, &ComparisonIdentity::route, &ComparisonIdentity::settings_hash,
             &ComparisonIdentity::resolution_hash, &ComparisonIdentity::config_epoch}) {
      auto comparison_identity = proof.identity;
      ++(comparison_identity.*field);
      check(!runtime::CurrentGpuSample(proof, checked_ns, &comparison_identity)
                && runtime::CurrentCompletedGroup(proof, group, checked_ns, &comparison_identity, &selected),
            "a changed comparison identity invalidates GPU cost while the selected scope keeps its completed dimensions");
    }
    ++proof.identity.configuration_generation;
    check(!current(), "a different recreation generation invalidates the selected scope's completed dimensions");
    --proof.identity.configuration_generation;
    proof.passes[0].state = timers::SampleState::PENDING;
    check(!current(), "the selected scope needs completion proof for every Pass in its Stage");
    proof.passes[0].state = timers::SampleState::VALID;
    evaluate(other_output, NVSDK_NGX_Result_FAIL_UnableToInitializeFeature);
    evaluate(other_source, NVSDK_NGX_Result_FAIL_UnableToInitializeFeature);
    check(current(), "a later failed Evaluate in another output or source preserves the selected receipt");
    evaluate(selected, NVSDK_NGX_Result_FAIL_UnableToInitializeFeature);
    evaluate(other_source, NVSDK_NGX_Result_Success);
    check(!current(), "a later successful Evaluate from another source cannot restore a receipt invalidated by its own failure");
    proof.sequence = ++timers::internal::next_sequence;
    proof.recorded_ns = proof.measured_ns = runtime::SteadyNowNs();
    check(current(), "a fresh completion sequence restores proof for the selected scope");
    for (const auto& key : {selected, other_output, other_source}) {
      runtime::adaptive_completion_scopes[stage].erase(key);
    }
    runtime::stage_telemetry = saved_telemetry;
    runtime::comparison_stable_epochs = saved_epochs;
    runtime::comparison_stable_after_ns = saved_stable_after;
    timers::internal::next_sequence = saved_sequence;
  }
  {
    std::unique_lock lock(rate::internal::state.mutex);
    auto& snapshot = rate::internal::state.xefg.at(sdk_output.view).stream.snapshot;
    snapshot.fg_off = true;
    snapshot.requested_multiplier = 0;
    snapshot.observed_multiplier = 1.;
  }
  status = control::Snapshot();
  check(status["output_framerate"]["identity"] == output_context && status["output_framerate"]["fg_off"]
          && status["output_framerate"]["observed_multiplier"] == 1.
          && status["edit_reuse"]["xefg_off_sources"].empty(),
      "an observed SDK Off flag retains its provider identity without inventing a linked source");
  {
    std::unique_lock lock(rate::internal::state.mutex);
    rate::internal::state.xefg.at(sdk_output.view).stream.previous_ns = sampled_ns - rate::Stream::STALE_NS - 1;
  }
  status = control::Snapshot();
  check(!status["output_framerate"]["available"].get<bool>() && status["output_framerate"]["fps"].is_null()
          && status["output_framerate"]["fps_mad"].is_null() && status["adaptive"]["output_fps"].is_null()
          && status["output_framerate"]["identity"] == output_context && !status["output_framerate"]["fg_off"].get<bool>(),
      "stale SDK observations keep their source metadata but do not expose a valid current FPS");
  rate::DestroyPresentOutput(secondary_swapchain);
  rate::ReleaseXeFGOutput(sdk_output);
  check(set("EnableHooks", 0)["reason"] == "invalid_setting", "startup hook policy stays outside the control whitelist");
  {
    const auto observe = [] {
      return control::Execute({{"id", "hdr-query"}, {"op", "sr_output_marker"}, {"action", "hdr_status"}});
    };
    const auto before = observe().at("settings");
    const Json requested{{"NRHdrBackend", 3u}, {"NRHdrPeakNits", 1800u},
                         {"NRHdrPaperWhite", 175u}, {"NRHdrHansStrength", 52u}, {"NRHdrHighlights", 73u}, {"NRHdrSaturation", 110u},
                         {"NRHdrContrast", 134u}, {"NRHdrHudProtection", 91u}};
    for (const auto& [key, value] : requested.items()) {
      const auto receipt = set(key.c_str(), value);
      check(receipt["ok"] && receipt["state"]["settings"][key] == value, "HDR settings have per-key receipts");
    }
    const auto pending = observe();
    check(pending["ok"] && pending["settings"] == requested && pending["hdr"]["state"] == "not_attached"
              && pending["hdr"]["accepted"] == 0u && pending["hdr"]["gpu_ms"].is_null()
              && pending["hdr"]["sdk_result"].is_null() && pending["capture"]["status"] == "idle",
          "requesting a backend does not imply an attached output, GPU work or presentation");
    check(set("NRHdrBackend", 4u)["reason"] == "invalid_value" && set("NRHdrOutput", 2u)["reason"] == "invalid_setting"
              && set("NRHdrPeakNits", 399u)["reason"] == "invalid_value"
              && set("NRHdrPaperWhite", 401u)["reason"] == "invalid_value"
              && set("NRHdrHansStrength", 101u)["reason"] == "invalid_value"
              && set("NRHdrHighlights", -1)["reason"] == "invalid_value"
              && set("NRHdrSaturation", 201u)["reason"] == "invalid_value"
              && set("NRHdrContrast", 1.25)["reason"] == "invalid_value"
              && set("NRHdrHudProtection", true)["reason"] == "invalid_value" && observe()["settings"] == requested,
          "HDR control uses the player's ranges and rejects invalid values without mutating any setting");
    for (const auto& [key, value] : before.items()) {
      check(set(key.c_str(), value)["ok"], "each previous HDR setting is restored");
    }
    check(observe()["settings"] == before, "HDR settings round-trip independently of SR and FG");
  }
  {
    namespace sr = renodx::addons::dlss5::sr;
    const auto read_sr = [](const char* id) {
      return control::Execute({{"id", id}, {"op", "sr_output_marker"}, {"action", "status"}});
    };
    const auto before = read_sr("sr-before").at("settings");
    const auto mode = set("NRVideoSRMode", 1u);
    const auto input_scale = set("NRVideoSRVulkanInput", 50u);
    const auto level = set("NRVideoSRQuality", 3u);
    const auto strength = set("NRVideoSRStrength", 75u);
    const auto passes_before = set("NRVideoSRPassesBefore", 1u);
    const auto pending = read_sr("vsr-pending");
    check(mode["ok"] && mode["state"]["settings"]["NRVideoSRMode"] == 1u
              && input_scale["ok"] && input_scale["state"]["settings"]["NRVideoSRVulkanInput"] == 50u
              && level["ok"] && level["state"]["settings"]["NRVideoSRQuality"] == 3u
              && strength["ok"] && strength["state"]["settings"]["NRVideoSRStrength"] == 75u
              && passes_before["ok"] && passes_before["state"]["settings"]["NRVideoSRPassesBefore"] == 1u
              && pending["settings"]["NRVideoSRMode"] == 1u && pending["video_sr"]["mode"] == 0u
              && pending["video_sr"]["state"] == "not_attached" && pending["video_sr"]["accepted"] == 0u,
          "a VSR request is persisted independently of an actual attached output or accepted frame");
    check(set("NRVideoSRMode", 3u)["reason"] == "invalid_value"
              && set("NRVideoSRVulkanInput", 24u)["reason"] == "invalid_value"
              && set("NRVideoSRVulkanInput", 101u)["reason"] == "invalid_value"
              && set("NRVideoSRQuality", 0u)["reason"] == "invalid_value"
              && set("NRVideoSRQuality", 5u)["reason"] == "invalid_value"
              && set("NRVideoSRStrength", 50.5)["reason"] == "invalid_value"
              && set("NRVideoSRPassesBefore", 5u)["reason"] == "invalid_value",
          "VSR requests use the same type and range checks as the production configuration");
    const auto read_scene = [] {
      return control::SceneCapture({{"id", "scene-guides-query"}, {"action", "read"}}).at("scene_feed");
    };
    const auto initial_snapshot = read_scene();
    check(initial_snapshot.at("database").at("fields").is_array()
              && initial_snapshot.at("database").at("data_version").is_number_unsigned()
              && initial_snapshot.at("database").at("ready").is_boolean(),
          "scene discovery status is separate from delivery evidence");
    const auto& initial_scene = initial_snapshot.at("requested");
    {
      const auto& phase = initial_snapshot.at("dx11").at("ue4_phase");
      uint64_t outcomes = 0;
      for (const auto* key : {"prepare_failed", "not_queued", "pending", "failed", "invalid_view", "mismatch", "verified"}) {
        check(phase.at(key).is_number_unsigned(), "UE4 phase outcome is an unsigned cumulative count");
        outcomes += phase.at(key).get<uint64_t>();
      }
      check(phase.at("checks") == outcomes, "scene read reports one outcome per UE4 phase check");
      const auto& changes = initial_snapshot.at("dx11").at("sr_changes");
      check(changes.at("count").is_number_unsigned() && changes.at("events").is_array(),
          "scene reads include the DX11 SR change history without a capture request");
      sr::internal::ChangesDx11 history;
      sr::internal::StreamDx11 original{.source = sr::Source::TEMPORAL, .context = 7,
          .key = {.width = 1280, .height = 720, .output_width = 1920, .output_height = 1080,
                  .motion_low_res = true, .settings = {.enabled = true, .preset = 11}}};
      for (size_t i = 0; i < history.events.size(); ++i) history.BeginLocked(original, {1280, 720}, nullptr);
      original.trace.token = 41;
      sr::internal::StreamDx11 next{.source = original.source, .context = original.context, .key = original.key};
      next.key.width = next.key.height = 0;
      next.key.motion_jittered = true;
      next.key.settings.preset = 13;
      history.BeginLocked(next, {960, 540}, &original);
      next.trace.token = 42;
      history.RecordLocked(next, "retire");
      history.BeginLocked(next, {960, 540}, nullptr);
      const auto snapshot = control::SrChangesDx11(history);
      const auto& events = snapshot.at("events");
      const auto& change = events.at(events.size() - 3);
      const auto& fields = change.at("changed");
      check(events.size() == history.events.size() && events.front().at("serial") == 4
                && events.back().at("serial") == history.count && snapshot.at("count") == history.count,
          "recent DX11 SR changes wrap in chronological order");
      check(change.at("old_token") == 41 && change.at("reason") == "key_changed" && change.at("observed_ns") > 0
                && change.at("previous_input").at("inferred_quality") == 2 && change.at("input").at("inferred_quality") == 0
                && change.at("input").at("width") == 960 && change.at("key").at("width") == 0
                && fields.size() == 4 && std::find(fields.begin(), fields.end(), "motion_jittered") != fields.end()
                && std::find(fields.begin(), fields.end(), "preset") != fields.end() && !change.contains("context"),
          "key differences include preset and flags, while dynamic input retains the actual sampled size");
      const auto& retired = events.at(events.size() - 2);
      check(retired.at("old_token") == 42 && retired.at("lifetime") == change.at("lifetime")
                && retired.at("lifetime") != events.back().at("lifetime") && events.back().at("old_token") == 0,
          "a recreated source starts a new lifetime even at the same address");
    }
    const auto& depth12 = initial_snapshot.at("dx12").at("scene_depth");
    {
      const auto& probe = initial_snapshot.at("dx12").at("sr");
      check(probe.at("ngx").at("successes").is_number_unsigned() && probe.at("windows").size() <= 4,
          "native DX12 SR counters are separate from the bounded output samples");
      control::NativeSrSnapshot12 sample;
      sr::Binding binding{.token = 31, .source = sr::Source::NATIVE, .api = sr::Api::DX12};
      sample.native.Observe(NVSDK_NGX_Feature_FrameGeneration, binding, NVSDK_NGX_Result_Success);
      sample.native.Observe(runtime::kFeatureDlssd, {}, NVSDK_NGX_Result_Fail, 17);
      sample.native.Observe(runtime::kFeatureDlssd, {}, NVSDK_NGX_Result_Success, 17, {1280, 720, 1920, 1080});
      sample.native.Observe(runtime::kFeatureDlss, {}, NVSDK_NGX_Result_Success);
      sample.native.Observe(runtime::kFeatureDlss, binding, NVSDK_NGX_Result_Fail);
      sample.native.Observe(runtime::kFeatureDlss, {.token = 32, .source = sr::Source::FFX}, NVSDK_NGX_Result_Success);
      sample.native.Observe(runtime::kFeatureDlss, {.token = 33, .api = sr::Api::DX11}, NVSDK_NGX_Result_Success);
      check(!sample.native.successes && !sample.native.last_token && sample.native.rr_successes == 1
                && sample.native.no_token == 1 && sample.native.failures == 1 && sample.native.rr_failures == 1,
          "FG, RR, unregistered, failed, translated and other API calls cannot prove native DX12 SR");
      sample.native.Observe(runtime::kFeatureDlss, binding, NVSDK_NGX_Result_Success);
      const auto result = sample.Report();
      check(result.at("ngx").at("successes") == 1 && result.at("ngx").at("last_token") == 31
                && result.at("ngx").at("last_success_ns") > 0 && result.at("windows").empty()
                && result.at("rr").at("generation") == 17 && result.at("rr").at("size_valid") == true,
          "a native SR API success alone cannot establish an application window");
      sample.windows[0].work = {12, 3, 7, 6, 5, 4};
      sample.count = 1;
      const auto work = sample.Report().at("windows").at(0).at("present_work");
      check(work.at("sdk_physical") == 12 && work.at("sdk_base") == 3 && work.at("selected") == 7
                && work.at("guides") == 6 && work.at("written") == 5 && work.at("accepted") == 4,
          "the output separates SDK callbacks and base intervals from Present DLAA work");
      check(work.at("nr_reader").is_null(), "physical callbacks alone cannot establish an ordinary NR decision");
      auto& window = sample.windows[0];
      window.sequence = 11;
      window.work.nr_reader = {.sequence = 10, .candidate = 23, .sr_sequence = 7,
          .writes = 2, .submitted_writes = 2, .reason = "multiple_buffer_writes",
          .in_window = true, .reader = true, .forwarded = true, .game_waited = true};
      const auto read = [&] { return sample.Report().at("windows").at(0).at("present_work").at("nr_reader"); };
      const auto stale = read();
      check(!stale.at("same_sequence") && stale.at("reason") == "multiple_buffer_writes"
                && stale.at("candidate") == 23 && stale.at("submitted_writes") == 2 && !stale.at("picked"),
          "an older rejected reader retains its own sequence and queue facts");
      window.work.nr_reader = {.sequence = 11, .candidate = 24, .sr_sequence = 8, .selected = 24,
          .ordered_capture = 24, .writes = 1, .submitted_writes = 1, .reason = "selected", .in_window = true,
          .single_sr = true, .reader = true, .forwarded = true, .same_queue = true, .sdk_frame = true,
          .ordered_scene = true, .picked = true};
      const auto picked = read();
      check(picked.at("same_sequence") && picked.at("selected") == 24 && picked.at("picked")
                && picked.at("forwarded") && picked.at("same_queue") && !picked.at("game_waited")
                && picked.at("sdk_frame") && picked.at("ordered_capture") == 24 && !picked.contains("guides_accepted"),
          "an ordinary reader pick does not assert NR consumption");
    }
    for (const auto* key : {"armed", "closed", "registered", "reused", "rejected_pending", "rejected_content", "confirmed", "delivered"}) {
      check(depth12.at(key).is_number_unsigned(), "DX12 depth observation and delivery counters are available separately");
    }
    check(initial_scene.contains("NRHookPoint") && initial_scene.contains("NRPasses")
              && initial_scene.contains("NRPass2Stage") && initial_scene.contains("NRPass3Stage")
              && initial_scene.contains("NRPass4Stage"), "scene controls include all requested NR execution positions");
    {
      auto& observed = runtime::stage_telemetry[1].last_evaluate;
      const auto previous = observed;
      using Guide = renodx::addons::dlss5::scene_feed::Source;
      observed = {.sequence = 123, .observed_ns = runtime::SteadyNowNs(), .pass = 1,
                  .result = NVSDK_NGX_Result_Success, .api_returned = true, .reset_sent = true,
                  .scene = {true, Guide::DISCOVERED, Guide::PLANE}};
      const auto snapshot = read_scene();
      observed = previous;
      const auto& last = snapshot.at("nr_stages").at("Upscaled");
      check(last.at("pass") == 2 && last.at("sequence") == 123 && last.at("reset") && last.at("guides_accepted")
                && last.at("motion") == "discovered" && last.at("depth") == "plane"
                && !last.contains("gpu_complete"), "accepted NR bindings are distinct from output and GPU completion");
    }
    [&]() __declspec(noinline) {
      namespace plan = renodx::addons::dlss5::stage_plan;
      using Guide = renodx::addons::dlss5::scene_feed::Source;
      const auto saved = runtime::stage_telemetry;
      const auto saved_epochs = runtime::comparison_stable_epochs;
      const auto saved_stable = runtime::comparison_stable_after_ns;
      runtime::stage_telemetry = {};
      auto& render = runtime::stage_telemetry[0];
      auto& upscaled = runtime::stage_telemetry[1];
      runtime::FeatureState feature;
      feature.source_generation = 42;
      runtime::NrFeatureSlot slot;
      const auto evaluate = [&](const plan::Plan& request, uint32_t pass, Guide motion, Guide depth, bool returned = true) {
        slot.last_scene = {true, motion, depth};
        runtime::ObserveNrEvaluation(request.effective[pass], nullptr, feature, slot, pass,
                                     NVSDK_NGX_Result_Success, request, nullptr, returned);
      };
      const auto together = plan::Build({.pass_count = 2});
      ++upscaled.groups;
      evaluate(together, 0, Guide::GAME, Guide::GAME);
      evaluate(together, 1, Guide::DISCOVERED, Guide::PLANE);
      const auto stacked = read_scene().at("nr_stages").at("Upscaled");
      const auto& rows = stacked.at("passes");
      check(stacked.at("group") == 1 && stacked.at("source_generation") == 42 && stacked.at("accepted") == 2
                && stacked.at("pass") == 2 && rows.size() == 4 && rows[0].at("pass") == 1 && rows[1].at("pass") == 2
                && rows[0].at("accepted") == 1 && rows[1].at("accepted") == 1
                && rows[0].at("sequence") < rows[1].at("sequence") && rows[1].at("sequence") == stacked.at("sequence")
                && rows[0].at("observed_ns") > 0 && rows[0].at("succeeded") && rows[0].at("guides_accepted")
                && rows[0].at("motion") == "game" && rows[0].at("depth") == "game"
                && rows[1].at("motion") == "discovered" && rows[1].at("depth") == "plane"
                && !rows[0].contains("gpu_complete") && !rows[2].contains("sequence"),
            "a two-Pass group retains each SDK binding and the original stage summary without claiming GPU execution");

      const auto mixed = plan::Build({.pass_count = 2, .hook_point = 1, .stages = {2}});
      ++render.groups;
      ++upscaled.groups;
      evaluate(mixed, 0, Guide::GAME, Guide::GAME);
      evaluate(mixed, 1, Guide::NVOF, Guide::DISCOVERED);
      const auto split = read_scene().at("nr_stages");
      const auto& after = split.at("Upscaled").at("passes");
      check(split.at("Render").at("passes")[0].at("motion") == "game" && after[0].at("accepted") == 1
                && !after[0].contains("sequence") && !after[0].contains("motion")
                && after[1].at("accepted") == 2 && after[1].at("motion") == "nvof" && after[1].at("depth") == "discovered",
            "cross-stage execution uses global Pass numbers and cannot inherit an earlier group's absent Pass");

      ++upscaled.groups;
      evaluate(together, 0, Guide::GAME, Guide::GAME, false);
      const auto partial = read_scene().at("nr_stages").at("Upscaled").at("passes");
      check(partial[0].at("accepted") == 1 && !partial[0].at("succeeded") && !partial[0].at("guides_accepted")
                && !partial[0].contains("motion") && partial[1].at("accepted") == 2 && !partial[1].contains("sequence"),
            "a failed call and its unexecuted successor cannot reuse earlier accepted inputs");

      ++upscaled.groups;
      evaluate(together, 0, Guide::GAME, Guide::GAME);
      evaluate(together, 1, Guide::GAME, Guide::GAME);
      upscaled.last_evaluate.source_released = true;
      ++render.pass_evaluations[0].epochs[1];
      const auto expired = read_scene().at("nr_stages");
      check(!expired.at("Render").at("passes")[0].contains("sequence")
                && !expired.at("Upscaled").at("passes")[0].contains("sequence")
                && !expired.at("Upscaled").at("passes")[1].contains("sequence")
                && expired.at("Upscaled").at("passes")[1].at("accepted") == 3,
            "a changed profile epoch or released source hides pass bindings without erasing cumulative counts");

      for (size_t stage = 0; stage < runtime::stage_telemetry.size(); ++stage) {
        auto& statistics = runtime::stage_telemetry[stage];
        ++statistics.groups;
        const auto full = plan::Build({.pass_count = 4, .hook_point = stage == 0 ? 1u : stage == 1 ? 0u : 2u});
        for (uint32_t pass = 0; pass < 4; ++pass) evaluate(full, pass, Guide::RECONSTRUCTED, Guide::DISCOVERED);
      }
      const auto reply = control::SceneCapture({{"id", "scene-all-passes"}, {"action", "read"}});
      check(reply.at("scene_feed").at("nr_stages").at("Present").at("passes")[3].at("motion") == "reconstructed"
                && reply.dump().size() < renodx::addons::dlss5::dev_control_pipe::internal::MAX_FRAME_BYTES,
            "a new evaluation restores pass evidence and all twelve observations fit the DEV reply");
      runtime::stage_telemetry = saved;
      runtime::comparison_stable_epochs = saved_epochs;
      runtime::comparison_stable_after_ns = saved_stable;
    }();
    check(!initial_scene.contains("NRPresentGuides")
              && set("NRPresentGuides", 2u)["reason"] == "invalid_setting",
          "legacy NR fields cannot influence scene controls");
    for (const auto* key : {"NRNativeDlaa", "NRSceneTAA", "NRSceneMotionPolicy", "NRTemporalGuideEstimation"}) {
      check(!initial_scene.contains(key) && set(key, 1u)["reason"] == "invalid_setting",
            "retired toggles do not affect delivery");
    }
    {
      namespace census = runtime::dev_census;
      const auto status = [] {
        return control::SceneCapture({{"id", "census-runtime"}, {"action", "census_status"}}).at("scene_feed");
      };
      const auto idle = status();
      check(idle.at("schema") == "nr-nexus.scene-census.v1" && !idle.at("armed").get<bool>()
                && idle.at("session") == 0 && !census::Arm(1) && !census::Arm(51),
            "census idles independently of the selected-pass recorder and requests complete triplets");
      census::Writer cpu;
      cpu.requested = 3;
      cpu.armed = true;
      cpu.Line("{}");
      cpu.Seal(false);
      cpu.File(L"b0001-f0-depth-r1-first_read.bin", {1u, 2u});
      cpu.Line("{}");
      cpu.Seal(true);
      const auto sampled = cpu.Status();
      check(sampled.at("captured") == 1 && sampled.at("saved") == 0 && sampled.at("pending") == 1
                && !cpu.Reserve(renodx::addons::dlss5::scene_feed::dx11::internal::QUEUE_LIMIT)
                && !cpu.armed && *cpu.error,
            "learning timelines do not count as sampled frames and queued bytes never count as saved output");
    }
    const auto compare = [](const Json& source) {
      return control::SceneCapture({{"id", "scene-ab"}, {"action", "compare"}, {"source", source}});
    };
    check(initial_snapshot.at("comparison") == "auto" && !compare("other")["ok"] && !compare(1)["ok"],
          "comparison defaults to automatic and rejects invalid sources");
    for (const auto* source : {"estimated", "native", "auto"}) {
      const auto reply = compare(source);
      const auto scene = read_scene();
      check(reply["ok"] && reply["scene_feed"]["comparison"] == source && scene.at("comparison") == source
                && scene.at("requested") == initial_scene
                && runtime::TemporalGuideEstimationEnabled() == (std::string_view(source) != "native")
                && runtime::PreferEstimatedMotion() == (std::string_view(source) == "estimated"),
            "DEV comparisons are process-only and never replace a requested setting");
    }
    const Json scene_changes{{"NRSceneFeed", false}, {"NRScenePictureLayers", true}, {"NRSceneInterfaceStands", true},
                             {"NRDLSSSRMode", 6u}, {"NRMotionEstimator", 0u}};
    for (const auto& [key, value] : scene_changes.items()) {
      const auto reply = set(key.c_str(), value);
      check(reply["ok"] && reply["state"]["settings"][key] == value && read_scene()["requested"][key] == value,
            "scene controls return per-key player settings independently of delivery");
    }
    check(set("NRDLSSSRMode", 8u)["reason"] == "invalid_value"
              && set("NRSceneFeed", 1u)["reason"] == "invalid_value"
              && set("NRScenePictureLayers", 1u)["reason"] == "invalid_value"
              && set("NRSceneInterfaceStands", 1u)["reason"] == "invalid_value",
          "scene controls reject unknown modes and non-boolean toggles");
    for (const auto& [key, value] : scene_changes.items()) {
      check(set(key.c_str(), initial_scene.at(key)).at("ok").get<bool>(), "scene control restoration");
    }
    check(read_scene().at("requested") == initial_scene, "scene changes leave the FG route intact");
    const auto requested = set("NRUnifiedDLSSSR", true);
    const auto preset = set("NRDLSSSRPreset", 11u);
    const auto editor = set("NRDLSSSRQuality", 7u);
    const auto global = set("NRDLSSSRGlobalRatio", 5000u);
    const auto separate = set("NRDLSSSRUnifiedRatio", false);
    constexpr std::array<uint32_t, sr::GAME_MODE_COUNT> RATIOS{5500, 0, 8000, 3333, 7500, 10000, 8000};
    for (size_t i = 0; i < RATIOS.size(); ++i) {
      const auto* key = runtime::kSetDlssSrRatios[i].key;
      const auto receipt = set(key, RATIOS[i]);
      check(receipt["ok"] && receipt["state"]["settings"][key] == RATIOS[i],
            "each render ratio is returned in its own setting receipt");
    }
    const auto settings = read_sr("sr-updated").at("settings");
    check(requested["ok"] && preset["ok"] && editor["ok"] && global["ok"] && separate["ok"]
              && requested["state"]["settings"]["NRUnifiedDLSSSR"] == true
              && preset["state"]["settings"]["NRDLSSSRPreset"] == 11u
              && editor["state"]["settings"]["NRDLSSSRQuality"] == 7u
              && global["state"]["settings"]["NRDLSSSRGlobalRatio"] == 5000u
              && separate["state"]["settings"]["NRDLSSSRUnifiedRatio"] == false
              && settings["NRUnifiedDLSSSR"] == true
              && settings["NRDLSSSRPreset"] == 11u && settings["NRDLSSSRQuality"] == 7u
              && settings["NRDLSSSRGlobalRatio"] == 5000u && settings["NRDLSSSRUnifiedRatio"] == false
              && settings["NRSceneFeed"] == initial_scene.at("NRSceneFeed")
              && settings["NRDLSSSRMode"] == initial_scene.at("NRDLSSSRMode")
              && settings.size() == runtime::kDlssSrSettings.size() + 1,
          "the development channel reads saved compatibility settings in each receipt and the compact SR query");
    check(set("NRUnifiedDLSSSR", 1)["reason"] == "invalid_value"
              && set("NRDLSSSRPreset", 9u)["reason"] == "invalid_value"
              && set("NRDLSSSRQuality", 8u)["reason"] == "invalid_value"
              && set("NRDLSSSRUnifiedRatio", 1)["reason"] == "invalid_value"
              && set("NRDLSSSRGlobalRatio", 3332u)["reason"] == "invalid_value"
              && set("NRDLSSSRRatioQuality", 10001u)["reason"] == "invalid_value"
              && set("NRDLSSSRRatioNativeAA", 5000.5)["reason"] == "invalid_value",
          "SR setting commands apply the same type, mode and ratio rules as saved settings");

    namespace queries = sr::provider_resolution::internal;
    float ratio = 1.5f;
    {
      const queries::RatioQuery args{.header = {.type = queries::GET_RATIO}, .mode = 1, .ratio = &ratio};
      const auto selection = sr::ResolveRatio(sr::Source::FFX, args.mode);
      const sr::provider_resolution::dev::Capture capture(true, nullptr, args, selection.basis_points, 0);
      ratio = queries::SetRatio(selection, args.mode, ratio);
    }
    sr::RenderExtent recommended{1600, 900};
    queries::SetInput(sr::ResolveRatio(sr::Source::XESS, 105), 105, {1920, 1080}, &recommended, {1280, 720}, {1920, 1080});
    check(set("NRDLSSSRUnifiedRatio", true)["ok"], "enable the common ratio through the normal setting command");
    uint32_t width = 1280, height = 720;
    queries::SetSize(sr::ResolveRatio(sr::Source::FFX, 3), 3, {1920, 1080}, &width, &height);
    const auto observed = read_sr("sr-mixed-queries");
    const auto& ffx = observed["size_queries"]["FSR"];
    const auto& xess = observed["size_queries"]["XeSS"]["by_mode"];
    check(!observed["ffx_queries"]["first"].empty(), "the first FFX query has a diagnostic receipt");
    const auto& sample = observed["ffx_queries"]["first"].back();
    check(observed["settings"]["NRDLSSSRUnifiedRatio"] == true
              && observed["settings"]["NRDLSSSRRatioPerformance"] == 5500u
              && observed["settings"]["NRDLSSSRRatioQuality"] == 8000u
              && observed["settings"]["NRDLSSSRRatioUltraQualityPlus"] == 8000u
              && ffx["ratio_mode"] == 1 && ffx["size_mode"] == 3
              && ffx["by_mode"][2]["ratio_basis_points"] == 8000u && ffx["by_mode"][2]["ratio_unified"] == false
              && ffx["by_mode"][0]["size_basis_points"] == 5000u && ffx["by_mode"][0]["size_unified"] == true
              && ffx["by_mode"][0]["returned"]["width"] == 960u
              && sample["mode"] == 1 && sample["basis_points"] == 8000u
              && sample["original_ratio"] == 1.5f && sample["returned_ratio"] == 1.25f,
          "mixed FFX queries keep the raw SDK modes and the scope in effect at each call");
    check(xess.size() == sr::GAME_MODE_COUNT && xess[6]["size_mode"] == 105
              && xess[6]["minimum"]["width"] == 1280u && xess[6]["maximum"]["height"] == 1080u
              && xess[6]["original"]["width"] == 1600u && xess[6]["returned"]["width"] == 1536u
              && xess[4]["size_queries"] == 0 && observed["size_queries"]["DLSS"]["by_mode"].size() == sr::GAME_MODE_COUNT,
          "XeSS Ultra Quality Plus retains its own recommendation and dynamic bounds");
    sr::Binding binding{.token = 1, .source = sr::Source::XESS, .requested = sr::ReadSettings(),
                        .create_preset = 11, .create_quality = 2, .render_width = 1600, .render_height = 900,
                        .output_width = 1920, .output_height = 1080, .game_mode = sr::GameMode::ULTRA_QUALITY};
    sr::ObserveEvaluation(binding, nullptr, NVSDK_NGX_Result_Success);
    const auto missing = read_sr("sr-no-ngx-report").at("sr");
    check(missing["active"] && missing["create_preset"] == 11 && missing["ngx_preset"] == -1
              && missing["game_mode"] == 4 && missing["create_quality"] == 2 && !missing["requested"].contains("quality")
              && missing["render_confirmed"] == false
              && !missing["ngx_preset_override"].get<bool>(),
          "neither a query nor a creation hint confirms an evaluated size or a preset");
    ++binding.token;
    binding.ngx_preset = 13;
    binding.ngx_preset_override = true;
    sr::ObserveEvaluation(binding, nullptr, NVSDK_NGX_Result_Success);
    const auto reported = read_sr("sr-ngx-override").at("sr");
    check(reported["active"] && reported["create_preset"] == 11 && reported["ngx_preset"] == 13
              && reported["ngx_preset_override"].get<bool>(),
          "the NGX override is attributed to the successfully evaluated feature");
    sr::ObserveEvaluation(binding, nullptr, NVSDK_NGX_Result_FAIL_UnableToInitializeFeature);
    const auto failed = read_sr("sr-failed-evaluation").at("sr");
    check(!failed["active"].get<bool>() && failed["ngx_preset"] == -1 && !failed["ngx_preset_override"].get<bool>(),
          "a failed evaluation cannot expose creation feedback as a live report");
    sr::Forget(binding);
    for (const auto* setting : runtime::kDlssSrSettings) {
      check(set(setting->key, before.at(setting->key))["ok"], "restore the original SR request");
    }
  }
  {
    const auto previous = runtime::amd_flow_refinement.load();
    const auto next = (previous == 0u ? 1u : 0u);
    const auto set_refinement = set("NRAmdFlowRefinement", next);
    check(set_refinement["ok"] && set_refinement["changes"].size() == 1
              && set_refinement["state"]["settings"]["NRAmdFlowRefinement"] == next
              && runtime::amd_flow_refinement.load() == next,
        "AMD refinement uses the persisted setting and exposes the applied request");
    check(!control::Snapshot()["settings"].contains("NRAmdFlowRefinement"),
        "AMD refinement is reported only in its request receipt to preserve the bounded status payload");
    check(set("NRAmdFlowRefinement", 2u)["reason"] == "invalid_value"
              && runtime::amd_flow_refinement.load() == next,
        "asynchronous completion cannot be requested as an AMD refinement setting");
    check(set("NRAmdFlowRefinement", previous)["ok"] && runtime::amd_flow_refinement.load() == previous,
        "AMD refinement restores the previous request");
  }
  check(set("NREditReuse", 1)["reason"] == "invalid_value", "x2 requires a JSON boolean");
  {
    const bool previous = runtime::edit_reuse_enabled.load();
    const auto reset_epoch = runtime::history_reset_epoch.load();
    const auto restore_epoch = runtime::present_restore_configuration.epoch;
    const auto toggle = set("NREditReuse", !previous);
    check(toggle["ok"] && toggle["changes"].size() == 1
            && toggle["state"]["settings"]["NREditReuse"] == !previous
            && runtime::edit_reuse_enabled.load() == !previous
            && runtime::history_reset_epoch.load() == reset_epoch
            && runtime::present_restore_configuration.epoch == restore_epoch,
        "the live x2 toggle commits only the existing request");
    check(set("NREditReuse", previous)["ok"] && runtime::edit_reuse_enabled.load() == previous
            && runtime::history_reset_epoch.load() == reset_epoch
            && runtime::present_restore_configuration.epoch == restore_epoch,
        "the same operation restores the initial x2 request and preserves both epochs");
  }
  {
    const auto previous = runtime::independent_fg_enabled.load();
    const auto history = runtime::history_reset_epoch.load();
    const auto next = (1u - previous);
    const auto toggle = set("NRIndependentFG", next);
    check(toggle["ok"] && toggle["changes"].size() == 1
            && toggle["state"]["settings"]["NRIndependentFG"] == next
            && runtime::independent_fg_enabled.load() == next,
        "the independent FG command commits the existing hook setting");
    check(set("NRIndependentFG", 2)["ok"] && runtime::independent_fg_enabled.load() == 2,
        "the independent FG command can request native guides without turning on estimation");
    check(set("NRIndependentFG", 3)["reason"] == "invalid_value" && runtime::independent_fg_enabled.load() == 2,
        "the independent FG command rejects an unsupported selection");
    check(set("NRIndependentFG", previous)["ok"] && runtime::independent_fg_enabled.load() == previous
            && runtime::history_reset_epoch.load() == history,
        "round-tripping the FG request preserves the NR history");
    check(set("NRNativeGuideSingleView", true)["reason"] == "invalid_setting"
              && set("NRNativeGuideSingleView", false)["reason"] == "invalid_setting"
              && !control::Snapshot()["settings"].contains("NRNativeGuideSingleView"),
          "DEV cannot use the retired preference to bypass automatic guide matching");
  }
  {
    const auto& count = runtime::kSetXeFGInterpolations;
    const auto& pacing = runtime::kSetXeFGHighMultiplierPacing;
    const auto saved_count = static_cast<uint32_t>(count.Get());
    const auto saved_pacing = static_cast<uint32_t>(pacing.Get());
    for (uint32_t requested : {2u, 1u, 3u, 4u, 5u}) {
      const auto reply = set(count.key, requested);
      check(reply["ok"] && reply["state"]["settings"][count.key] == requested
                && !reply["state"]["settings"].contains(pacing.key)
                && runtime::RequestedStandaloneXeFGSettings().interpolations == requested,
            "the XeFG live command uses the player's multiplier setting");
    }
    check(set(count.key, 0u)["reason"] == "invalid_value" && set(count.key, 6u)["reason"] == "invalid_value"
              && count.Get() == 5.f,
          "out-of-range XeFG multipliers keep the last valid selection");
    // The host flushes its whole cache, including changes made earlier in this scenario.
    configuration_fixture::FlushCache();
    runtime::LoadConfiguration();
    configuration_fixture::flush_cache_to_disk = true;
    {
      const auto mode = (saved_pacing == 3u ? 1u : 3u);
      const Json request{{"id", "fg-present-receipt"}, {"op", "set"}, {"key", pacing.key}, {"value", mode}};
      runtime::FgRenderScope present;
      const auto first = control::Execute(request);
      check(first["status"] == "awaiting_configuration_receipt" && pacing.Get() == saved_pacing,
            "a DEV mutation on real Present waits for the disk receipt without reporting rejection or success");
      const auto deadline = GetTickCount64() + 6000;
      while (runtime::FgConfigurationPending() && GetTickCount64() < deadline) {
        runtime::PumpFgConfiguration();
        Sleep(5);
      }
      const auto final = control::Execute(request);
      check(final.value("ok", false) && final["state"]["settings"][pacing.key] == mode && control::Execute(request) == final,
            "the same DEV request receives an idempotent final receipt after the physical write");
    }
    check(set(pacing.key, saved_pacing)["ok"], "restore the test's initial acknowledged pacing preference");
    configuration_fixture::flush_cache_to_disk = false;
    check(set(pacing.key, 2u)["reason"] == "invalid_value" && pacing.Get() == saved_pacing,
          "DEV cannot write the retired driver pacing ID");
    for (uint32_t mode : {3u, 1u, 0u}) {
      const auto reply = set(pacing.key, mode);
      if (!reply.value("ok", false) || pacing.Get() != mode) {
        std::fprintf(stderr, "DEV pacing: requested=%u, runtime=%.0f, cache=%s, reason=%s, receipt=%s\n",
            mode, pacing.Get(), runtime::ReadPresentRestoreRaw(pacing.key).value_or("missing").c_str(),
            reply.value("reason", "").c_str(), reply.value("status", "").c_str());
      }
      check(reply["ok"] && reply["state"]["settings"][pacing.key] == mode
                && !reply["state"]["settings"].contains(count.key) && pacing.Get() == mode,
            "the live queue command commits the same preference as the FG page");
    }
    check(set(pacing.key, 4u)["reason"] == "invalid_value" && set(pacing.key, saved_pacing)["ok"]
              && set(count.key, saved_count)["ok"],
          "invalid queue preferences leave settings recoverable");
  }
  check(set("NRHookPoint", 3)["reason"] == "invalid_value", "invalid hook is rejected before mutation");
  check(set("NeuralUplift", 1)["reason"] == "invalid_value", "booleans require JSON booleans");
  check(set("NRPasses", 0)["reason"] == "invalid_value", "zero pass count is rejected");
  check(control::Execute({{"id", "bad\nlog"}, {"op", "status"}})["reason"] == "invalid_request_id",
      "request ids cannot inject log lines");
  check(control::Execute({{"id", "unknown-op"}, {"op", "reset"}})["reason"] == "invalid_operation",
      "the development interface has no generic arbitrary command dispatch");
  {
    const auto* source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xD3C090});
    auto [entry, inserted] = runtime::features.try_emplace(source);
    check(inserted, "the reset fixture owns a distinct synthetic source without creating a device");
    auto& feature = entry->second;
    feature.slots[0].handle = reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0xD3C091});
    feature.slots[0].failed = true;
    feature.slots[0].fail_count = 3;
    feature.render_session = std::make_shared<runtime::FeatureState>();
    feature.render_session->slots[0].handle = reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0xD3C092});
    runtime::codec_pipeline.preparation_failed = true;
    runtime::direct_runtime_failed = true;
    runtime::processed_outputs[nullptr] = {source};
    runtime::processed_render_outputs[nullptr] = {source};
    runtime::streamline_viewports.try_emplace(90);
    const auto before = runtime::configuration_generation.load();
    const auto epoch = runtime::history_reset_epoch.load();
    const auto resets = runtime::history_reset_counts[static_cast<size_t>(runtime::HistoryResetSource::kRecreate)].load();
    const auto retired = runtime::retired_nr_features.size();
    const bool retirement_pending = runtime::nr_retirement_pending.load();
    const auto writes = configuration_writes;
    const auto settings = control::Snapshot()["settings"];
    const Json request{{"id", "reset-on"}, {"op", "reset_nr"}};
    const auto accepted = control::Execute(request);
    check(accepted["ok"] && accepted["status"] == "accepted" && accepted["reason"] == "nr_reset_requested"
            && accepted["evidence"] == "reset_requested_not_model_or_gpu_completion"
            && accepted["configuration_generation_before"] == before
            && accepted["configuration_generation_after"] == before + 1,
        "the dedicated reset acknowledges one production recreation request without claiming model or GPU completion");
    check(runtime::configuration_generation == before + 1 && runtime::history_reset_epoch == epoch + 1
            && runtime::history_reset_counts[static_cast<size_t>(runtime::HistoryResetSource::kRecreate)] == resets + 1
            && !runtime::codec_pipeline.preparation_failed && !runtime::direct_runtime_failed
            && !feature.slots[0].failed && feature.slots[0].fail_count == 0,
        "the real RecreateFeatures advances history once and clears the codec, runtime and slot failure latches");
    check(feature.slots[0].handle == nullptr && feature.render_session == nullptr
            && runtime::retired_nr_features.size() == retired + 2
            && runtime::retired_nr_features[retired].handle == reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0xD3C092})
            && runtime::retired_nr_features[retired + 1].handle == reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0xD3C091})
            && runtime::processed_outputs.empty() && runtime::processed_render_outputs.empty()
            && runtime::streamline_viewports.empty(),
        "the real reset retires both render and main slots and clears the processed-output history");
    check(configuration_writes == writes && accepted["state"]["settings"] == settings
            && accepted["state"]["configuration_generation"] == before + 1,
        "reset preserves every setting and does not write the configuration cache");
    check(control::Execute(request) == accepted && runtime::configuration_generation == before + 1
            && runtime::history_reset_epoch == epoch + 1 && runtime::retired_nr_features.size() == retired + 2,
        "same-id reset replay returns its original receipt without another real recreation");
    const auto queried = control::Execute({{"id", "reset-query"}, {"op", "status"}, {"query_id", "reset-on"}});
    check(queried["receipt"] == accepted, "a lost reset receipt remains queryable by its original id");
    auto invalid = request;
    invalid["value"] = true;
    check(control::Execute(invalid)["reason"] == "request_id_reused", "a reset id cannot be reused with different content");
    for (const char* field : {"key", "value", "confirm", "query_id", "action", "unexpected"}) {
      invalid = {{"id", "reset-extra-" + std::string(field)}, {"op", "reset_nr"}, {field, true}};
      const auto rejected = control::Execute(invalid);
      check(!rejected["ok"].get<bool>() && rejected["reason"] == "invalid_reset_request"
              && rejected.contains("configuration_generation_before") && rejected.contains("configuration_generation_after")
              && rejected["configuration_generation_before"] == before + 1
              && rejected["configuration_generation_after"] == before + 1,
          "reset rejects all additional request fields and reports the unchanged generation");
    }
    runtime::slider_pending = &runtime::kSetAdaptiveTargetFps;
    const auto busy = control::Execute({{"id", "reset-busy"}, {"op", "reset_nr"}});
    check(!busy["ok"].get<bool>() && busy["reason"] == "configuration_busy"
            && busy.contains("configuration_generation_before") && busy.contains("configuration_generation_after")
            && busy["configuration_generation_before"] == before + 1
            && busy["configuration_generation_after"] == before + 1,
        "an existing UI configuration transaction retains ownership over reset");
    runtime::slider_pending = nullptr;
    native_window_fixture::foreground_process = 0;
    const auto unfocused = control::Execute({{"id", "reset-unfocused"}, {"op", "reset_nr"}});
    check(!unfocused["ok"].get<bool>() && unfocused["reason"] == "not_foreground"
            && unfocused.contains("configuration_generation_before") && unfocused.contains("configuration_generation_after")
            && unfocused["configuration_generation_before"] == before + 1
            && unfocused["configuration_generation_after"] == before + 1,
        "reset rejects a missing or foreign foreground process without moving the real foreground");
    native_window_fixture::foreground_process = GetCurrentProcessId();
    check(control::Execute({{"id", 42}, {"op", "reset_nr"}})["reason"] == "invalid_request_id"
            && runtime::configuration_generation == before + 1 && runtime::history_reset_epoch == epoch + 1
            && runtime::retired_nr_features.size() == retired + 2 && configuration_writes == writes,
        "rejected reset requests cannot advance history, retire slots or write configuration");
    runtime::enabled = false;
    const auto off = control::Execute({{"id", "reset-off"}, {"op", "reset_nr"}});
    check(off["ok"] && off["status"] == "accepted" && !runtime::enabled
            && !off["state"]["settings"]["NeuralUplift"].get<bool>()
            && runtime::configuration_generation == before + 2 && runtime::history_reset_epoch == epoch + 2
            && runtime::history_reset_counts[static_cast<size_t>(runtime::HistoryResetSource::kRecreate)] == resets + 2
            && configuration_writes == writes,
        "reset while NR is off still uses the UI recreation contract once without enabling NR");
    runtime::enabled = true;
    runtime::features.erase(source);
    runtime::retired_nr_features.resize(retired);
    runtime::nr_retirement_pending = retirement_pending;
  }
  const auto unchanged_generation = runtime::configuration_generation.load();
  check(set("NRHookPoint", 0u)["status"] == "unchanged" && runtime::configuration_generation == unchanged_generation,
      "repeating the current stage is an acknowledged no-op without recreation");
  auto reply = set("NRHookPoint", 1u);
  check(reply["ok"] && runtime::hook_point == 1 && runtime::configuration_generation == unchanged_generation + 1,
      "Render commits and recreates through the production stage transaction");
  check(set("NRHookPoint", 0u)["ok"] && runtime::hook_point == 0, "stage returns to Upscaled with Home closed");
  const auto before_preview = configuration_writes;
  reply = set("NRHookPoint", 2u);
  check(reply["status"] == "confirmation_required" && runtime::hook_point == 0
          && configuration_writes == before_preview && !runtime::stage_edit::pending,
      "collateral stage changes return a concrete proposal without retaining a UI modal or writing configuration");
  check(reply["changes"].contains("NRPass2Stage"), "Present proposal includes the repaired second pass");
  const Json stale{{"identity", reply["identity"]}, {"changes", reply["changes"]}};
  check(set("NRAdaptiveTargetFPS", 108.f)["ok"], "adaptive target uses the registered field rule and setter");
  check(set("NRHookPoint", 2u, stale)["reason"] == "configuration_changed" && runtime::hook_point == 0,
      "a stale confirmation cannot overwrite an intervening configuration edit");
  reply = confirm("NRHookPoint", 2u);
  check(reply["ok"] && runtime::hook_point == 2 && runtime::pass_stage[0] == 3
          && reply["state"]["plan"]["valid"], "confirmed Present commits the complete production proposal");
  check(set("NRPasses", 1u)["ok"] && runtime::stack_passes == 1, "pass retirement uses the production recreation path");
  check(set("NRPass2Stage", 2u)["reason"] == "inactive_pass", "inactive pass edits cannot be silently skipped by preset scope");
  check(confirm("NRHookPoint", 0u)["ok"], "single-pass root returns to Upscaled");
  check(confirm("NRPasses", 2u)["ok"] && runtime::stack_passes == 2 && runtime::RequestedStagePlan().valid,
      "multi-pass can be restored after a single-pass stage change");
  check(set("NRAdaptiveEnabled", true)["ok"] && runtime::nr_adaptive_enabled,
      "adaptive preference is committed independently of controller readiness");
  check(set("NRAdaptiveMinScale", .67f)["ok"], "adaptive minimum uses production validation");
  check(set("NRAdaptiveLevelCount", 15u)["ok"] && runtime::nr_adaptive_selected_levels == 15u,
      "selected level count uses the registered setting without activating an experimental mode");
  check(!set("NRAdaptiveLevelCount", 16u)["ok"].get<bool>(), "unsupported level count is rejected");
  const auto saved_release_mode = runtime::disable_release_mode.load();
  const auto saved_release_proof = runtime::disabled_resources_released.load();
  const auto before_release_writes = configuration_writes;
  runtime::disabled_resources_released = false;
  reply = set("NRDisableRelease", 1u);
  const bool release_policy_applied = reply["ok"] && runtime::disable_release_mode == 1u
      && reply["state"]["settings"]["NRDisableRelease"] == 1u;
  if (!release_policy_applied) std::fprintf(stderr, "DEV_RELEASE_REPLY %s\n", reply.dump().c_str());
  check(release_policy_applied,
      "DEV can request the existing OFF release policy through production configuration");
  check(configuration_writes > before_release_writes,
      "OFF release policy is saved through the production configuration transaction");
  check(!runtime::disabled_resources_released.load(), "release policy acceptance does not manufacture completion proof");
  check(set("NRDisableRelease", 2u)["reason"] == "invalid_value" && runtime::disable_release_mode == 1u,
      "OFF release policy keeps the registered value range");
  check(set("NRDisableRelease", saved_release_mode)["ok"] && runtime::disable_release_mode == saved_release_mode,
      "DEV can restore the original OFF resource retention policy");
  check(set("NRMissingDepthPolicy", 2u)["reason"] == "invalid_setting"
            && set("NRDepthModelInput", 3u)["reason"] == "invalid_setting"
            && runtime::RequestedTemporalDepthPolicy() ==
                renodx::addons::dlss5::temporal_backend::DepthPolicy::FIXED_PLANE,
        "DEV cannot enable the source-only depth model");
  const auto workset_policy = runtime::workset_free_policy.load();
  check(set("NRWorksetFreePolicy", 0u)["reason"] == "invalid_setting"
          && runtime::workset_free_policy == workset_policy,
      "allowing the OFF release policy does not expose other compatibility settings");
  runtime::disabled_resources_released = saved_release_proof;
  const auto before_preparation_mode = control::Identity();
  const auto mode_configuration_generation = runtime::configuration_generation.load();
  reply = set("NRAdaptiveLimitedResidency", true);
  check(reply["ok"] && runtime::nr_adaptive_limited_residency.load()
          && reply["state"]["settings"]["NRAdaptiveLimitedResidency"] == true
          && runtime::nr_adaptive_selected_levels == 15u
          && control::Identity()["config_epoch"] != before_preparation_mode["config_epoch"]
          && control::Identity()["settings_hash"] != before_preparation_mode["settings_hash"]
          && runtime::configuration_generation == mode_configuration_generation,
      "preparation mode uses the registered transaction and identity without recreating compatible features or reducing levels");
  check(!set("NRAdaptiveLimitedResidency", 2u)["ok"].get<bool>(), "preparation mode rejects a non-boolean interface value");
  check(set("NRAdaptiveLimitedResidency", false)["ok"] && !runtime::nr_adaptive_limited_residency.load(),
      "the live interface can restore full preparation through the same committed setting");
  check(set("NRControlMaskEnabled", true)["ok"], "region mask activation uses the production setting");
  check(set("NRPass2ControlMaskFollowPass1", false)["ok"], "a pass can select its existing independent mask settings");
  reply = set("NRPass2ControlMaskBlue", .25f);
  check(reply["ok"] && reply["state"]["resolved_masks"][1]["rgb"][2] == .25f
          && reply["state"]["resolved_masks"][1]["evidence"] == "resolved_configuration_not_execution",
      "resolved per-pass mask values retain their configuration-only evidence label");
  check(set("NRAdaptiveEnabled", false)["ok"], "adaptive disable preserves the saved manual limit");
  check(confirm("NRHookPoint", 0u)["ok"], "the fixture returns to Upscaled before failure injection");
  configuration_fixture::dropped_key = "NRHookPoint";
  reply = set("NRHookPoint", 1u);
  check(!reply["ok"].get<bool>() && !reply["message"].get<std::string>().empty() && runtime::hook_point == 0,
      "cache-write rejection preserves the real transaction error and previous runtime values");
  const auto rejected_id = reply["id"];
  status = control::Execute({{"id", "query-rejection"}, {"op", "status"}, {"query_id", rejected_id}});
  check(status["receipt"] == reply, "a lost mutation response can be queried by its original request id");
  configuration_fixture::dropped_key.clear();
  const Json unique{{"id", "idempotent"}, {"op", "set"}, {"key", "NRHookPoint"}, {"value", 1u}};
  const auto first = control::Execute(unique);
  const auto generation = runtime::configuration_generation.load();
  check(first["ok"] && control::Execute(unique) == first && runtime::configuration_generation == generation,
      "same-id replay returns its cached receipt without repeating recreation");
  auto conflicting = unique;
  conflicting["value"] = 0u;
  check(control::Execute(conflicting)["reason"] == "request_id_reused", "reusing an id with different content is rejected");
  runtime::slider_pending = &runtime::kSetAdaptiveTargetFps;
  check(set("NRAdaptiveTargetFPS", 100.f)["reason"] == "configuration_busy", "an active UI edit retains ownership of its transaction");
  runtime::slider_pending = nullptr;
  const auto before_off = runtime::configuration_generation.load();
  reply = set("NeuralUplift", false);
  check(reply["ok"] && !runtime::enabled && !reply["state"]["settings"]["NeuralUplift"].get<bool>(),
      "OFF cleanup commits through verified production configuration and returns the actual current value");
  check(runtime::configuration_generation == before_off, "OFF does not create features to claim success");
  check(set("NeuralUplift", true)["ok"] && runtime::enabled && runtime::configuration_generation == before_off + 1,
      "NR re-enable retains production failure-latch reset and recreation");
  check(set("NeuralUplift", false)["ok"], "the offline fixture finishes with NR disabled");
  const auto experiment = [&](Json mode) {
    return control::Execute({{"id", "experiment-" + std::to_string(++serial)},
        {"op", "adaptive_feature_experiment"}, {"mode", std::move(mode)}});
  };
  const auto experiment_writes = configuration_writes;
  const auto experiment_generation = runtime::configuration_generation.load();
  const auto experiment_features = runtime::nr_features_created;
  check(experiment(true)["reason"] == "invalid_mode" && experiment(2.0)["reason"] == "invalid_mode"
          && experiment(-1)["reason"] == "invalid_mode" && experiment(4)["reason"] == "invalid_mode",
      "experimental mode accepts only the integer values zero through three");
  const bool released_before = runtime::disabled_resources_released.load();
  runtime::disabled_resources_released = false;
  runtime::enabled = true;
  runtime::slider_pending = &runtime::kSetAdaptiveTargetFps;
  check(experiment(2)["reason"] == "configuration_busy", "another configuration edit owns the experiment admission boundary");
  runtime::slider_pending = nullptr;
  check(runtime::adaptive_feature_mode.load() == runtime::AdaptiveFeatureMode::OFF,
      "rejected experiment requests leave the mode disabled");
  const Json experiment_request{{"id", "experiment-idempotent"}, {"op", "adaptive_feature_experiment"}, {"mode", 2}};
  const auto experimental = control::Execute(experiment_request);
  check(experimental["ok"] && experimental["state"]["available"]
          && experimental["state"]["experiments"]["adaptive_feature_mode"] == 2
          && experimental["state"]["settings"][runtime::kSetAdaptiveResourceStrategy.key] == 2
          && runtime::adaptive_feature_mode.load() == runtime::AdaptiveFeatureMode::UPPER_CAPACITY,
      "the legacy experiment command commits the registered setting while NR is running and resources remain allocated");
  check(control::Execute(experiment_request) == experimental,
      "same-id experimental replay returns its original receipt without another mutation");
  status = control::Execute({{"id", "query-experiment"}, {"op", "status"}, {"query_id", "experiment-idempotent"}});
  check(status["receipt"] == experimental, "the dedicated experiment operation uses the existing receipt lookup");
  auto reused_experiment = experiment_request;
  reused_experiment["mode"] = 1;
  check(control::Execute(reused_experiment)["reason"] == "request_id_reused", "a reused experimental id cannot change its requested mode");
  check(experiment(1)["ok"] && runtime::adaptive_feature_mode.load() == runtime::AdaptiveFeatureMode::RETAIN
          && experiment(3)["ok"] && runtime::adaptive_feature_mode.load() == runtime::AdaptiveFeatureMode::UPPER_CAPACITY_ON_DEMAND
          && experiment(0)["ok"] && runtime::adaptive_feature_mode.load() == runtime::AdaptiveFeatureMode::OFF
          && experiment(0)["status"] == "unchanged",
      "the dedicated operation supports RETAIN and ON_DEMAND and returns to OFF without activation claims");
  check(configuration_writes > experiment_writes && runtime::configuration_generation == experiment_generation
          && runtime::nr_features_created == experiment_features,
      "legacy experiment requests persist the official setting without immediately recreating features");
  runtime::enabled = false;
  runtime::disabled_resources_released = released_before;
  for (const auto* operation : {"bridge_adaptive_experiment", "edit_reuse_adaptive_experiment", "edit_reuse_fg_experiment"}) {
    const bool bridge = std::string_view(operation) == "bridge_adaptive_experiment";
    const bool fg = std::string_view(operation) == "edit_reuse_fg_experiment";
    auto& requested_flag = (bridge ? runtime::bridge_adaptive_experiment
                                  : (fg ? runtime::edit_reuse_fg_experiment : runtime::edit_reuse_adaptive_experiment));
    const auto* evidence_key = (bridge ? "bridge_adaptive_evidence"
                                      : (fg ? "edit_reuse_fg_evidence" : "edit_reuse_adaptive_evidence"));
    const auto boolean_experiment = [&](Json enabled) {
      return control::Execute({{"id", std::string(operation) + "-" + std::to_string(++serial)},
          {"op", operation}, {"enabled", std::move(enabled)}});
    };
    const auto boolean_identity = control::Identity();
    const auto boolean_settings = runtime::profile_ui::Snapshot(true);
    const auto boolean_writes = configuration_writes;
    const auto boolean_adaptive = runtime::CopyAdaptiveStatus();
    const auto boolean_sources = runtime::features.size();
    const auto boolean_evaluates = runtime::SourceSuccessfulEvaluations();
    const auto boolean_counters = std::tuple{runtime::edit_reuse_enabled.load(), runtime::edit_reuse_refreshes.load(),
        runtime::edit_reuse_reuses.load(), runtime::edit_reuse_fallbacks.load()};
    const auto boolean_fg = std::tuple{runtime::native_fg_public_off.load(), runtime::native_fg_declaration.load(),
        runtime::native_fg_owns.load(), runtime::native_fg_options_generation.load()};
    check(boolean_experiment(1)["reason"] == "invalid_enabled" && boolean_experiment(0)["reason"] == "invalid_enabled"
            && boolean_experiment(1.0)["reason"] == "invalid_enabled" && boolean_experiment("true")["reason"] == "invalid_enabled"
            && boolean_experiment(nullptr)["reason"] == "invalid_enabled"
            && control::Execute({{"id", std::string(operation) + "-missing"}, {"op", operation}})["reason"] == "invalid_enabled",
        "Boolean experiments require an explicit Boolean instead of a legacy mode or setting value");
    // No GPU exists in this CPU fixture; only its release-proof input is mocked.
    runtime::disabled_resources_released = false;
    check(boolean_experiment(true)["reason"] == "resources_not_released"
            && boolean_experiment(false)["reason"] == "resources_not_released"
            && !runtime::disabled_resources_released.load(),
        "neither Boolean experiment direction accepts NR OFF without the existing release proof");
    runtime::disabled_resources_released = true;
    runtime::enabled = true;
    check(boolean_experiment(true)["reason"] == "nr_running" && boolean_experiment(false)["reason"] == "nr_running",
        "both Boolean experiment directions reject a running NR chain even with a stale release flag");
    runtime::enabled = false;
    runtime::slider_pending = &runtime::kSetAdaptiveTargetFps;
    check(boolean_experiment(true)["reason"] == "configuration_busy"
            && boolean_experiment(false)["reason"] == "configuration_busy",
        "Boolean requests respect the existing UI transaction owner in both directions");
    runtime::slider_pending = nullptr;
    {
      std::atomic_bool held{false};
      std::jthread owner([&](std::stop_token stop) {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        held.store(true, std::memory_order_release);
        while (!stop.stop_requested()) {
          Sleep(1);
        }
      });
      const auto deadline = runtime::SteadyNowNs() + 1'000'000'000LL;
      while (!held.load(std::memory_order_acquire) && runtime::SteadyNowNs() < deadline) {
        Sleep(1);
      }
      check(held.load(std::memory_order_acquire), "the CPU fixture owns the actual runtime mutex on another thread");
      check(boolean_experiment(true)["reason"] == "runtime_busy" && boolean_experiment(false)["reason"] == "runtime_busy",
          "Boolean experiment mutation never waits on another runtime owner");
    }
    check(!requested_flag.load(), "rejected Boolean requests cannot enable the experiment");
    const Json boolean_request{{"id", std::string(operation) + "-idempotent"}, {"op", operation}, {"enabled", true}};
    const auto boolean_enabled = control::Execute(boolean_request);
    auto enabled_identity = boolean_identity;
    enabled_identity["experiments"][operation] = true;
    check(boolean_enabled["ok"] && boolean_enabled["state"]["available"]
            && boolean_enabled["identity"] == enabled_identity && requested_flag.load()
            && boolean_enabled["state"]["edit_reuse"]["xefg_off_sources"].is_array()
            && boolean_enabled["state"]["edit_reuse"]["xefg_off_sources"].empty()
            && boolean_enabled["state"]["experiments"][evidence_key] == "requested_enabled_not_activation",
        "Boolean enable publishes only the independent requested flag and its confirmation identity");
    check(control::Execute(boolean_request) == boolean_enabled, "same-id Boolean enable returns the original receipt");
    if (fg) {
      const auto observed = boolean_enabled["state"]["edit_reuse"]["fg_observation"];
      check(observed["state"] == "armed" && observed["source_frames"] == 0 && observed["events"].empty()
              && observed["first_source_prefix_complete"] == false,
          "FG experiment arms bounded observation without inventing a source frame or complete prefix");
    }
    status = control::Execute({{"id", "query-" + std::string(operation)}, {"op", "status"}, {"query_id", boolean_request["id"]}});
    check(status["receipt"] == boolean_enabled, "lost Boolean enable receipts use the existing status lookup");
    auto reused_boolean = boolean_request;
    reused_boolean["enabled"] = false;
    check(control::Execute(reused_boolean)["reason"] == "request_id_reused", "reused Boolean ids cannot change the requested flag");
    if (fg) {
      check(boolean_experiment(true)["status"] == "unchanged"
              && control::Snapshot()["edit_reuse"]["fg_observation"]["request_generation"]
                  == boolean_enabled["state"]["edit_reuse"]["fg_observation"]["request_generation"],
          "unchanged FG enable preserves the observation request generation");
    }
    check(set("NRAdaptiveTargetFPS", runtime::nr_adaptive_target_fps.load(),
              {{"identity", boolean_identity}, {"changes", {{"NRAdaptiveTargetFPS", runtime::nr_adaptive_target_fps.load()}}}})["reason"]
            == "configuration_changed",
        "a pre-experiment confirmation cannot commit after the Boolean identity changes");
    runtime::enabled = true;
    check(boolean_experiment(false)["reason"] == "nr_running" && requested_flag.load(),
        "disabling an enabled Boolean experiment also requires NR OFF");
    runtime::enabled = false;
    runtime::disabled_resources_released = false;
    check(boolean_experiment(false)["reason"] == "resources_not_released" && requested_flag.load(),
        "disabling an enabled Boolean experiment never bypasses resource retirement");
    runtime::disabled_resources_released = true;
    check(boolean_experiment(false)["ok"] && !requested_flag.load()
            && boolean_experiment(true)["ok"] && requested_flag.load()
            && boolean_experiment(false)["ok"] && boolean_experiment(false)["status"] == "unchanged",
        "Boolean requested state can turn off, reopen and return to its default without changing ordinary settings");
    const auto after_boolean = runtime::CopyAdaptiveStatus();
    check(control::Identity() == boolean_identity && runtime::profile_ui::Snapshot(true) == boolean_settings
            && configuration_writes == boolean_writes && runtime::configuration_generation == experiment_generation
            && runtime::nr_features_created == experiment_features && runtime::features.size() == boolean_sources
            && runtime::SourceSuccessfulEvaluations() == boolean_evaluates
            && boolean_counters == std::tuple{runtime::edit_reuse_enabled.load(), runtime::edit_reuse_refreshes.load(),
                runtime::edit_reuse_reuses.load(), runtime::edit_reuse_fallbacks.load()}
            && runtime::disabled_resources_released.load(),
        "Boolean requests neither persist settings, evaluate/create sources/models nor change x2 counters or release proof");
    check(boolean_fg == std::tuple{runtime::native_fg_public_off.load(), runtime::native_fg_declaration.load(),
              runtime::native_fg_owns.load(), runtime::native_fg_options_generation.load()}
            && after_boolean.generation == boolean_adaptive.generation && after_boolean.reason == boolean_adaptive.reason
            && after_boolean.requested == boolean_adaptive.requested && after_boolean.applied == boolean_adaptive.applied,
        "request acceptance cannot manufacture FG Off, an eligible source or an actual applied tier");
    runtime::disabled_resources_released = released_before;
  }
#include "nr_edit_fg_observation_cases.hpp"
  {
    const Json request{{"id", "fg-observation-receipt"}, {"op", "edit_reuse_fg_experiment"}, {"enabled", false}};
    const auto receipt = control::Execute(request);
    const auto reply = control::Execute({{"id", "fg-observation-receipt-query"}, {"op", "status"},
        {"query_id", request["id"]}});
    const auto& summary = receipt["state"]["edit_reuse"]["fg_observation"];
    constexpr size_t serialized_events =
#if defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
        16;
#else
        64;
#endif
    // Process and thread IDs alone can tip a full trace plus receipt over 64 KiB.
    // Only accept a split reply when reconstructing that exact packet proves it cannot fit.
    constexpr auto frame_limit = renodx::addons::dlss5::dev_control_pipe::internal::MAX_FRAME_BYTES;
    const auto complete_trace = [&](const Json& combined) {
      const auto plain = control::Execute({{"id", "fg-receipt-trace"}, {"op", "status"}});
      const auto& events = plain["state"]["edit_reuse"]["fg_observation"]["events"];
      const auto& trace = combined["state"]["edit_reuse"]["fg_observation"];
      if (events.size() != serialized_events || plain.dump().size() >= frame_limit || trace["event_count"] != 64) {
        return false;
      }
      if (!trace.value("events_in_status_without_receipt", false)) return trace["events"] == events;
      if (!trace["events"].empty()) return false;
      auto reconstructed = combined;
      auto& full = reconstructed["state"]["edit_reuse"]["fg_observation"];
      full.erase("events_in_status_without_receipt");
      full["events"] = events;
      return reconstructed.dump().size() > frame_limit;
    };
    check(summary["event_count"] == 64 && summary["events"].empty() && summary["events_in_status_only"] == true
            && complete_trace(reply),
        "mutation receipts keep the trace summary while status follows the build's documented event limit");
    check(reply["receipt"] == receipt && control::Execute(request) == receipt
            && reply.dump().size() < renodx::addons::dlss5::dev_control_pipe::internal::MAX_FRAME_BYTES,
        "a full observation plus its idempotent cached receipt fits the existing pipe frame limit");
    std::printf("FG metadata status plus receipt bytes=%zu\n", reply.dump().size());
    namespace source = renodx::addons::dlss5::fg::native_options::frame_source;
    struct RestoreEvaluateObservation {
      source::EvaluateEvents evaluations;
      bool edit_reuse = runtime::edit_reuse_enabled.exchange(true);
      bool experiment = runtime::edit_reuse_fg_experiment.exchange(true);
      Json request = control::last_request;
      Json receipt = control::last_receipt;
      RestoreEvaluateObservation() {
        std::unique_lock lock(source::state.mutex);
        evaluations = source::state.metadata.evaluations;
        auto& observed = source::state.metadata.evaluations;
        for (auto& feature : observed.features) feature.enters = UINT64_MAX;
        observed.ngx_fg_calls = observed.ngx_fg_under_dlssg = UINT64_MAX;
      }
      ~RestoreEvaluateObservation() {
        std::unique_lock lock(source::state.mutex);
        source::state.metadata.evaluations = evaluations;
        runtime::edit_reuse_enabled = edit_reuse;
        runtime::edit_reuse_fg_experiment = experiment;
        control::last_request = request;
        control::last_receipt = receipt;
      }
    } restore;
    const Json max_request{{"id", "native-evaluate-summary-receipt"},
        {"op", "edit_reuse_fg_experiment"}, {"enabled", true}};
    const auto max_receipt = control::Execute(max_request);
    const auto maximum = control::Execute({{"id", "native-evaluate-summary-query"}, {"op", "status"},
        {"query_id", max_request["id"]}});
    const auto& native_evaluate = maximum["state"]["edit_reuse"]["native_evaluate"];
    check(native_evaluate["feature_order"] == Json::array({sl::kFeatureDLSS, sl::kFeatureDLSS_RR, sl::kFeatureDLSS_G, "other"})
            && native_evaluate["feature_calls"] == Json::array({UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX})
            && native_evaluate["ngx_fg_calls"] == UINT64_MAX && native_evaluate["ngx_fg_under_dlssg"] == UINT64_MAX
            && native_evaluate["evidence"] == "cpu_calls_only",
        "gateway status reports fixed feature buckets and CPU call counters without truncating uint64 values");
    check(!max_receipt["state"]["edit_reuse"].contains("native_evaluate")
            && maximum["receipt"] == max_receipt && control::Execute(max_request) == max_receipt
            && complete_trace(maximum)
            && maximum.dump().size() < renodx::addons::dlss5::dev_control_pipe::internal::MAX_FRAME_BYTES,
        "maximum gateway counters preserve the full trace and original receipt within the unchanged pipe limit");
    std::printf("Native gateway summary bytes=%zu; full status plus receipt bytes=%zu\n",
        native_evaluate.dump().size(), maximum.dump().size());
    for (const auto* setting : {&runtime::kSetXeFGInterpolations, &runtime::kSetXeFGHighMultiplierPacing,
             &runtime::kSetUnifiedDlssSr, &runtime::kSetDlssSrPreset, &runtime::kSetDlssSrQuality,
             &runtime::kSetDlssSrUnifiedRatio, &runtime::kSetDlssSrGlobalRatio, &runtime::kSetDlssSrRatios[6],
             &runtime::kSetVideoSrPassesBefore, &runtime::kSetHdrHudProtection,
             &runtime::kSetFoveatedEnabled, &runtime::kSetLookUpsample}) {
      const auto value = runtime::preset_ui::ReadSetting(setting->key);
      const Json set_request{{"id", std::string("maximum-status-") + setting->key},
          {"op", "set"}, {"key", setting->key}, {"value", value}};
      const auto receipt = control::Execute(set_request);
      const auto status = control::Execute({{"id", "maximum-xefg-status"}, {"op", "status"}, {"query_id", set_request["id"]}});
      const auto& settings = status["state"]["settings"];
      const auto& observation = status["state"]["edit_reuse"]["fg_observation"];
      const auto event_size = observation["events"].size();
      const auto bytes = status.dump().size();
      std::printf("Maximum status plus %s receipt bytes=%zu; events=%zu\n", setting->key, bytes, event_size);
      check(receipt["ok"] && receipt["state"]["settings"][setting->key] == value && status["receipt"] == receipt
                && !settings.contains(setting->key)
                && !settings.contains(runtime::kSetXeFGInterpolations.key)
                && !settings.contains(runtime::kSetXeFGHighMultiplierPacing.key)
                && !settings.contains(runtime::kSetFoveatedEnabled.key) && !settings.contains(runtime::kSetLookUpsample.key)
                && complete_trace(status)
                && bytes < renodx::addons::dlss5::dev_control_pipe::internal::MAX_FRAME_BYTES,
            "a maximum status query fits with the requested receipt-only setting and identifies any separate trace");
    }
    const auto plain = control::Execute({{"id", "maximum-xefg-plain"}, {"op", "status"}});
    check(plain["receipt"].is_null()
              && plain["state"]["edit_reuse"]["fg_observation"]["events"].size() == serialized_events
              && plain.dump().size() < renodx::addons::dlss5::dev_control_pipe::internal::MAX_FRAME_BYTES,
          "plain status still returns the complete trace after XeFG receipt queries");
    const auto saved_marker = runtime::fg_output_marker_window;
    runtime::fg_output_marker_window = {.binding = {.source = UINTPTR_MAX, .source_generation = UINT64_MAX,
        .provider = UINT64_MAX, .context = UINTPTR_MAX, .environment_generation = UINT64_MAX},
        .request_generation = UINT64_MAX, .recorded = UINT32_MAX, .refreshes = UINT32_MAX, .reuses = UINT32_MAX,
        .first_sequence = UINT64_MAX, .last_sequence = UINT64_MAX, .armed_ns = INT64_MAX};
    const auto marker_projection = control::Execute({{"id", "marker-budget"}, {"op", "fg_output_marker"}, {"action", "status"}});
    runtime::fg_output_marker_window = saved_marker;
    auto marker_combined = plain;
    marker_combined["receipt"] = marker_projection;
    check(marker_projection.dump().size() < 2048
            && marker_combined.dump().size() < renodx::addons::dlss5::dev_control_pipe::internal::MAX_FRAME_BYTES
            && marker_combined["state"]["edit_reuse"]["fg_observation"]["events"].size() == serialized_events,
        "maximum marker scalars and the complete existing status trace fit without duplicating or truncating events");
    namespace provider = renodx::addons::dlss5::sr::provider_resolution;
    uint32_t width = 2560, height = 1440;
    const provider::internal::SizeQuery query{.header = {.type = provider::internal::GET_SIZE},
        .display = {3840, 2160}, .mode = 1, .width = &width, .height = &height};
    constexpr auto capacity = provider::dev::Trace{}.samples.size();
    for (size_t i = 0; i < capacity; ++i) {
      const provider::dev::Capture capture(true, nullptr, query, 0, 0);
    }
    // SR status is read-only. Only a mutation is echoed by status(query_id).
    const Json stop{{"id", "sr-marker-budget-stop"}, {"op", "sr_output_marker"}, {"action", "stop"}};
    const auto stopped = control::Execute(stop);
    const auto sr_projection = control::Execute({{"id", "sr-marker-budget"}, {"op", "sr_output_marker"}, {"action", "status"}});
    const auto combined = control::Execute({{"id", "sr-budget-query"}, {"op", "status"}, {"query_id", stop["id"]}});
    check(sr_projection["ffx"].contains("seen_dispatch") && sr_projection["ffx"].contains("last_create_type")
              && sr_projection["xess"].contains("installed") && sr_projection["ffx_queries"]["first"].size() == capacity
              && sr_projection["ffx_queries"]["first"].back()["basis_points"] == 0
              && sr_projection.dump().size() < frame_limit && stopped["ok"] && stopped.dump().size() < frame_limit
              && combined["receipt"] == stopped && complete_trace(combined) && combined.dump().size() < frame_limit,
          "all SR samples, the cached stop receipt and the complete FG trace fit the bounded status protocol");
    std::printf("SR query bytes=%zu; status plus marker receipt bytes=%zu\n",
                sr_projection.dump().size(), combined.dump().size());
    runtime::edit_reuse_fg_experiment = false;
    check(!control::Snapshot()["edit_reuse"].contains("native_evaluate"),
        "disabling the experiment removes the additional diagnostics without clearing retained observations");
  }
  {
    namespace screenshot = renodx::addons::dlss5::screenshot;
    const auto before_identity = control::Identity();
    const auto before_history = runtime::history_reset_epoch.load();
    const auto before_writes = configuration_writes;
    const auto before_route = runtime::hook_point.load();
    auto project = std::filesystem::current_path();
    while (project.filename() != L"RenoDX-DLSSNR-Nexus" && project.has_parent_path()
           && project.parent_path() != project) project = project.parent_path();
    check(project.filename() == L"RenoDX-DLSSNR-Nexus", "ROI control fixture resolves the authorized project");
    {
      namespace capture = runtime::video_capture;
      const auto observe = [] {
        return control::Execute({{"id", "video-observe"}, {"op", "sr_output_marker"}, {"action", "video_status"}});
      };
      const auto initial = observe();
      const auto observe_hdr = [] {
        return control::Execute({{"id", "hdr-pair-observe"}, {"op", "sr_output_marker"}, {"action", "hdr_status"}});
      };
      check(!control::Execute({{"id", "hdr-pair-missing"}, {"op", "sr_output_marker"}, {"action", "hdr_capture"}})["ok"]
                && control::Execute({{"id", "hdr-pair-drive"}, {"op", "sr_output_marker"}, {"action", "hdr_measure"},
                                     {"output_directory", "C:/invalid"}})["reason"] == "invalid_output_directory"
                && !control::Execute({{"id", "hdr-pair-invalid"}, {"op", "sr_output_marker"}, {"action", "hdr_status"},
                                      {"stage", "sr"}})["ok"]
                && observe_hdr()["capture"]["status"] == "idle", "HDR pair capture requires its own explicit destination");
      check(initial["ok"] && initial["capture"]["status"] == "idle"
                && !control::Execute({{"id", "video-missing"}, {"op", "sr_output_marker"}, {"action", "video_capture"}})["ok"]
                && control::Execute({{"id", "video-drive"}, {"op", "sr_output_marker"}, {"action", "video_capture"},
                                     {"output_directory", "C:/invalid"}})["reason"] == "invalid_output_directory"
                && !control::Execute({{"id", "video-status-invalid"}, {"op", "sr_output_marker"},
                                      {"action", "video_status"}, {"stage", "sr"}})["ok"]
                && observe()["capture"] == initial["capture"], "video capture requires an explicit, separate request");
      std::filesystem::path parent;
      if (screenshot::ResolveCaptureParent(project / L"tmp", &parent)) {
        const auto utf8 = parent.u8string();
        const Json request{{"id", "video-arm"}, {"op", "sr_output_marker"}, {"action", "video_capture"},
                           {"output_directory", std::string(utf8.begin(), utf8.end())}};
        const auto receipt = control::Execute(request);
        const auto wait_for = [](const char* phase, capture::Kind kind = capture::Kind::VIDEO) {
          const auto deadline = GetTickCount64() + 3000;
          while (std::strcmp(capture::Read(kind).phase, phase) != 0 && GetTickCount64() < deadline) Sleep(1);
          return std::strcmp(capture::Read(kind).phase, phase) == 0;
        };
        check(receipt["ok"] && wait_for("armed") && observe()["capture"]["capture_id"] == receipt["capture"]["capture_id"]
                  && control::Execute(request) == receipt, "video status polling preserves the original one-shot receipt");
        auto other = request;
        other["id"] = "video-busy";
        check(control::Execute(other)["reason"] == "capture_busy", "a second request cannot replace the armed capture");
        const renodx::addons::dlss5::temporal_backend::HdrTargetDx12 hdr_target{};
        capture::Record(&request, {}, renodx::addons::dlss5::sr::Api::DX12, {}, hdr_target);
        check(observe()["capture"]["status"] == "armed", "an HDR base cannot claim a VSR capture");
        capture::Record(&request, {}, renodx::addons::dlss5::sr::Api::DX12, {});
        check(wait_for("failed") && observe()["capture"]["reason"] == "invalid_source"
                  && observe()["capture"]["directory"] == "" && control::Identity() == before_identity
                  && runtime::history_reset_epoch == before_history && runtime::hook_point == before_route
                  && configuration_writes == before_writes,
              "a missing source releases the request without files, settings, history changes or GPU access");
        const auto previous_video = observe()["capture"];
        for (const auto* action : {"hdr_measure", "hdr_capture"}) {
          Json hdr_request = request;
          hdr_request["id"] = action;
          hdr_request["action"] = action;
          const auto hdr_receipt = control::Execute(hdr_request);
          check(hdr_receipt["ok"] && wait_for("armed", capture::Kind::HDR_CAPTURE)
                    && observe_hdr()["capture"]["capture_id"] == hdr_receipt["capture"]["capture_id"]
                    && observe_hdr()["capture"]["raw"] == (std::string_view(action) == "hdr_capture")
                    && control::Execute(hdr_request) == hdr_receipt, "HDR pair polling preserves the request and export type");
          capture::Record(&request, {}, renodx::addons::dlss5::sr::Api::DX12, {});
          check(observe_hdr()["capture"]["status"] == "armed", "a VSR frame cannot claim the final HDR request");
          capture::Record(&request, {}, renodx::addons::dlss5::sr::Api::DX12, {}, hdr_target);
          check(wait_for("failed", capture::Kind::HDR_CAPTURE) && observe_hdr()["capture"]["reason"] == "invalid_source"
                    && observe_hdr()["capture"]["directory"] == "" && observe()["capture"] == previous_video
                    && configuration_writes == before_writes, "HDR capture failures are independent of VSR and settings");
        }
      }
      const uint32_t packed[]{0, 0x003fffffu, 1023u, 0};
      D3D12_SUBRESOURCE_FOOTPRINT shape{DXGI_FORMAT_R10G10B10A2_UNORM, 1, 2, 1, 8};
      const auto pq = capture::MeasureHdrPlane(packed, shape, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, 203);
      check(pq["valid_pixels"] == 2 && pq["below_0_01_nits"] == 1 && pq["outside_bt709"] == 1
                && pq["outside_bt2020"] == 0 && pq["above_reference"] == 1
                && std::abs(pq["peak_y_nits"].get<float>() - 2627.f) < .1f
                && std::abs(pq["peak_bt2020_channel_nits"].get<float>() - 10000.f) < .1f,
            "PQ metrics decode RGB10A2, ignore row padding and separate peak luminance from peak component");
      const auto external_pq = capture::HdrPlaneMeasurement(packed, shape, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 203,
                                                           DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
      const auto unconfirmed = capture::HdrPlaneMeasurement(packed, shape, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 203);
      const auto native_pq = capture::HdrPlaneMeasurement(packed, shape, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, 203);
      check(external_pq["color_space"] == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                && external_pq["content_color_space"] == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                && external_pq["content_color_space_source"] == "external_effect" && external_pq["stats"] == pq
                && native_pq["stats"] == pq && native_pq["content_color_space_source"] == "declared"
                && unconfirmed["content_color_space"] == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                && unconfirmed["stats"]["encoding"] == "srgb_bt709_reference"
                && unconfirmed["stats"]["peak_y_nits"].get<float>() < 44.f,
            "HDR input stats use an exact effect receipt while preserving the declared space; format alone cannot prove PQ");
      const uint8_t pq8[]{255, 0, 0, 255};
      const D3D12_SUBRESOURCE_FOOTPRINT packed8{DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 4};
      const auto external_pq8 = capture::HdrPlaneMeasurement(pq8, packed8, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 203,
                                                            DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
      check(external_pq8["stats"]["encoding"] == "pq_bt2020"
                && std::abs(external_pq8["stats"]["peak_y_nits"].get<float>() - 2627.f) < .1f
                && capture::MeasureHdrPlane(pq8, packed8, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, 203).is_null(),
            "only a confirmed external PQ receipt admits packed 8-bit PQ input statistics");
      shape = {DXGI_FORMAT_R16G16B16A16_FLOAT, 2, 1, 1, 16};
      const uint16_t half[]{0x3c00, 0x3c00, 0x3c00, 0, 0x7e00, 0, 0, 0};
      const auto linear = capture::MeasureHdrPlane(half, shape, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, 203);
      check(linear["valid_pixels"] == 1 && linear["nonfinite_pixels"] == 1
                && std::abs(linear["mean_y_nits"].get<float>() - 80.f) < .01f
                && capture::MeasureHdrPlane(half, shape, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, 203).is_null(),
            "scRGB preserves the 80 nit unit, reports nonfinite values and rejects an incompatible declaration");
      const auto external_linear = capture::HdrPlaneMeasurement(half, shape, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 203,
                                                               DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
      check(external_linear["color_space"] == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                && external_linear["content_color_space"] == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                && external_linear["stats"] == linear
                && capture::HdrPlaneMeasurement(half, shape, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 203)["stats"].is_null(),
            "confirmed external scRGB uses absolute 80 nit units; unidentified float is not assumed HDR");
      const uint16_t half_mid[]{0x3800, 0x3800, 0x3800, 0};
      const D3D12_SUBRESOURCE_FOOTPRINT fp16_shape{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 1, 1, 8};
      const auto explicit_fp16 = [&](uint32_t transfer) {
        return capture::HdrPlaneMeasurement(half_mid, fp16_shape, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, 203,
                                             DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, transfer)["stats"]["mean_y_nits"].get<float>();
      };
      check(std::abs(explicit_fp16(1) - 203.f * .21404114f) < .02f
            && std::abs(explicit_fp16(2) - 101.5f) < .02f
            && std::abs(explicit_fp16(3) - 203.f * std::pow(.5f, 2.2f)) < .02f
            && std::abs(explicit_fp16(4) - 203.f * std::pow(.5f, 2.4f)) < .02f,
            "external FP16 SDR measurements use the completed effect actual transfer");
      const uint8_t red[]{0, 0, 255, 0};
      shape = {DXGI_FORMAT_B8G8R8A8_UNORM, 1, 1, 1, 4};
      const auto sdr = capture::MeasureHdrPlane(red, shape, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 203);
      check(std::abs(sdr["mean_y_nits"].get<float>() - .2126f * 203.f) < .01f,
            "the SDR reference uses source channel order and the configured paper white");
    }
    {
      const auto observe = [] {
        return control::Execute({{"id", "hdr-observe"}, {"op", "hdr_roi_capture"}, {"action", "status"}});
      };
      Json request{{"id", "hdr-one-shot"}, {"op", "hdr_roi_capture"}, {"action", "arm"},
          {"roi", {{"x", 12}, {"y", 14}, {"width", 128}, {"height", 64}}}};
      auto invalid = request;
      invalid["id"] = "hdr-invalid";
      invalid["roi"]["width"] = 0;
      check(observe()["capture"]["status"] == "idle" && !control::Execute(invalid)["ok"]
                && !screenshot::internal::configured_hdr_plan, "invalid HDR ROI leaves no plan");
      invalid["id"] = "hdr-untyped";
      invalid["roi"]["width"] = 1.0;
      check(!control::Execute(invalid)["ok"], "HDR ROI requires four integers");
      std::filesystem::path base;
      if (screenshot::ResolveCaptureParent(renodx::utils::path::GetReShadeBasePath(), &base)) {
        const auto was_enabled = runtime::enabled.exchange(true);
        const auto was_hdr = runtime::present_hdr_pedestal_active.exchange(false);
        const auto last_present = runtime::last_present_steady_ns.exchange(runtime::SteadyNowNs());
        const auto old_width = runtime::last_output_width.exchange(3840);
        const auto old_height = runtime::last_output_height.exchange(2160);
        const auto previous_worker = screenshot::internal::worker_started.exchange(true);
        invalid = request;
        invalid["id"] = "hdr-unavailable";
        check(control::Execute(invalid)["reason"] == "hdr_present_unavailable" && !screenshot::IsArmed(),
            "HDR capture waits for an actual supported Present");
        runtime::present_hdr_pedestal_active = true;
        invalid["id"] = "hdr-outside";
        invalid["roi"]["x"] = 3800;
        check(control::Execute(invalid)["reason"] == "hdr_roi_outside_present" && !screenshot::IsArmed(),
            "HDR capture rejects an ROI outside the last output");
        const auto armed = control::Execute(request);
        check(armed["ok"] && armed["capture"]["status"] == "armed" && screenshot::WantsFinalPresent()
                  && screenshot::internal::configured_hdr_plan
                  && screenshot::internal::configured_hdr_plan->mode == screenshot::HdrCaptureMode::MODEL_TRACE,
            "DEV arms the real H0 ModelTrace final-Present operation");
        check(observe()["capture"] == armed["capture"] && control::Execute(request) == armed,
            "polling and immediate replays preserve the same armed receipt");
        invalid = request;
        invalid["id"] = "hdr-busy";
        check(control::Execute(invalid)["reason"] == "capture_busy"
                  && observe()["capture"]["capture_id"] == "hdr-one-shot",
            "a competing capture keeps the original ROI and ID");
        screenshot::FailRequest("no_nr_frame", "no_eligible_hdr_present");
        const auto failed = observe()["capture"];
        check(failed["status"] == "no_nr_frame" && failed["capture_id"] == "hdr-one-shot"
                  && failed["reason"] == "no_eligible_hdr_present" && !screenshot::IsArmed()
                  && !screenshot::internal::configured_hdr_plan && !screenshot::internal::stage_busy,
            "an unclaimed one-shot failure publishes the original ID and releases the plan");
        request["id"] = "hdr-completes";
        const auto second = control::Execute(request);
        check(second["ok"], "another HDR sample can arm after failed acquisition");
        if (second["ok"]) {
          const auto serial = second["capture"]["serial"].get<uint64_t>();
          // Model the existing handoff: a claimed frame owns the one-shot serial, then the worker publishes it.
          {
            std::scoped_lock lock(screenshot::internal::state_mutex);
            screenshot::internal::configured_hdr_plan.reset();
            screenshot::internal::capture_requested = false;
            screenshot::internal::stage_busy = false;
          }
          const auto unrelated_serial = screenshot::internal::capture_serial.fetch_add(1) + 1;
          screenshot::internal::PublishFinished({.serial = unrelated_serial, .outcome = "written"});
          check(observe()["capture"]["status"] == "armed", "another capture's worker result cannot complete this ID");
          screenshot::internal::PublishFinished({.serial = serial, .outcome = "written", .meta = base / "hdr-fixture.meta.txt"});
          const auto completed = observe()["capture"];
          check(completed["capture_id"] == "hdr-completes" && completed["serial"] == serial
                    && completed["status"] == "written" && !completed["meta"].get<std::string>().empty(),
              "the worker result is observable with the same request ID and destination");
        }
        screenshot::internal::worker_started = previous_worker;
        runtime::last_output_width = old_width;
        runtime::last_output_height = old_height;
        runtime::last_present_steady_ns = last_present;
        runtime::present_hdr_pedestal_active = was_hdr;
        runtime::enabled = was_enabled;
        check(control::Identity() == before_identity && runtime::history_reset_epoch == before_history
                  && runtime::hook_point == before_route && configuration_writes == before_writes,
            "HDR observation and capture do not write settings, reset history or change the configured route");
      }
    }
    const auto output = project / L"tmp" / L"mafia-same-frame-roi" / L"dev-control-contract";
    const auto worker_started = screenshot::internal::worker_started.exchange(true);
    const Json request{{"id", "roi-idempotent"}, {"op", "inline_restore_roi"},
        {"output_directory", output.string()}};
    const auto armed = control::Execute(request);
    const auto request_id = screenshot::internal::inline_restore_request_id.load();
    check(armed["ok"] && armed["status"] == "armed"
            && armed["state"]["inline_restore_roi"]["status"] == "armed",
        "dedicated ROI operation arms without a device or configuration edits");
    check(control::Execute(request) == armed && screenshot::internal::inline_restore_request_id == request_id,
        "same-id ROI replay returns the original receipt without rearming");
    status = control::Execute({{"id", "roi-status"}, {"op", "status"}, {"query_id", "roi-idempotent"}});
    check(status["receipt"] == armed && status["state"]["inline_restore_roi"]["status"] == "armed",
        "ROI progress and cached receipt are observable through status");
    check(control::Execute({{"id", "roi-busy"}, {"op", "inline_restore_roi"},
              {"output_directory", output.string()}})["reason"] == "capture_busy",
        "a different ROI request cannot replace the armed capture");
    check(control::Identity() == before_identity && runtime::history_reset_epoch == before_history
            && runtime::hook_point == before_route && configuration_writes == before_writes,
        "ROI arm, status and retries write no settings, reset no history and change no route");
    screenshot::AbortPending();
    check(!screenshot::internal::inline_restore_active
            && control::Snapshot()["inline_restore_roi"]["status"] == "failed",
        "aborting an unclaimed ROI request releases its slot and records failure");
    screenshot::internal::worker_started = worker_started;
  }
  {
    // Synthetic IAT ownership with a real Win32 protection failure; no SDK or Shutdown is invoked.
    struct CallerIdentityFixture {
      void** previous_slot = runtime::get_module_filename_iat;
      void* previous_original = runtime::original_get_module_filename;
      decltype(runtime::real_get_module_filename) previous_real = runtime::real_get_module_filename;
      void* page = nullptr;
      ~CallerIdentityFixture() {
        runtime::get_module_filename_iat = previous_slot;
        runtime::original_get_module_filename = previous_original;
        runtime::real_get_module_filename = previous_real;
        if (page != nullptr) {
          VirtualFree(page, 0, MEM_RELEASE);
        }
      }
    } identity_fixture;
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    identity_fixture.page = VirtualAlloc(nullptr, system_info.dwPageSize, MEM_RESERVE, PAGE_NOACCESS);
    check(identity_fixture.page != nullptr, "reserve an uncommitted synthetic IAT page without creating a device");
    auto** synthetic_slot = static_cast<void**>(identity_fixture.page);
    auto* original = reinterpret_cast<void*>(GetModuleFileNameW);
    auto* stub = reinterpret_cast<void*>(runtime::CallerGetModuleFileNameW);
    runtime::get_module_filename_iat = synthetic_slot;
    runtime::original_get_module_filename = original;
    runtime::real_get_module_filename = GetModuleFileNameW;
    check(!runtime::RestoreCallerIdentity() && runtime::get_module_filename_iat == synthetic_slot
            && runtime::original_get_module_filename == original && runtime::real_get_module_filename == GetModuleFileNameW,
        "real VirtualProtect failure on an uncommitted page retains all three caller identity references");
    const auto kernel_module = GetModuleHandleW(L"kernel32.dll");
    check(kernel_module != nullptr && kernel_module != runtime::addon_module, "the fallback probe names a real non-addon module");
    std::array<wchar_t, MAX_PATH> expected{}, actual{};
    const auto length = GetModuleFileNameW(kernel_module, expected.data(), static_cast<DWORD>(expected.size()));
    check(length > 0 && length < expected.size()
            && runtime::CallerGetModuleFileNameW(kernel_module, actual.data(), static_cast<DWORD>(actual.size())) == length
            && std::equal(expected.begin(), expected.begin() + length, actual.begin()),
        "failed restoration leaves the real GetModuleFileNameW fallback callable");
    check(VirtualAlloc(identity_fixture.page, system_info.dwPageSize, MEM_COMMIT, PAGE_READWRITE) == identity_fixture.page,
        "commit the same synthetic IAT page before retrying restoration");
    *synthetic_slot = stub;
    DWORD previous_protection = 0;
    check(VirtualProtect(identity_fixture.page, system_info.dwPageSize, PAGE_READONLY, &previous_protection) != FALSE,
        "the committed synthetic IAT has its original read-only protection");
    check(runtime::InstallCallerIdentity() && *synthetic_slot == stub
            && runtime::original_get_module_filename == original && runtime::real_get_module_filename == GetModuleFileNameW,
        "reinstalling the tracked patch cannot wrap its own stub as the original function");
    check(runtime::RestoreCallerIdentity() && *synthetic_slot == original
            && runtime::get_module_filename_iat == nullptr && runtime::original_get_module_filename == nullptr
            && runtime::real_get_module_filename == nullptr,
        "a successful retry restores the original slot before clearing caller identity tracking");
    MEMORY_BASIC_INFORMATION memory{};
    check(VirtualQuery(identity_fixture.page, &memory, sizeof(memory)) == sizeof(memory) && memory.Protect == PAGE_READONLY,
        "successful restoration preserves the IAT page's read-only protection");
    check(runtime::RestoreCallerIdentity() && *synthetic_slot == original,
        "restoring an already restored caller identity is an idempotent success");
  }
#if defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
#include "nr_fg_output_probe_cases.hpp"
#endif
  {
    runtime::FgOutputMarkerWindow marker;
    const runtime::FgOutputMarkerWindow::Binding source{
        .source = 11, .source_generation = 2, .provider = 2, .context = 33, .environment_generation = 4};
    constexpr int64_t started = 1'000;
    check(!marker.Admit(source, true, started), "output marker is disabled in an unarmed normal DEV build");
    marker.Arm(started);
    for (uint32_t frame = 0; frame < marker.MAX_FRAMES; ++frame) {
      check(marker.Admit(source, true, started + frame), "bounded marker admits the same source and FG environment without SDK debug state");
      marker.Recorded((frame & 1) != 0, frame + 100, started + frame);
    }
    check(marker.stopped && marker.recorded == 128 && marker.refreshes == 64 && marker.reuses == 64
            && marker.first_sequence == 100 && marker.last_sequence == 227 && !marker.Admit(source, true, started + 128),
        "output marker stops at 128 source writes with distinct refresh and reuse counters");
    marker.Arm(started);
    check(marker.recorded == 0 && marker.Admit(source, true, started), "a new explicit arm request starts a fresh marker window");
    auto successor = source;
    ++successor.source_generation;
    check(!marker.Admit(successor, true, started) && marker.stopped && !marker.Admit(source, true, started),
        "source generation changes permanently stop the current window");
    marker.Arm(started);
    check(marker.Admit(source, true, started), "new request admits its first source");
    ++successor.context;
    check(!marker.Admit(successor, true, started), "a different FG context cannot inherit the source marker window");
    marker.Arm(started);
    check(marker.Admit(source, true, started) && !marker.Admit(source, false, started) && marker.stopped,
        "loss of the actual FG environment stops a bound window without SDK debug dependencies");
    marker.Arm(started);
    check(!marker.Admit(source, true, started + marker.MAX_DURATION_NS) && marker.stopped && !marker.enabled
            && std::string_view(marker.reason) == "time_limit" && marker.recorded == 0,
        "a request expires at three seconds even when it has not written its first source frame");
    marker.Arm(started);
    marker.StopSource(source.source, source.source_generation, "source_model_failed");
    check(marker.stopped && !marker.bound && !marker.Admit(source, true, started),
        "a source failure before the first write cancels the short marker request");
    marker.Arm(started);
    check(marker.Admit(source, true, started), "failure test binds the actual source");
    marker.StopSource(source.source + 1, source.source_generation, "unrelated_failure");
    check(marker.Admit(source, true, started), "a failure in another source does not stop the bound source");
    marker.StopSource(source.source, source.source_generation, "source_model_failed");
    check(marker.stopped && !marker.Admit(source, true, started),
        "a bound source failure cannot resume its marker after the model later recovers");
  }
  {
    namespace screenshot = renodx::addons::dlss5::screenshot;
    struct RestoreMarkerControl {
      runtime::FgOutputMarkerWindow marker = runtime::fg_output_marker_window;
      decltype(runtime::created_feature_ids) handles;
      Json request = control::last_request, receipt = control::last_receipt;
      bool enabled = runtime::enabled.exchange(true), reuse = runtime::edit_reuse_enabled.exchange(true);
      bool experiment = runtime::edit_reuse_fg_experiment.exchange(true);
      bool public_off = runtime::native_fg_public_off.exchange(false);
      bool xefg_sdk = xefg::internal::sdk_detours_enabled.exchange(false);
      bool xefg_owns = xefg::internal::owns_stream.exchange(false);
      uint32_t hook = runtime::hook_point.exchange(runtime::kHookUpscaled);
      runtime::NativeFgDeclaration declaration = runtime::native_fg_declaration.exchange(runtime::NativeFgDeclaration::kOn);
      RestoreMarkerControl() {
        handles.swap(runtime::created_feature_ids);
        runtime::created_feature_ids.emplace(reinterpret_cast<const NVSDK_NGX_Handle*>(0xF60011), NVSDK_NGX_Feature_FrameGeneration);
        runtime::fg_output_marker_window = {};
      }
      ~RestoreMarkerControl() {
        handles.swap(runtime::created_feature_ids);
        runtime::fg_output_marker_window = marker;
        control::last_request = request;
        control::last_receipt = receipt;
        runtime::enabled = enabled;
        runtime::edit_reuse_enabled = reuse;
        runtime::edit_reuse_fg_experiment = experiment;
        runtime::native_fg_public_off = public_off;
        xefg::internal::sdk_detours_enabled = xefg_sdk;
        xefg::internal::owns_stream = xefg_owns;
        runtime::hook_point = hook;
        runtime::native_fg_declaration = declaration;
      }
    } restore_marker_control;
    const auto writes_before_marker = configuration_writes;
    const auto process_identity = control::ProcessIdentityState();
    auto progress = control::Execute({{"id", "marker-default"}, {"op", "fg_output_marker"}, {"action", "status"}});
    check(progress["ok"] && !progress["marker"]["enabled"].get<bool>()
            && progress["state"] == process_identity && process_identity.size() == 2
            && process_identity["pid"] == GetCurrentProcessId() && process_identity["process_created"].is_string(),
        "normal DEV exposes an independent compact marker query with default OFF");
    const Json arm{{"id", "marker-arm"}, {"op", "fg_output_marker"}, {"action", "arm"}};
    const auto armed = control::Execute(arm);
    check(armed["ok"] && armed["status"] == "armed" && armed["marker"]["duration_ms"] == 3000
            && armed["marker"]["frame_limit"] == 128 && armed["state"] == process_identity,
        "the explicit marker operation arms a running native Upscaled experiment without stopping NR or touching SDK display modes");
    runtime::fg_output_marker_window.Recorded(false, 123, runtime::SteadyNowNs());
    check(control::Execute(arm) == armed && runtime::fg_output_marker_window.recorded == 1,
        "same-id marker replay returns the original receipt without restarting the finite window");
    progress = control::Execute({{"id", "marker-progress"}, {"op", "fg_output_marker"}, {"action", "status"}});
    check(progress["marker"]["recorded"] == 1 && progress["marker"]["refreshes"] == 1
            && control::last_receipt == armed && progress.dump().size() < 2048,
        "marker progress is live, compact and does not replace the cached mutation receipt");
    const auto reused_id = control::Execute({{"id", "marker-arm"}, {"op", "fg_output_marker"}, {"action", "stop"}});
    check(!reused_id["ok"].get<bool>() && reused_id["reason"] == "request_id_reused" && reused_id["state"] == process_identity,
        "a reused marker mutation id cannot change its original action");
    const auto stopped = control::Execute({{"id", "marker-stop"}, {"op", "fg_output_marker"}, {"action", "stop"}});
    check(stopped["ok"] && !runtime::fg_output_marker_window.enabled && runtime::fg_output_marker_window.stopped
            && stopped["state"] == process_identity,
        "an explicit stop cancels the marker while NR remains running");
    runtime::hook_point = runtime::kHookPresent;
    const auto blocked = control::Execute({{"id", "marker-native-present"}, {"op", "fg_output_marker"}, {"action", "arm"}});
    check(!blocked["ok"].get<bool>() && blocked["reason"] == "marker_route_unavailable"
            && !runtime::fg_output_marker_window.enabled && blocked["state"] == process_identity,
        "native Present does not gain marker admission from the diagnostic operation");
    runtime::hook_point = runtime::kHookUpscaled;
    runtime::enabled = false;
    const auto inactive = control::Execute({{"id", "marker-nr-off"}, {"op", "fg_output_marker"}, {"action", "arm"}});
    check(inactive["reason"] == "nr_x2_not_running" && inactive["state"] == process_identity,
        "an inactive NR chain cannot arm the marker");
    const auto invalid_action = control::Execute({{"id", "marker-invalid"}, {"op", "fg_output_marker"}, {"action", "invalid"}});
    check(!invalid_action["ok"].get<bool>() && invalid_action["reason"] == "invalid_marker_action"
            && invalid_action["state"] == process_identity,
        "a rejected marker action retains the client's minimal process identity contract");
    const auto consumer_status = control::Execute({{"id", "consumer-status"}, {"op", "fg_consumer_capture"}, {"action", "status"}});
    check(consumer_status["ok"] && consumer_status["capture"].is_object()
            && consumer_status["state"] == process_identity && consumer_status.dump().size() < 2048,
        "consumer progress reuses the same compact native process identity envelope");
    Json consumer{{"id", "consumer-bad-roi"}, {"op", "fg_consumer_capture"}, {"action", "arm"},
        {"output_directory", "D:/nr-consumer-cpu"}, {"capture_id", "cpu-consumer"},
        {"roi", {{"x", -1}, {"y", 0}, {"width", 128}, {"height", 64}}}};
    const auto bad_roi = control::Execute(consumer);
    check(!bad_roi["ok"].get<bool>() && bad_roi["reason"] == "invalid_consumer_request"
            && bad_roi["state"] == process_identity && !screenshot::WantsFgConsumerCapture(),
        "malformed ROI coordinates cannot arm a consumer request or start GPU work");
    runtime::enabled = true;
    runtime::hook_point = runtime::kHookPresent;
    consumer["id"] = "consumer-native-present";
    consumer["roi"]["x"] = 0;
    const auto consumer_blocked = control::Execute(consumer);
    check(!consumer_blocked["ok"].get<bool>() && consumer_blocked["reason"] == "native_consumer_route_unavailable"
            && consumer_blocked["state"] == process_identity && !screenshot::WantsFgConsumerCapture(),
        "the consumer operation does not admit native Present or claim a source frame");
    check(configuration_writes == writes_before_marker
            && !control::Snapshot()["edit_reuse"].contains("fg_output_marker")
            && !control::Snapshot()["edit_reuse"].contains("fg_consumer_capture"),
        "marker requests do not persist settings or enlarge the ordinary status body");
  }
  {
    const auto before = control::Snapshot();
    const auto expected = runtime::preset_ui::ReadSetting("NREditAccumulationMode");
    check(expected.is_number() && !before["settings"].contains("NREditAccumulationMode")
            && control::Allowed("NRPass2EditAccumulationMode")
            && control::Allowed("NRPass4LookFollowPass1") && !control::Allowed("NRLookStabilize"),
        "DEV permits active accumulation settings through the production setting registry only");
    for (const int mode : {0, 1, 2, 3}) {
      const auto receipt = set("NREditAccumulationMode", mode);
      check(receipt["ok"] && receipt["state"]["settings"]["NREditAccumulationMode"] == mode
              && static_cast<int>(runtime::LookSettingsSnapshot(true, false, 0, false).accumulation) == (mode == 3 ? 1 : mode),
          "DEV stores explicit modes and Auto without confusing them with per-frame effective modes");
    }
    check(!set("NREditAccumulationMode", 4)["ok"].get<bool>()
            && runtime::preset_ui::ReadSetting("NREditAccumulationMode") == 3,
        "out-of-range accumulation modes are rejected without changing production state");
    check(set("NREditAccumulationMode", expected)["ok"], "restore the prior accumulation choice");
  }
  {
    namespace addon = renodx::addons::dlss5;
    namespace timers = addon::gpu_timers;
    const bool nr_before_spatial = runtime::enabled.load();
    check(confirm("NRHookPoint", 0u)["ok"] && confirm("NRPasses", 1u)["ok"] && set("NeuralUplift", true)["ok"],
        "spatial receipt fixture enables NR on one Upscaled pass before reporting a current GPU sample");
    const auto saved_upsample = runtime::preset_ui::ReadSetting("NRLookUpsample");
    const auto saved_scale = runtime::nr_resolution_scale.load();
    const auto classic = set("NRLookUpsample", addon::look::kUpsampleClassic);
    check(classic["ok"] && runtime::look_upsample == addon::look::kUpsampleClassic
            && classic["state"]["settings"]["NRLookUpsample"] == addon::look::kUpsampleClassic,
        "DEV selects Classic through the existing production setting");
    const auto before = runtime::configuration_generation.load();
    check(set("NRFoveatedEnabled", 1)["reason"] == "invalid_value" && !runtime::nr_foveated_enabled
            && runtime::configuration_generation == before,
        "the manual toggle accepts only a Boolean even though it is not a preset field");
    const auto requested = set("NRFoveatedEnabled", true);
    check(requested["ok"] && requested["state"]["settings"]["NRFoveatedEnabled"] == true
            && runtime::nr_foveated_enabled && runtime::configuration_generation == before + 1
            && runtime::nr_resolution_scale == saved_scale
            && !requested["state"]["stages"][1]["completion"]["current"].get<bool>(),
        "the spatial toggle commits without changing the global setting or inventing a completed layout");

    const auto saved_completed = timers::completed_stats[1];
    const auto saved_latest = timers::stage_stats[1];
    const auto saved_evaluate = runtime::stage_telemetry[1].last_evaluate;
    auto& completed = timers::completed_stats[1];
    completed = {.total_us = 1452, .width = 3840, .height = 2160, .valid = true,
        .state = timers::SampleState::VALID, .sequence = ++timers::internal::next_sequence,
        .measured_ns = runtime::SteadyNowNs()};
    completed.recorded_ns = completed.measured_ns;
    std::strcpy(completed.path, "after");
    runtime::comparison_ui::CaptureSettings(&completed.identity);
    completed.identity.device_session = timers::device_session;
    completed.identity.stable_epoch = runtime::comparison_stable_epochs[1];
    runtime::stage_telemetry[1].last_evaluate = {};
    completed.passes[0] = {.id = 0, .width = 1800, .height = 994,
        .state = timers::SampleState::VALID,
        .spatial = {.layout = timers::SpatialLayout::CENTER, .global_width = 2573, .global_height = 1447}};
    // The overlay sample can be smoothed, but script evidence must be raw.
    timers::stage_stats[1] = completed;
    timers::stage_stats[1].total_us = 1300;
    const auto read_spatial = [&]() {
      return control::Execute({{"id", "spatial-" + std::to_string(++serial)}, {"op", "status"}, {"spatial", true}})
          ["state"]["stages"][1]["completion"];
    };
    const auto plain = control::Snapshot()["stages"][1]["completion"];
    check(plain["current"] && !plain.contains("gpu_total_us") && !plain["passes"][0].contains("spatial_layout"),
        "ordinary status keeps the existing compact payload even during spatial execution");
    check(control::Execute({{"id", "bad-spatial"}, {"op", "status"}, {"spatial", "true"}})["reason"]
              == "invalid_spatial_status",
        "the optional spatial detail flag has a Boolean wire contract");
    const auto exact = read_spatial();
    check(exact["current"] && exact["gpu_total_us"] == 1452
            && exact["passes"][0]["spatial_layout"] == "center"
            && exact["passes"][0]["global_work_size"] == Json::array({2573, 1447})
            && exact["passes"][0]["width"] == 1800 && exact["passes"][0]["height"] == 994,
        "one completed receipt exposes separate selected/physical grids and the raw complete-chain time");
    completed.total_us = 0;
    completed.passes[0].width = 2573;
    completed.passes[0].height = 1447;
    completed.passes[0].spatial.layout = timers::SpatialLayout::GUIDES;
    completed.sequence = ++timers::internal::next_sequence;
    const auto fallback = read_spatial();
    check(fallback["current"] && fallback["gpu_total_us"].is_null()
            && fallback["passes"][0]["spatial_layout"] == "guides"
            && fallback["passes"][0]["width"] == 2573,
        "a newer completed regular layout reports its reason but never borrows the older compact timing");
    const auto old_layout_generation = runtime::configuration_generation.load();
    check(set("NRFoveatedCenterSize", 0)["reason"] == "invalid_value"
            && set("NRFoveatedCenterSize", 100.5)["reason"] == "invalid_value"
            && runtime::ReadFoveatedLayout() == addon::foveated_nr::kDefaultLayout
            && runtime::configuration_generation.load() == old_layout_generation,
        "an invalid center area keeps the current layout and its status");
    const auto changed_area = set("NRFoveatedCenterSize", 150u);
    check(changed_area["ok"] && changed_area["state"]["settings"]["NRFoveatedCenterSize"] == 150u
            && runtime::configuration_generation.load() == old_layout_generation + 1u
            && runtime::nr_resolution_scale.load() == saved_scale
            && !control::Snapshot()["settings"].contains("NRFoveatedCenterSize")
            && !read_spatial()["current"].get<bool>(),
        "the center-area setting is receipt-only, maintains the cap and invalidates the old completion");
    check(set("NRFoveatedCenterSize", 150u)["ok"] && runtime::configuration_generation.load() == old_layout_generation + 1u,
        "reapplying the same area does not restart NR");
    check(set("NRFoveatedCenterSize", 100u)["ok"]
            && runtime::configuration_generation.load() == old_layout_generation + 2u,
        "restore the original center area");
    check(set("NRFoveatedCenterX", 75u)["reason"] == "invalid_value"
            && set("NRFoveatedCenterX", 73u)["ok"] && set("NRFoveatedCenterY", 24u)["ok"],
        "position accepts a valid off-center region and rejects going beyond the current layout");
    check(set("NRFoveatedTransitionWidth", 13u)["reason"] == "invalid_value"
            && set("NRFoveatedTransitionWidth", 8u)["ok"] && set("NRFoveatedOuterDensity", 60u)["ok"],
        "transition shares the fit constraint and peripheral density changes independently");
    const addon::foveated_nr::LayoutSettings adjusted{.center_x = 73u, .center_y = 24u, .transition = 8u, .outer_density = 60u};
    check(runtime::ReadFoveatedLayout() == adjusted
            && runtime::configuration_generation.load() == old_layout_generation + 6u,
        "DEV writes the same aggregate layout and advances once per valid edit");
    for (const auto* setting : runtime::kFoveatedLayoutSettings) {
      check(!control::Snapshot()["settings"].contains(setting->key),
          "the configurable geometry does not expand default status responses");
    }
    runtime::LoadConfiguration();
    const auto density_key = std::make_pair(std::string(runtime::kConfigSection), std::string(runtime::kSetFoveatedOuterDensity.key));
    check(runtime::ReadFoveatedLayout() == adjusted && configuration_fixture::cache.at(density_key) == "60",
        "the normal loader retains the saved off-center layout and its integer density");
    configuration_fixture::cache.at(density_key) = "on";
    runtime::LoadConfiguration();
    auto with_default_density = adjusted;
    with_default_density.outer_density = addon::foveated_nr::kDefaultLayout.outer_density;
    check(runtime::ReadFoveatedLayout() == with_default_density && configuration_fixture::cache.at(density_key) == "on",
        "invalid density text keeps the default density and is not rewritten as a Boolean");
    const auto prior_reset = runtime::configuration_generation.load();
    runtime::ResetSettings({runtime::kFoveatedLayoutSettings});
    check(runtime::ReadFoveatedLayout() == addon::foveated_nr::kDefaultLayout
            && runtime::nr_foveated_enabled.load() && runtime::configuration_generation.load() == prior_reset + 1u,
        "bulk spatial reset restores fit and all defaults in one generation without switching off the feature");
    check(set("NRFoveatedEnabled", false)["ok"]
            && !read_spatial()["current"].get<bool>(),
        "turning spatial off invalidates the prior completed layout");
    check(set("NRLookUpsample", saved_upsample)["ok"], "restore original shared upsampling fixture setting");
    check(set("NeuralUplift", nr_before_spatial)["ok"], "restore the NR switch after the spatial receipt fixture");
    timers::completed_stats[1] = saved_completed;
    timers::stage_stats[1] = saved_latest;
    runtime::stage_telemetry[1].last_evaluate = saved_evaluate;
  }
  {
    namespace addon = renodx::addons::dlss5;
    namespace timers = addon::gpu_timers;
    const auto saved = runtime::vk::spatial_monitor;
    const auto saved_facts = runtime::vk::configuration_facts;
    const auto old_api = runtime::stage_source_api.exchange(addon::capability::Api::VULKAN);
    const bool old_enabled = runtime::enabled.exchange(true);
    auto& monitor = runtime::vk::spatial_monitor;
    monitor = {};
    runtime::vk::configuration_facts.source_generation = 487;
    auto& completed = monitor.completed;
    completed = {.total_us = 2030, .eval_us = 1800, .width = 3840, .height = 2160, .valid = true,
        .state = timers::SampleState::VALID, .recorded_ns = runtime::SteadyNowNs()};
    completed.measured_ns = completed.recorded_ns;
    std::strcpy(completed.path, "present");
    completed.identity.configuration_generation = runtime::configuration_generation.load();
    completed.identity.device_session = timers::device_session;
    completed.identity.source_generation = 487;
    completed.passes[0] = {.id = 0, .model = 1, .width = 2573, .height = 1447, .state = timers::SampleState::VALID};
    using Guide = renodx::addons::dlss5::scene_feed::Source;
    const auto saved_groups = runtime::vk::dev_group_samples;
    const auto saved_consumed = runtime::vk::dev_render_consumed;
    const auto saved_submitted = runtime::vk::dev_present_submitted.load();
    runtime::vk::dev_group_samples[0] = {.groups = 8, .model_evaluates = 16, .configuration = completed.identity.configuration_generation,
        .source_generation = 487, .source_sequence = 99, .recorded_ns = completed.recorded_ns, .begin = 0, .count = 2,
        .width = 2560, .height = 1440, .grids = {{{1920, 1080}, {1280, 720}}},
        .inputs = {.usable = true, .motion = Guide::GAME, .depth = Guide::PLANE}};
    runtime::vk::dev_render_consumed = 7;
    runtime::vk::dev_present_submitted = 11;
    namespace vk = runtime::vk;
    const auto device = reinterpret_cast<VkDevice>(uintptr_t{0xCA9110});
    const auto chain = reinterpret_cast<VkSwapchainKHR>(uintptr_t{0xCA9111});
    auto window = std::make_shared<vk::PresentWindow>();
    window->identity = {device, chain, 811};
    window->device.device_proc = +[](VkDevice, const char*) -> PFN_vkVoidFunction { return nullptr; };
    window->extent = {1920, 1080};
    auto& image = window->images.emplace_back();
    image.acquire_id = image.presented_acquire = 14;
    auto& copy = image.attachment_depth.emplace_back(std::make_shared<vk::PresentNativeRecording>());
    copy->acquire = image.acquire_id;
    copy->discovery_generation = addon::scene_feed::Generation();
    copy->guides.depth.buffer = reinterpret_cast<VkBuffer>(uintptr_t{0xCA9112});
    copy->proof = std::make_shared<vk::GuideSubmitProof>();
    auto wsi = std::make_shared<vk::NativeWsiDevice>();
    const auto config = completed.identity.configuration_generation;
    wsi->dev_classic_pass = wsi->dev_copyable_depth = config;
    wsi->dispatch.game_queue = reinterpret_cast<VkQueue>(uintptr_t{0xCA9114});
    const VkBaseInStructure pass_next{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
    const VkAttachmentDescription2 declared{.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
        .flags = VK_ATTACHMENT_DESCRIPTION_MAY_ALIAS_BIT, .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
        .samples = VK_SAMPLE_COUNT_1_BIT, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference2 reference{.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
        .attachment = 0, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription2 subpass{.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2,
        .pDepthStencilAttachment = &reference};
    const VkRenderPassCreateInfo2 declared_pass{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2,
        .pNext = &pass_next, .attachmentCount = 1, .pAttachments = &declared, .subpassCount = 1, .pSubpasses = &subpass};
    using Site = vk::DevAttachmentSite;
    auto& sites = wsi->dev_attachment_sites;
    sites.Observe(config, {.step = Site::DEPTH, .area = {.extent = window->extent}, .exact = true,
                           .depth = vk::DevDepthDeclaration::Describe(declared_pass)});
    sites.Observe(config, {.step = Site::AREA, .area = {.extent = window->extent}, .exact = true});
    sites.Observe(config, {.step = Site::VIEW, .area = {.extent = {1280, 720}}, .usage = 128});
    sites.Observe(config, {.step = Site::VIEW, .area = {.extent = {640, 360}}, .usage = 256});
    check(vk::native_wsi_devices.emplace(device, wsi).second && vk::present_windows.windows.emplace(chain, window).second,
          "isolated Vulkan DEV output");
    auto& attachment = vk::attachment_depth_windows[{device, window->identity.generation}];
    attachment.configuration = config;
    attachment.discovery_generation = copy->discovery_generation;
    attachment.dev_accepted_acquire = attachment.dev_copy_requested_acquire = image.acquire_id;
    attachment.dev_recorded_uses = 2;
    attachment.dev_foreign_uses = 1;
    attachment.dev_submitted_uses = 1;
    attachment.dev_direction_known = true;
    const vk::AttachmentDepthUse observed{.key = 42, .extent = window->extent, .draws = 130, .clear = 0.f};
    attachment.census.Advance(window->extent, false, std::span{&observed, 1u});
    const auto compact = control::Snapshot();
    check(!compact.contains("vulkan_nr_gpu") && !compact.contains("vulkan_stage_execution"), "the ordinary DEV status remains compact");
    const auto status = control::Snapshot(true);
    const auto stages = status["vulkan_stage_execution"];
    check(stages["groups"][0]["stage"] == "Render" && stages["groups"][0]["recorded_groups"] == 8
            && stages["groups"][0]["model_evaluates"] == 16 && stages["groups"][0]["reference_size"] == Json::array({2560, 1440})
            && stages["groups"][0]["grids"][1]["size"] == Json::array({1280, 720})
            && stages["groups"][0]["motion"] == "game" && stages["groups"][0]["depth"] == "plane"
            && stages["native_sr_consumed"] == 7 && stages["present_write_submitted"] == 11,
        "Vulkan DEV evidence separates recorded stages, true game SR consumption and accepted Present submissions");
    const auto& depth = stages["attachment_depth"].at(0);
    const auto& hits = depth.at("device_sites");
    const auto& main_pass = hits.at("exact");
    check(depth["device_game_queue"] && depth["recorded_uses"] == 2 && depth["foreign_uses"] == 1
              && main_pass["reached"] == "depth" && main_pass["pass_next"] == static_cast<int>(pass_next.sType)
              && main_pass["depth"]["format"] == static_cast<uint32_t>(declared.format)
              && main_pass["depth"]["store"] == static_cast<uint32_t>(declared.storeOp)
              && main_pass["depth"]["flags"] == declared.flags && hits["scaled"]["resource"]["usage"] == 128,
          "DEV preserves a filtered declaration and the furthest, largest observation per size class");
    check(depth["output_generation"] == 811 && depth["device_classic_pass_seen"] && depth["device_copyable_depth_seen"]
              && depth["tracking"] && depth["accepted_acquire"] == 14 && depth["submitted_uses"] == 1
              && depth["selected"] && depth["tracked_targets"] == 1 && depth["copy_requested_acquire"] == 14
              && depth["copy_direction_known"] && depth["snapshot_recorded"] && !depth["snapshot_submitted"],
          "an accepted attachment observation and a recorded snapshot have separate queue evidence");
    copy->proof->latest.store(21);
    check(control::VulkanAttachmentDepth(config).at(0)["snapshot_submitted"].get<bool>(),
          "the monitored output sees its submitted attachment snapshot");
    attachment.census.Advance(window->extent, true);
    attachment.dev_accepted_acquire = ++image.acquire_id;
    image.presented_acquire = image.acquire_id;
    attachment.dev_submitted_uses = 0;
    const auto paused = control::VulkanAttachmentDepth(config).at(0);
    check(paused["sdk_depth_fed"] == true && paused["sdk_silence_remaining"] == 0 && !paused["selected"]
              && !paused["snapshot_recorded"] && !paused["snapshot_submitted"],
          "SDK silence does not inherit an earlier attachment snapshot");
    const auto stale_depth = control::VulkanAttachmentDepth(config + 1).at(0);
    check(!stale_depth["tracking"] && !stale_depth["device_classic_pass_seen"]
              && !stale_depth.contains("accepted_acquire") && !stale_depth.contains("device_sites"),
          "a different configuration does not inherit the previous attachment diagnostics");
    vk::present_windows.windows.erase(chain);
    vk::native_wsi_devices.erase(device);
    window.reset();
    runtime::vk::dev_group_samples = saved_groups;
    runtime::vk::dev_render_consumed = saved_consumed;
    runtime::vk::dev_present_submitted = saved_submitted;
    const auto sample = status["vulkan_nr_gpu"]["completion"];
    check(sample["current"] && sample["total_us"] == 2030 && sample["eval_us"] == 1800
            && sample["output_size"] == Json::array({3840, 2160})
            && sample["model_size"] == Json::array({2573, 1447}),
        "Vulkan spatial status exposes a distinct completed native timer and model grid");
    // The real immediate list rotates native command buffers. Only its
    // accepted sample's exact handle leaving and returning retires the timer;
    // no general GuideSubmitProof recording_ended state is fabricated.
    const auto* const list = reinterpret_cast<reshade::api::command_list*>(uintptr_t{0xCA9001});
    auto* const owner = const_cast<reshade::api::command_list*>(list);
    auto* const other = reinterpret_cast<reshade::api::command_list*>(uintptr_t{0xCA9002});
    const auto sampled = reinterpret_cast<VkCommandBuffer>(uintptr_t{0xCA9010});
    const auto next = reinterpret_cast<VkCommandBuffer>(uintptr_t{0xCA9011});
    const auto queue = reinterpret_cast<VkQueue>(uintptr_t{0xCA9020});
    const auto unrelated = reinterpret_cast<VkQueue>(uintptr_t{0xCA9021});
    monitor.recording = std::make_shared<runtime::vk::GuideSubmitProof>();
    auto proof = monitor.recording;
    proof->expected = queue;
    monitor.immediate_list = owner;
    monitor.immediate_commands = sampled;
    monitor.ObserveImmediate(owner, next, queue);
    monitor.ObserveImmediate(owner, sampled, queue);
    check(monitor.recording != nullptr && !monitor.immediate_left, "Unsubmitted immediate sample cannot retire");
    proof->latest = 1;
    monitor.ObserveImmediate(owner, sampled, queue);
    monitor.ObserveImmediate(other, next, queue);
    monitor.ObserveImmediate(owner, next, unrelated);
    check(monitor.recording != nullptr && !monitor.immediate_left, "Same handle or unrelated queue/list cannot retire sample");
    monitor.ObserveImmediate(owner, next, queue);
    check(monitor.recording != nullptr && monitor.immediate_left, "Leaving alone does not prove old handle reuse");
    monitor.ObserveImmediate(owner, sampled, queue);
    check(monitor.recording == nullptr && monitor.immediate_retirements == 1 && !proof->recording_ended.load(),
        "Accepted same-list native handle return retires only the Vulkan timestamp sample");
    ++runtime::vk::configuration_facts.source_generation;
    const auto stale = control::Snapshot(true)["vulkan_nr_gpu"]["completion"];
    check(!stale["current"].get<bool>() && stale["total_us"].is_null(),
        "a stale Vulkan source cannot provide a current GPU cost");
    monitor = saved;
    runtime::vk::configuration_facts = saved_facts;
    runtime::stage_source_api = old_api;
    runtime::enabled = old_enabled;
  }
  {
    // Use the real selected monitor callback, not a separate rendering substitute.
    const bool saved_requested = runtime::monitor_requested.exchange(true);
    const bool saved_interactive = runtime::hud_overlay_open.exchange(false);
    const auto saved_monitor = runtime::ui_runtime_monitor_state;
    runtime::ui_runtime_monitor_state.detailed = true;
    runtime::ui_runtime_monitor_state.trends = false;
    const auto saved_window = std::exchange(output_runtime.window, reinterpret_cast<HWND>(&output_runtime.window));
    ImGui::GetIO().DisplaySize = ImVec2(1280.f, 720.f);
    const auto frame = [&] {
      ImGui::NewFrame();
      runtime::DrawIndependentMonitor(&output_runtime);
      runtime::DrawIndependentMonitor(&output_runtime);  // Same ImGui frame must not be counted twice.
      ImGui::Render();
      return ImGui::GetDrawData()->TotalVtxCount;
    };
    const auto command = [&](const char* action, const char* mode = nullptr) {
      Json request{{"id", "monitor-probe-" + std::to_string(++serial)}, {"op", "monitor_render_probe"}, {"action", action}};
      if (mode != nullptr) request["mode"] = mode;
      const auto writes = configuration_writes;
      const auto reply = control::Execute(request);
      check(configuration_writes == writes && runtime::monitor_requested.load(),
            "monitor probe commands do not persist settings or alter monitor visibility");
      check(reply["state"]["pid"] == GetCurrentProcessId() && reply["state"]["process_created"].is_string(),
            "monitor probe replies bind the process identity");
      return reply;
    };
    frame();  // Stabilize initial ImGui geometry with the probe disabled.
    check(command("status")["probe"]["enabled"] == false, "monitor render diagnostic is disabled by default");
    check(!command("set", "no_draw")["ok"].get<bool>() && !command("start", "invalid")["ok"].get<bool>(),
          "headless mode needs a valid start request");
    const auto started = command("start", "normal");
    check(started["ok"] && started["probe"]["enabled"] == true
              && started["probe"]["mode"] == "normal" && started["probe"]["frames"] == 0,
          "normal starts a clean diagnostic window");
    const auto normal_vertices = frame();
    const auto normal = command("status")["probe"];
    check(normal["frames"] == 1 && normal["draw_frames"] == 1 && normal["skipped_frames"] == 0
              && normal["prep_wall_ns"].get<uint64_t>() > 0 && normal["draw_wall_ns"].get<uint64_t>() > 0
              && normal["cpu_samples"] == 1 && normal["cycle_samples"] == 1
              && normal["draw_thread_cycles"].get<uint64_t>() > 0 && normal["missed_samples"] == 0,
          "the normal mode measures the actual monitor draw once per ImGui frame");
    const auto received_before = runtime::monitor_cadence.samples;
    check(command("set", "no_draw")["probe"]["frames"] == 1, "set preserves the cumulative measurement");
    const auto headless_vertices = frame();
    const auto headless = command("status")["probe"];
    check(normal_vertices > headless_vertices && headless["frames"] == 2 && headless["draw_frames"] == 1
              && headless["skipped_frames"] == 1 && headless["draw_wall_ns"] == normal["draw_wall_ns"]
              && headless["draw_thread_cycles"] == normal["draw_thread_cycles"]
              && headless["prep_wall_ns"].get<uint64_t>() > normal["prep_wall_ns"].get<uint64_t>()
              && runtime::monitor_cadence.samples == received_before + 1,
          "headless executes normal monitor preparation but omits ImGui geometry and draw time");
    auto& feed = renodx::addons::dlss5::presentmon::client::internal::state;
    AcquireSRWLockShared(&feed.lock);
    const auto target = feed.target;
    const auto heartbeat = feed.heartbeat;
    ReleaseSRWLockShared(&feed.lock);
    check(target.hwnd == reinterpret_cast<uintptr_t>(output_runtime.window) && target.detailed
              && heartbeat != 0 && runtime::monitor_cadence.owner == &output_runtime,
          "headless keeps the real monitor owner and collector heartbeat");
    check(command("reset")["probe"]["frames"] == 0, "reset clears counters without leaving headless mode");
    frame();
    const auto reset = command("status")["probe"];
    check(reset["mode"] == "no_draw" && reset["frames"] == 1 && reset["skipped_frames"] == 1
              && reset["draw_wall_ns"] == 0 && reset["draw_thread_cpu_100ns"] == 0
              && reset["draw_thread_cycles"] == 0 && reset["missed_samples"] == 0,
          "a pure headless arm records no render-call cost");
    const auto stopped = command("stop")["probe"];
    check(stopped["enabled"] == false && stopped["mode"] == "normal" && stopped["frames"] == 1,
          "stop returns to normal draw and preserves the final receipt");
    check(frame() > headless_vertices && command("status")["probe"] == stopped,
          "normal ImGui rendering resumes without continued measurement");
    renodx::addons::dlss5::presentmon::client::Stop();
    output_runtime.window = saved_window;
    runtime::monitor_requested = saved_requested;
    runtime::hud_overlay_open = saved_interactive;
    runtime::ui_runtime_monitor_state = saved_monitor;
    std::puts("PASS DEV monitor render probe actual callback normal/no_draw/reset/stop and collector heartbeat");
  }
  {
    namespace profile = runtime::profile_ui;
    namespace profiles = renodx::addons::dlss5::profiles;
    check(!profile::Busy(), "the isolated profile fixture starts without an owner");
    profile::defaults_snapshot = profile::Snapshot(true);
    profile::observed_snapshot = profile::Snapshot();
    profile::observed_epoch = runtime::profile_commit_epoch.load();
    profile::observed_reload_epoch = runtime::profile_reload_epoch.load();
    profile::game_id = std::string(32, 'b');
    namespace scope = renodx::addons::dlss5::dev_artifact_scope;
    const auto previous_directory = scope::directory;
    const bool previous_request = scope::requested;
    const bool previous_redirect = scope::redirected_profiles;
    const auto base = std::filesystem::current_path() / ("profile-slot-" + std::to_string(GetCurrentProcessId()));
    check(std::filesystem::create_directory(base)
              && std::filesystem::create_directory(base / L"nr-nexus-dev-isolated-output"),
          "profile writes stay in a fresh test output");
    scope::directory = base / L"nr-nexus-dev-isolated-output";
    scope::requested = true;
    scope::redirected_profiles = false;
    check(profiles::StoragePath(profile::game_id, &profile::storage_path), "slot storage uses the test output");
    profile::state = profiles::EmptyState(std::string(64, 'a'));
    profile::state.slots[0].overrides = {{"NRIntensity", .625f}};
    profile::state.slots[5] = {.name = "private slot name", .populated = true, .snapshot = {{"NRIntensity", .375f}}};
    profile::loaded = true;
    profile::Tick();
    const auto command = [&](const char* action, unsigned slot, Json confirm = nullptr) {
      Json request{{"id", "slot-" + std::to_string(++serial)}, {"op", "profile_slot"}, {"action", action}};
      if (slot) request["slot"] = slot;
      if (!confirm.is_null()) request["confirm"] = std::move(confirm);
      return control::Execute(request, &output_runtime);
    };
    const auto settle = [&] {
      const auto deadline = GetTickCount64() + 10000;
      do {
        runtime::PumpFgConfiguration();
        profile::Tick();
        if (!profile::Busy() && !runtime::FgConfigurationPending()) return command("status", 0).at("profile");
        Sleep(1);
      } while (GetTickCount64() < deadline);
      throw std::runtime_error("Profile command did not settle.");
    };
    const auto writes = configuration_writes;
    check(command("status", 0)["profile"]["isolated"] == false
              && command("switch", 6)["reason"] == "profile_not_isolated"
              && command("restore", 1)["reason"] == "profile_not_isolated" && configuration_writes == writes,
          "an ordinary DEV session cannot mutate player profiles");
    scope::redirected_profiles = true;
    const auto storage = std::exchange(profile::storage_path, base / L"slots.json");
    check(command("status", 0)["profile"]["isolated"] == false
              && command("switch", 6)["reason"] == "profile_not_isolated" && configuration_writes == writes,
          "a redirected session cannot mutate storage outside its isolated profile root");
    profile::storage_path = storage;
    const auto status = command("status", 0);
    check(status["profile"]["isolated"] == true && status["profile"]["active"].is_null() && status["profile"]["populated"].size() == 6
              && status.dump().find("private slot name") == std::string::npos
              && status.dump().find(profile::game_id) == std::string::npos
              && status.dump().find("profile-slot-") == std::string::npos,
          "the six-slot status omits names, private identity and storage path");
    check(command("switch", 4)["reason"] == "empty_slot" && command("restore", 4)["reason"] == "invalid_profile_request"
              && command("switch", 7)["reason"] == "invalid_profile_request",
          "empty and out-of-range profiles cannot be applied or restored");
    const auto previous_interaction = std::exchange(profile::interaction_busy, [] { return true; });
    check(command("switch", 6)["reason"] == "configuration_busy" && configuration_writes == writes,
          "a profile interaction blocks the command before any write");
    profile::interaction_busy = previous_interaction;
    const bool writable = runtime::present_sdr_restore_config_writable.exchange(false);
    check(command("switch", 6)["reason"] == "profile_unavailable" && configuration_writes == writes,
          "a read-only game configuration cannot start a profile write");
    runtime::present_sdr_restore_config_writable = writable;
    const Json select{{"id", "switch-six"}, {"op", "profile_slot"}, {"action", "switch"}, {"slot", 6u}};
    const auto applied = control::Execute(select, &output_runtime);
    check(applied["status"] == "accepted" && applied["profile"]["pending"] == true && applied["profile"]["saved"] == false,
          "selecting a custom slot starts the player's asynchronous save");
    const auto saved = settle();
    check(saved["active"] == 6 && saved["saved"] == true && saved["serial"] > applied["serial_before"]
              && saved["revision"] > applied["revision_before"] && saved["lite_effective"] == false
              && runtime::kSetIntensity.Get() == .375f && control::Execute(select, &output_runtime) == applied,
          "the worker confirms the applied sixth slot and a read-only query preserves its idempotent receipt");
    profile::applying = true;
    const auto waiting = command("status", 0).at("profile");
    check(waiting["applying"] == true && waiting["pending"] == true && waiting["saved"] == false
              && command("switch", 6)["reason"] == "configuration_busy" && saved["serial"] == profile::serial,
          "an outstanding configuration batch blocks another command and suppresses the previous saved receipt");
    profile::applying = false;
    const auto proposal = command("restore", 1);
    Json approval{{"changes", proposal.at("changes")}, {"identity", proposal.at("identity")}};
    auto stale = approval;
    stale["changes"]["revision"] = 0u;
    check(proposal["status"] == "confirmation_required" && command("restore", 1, stale)["reason"] == "proposal_changed"
              && saved["serial"] == profile::serial && profile::HasOverrides(profile::state.slots[0]),
          "a missing or stale restore confirmation leaves the official slot untouched");
    check(command("restore", 1, approval)["status"] == "accepted", "restore uses the player's official Slot action");
    const auto restored = settle();
    profiles::State disk;
    check(restored["active"] == 6 && restored["saved"] == true && restored["modified"][0] == false
              && restored["revision"] > saved["revision"] && profiles::Read(profile::storage_path, profile::Validate, &disk)
              && !profile::HasOverrides(disk.slots[0]) && disk.selected == profiles::SLOT_IDS[5]
              && runtime::kSetIntensity.Get() == .375f,
          "restoring inactive Lite persists the reset and keeps the running custom profile");
    scope::directory = previous_directory;
    scope::requested = previous_request;
    scope::redirected_profiles = previous_redirect;
  }
  Json receipt{{"scope", "CPU production configuration and status adapters with synthetic ReShade cache; no GPU, NGX or game"},
      {"checks", checks}, {"configuration_writes", configuration_writes}, {"final", control::Snapshot()}};
  std::ofstream("dev-control-runtime.json") << receipt.dump(2);
  configuration_fixture::use_cache = false;
  configuration_fixture::cache.clear();
  std::printf("PASS development control production configuration cases; checks=%u\n", checks);
}();
