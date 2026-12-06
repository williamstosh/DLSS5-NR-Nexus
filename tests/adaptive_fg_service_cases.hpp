/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <iostream>
#include <map>
#include <new>
#include <utility>
#include <vector>

namespace adaptive_fg_service_cases {
namespace addon = renodx::addons::dlss5;

using CloseFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*);
using ResetFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
CloseFn real_close = nullptr;
ResetFn real_reset = nullptr;
struct ListCall {
  ID3D12GraphicsCommandList* list;
  uint64_t identity;
  bool reset;
  HRESULT result;
};
std::vector<ListCall> list_calls;
inline IDXGISwapChain3* sdk_owner_proxy = nullptr;
using CreatePipelineFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
CreatePipelineFn real_create_pipeline = nullptr;
uint32_t pipeline_calls = 0;
bool fail_next_pipeline = false;

HRESULT STDMETHODCALLTYPE ObserveCreatePipeline(ID3D12Device* device,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID iid, void** pipeline) {
  ++pipeline_calls;
  if (std::exchange(fail_next_pipeline, false)) {
    *pipeline = nullptr;
    return E_FAIL;
  }
  return real_create_pipeline(device, desc, iid, pipeline);
}

uint32_t fail_preparation_create = 0;
uint32_t preparation_create_failures = 0;
NVSDK_NGX_Result NVSDK_CONV ObserveCreateModel(ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature,
    const NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** handle) {
  if (native::preparing_adaptive_frame != nullptr && fail_preparation_create != 0) {
    const auto failure = std::exchange(fail_preparation_create, 0u);
    ++preparation_create_failures;
    *handle = nullptr;
    if (failure == 1) throw std::bad_alloc{};
    return NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
  }
  return CreateModel(list, feature, parameters, handle);
}

HRESULT STDMETHODCALLTYPE ObserveClose(ID3D12GraphicsCommandList* list) {
  const auto identity = addon::submission::RecordingIdentity(list).first;
  const auto result = real_close(list);
  list_calls.push_back({.list = list, .identity = identity, .reset = false, .result = result});
  return result;
}

HRESULT STDMETHODCALLTYPE ObserveReset(ID3D12GraphicsCommandList* list,
                                      ID3D12CommandAllocator* allocator, ID3D12PipelineState* state) {
  const auto identity = addon::submission::RecordingIdentity(list).first;
  const auto result = real_reset(list, allocator, state);
  list_calls.push_back({.list = list, .identity = identity, .reset = true, .result = result});
  return result;
}

int Run() {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    const auto debug_result = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
    if (SUCCEEDED(debug_result)) {
      debug->EnableDebugLayer();
    }
    Gpu gpu(false, 16, 16);
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    gpu.device.As(&info);
    Check(debug != nullptr && info != nullptr, "adaptive Service requires the D3D12 debug layer and InfoQueue");
    std::cout << "ADAPTIVE_SERVICE debug_layer=" << (debug != nullptr)
        << " debug_hresult=0x" << std::hex << static_cast<uint32_t>(debug_result) << std::dec
        << " info_queue=" << (info != nullptr) << '\n';
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::present_guides.store(native::kPresentGuidesRequired);
    native::OnNativeFgOptions(false);
    native::stack_passes.store(2);
    native::pass_stage[0].store(0);
    native::nr_follow_input_res.store(false);
    native::nr_resolution_scale.store(1.f);
    native::pass_resolution_mode[0].store(0);
    native::pass_follow[0].store(false);
    native::pass_preset[0].store(2);
    native::codec_mode.store(0);
    native::feed_mode.store(0);
    native::look_mode.store(false);
    native::look_accumulation_mode.store(1);
    native::gpu_timers_enabled.store(true);
    native::chained_temporal_history.store(true);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::intensity.store(.5f);
    native::pass_intensity[0].store(.75f);
    native::pass_transfer_strength[0].store(1.f);
    native::pass_color_strength[0].store(1.f);
    native::control_mask_enabled.store(true);
    native::nr_adaptive_selected_levels.store(0);
    native::nr_adaptive_min_scale.store(.33f);
    native::nr_adaptive_enabled.store(false);
    native::max_worksets.store(4);
    native::adaptive_configuration_settings = native::comparison_ui::CaptureAdaptiveSettings;
    addon::gpu_timers::comparison_settings = native::comparison_ui::CaptureSettings;
    native::direct_api = {};
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.init = control_mask_gpu_cases::InitializeRuntime;
    native::direct_api.create = CreateModel;
    native::direct_api.evaluate = EvaluateModel;
    native::direct_api.release = ReleaseModel;
    native::direct_api.shutdown = control_mask_gpu_cases::ShutdownRuntime;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::direct_runtime_requirements.dual_models = true;
    native::direct_runtime_requirements.file_version = "310.9.16.0";
    PublishOriginalFgRuntimeMock();
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = addon::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = addon::bridge::DestroyOwnedParameters;
    uint32_t masked_calls = 0;
    uint32_t active_successes = 0;
    uint32_t active_failures = 0;
    uint32_t preparation_calls = 0;
    uint32_t preparation_failures = 0;
    uint64_t observing_context = 0;
    std::array<uint32_t, 2> active_pass_masks{}, failed_pass_masks{}, reset_pass_masks{};
    uint32_t partial_role_recordings = 0;
    bool verify_limited_commit = false;
    addon::adaptive_resolution::Sizes before_limited_commit;
    model_parameter_observer = [&](const NVSDK_NGX_Handle* model, const NVSDK_NGX_Parameter* parameters) {
      const auto& provider = native::NgxLoaderView();
      Check(!native::parameter_runtime_via_core.load() && !native::direct_api.private_instance
                && native::direct_api.module == provider.nr_module && !provider.native_ready,
            "both XeFG color roles use the same original mock without a private or Core provider");
      Check(native::GetD3D12Resource(parameters, "DLSSNR.ControlMask") != nullptr,
          "every model call receives the production GPU ControlMask");
      ++masked_calls;
      const bool failing = model_calls + 1 == fail_call;
      if (native::preparing_adaptive_frame != nullptr) {
        ++preparation_calls;
        preparation_failures += failing;
      } else {
        const auto stream = native::fg_service::streams.find({false, observing_context});
        Check(stream != native::fg_service::streams.end(), "active model Evaluate belongs to the observed Service context");
        if (verify_limited_commit && stream->second.adaptive_session->settings.limited_residency
            && stream->second.adaptive_frame.slot == stream->second.adaptive_session->level) {
          Check(stream->second.adaptive_session->status.applied == before_limited_commit
              && stream->second.adaptive_session->applied_generation != stream->second.adaptive_session->status.generation,
              "neither color nor an earlier Pass can commit the requested target before the complete Service output group");
        }
        bool identified = false;
        for (size_t role = 0; role < active_pass_masks.size(); ++role) {
          const auto feature = native::features.find(stream->second.roles[role].Handle());
          if (feature == native::features.end()) continue;
          for (uint32_t pass = 0; pass < native::kMaxNrPasses; ++pass) {
            if (feature->second.slots[pass].handle != model) continue;
            Check(!identified && ((active_pass_masks[role] | failed_pass_masks[role]) & (1u << pass)) == 0,
                "the actual model handle identifies one active role and one new Pass invocation");
            identified = true;
            if (native::GetInt(parameters, "DLSSNR.Reset") != 0) {
              reset_pass_masks[role] |= 1u << pass;
            }
            if (failing) {
              failed_pass_masks[role] |= 1u << pass;
            } else {
              active_pass_masks[role] |= 1u << pass;
            }
          }
        }
        Check(identified, "every non-preparation model Evaluate has an independently observed active role owner");
        if (failing) {
          ++active_failures;
        } else {
          ++active_successes;
        }
      }
    };
    std::cout << "ADAPTIVE_SERVICE evidence=WARP+MOCK Runtime_contract=mock_310.9.16.0 native_NGX=not_run\n";
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "adaptive service real queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "adaptive service real list hooks");
    real_close = reinterpret_cast<CloseFn>((*reinterpret_cast<void***>(gpu.list.Get()))[9]);
    real_reset = reinterpret_cast<ResetFn>((*reinterpret_cast<void***>(gpu.list.Get()))[addon::kCmdSlotReset]);
    Check(DetourTransactionBegin() == NO_ERROR && DetourUpdateThread(GetCurrentThread()) == NO_ERROR,
        "adaptive service lifecycle observer transaction");
    Check(DetourAttach(reinterpret_cast<PVOID*>(&real_close), reinterpret_cast<PVOID>(ObserveClose)) == NO_ERROR
        && DetourAttach(reinterpret_cast<PVOID*>(&real_reset), reinterpret_cast<PVOID>(ObserveReset)) == NO_ERROR,
        "adaptive service lifecycle observer attach");
    Check(DetourTransactionCommit() == NO_ERROR, "adaptive service lifecycle observer commit");
    constexpr auto present_state = D3D12_RESOURCE_STATE_PRESENT;
    const auto texture = [&](DXGI_FORMAT format, D3D12_RESOURCE_STATES resting = NATIVE_INPUT_STATE) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = 16, .Height = 16, .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = format, .SampleDesc = {1, 0}};
      ComPtr<ID3D12Resource> resource;
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
          &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource))), "adaptive service texture");
      gpu.Write(resource.Get(), 0);
      if (resting != D3D12_RESOURCE_STATE_COMMON) {
        gpu.Transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON, resting);
      }
      return resource;
    };
    auto color = texture(DXGI_FORMAT_R8G8B8A8_UNORM, present_state);
    const auto surface_state = [&](ID3D12Resource* surface) {
      return (surface == color.Get() ? present_state : NATIVE_INPUT_STATE);
    };
    auto motion = texture(DXGI_FORMAT_R16G16_FLOAT);
    auto depth = texture(DXGI_FORMAT_R32_FLOAT);
    gpu.Submit();
    funnel_accounting_tests::Restore sdk_restore;
    sdk_restore.Value(&adapter::modules[0]);
    sdk_restore.Value(&adapter::proxies[0]);
    sdk_restore.Atomic(&adapter::retire);
    sdk_restore.Atomic(&adapter::service);
    sdk_restore.Atomic(&adapter::prepare_capture);
    sdk_restore.Atomic(&adapter::requested);
    sdk_restore.Value(&sdk_owner_proxy);
    struct SdkOwners {
      std::map<uintptr_t, ComPtr<ReceiptSwapchain>> proxies;
      ~SdkOwners() {
        for (const auto& [context, proxy] : proxies) Hooks::Destroy(reinterpret_cast<void*>(context));
      }
    } sdk_owners;
    // The SDK stands in for the proxy surface and return. The production
    // Present call owns authorization, color submission and delivery.
    adapter::modules[0].complete = true;
    adapter::modules[0].real[0] = reinterpret_cast<void*>(+[](void*, ID3D12CommandQueue*, const xefg::abi::Init*) -> int32_t { return 0; });
    adapter::modules[0].real[2] = reinterpret_cast<void*>(+[](void*, REFIID iid, void** output) -> int32_t {
      return sdk_owner_proxy != nullptr && SUCCEEDED(sdk_owner_proxy->QueryInterface(iid, output)) ? 0 : -1;
    });
    adapter::modules[0].real[3] = reinterpret_cast<void*>(&FakeResource);
    adapter::modules[0].real[4] = reinterpret_cast<void*>(&FakeConstants);
    adapter::modules[0].real[5] = reinterpret_cast<void*>(&FakeId);
    adapter::modules[0].real[6] = reinterpret_cast<void*>(+[](void*, uint32_t) -> int32_t { return 0; });
    adapter::modules[0].real[8] = reinterpret_cast<void*>(+[](void*) -> int32_t { return 0; });
    adapter::proxies[0].installed = adapter::proxies[0].complete = true;
    adapter::proxies[0].real[4] = reinterpret_cast<void*>(
        +[](IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE) -> HRESULT { return S_OK; });
    xefg::Configure(&native::fg_service::Service, &Prepare, &native::fg_service::Retire,
                    &native::fg_service::Requested);
    const auto retire_owners = [&] {
      for (const auto& [context, proxy] : sdk_owners.proxies) {
        Check(Hooks::Destroy(reinterpret_cast<void*>(context)) == 0, "adaptive Service SDK owner Destroy");
      }
      sdk_owners.proxies.clear();
      native::fg_service::Retire();
    };
    fg::FrameInput input;
    input.context = 0xADAF6;
    input.epoch = 1;
    input.queue = gpu.queue.Get();
    input.backbuffer = color.Get();
    input.backbuffer_state = present_state;
    input.depth = depth.Get();
    input.depth_state = NATIVE_INPUT_STATE;
    input.motion = motion.Get();
    input.motion_state = NATIVE_INPUT_STATE;
    input.color_width = input.color_height = input.guide_width = input.guide_height = 16;
    input.motion_scale_x = input.motion_scale_y = 16.f;
    input.has_constants = true;
    input.fg_enabled = true;
    input.color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    uint32_t present_id = 0;
    uint32_t model_preparation_receipts = 0;
    xefg::PresentSubmissionFact service_submission;
    const auto service = [&] {
      const auto handle = reinterpret_cast<void*>(input.context);
      if (!sdk_owners.proxies.contains(input.context)) {
        auto& proxy = sdk_owners.proxies[input.context];
        proxy.Attach(new ReceiptSwapchain(nullptr));
        proxy->reported_device12 = gpu.device;
        proxy->current_back_buffer = input.backbuffer;
        sdk_owner_proxy = proxy.Get();
        adapter::proxies[0].records[0].target = static_cast<uint8_t*>((*reinterpret_cast<void***>(proxy.Get()))[8]);
        const xefg::abi::Init init{.application_swapchain = proxy.Get()};
        Check(Hooks::Init(handle, gpu.queue.Get(), &init) == 0, "adaptive Service SDK owner Init");
        ComPtr<IDXGISwapChain3> observed_proxy;
        Check(Hooks::GetSwapchain(handle, IID_PPV_ARGS(&observed_proxy)) == 0 && observed_proxy.Get() == proxy.Get()
            && Hooks::Enable(handle, 1) == 0, "adaptive Service SDK owner GetSwapchain and Enable");
        if (input.color_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) {
          Check(SUCCEEDED(adapter::ProxyHooks<0>::Color(proxy.Get(), input.color_space)),
              "adaptive Service SDK owner SetColorSpace");
        }
      }
      input.epoch = adapter::state.contexts.at(handle)->epoch;
      Check(xefg::ServiceContextCurrent(input.context, input.epoch), "adaptive Service input names a live SDK owner epoch");
      const auto id = ++present_id;
      const auto tag = [&](int32_t type, ID3D12Resource* resource, D3D12_RESOURCE_STATES state,
                           uint32_t width, uint32_t height) {
        const xefg::abi::Resource data{.type = type, .validity = UNTIL_NEXT_PRESENT,
            .base = {0, 0}, .size = {width, height}, .resource = resource, .state = state};
        Check(Hooks::Resource(handle, gpu.list.Get(), id, &data) == 0, "adaptive Service SDK resource tag");
      };
      tag(BACKBUFFER, input.backbuffer, input.backbuffer_state, input.color_width, input.color_height);
      tag(DEPTH, input.depth, input.depth_state, input.guide_width, input.guide_height);
      tag(MOTION, input.motion, input.motion_state, input.guide_width, input.guide_height);
      if (input.hudless != nullptr) {
        tag(HUDLESS, input.hudless, input.hudless_state, input.color_width, input.color_height);
      }
      const xefg::abi::Constants constants{.jitter_x = input.jitter_x, .jitter_y = input.jitter_y,
          .motion_scale_x = input.motion_scale_x, .motion_scale_y = input.motion_scale_y,
          .reset = static_cast<uint32_t>(input.reset), .frame_time_ms = input.frame_time_ms};
      Check(Hooks::Constants(handle, id, &constants) == 0 && Hooks::PresentId(handle, id) == 0,
            "adaptive Service SDK constants and application ID");
      const auto before_source = native::SourceSuccessfulEvaluations();
      const auto before_creates = native::nr_features_created;
      observing_context = input.context;
      active_pass_masks = {};
      failed_pass_masks = {};
      reset_pass_masks = {};
      const auto before_list_calls = list_calls.size();
      auto* const proxy = sdk_owners.proxies.at(input.context).Get();
      auto present = adapter::BeginPresent(proxy, 0);
      const auto sdk_result = FakePresent(proxy, 0, 0);
      adapter::EndPresent(&present, sdk_result);
      Check(present.service_eligible && present.completed && present.input.backbuffer == input.backbuffer
                && present.input.hudless == input.hudless && present.input.epoch == input.epoch
                && present.input.depth == input.depth && present.input.motion == input.motion
                && present.input.color_width == input.color_width && present.input.color_height == input.color_height,
            "adaptive Service runs within the matching SDK call and output epoch");
      input.application_frame = present.input.application_frame;
      const auto result = present.service_result;
      service_submission = present.service_submission;
      if (std::string_view(service_submission.reason) == "model_preparation_submitted") {
        Check(result == fg::Result::PREPARED && service_submission.signaled && service_submission.recording.first != 0
            && native::nr_features_created > before_creates,
            "a model-preparation submission has an actual successful Create on the current Service frame");
        ++model_preparation_receipts;
      }
      for (size_t index = before_list_calls; index < list_calls.size(); ++index) {
        const auto& call = list_calls[index];
        Check(call.identity != 0 && (call.identity & (uint64_t{1} << 63)) == 0,
              "the lifecycle observer requires a COM object identity, not a pointer fallback");
        bool closed_twice = false;
        if (!call.reset) {
          for (size_t previous = index; previous > 0; --previous) {
            const auto& prior = list_calls[previous - 1];
            // Destroyed SDK pools can recycle addresses; compare live COM object identities.
            if (prior.identity != call.identity) continue;
            closed_twice = !prior.reset && SUCCEEDED(prior.result);
            break;
          }
        }
        if (FAILED(call.result) || closed_twice) {
          for (size_t trace = before_list_calls; trace < list_calls.size(); ++trace) {
            const auto& event = list_calls[trace];
            std::cerr << "ADAPTIVE_LIST frame=" << input.application_frame
                << " method=" << (event.reset ? "Reset" : "Close") << " list=" << event.list
                << " identity=" << event.identity
                << " hresult=0x" << std::hex << static_cast<uint32_t>(event.result) << std::dec << '\n';
          }
          Check(false, "Service closes each recording once, after its successful Reset");
        }
      }
      uint64_t successful_active_roles = 0;
      uint32_t partial_roles = 0;
      for (size_t role = 0; role < active_pass_masks.size(); ++role) {
        if (active_pass_masks[role] == 0 || failed_pass_masks[role] != 0) continue;
        ++successful_active_roles;
        if (active_pass_masks[role] != (1u << native::stack_passes.load()) - 1u) {
          partial_roles |= 1u << role;
          ++partial_role_recordings;
        }
      }
      // SourceSuccessfulEvaluations counts active role invocations, including
      // a partially matured stack. It is not a complete application-frame count.
      if (native::SourceSuccessfulEvaluations() != before_source + successful_active_roles) {
        std::cerr << "ADAPTIVE_SOURCE frame=" << input.application_frame << " result=" << static_cast<int>(result)
            << " actual_delta=" << native::SourceSuccessfulEvaluations() - before_source
            << " expected_active_roles=" << successful_active_roles
            << " active_masks=" << active_pass_masks[0] << ',' << active_pass_masks[1]
            << " failed_masks=" << failed_pass_masks[0] << ',' << failed_pass_masks[1] << '\n';
      }
      Check(native::SourceSuccessfulEvaluations() == before_source + successful_active_roles,
          "source successes count independently observed successful active roles and exclude all preparation calls");
      gpu.Submit();
      native::DrainRetiredResources(true);
      auto& stream = native::fg_service::streams.at({false, input.context});
      std::cout << "ADAPTIVE_SERVICE frame=" << input.application_frame << " result=" << static_cast<int>(result)
          << " calls=" << model_calls << " failed=" << (stream.adaptive_session && stream.adaptive_session->failed)
          << " source_successes=" << native::SourceSuccessfulEvaluations() << " preparation_calls=" << preparation_calls
          << " active_role_invocations=" << successful_active_roles
          << " active_pass_masks=" << active_pass_masks[0] << ',' << active_pass_masks[1]
          << " partial_roles=" << partial_roles
          << " reason=" << (stream.adaptive_session ? addon::adaptive_resolution::ReasonText(stream.adaptive_session->status.reason) : "Off")
          << '\n';
      return result;
    };
    {
      auto hdr_color = texture(DXGI_FORMAT_R16G16B16A16_FLOAT, present_state);
      gpu.Submit();
      input.context = 0xADAF4;
      input.backbuffer = hdr_color.Get();
      input.color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
      native::transfer_strength = native::color_strength = 0.f;
      native::pass_transfer_strength[0] = native::pass_color_strength[0] = 0.f;
      const auto before_creates = native::nr_features_created;
      const auto before_evaluates = model_calls;
      Check(service() == fg::Result::PENDING && native::nr_features_created == before_creates
          && model_calls == before_evaluates && service_submission.signaled && service_submission.recording.first != 0
          && std::string_view(service_submission.reason) == "private_work_submitted_without_color",
          "the actual zero-strength HDR copy can submit privately without a Create, Evaluate, or model-preparation receipt");
      retire_owners();
      native::DrainRetiredResources(true);
      native::ReleaseCodecPipeline();
      native::transfer_strength = native::color_strength = 1.f;
      native::pass_transfer_strength[0] = native::pass_color_strength[0] = 1.f;
      input.backbuffer = color.Get();
      input.color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    }
    {
      real_create_pipeline = reinterpret_cast<CreatePipelineFn>((*reinterpret_cast<void***>(gpu.device.Get()))[11]);
      Check(DetourTransactionBegin() == NO_ERROR && DetourUpdateThread(GetCurrentThread()) == NO_ERROR
          && DetourAttach(reinterpret_cast<PVOID*>(&real_create_pipeline), reinterpret_cast<PVOID>(ObserveCreatePipeline)) == NO_ERROR
          && DetourTransactionCommit() == NO_ERROR, "cold Service PSO observer attach");
      auto cold_hudless = texture(DXGI_FORMAT_R8G8B8A8_UNORM);
      gpu.Submit();
      input.context = 0xADAF5;
      input.hudless = cold_hudless.Get();
      input.hudless_state = NATIVE_INPUT_STATE;
      native::nr_adaptive_enabled = true;
      const auto models_before = next_handle;
      const auto evaluates_before = model_calls;
      const auto worksets_before = native::worksets_created;
      // A rejected runtime must be distinguished from CPU pipeline pending,
      // and must be checked before using the global codec/device cache.
      auto* runtime_device = std::exchange(native::direct_device, nullptr);
      native::direct_runtime_failed = true;
      Check(service() == fg::Result::NOT_SERVED && pipeline_calls == 0,
          "runtime unavailability returns its original failure before any PSO creation");
      native::direct_device = runtime_device;
      native::direct_runtime_failed = false;
      fail_next_pipeline = true;
      Check(service() == fg::Result::FAILED && pipeline_calls == 1,
          "a genuine PSO failure returns FAILED through the actual XeFG call");
      const auto& failed_pipeline = native::fg_service::streams.at({false, input.context});
      Check(failed_pipeline.submitted == 0 && failed_pipeline.adaptive_session->failed
                && next_handle == models_before && model_calls == evaluates_before,
            "a failed pipeline creates no submission or model and retains its failure state");
      retire_owners();
      native::ReleaseCodecPipeline();
      pipeline_calls = 0;
      for (uint32_t source = 0; source < 10; ++source) {
        const auto before = pipeline_calls;
        Check(service() == fg::Result::PENDING && pipeline_calls == before + 1,
            "one dual-color two-Pass application source creates one actual PSO and reports PENDING");
        const auto& cold = native::fg_service::streams.at({false, input.context});
        Check(cold.submitted == 0 && next_handle == models_before && model_calls == evaluates_before
            && native::worksets_created == worksets_before && !cold.adaptive_session->prepared
            && cold.adaptive_model_roles == 0 && cold.adaptive_required_roles == 0
            && cold.last_model_frame[0] == 0 && cold.last_model_frame[1] == 0,
            "CPU pending never publishes model preparation, role completion, scratch or selected-tier readiness");
        for (const auto& role : cold.roles) {
          Check(!native::features.contains(role.Handle()), "CPU pending has no feature or tier completion receipt");
        }
        std::cout << "ADAPTIVE_PIPELINE_SERVICE source=" << source + 1 << " actual_PSO=" << pipeline_calls - before
            << " roles=2 Passes=2 models=0 evaluates=0 selected_worksets=0 ready=0\n";
      }
      auto primary = gpu.CreateTextureTransfer(color.Get());
      auto auxiliary = gpu.CreateTextureTransfer(cold_hudless.Get());
      for (const auto& [surface, readback] : {std::pair{color.Get(), &primary}, std::pair{cold_hudless.Get(), &auxiliary}}) {
        const auto state = surface_state(surface);
        gpu.Transition(surface, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(surface, *readback);
        gpu.Transition(surface, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
      }
      gpu.Submit();
      for (const auto* readback : {&primary, &auxiliary}) {
        const auto pixels = gpu.ReadTexture(*readback);
        Check(std::all_of(pixels.begin(), pixels.end(), [](uint8_t value) { return value == 0; }),
            "CPU-only pending leaves both actual game color surfaces unchanged");
      }
      for (uint32_t source = 0; source < 32; ++source) service();
      Check(native::fg_service::streams.at({false, input.context}).adaptive_session->prepared
          && model_calls > evaluates_before && pipeline_calls == 10,
          "both roles and Passes reach full ready with cache hits after the final cold PSO source");
      {
        auto ui = texture(DXGI_FORMAT_R8G8B8A8_UNORM);
        gpu.Submit();
        native::fg_service::Stream coupled{.device = gpu.device.Get(), .queue = gpu.queue.Get()};
        native::fg_service::Slot coupled_slot;
        auto coupled_input = input;
        coupled_input.ui = ui.Get();
        addon::bridge::OwnedParameters composition;
        composition.Set(NVSDK_NGX_DLSSG_Parameter_UI, ui.Get());
        native::PresentTarget target;
        bool output_ready = false;
        std::array<native::NrRecording, 2> recordings;
        fail_next_pipeline = true;
        Check(native::fg_service::Record(&coupled, &coupled_slot, gpu.list.Get(), coupled_input, target,
                  &output_ready, &recordings, &composition, false) == fg::Result::PREPARED
            && !output_ready && coupled.adaptive_session->failed && coupled.color_pipeline == nullptr
            && pipeline_calls == 11 && native::codec_pipeline.preparation_failed,
            "coupled-color PSO failure latches its real stream after all generic pipelines are ready");
        // The already healthy Service is a different real Session. It can
        // clear the shared API latch without granting the failed stream a retry.
        service();
        Check(!native::codec_pipeline.preparation_failed && pipeline_calls == 11,
            "another healthy Session can use the complete generic cache without creating a PSO");
        const auto calls = model_calls;
        const auto models = next_handle;
        const auto scratch = native::worksets_created;
        for (uint32_t returned_source = 0; returned_source < 2; ++returned_source) {
          ++coupled_input.application_frame;
          Check(native::fg_service::Record(&coupled, &coupled_slot, gpu.list.Get(), coupled_input, target,
                    &output_ready, &recordings, &composition, false) == fg::Result::PREPARED
              && !output_ready && coupled_slot.pipeline_pending && coupled.adaptive_session->failed
              && coupled.color_pipeline == nullptr && pipeline_calls == 11
              && model_calls == calls && next_handle == models && native::worksets_created == scratch,
              "returning failed coupled source cannot retry its missing PSO through the generic healthy-upper exception");
          for (const auto& recording : recordings) {
            Check(!recording.prepared && !recording.model_invoked && !recording.model_recorded
                && !recording.output_ready && !recording.group_complete && recording.model_evaluate_mask == 0
                && recording.model_pass_mask == 0, "failed coupled preparation keeps every model/output field empty");
          }
        }
      }
      Check(DetourTransactionBegin() == NO_ERROR && DetourUpdateThread(GetCurrentThread()) == NO_ERROR
          && DetourDetach(reinterpret_cast<PVOID*>(&real_create_pipeline), reinterpret_cast<PVOID>(ObserveCreatePipeline)) == NO_ERROR
          && DetourTransactionCommit() == NO_ERROR, "cold Service PSO observer detach");
      native::nr_adaptive_enabled = false;
      retire_owners();
      gpu.Submit();
      native::DrainRetiredResources(true);
      native::ReleaseCodecPipeline();
      gpu.Write(color.Get(), 0);
      gpu.Submit();
      input.context = 0xADAF6;
      input.application_frame = 0;
      input.hudless = nullptr;
    }
    for (uint32_t frame = 0; frame < 8; ++frame) service();
    Check(service() == fg::Result::SUBMITTED && model_preparation_receipts != 0,
        "manual two-Pass single Backbuffer matures after an actual Create submission");
    const auto* occupied_owner = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xADAF7});
    Check(native::EnsureWorkset(gpu.device.Get(), occupied_owner, color.Get(), 16, 16, 16, 16,
        DXGI_FORMAT_R8G8B8A8_UNORM, 0, 1.f, 0, false) != nullptr,
        "an unrelated stream can temporarily occupy one real workset");
    const auto before_occupied_features = native::nr_features_created;
    const auto before_occupied_worksets = native::worksets_created;
    native::nr_adaptive_enabled.store(true);
    service();
    auto& stream = native::fg_service::streams.at({false, input.context});
    auto cache = native::features.at(stream.roles[0].Handle()).adaptive_cache;
    Check(cache != nullptr && cache->count == 4 && cache->budget_blocked
        && stream.adaptive_session->status.reason == addon::adaptive_resolution::Reason::BUDGET
        && native::nr_features_created == before_occupied_features
        && native::worksets_created == before_occupied_worksets,
        "capacity pressure pauses the selected session before allocating an incomplete collection");
    native::RetireWorkset({occupied_owner, color.Get()});
    native::DrainRetiredResources(true);
    service();
    Check(native::nr_features_created == before_occupied_features && cache->budget_blocked,
        "free capacity alone cannot retry a budget-denied session every source frame");
    native::nr_adaptive_target_fps.store(61.f);
    service();
    Check(native::nr_features_created == before_occupied_features && cache->budget_blocked,
        "editing target FPS preserves the budget pause");
    native::nr_adaptive_enabled.store(false);
    service();
    native::nr_adaptive_enabled.store(true);
    native::nr_adaptive_target_fps.store(60.f);

    for (uint32_t frame = 0; frame < 16; ++frame) service();
    Check(stream.adaptive_session != nullptr && !stream.adaptive_session->failed,
        "turning adaptive On after manual two-Pass does not pause a healthy service");
    Check(masked_calls == model_calls && masked_calls != 0,
        "both Passes and standby first-evaluates use the actual GPU mask path");
    Check(preparation_calls != 0 && model_calls > native::SourceSuccessfulEvaluations() * 2,
        "additional standby model calls really execute while source successes remain active-frame only");
    cache = native::features.at(stream.roles[0].Handle()).adaptive_cache;
    native::PollAdaptiveCache(cache.get());
    for (size_t tier = 0; tier < cache->count; ++tier) {
      Check(cache->tiers[tier].ready,
          "every tier matures through complete two-Pass recording and actual WARP submission");
    }
    Check(stream.adaptive_session->status.applied[0].width == 16
        && stream.adaptive_session->status.applied[1].width == 16,
        "the active two-Pass Service still reports both full working sizes after preparation");
    native::nr_adaptive_enabled.store(false);
    Check(service() == fg::Result::SUBMITTED && stream.adaptive_session->status.applied[0].width == 16,
        "adaptive Off returns the same Service stream to its saved manual upper size");
    native::nr_adaptive_enabled.store(true);
    for (uint32_t frame = 0; frame < 16; ++frame) service();
    cache = native::features.at(stream.roles[0].Handle()).adaptive_cache;
    native::PollAdaptiveCache(cache.get());
    Check(!cache->failed && !stream.adaptive_session->failed
        && std::all_of(cache->tiers.begin(), cache->tiers.begin() + cache->count,
            [](const auto& tier) { return tier.ready; }),
        "Off then On rebuilds and completes the same stream's standby tiers");
    auto& standby = cache->tiers[1];
    Check(standby.state.control_mask_stream != nullptr,
        "standby tier has its own ordered ControlMask producer");
    standby.output_completions.clear();
    standby.ready = false;
    Check(addon::control_mask_execution::BeginRecording(standby.state.control_mask_stream, gpu.list.Get()),
        "standby preparation can be deferred by an earlier unsubmitted producer");
    service();
    Check(!stream.adaptive_session->failed && !cache->failed,
        "standby admission rejection after a successful active frame never latches NR failure");
    for (uint32_t frame = 0; frame < 8; ++frame) service();
    native::PollAdaptiveCache(cache.get());
    Check(standby.ready, "standby preparation resumes after its earlier producer submits");
    auto mask_stream = native::features.at(stream.roles[0].Handle()).control_mask_stream;
    Check(mask_stream != nullptr, "the mocked 310.9.16 contract enables the real ControlMask producer");
    Check(addon::control_mask_execution::BeginRecording(mask_stream, gpu.list.Get()),
        "a previous application recording can retain the History ordering turn before submission");
    const auto before_deferred = model_calls;
    service();
    Check(model_calls == before_deferred && !stream.adaptive_session->failed,
        "a temporary unsubmitted ControlMask producer neither invokes NR nor latches an execution failure");
    for (uint32_t frame = 0; frame < 16; ++frame) service();
    Check(service() == fg::Result::SUBMITTED && !stream.adaptive_session->failed,
        "the service resumes after the pending producer is submitted");
    auto failure_cache = native::features.at(stream.roles[0].Handle()).adaptive_cache;
    Check(failure_cache != nullptr && failure_cache->count > 1,
        "active-stream recovery exposes the current standby cache for failure injection");
    auto& failure_standby = failure_cache->tiers[(failure_cache->active + 1) % failure_cache->count];
    failure_standby.output_completions.clear();
    failure_standby.ready = false;
    const auto before_failure = model_calls;
    fail_call = model_calls + 3;  // Both active Passes succeed, then standby P1 fails.
    service();
    Check(model_calls == before_failure + 3 && stream.adaptive_session->failed && failure_cache->failed,
        "an actual standby Evaluate failure after both active Passes pauses the adaptive session");
    Check(preparation_failures == 1 && active_failures == 0,
        "the failed standby API call remains classified as a real preparation failure");
    fail_call = 0;
    const auto before_recreate = native::configuration_generation.load();
    const auto before_rebuild = native::nr_features_created;
    native::RecreateFeatures();
    Check(native::configuration_generation.load() == before_recreate + 1
        && native::features.at(stream.roles[0].Handle()).adaptive_cache == nullptr,
        "the production clear-failure action retires the failed adaptive cache");
    for (uint32_t frame = 0; frame < 24; ++frame) service();
    auto recovered_cache = native::features.at(stream.roles[0].Handle()).adaptive_cache;
    native::PollAdaptiveCache(recovered_cache.get());
    Check(service() == fg::Result::SUBMITTED && recovered_cache != failure_cache
        && !stream.adaptive_session->failed && !recovered_cache->failed
        && native::nr_features_created > before_rebuild
        && stream.adaptive_session->status.applied[0].width == 16
        && std::all_of(recovered_cache->tiers.begin(), recovered_cache->tiers.begin() + recovered_cache->count,
            [](const auto& tier) { return tier.ready; }),
        "explicit clear-failure rebuilds real Features and successfully resumes the existing Service");
    native::direct_api.create = ObserveCreateModel;
    for (const auto failure : {1u, 2u}) {
      native::nr_adaptive_selected_levels = 3;
      fail_preparation_create = failure;
      const auto failures_before = preparation_create_failures;
      for (uint32_t frame = 0; frame < 16 && fail_preparation_create != 0; ++frame) service();
      auto& source = native::features.at(stream.roles[0].Handle());
      auto failed_cache = source.adaptive_cache;
      Check(fail_preparation_create == 0 && preparation_create_failures == failures_before + 1
          && failed_cache->standby_retired && !stream.adaptive_session->prepared
          && (failure == 1 ? failed_cache->budget_blocked : failed_cache->failed)
          && native::AdaptiveFallbackReady(source, *failed_cache, 0),
          "a real two-Pass Service Create throw/return failure pauses the entire collection and retains only a GPU-ready upper");
      const auto models_after_failure = next_handle;
      for (uint32_t frame = 0; frame < 8; ++frame) service();
      Check(next_handle == models_after_failure && preparation_create_failures == failures_before + 1
          && !stream.adaptive_session->prepared,
          "subsequent Service frames neither retry failed Create nor falsely complete the selected collection");
      native::nr_adaptive_selected_levels = 0;
      native::RecreateFeatures();
      for (uint32_t frame = 0; frame < 32; ++frame) service();
      Check(stream.adaptive_session->prepared && !stream.adaptive_session->failed
          && service() == fg::Result::SUBMITTED,
          "explicit Service recovery waits for its own retirements and restores complete two-Pass output");
    }
    native::direct_api.create = CreateModel;
    retire_owners();
    gpu.Submit();
    native::DrainRetiredResources(true);
    auto hudless = texture(DXGI_FORMAT_R8G8B8A8_UNORM);
    gpu.Submit();
    input.context = 0xADAF8;
    input.application_frame = 0;
    input.hudless = hudless.Get();
    input.hudless_state = NATIVE_INPUT_STATE;
    const auto before_partial_roles = partial_role_recordings;
    for (uint32_t frame = 0; frame < 24; ++frame) service();
    auto& dual = native::fg_service::streams.at({false, input.context});
    auto primary = native::features.at(dual.roles[0].Handle()).adaptive_cache;
    auto auxiliary = native::features.at(dual.roles[1].Handle()).adaptive_cache;
    Check(primary != nullptr && auxiliary != nullptr && primary->count == 2 && auxiliary->count == 2
        && primary->tiers[1].ready && auxiliary->tiers[1].ready,
        "two real color roles retain two GPU-ready coarse tiers within the original four-workset budget");
    Check(partial_role_recordings > before_partial_roles,
        "dual-color cold maturation observes partial Pass masks without treating them as a complete color group");
    const auto role_models = native::nr_features_created;
    const auto role_worksets = native::worksets_created;
    const auto confirmed_generation = dual.adaptive_session->applied_generation;
    const auto confirmed_at = dual.adaptive_session->applied_ns;
    Check(confirmed_generation == dual.adaptive_session->status.generation && confirmed_at != 0,
        "the complete dual-color upper has a final delivery receipt before the interruptions");
    const auto retains_confirmation = [&] {
      return dual.adaptive_session->applied_generation == confirmed_generation
          && dual.adaptive_session->applied_ns == confirmed_at;
    };
    auto paused_primary_readback = gpu.CreateTextureTransfer(color.Get());
    auto paused_auxiliary_readback = gpu.CreateTextureTransfer(hudless.Get());
    const auto seed_paused_colors = [&] {
      for (auto* surface : {color.Get(), hudless.Get()}) {
        if (surface != color.Get()) {
          gpu.Transition(surface, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        }
        gpu.Write(surface, 0x7f);
        if (surface != color.Get()) {
          gpu.Transition(surface, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        }
      }
      gpu.Submit();
    };
    const auto check_paused_colors = [&] {
      for (const auto& [surface, readback] : {std::pair{color.Get(), &paused_primary_readback},
               std::pair{hudless.Get(), &paused_auxiliary_readback}}) {
        const auto state = surface_state(surface);
        gpu.Transition(surface, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(surface, *readback);
        gpu.Transition(surface, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
      }
      gpu.Submit();
      for (const auto* readback : {&paused_primary_readback, &paused_auxiliary_readback}) {
        const auto pixels = gpu.ReadTexture(*readback);
        Check(std::all_of(pixels.begin(), pixels.end(), [](uint8_t value) { return value == 0x7f; }),
            "an unavailable role never writes a retained old NR color back to either game surface");
      }
    };
    seed_paused_colors();
    input.hudless = nullptr;
    const auto before_missing_calls = model_calls;
    const auto before_missing_submissions = dual.submitted;
    const auto missing = service();
    Check(missing == fg::Result::PENDING && dual.submitted == before_missing_submissions
        && dual.adaptive_role_unavailable && !dual.adaptive_session->prepared
        && dual.adaptive_session->status.reason == addon::adaptive_resolution::Reason::UNSUPPORTED
        && !dual.adaptive_session->failed && model_calls == before_missing_calls
        && native::features.at(dual.roles[0].Handle()).adaptive_cache == primary
        && native::features.at(dual.roles[1].Handle()).adaptive_cache == auxiliary
        && native::nr_features_created == role_models && native::worksets_created == role_worksets,
        "a temporarily absent role closes the ready gate and reports input unavailability while retaining compatible allocations");
    check_paused_colors();
    input.hudless = hudless.Get();
    const auto short_resume_ns = native::SteadyNowNs();
    Check(service() == fg::Result::SUBMITTED && dual.adaptive_session->prepared
        && !dual.adaptive_role_unavailable && reset_pass_masks[0] == 3 && reset_pass_masks[1] == 3
        && dual.adaptive_session->status.ready_levels == 2
        && dual.adaptive_session->stable_after_ns >= short_resume_ns && dual.adaptive_session->gpu_count == 0
        && retains_confirmation()
        && native::nr_features_created == role_models && native::worksets_created == role_worksets,
        "both retained colors and both Passes resume with Reset and fresh comparison without reapplying the same confirmed tier");
    Check(service() == fg::Result::SUBMITTED && retains_confirmation(),
        "a subsequent healthy frame preserves the tier's first confirmed timestamp");

    seed_paused_colors();
    input.hudless = nullptr;
    Check(service() == fg::Result::PENDING, "a second role interruption begins a retained pause");
    const auto paused_stable_ns = dual.adaptive_session->stable_after_ns;
    const auto paused_submissions = dual.submitted;
    const auto paused_calls = model_calls;
    const auto paused_preparation_calls = preparation_calls;
    const auto paused_source_successes = native::SourceSuccessfulEvaluations();
    for (uint32_t frame = 0; frame <= native::kContractDebounceFrames * 8; ++frame) {
      Check(service() == fg::Result::PENDING && dual.submitted == paused_submissions && dual.adaptive_role_unavailable
          && !dual.adaptive_session->prepared && !dual.adaptive_session->failed && !dual.adaptive_session->trial
          && dual.adaptive_session->status.reason == addon::adaptive_resolution::Reason::UNSUPPORTED
          && dual.adaptive_session->status.ready_levels == 0
          && dual.adaptive_session->stable_after_ns == paused_stable_ns
          && model_calls == paused_calls && preparation_calls == paused_preparation_calls
          && native::SourceSuccessfulEvaluations() == paused_source_successes
          && native::features.at(dual.roles[0].Handle()).adaptive_cache == primary
          && native::features.at(dual.roles[1].Handle()).adaptive_cache == auxiliary
          && native::nr_features_created == role_models && native::worksets_created == role_worksets,
          "persistent missing input stays unavailable beyond 240 frames without execution, preparation, allocation, or warmup refresh");
    }
    check_paused_colors();
    input.hudless = hudless.Get();
    const auto long_resume_ns = native::SteadyNowNs();
    Check(service() == fg::Result::SUBMITTED && dual.adaptive_session->prepared
        && !dual.adaptive_role_unavailable && !dual.adaptive_session->failed
        && reset_pass_masks[0] == 3 && reset_pass_masks[1] == 3
        && dual.adaptive_session->status.ready_levels == 2
        && dual.adaptive_session->stable_after_ns >= long_resume_ns && dual.adaptive_session->gpu_count == 0
        && retains_confirmation()
        && native::nr_features_created == role_models && native::worksets_created == role_worksets,
        "a long missing-input pause resumes both complete color/Pass groups with Reset and retained allocations");
    Check(service() == fg::Result::SUBMITTED && retains_confirmation(),
        "continuous healthy output after a long pause preserves the tier's first confirmed timestamp");

    const auto dual_models = native::nr_features_created;
    const auto dual_worksets = native::worksets_created;
    for (const auto* setting : {&native::kSetPassStructure[0], &native::kSetPassSkin[0], &native::kSetPassFollow[0]}) {
      addon::gpu_comparison::Identity before, resources_before, after, resources_after;
      native::comparison_ui::CaptureSettings(&before);
      native::comparison_ui::CaptureAdaptiveSettings(&resources_before);
      const auto saved = setting->Get();
      setting->Store(saved == 0.f ? 1.f : 0.f);
      native::comparison_ui::CaptureSettings(&after);
      native::comparison_ui::CaptureAdaptiveSettings(&resources_after);
      Check(before.settings_hash != after.settings_hash && resources_before.settings_hash == resources_after.settings_hash,
          "per-Pass steering aliases and model-steering inheritance remain in measurements but preserve allocation identity");
      setting->Store(saved);
    }
    ComPtr<ID3D12CommandAllocator> held_allocator;
    ComPtr<ID3D12GraphicsCommandList> held_list;
    Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
        IID_PPV_ARGS(&held_allocator))), "dual-color held allocator");
    Check(SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
        held_allocator.Get(), nullptr, IID_PPV_ARGS(&held_list))), "dual-color held list");
    Check(native::InstallCommandListStateHooks(held_list.Get()), "dual-color held-list hooks");
    const auto held_model = auxiliary->tiers[1].state.slots[0].handle;
    addon::submission::TrackUse(held_list.Get(), held_model);
    native::kSetAdaptiveMinScale.Store(.5f);
    service();
    Check(!dual.adaptive_session->prepared && !dual.adaptive_session->trial
        && primary->active == 0 && auxiliary->active == 0,
        "a missing selected endpoint closes the whole-group gate before automatic switching");
    for (uint32_t frame = 0; frame < 20; ++frame) service();
    Check(primary->tiers[1].ready && auxiliary->tiers[1].ready && dual.adaptive_session->prepared
        && dual.adaptive_session->status.ready_levels == 2
        && primary->ladder.sizes[1] == dual.adaptive_session->minimum
        && auxiliary->ladder.sizes[1] == dual.adaptive_session->minimum
        && primary->active == 0 && auxiliary->active == 0
        && native::nr_features_created == dual_models + 4 && native::worksets_created == dual_worksets + 2
        && !addon::submission::ResourceReleasable(held_model),
        "new independent complete-size roles become ready while exact lifetime proof retains an unrelated retired old model");
    dual.adaptive_session->Request(1, native::SteadyNowNs());
    Check(service() == fg::Result::SUBMITTED && primary->active == 1 && auxiliary->active == 1
        && dual.adaptive_session->status.applied[0].width == 8 && dual.adaptive_session->status.applied[1].width == 8
        && native::nr_features_created == dual_models + 4,
        "both colors and both Passes switch to the already resident endpoint as one application frame");
    Check(SUCCEEDED(held_list->Close()) && SUCCEEDED(held_allocator->Reset())
        && SUCCEEDED(held_list->Reset(held_allocator.Get(), nullptr)),
        "the fixture ends the old auxiliary lifetime without lending its receipt to the replacement");
    native::kSetAdaptiveMinScale.Store(.8f);
    service();
    Check(primary->active == 0 && auxiliary->active == 0
        && dual.adaptive_session->status.requested == dual.adaptive_session->status.upper
        && dual.adaptive_session->status.applied[0].width == 8
        && dual.adaptive_session->applied_generation != dual.adaptive_session->status.generation
        && !dual.adaptive_session->failed,
        "a new minimum renders the legal upper while the newly selected collection prepares");
    for (uint32_t frame = 0; frame < 20 && dual.adaptive_session->applied_generation != dual.adaptive_session->status.generation; ++frame) {
      service();
    }
    Check(dual.adaptive_session->prepared && dual.adaptive_session->applied_generation == dual.adaptive_session->status.generation
        && dual.adaptive_session->status.applied == dual.adaptive_session->status.upper,
        "the eligible upper confirms after preparation and complete dual-color delivery");

    native::kSetPassPreset[0].Store(1.f);
    native::ApplySettingEffect(native::kSetPassPreset[0].effect);
    Check(native::features.at(dual.roles[0].Handle()).adaptive_cache == nullptr
        && native::features.at(dual.roles[1].Handle()).adaptive_cache == nullptr,
        "a changed Create model contract retires both color-role caches");
    for (uint32_t frame = 0; frame < 20; ++frame) service();
    Check(native::nr_features_created > dual_models + 4 && !dual.adaptive_session->failed
        && native::features.at(dual.roles[0].Handle()).adaptive_cache != primary
        && native::features.at(dual.roles[1].Handle()).adaptive_cache != auxiliary,
        "both colors rebuild clean model contracts after the explicit model-selection change");
    const auto previous_primary = native::features.at(dual.roles[0].Handle()).adaptive_cache;
    input.hudless = nullptr;
    Check(service() == fg::Result::PENDING && dual.adaptive_role_unavailable
        && dual.adaptive_session->status.reason == addon::adaptive_resolution::Reason::UNSUPPORTED,
        "a real contract transition starts while the old required role is unavailable");
    const auto previous_epoch = input.epoch;
    const auto epoch_owner = reinterpret_cast<void*>(input.context);
    Check(Hooks::Enable(epoch_owner, 0) == 0 && Hooks::Enable(epoch_owner, 1) == 0,
        "public SDK Disable/Enable replaces the unavailable old Service epoch");
    input.epoch = adapter::state.contexts.at(epoch_owner)->epoch;
    Check(input.epoch != previous_epoch, "the replacement epoch comes from the production SDK lifecycle");
    for (uint32_t frame = 0; frame < 24; ++frame) service();
    auto& epoch_stream = native::fg_service::streams.at({false, input.context});
    Check(!epoch_stream.adaptive_role_unavailable && epoch_stream.epoch == input.epoch
        && epoch_stream.adaptive_session != nullptr && epoch_stream.adaptive_session->prepared
        && epoch_stream.adaptive_required_roles == 1 && !epoch_stream.adaptive_session->failed
        && native::features.at(epoch_stream.roles[0].Handle()).adaptive_cache != previous_primary,
        "a real epoch change retires the unavailable old contract and prepares the new single-role group");
    const auto epoch_primary = native::features.at(epoch_stream.roles[0].Handle()).adaptive_cache;
    input.color_width = input.color_height = 8;
    for (uint32_t frame = 0; frame < 24; ++frame) service();
    auto& changed = native::fg_service::streams.at({false, input.context});
    Check(changed.adaptive_session != nullptr && changed.adaptive_session->prepared
        && changed.adaptive_required_roles == 1
        && !changed.adaptive_role_unavailable
        && native::features.at(changed.roles[0].Handle()).adaptive_cache != epoch_primary
        && !changed.adaptive_session->failed,
        "a real same-epoch color geometry change prepares its new contract instead of waiting for an obsolete role");

    retire_owners();
    gpu.Submit();
    native::DrainRetiredResources(true);
    native::nr_adaptive_selected_levels.store(5);
    native::nr_adaptive_min_scale.store(.33f);
    native::kSetPassPreset[0].Store(2.f);
    input.context = 0xADAFA;
    input.application_frame = 0;
    input.color_width = input.color_height = 16;
    input.hudless = hudless.Get();
    const auto before_many_models = native::nr_features_created;
    const auto before_many_worksets = native::worksets_created;
    for (uint32_t preparation = 0; preparation < 80; ++preparation) {
      service();
      auto& preparing = native::fg_service::streams.at({false, input.context});
      if (preparing.adaptive_session != nullptr && preparing.adaptive_session->prepared) break;
      for (auto& role : preparing.roles) {
        if (const auto feature = native::features.find(role.Handle()); feature != native::features.end()
            && feature->second.adaptive_cache != nullptr) {
          Check(feature->second.adaptive_cache->active == 0 && !preparing.adaptive_session->trial,
              "neither color requests an unready member of the complete five-level group");
        }
      }
    }
    auto& many = native::fg_service::streams.at({false, input.context});
    Check(many.adaptive_session->prepared && native::adaptive_resident_worksets == 10
        && native::EffectiveAdaptiveWorksetLimit() == 14 && native::max_worksets.load() == 4
        && native::AdaptiveResidentWorksetCount(many.adaptive_session) == 10
        && native::nr_features_created == before_many_models + 20
        && native::worksets_created == before_many_worksets + 10,
        "five complete-size levels reserve both real color worksets and both independent model Passes per role");
    auto primary_readback = gpu.CreateTextureTransfer(color.Get());
    auto auxiliary_readback = gpu.CreateTextureTransfer(hudless.Get());
    const auto many_models = native::nr_features_created;
    const auto many_worksets = native::worksets_created;
    for (size_t level = 0; level < many.adaptive_session->ladder.count; ++level) {
      for (auto* surface : {color.Get(), hudless.Get()}) {
        if (surface != color.Get()) {
          gpu.Transition(surface, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        }
        gpu.Write(surface, 0x7f);
        if (surface != color.Get()) {
          gpu.Transition(surface, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        }
      }
      gpu.Submit();
      many.adaptive_session->Request(level, native::SteadyNowNs());
      Check(service() == fg::Result::SUBMITTED && many.fence->GetCompletedValue() != UINT64_MAX
          && many.fence->GetCompletedValue() >= many.submitted && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
          "every five-level color pair finishes its actual WARP submission with a healthy Fence");
      for (auto& role : many.roles) {
        const auto& feature = native::features.at(role.Handle());
        Check(feature.adaptive_cache->active == level
            && feature.input_width == many.adaptive_session->ladder.sizes[level][0].width
            && feature.slots[1].create_input_width == many.adaptive_session->ladder.sizes[level][1].width,
            "both roles use the selected first- and second-Pass working dimensions");
      }
      gpu.Transition(color.Get(), present_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(color.Get(), primary_readback);
      gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, present_state);
      gpu.Transition(hudless.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(hudless.Get(), auxiliary_readback);
      gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      gpu.Submit();
      for (const auto* readback : {&primary_readback, &auxiliary_readback}) {
        const auto pixels = gpu.ReadTexture(*readback);
        bool changed = false;
        for (size_t pixel = 0; pixel < pixels.size(); pixel += 4) {
          changed |= pixels[pixel] != 0x7f || pixels[pixel + 1] != 0x7f || pixels[pixel + 2] != 0x7f;
        }
        Check(changed, "each role writes actual GPU model output back at every selected level");
      }
    }
    Check(native::nr_features_created == many_models && native::worksets_created == many_worksets,
        "five-level paired steady switches require no new Feature or working surfaces");
    native::nr_adaptive_selected_levels.store(0);
    Check(service() == fg::Result::SUBMITTED && many.adaptive_session->prepared
        && many.adaptive_session->ladder.count == 2 && !many.adaptive_session->failed
        && many.adaptive_session->preparation_reason != addon::adaptive_resolution::Reason::BUDGET
        && native::AdaptiveResidentWorksetCount(many.adaptive_session) == 4
        && native::EffectiveAdaptiveWorksetLimit() == 4
        && native::nr_features_created == many_models && native::worksets_created == many_worksets,
        "five-to-Default reconciles both role selections before budget adjudication and reuses the retained endpoints");
    input.hudless = nullptr;
    Check(service() == fg::Result::PENDING && many.adaptive_role_unavailable,
        "the selected collection is paused for missing input before Off");
    native::nr_adaptive_enabled.store(false);
    Check(service() == fg::Result::SUBMITTED && !many.adaptive_role_unavailable
        && native::adaptive_resident_session.expired()
        && native::adaptive_resident_worksets == 0
        && native::features.at(many.roles[0].Handle()).adaptive_cache == nullptr
        && native::features.at(many.roles[1].Handle()).adaptive_cache == nullptr,
        "Off releases both selected-role reservations after the larger collection");
    std::cout << "ADAPTIVE_SELECTED evidence=WARP+MOCK levels=5 roles=2 Passes=2 Features=20 selected_worksets=10 ordinary_limit=4 steady_allocations=0 native_NGX=not_run\n";

    {
      native::fg_service::Slot* last_slot = nullptr;
      for (auto& candidate : many.slots) {
        if (candidate.list != nullptr && candidate.fence_value == many.submitted) {
          last_slot = &candidate;
        }
      }
      Check(last_slot != nullptr && last_slot->color[0] != nullptr
          && many.fence->GetCompletedValue() != UINT64_MAX && many.fence->GetCompletedValue() >= many.submitted,
          "the final real Service slot completed on its healthy private Fence");
      Check(native::TeardownProof() == addon::submission::RecordedWork::kComplete,
            "the submitted private Service recording is already closed and GPU complete before Off");

      // A separate host recording really reads the service color on the GPU.
      // Its owner keeps replay eligibility after the completion Fence.
      auto* retained_color = last_slot->color[0];
      auto* retained_root = native::codec_pipeline.root_signature;
      auto readback = gpu.CreateTextureTransfer(retained_color);
      addon::submission::TrackUse(gpu.list.Get(), retained_color);
      addon::submission::TrackUse(gpu.list.Get(), retained_root);
      gpu.Transition(retained_color, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(retained_color, readback);
      gpu.Transition(retained_color, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      const auto host_recording = addon::submission::ObserveRecording(gpu.list.Get());
      Check(SUCCEEDED(gpu.list->Close()), "external replayable host recording close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1, lists);
      gpu.submission_pending = true;
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "external host completion signal");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "external host completion event");
      const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait = (SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED);
      CloseHandle(event);
      Check(wait == WAIT_OBJECT_0 && gpu.fence->GetCompletedValue() != UINT64_MAX
          && gpu.fence->GetCompletedValue() >= gpu.serial && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
          "external host GPU read finishes without closing its replayable generation");
      gpu.submission_pending = false;
      Check(host_recording->submitted.load() && !host_recording->closed.load(),
          "the external recording is independently submitted and replayable");

      native::hook_point = native::kHookUpscaled;
      native::enabled = false;
      native::disable_release_mode = 1;
      native::workset_free_policy = 0;
      native::disabled_resources_released = false;
      native::shutdown_quiesce_latched = false;
      native::ServiceDisabledNr();
      Check(!host_recording->closed.load()
          && native::fg_service::streams.empty() && !native::disabled_resources_released.load()
          && native::TeardownProof() == addon::submission::RecordedWork::kReplayable
          && native::codec_pipeline.root_signature == retained_root
          && !addon::submission::ResourceReleasable(retained_color),
          "Off retires only the addon-owned XeFG pool while the external recording still blocks full release");
      native::DrainRetiredResources(true);
      native::ServiceDisabledNr();
      Check(!native::disabled_resources_released.load() && !native::present_retired.empty()
          && !host_recording->closed.load(),
          "remaining Present retirement cannot be mistaken for the never-engaged empty shortcut");
      Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
          "only the host's legitimate Reset ends its external recording");
      addon::submission::OnCommandListReset(gpu.list.Get());
      addon::submission::PruneCompletedGenerations();
      native::ServiceDisabledNr();
      Check(host_recording->closed.load() && native::disabled_resources_released.load()
          && native::worksets.empty() && native::retired_final_resources.empty()
          && native::retired_nr_features.empty() && native::present_retired.empty()
          && native::active_features.load() == 0 && native::codec_pipeline.root_signature == nullptr,
          "Off releases the completed resource set only after every external recording is closed");

      // The old pool is destroyed. New COM objects may reuse its addresses;
      // live-object Close/Reset checks start again at this lifetime boundary.
      list_calls.clear();
      native::enabled = true;
      native::hook_point = native::kHookPresent;
      native::ServiceDisabledNr();
      Check(!native::disabled_resources_released.load(), "re-enable re-arms normal resource creation");
      bool resumed = false;
      for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 8 && !resumed; ++frame) {
        resumed = service() == fg::Result::SUBMITTED;
      }
      Check(resumed, "the real Service can create fresh models and submit again after complete Off retirement");
      native::enabled = false;
      native::ServiceDisabledNr();
      Check(native::disabled_resources_released.load() && native::fg_service::streams.empty()
          && native::present_retired.empty(), "a subsequent Off also completes without another Service or Resize");
      std::cout << "ADAPTIVE_OFF evidence=WARP+MOCK private_replay_closed=1 external_replay_retained=1 released=1 reenabled=1\n";
    }
    list_calls.clear();
    native::enabled = true;
    native::ServiceDisabledNr();
    native::nr_adaptive_limited_residency = true;
    native::nr_adaptive_enabled = true;
    native::nr_adaptive_selected_levels = 5;
    input.context = 0xADAFB;
    input.application_frame = 0;
    input.color_width = input.color_height = 16;
    input.hudless = hudless.Get();
    const auto before_limited_models = native::nr_features_created;
    for (uint32_t source = 0; source < 32; ++source) {
      service();
      const auto& preparing = native::fg_service::streams.at({false, input.context});
      if (preparing.adaptive_session != nullptr && preparing.adaptive_session->TargetReady()) break;
    }
    auto& limited = native::fg_service::streams.at({false, input.context});
    auto limited_primary = native::features.at(limited.roles[0].Handle()).adaptive_cache;
    auto limited_auxiliary = native::features.at(limited.roles[1].Handle()).adaptive_cache;
    Check(limited.adaptive_session->TargetReady() && !limited.adaptive_session->prepared
        && limited.adaptive_session->ladder.count == 5 && limited_primary->count == 5 && limited_auxiliary->count == 5
        && limited_primary->active == 0 && limited_auxiliary->active == 0
        && native::nr_features_created == before_limited_models + 4
        && native::AdaptiveResidentWorksetCount(limited.adaptive_session) == 2,
        "limited paired Service initially prepares only the two-Pass upper for both colors while retaining five logical levels");
    before_limited_commit = limited.adaptive_session->status.applied;
    limited.adaptive_session->Request(3, native::SteadyNowNs());
    verify_limited_commit = true;
    service();
    Check(!limited.adaptive_session->TargetReady() && limited_primary->active == 0 && limited_auxiliary->active == 0
        && limited.adaptive_session->status.applied == before_limited_commit,
        "a cold two-Pass color pair keeps both actual active tiers until the whole requested group is ready");
    for (uint32_t source = 0; source < 32 && limited_primary->active != 3; ++source) service();
    verify_limited_commit = false;
    Check(limited_primary->active == 3 && limited_auxiliary->active == 3 && limited.adaptive_session->TargetReady()
        && limited.adaptive_session->status.applied == limited.adaptive_session->ladder.sizes[3]
        && limited.adaptive_session->applied_generation == limited.adaptive_session->status.generation
        && !limited.adaptive_session->prepared
        && native::nr_features_created == before_limited_models + 8,
        "only complete successful output for both colors commits a cold target and starts its measurement warmup");
    limited.adaptive_session->Request(2, native::SteadyNowNs());
    service();
    limited.adaptive_session->Request(0, native::SteadyNowNs());
    for (uint32_t source = 0; source < 16; ++source) service();
    Check(limited_primary->active == 0 && limited_auxiliary->active == 0 && limited.adaptive_session->TargetReady()
        && limited.adaptive_session->status.applied == limited.adaptive_session->status.upper
        && !limited.adaptive_session->failed && !limited_primary->standby_retired && !limited_auxiliary->standby_retired,
        "reversing a pending request preserves the upper pair and treats unused candidates as ordinary retirement");
    const auto after_limited_reverse = native::nr_features_created;
    for (uint32_t source = 0; source < 4; ++source) service();
    Check(native::nr_features_created == after_limited_reverse
        && !native::AdaptiveSessionRetirementPending(limited.adaptive_session)
        && native::AdaptiveResidentWorksetCount(limited.adaptive_session) == 2,
        "canceled candidates finish exact retirement without background rebuilding the remaining logical levels");
    native::nr_adaptive_enabled = false;
    service();
    Check(limited.adaptive_session->status.applied == limited.adaptive_session->status.upper
        && native::features.at(limited.roles[0].Handle()).adaptive_cache == nullptr
        && native::features.at(limited.roles[1].Handle()).adaptive_cache == nullptr,
        "limited paired Adaptive Off retains the actual manual upper behavior");
    native::nr_adaptive_limited_residency = false;
    native::nr_adaptive_selected_levels = 0;
    model_parameter_observer = {};
    retire_owners();
    gpu.Submit();
    native::DrainRetiredResources(true);
    Check(DetourTransactionBegin() == NO_ERROR && DetourUpdateThread(GetCurrentThread()) == NO_ERROR,
        "adaptive service lifecycle observer detach transaction");
    Check(DetourDetach(reinterpret_cast<PVOID*>(&real_close), reinterpret_cast<PVOID>(ObserveClose)) == NO_ERROR
        && DetourDetach(reinterpret_cast<PVOID*>(&real_reset), reinterpret_cast<PVOID>(ObserveReset)) == NO_ERROR,
        "adaptive service lifecycle observer detach");
    Check(DetourTransactionCommit() == NO_ERROR, "adaptive service lifecycle observer detach commit");
    if (info != nullptr) {
      for (UINT64 index = 0; index < info->GetNumStoredMessages(); ++index) {
        SIZE_T bytes = 0;
        info->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(index, message, &bytes)), "adaptive service debug message");
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
          std::cerr << "ADAPTIVE_DEBUG message_id=" << message->ID << " severity=" << message->Severity
              << " description=" << message->pDescription << '\n';
        }
        Check(message->Severity > D3D12_MESSAGE_SEVERITY_ERROR, message->pDescription);
      }
    }
    std::cout << "PASS adaptive single/dual-color two-Pass Service evidence=WARP+MOCK frames=" << input.application_frame
        << " source_successes=" << native::SourceSuccessfulEvaluations() << " model_calls=" << model_calls
        << " preparation_calls=" << preparation_calls << " preparation_failures=" << preparation_failures << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "adaptive-fg-service: " << error.what() << '\n';
    return 1;
  }
}
}  // namespace adaptive_fg_service_cases
