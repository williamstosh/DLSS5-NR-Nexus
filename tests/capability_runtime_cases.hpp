/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Composed inside main: calls the production adapters with synthetic runtime
// observations and the disk-backed ReShade fixture. This is not GPU execution.
namespace cap = renodx::addons::dlss5::capability;
namespace plan = renodx::addons::dlss5::stage_plan;
namespace presets = renodx::addons::dlss5::presets;
namespace adapter = runtime::preset_ui;
namespace profile = runtime::profile_ui;
using Json = presets::Json;
std::string error;
renodx::addons::dlss5::gpu_timers::comparison_settings = runtime::comparison_ui::CaptureSettings;
std::cout << std::unitbuf;
std::cerr << std::unitbuf;
std::cout << "capability-ui: synthetic production adapter checks; no GPU execution\n";
runtime::d3d12_swapchain_seen = true;
runtime::direct_runtime_requirements.dual_models = true;
runtime::enabled = true;
runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
runtime::native_fg_public_off = true;
{
  const auto saved_requirements = runtime::direct_runtime_requirements;
  const auto saved_api = runtime::direct_api;
  const auto saved_load_state = runtime::direct_load_state;
  const auto* saved_loader = runtime::ngx_loader_published.exchange(nullptr);
  runtime::direct_runtime_requirements = {};
  runtime::direct_api = {};
  runtime::direct_load_state = runtime::DirectLoadState::Unknown;
  const Json model_b{{"NRPasses", 1u}, {"NRHookPoint", 2u}, {"NRPreset", 2u},
                     {"NRFollowInputRes", true}, {"NRResolutionScale", 1.f}};
  const auto query = [&]() { return runtime::QueryConfigurationCapability(model_b); };
  Check(query().configuration.reason == cap::Reason::MODEL_UNCONFIRMED,
        "Unidentified cold NR runtime does not admit explicit Model B.");
  runtime::NgxLoaderSymbols compatible;
  compatible.nr_ready = true;
  compatible.nr_module = reinterpret_cast<HMODULE>(uintptr_t{0xCA9108});
  compatible.nr_requirements.file_version = "310.9.16.0";
  compatible.nr_requirements.dual_models = true;
  runtime::ngx_loader_published = &compatible;
  Check(query().CanSubmit() && !query().execution_proven
            && runtime::direct_api.module == nullptr && !runtime::direct_runtime_requirements.dual_models,
        "Identified published Model B runtime admits configuration without claiming NR execution or binding.");
  auto nondual = compatible;
  nondual.nr_requirements.file_version = "310.8.0.0";
  nondual.nr_requirements.dual_models = false;
  runtime::ngx_loader_published = &nondual;
  Check(query().configuration.reason == cap::Reason::MODEL_UNCONFIRMED,
        "An identified nondual runtime still rejects explicit Model B.");
  auto unresolved = compatible;
  unresolved.nr_ready = false;
  runtime::ngx_loader_published = &unresolved;
  Check(query().configuration.reason == cap::Reason::MODEL_UNCONFIRMED,
        "An unpublished readiness verdict cannot authorize Model B.");
  runtime::ngx_loader_published = &compatible;
  runtime::direct_api.module = nondual.nr_module;
  runtime::direct_load_state = runtime::DirectLoadState::Ready;
  runtime::direct_runtime_requirements = nondual.nr_requirements;
  Check(query().configuration.reason == cap::Reason::MODEL_UNCONFIRMED,
        "Adopted nondual identity takes precedence over a compatible loader snapshot.");
  runtime::direct_runtime_requirements = compatible.nr_requirements;
  runtime::ngx_loader_published = &nondual;
  Check(query().CanSubmit(),
        "Adopted compatible identity takes precedence over a different nondual loader snapshot.");
  runtime::ngx_loader_published = saved_loader;
  runtime::direct_runtime_requirements = saved_requirements;
  runtime::direct_api = saved_api;
  runtime::direct_load_state = saved_load_state;
}
{
  runtime::video::CarrierLiteTurn carrier_turn;
  renodx::addons::dlss5::temporal_backend::VideoFrameDx12 frame{
      .application = reinterpret_cast<IDXGISwapChain4*>(uintptr_t{0xCA9109}),
      .application_color = reinterpret_cast<IUnknown*>(uintptr_t{0xCA9110}),
      .buffer_generation = 7, .application_attempt = 1};
  Check(carrier_turn.Take(frame) && !carrier_turn.Take(frame),
        "Carrier Lite accepts the owned video application turn once, independently of ordinary ReShade owner.");
  ++frame.application_attempt;
  Check(carrier_turn.Take(frame) && !carrier_turn.Take(frame),
        "Carrier Lite admits the next owned video application turn, not a duplicate callback.");
  ++frame.buffer_generation;
  frame.application_attempt = 1;
  Check(carrier_turn.Take(frame), "Carrier Lite admits a new frontend buffer generation.");
  frame.application = reinterpret_cast<IDXGISwapChain4*>(uintptr_t{0xCA9111});
  Check(carrier_turn.Take(frame), "Carrier Lite identity does not cross application frontends.");
  frame.application_color = nullptr;
  Check(!carrier_turn.Take(frame), "The video callback must contain the actual application color.");
  const auto fallback = plan::LitePresent(plan::Build({.pass_count = 1u, .hook_point = runtime::kHookRender}));
  Check(plan::UsesLitePresent(fallback) && fallback.requested[0] == plan::Stage::RENDER
            && fallback.effective[0] == plan::Stage::PRESENT,
        "The owned video turn uses the existing Lite Present plan without rewriting requested Before SR.");
}
const auto* capability_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9101});
struct CapabilityFixtureDevice11 final : IUnknown {
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
    if (iid == IID_IUnknown) {
      *object = static_cast<IUnknown*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
} capability_device11;
const auto observe_capability_source = [&](bool rr, IUnknown* device11 = nullptr) {
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::created_feature_ids[capability_source] = (rr ? runtime::kFeatureDlssd : runtime::kFeatureDlss);
    runtime::create_contracts[capability_source].source_generation = 1;
    runtime::create_contracts[capability_source].source_type_confirmed = true;
    runtime::create_contracts[capability_source].source_device11_identity = device11;
    runtime::create_contracts[capability_source].source_feature = runtime::created_feature_ids[capability_source];
    runtime::EvaluationStagePlan(capability_source);
  }
  runtime::ObserveGameSrEvaluation(capability_source, nullptr, NVSDK_NGX_Result_Success);
};
{
  const Json after{{"NRPasses", 1u}, {"NRHookPoint", 0u}};
  const Json present{{"NRPasses", 1u}, {"NRHookPoint", 2u}};
  observe_capability_source(false);
  const bool was_enabled = runtime::enabled.exchange(false);
  runtime::ObserveGameSrEvaluation(capability_source, nullptr, NVSDK_NGX_Result_Fail);
  Check(runtime::QueryConfigurationCapability(after).configuration.reason == cap::Reason::GAME_SR_UNOBSERVED,
        "Failed game SR removes After SR eligibility with NR itself disabled.");
  Check(runtime::QueryConfigurationCapability(present).CanSubmit(),
        "Present remains eligible without confirmed game SR.");
  runtime::ObserveGameSrEvaluation(capability_source, nullptr, NVSDK_NGX_Result_Success);
  Check(runtime::QueryConfigurationCapability(after).CanSubmit(),
        "Successful game SR restores After SR eligibility with NR disabled.");
  runtime::enabled = was_enabled;
}
{
  // Real SetOptions detours with synthetic originals, never a game/runtime call.
  constexpr uint32_t v1 = 0xCA9201, v2 = 0xCA9202;
  const auto saved_context = runtime::streamline_output_context;
  const auto saved_options = runtime::real_streamline_dlss_options;
  const auto saved_rr_options = runtime::real_streamline_dlssd_options;
  runtime::real_streamline_dlss_options = +[](const sl::ViewportHandle&, const sl::DLSSOptions&) { return sl::Result::eOk; };
  runtime::real_streamline_dlssd_options = +[](const sl::ViewportHandle&, const sl::DLSSDOptions&) { return sl::Result::eOk; };
  sl::DLSSOptions options;
  sl::DLSSDOptions rr_options;
  const auto request = [&](uint32_t viewport, sl::DLSSMode mode) {
    options.mode = mode;
    return runtime::HookedStreamlineSrOptions<sl::DLSSOptions, sl::kFeatureDLSS,
        &runtime::real_streamline_dlss_options>(sl::ViewportHandle(viewport), options);
  };
  const auto rr_off = [&](uint32_t viewport) {
    rr_options.mode = sl::DLSSMode::eOff;
    return runtime::HookedStreamlineSrOptions<sl::DLSSDOptions, sl::kFeatureDLSS_RR,
        &runtime::real_streamline_dlssd_options>(sl::ViewportHandle(viewport), rr_options);
  };
  const auto active = [](sl::Feature feature, uint32_t viewport) {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    return runtime::streamline_sr_viewports.contains(runtime::StreamlineStreamKey(feature, viewport));
  };
  runtime::ObservePublicStreamlineSr(sl::kFeatureDLSS, v1, true);
  runtime::ObservePublicStreamlineSr(sl::kFeatureDLSS, v2, true);
  runtime::ObservePublicStreamlineSr(sl::kFeatureDLSS_RR, v1, true);
  Check(request(v1, sl::DLSSMode::eOff) == sl::Result::eOk
            && !active(sl::kFeatureDLSS, v1) && active(sl::kFeatureDLSS, v2) && active(sl::kFeatureDLSS_RR, v1),
        "Successful regular SL Off revokes only its exact viewport and feature.");
  runtime::ObservePublicStreamlineSr(sl::kFeatureDLSS, v1, true);
  Check(!active(sl::kFeatureDLSS, v1),
        "A successful outer Evaluate in a confirmed Off mode may be a no-op and cannot restore public SR.");
  runtime::real_streamline_dlss_options = +[](const sl::ViewportHandle&, const sl::DLSSOptions&) {
    return sl::Result::eErrorInvalidParameter;
  };
  Check(request(v2, sl::DLSSMode::eOff) == sl::Result::eErrorInvalidParameter && active(sl::kFeatureDLSS, v2),
        "Failed SL Off preserves the previously observed source.");
  runtime::real_streamline_dlss_options = +[](const sl::ViewportHandle&, const sl::DLSSOptions&) { return sl::Result::eOk; };
  Check(request(v1, sl::DLSSMode::eDLAA) == sl::Result::eOk && !active(sl::kFeatureDLSS, v1),
        "Selecting DLAA does not claim source execution before Evaluate succeeds.");
  runtime::ObservePublicStreamlineSr(sl::kFeatureDLSS, v1, true);
  Check(active(sl::kFeatureDLSS, v1), "Actual DLAA Evaluate restores the previously revoked viewport.");
  Check(rr_off(v1) == sl::Result::eOk && !active(sl::kFeatureDLSS_RR, v1)
            && active(sl::kFeatureDLSS, v1) && active(sl::kFeatureDLSS, v2),
        "RR Off does not revoke regular DLSS viewports.");

  runtime::ObserveGameSrEvaluation(capability_source, nullptr, NVSDK_NGX_Result_Fail);
  const Json after{{"NRPasses", 1u}, {"NRHookPoint", 0u}};
  const Json present{{"NRPasses", 1u}, {"NRHookPoint", 2u}};
  Check(runtime::QueryConfigurationCapability(after).CanSubmit(),
        "A remaining public SL viewport keeps After SR available.");
  request(v1, sl::DLSSMode::eOff);
  request(v2, sl::DLSSMode::eOff);
  Check(runtime::QueryConfigurationCapability(after).configuration.reason == cap::Reason::GAME_SR_UNOBSERVED
            && runtime::QueryConfigurationCapability(present).CanSubmit(),
        "After SR becomes unavailable after all confirmed SL sources turn Off; Present remains independent.");
  request(v1, sl::DLSSMode::eDLAA);
  Check(runtime::QueryConfigurationCapability(after).configuration.reason == cap::Reason::GAME_SR_UNOBSERVED,
        "Merely selecting SL DLAA does not make After SR available.");
  runtime::ObservePublicStreamlineSr(sl::kFeatureDLSS, v1, true);
  Check(runtime::QueryConfigurationCapability(after).CanSubmit(),
        "Successful DLAA evaluation makes After SR available again.");
  runtime::ObserveGameSrEvaluation(capability_source, nullptr, NVSDK_NGX_Result_Success);

  const auto* owned = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9211});
  const auto* other = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9212});
  const auto* shared = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9213});
  const auto* direct = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9214});
  const auto seed = [&](const NVSDK_NGX_Handle* handle) {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    auto& source = runtime::create_contracts[handle];
    source.source_generation = 1;
    source.source_type_confirmed = true;
    source.source_feature = runtime::kFeatureDlss;
    source.input_width = source.output_width = 1920;
    source.input_height = source.output_height = 1080;
  };
  const auto evaluate = [&](const NVSDK_NGX_Handle* handle, std::optional<uint32_t> viewport) {
    runtime::streamline_output_context = {};
    if (viewport) {
      runtime::streamline_output_context.sr_viewport = viewport;
      runtime::streamline_output_context.sr_feature = sl::kFeatureDLSS;
    }
    runtime::ObserveGameSrEvaluation(handle, nullptr, NVSDK_NGX_Result_Success);
  };
  for (const auto* handle : {owned, other, shared, direct}) seed(handle);
  evaluate(owned, v1);
  evaluate(other, v2);
  evaluate(shared, v1);
  evaluate(shared, v2);
  evaluate(direct, {});
  evaluate(direct, v1);
  runtime::streamline_output_context = {};
  Check(runtime::create_contracts.at(owned).game_sr_evaluated
            && runtime::create_contracts.at(owned).input_width == runtime::create_contracts.at(owned).output_width,
        "A successful native same-resolution DLAA call is valid source evidence.");
  Check(request(v1, sl::DLSSMode::eOff) == sl::Result::eOk
            && runtime::create_contracts.contains(owned) && !runtime::create_contracts.at(owned).game_sr_evaluated
            && runtime::create_contracts.at(other).game_sr_evaluated
            && runtime::create_contracts.at(shared).game_sr_evaluated
            && runtime::create_contracts.at(direct).game_sr_evaluated,
        "Off revokes an exclusively bound native retained handle, not another viewport, shared or direct NGX.");
  evaluate(owned, v1);
  Check(runtime::create_contracts.at(owned).game_sr_evaluated,
        "A genuine subsequent native Evaluate restores source eligibility despite the retained handle.");
  Check(request(v1, sl::DLSSMode::eOff) == sl::Result::eOk
            && !runtime::create_contracts.at(owned).game_sr_evaluated,
        "Repeated Off after a new successful Evaluate is not hidden by the event cache.");
  for (const auto* handle : {owned, other, shared, direct}) {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::create_contracts.erase(handle);
  }
  runtime::UpdateStreamlineSrViewport(sl::kFeatureDLSS, v1, runtime::StreamlineSrEvent::RELEASED);
  runtime::UpdateStreamlineSrViewport(sl::kFeatureDLSS, v2, runtime::StreamlineSrEvent::RELEASED);
  runtime::UpdateStreamlineSrViewport(sl::kFeatureDLSS_RR, v1, runtime::StreamlineSrEvent::RELEASED);
  runtime::streamline_output_context = saved_context;
  runtime::real_streamline_dlss_options = saved_options;
  runtime::real_streamline_dlssd_options = saved_rr_options;
}
for (auto& observed : runtime::stage_telemetry) {
  observed.width = 1920;
  observed.height = 1080;
}
const Json pair{{"NRPasses", 2u}, {"NRHookPoint", 0u}, {"NRPreset", 1u},
                {"NRFollowInputRes", false}, {"NRResolutionScale", 1.f},
                {"NRPass2Stage", 0u}, {"NRPass2Preset", 1u},
                {"NRPass2ResolutionMode", 2u}, {"NRPass2ResolutionScale", .67f},
                {"NRPass3Stage", 0u}, {"NRPass3ResolutionMode", 0u},
                {"NRPass4Stage", 0u}, {"NRPass4ResolutionMode", 0u}};
const auto apply = [&](const Json& settings) {
  error.clear();
  return adapter::Apply({.scope = presets::Scope::FULL, .settings = settings}, true, false, &error);
};
const auto reject_unchanged = [&](const Json& settings) {
  const auto snapshot = profile::Snapshot();
  const auto bytes = Bytes();
  const auto write_count = writes.size();
  const auto generation = runtime::configuration_generation.load();
  const auto history = runtime::history_reset_epoch.load();
  Check(!apply(settings) && !error.empty(), "Ineligible preset is rejected with a reason.");
  Check(profile::Snapshot() == snapshot && Bytes() == bytes && writes.size() == write_count
            && runtime::configuration_generation.load() == generation && runtime::history_reset_epoch.load() == history,
        "Rejected preset preserves INI, current settings, generation and history without writes.");
  error.clear();
  Check(!profile::ApplySnapshot(settings, &error) && !error.empty(), "Profile application uses the production capability gate.");
  Check(profile::Snapshot() == snapshot && Bytes() == bytes && writes.size() == write_count,
        "Rejected profile preserves INI and current settings without writes.");
};

#include "stage_edit_runtime_cases.hpp"
#include "stage_gpu_runtime_cases.hpp"
#include "present_resolution_edit_cases.hpp"

{
  runtime::PresentStream internal_present;
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::features.emplace(internal_present.Handle(), runtime::FeatureState{});
  }
  for (const unsigned count : {1u, 2u}) {
    auto present_request = pair;
    present_request.update({{"NRHookPoint", 2u}, {"NRPasses", count}, {"NRPass2ResolutionMode", 0u}});
    Check(apply(present_request), "Source capability fixture starts from one / two Present passes.");
    auto render_request = present_request;
    render_request["NRHookPoint"] = 1u;
    for (const bool rr : {true, false, true, false}) {
      observe_capability_source(rr);
      const auto sequence = runtime::last_source_plan.sequence;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::EvaluationStagePlan(internal_present.Handle(), false);
      }
      Check(runtime::last_source_plan.sequence == sequence && runtime::stage_source_rr.load() == rr,
            "Internal Present planning preserves the observed game SR / RR capability.");
      const auto result = runtime::QueryConfigurationCapability(render_request);
      Check(result.plan_reason == (rr ? plan::Reason::RR_AFTER : plan::Reason::NONE)
                && runtime::ValidateConfigurationCapability(render_request, &error) == !rr
                && runtime::CanChooseSetting(runtime::kSetHookPoint, 1.f, &error) == !rr,
            "Render eligibility follows real game SR / RR changes after internal Present planning.");
      const auto rows = adapter::Preview({.scope = presets::Scope::FULL, .settings = render_request}, true);
      Check(std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
              return row.key == "NRHookPoint" && std::string_view(row.status)
                  == (rr ? "Unavailable in current environment" : "Will change");
            }), "Production configuration preview follows the latest game source.");
      if (rr) {
        reject_unchanged(render_request);
      } else {
        Check(apply(render_request), "Real SR restores Render application without restarting.");
        Check(apply(present_request), "Restore Present before the next source observation.");
      }
    }
    {
      renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
      runtime::ForgetSourceHandleLocked(capability_source);
      runtime::EvaluationStagePlan(internal_present.Handle(), false);
    }
    const auto unknown = runtime::QueryConfigurationCapability(render_request);
    Check(unknown.configuration.status == cap::Status::NEEDS_PROOF
              && unknown.configuration.reason == cap::Reason::GAME_SR_UNOBSERVED,
          "Released game source leaves Render waiting for source evidence after internal planning.");
    Check(runtime::ValidateConfigurationCapability(present_request, &error),
          "Missing game source does not block one / two Present passes.");
    auto after_request = render_request;
    after_request["NRHookPoint"] = 0u;
    Check(runtime::QueryConfigurationCapability(after_request).configuration.reason == cap::Reason::GAME_SR_UNOBSERVED,
          "After SR also waits for a confirmed game source following release.");
    reject_unchanged(render_request);
    observe_capability_source(false);
  }
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::ForgetSourceHandleLocked(internal_present.Handle());
  }
  Check(apply(pair), "Source alternation restores the following capability fixture.");
}

// A stale native FG owner must follow the existing planner's route boundary:
// only experimental Present chains treat it as an owner of a mixed NR chain.
runtime::native_fg_owns = true;
auto owner_request = pair;
owner_request["NRHookPoint"] = 1u;
owner_request["NRPass2Stage"] = 2u;
runtime::hook_point = 1u;
runtime::stack_passes = 2u;
runtime::pass_stage[0] = 2u;
const auto existing_plan = runtime::RequestedStagePlan();
const auto owner_result = runtime::QueryConfigurationCapability(owner_request);
std::cout << "native-owner/nonexperimental: planner_valid=" << existing_plan.valid
          << " planner_reason=" << static_cast<unsigned>(existing_plan.reason)
          << " adapter_submit=" << owner_result.CanSubmit()
          << " adapter_reason=" << static_cast<unsigned>(owner_result.configuration.reason) << '\n';
Check(existing_plan.valid && owner_result.CanSubmit(),
      "Nonexperimental Render to Upscaled retains the existing FG-compatible route with native owner state.");
runtime::native_fg_owns = false;
runtime::pass_stage[0] = 0u;
runtime::stack_passes = 1u;
runtime::hook_point = 0u;

for (const bool bridge : {false, true}) {
  runtime::d3d12_swapchain_seen = !bridge;
  runtime::d3d11_swapchain_seen = bridge;
  runtime::dx11_route = runtime::kDx11RouteNative;
  observe_capability_source(false, bridge ? &capability_device11 : nullptr);
  Check(runtime::CurrentExecutionApi() == (bridge ? cap::Api::DX11 : cap::Api::DX12),
        "Same-stage and cross-stage matrix uses the intended native source API.");
  for (const unsigned hook : {1u, 0u}) {
    auto request = pair;
    request["NRHookPoint"] = hook;
    const auto result = runtime::QueryConfigurationCapability(request);
    Check(result.CanSubmit() && !result.execution_proven && result.group_count == 1
              && result.working_sizes[0] == cap::Size{1920, 1080}
              && result.working_sizes[1] == cap::Size{1286, 724},
          "Native DX12 / DX11 bridge Render / Upscaled pair retains supported unequal sizes, without execution proof.");
    std::cout << "capability-ui: applying supported pair bridge=" << bridge << " hook=" << hook << '\n';
    Check(apply(request), "Production preset applies a supported same-stage unequal-size pair.");
    Check(runtime::CanChooseSetting(runtime::kSetPassResolutionScale[0], .75f, &error),
          "UI allows changing the supported pair's scale.");
    for (const unsigned count : {3u, 4u}) {
      auto incompatible = request;
      incompatible["NRPasses"] = count;
      const auto rejected = runtime::QueryConfigurationCapability(incompatible);
      Check(!rejected.CanSubmit() && rejected.configuration.reason == cap::Reason::GROUP_SIZE_MISMATCH,
            "Three / four passes in one group reject unequal actual sizes.");
      Check(!runtime::CanChooseSetting(runtime::kSetStackPasses, static_cast<float>(count), &error),
            "UI rejects expanding an unequal-size pair to three / four same-stage passes.");
      reject_unchanged(incompatible);
    }
  }
  for (const unsigned count : {2u, 4u}) {
    auto request = pair;
    request["NRHookPoint"] = 1u;
    request["NRPasses"] = count;
    request["NRPass2Stage"] = (count == 2 ? 2u : 0u);
    request["NRPass3Stage"] = 2u;
    request["NRPass4ResolutionMode"] = 2u;
    request["NRPass4ResolutionScale"] = .5f;
    const auto result = runtime::QueryConfigurationCapability(request);
    Check(result.CanSubmit() && result.group_count == 2 && !result.execution_proven,
          "Native DX12 / DX11 bridge Render to Upscaled 1+1 / 2+2 remains eligible.");
    Check(apply(request), "Preset application preserves supported Render to Upscaled chains.");
  }
}

{
  struct Device11Identity final : IUnknown {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
      if (iid == IID_IUnknown) {
        *object = static_cast<IUnknown*>(this);
        AddRef();
        return S_OK;
      }
      *object = nullptr;
      return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
  } device11_identity;
  const auto saved_d3d12_present = runtime::d3d12_present_seen.exchange(false);
  auto mixed_request = pair;
  mixed_request.update({{"NRHookPoint", 1u}, {"NRPass2Stage", 2u}});
  Check(runtime::D3D11OnlySession() && apply(mixed_request),
        "Prepare a Render and Upscaled chain in the D3D11 presentation session.");
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::ForgetSourceHandleLocked(capability_source);
  }
  const auto* bridge_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9102});
  const auto* foreign_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9103});
  renodx::addons::dlss5::bridge::OwnedParameters source_parameters;
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::RegisterCreatedFeatureLocked(bridge_source, runtime::kFeatureDlss, &source_parameters, &device11_identity);
    runtime::RegisterCreatedFeatureLocked(foreign_source, runtime::kFeatureDlss, &source_parameters);
  }
  const auto observe = [&](const NVSDK_NGX_Handle* handle) {
    runtime::ObserveGameSrEvaluation(handle, nullptr, NVSDK_NGX_Result_Success);
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    return runtime::EvaluationStagePlan(handle);
  };
  const auto bridge_plan = observe(bridge_source);
  Check(bridge_plan.valid && bridge_plan.mixed && runtime::CurrentExecutionApi() == cap::Api::DX11
            && runtime::QueryConfigurationCapability(mixed_request).CanSubmit(),
        "The registered D3D11 source drives the same native Bridge plan in execution and configuration.");

  runtime::dx11_route = runtime::kDx11RouteForeign;
  const auto foreign_plan = observe(foreign_source);
  const auto foreign = runtime::QueryConfigurationCapability(mixed_request);
  Check(runtime::D3D11OnlySession() && foreign_plan.valid && foreign_plan.mixed
            && runtime::CurrentExecutionApi() == cap::Api::DX12
            && foreign.CanSubmit() && foreign.group_count == foreign_plan.group_count,
        "A registered D3D12 source keeps native execution and configuration eligibility on the D3D11 swapchain.");
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::ForgetSourceHandleLocked(foreign_source);
    runtime::ForgetSourceHandleLocked(bridge_source);
  }
  Check(runtime::CurrentExecutionApi() == cap::Api::DX11
            && !runtime::QueryConfigurationCapability(mixed_request).CanSubmit(),
        "Releasing the observed D3D12 source returns configuration to the current D3D11 fallback.");
  runtime::dx11_route = runtime::kDx11RouteNative;
  runtime::d3d12_present_seen = saved_d3d12_present;
  observe_capability_source(false);
}

runtime::d3d12_swapchain_seen = true;
runtime::d3d11_swapchain_seen = false;
auto present = pair;
present["NRHookPoint"] = 2u;
Check(apply(present), "Ordinary native DX12 Present unequal-size pair is eligible with explicit FG Off.");
for (const auto declaration : {runtime::NativeFgDeclaration::kOn, runtime::NativeFgDeclaration::kUnknown}) {
  runtime::native_fg_declaration = declaration;
  runtime::native_fg_public_off = false;
  const auto result = runtime::QueryConfigurationCapability(present);
  Check(!result.CanSubmit() && result.configuration.reason == cap::Reason::FG_OFF_REQUIRED,
        "Ordinary Present pair requires explicit FG Off; On / Unknown cannot submit.");
  auto change = present;
  change["NRPass2ResolutionScale"] = .5f;
  reject_unchanged(change);
}
runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
runtime::native_fg_public_off = true;
auto change = present;
change["NRPass2ResolutionScale"] = .5f;
Check(!adapter::Preview({.scope = presets::Scope::FULL, .settings = change}, true).empty(),
      "Eligible Present change can be previewed.");
runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOn;
reject_unchanged(change);
runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
Check(apply(change), "Same request is revalidated and accepted after FG returns to Off.");

{
  auto inherited = present;
  inherited["NRPass2ResolutionMode"] = 0u;
  Check(apply(inherited) && runtime::CanChooseSetting(runtime::kSetFollowInputRes, 1.f, &error),
        "The menu accepts Follow Input for a pair that inherits one working size.");
  inherited["NRFollowInputRes"] = true;
  const auto snapshot = profile::Snapshot();
  const auto rows = adapter::Preview({.scope = presets::Scope::FULL, .settings = inherited}, true);
  Check(std::any_of(rows.begin(), rows.end(), [](const auto& row) {
          return row.key == "NRFollowInputRes" && std::string_view(row.status) == "Will change";
        }) && profile::Snapshot() == snapshot, "Preset preview permits the inherited pair and leaves settings intact.");
  presets::Document decoded;
  Check(presets::Parse(presets::Serialize({.scope = presets::Scope::FULL, .settings = inherited}), &decoded)
            && decoded.settings == inherited && apply(decoded.settings),
        "A serialized Follow Input preset round-trips through the same capability policy.");
  const auto queried = runtime::QueryConfigurationCapability();
  Check(queried.CanSubmit() && !queried.execution_proven
            && queried.working_sizes[0] == cap::Size{} && queried.working_sizes[1] == cap::Size{},
        "Configuration snapshots leave inherited working sizes unknown without current Guide evidence.");
  Check(apply(change), "Restore the fixed-size Present pair for the following capability cases.");
}

runtime::experimental_present_chain = true;
auto b1 = pair;
b1["NRPass2Stage"] = 3u;
const auto b1_result = runtime::QueryConfigurationCapability(b1);
Check(b1_result.configuration.status == cap::Status::NEEDS_PROOF
          && b1_result.configuration.reason == cap::Reason::B1_FRAME_PROOF_REQUIRED && !b1_result.execution_proven,
      "B1 configuration cannot fabricate current-frame execution proof.");
reject_unchanged(b1);
runtime::experimental_present_chain = false;

observe_capability_source(true);
auto rr = pair;
rr["NRHookPoint"] = 1u;
rr["NRPass2Stage"] = 2u;
const auto rr_result = runtime::QueryConfigurationCapability(rr);
Check(rr_result.plan_reason == plan::Reason::RR_AFTER && rr_result.group_count == 1,
      "RR retains requested Render but reports effective Upscaled grouping.");
reject_unchanged(rr);
observe_capability_source(false);

runtime::d3d12_swapchain_seen = false;
{
  namespace vk = runtime::vk;
  std::cout << "capability-ui: CPU + MOCK Vulkan configuration facts consumer\n";
  const auto saved_vulkan_runtime = vk::runtime;
  const auto saved_vulkan_facts = vk::configuration_facts;
  const auto saved_direct_load_state = runtime::direct_load_state;
  const auto saved_source_api = runtime::stage_source_api.exchange(cap::Api::VULKAN);
  const bool saved_vulkan_present = runtime::vulkan_present_seen.exchange(true);
  runtime::direct_load_state = runtime::DirectLoadState::Ready;
  const bool saved_adaptive_enabled = runtime::nr_adaptive_enabled.exchange(true);
  const auto adaptive_history = runtime::history_reset_epoch.load();
  Check(runtime::CopyAdaptiveStatus().reason == renodx::addons::dlss5::adaptive_resolution::Reason::UNSUPPORTED
            && runtime::nr_adaptive_enabled.load() && runtime::history_reset_epoch.load() == adaptive_history,
        "Vulkan reports unsupported automatic sizing without changing the saved request or NR History.");
  runtime::nr_adaptive_enabled = saved_adaptive_enabled;
  vk::runtime = {.failed = true};
  vk::configuration_facts = {};

  auto inherited = pair;
  inherited["NRPass2ResolutionMode"] = 0u;
  const auto failed_init = runtime::QueryConfigurationCapability(inherited);
  Check(failed_init.configuration.status == cap::Status::UNAVAILABLE
            && failed_init.configuration.reason == cap::Reason::RUNTIME_UNAVAILABLE,
        "Vulkan init failure is unavailable even with the D3D runtime ready.");

  // RHI Vulkan game with no native SR: the NR image is preloaded, a usable
  // Present window was prepared, and no Feature 18 or game Evaluate ran.
  const auto saved_direct_api = runtime::direct_api;
  const auto saved_present_ready = runtime::temporal_vulkan_present_ready.exchange(true);
  runtime::NgxLoaderSymbols loaded_vulkan;
  loaded_vulkan.nr_ready = true;
  loaded_vulkan.nr_vulkan_exports_ready = true;
  loaded_vulkan.nr_module = reinterpret_cast<HMODULE>(uintptr_t{0xCA9107});
  const auto* saved_loader = runtime::ngx_loader_published.exchange(&loaded_vulkan);
  runtime::direct_api.module = loaded_vulkan.nr_module;
  vk::runtime = {};
  auto recover_present = inherited;
  recover_present["NRPasses"] = 1u;
  recover_present["NRHookPoint"] = 2u;
  const auto preloaded = runtime::QueryConfigurationCapability(recover_present);
  Check(preloaded.CanSubmit() && preloaded.plan_reason == plan::Reason::NONE
            && !preloaded.execution_proven && vk::runtime.device == nullptr
            && runtime::ValidateConfigurationCapability(recover_present, &error),
        "Preloaded Vulkan NR and a prepared Present window permit recovery before the first Evaluate.");
  const auto saved_defaults = profile::defaults_snapshot;
  const auto saved_slot = profile::state.slots[1];
  const auto saved_display = profile::slot_display_cache[1];
  const auto saved_validator = profile::capability_validator;
  profile::defaults_snapshot = profile::Snapshot(true);
  profile::state.slots[1] = {.populated = true, .template_version = profile::data::TEMPLATE_VERSION};
  profile::capability_validator = runtime::ValidateConfigurationCapability;
  Check(profile::SlotAvailable(1, &error) && profile::SlotDisplayAvailable(1, &error)
            && profile::slot_display_cache[1].settings["NRHookPoint"] == 2u
            && profile::slot_display_cache[1].settings["NRResolutionScale"] == .67f,
        "Vulkan Balanced can be selected before NR initializes and requests Present at 67%.");
  runtime::temporal_vulkan_present_ready = false;
  Check(!profile::SlotAvailable(1, &error),
        "The profile cannot request Present when the actual Vulkan output window is not prepared.");
  runtime::temporal_vulkan_present_ready = true;
  profile::state.slots[1].overrides["NRResolutionScale"] = 1.f;
  Check(profile::SlotAvailable(1, &error) && profile::SlotDisplayAvailable(1, &error)
            && profile::slot_display_cache[1].settings["NRResolutionScale"] == 1.f,
        "An existing explicit Vulkan full-resolution override remains available without rewriting the official template.");
  profile::state.slots[1].overrides.clear();
  Check(profile::SlotDisplayAvailable(1, &error)
            && profile::slot_display_cache[1].settings["NRResolutionScale"] == .67f,
        "Restoring the official Vulkan template returns to 67%.");
  const auto unified = profile::slot_display_cache[1].settings;
  const auto rebuilds = profile::slot_display_cache[1].rebuilds;
  runtime::stage_source_api = cap::Api::DX12;
  profile::SlotDisplayAvailable(1, &error);
  Check(profile::slot_display_cache[1].settings == unified && profile::slot_display_cache[1].rebuilds == rebuilds,
        "The unified cached Balanced recipe is identical across Vulkan and DirectX.");
  runtime::stage_source_api = cap::Api::VULKAN;
  profile::defaults_snapshot = saved_defaults;
  profile::state.slots[1] = saved_slot;
  profile::slot_display_cache[1] = saved_display;
  profile::capability_validator = saved_validator;
  runtime::temporal_vulkan_present_ready = false;
  Check(!runtime::ValidateConfigurationCapability(recover_present, &error),
        "A preloaded runtime alone cannot authorize an unavailable Present output route.");
  runtime::temporal_vulkan_present_ready = true;
  loaded_vulkan.nr_vulkan_exports_ready = false;
  Check(runtime::QueryConfigurationCapability(recover_present).configuration.reason == cap::Reason::ENVIRONMENT_UNKNOWN,
        "An unverified Vulkan export set leaves initialization capability unknown.");
  loaded_vulkan.nr_vulkan_exports_ready = true;
  vk::runtime.failed = true;
  Check(runtime::QueryConfigurationCapability(recover_present).configuration.reason == cap::Reason::RUNTIME_UNAVAILABLE,
        "A failed Vulkan Init stays unavailable despite a valid preloaded runtime.");
  runtime::ngx_loader_published = saved_loader;
  runtime::direct_api = saved_direct_api;
  runtime::temporal_vulkan_present_ready = saved_present_ready;

  vk::runtime = {.device = reinterpret_cast<VkDevice>(uintptr_t{0xCA9104})};
  vk::configuration_facts = {
      .source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9105}),
      .source_generation = 1,
      .ray_reconstruction = true,
      .geometry = {.reference_width = 2560, .reference_height = 1440},
      .group = {.stage = plan::Stage::UPSCALED, .begin = 0, .count = 2},
      .recorded_passes = 2};
  auto& vk_source = vk::features[vk::configuration_facts.source];
  vk_source.id = runtime::kFeatureDlssd;
  vk_source.ngx.game_sr_evaluated = true;
  const auto recorded = runtime::QueryConfigurationCapability(inherited);
  Check(recorded.CanSubmit() && !recorded.execution_proven
            && recorded.working_sizes[0] == cap::Size{2560, 1440}
            && recorded.working_sizes[1] == cap::Size{2560, 1440},
        "Vulkan Full inherited configuration uses the recorded output size for both passes.");

  const auto independent = runtime::QueryConfigurationCapability(pair);
  Check(independent.CanSubmit() && runtime::ValidateConfigurationCapability(pair, &error)
            && independent.working_sizes[0] == cap::Size{2560, 1440}
            && independent.working_sizes[1] == cap::Size{1715, 965},
        "Vulkan accepts independent manual sizes against the same full output reference.");
  auto four = pair;
  four.update({{"NRPasses", 4u}, {"NRResolutionScale", .75f},
               {"NRPass2ResolutionScale", .5f}, {"NRPass3ResolutionMode", 0u},
               {"NRPass4ResolutionMode", 2u}, {"NRPass4ResolutionScale", .625f}});
  const auto four_result = runtime::QueryConfigurationCapability(four);
  Check(four_result.CanSubmit() && runtime::ValidateConfigurationCapability(four, &error)
            && four_result.working_sizes[0] == cap::Size{1920, 1080}
            && four_result.working_sizes[1] == cap::Size{1280, 720}
            && four_result.working_sizes[2] == four_result.working_sizes[0]
            && four_result.working_sizes[3] == cap::Size{1600, 900},
        "Vulkan four pass mode 0 inherits Pass 1 while mode 2 uses the full reference.");
  {
    const bool was_present = runtime::temporal_vulkan_present_ready.exchange(true);
    const auto was_fg = runtime::native_fg_declaration.exchange(runtime::NativeFgDeclaration::kOff);
    const bool was_fg_off = runtime::native_fg_public_off.exchange(true);
    const bool was_owner = runtime::native_fg_owns.exchange(false);
    auto mixed = four;
    mixed["NRPass3Stage"] = 3u;
    const auto pending = runtime::QueryConfigurationCapability(mixed);
    Check(pending.CanSubmit() && !pending.execution_proven && pending.group_count == 2
              && pending.groups[0].CanSubmit() && pending.groups[1].reason == cap::Reason::B1_FRAME_PROOF_REQUIRED
              && runtime::ValidateConfigurationCapability(mixed, &error),
          "Vulkan configuration admits the four-pass mixed request before a per-acquisition source proof.");
    runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOn;
    Check(!runtime::QueryConfigurationCapability(mixed).CanSubmit(),
          "Vulkan mixed configuration remains unavailable with native FG On.");
    runtime::native_fg_declaration = was_fg;
    runtime::native_fg_public_off = was_fg_off;
    runtime::native_fg_owns = was_owner;
    runtime::temporal_vulkan_present_ready = was_present;
  }
  auto follow_pass = four;
  follow_pass["NRPass3ResolutionMode"] = 1u;
  const auto follow_pass_result = runtime::QueryConfigurationCapability(follow_pass);
  Check(!follow_pass_result.CanSubmit() && follow_pass_result.configuration.reason == cap::Reason::INDEPENDENT_MODE_UNSUPPORTED
            && follow_pass_result.configuration.pass == 2,
        "Vulkan still rejects a new per-pass Follow Input request.");
  reject_unchanged(follow_pass);
  auto scaled = inherited;
  scaled["NRResolutionScale"] = .67f;
  const auto scaled_result = runtime::QueryConfigurationCapability(scaled);
  Check(scaled_result.CanSubmit() && runtime::ValidateConfigurationCapability(scaled, &error)
            && scaled_result.working_sizes[0] == cap::Size{1715, 965}
            && scaled_result.working_sizes[1] == scaled_result.working_sizes[0],
        "Vulkan accepts a shared manual working scale within the recorded full output reference.");
  auto follow_input = scaled;
  follow_input["NRFollowInputRes"] = true;
  const auto follow_result = runtime::QueryConfigurationCapability(follow_input);
  Check(!follow_result.CanSubmit() && follow_result.configuration.reason == cap::Reason::INDEPENDENT_MODE_UNSUPPORTED,
        "Vulkan rejects a new Follow Input request while retaining manual scale.");
  reject_unchanged(follow_input);
  auto render = inherited;
  render["NRHookPoint"] = 1u;
  const auto render_result = runtime::QueryConfigurationCapability(render);
  Check(render_result.CanSubmit() && render_result.plan_reason == plan::Reason::RR_AFTER
            && render_result.working_sizes[0] == cap::Size{2560, 1440},
        "Vulkan RR configuration describes its existing effective Upscaled fallback.");
  vk::configuration_facts.ray_reconstruction = false;
  vk_source.id = runtime::kFeatureDlss;
  const auto native_render = runtime::QueryConfigurationCapability(render);
  Check(native_render.CanSubmit() && runtime::ValidateConfigurationCapability(render, &error)
            && native_render.plan_reason == plan::Reason::NONE && !native_render.execution_proven
            && native_render.working_sizes[0] == cap::Size{},
        "Observed Vulkan DLSS admits Render but does not reuse After SR geometry or claim execution.");
  vk::configuration_facts.ray_reconstruction = true;
  vk_source.id = runtime::kFeatureDlssd;
  auto present = inherited;
  present["NRHookPoint"] = 2u;
  const auto present_result = runtime::QueryConfigurationCapability(present);
  const auto present_rows = adapter::Preview({.scope = presets::Scope::FULL, .settings = present}, true);
  Check(present_result.CanSubmit() && present_result.plan_reason == plan::Reason::PRESENT_AFTER
            && std::any_of(present_rows.begin(), present_rows.end(), [](const auto& row) {
                 return row.key == "NRHookPoint" && std::string_view(row.status) != "Unsupported";
               }), "Vulkan preview retains a Present request with its existing effective Upscaled fallback.");

  vk::configuration_facts.recorded_passes = 0;
  const auto unrecorded = runtime::QueryConfigurationCapability(inherited);
  Check(unrecorded.CanSubmit() && unrecorded.working_sizes[0] == cap::Size{} && unrecorded.working_sizes[1] == cap::Size{},
        "Vulkan geometry without a recorded pass leaves both working sizes unknown.");
  vk::features.erase(reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9105}));
  vk::configuration_facts = {};
  const auto released = runtime::QueryConfigurationCapability(inherited);
  const auto released_render = runtime::QueryConfigurationCapability(render);
  Check(!released.CanSubmit() && released.configuration.reason == cap::Reason::GAME_SR_UNOBSERVED
            && released_render.configuration.status == cap::Status::NEEDS_PROOF
            && released_render.configuration.reason == cap::Reason::GAME_SR_UNOBSERVED,
        "Cleared Vulkan facts leave working sizes and the source unknown despite the earlier D3D observation.");

  {
    // Drive the actual outer Streamline and inner Vulkan NGX callbacks.  No
    // Vulkan, NVIDIA runtime or device call is made by these mock originals.
    struct FrameToken final : sl::FrameToken {
      operator uint32_t() const override { return 1; }
    } frame;
    constexpr uint32_t v1 = 0xCA9301, v2 = 0xCA9302;
    const auto* owned = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9311});
    const auto* other = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9312});
    const auto* shared = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9313});
    const auto* direct = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9314});
    const auto* rr = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9315});
    const bool saved_seen = runtime::vulkan_device_seen.exchange(true);
    const bool saved_enabled = runtime::enabled.exchange(false);
    const bool saved_installed = runtime::streamline_hooks_installed.exchange(false);
    const auto saved_tick = runtime::last_present_steady_ns.exchange(runtime::SteadyNowNs());
    const auto saved_owed = runtime::lifecycle_tick_owed_ns.exchange(0);
    const bool was_present = runtime::temporal_vulkan_present_ready.exchange(true);
    const auto saved_context = runtime::streamline_output_context;
    const auto saved_evaluate = runtime::real_streamline_evaluate;
    const auto saved_options = runtime::real_streamline_dlss_options;
    const auto saved_rr_options = runtime::real_streamline_dlssd_options;
    const auto saved_free = runtime::real_streamline_free[0];
    static const NVSDK_NGX_Handle* mock_handle = nullptr;
    static bool mock_invokes_native = true;
    static NVSDK_NGX_Result mock_result = NVSDK_NGX_Result_Success;
    runtime::real_streamline_evaluate = +[](sl::Feature, const sl::FrameToken&,
        const sl::BaseStructure**, uint32_t, sl::CommandBuffer*) {
      if (mock_invokes_native) {
        vk::EvaluateBody(VK_NULL_HANDLE, mock_handle, nullptr, 0, [] { return mock_result; });
      }
      return sl::Result::eOk;
    };
    runtime::real_streamline_dlss_options = +[](const sl::ViewportHandle&, const sl::DLSSOptions&) { return sl::Result::eOk; };
    runtime::real_streamline_dlssd_options = +[](const sl::ViewportHandle&, const sl::DLSSDOptions&) { return sl::Result::eOk; };
    runtime::real_streamline_free[0] = +[](sl::Feature, const sl::ViewportHandle&) { return sl::Result::eOk; };
    const auto seed = [&](const NVSDK_NGX_Handle* handle, NVSDK_NGX_Feature id = runtime::kFeatureDlss) {
      auto& source = vk::features[handle];
      source.id = id;
      source.ngx.source_generation = 1;
      source.ngx.input_width = source.ngx.output_width = 1920;
      source.ngx.input_height = source.ngx.output_height = 1080;
    };
    const auto native = [&](const NVSDK_NGX_Handle* handle) {
      return vk::EvaluateBody(VK_NULL_HANDLE, handle, nullptr, 0, [] { return mock_result; });
    };
    const auto sl_evaluate = [&](const NVSDK_NGX_Handle* handle, uint32_t viewport_id, sl::Feature id = sl::kFeatureDLSS) {
      mock_handle = handle;
      const sl::ViewportHandle viewport(viewport_id);
      const sl::BaseStructure* inputs[] = {&viewport};
      return runtime::HookedStreamlineEvaluate(id, frame, inputs, 1, nullptr);
    };
    const auto request = [&](uint32_t viewport_id, sl::DLSSMode mode) {
      sl::DLSSOptions options{};
      options.mode = mode;
      return runtime::HookedStreamlineSrOptions<sl::DLSSOptions, sl::kFeatureDLSS,
          &runtime::real_streamline_dlss_options>(sl::ViewportHandle(viewport_id), options);
    };
    seed(owned);
    Check(NVSDK_NGX_SUCCEED(native(owned)) && vk::features.at(owned).ngx.game_sr_evaluated
              && !vk::features.at(owned).ngx.game_sr_origin_observed,
          "A pre-hook Vulkan native SR success establishes execution, not direct/SL ownership.");
    runtime::streamline_hooks_installed = true;
    mock_handle = owned;
    Check(runtime::HookedStreamlineEvaluate(sl::kFeatureDLSS, frame, nullptr, 0, nullptr) == sl::Result::eOk
              && !vk::features.at(owned).ngx.game_sr_origin_observed,
          "A Vulkan SL outer call with unknown viewport does not permanently mark the native source direct.");
    Check(sl_evaluate(owned, v1) == sl::Result::eOk
              && vk::features.at(owned).ngx.game_sr_streamline_origin == runtime::StreamlineStreamKey(sl::kFeatureDLSS, v1)
              && runtime::QueryConfigurationCapability(inherited).CanSubmit()
              && runtime::QueryConfigurationCapability(render).CanSubmit(),
          "Actual SL outer plus Vulkan native same-size DLAA success establishes exact viewport and both SR hook points.");
    Check(request(v1, sl::DLSSMode::eOff) == sl::Result::eOk && vk::features.contains(owned)
              && !vk::features.at(owned).ngx.game_sr_evaluated
              && runtime::QueryConfigurationCapability(inherited).configuration.reason == cap::Reason::GAME_SR_UNOBSERVED
              && runtime::QueryConfigurationCapability(render).configuration.reason == cap::Reason::GAME_SR_UNOBSERVED
              && runtime::QueryConfigurationCapability(present).CanSubmit(),
          "Successful SL Off revokes retained Vulkan handle without changing Present capability.");
    mock_invokes_native = false;
    Check(sl_evaluate(owned, v1) == sl::Result::eOk && !vk::features.at(owned).ngx.game_sr_evaluated,
          "Vulkan outer-only successful SL evaluation is not a native SR execution receipt.");
    Check(request(v1, sl::DLSSMode::eDLAA) == sl::Result::eOk && !vk::features.at(owned).ngx.game_sr_evaluated,
          "Vulkan On does not restore SR until genuine native evaluation.");
    mock_invokes_native = true;
    Check(sl_evaluate(owned, v1) == sl::Result::eOk && vk::features.at(owned).ngx.game_sr_evaluated
              && runtime::QueryConfigurationCapability(inherited).CanSubmit(),
          "Vulkan native Evaluate restores the previously revoked exact source.");
    runtime::real_streamline_dlss_options = +[](const sl::ViewportHandle&, const sl::DLSSOptions&) {
      return sl::Result::eErrorInvalidParameter;
    };
    Check(request(v1, sl::DLSSMode::eOff) == sl::Result::eErrorInvalidParameter && vk::features.at(owned).ngx.game_sr_evaluated,
          "A failed Vulkan SL Off request preserves confirmed execution.");
    runtime::real_streamline_dlss_options = +[](const sl::ViewportHandle&, const sl::DLSSOptions&) { return sl::Result::eOk; };

    for (const auto* handle : {other, shared, direct}) seed(handle);
    seed(rr, runtime::kFeatureDlssd);
    sl_evaluate(other, v2);
    sl_evaluate(shared, v1);
    sl_evaluate(shared, v2);
    native(direct);
    sl_evaluate(direct, v1);
    sl_evaluate(rr, v1, sl::kFeatureDLSS_RR);
    Check(request(v1, sl::DLSSMode::eOff) == sl::Result::eOk
              && !vk::features.at(owned).ngx.game_sr_evaluated
              && vk::features.at(other).ngx.game_sr_evaluated && vk::features.at(shared).ngx.game_sr_evaluated
              && vk::features.at(direct).ngx.game_sr_evaluated && vk::features.at(rr).ngx.game_sr_evaluated,
          "Vulkan exact SL Off preserves unrelated, shared, direct and RR native sources.");
    Check(runtime::HookedStreamlineFreeResources<0>(sl::kFeatureDLSS, sl::ViewportHandle(v2)) == sl::Result::eOk
              && vk::features.contains(other) && !vk::features.at(other).ngx.game_sr_evaluated
              && vk::features.at(shared).ngx.game_sr_evaluated,
          "Successful SL Free revokes identity even when Vulkan native handle is retained.");
    sl::DLSSDOptions rr_options{};
    rr_options.mode = sl::DLSSMode::eOff;
    Check(runtime::HookedStreamlineSrOptions<sl::DLSSDOptions, sl::kFeatureDLSS_RR,
              &runtime::real_streamline_dlssd_options>(sl::ViewportHandle(v1), rr_options) == sl::Result::eOk
              && !vk::features.at(rr).ngx.game_sr_evaluated && vk::features.at(direct).ngx.game_sr_evaluated,
          "Vulkan RR Off revokes only its exact native feature/viewport.");
    mock_result = NVSDK_NGX_Result_Fail;
    sl_evaluate(direct, v1);
    Check(!vk::features.at(direct).ngx.game_sr_evaluated,
          "Native Vulkan failed execution revokes even when the outer SL original returns success.");
    for (const auto* handle : {owned, other, shared, direct, rr}) vk::features.erase(handle);
    mock_result = NVSDK_NGX_Result_Success;
    runtime::UpdateStreamlineSrViewport(sl::kFeatureDLSS, v1, runtime::StreamlineSrEvent::RELEASED);
    runtime::UpdateStreamlineSrViewport(sl::kFeatureDLSS, v2, runtime::StreamlineSrEvent::RELEASED);
    runtime::UpdateStreamlineSrViewport(sl::kFeatureDLSS_RR, v1, runtime::StreamlineSrEvent::RELEASED);
    runtime::real_streamline_free[0] = saved_free;
    runtime::real_streamline_dlss_options = saved_options;
    runtime::real_streamline_dlssd_options = saved_rr_options;
    runtime::real_streamline_evaluate = saved_evaluate;
    runtime::streamline_output_context = saved_context;
    runtime::temporal_vulkan_present_ready = was_present;
    runtime::lifecycle_tick_owed_ns = saved_owed;
    runtime::last_present_steady_ns = saved_tick;
    runtime::streamline_hooks_installed = saved_installed;
    runtime::enabled = saved_enabled;
    runtime::vulkan_device_seen = saved_seen;
  }

  vk::configuration_facts = saved_vulkan_facts;
  vk::runtime = saved_vulkan_runtime;
  runtime::direct_load_state = saved_direct_load_state;
  const auto* restored_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9106});
  renodx::addons::dlss5::bridge::OwnedParameters restored_parameters;
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::RegisterCreatedFeatureLocked(restored_source, runtime::kFeatureDlss, &restored_parameters);
    runtime::create_contracts[restored_source].game_sr_evaluated = true;
    runtime::EvaluationStagePlan(restored_source);
  }
  const auto restored_present = runtime::QueryConfigurationCapability(present);
  const auto restored_rows = adapter::Preview({.scope = presets::Scope::FULL, .settings = present}, true);
  Check(restored_present.CanSubmit() && restored_present.plan_reason == plan::Reason::NONE
            && std::any_of(restored_rows.begin(), restored_rows.end(), [](const auto& row) {
                 return row.key == "NRHookPoint" && std::string_view(row.status) != "Unsupported";
               }), "The current DX12 source restores Present capability and preview despite an earlier Vulkan presentation.");
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    runtime::ForgetSourceHandleLocked(restored_source);
  }
  runtime::vulkan_present_seen = saved_vulkan_present;
  observe_capability_source(false);
  runtime::stage_source_api = saved_source_api;
}

// Loading and inspecting unsupported old saved requests must not normalize them.
Check(WritePrivateProfileStringA("RenoDX.DLSS5", "NRHookPoint", "2", ini_path.c_str()) != 0,
      "Seed unsupported saved Present request.");
Check(WritePrivateProfileStringA("RenoDX.DLSS5", "NRPass2ResolutionScale", "0.67", ini_path.c_str()) != 0,
      "Seed saved independent scale.");
runtime::LoadConfiguration();
const auto saved_snapshot = profile::Snapshot();
const auto saved_bytes = Bytes();
runtime::QueryConfigurationCapability();
runtime::CanChooseSetting(runtime::kSetHookPoint, static_cast<float>(runtime::hook_point.load()), &error);
Check(profile::Snapshot() == saved_snapshot && Bytes() == saved_bytes
          && runtime::hook_point.load() == 2 && std::abs(runtime::pass_resolution_scale[0].load() - .67f) < .0001f,
      "Load and capability inspection preserve unsupported old saved values.");

runtime::enabled = true;
runtime::d3d12_swapchain_seen = true;
renodx::addons::dlss5::gpu_timers::Stats sample;
const int64_t now = runtime::SteadyNowNs();
sample.valid = true;
sample.state = renodx::addons::dlss5::gpu_timers::SampleState::VALID;
sample.measured_ns = now;
sample.recorded_ns = now;
sample.identity.device_session = renodx::addons::dlss5::gpu_timers::device_session;
runtime::comparison_ui::CaptureSettings(&sample.identity);
Check(runtime::CurrentGpuSample(sample, now), "Fresh timing with matching configuration identity is current.");
for (auto member : {&renodx::addons::dlss5::gpu_comparison::Identity::configuration_generation,
                    &renodx::addons::dlss5::gpu_comparison::Identity::settings_hash,
                    &renodx::addons::dlss5::gpu_comparison::Identity::resolution_hash,
                    &renodx::addons::dlss5::gpu_comparison::Identity::config_epoch,
                    &renodx::addons::dlss5::gpu_comparison::Identity::device_session,
                    &renodx::addons::dlss5::gpu_comparison::Identity::route,
                    &renodx::addons::dlss5::gpu_comparison::Identity::fg}) {
  auto old = sample;
  ++(old.identity.*member);
  Check(!runtime::CurrentGpuSample(old, now), "Old generation / settings / resolution / route / FG identity cannot be current.");
}
Check(!runtime::CurrentGpuSample(sample, now - 1)
          && !runtime::CurrentGpuSample(sample, now + renodx::addons::dlss5::gpu_timers::internal::kSampleAgeNs + 1),
      "Future and expired timing samples cannot be current.");
{
  auto delayed = sample;
  delayed.recorded_ns = now - renodx::addons::dlss5::gpu_timers::internal::kSampleAgeNs - 1;
  Check(!runtime::CurrentGpuSample(delayed, now), "Fresh completion cannot rejuvenate an old recording.");
  delayed = sample;
  delayed.recorded_ns = 0;
  Check(!runtime::CurrentGpuSample(delayed, now), "Missing recording age cannot prove current execution.");
  const auto saved_observed = runtime::stage_telemetry[1].last_evaluate;
  delayed = sample;
  delayed.identity.source_generation = 42;
  delayed.identity.stable_epoch = runtime::comparison_stable_epochs[1];
  runtime::stage_telemetry[1].last_evaluate.source_generation = 43;
  runtime::stage_telemetry[1].last_evaluate.source_released = false;
  Check(!runtime::CurrentGpuSample(delayed, now), "A different current source rejects the old completed sample.");
  runtime::stage_telemetry[1].last_evaluate.source_generation = 42;
  Check(runtime::CurrentGpuSample(delayed, now), "Matching source and rebuild epoch retain current evidence.");
  runtime::stage_telemetry[1].last_evaluate.source_released = true;
  Check(!runtime::CurrentGpuSample(delayed, now), "Retired source evidence cannot remain current.");
  runtime::stage_telemetry[1].last_evaluate.source_released = false;
  ++delayed.identity.stable_epoch;
  Check(!runtime::CurrentGpuSample(delayed, now), "A different rebuild epoch rejects retained completion.");
  runtime::stage_telemetry[1].last_evaluate = saved_observed;
}
sample.valid = false;
Check(!runtime::CurrentGpuSample(sample, now), "Invalid timing cannot be current.");
sample.valid = true;
runtime::enabled = false;
Check(!runtime::CurrentGpuSample(sample, now), "NR Off never reports current GPU timing.");

// Exercise the real storage worker in independent AppData roots. The owner is
// obtained from a clean worker load, never guessed from the test's executable.
{
  namespace data = renodx::addons::dlss5::profiles;
  const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  std::wstring previous_appdata(required, L'\0');
  if (required != 0) {
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", previous_appdata.data(), required);
    if (length >= required) throw std::runtime_error("LOCALAPPDATA changed during owner fixture setup.");
    previous_appdata.resize(length);
  }
  struct AppdataGuard {
    std::wstring previous;
    ~AppdataGuard() {
      SetEnvironmentVariableW(L"LOCALAPPDATA", previous.empty() ? nullptr : previous.c_str());
    }
  } appdata_guard{previous_appdata};
  const auto load_without_binding = [&](const std::filesystem::path& appdata) {
    if (profile::Busy()) throw std::runtime_error("Owner fixture requires an idle profile worker.");
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", appdata.c_str())) {
      throw std::runtime_error("Cannot isolate owner fixture AppData.");
    }
    for (const auto* key : {"ProfileGameId", "ProfileBalancedInitialized"}) {
      if (!WritePrivateProfileStringA(runtime::kConfigSection, key, nullptr, ini_path.c_str())) {
        throw std::runtime_error("Cannot clear synthetic profile binding.");
      }
    }
    profile::loaded = false;
    profile::writable = true;
    profile::dirty = profile::save_failed = false;
    profile::active = -1;
    profile::pending_action = profile::Action::NONE;
    profile::first_install = {};
    profile::reset = {};
    profile::slot_task = profile::SlotTask::NONE;
    profile::capability_validator = {};
    profile::interaction_busy = {};
    profile::Initialize();
    const auto deadline = GetTickCount64() + 10000;
    while (profile::Busy()) {
      profile::Tick();
      if (GetTickCount64() >= deadline) throw std::runtime_error("Owner fixture load timed out.");
      Sleep(1);
    }
    profile::Tick();
    Check(profile::loaded && profile::writable && !profile::save_failed,
          "Real profile storage worker completes isolated no-binding load.");
  };
  const auto fixture_root = base_directory / "owner-no-binding";
  load_without_binding(fixture_root / "clean");
  const auto owner = profile::state.owner;
  Check(!owner.empty() && profile::fresh_storage, "Empty isolated profile root is genuinely fresh.");
  for (const bool same_owner : {true, false}) {
    const auto appdata = fixture_root / (same_owner ? "same-owner" : "other-game");
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", appdata.c_str())) {
      throw std::runtime_error("Cannot isolate existing owner fixture.");
    }
    std::filesystem::path old_path;
    if (!data::StoragePath(std::string(32, 'a'), &old_path, &error)) throw std::runtime_error(error);
    auto old_state = data::EmptyState(same_owner ? owner : std::string(64, 'f'));
    old_state.slots[3].populated = true;
    old_state.slots[3].snapshot = {{"NRIntensity", .625f}};
    if (!data::Write(old_path, &old_state, 0, profile::Validate, &error)) throw std::runtime_error(error);
    std::ifstream old_file(old_path, std::ios::binary);
    const std::string old_bytes{std::istreambuf_iterator<char>(old_file), std::istreambuf_iterator<char>()};
    old_file.close();
    load_without_binding(appdata);
    Check(profile::fresh_storage == !same_owner,
          "Surviving same-owner Slot file blocks freshness; another game's valid owner does not.");
    const auto before = profile::Snapshot();
    const auto ini_before = Bytes();
    if (same_owner) {
      Check(!profile::TryInitializeBalanced(profile::FirstInstallEvidence::PROVEN_EMPTY,
                                            [](const Json&, std::string*) { return true; })
                && !profile::first_install.pending && profile::Snapshot() == before && Bytes() == ini_before,
            "Old owner without INI binding cannot auto-initialize or change current settings / INI.");
    }
    std::ifstream unchanged_file(old_path, std::ios::binary);
    Check(std::string(std::istreambuf_iterator<char>(unchanged_file), std::istreambuf_iterator<char>()) == old_bytes,
          "No-binding discovery preserves the surviving Slot document byte-for-byte.");
  }
  observe_capability_source(false);
  load_without_binding(fixture_root / "source-cycle");
  profile::capability_validator = runtime::ValidateConfigurationCapability;
  const auto settle_cycle = [&] {
    if (profile::dirty && !profile::Busy()) profile::Schedule(true);
    const auto deadline = GetTickCount64() + 10000;
    while (profile::Busy() || profile::dirty || profile::pending_action != profile::Action::NONE) {
      profile::Tick();
      if (profile::save_failed || GetTickCount64() >= deadline) {
        throw std::runtime_error("Source capability Cycle worker did not settle.");
      }
      Sleep(1);
    }
  };
  Check(apply({{"NRHookPoint", 2u}, {"NRPasses", 1u}, {"NRPass2Stage", 0u}, {"NRPass2ResolutionMode", 0u}}),
        "Real-validator hotkey fixture starts from Present.");
  profile::Observe();
  settle_cycle();
  profile::dirty = true;
  ++profile::serial;
  Check(profile::Cycle(false) && profile::pending_action == profile::Action::SWITCH,
        "Known SR queues official Lite behind the real outgoing save.");
  observe_capability_source(true);
  settle_cycle();
  const auto fallback = runtime::RequestedStagePlan();
  Check(profile::active == 0 && runtime::LiteAutomatic() && runtime::hook_point.load() == runtime::kHookRender
            && runtime::nr_resolution_scale.load() == .75f && plan::UsesLitePresent(fallback)
            && plan::StageResolution(fallback, runtime::EffectivePassResolution(0)).scale == .50f,
        "RR arriving during the outgoing save admits automatic Lite with its Present fallback");
  const auto saved_lite = profile::Snapshot();
  const auto cycle_generation = runtime::configuration_generation.load();
  observe_capability_source(false);
  const auto restored = runtime::RequestedStagePlan();
  Check(profile::active == 0 && runtime::LiteAutomatic() && !plan::UsesLitePresent(restored)
            && restored.At(plan::Stage::RENDER).count == 1
            && plan::StageResolution(restored, runtime::EffectivePassResolution(0)).scale == .75f
            && profile::Snapshot() == saved_lite && runtime::configuration_generation.load() == cycle_generation,
        "Lite recovers Before SR at 75 percent without a second user action or a settings rewrite");
  observe_capability_source(true);
  Check(profile::Cycle(false), "RR still permits the next official Present recipe.");
  settle_cycle();
  Check(profile::active == 1 && runtime::hook_point.load() == runtime::kHookPresent,
        "Balanced applies without inheriting the old Render request.");
  for (int index = 3; index < 6; ++index) {
    profile::state.slots[index] = {.populated = true, .template_version = data::TEMPLATE_VERSION,
        .snapshot = data::Template(index - 3, profile::defaults_snapshot)};
  }
  Check(profile::Cycle(true), "Custom hotkey skips the Render snapshot under real RR.");
  settle_cycle();
  Check(profile::active == 4, "Custom Cycle selects the next genuinely eligible Present snapshot.");
  observe_capability_source(false);
  profile::active = -1;
  profile::state.selected.clear();
  Check(profile::Cycle(true), "Custom hotkey can select its Render snapshot after real SR returns.");
  settle_cycle();
  Check(profile::active == 3 && runtime::hook_point.load() == runtime::kHookRender,
        "Custom SR recovery applies the original Render target.");
  profile::capability_validator = {};
  profile::loaded = false;
}
