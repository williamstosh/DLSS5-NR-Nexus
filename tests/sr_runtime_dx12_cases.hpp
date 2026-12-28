/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <DirectXPackedVector.h>
#include <nvsdk_ngx_helpers.h>
#if defined(NR_NEXUS_TEST_FFX_SR)
#include <ffx_api/ffx_api_types.h>
#endif

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "d3d12_test_gpu.hpp"
#include "sr_runtime_dx12_driver.hpp"
#include "video_runtime_cases.hpp"
#include "../bridge_params.hpp"

namespace sr_runtime_dx12_cases {

inline NVSDK_NGX_Result NVSDK_CONV RejectEvaluation(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*,
                                                   const NVSDK_NGX_Parameter*, PFN_NVSDK_NGX_ProgressCallback) {
  return NVSDK_NGX_Result_Fail;
}

// Preserve the real SDK command recording. Only the result observed by the
// dispatcher is replaced, after NGX has accepted its private output.
struct PrivateEvaluation {
  static inline thread_local PrivateEvaluation* active = nullptr;
  native::DirectEvaluateFn original = nullptr;
  bool reject = false;
  unsigned calls = 0;
  int reset = -1;
  Microsoft::WRL::ComPtr<ID3D12Resource> target;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion;
  NVSDK_NGX_Result sdk = NVSDK_NGX_Result_Fail;

  static NVSDK_NGX_Result NVSDK_CONV Evaluate(
      ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* params,
      PFN_NVSDK_NGX_ProgressCallback progress) {
    auto& call = *active;
    ++call.calls;
    call.target = native::GetD3D12Resource(params, NVSDK_NGX_Parameter_Output);
    call.motion = native::GetD3D12Resource(params, NVSDK_NGX_Parameter_MotionVectors);
    call.reset = native::GetInt(params, NVSDK_NGX_Parameter_Reset, -1);
    call.sdk = call.original(list, handle, params, progress);
    if (call.reject && NVSDK_NGX_SUCCEED(call.sdk)) return RejectEvaluation(list, handle, params, progress);
    return call.sdk;
  }
};

// The caller's Core is still live, but the detours are gone. Invoke the
// production policy exactly once around each SDK callback, with no feature,
// game-owned map, or persistent setting involved.
inline void ProbeNativeDefault(const NVSDK_NGX_Parameter* game, uint32_t width, uint32_t height) {
  namespace sr = renodx::addons::dlss5::sr;
  struct Restore {
    bool enabled = sr::enabled.exchange(true);
    bool unified = sr::unified_ratio.exchange(true);
    uint32_t ratio = sr::global_ratio.exchange(0);
    uint32_t requested = sr::requested_mode.exchange(0);
    sr::GameMode profile = sr::profile_mode.load();
    std::array<sr::QueryStatus, sr::GAME_MODE_COUNT> modes{};
    sr::QueryStatus latest = sr::SizeQuerySnapshot(sr::Source::NATIVE, &modes);
    ~Restore() {
      sr::profile_mode = profile;
      sr::requested_mode = requested;
      sr::global_ratio = ratio;
      sr::unified_ratio = unified;
      sr::enabled = enabled;
      auto& history = sr::resolution::queries[static_cast<unsigned>(sr::Source::NATIVE)];
      const std::unique_lock lock(history.mutex);
      history.latest = latest;
      history.modes = modes;
    }
  } restore;
  const auto sample = [&](sr::GameMode profile, bool performance) {
    const auto log = [&]() -> std::ostream& {
      return std::cout << "SR NGX default profile=" << (profile == sr::GameMode::BALANCED ? "Balanced" : "Quality")
                       << " game=" << (performance ? "Performance" : "missing") << " output=" << width << 'x' << height;
    };
    NVSDK_NGX_Parameter* map = nullptr;
    const auto allocated = NVSDK_NGX_D3D12_GetCapabilityParameters(&map);
    if (NVSDK_NGX_FAILED(allocated) || !map || map == game) {
      log() << " status=no_fresh_map result=" << static_cast<uint32_t>(allocated) << '\n';
      return;
    }
    const auto release = [&](NVSDK_NGX_Parameter* owned) {
      const auto result = NVSDK_NGX_D3D12_DestroyParameters(owned);
      if (NVSDK_NGX_FAILED(result)) log() << " status=release_failed result=" << static_cast<uint32_t>(result) << '\n';
    };
    const std::unique_ptr<NVSDK_NGX_Parameter, decltype(release)> owner(map, release);
    const auto callback = reinterpret_cast<PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback>(
        sr::native_resolution::Callback(map));
    if (!callback) {
      log() << " status=no_callback\n";
      return;
    }
    // The high-level helper always writes PerfQualityValue. Check both public
    // spellings before supplying the remaining normal helper inputs.
    int named = -1, encoded = -1;
    const auto a = map->Get(NVSDK_NGX_Parameter_PerfQualityValue, &named);
    const auto b = map->Get(NVSDK_NGX_EParameter_PerfQualityValue, &encoded);
    uint32_t initial_width = 0;
    const auto blank = map->Get(NVSDK_NGX_Parameter_Width, &initial_width);
    const auto missing = [blank](NVSDK_NGX_Result status) {
      return status == NVSDK_NGX_Result_FAIL_MissingInput
          || (status == blank && (status == NVSDK_NGX_Result_Fail || status == NVSDK_NGX_Result_FAIL_InvalidParameter
                                  || status == NVSDK_NGX_Result_FAIL_UnsupportedParameter));
    };
    if (!performance && (!missing(a) || !missing(b))) {
      log() << " status=" << (NVSDK_NGX_SUCCEED(a) || NVSDK_NGX_SUCCEED(b) ? "predefined" : "indeterminate")
            << " named=" << named << " encoded=" << encoded << " get=" << static_cast<uint32_t>(a)
            << ',' << static_cast<uint32_t>(b) << " blank=" << static_cast<uint32_t>(blank) << '\n';
      return;
    }
    map->Set(NVSDK_NGX_Parameter_Width, width);
    map->Set(NVSDK_NGX_Parameter_Height, height);
    map->Set(NVSDK_NGX_Parameter_RTXValue, 0);
    if (performance) map->Set(NVSDK_NGX_Parameter_PerfQualityValue, int(NVSDK_NGX_PerfQuality_Value_MaxPerf));
    int input = -1;
    const auto key = map->Get(NVSDK_NGX_Parameter_PerfQualityValue, &input);
    const bool confirmed = performance
        ? NVSDK_NGX_SUCCEED(key) && input == NVSDK_NGX_PerfQuality_Value_MaxPerf
        : missing(key) && missing(map->Get(NVSDK_NGX_EParameter_PerfQualityValue, &encoded));
    uint32_t w = 0, h = 0;
    if (!confirmed || NVSDK_NGX_FAILED(map->Get(NVSDK_NGX_Parameter_Width, &w)) || w != width
        || NVSDK_NGX_FAILED(map->Get(NVSDK_NGX_Parameter_Height, &h)) || h != height) {
      log() << " status=input_unconfirmed\n";
      return;
    }
    sr::profile_mode = profile;
    const auto prior = sr::SizeQuerySnapshot(sr::Source::NATIVE).size_queries;
    sr::RenderExtent original{}, returned{}, minimum{}, maximum{};
    int sdk_mode = -1;
    unsigned calls = 0;
    const auto result = sr::native_resolution::GetOptimalSettings(map, [&](NVSDK_NGX_Parameter* parameters) {
      ++calls;
      parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &sdk_mode);
      const auto sdk = callback(parameters);
      if (NVSDK_NGX_SUCCEED(sdk)) {
        parameters->Get(NVSDK_NGX_Parameter_OutWidth, &original.width);
        parameters->Get(NVSDK_NGX_Parameter_OutHeight, &original.height);
        parameters->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, &minimum.width);
        parameters->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, &minimum.height);
        parameters->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, &maximum.width);
        parameters->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, &maximum.height);
      }
      return sdk;
    });
    int after = -1;
    const bool clean = performance ? NVSDK_NGX_SUCCEED(map->Get(NVSDK_NGX_Parameter_PerfQualityValue, &after))
                                        && after == input
        : map->Get(NVSDK_NGX_Parameter_PerfQualityValue, &after) == a
          && map->Get(NVSDK_NGX_EParameter_PerfQualityValue, &after) == b;
    if (NVSDK_NGX_FAILED(result)) {
      log() << " status=sdk_rejected result=" << static_cast<uint32_t>(result)
            << " calls=" << calls << " sdk_mode=" << sdk_mode << " map_clean=" << clean << '\n';
      return;
    }
    map->Get(NVSDK_NGX_Parameter_OutWidth, &returned.width);
    map->Get(NVSDK_NGX_Parameter_OutHeight, &returned.height);
    int final_mode = -1;
    if (NVSDK_NGX_FAILED(map->Get(NVSDK_NGX_Parameter_PerfQualityValue, &final_mode))) {
      map->Get(NVSDK_NGX_EParameter_PerfQualityValue, &final_mode);
    }
    const auto receipt = sr::SizeQuerySnapshot(sr::Source::NATIVE);
    const bool valid = original.width && original.height && returned.width && returned.height;
    const bool recorded = valid && calls == 1 && receipt.size_queries == prior + 1
        && receipt.original == original && receipt.returned == returned;
    log() << " status=" << (!valid ? "incomplete" : returned == original ? "unchanged" : "changed")
          << " result=" << static_cast<uint32_t>(result) << " original=" << original.width << 'x' << original.height
          << " range=" << minimum.width << 'x' << minimum.height << '-' << maximum.width << 'x' << maximum.height
          << " returned=" << returned.width << 'x' << returned.height << " final_mode=" << final_mode
          << " calls=" << calls << " sdk_mode=" << sdk_mode << " map_clean=" << clean << " recorded=" << recorded
          << " profile_used=" << (recorded && clean && receipt.native_default && receipt.size_profile == profile
                                  && sdk_mode == static_cast<int>(profile) && returned == original)
          << '\n';
  };
  for (const auto profile : {sr::GameMode::BALANCED, sr::GameMode::QUALITY}) {
    sample(profile, false);
    sample(profile, true);
  }
}

inline const char* ImageSource(HMODULE image, const std::filesystem::path& directory) {
  namespace sr = renodx::addons::dlss5::sr;
  if (!image) return "unknown";
  std::wstring buffer(32768, L'\0');
  const auto length = GetModuleFileNameW(image, buffer.data(), static_cast<DWORD>(buffer.size()));
  if (!length || length >= buffer.size()) return "unknown";
  const auto file = std::filesystem::path(buffer.substr(0, length)).lexically_normal();
  const auto same = [](const std::filesystem::path& left, const std::filesystem::path& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
  };
  // Classify the actual load path, not the target of a shared test hard link.
  if (same(file, sr::PreferredRuntimePath(directory))) return "private";
  if (same(file, directory / L"nvngx_dlss.dll")) return "game";
  const auto size = GetEnvironmentVariableW(L"ProgramData", buffer.data(), static_cast<DWORD>(buffer.size()));
  if (size && size < buffer.size()) {
    const auto versions = std::filesystem::path(buffer.substr(0, size)) / L"NVIDIA/NGX/models/dlss/versions";
    const auto files = file.parent_path();
    if (same(files.filename(), L"files") && same(files.parent_path().parent_path(), versions.lexically_normal())
        && same(file.extension(), L".bin")) return "driver";
  }
  return "unknown";
}

inline void ReportProxyImage(const std::filesystem::path& directory, const renodx::addons::dlss5::sr::Status& status,
                             const renodx::addons::dlss5::native_dlaa::ContextDx12& dlaa) {
  namespace addon = renodx::addons::dlss5;
  namespace sr = addon::sr;
  using d3d12_test::Check;
  const auto* devices = sr::internal::registry.devices;
  Check(devices && devices->streams.size() == 1 && devices->streams.front().binding == status.token,
        "identify the active translated SR feature at readback");
  const auto* translated = devices->streams.front().dlss;
  auto* runtime = dlaa.runtime;
  Check(translated && translated->runtime == runtime && runtime && translated->feature && dlaa.feature
            && translated->feature != dlaa.feature, "two distinct features share the same live SR provider");

  // Allocated feature maps need not expose the public callbacks. Keep a
  // capability-only observation distinct from a callback on either feature.
  std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> image(nullptr, &FreeLibrary);
  bool conflict = false;
  const auto observe = [&](const void* address, sr::RuntimeEvidence evidence) noexcept {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, static_cast<LPCWSTR>(address), &module)) {
      return sr::RuntimeIdentity{};
    }
    const auto value = sr::internal::RuntimeFromAddress(address, evidence);
    if (value && !image) {
      image.reset(module);
    } else {
      if (value && image.get() != module) conflict = true;
      FreeLibrary(module);
    }
    return value;
  };
  sr::RuntimeIdentity sr_map, dlaa_map, session;
  {
    const addon::DirectCallScope direct;
    sr_map = sr::internal::RuntimeFromParameters(translated->parameters, {}, observe);
    dlaa_map = sr::internal::RuntimeFromParameters(dlaa.parameters, {}, observe);
    NVSDK_NGX_Parameter* capability = nullptr;
    const auto result = runtime->api.capabilities(&capability);
    if (NVSDK_NGX_SUCCEED(result)) session = sr::internal::RuntimeFromParameters(capability, {}, observe);
    if (capability) Check(NVSDK_NGX_SUCCEED(runtime->api.destroy_parameters(capability)), "release SR capability map");
  }
  auto version = sr::MergeRuntime(status.runtime, runtime->runtime_identity);
  for (const auto& value : {sr_map, dlaa_map, session}) version = sr::MergeRuntime(version, value);
  conflict |= version.evidence == sr::RuntimeEvidence::AMBIGUOUS;
  std::cout << "SR proxy_image session=" << (runtime->initialized_here ? "owned" : "borrowed")
            << " source=" << (conflict ? "unknown" : ImageSource(image.get(), directory)) << " version=";
  if (version && !conflict) {
    std::cout << version.major << '.' << version.minor << '.' << version.patch;
    if (version.evidence != sr::RuntimeEvidence::NGX_LOG) std::cout << '.' << version.revision;
  } else {
    std::cout << "unknown";
  }
  std::cout << " sr_callback=" << static_cast<bool>(sr_map) << " dlaa_callback=" << static_cast<bool>(dlaa_map)
            << " capability_callback=" << static_cast<bool>(session) << " conflict=" << conflict << " guides=MOCK\n";
}

inline void CheckRetirementAndStartup(ID3D12Device* device) {
  namespace addon = renodx::addons::dlss5;
  namespace dlss = addon::native_dlaa;
  namespace sr = addon::sr;
  using d3d12_test::Check;
  static unsigned releases, maps, starts;
  releases = maps = starts = 0;
  auto api = dlss::ApiDx12::Sdk();
  api.initialize = +[](const char*, NVSDK_NGX_EngineType, const char*, const wchar_t*, ID3D12Device*,
                       const NVSDK_NGX_FeatureCommonInfo*, NVSDK_NGX_Version) {
    ++starts;
    return NVSDK_NGX_Result_Fail;
  };
  for (const bool translated : {true, false}) {
    dlss::RuntimeDx12* opened = nullptr;
    const auto status = dlss::RuntimeDx12::Create(api, {
        .device = device, .application_data = L".", .ownership = dlss::SessionOwnership::INITIALIZE_OWNED_DEVICE,
        .may_initialize = +[] { return false; }, .initialize_if_missing = translated ? &api : nullptr}, &opened);
    Check(!opened && starts == 0 && status.result == (translated ? dlss::Result::BUSY : dlss::Result::UNSUPPORTED),
          "a Core appearing before Init can be resolved again only by a translated source");
  }

  static addon::bridge::OwnedParameters capabilities;
  auto shared = api;
  shared.capabilities = +[](NVSDK_NGX_Parameter** out) {
    *out = &capabilities;
    return NVSDK_NGX_Result_Success;
  };
  shared.destroy_parameters = +[](NVSDK_NGX_Parameter* params) {
    Check(params == &capabilities, "release only the borrowed Core's returned parameter map");
    capabilities.Reset();
    return NVSDK_NGX_Result_Success;
  };
  for (const bool video_only : {true, false}) {
    capabilities.Set("VSR.Available", 1);
    if (!video_only) {
      capabilities.Set(NVSDK_NGX_Parameter_SuperSampling_Available, 1);
      capabilities.Set("VSR.FeatureInitResult", static_cast<int>(NVSDK_NGX_Result_FAIL_FeatureNotSupported));
    }
    dlss::RuntimeDx12* runtime = nullptr;
    std::optional<dlss::Status> video;
    const auto sr_status = dlss::RuntimeDx12::Create(shared, {.device = device, .video_status = &video}, &runtime);
    Check(runtime && !runtime->initialized_here && runtime->video_available == video_only && video
              && sr_status.result == (video_only ? dlss::Result::UNSUPPORTED : dlss::Result::READY)
              && video->result == (video_only ? dlss::Result::READY : dlss::Result::UNSUPPORTED)
              && (video_only || video->sdk == NVSDK_NGX_Result_FAIL_FeatureNotSupported),
          "one available feature retains the shared Core without exposing the unavailable one");
    Check(dlss::RuntimeDx12::Destroy(&runtime).result == dlss::Result::READY && !runtime && starts == 0,
          "both kinds of borrowed sessions retire without initializing the Core");
  }

  api.release = +[](NVSDK_NGX_Handle*) { ++releases; return NVSDK_NGX_Result_Fail; };
  api.destroy_parameters = +[](NVSDK_NGX_Parameter*) { ++maps; return NVSDK_NGX_Result_Fail; };
  dlss::RuntimeDx12 owner{.api = api};
  sr::internal::RegistryDx12 registry;
  registry.devices = new sr::internal::DevicesDx12;
  for (unsigned generation = 1; generation <= 2; ++generation) {
    // Model a new Core handle at the old address after a failed release.
    addon::bridge::OwnedParameters parameters;
    auto* context = new dlss::ContextDx12{.runtime = &owner, .parameters = &parameters,
        .feature = reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0x901})};
    ++owner.outputs;
    auto& streams = registry.devices->streams;
    streams.emplace_back(sr::internal::StreamDx12{.source = sr::Source::FFX, .context = generation,
                                                  .dlss = context, .retired = true});
    if (generation == 1) {
      context->pending_created = true;
      context->pending = 1;
      registry.Collect(false);
      Check(streams.size() == 1 && releases == 0 && maps == 0, "unresolved work is still retained");
      Check(context->Discard(1).result == dlss::Result::RELEASE_FAILED
                && context->feature == nullptr && !context->pending_created && context->pending == 0,
            "discard reports a failed call and clears the consumed handle");
    }
    registry.Collect(false);
    registry.Collect(false);
    Check(streams.empty() && releases == generation && maps == generation && owner.outputs == 0,
          "a failed release consumes each SDK object exactly once");
  }
  registry.Collect(true);
  Check(registry.devices == nullptr, "a terminal SDK error does not prevent device retirement");
  std::cout << "SR ownership evidence=MOCK unexpected_inits=" << starts << " releases=" << releases
            << " parameter_maps=" << maps << '\n';
}

inline int Run(const char* project_id_path, const wchar_t* ffx_path = nullptr, const wchar_t* xess_path = nullptr,
               const wchar_t* host_path = nullptr) {
  namespace addon = renodx::addons::dlss5;
  namespace sr = addon::sr;
  namespace dlss = addon::native_dlaa;
  namespace backend = addon::temporal_backend;
  namespace client = backend::client;
  using d3d12_test::Check;
  using d3d12_test::Gpu;
  using Microsoft::WRL::ComPtr;
  try {
    native::addon_module = GetModuleHandleW(nullptr);
    reshade::internal::get_reshade_module_handle(native::addon_module);
    Check(renodx::utils::directx::Initialize(), "initialize DirectX test host");
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    const bool proxy = host_path != nullptr && *host_path;
    auto create_device = &D3D12CreateDevice;
    if (proxy) {
      SetEnvironmentVariableW(L"RESHADE_DISABLE_LOADING_CHECK", L"1");
      SetEnvironmentVariableW(L"RESHADE_DISABLE_INPUT_HOOK", L"1");
      SetEnvironmentVariableW(L"RESHADE_DISABLE_NETWORK_HOOK", L"1");
      SetEnvironmentVariableW(L"RESHADE_DISABLE_GRAPHICS_HOOK", nullptr);
      Check(LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr, "system D3D12");
      const auto host = LoadLibraryExW(host_path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
      Check(host != nullptr, "load full ReShade test host");
      create_device = reinterpret_cast<decltype(create_device)>(GetProcAddress(host, "D3D12CreateDevice"));
      Check(create_device != nullptr, "ReShade D3D12CreateDevice export");
    }
    Gpu gpu(true, 960, 540, create_device);
    auto* native_device = gpu.device.Get();
    auto* native_queue = gpu.queue.Get();
    auto* native_list = gpu.list.Get();
    Check(renodx::utils::directx::NativeFromReShadeProxy(&native_device) == proxy
              && renodx::utils::directx::NativeFromReShadeProxy(&native_queue) == proxy
              && renodx::utils::directx::NativeFromReShadeProxy(&native_list) == proxy,
          "real native and proxy device, queue and recording faces");
    const auto* identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    CheckRetirementAndStartup(native_device);
    ComPtr<ID3D12InfoQueue> messages;
    gpu.device.As(&messages);
    std::cout << "SR D3D12 debug_layer=" << (debug != nullptr) << " info_queue=" << (messages != nullptr) << '\n';
    const auto submit = [&] {
      gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK, nullptr, +[] {
        const addon::RuntimeLock lock(native::runtime_mutex);
        native::PruneCompletedSubmissionUses();
      });
      Check(gpu.fence->GetCompletedValue() >= gpu.serial && gpu.fence->GetCompletedValue() != UINT64_MAX
                && SUCCEEDED(gpu.device->GetDeviceRemovedReason()), "healthy SR queue and GPU completion");
      sr::CollectDx12();
    };
    if (proxy) {
      // Present can install the native shadow before the game's first
      // inline NGX call arrives on a proxy list, without a translated SR.
      Check(native::InstallQueueCompletionHooks(gpu.queue.Get())
                && native::InstallCommandListStateHooks(native_list) && !native::cmd_hooks_on_reshade_proxy.load(),
            "install the native shadow first");
      submit();
      const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
      ComPtr<ID3D12DescriptorHeap> wrapped;
      Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&wrapped))), "game descriptor heap");
      auto* native_heap = wrapped.Get();
      Check(renodx::utils::directx::NativeFromReShadeProxy(&native_heap) && native_heap != wrapped.Get(),
            "the full host wraps this shader-visible heap");
      gpu.list->SetDescriptorHeaps(1, wrapped.GetAddressOf());
      {
        Check(sr::SourceScope::current == nullptr, "an ordinary inline call has no translated source");
        native::ComputeStateEnvelope state(gpu.list.Get());
        state.StopCapture();
        Check(state.command_list == native_list && state.CanInject() && state.captured->heap_count == 1
                  && state.captured->heaps[0] == native_heap,
              "capture and replay use the native list and its actual heap");
        const native::InjectedCommandScope injection;
        state.MarkInjectionCommandsRecorded();
        native_list->SetDescriptorHeaps(0, &native_heap);
      }
      submit();
      std::cout << "SR native_shadow proxy_list=1 native_heap=1 source_scope=0 fence=" << gpu.serial << '\n';
      // The fixture is single-threaded here, before starting the SDK.
      // Remove this installation so the reverse case starts on the proxy.
      native::UnhookCommandListStateHooks();
      native::UnhookNativeCmdReset();
      Check(!native::cmd_hooks_installed, "retire the isolated native shadow");
    }
    std::ifstream project_id_file(project_id_path);
    std::string project_id;
    Check(std::getline(project_id_file, project_id) && project_id.size() == 36, "read isolated NGX project ID");
    const auto directory = native::AddonDirectory();
    const sr::RuntimePaths paths(directory);
    const NVSDK_NGX_FeatureCommonInfo common{.PathListInfo = paths.Info(), .LoggingInfo = LOGGING_INFO};
    const auto start_caller = [&] {
      Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_Init_with_ProjectID(
                project_id.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM, "Nexus-SR-fixture", directory.c_str(),
                gpu.device.Get(), &common)), "initialize caller-owned public NGX Core");
    };
    std::shared_ptr<dlss::SessionDx12> first_session;
    if (proxy) {
      first_session = dlss::SessionDx12::ForDevice(identity);
      Check(first_session && first_session->Start({.device = native_device, .owns_device_startup = true,
                .application_data = directory, .identify_device = client::NATIVE_DEVICE_IDENTITY,
                .owned_log = &sr::ReceiveNgxLog}),
            "estimated DLAA opens the underlying game device first");
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (first_session->Read(nullptr) == nullptr && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      auto* runtime = first_session->Read(nullptr);
      Check(runtime != nullptr && runtime->initialized_here && runtime->CanRecord(native_list)
                && !runtime->CanRecord(gpu.list.Get()), "owned NGX session requires native recording");
    } else {
      start_caller();
    }
    native::enabled = false;
    native::hooks_enabled = true;
    native::d3d12_device_seen = true;
    native::hook_point = native::kHookUpscaled;
    native::stack_passes = 1;
    native::preset = 2;
    native::nr_follow_input_res = false;
    native::nr_resolution_scale = 1.f;
    native::nr_adaptive_enabled = false;
    native::look_mode = false;
    native::norm_governor = 0;
    native::control_mask_enabled = false;
    native::edit_reuse_enabled = false;
    native::dedupe_mode = addon::kDedupePerEvaluate;
    native::PreloadNrRuntime(gpu.device.Get(), false);
    Check(!native::NgxLoaderView().nr_ready && !native::NgxLoaderView().nr_failed,
          "SR-only startup does not prepare the signed NR image");
    native::InstallHooks();
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get())
              && native::InstallCommandListStateHooks(gpu.list.Get()) && native::cmd_hooks_on_reshade_proxy.load() == proxy,
          "track the application's own list interface and queue submissions");
    constexpr uint32_t WIDTH = 640, HEIGHT = 360, OUTPUT_WIDTH = 960, OUTPUT_HEIGHT = 540;
    constexpr auto FP16 = DXGI_FORMAT_R16G16B16A16_FLOAT;
    constexpr auto INPUT = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto OUTPUT = D3D12_RESOURCE_STATE_COPY_SOURCE;
    auto color = gpu.Texture(WIDTH, HEIGHT, FP16, INPUT);
    auto motion = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R16G16_FLOAT, INPUT);
    auto depth = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT, INPUT);
    ComPtr<ID3D12Resource> output;
    Check(native::CreateScratchTexture(gpu.device.Get(), OUTPUT_WIDTH, OUTPUT_HEIGHT, FP16,
              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
              OUTPUT, &output, L"SR application output"),
          "create the application's UAV output");
    using Pixel = std::array<uint16_t, 4>;
    std::vector<Pixel> pixels(WIDTH * HEIGHT);
    for (size_t i = 0; i < pixels.size(); ++i) {
      pixels[i] = (i % WIDTH < WIDTH / 2 ? Pixel{0x3c00, 0x3000, 0x3000, 0x3c00}
                                            : Pixel{0x3000, 0x3c00, 0x3000, 0x3c00});
    }
    const auto upload = [&](ID3D12Resource* target, const auto& values) {
      auto transfer = gpu.CreateTextureTransfer(target);
      gpu.UploadTexture(target, transfer, reinterpret_cast<const uint8_t*>(values.data()),
                        values.size() * sizeof(values.front()), WIDTH * sizeof(values.front()));
    };
    upload(color.Get(), pixels);
    upload(motion.Get(), std::vector<uint32_t>(WIDTH * HEIGHT));
    upload(depth.Get(), std::vector<float>(WIDTH * HEIGHT, 0.5f));
    submit();

    sr::FrameDx12 frame{
        .source = sr::Source::FFX, .context = 1, .command_list = gpu.list.Get(),
        .color = {color.Get(), INPUT}, .motion = {motion.Get(), INPUT}, .depth = {depth.Get(), INPUT},
        .output = {output.Get(), OUTPUT}, .render_width = WIDTH, .render_height = HEIGHT,
        .output_width = OUTPUT_WIDTH, .output_height = OUTPUT_HEIGHT, .jitter_x = .25f, .jitter_y = -.25f,
        .frame_time_ms = 1000.f / 60.f, .hdr = true, .auto_exposure = true};
    sr::enabled = false;
    Check(sr::DispatchDx12(frame) == sr::DispatchResult::BYPASS, "disabled conversion does not evaluate");
    sr::enabled = true;
    sr::preset = 11;
    auto invalid = frame;
    invalid.source = sr::Source::NATIVE;
    Check(sr::DispatchDx12(invalid) == sr::DispatchResult::BYPASS, "never duplicate a native DLSS call");
    invalid = frame;
    invalid.mv_scale_y = 0.f;
    Check(sr::DispatchDx12(invalid) == sr::DispatchResult::BYPASS
              && sr::Snapshot().evaluations == 0, "invalid motion bypasses before NGX");

    auto readback = gpu.CreateTextureTransfer(output.Get());
    const std::vector<uint8_t> empty(OUTPUT_WIDTH * OUTPUT_HEIGHT * sizeof(Pixel));
    const auto restore_source = [&](const std::vector<uint8_t>& contents) {
      gpu.Transition(output.Get(), OUTPUT, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.UploadTexture(output.Get(), readback, contents.data(), contents.size(), OUTPUT_WIDTH * sizeof(Pixel));
      gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, OUTPUT);
    };
    const auto record = [&](bool startup = false, int expected_quality = NVSDK_NGX_PerfQuality_Value_MaxQuality) {
      restore_source(empty);
      const auto before = sr::Snapshot();
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      auto result = sr::DispatchDx12(frame);
      while (startup && result == sr::DispatchResult::BYPASS && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        native::InstallHooks();
        result = sr::DispatchDx12(frame);
      }
      Check(result == sr::DispatchResult::SUCCESS, "real SR evaluated on the caller's command list");
      const auto observed = sr::Snapshot();
      Check(observed.active && observed.source == frame.source && observed.evaluations == before.evaluations + 1
                && observed.successes == before.successes + 1 && observed.create_preset == static_cast<int>(sr::preset.load())
                && observed.create_quality == expected_quality
                && observed.render_width == frame.render_width && observed.render_height == frame.render_height
                && observed.output_width == OUTPUT_WIDTH && observed.output_height == OUTPUT_HEIGHT,
            "one observed SR call with the shared settings and real extents");
      // This is the application's next read on the same list. The output
      // must already be back in COPY_SOURCE without any fixture-side repair.
      gpu.RecordTextureReadback(output.Get(), readback);
      return observed.token;
    };
    const auto red_minus_green = [](const auto& bytes, size_t x) {
      Pixel value{};
      std::memcpy(value.data(), bytes.data() + (OUTPUT_HEIGHT / 2 * OUTPUT_WIDTH + x) * sizeof(value), sizeof(value));
      return DirectX::PackedVector::XMConvertHalfToFloat(value[0]) - DirectX::PackedVector::XMConvertHalfToFloat(value[1]);
    };
    const auto image = [&] {
      auto bytes = gpu.ReadTexture(readback);
      Check(red_minus_green(bytes, OUTPUT_WIDTH / 4) > 0.f && red_minus_green(bytes, OUTPUT_WIDTH * 3 / 4) < 0.f,
            "game output contains the upscaled red and green halves");
      return bytes;
    };
    // Use synthetic guide values and a real queue point for their upload.
    // Exercise both production DLAA lists, the actual 1:1 NGX feature and
    // its RGB draw on the native owner queue while translated SR is live.
    const auto edit_with_dlaa = [&](bool owned, backend::MotionSourceDx12 motion_input, client::DepthBindingDx12 depth_input) {
      auto session = dlss::SessionDx12::ForDevice(identity);
      auto* runtime = session ? session->Read(nullptr) : nullptr;
      Check(runtime != nullptr && runtime->initialized_here == owned && runtime->outputs == 1
                && runtime->CanRecord(gpu.list.Get()) != owned && runtime->CanRecord(native_list) == owned,
            "one live SDK session and only its matching recording face");
      {
        const addon::ngx_serial::PresentTurn turn;
        Check(turn.owns(), "ordinary Present can inspect the live SR session");
        const addon::RuntimeLock lock(native::runtime_mutex);
        const auto owner = dlss::SessionDx12::OwnedRecordingDevice(identity);
        Check(owner.Get() == (owned ? native_device : nullptr),
              "only a successful local Core Init proves the device interface");
        Check(native::direct_device == nullptr && native::EnsureOrdinaryPresentRing(output.Get(), gpu.device.Get())
                  && native::present_ring.device == (owned ? native_device : gpu.device.Get())
                  && runtime->CanRecord(native::present_ring.slots[0].list),
              "cold ordinary NR uses a private list matching the existing Core recording device");
        Check(native::ReleasePresentRing() && session->Read(nullptr) == runtime && runtime->outputs == 1,
              "ring retirement leaves the SR session and its feature intact");
      }
      dlss::Status video_status;
      Check(session->ReadVideo(&video_status) == (runtime->video_available ? runtime : nullptr)
                && video_status.result == (runtime->video_available ? dlss::Result::READY : dlss::Result::UNSUPPORTED),
            "a real shared Core publishes VSR only when that capability is available");
      const auto before = sr::Snapshot();
      dlss::PreparedFeatureOwnerDx12 preparation;
      auto status = preparation.Start(runtime, dlss::PresentDx12::FeatureConfiguration(OUTPUT_WIDTH, OUTPUT_HEIGHT, true, false),
                                      native_queue, session);
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (status.result == dlss::Result::BUSY && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        status = preparation.Read();
      }
      Check(status.result == dlss::Result::READY && preparation.Submit(native_queue).result == dlss::Result::READY
                && preparation.CompletedFeature() != nullptr, "real DLAA preparation and submission");
      const auto* prepared = *preparation.CompletedFeature();
      Check(prepared != nullptr, "retain the prepared DLAA feature for the shared provider check");
      const bool supplied_depth = depth_input == client::DepthBindingDx12::NATIVE;
      if (supplied_depth) {
        std::vector<float> pattern(WIDTH * HEIGHT);
        for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = (i % WIDTH < WIDTH / 2) ? .25f : .75f;
        upload(depth.Get(), pattern);
      }
      for (auto* resource : {motion.Get(), depth.Get()}) {
        gpu.Transition(resource, INPUT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      }
      submit();
      client::GuideSubmission lane;
      lane.device = native_device;
      lane.queue = native_queue;
      Check(SUCCEEDED(native_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&lane.fence)))
                && SUCCEEDED(native_queue->Signal(lane.fence.Get(), 1)), "signal guide readiness");
      lane.signaled = lane.submitted = 1;
      constexpr auto SPACE = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
      lane.claimed_source = {.generation = 1, .sequence = 1,
          .color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output.Get())), .color_space = SPACE};
      client::Delivery delivery;
      delivery.context = std::make_shared<client::Dx12Context>(native_device, OUTPUT_WIDTH, OUTPUT_HEIGHT, FP16, backend::Shader{});
      delivery.guides = {.result = backend::Result::READY, .motion = motion.Get(), .depth = depth.Get(),
          .source_generation = 1, .source_sequence = 1, .width = WIDTH, .height = HEIGHT,
          .motion_ready = true, .depth_ready = true};
      // The normalized textures are synthetic. Vary their source fields
      // independently of each other and of the SDK session's owner.
      delivery.motion_source = motion_input;
      delivery.depth_binding = depth_input;
      delivery.fence = lane.fence;
      delivery.value = 1;
      lane.slots[0] = std::make_unique<client::GuideSubmission::Slot>();
      lane.slots[0]->guide_value = 1;
      lane.slots[0]->inputs[0] = output;
      lane.slots[0]->source = delivery.context;
      struct Turn {
        dlss::RuntimeDx12* runtime;
        dlss::ContextDx12** prepared;
        backend::MotionSourceDx12 expected_motion;
        client::DepthBindingDx12 expected_depth;
        ID3D12Resource* motion;
        ID3D12Resource* depth;
        dlss::PresentDx12 edit;
        bool recorded = false;
        bool committed = false;
      } turn{runtime, preparation.CompletedFeature(), motion_input, depth_input, motion.Get(), depth.Get()};
      const client::SceneEditDx12 edit{
          .context = &turn, .recording_device = runtime->device.Get(),
          .record = +[](void* context, ID3D12CommandQueue* queue, const backend::FrameDx12& source,
                        const backend::OutputDx12& guides, backend::MotionSourceDx12 origin, client::DepthBindingDx12 depth) noexcept {
            auto& state = *static_cast<Turn*>(context);
            const bool supplied = origin == backend::MotionSourceDx12::NATIVE;
            if (origin != state.expected_motion || depth != state.expected_depth
                || guides.motion != state.motion || guides.depth != state.depth) return false;
            const auto result = state.edit.Record(state.runtime, {
                .commands = source.commands, .queue = queue, .source = &source, .guides = &guides,
                .shaders = {.prepare = {__temporal_native_dlaa_prepare.data(), __temporal_native_dlaa_prepare.size()},
                            .vertex = {__temporal_native_dlaa_vertex.data(), __temporal_native_dlaa_vertex.size()},
                            .pixel = {__temporal_native_dlaa_pixel.data(), __temporal_native_dlaa_pixel.size()}},
                .motion_source = origin,
                .jitter = supplied ? dlss::FrameJitterDx12::MEASURED : dlss::FrameJitterDx12::EXPERIMENTAL_ZERO,
                .recording = 1, .jitter_x = supplied ? .25f : 0.f, .jitter_y = supplied ? -.125f : 0.f,
                .delta_ms = 16.67f, .prepared_feature = state.prepared, .prepared_source_generation = 1});
            state.recorded = result.recorded_rgb;
            return result.needs_resolution;
          },
          .settle = +[](void* context, bool executed, ID3D12Fence* fence, uint64_t point) noexcept {
            auto& state = *static_cast<Turn*>(context);
            if (executed) state.committed = state.edit.Commit(1, fence, point);
            else state.edit.Discard(1);
          }};
      Check(lane.Submit(native_queue, {.color = output.Get(), .color_state = OUTPUT, .color_space = SPACE,
                .source_generation = 1, .source_sequence = 1}, {}, &delivery, nullptr, 0, nullptr, {}, nullptr,
                &edit, {}, nullptr, nullptr, false, false, backend::DepthPolicy::FIXED_PLANE)
                && turn.recorded && turn.committed && preparation.AcknowledgeTransfer(),
            "prepared DLAA evaluated and submitted a real RGB edit");
      for (auto* resource : {motion.Get(), depth.Get()}) {
        gpu.Transition(resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, INPUT);
      }
      if (supplied_depth) upload(depth.Get(), std::vector<float>(WIDTH * HEIGHT, .5f));
      gpu.RecordTextureReadback(output.Get(), readback);
      submit();
      image();
      // The edit owns the transferred context until Destroy below.
      ReportProxyImage(directory, before, *prepared);
      std::cout << "SR Present DLAA guides=MOCK evaluation=NATIVE_NGX readback=NATIVE_GPU motion="
                << (motion_input == backend::MotionSourceDx12::NATIVE ? "supplied" : "flow")
                << " depth=" << (depth_input == client::DepthBindingDx12::NATIVE ? "supplied" : "plane") << '\n';
      Check(lane.fence->GetCompletedValue() >= 2 && turn.edit.Destroy().result == dlss::Result::READY
                && runtime->outputs == 1 && sr::Snapshot().evaluations == before.evaluations,
            "retiring the DLAA output leaves the original SR feature intact");
    };
    const auto check_model = [&] {
      const auto status = sr::Snapshot();
      if (!proxy) {
        Check(status.ngx_preset == -1 && !status.ngx_preset_override, "keep the caller's SDK log callback intact");
        return;
      }
      std::cout << "SR owned NGX hint=" << status.create_preset << " reported=" << status.ngx_preset
                << " applied=" << status.ngx_preset_override
                << " evidence=" << (status.ngx_preset > 0 ? "NATIVE_NGX" : "UNAVAILABLE") << '\n';
      if (status.ngx_preset > 0) {
        Check(status.ngx_preset == status.create_preset || status.ngx_preset_override,
              "owned SDK reports this creation's preset or an explicit override");
      }
    };
    auto token = record(true);
    submit();
    check_model();
    ReportDriver();
    const auto source_pixels = image();
    if (proxy) {
      edit_with_dlaa(true, backend::MotionSourceDx12::NV_ESTIMATED, client::DepthBindingDx12::FIXED_PLANE);
      restore_source(source_pixels);
      edit_with_dlaa(true, backend::MotionSourceDx12::NV_ESTIMATED, client::DepthBindingDx12::NATIVE);
    }
    invalid = frame;
    invalid.output.x = 1;
    Check(sr::DispatchDx12(invalid) == sr::DispatchResult::BYPASS && sr::Snapshot().evaluations == 1,
          "out-of-bounds output bypasses without an evaluation");
    native::teardown_device_native.store(reinterpret_cast<uint64_t>(native_device));
    native::teardown_pending.store(true);
    Check(record() == token && !native::teardown_pending.load() && native::direct_device == nullptr,
          "same-device rendering resumes an SR-only output without losing the feature");
    submit();
    sr::preset = 10;
    {
      static unsigned scratch_attempts;
      scratch_attempts = 0;
      auto session = dlss::SessionDx12::ForDevice(identity);
      auto* runtime = session ? session->Read(nullptr) : nullptr;
      Check(runtime != nullptr, "live SR session for a transient scratch failure");
      const auto scratch = std::exchange(runtime->api.scratch_size,
          +[](NVSDK_NGX_Feature, const NVSDK_NGX_Parameter*, size_t*) {
            ++scratch_attempts;
            return NVSDK_NGX_Result_Fail;
          });
      const auto before = sr::Snapshot();
      for (unsigned retry = 0; retry < 4; ++retry) {
        Check(sr::DispatchDx12(frame) == sr::DispatchResult::BYPASS, "scratch failure leaves the caller free to render");
      }
      runtime->api.scratch_size = scratch;
      Check(scratch_attempts == 1 && sr::Snapshot().evaluations == before.evaluations,
            "a persistent scratch failure does not retry on each frame");
      std::cout << "SR scratch evidence=MOCK calls=" << scratch_attempts << " fallback_frames=4\n";
    }
    const auto changed = record(true);
    Check(changed != token, "preset edit rebuilds the translated feature");
    submit();
    check_model();
    ReportDriver();
    frame.render_width = OUTPUT_WIDTH / 2;
    frame.render_height = OUTPUT_HEIGHT / 2;
    Check(record(false, NVSDK_NGX_PerfQuality_Value_MaxPerf) != changed,
          "fixed input switches to Performance on the same output");
    submit();
    image();
    frame.dynamic_resolution = true;
    frame.render_width = WIDTH;
    frame.render_height = HEIGHT;
    const auto dynamic = record();
    submit();
    frame.render_width = OUTPUT_WIDTH / 2;
    frame.render_height = OUTPUT_HEIGHT / 2;
    Check(record() == dynamic, "dynamic subrect keeps the nominal quality and history");
    submit();
    image();
    frame.dynamic_resolution = false;
    frame.render_width = WIDTH;
    frame.render_height = HEIGHT;
    Check(native::direct_device == nullptr && sr::HasDeviceDx12(identity), "SR alone owns this active device");
    Check(native::Shutdown(false) && !sr::HasDeviceDx12(identity) && !sr::Snapshot().active
              && native::create_contracts.empty(), "release an active translated feature even when NR never started");
    const auto restart_caller = [&] {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      auto next = dlss::SessionDx12::ForDevice(identity);
      while (!next && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        next = dlss::SessionDx12::ForDevice(identity);
      }
      Check(next && !next->Started(), "owned device shutdown before a new game Core");
      start_caller();
    };
    if (proxy) {
      Check(first_session->Read(nullptr)->outputs == 0, "no SR output retained by the earlier DLAA owner");
      first_session.reset();
      restart_caller();
    }
    native::PrimeNgxLoaderSymbols(gpu.device.Get());
    native::InstallHooks();
    sr::preset = 11;
    {
      const auto borrowed = record(true);
      submit();
      image();
      auto estimate = dlss::SessionDx12::ForDevice(identity);
      auto* runtime = estimate ? estimate->Read(nullptr) : nullptr;
      Check(runtime && !runtime->initialized_here && runtime->outputs == 1, "FFX is borrowing the game's SDK");
      // Reissue that address as a native feature, then release the new
      // owner's handle before the old translated generation is collected.
      auto& registry = sr::internal::registry;
      Check(registry.devices && registry.devices->streams.size() == 1, "one borrowed FFX generation");
      auto* translated = registry.devices->streams.front().dlss;
      auto* handle = translated->feature;
      const auto previous = sr::Snapshot();
      {
        const addon::RuntimeLock lock(native::runtime_mutex);
        auto replacement = native::create_contracts.at(handle).sr_binding;
        Check(replacement.token == borrowed && replacement.source == sr::Source::FFX, "bound FFX feature");
        replacement.source = sr::Source::NATIVE;
        replacement.token = UINT64_MAX;
        native::RegisterCreatedFeatureLocked(handle, NVSDK_NGX_Feature_SuperSampling, translated->parameters,
                                             nullptr, replacement);
      }
      Check(sr::DispatchDx12(frame) == sr::DispatchResult::BYPASS && translated->feature == nullptr
                && sr::Snapshot().evaluations == previous.evaluations
                && native::create_contracts.at(handle).sr_binding.token == UINT64_MAX,
            "a reissued address is never evaluated or forgotten by the old owner");
      Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_ReleaseFeature(handle)), "new owner releases the reissued address");
      sr::RetireDx12(frame.source, frame.context);
      Check(runtime->outputs == 0 && !sr::Snapshot().active, "old FFX parameters retire after real completion");
      std::cout << "SR reused handle evidence=MOCK eval=0 owner_release=1\n";

      // The same Create error can be local to one feature. A working
      // public capability query must keep the caller's live Core intact.
      const auto create = std::exchange(runtime->api.create,
          +[](ID3D12GraphicsCommandList*, NVSDK_NGX_Feature, NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**) {
            return NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
          });
      const auto rejected = sr::DispatchDx12(frame);
      runtime->api.create = create;
      submit();
      Check(rejected == sr::DispatchResult::BYPASS && runtime->outputs == 1
                && sr::DispatchDx12(frame) == sr::DispatchResult::BYPASS
                && sr::Snapshot().creates == previous.creates,
            "a feature-specific failure on a live Core remains latched");
      sr::RetireDx12(frame.source, frame.context);
      Check(runtime->outputs == 0, "retire the rejected context before caller shutdown");
      std::cout << "SR borrowed_create_failure evidence=MOCK session=retained\n";

      // Keep the device and hooks alive. The game's Shutdown1 invalidates
      // only the borrowed SDK state. A retained DLAA owner blocks replacement.
      Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_Shutdown1(gpu.device.Get())), "game shuts down its borrowed Core");
      frame.source = sr::Source::XESS;
      Check(sr::DispatchDx12(frame) == sr::DispatchResult::BYPASS, "a lost Core cannot service XeSS");
      submit();
      Check(sr::DispatchDx12(frame) == sr::DispatchResult::BYPASS && estimate->Read(nullptr) == runtime
                && runtime->outputs == 0 && sr::Snapshot().evaluations == previous.evaluations,
            "no replacement session while the old owner is still present");
      estimate.reset();
      Check(record(true) != borrowed, "the same device re-probes the SDK and creates an independent XeSS generation");
      submit();
      image();
      auto recovered = dlss::SessionDx12::ForDevice(identity);
      auto* opened = recovered ? recovered->Read(nullptr) : nullptr;
      Check(opened && opened->initialized_here && opened->outputs == 1, "an uninitialized Core transfers to SDK ownership");
      std::cout << "SR borrowed_shutdown=passed source=FFX recovered=XeSS owned=1 fence=" << gpu.serial << '\n';
    }
    Check(native::Shutdown(false), "retire the new owned SDK before restoring the game fixture");
    restart_caller();
    native::PrimeNgxLoaderSymbols(gpu.device.Get());
    native::InstallHooks();
    frame.source = sr::Source::XESS;
    token = record(true);
    Check(token != changed, "XeSS and FFX have distinct history despite equal context numbers");
    submit();
    const auto original = image();
    if (proxy) {
      edit_with_dlaa(false, backend::MotionSourceDx12::NATIVE, client::DepthBindingDx12::FIXED_PLANE);
      restore_source(original);
      edit_with_dlaa(false, backend::MotionSourceDx12::NATIVE, client::DepthBindingDx12::NATIVE);
      std::cout << "SR proxy native_first=passed proxy_first=passed guides=MOCK\n";
    }
    Check(native::NgxLoaderView().core_ready && !native::NgxLoaderView().nr_ready && !native::NgxLoaderView().nr_failed,
          "SR-only evaluations discover the public Core without loading the NR feature");
    {
      // Creation and first Evaluate are on separate recordings. Observe the
      // selected slot once, after any Core-to-signed fallback has completed.
      const auto* devices = sr::internal::registry.devices;
      Check(devices && devices->streams.size() == 1 && devices->streams.front().binding == token
                && devices->streams.front().dlss && devices->streams.front().dlss->feature,
            "identify the translated SR owning this NR slot");
      struct NrObservation {
        const NVSDK_NGX_Handle* source;
        const NVSDK_NGX_Handle* model = nullptr;
        native::DirectEvaluateFn original = nullptr;
        native::DirectEvaluateFn previous = native_runtime_evaluate;
        bool was_enabled = native::enabled.exchange(true);

        ~NrObservation() {
          const addon::RuntimeLock lock(native::runtime_mutex);
          native::enabled = was_enabled;
          native_runtime_evaluate = previous;
          const auto owner = native::features.find(source);
          if (model == nullptr || owner == native::features.end()) return;
          auto& slot = owner->second.slots[0];
          if (slot.handle == model && slot.evaluate_feature == ObserveNativeRuntimeEvaluation) {
            slot.evaluate_feature = original;
          }
        }
      } observation{devices->streams.front().dlss->feature};
      native::PrimeNgxLoaderSymbols(gpu.device.Get());
      {
        const addon::RuntimeLock lock(native::runtime_mutex);
        Check(native::EnsureDirectRuntime(gpu.list.Get()) && native::core_evaluate_feature != nullptr,
              "load real NR after SR-only processing");
      }
      Check(native_runtime_evaluations.empty() && native_runtime_evaluation_results.empty(),
            "no NR evaluations during SR-only processing");
      const auto before = native::successful_evaluations.load();
      frame.reset = true;
      for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 8 && native_runtime_evaluations.empty(); ++attempt) {
        Check(record() == token, "enabling NR does not duplicate or rebuild the game's SR");
        submit();
        if (observation.model != nullptr) continue;
        const addon::RuntimeLock lock(native::runtime_mutex);
        const auto owner = native::features.find(observation.source);
        if (owner == native::features.end()) continue;
        auto& slot = owner->second.slots[0];
        if (slot.handle == nullptr) continue;
        Check(!native::direct_api.private_instance && slot.evaluate_feature != nullptr
                  && slot.evaluate_feature != ObserveNativeRuntimeEvaluation
                  && slot.evaluate_feature == (slot.via_core ? native::core_evaluate_feature : native::direct_api.evaluate),
              "NR retained the actual Evaluate entry of its creating family");
        observation.model = slot.handle;
        observation.original = std::exchange(slot.evaluate_feature, ObserveNativeRuntimeEvaluation);
        native_runtime_evaluate = observation.original;
        std::cout << "SR NR observation family=" << (slot.via_core ? "core" : "signed") << '\n';
      }
      Check(native_runtime_evaluations.size() == 1 && native_runtime_evaluation_results.size() == 1
                && NVSDK_NGX_SUCCEED(native_runtime_evaluation_results.front())
                && native_runtime_evaluations.front().model == observation.model
                && native_runtime_evaluations.front().motion == motion.Get()
                && native_runtime_evaluations.front().depth == depth.Get()
                && native::successful_evaluations.load() == before + 1,
            "real NR evaluated once with the original motion and depth");
      Check(image() != original, "downstream read contains the edited output");
    }
    // Exercise a rejected API call separately from the real GPU evidence.
    // An estimate user acquires the same session while SR owns the device.
    {
      auto estimate = dlss::SessionDx12::ForDevice(identity);
      auto* runtime = estimate->Read(nullptr);
      Check(runtime != nullptr, "estimated DLAA shares the live SR session");
      const auto original_evaluate = std::exchange(runtime->api.evaluate, RejectEvaluation);
      const auto result = sr::DispatchDx12(frame);
      runtime->api.evaluate = original_evaluate;
      Check(result == sr::DispatchResult::FAILED, "no second writer after a failed evaluation");
      const auto failed = sr::Snapshot();
      for (unsigned retry = 0; retry != 3; ++retry) {
        Check(sr::DispatchDx12(frame) == sr::DispatchResult::BYPASS, "later frames defer to the original upscaler");
      }
      Check(sr::Snapshot().creates == failed.creates && sr::Snapshot().evaluations == failed.evaluations,
            "the failed generation did not attempt another evaluation");
      std::cout << "SR rejected evaluation evidence=MOCK bypasses=3\n";
    }
    sr::RetireDx12(frame.source, frame.context);
    Check(sr::Snapshot().active, "do not release an unsubmitted game's SR feature");
    submit();
    Check(!sr::Snapshot().active, "release after real queue completion and list reset");

    {
      auto session = dlss::SessionDx12::ForDevice(identity);
      auto* runtime = session ? session->Read(nullptr) : nullptr;
      Check(runtime && runtime->api.evaluate, "shared NGX session for embedded FSR2");
      constexpr auto UAV = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      constexpr auto SRV = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      auto embedded = frame;
      embedded.source = sr::Source::TEMPORAL;
      embedded.context = reinterpret_cast<uintptr_t>(&embedded);
      embedded.color.state = embedded.motion.state = embedded.depth.state = SRV;
      embedded.output.state = UAV;
      embedded.output_view = FP16;
      embedded.motion_view = DXGI_FORMAT_R16G16_FLOAT;
      embedded.dynamic_resolution = true;
      embedded.reset = false;
      const std::vector<uint8_t> sentinel(empty.size(), 0x35);
      auto scratch = gpu.CreateTextureTransfer(output.Get());
      const auto run = [&](ID3D12Resource* previous, bool reject, int expected_reset,
                           const std::vector<uint8_t>& signed_motion = {}) {
        restore_source(sentinel);
        if (previous) {
          // Prove this recording wrote a fresh private image, even though
          // the preceding successful evaluation used the same scene.
          gpu.Transition(previous, UAV, INPUT);
          gpu.UploadTexture(previous, scratch, empty.data(), empty.size(), OUTPUT_WIDTH * sizeof(Pixel));
          gpu.Transition(previous, INPUT, UAV);
        }
        for (auto* input : {color.Get(), embedded.motion.resource, depth.Get()}) {
          gpu.Transition(input, INPUT, SRV);
        }
        gpu.Transition(output.Get(), OUTPUT, UAV);
        PrivateEvaluation call{.original = runtime->api.evaluate, .reject = reject};
        PrivateEvaluation::active = &call;
        runtime->api.evaluate = PrivateEvaluation::Evaluate;
        const auto result = sr::DispatchDx12(embedded);
        runtime->api.evaluate = call.original;
        PrivateEvaluation::active = nullptr;
        Check(call.calls == 1 && NVSDK_NGX_SUCCEED(call.sdk) && call.reset == expected_reset
                  && result == (reject ? sr::DispatchResult::FAILED : sr::DispatchResult::SUCCESS),
              "real embedded NGX call, history reset and outer result");
        Check(call.target && !renodx::utils::directx::SameNativeObject(call.target.Get(), output.Get())
                  && (!previous || renodx::utils::directx::SameNativeObject(call.target.Get(), previous)),
              "NGX writes a distinct private texture for this generation");
        if (reject) {
          Check(sr::DispatchDx12(embedded) == sr::DispatchResult::BYPASS,
                "the failed embedded generation defers to the original pass");
        }
        std::optional<d3d12_test::TextureTransfer> copied;
        const bool direct = renodx::utils::directx::SameNativeObject(call.motion.Get(), embedded.motion.resource);
        Check(call.motion && direct == signed_motion.empty() && call.motion->GetDesc().Format == embedded.motion_view,
              "NGX receives the signed motion view or the original typed resource");
        if (!direct) {
          copied = gpu.CreateTextureTransfer(call.motion.Get());
          gpu.Transition(call.motion.Get(), SRV, OUTPUT);
          gpu.RecordTextureReadback(call.motion.Get(), *copied);
          gpu.Transition(call.motion.Get(), OUTPUT, SRV);
        }
        for (auto* input : {color.Get(), embedded.motion.resource, depth.Get()}) {
          gpu.Transition(input, SRV, INPUT);
        }
        gpu.Transition(output.Get(), UAV, OUTPUT);
        gpu.RecordTextureReadback(output.Get(), readback);
        gpu.Transition(call.target.Get(), UAV, OUTPUT);
        gpu.RecordTextureReadback(call.target.Get(), scratch);
        gpu.Transition(call.target.Get(), OUTPUT, UAV);
        submit();
        if (copied) {
          const auto bytes = gpu.ReadTexture(*copied);
          const auto row = signed_motion.size() / HEIGHT;
          Check(copied->rows >= HEIGHT && copied->row_bytes >= row, "signed motion extent");
          for (size_t y = 0; y < HEIGHT; ++y) {
            Check(std::memcmp(bytes.data() + y * copied->row_bytes, signed_motion.data() + y * row, row) == 0,
                  "entire signed motion region reached the NGX input bit-for-bit");
          }
        }
        const auto private_pixels = gpu.ReadTexture(scratch);
        Check(red_minus_green(private_pixels, OUTPUT_WIDTH / 4) > 0.f
                  && red_minus_green(private_pixels, OUTPUT_WIDTH * 3 / 4) < 0.f,
              "NGX actually wrote the private image before the outer result");
        if (reject) {
          Check(gpu.ReadTexture(readback) == sentinel, "a rejected private write left every game output byte intact");
        } else {
          Check(image() == private_pixels, "the committed game image matches the accepted private result");
        }
        return call.target;
      };

      const auto first = run(nullptr, false, 1);
      const auto generation = sr::Snapshot().token;
      run(first.Get(), true, 0);
      sr::RetireDx12(embedded.source, embedded.context);
      run(nullptr, false, 1);
      Check(sr::Snapshot().token != generation, "new embedded SR feature recovered with fresh history");
      const auto recovered = sr::Snapshot().token;
      for (const bool rgba : {false, true}) {
        auto source = gpu.Texture(WIDTH, HEIGHT,
            rgba ? DXGI_FORMAT_R16G16B16A16_TYPELESS : DXGI_FORMAT_R16G16_TYPELESS, INPUT);
        embedded.motion.resource = source.Get();
        embedded.motion_view = rgba ? DXGI_FORMAT_R16G16B16A16_SNORM : DXGI_FORMAT_R16G16_SNORM;
        const UINT stride = WIDTH * (rgba ? 8u : 4u);
        std::vector<uint8_t> bytes(stride * HEIGHT);
        for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(i + i / stride);
        auto transfer = gpu.CreateTextureTransfer(source.Get());
        gpu.UploadTexture(source.Get(), transfer, bytes.data(), bytes.size(), stride);
        run(nullptr, false, 0, bytes);
        Check(sr::Snapshot().token == recovered, "motion view changes preserve the embedded feature");
      }
      std::cout << "SR embedded typeless_to_snorm=RG16,RGBA16 evidence=NATIVE_NGX+NATIVE_GPU bit_exact=1\n";
      sr::RetireDx12(embedded.source, embedded.context);
      Check(!sr::Snapshot().active, "retire the isolated embedded SR generation");
      std::cout << "SR embedded private_output=NATIVE_NGX+NATIVE_GPU post_evaluate_failure=MOCK"
                   " sentinel=unchanged reset=1,0,1 recovery=new_generation fence=" << gpu.serial << '\n';
    }

    // Optional signed provider DLLs are loaded from the supplied test depot.
    // Enter their public exports after the normal production module scan.
    const auto load_provider = [](const wchar_t* path, const auto& hooks) {
      const auto module = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
      Check(module != nullptr, "load SR provider DLL");
      const auto found = [&] {
        return std::ranges::any_of(hooks.slots, [module](const auto& slot) { return slot.table.module == module; });
      };
      // The game scans at least once every 90 presents.
      for (unsigned i = 0; i < 90 && !found(); ++i) native::InstallHooks();
      Check(found(), "production scan installed the real SR provider hooks");
      return module;
    };
    const auto exercise = [&](sr::Source source, const char* name, const auto& hooks, auto&& execute) {
      // First switch OFF/ON/OFF with both real algorithms. Then inject
      // one rejection and check that the next three calls use the original.
      for (unsigned step = 0; step < 8; ++step) {
        const bool translated = step == 1 || step == 3;
        const bool rejected = step == 4;
        sr::enabled = (step != 0 && step != 2);
        restore_source(empty);
        for (auto* input : {color.Get(), motion.Get(), depth.Get()}) {
          gpu.Transition(input, INPUT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        gpu.Transition(output.Get(), OUTPUT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        const auto previous = sr::Snapshot();
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto forwards = hooks.counters.forwarded.load();
        const auto replacements = hooks.counters.replaced.load();
#else
        (void)hooks;
#endif
        auto owner = dlss::SessionDx12::ForDevice(identity);
        auto* runtime = owner != nullptr ? owner->Read(nullptr) : nullptr;
        Check(runtime != nullptr, "the live SR device session is available");
        const auto evaluate = runtime->api.evaluate;
        if (rejected) runtime->api.evaluate = RejectEvaluation;
        const auto result = execute();
        runtime->api.evaluate = evaluate;
        const auto observed = sr::Snapshot();
        Check((result != 0) == rejected, "provider propagated only the injected evaluation error");
        Check(observed.evaluations == previous.evaluations + translated && observed.successes == previous.successes + translated
                  && (!translated || (observed.active && observed.source == source && observed.create_preset == 11
                      && observed.render_confirmed && observed.render_width == WIDTH && observed.render_height == HEIGHT
                      && observed.create_quality == NVSDK_NGX_PerfQuality_Value_MaxQuality
                      && observed.game_mode == (source == sr::Source::XESS ? sr::GameMode::QUALITY : sr::GameMode::UNKNOWN)))
                  && (step < 4 || observed.creates == previous.creates), "one selected SR writer, no retry of the failed feature");
#if defined(NR_NEXUS_DEV_CONTROL)
        Check(hooks.counters.forwarded.load() == forwards + (!translated && !rejected)
                  && hooks.counters.replaced.load() == replacements + translated,
              "no dispatch of the original after starting DLSS evaluation");
#endif
        gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, OUTPUT);
        for (auto* input : {color.Get(), motion.Get(), depth.Get()}) {
          gpu.Transition(input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, INPUT);
        }
        if (!rejected) gpu.RecordTextureReadback(output.Get(), readback);
        submit();
        if (!rejected) {
          const auto bytes = image();
          if (source == sr::Source::FFX && step < 3) {
            // The red/green boundary at input x=320 lands at output x=640
            // for the 480-wide crop and x=480 for the full 640-wide input.
            const float difference = red_minus_green(bytes, 560);
            Check(translated ? difference < 0.f : difference > 0.f, "the next game read follows the FFX render rectangle");
            std::cout << "SR FFX readback step=" << step << " x=560 red_minus_green=" << difference << std::endl;
          }
        }
        std::cout << "SR provider=" << name << " step=" << step << " mock_failure=" << rejected
                  << " ngx=" << (observed.evaluations - previous.evaluations)
                  << " quality=" << (translated ? observed.create_quality : -1) << " fence=" << gpu.serial << '\n';
      }
      std::cout << "SR provider=" << name << " OFF_ON_OFF=passed\n";
    };
    if (ffx_path && *ffx_path) {
#if defined(NR_NEXUS_TEST_FFX_SR)
      namespace amd = sr::ffx::internal;
      namespace queries = sr::provider_resolution::internal;
      const auto provider = load_provider(ffx_path, amd::hooks);
      const auto create = reinterpret_cast<amd::CreateFn>(GetProcAddress(provider, "ffxCreateContext"));
      const auto query_ffx = reinterpret_cast<uint32_t (*)(void**, queries::Header*)>(GetProcAddress(provider, "ffxQuery"));
      const auto dispatch = reinterpret_cast<amd::DispatchApiFn>(GetProcAddress(provider, "ffxDispatch"));
      const auto destroy = reinterpret_cast<amd::DestroyFn>(GetProcAddress(provider, "ffxDestroyContext"));
      Check(create && query_ffx && dispatch && destroy, "real FFX exports");
      void* context = nullptr;
      amd::Backend backend{{amd::BACKEND_DX12, nullptr}, gpu.device.Get()};
      amd::CreateInfo config{{amd::CREATE_UPSCALE, &backend.header}, amd::HDR | amd::AUTO_EXPOSURE | amd::DYNAMIC_RESOLUTION,
                             {WIDTH, HEIGHT}, {OUTPUT_WIDTH, OUTPUT_HEIGHT}, nullptr};
      Check(create(&context, &config.header, nullptr) == 0 && context, "real FFX context creation");
      constexpr uint32_t PERFORMANCE = 3, BALANCED = 2;
      constexpr auto PERFORMANCE_MODE = sr::GameMode::PERFORMANCE;
      constexpr sr::RenderExtent DISPLAY{OUTPUT_WIDTH, OUTPUT_HEIGHT};
      struct Reply {
        sr::RenderExtent size{};
        float ratio = 0.f;
        bool operator==(const Reply&) const = default;
      };
      const auto recommendation = [&](uint32_t mode) {
        Reply reply;
        queries::RatioQuery ratio{{queries::GET_RATIO}, mode, &reply.ratio};
        queries::SizeQuery size{{queries::GET_SIZE}, DISPLAY, mode, &reply.size.width, &reply.size.height};
        Check(query_ffx(&context, &ratio.header) == 0 && query_ffx(&context, &size.header) == 0
                  && ratio.mode == mode && size.mode == mode && size.display == DISPLAY
                  && reply.ratio >= 1.f && reply.size.width && reply.size.height,
              "both public FFX queries retain the requested mode and output");
        return reply;
      };
      sr::enabled = false;
      const auto sdk_reply = recommendation(PERFORMANCE);
      const auto balanced = recommendation(BALANCED);
      const auto prior = sr::SizeQuerySnapshot(sr::Source::FFX, PERFORMANCE_MODE);
      auto& ratio_setting = sr::game_ratios[static_cast<size_t>(PERFORMANCE_MODE)];
      const auto saved_ratio = ratio_setting.exchange(6667);
      sr::enabled = true;
      const auto selected = recommendation(PERFORMANCE);
      Check(recommendation(BALANCED) == balanced && balanced.size != selected.size,
            "both Balanced answers remain unchanged");
      const auto seen = sr::SizeQuerySnapshot(sr::Source::FFX, PERFORMANCE_MODE);
      Check(seen.size_queries == prior.size_queries + 1 && seen.ratio_queries == prior.ratio_queries + 1
                && seen.size_mode == static_cast<int>(PERFORMANCE) && seen.ratio_mode == static_cast<int>(PERFORMANCE)
                && !seen.size_unified && !seen.ratio_unified && seen.size_basis_points == 6667 && seen.ratio_basis_points == 6667
                && seen.output == DISPLAY && seen.original == sdk_reply.size && seen.returned == selected.size
                && seen.original_ratio == sdk_reply.ratio && seen.returned_ratio == selected.ratio
                && sdk_reply.ratio == 2.f && sdk_reply.size == sr::RenderExtent{OUTPUT_WIDTH / 2, OUTPUT_HEIGHT / 2}
                && selected.size == sr::RenderExtent{WIDTH, HEIGHT}
                && static_cast<uint32_t>(OUTPUT_WIDTH / selected.ratio) == selected.size.width
                && static_cast<uint32_t>(OUTPUT_HEIGHT / selected.ratio) == selected.size.height,
            "only FFX Performance switches to the requested render percentage");
      std::cout << "SR FFX Performance=" << sdk_reply.size.width << 'x' << sdk_reply.size.height
                << " returned=" << selected.size.width << 'x' << selected.size.height
                << " ratio=" << sdk_reply.ratio << "->" << selected.ratio
                << " Balanced=" << balanced.size.width << 'x' << balanced.size.height
                << " output=" << DISPLAY.width << 'x' << DISPLAY.height << std::endl;
      const auto resource = [](ID3D12Resource* texture, uint32_t format, bool uav = false) {
        const auto desc = texture->GetDesc();
        return amd::Resource{texture, FFX_API_RESOURCE_TYPE_TEXTURE2D, format, static_cast<uint32_t>(desc.Width),
                             desc.Height, 1, 1, 0,
                             static_cast<uint32_t>(uav ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY),
                             static_cast<uint32_t>(uav ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ)};
      };
      amd::DispatchInfo dispatch_info{
          .header = {amd::DISPATCH_UPSCALE, nullptr}, .commands = gpu.list.Get(),
          .color = resource(color.Get(), FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT),
          .depth = resource(depth.Get(), FFX_API_SURFACE_FORMAT_R32_FLOAT),
          .motion = resource(motion.Get(), FFX_API_SURFACE_FORMAT_R16G16_FLOAT),
          .output = resource(output.Get(), FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT, true),
          .jitter = {.25f, -.25f}, .motion_scale = {1.f, 1.f},
          .upscale = {OUTPUT_WIDTH, OUTPUT_HEIGHT},
          .time_ms = 16.67f, .pre_exposure = 1.f, .near_plane = .1f, .far_plane = 1000.f, .vertical_fov = 1.04f, .meters = 1.f};
      exercise(sr::Source::FFX, "FFX", amd::hooks, [&] {
        // The game owns the cached recommendation even on a failed takeover.
        const auto extent = (sr::enabled.load() ? selected.size : sdk_reply.size);
        dispatch_info.render = {extent.width, extent.height};
        return dispatch(&context, &dispatch_info.header);
      });
      ratio_setting = saved_ratio;
      Check(destroy(&context, nullptr) == 0, "real FFX destruction");
      sr::provider_resolution::Uninstall();
      sr::ffx::Uninstall();
      FreeLibrary(provider);
#else
      throw std::runtime_error("real FFX execution requires the FidelityFX API headers");
#endif
    }
    if (xess_path && *xess_path) {
      namespace intel = sr::xess::internal;
      const auto provider = load_provider(xess_path, intel::hooks);
      const auto create = reinterpret_cast<int32_t (*)(ID3D12Device*, void**)>(GetProcAddress(provider, "xessD3D12CreateContext"));
      const auto init = reinterpret_cast<decltype(&intel::Init<0>)>(GetProcAddress(provider, "xessD3D12Init"));
      const auto execute = reinterpret_cast<decltype(&intel::Execute<0>)>(GetProcAddress(provider, "xessD3D12Execute"));
      const auto destroy = reinterpret_cast<decltype(&intel::Destroy<0>)>(GetProcAddress(provider, "xessDestroyContext"));
      Check(create && init && execute && destroy, "real XeSS exports");
      void* context = nullptr;
      Check(create(gpu.device.Get(), &context) >= 0 && context, "real XeSS context creation");
      const intel::Configuration config{.output = {OUTPUT_WIDTH, OUTPUT_HEIGHT}, .quality = 103, .flags = intel::AUTO_EXPOSURE};
      Check(init(context, &config) >= 0, "real XeSS initialization");
      const intel::Execution params{
          .color = color.Get(), .motion = motion.Get(), .depth = depth.Get(), .output = output.Get(),
          .jitter_x = .25f, .jitter_y = -.25f, .exposure_scale = 1.f, .render = {WIDTH, HEIGHT}};
      exercise(sr::Source::XESS, "XeSS", intel::hooks, [&] { return execute(context, gpu.list.Get(), &params); });
      Check(destroy(context) >= 0, "real XeSS destruction");
      sr::xess::Uninstall();
      FreeLibrary(provider);
    }

    // The game owns these parameters and calls the public SDK itself. No
    // translated source scope, no second evaluation, no change to its map.
    dlss::RuntimeDx12 caller{.api = dlss::ApiDx12::Sdk(), .device = gpu.device};
    dlss::ContextDx12* feature = nullptr;
    const auto before = sr::Snapshot();
    NVSDK_NGX_Parameter* optimal = nullptr;
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_GetCapabilityParameters(&optimal)) && optimal,
          "game obtains an actual NGX capability map");
    std::unique_ptr<NVSDK_NGX_Parameter, decltype(&NVSDK_NGX_D3D12_DestroyParameters)> game_parameters(
        optimal, &NVSDK_NGX_D3D12_DestroyParameters);
    const auto callback = sr::native_resolution::Callback(optimal);
    Check(callback, "game receives a distinct DLSS SR callback");
    struct Recommendation {
      sr::RenderExtent size, maximum, minimum;
      float sharpness{};
      bool operator==(const Recommendation&) const = default;
    };
    const auto query = [&](NVSDK_NGX_PerfQuality_Value mode) {
      Recommendation answer{};
      Check(NVSDK_NGX_SUCCEED(NGX_DLSS_GET_OPTIMAL_SETTINGS(optimal, OUTPUT_WIDTH, OUTPUT_HEIGHT, mode,
                &answer.size.width, &answer.size.height, &answer.maximum.width, &answer.maximum.height,
                &answer.minimum.width, &answer.minimum.height, &answer.sharpness))
                && answer.size.width && answer.size.height, "game uses the SDK optimal-size helper");
      int saved_mode = -1;
      Check(NVSDK_NGX_SUCCEED(optimal->Get(NVSDK_NGX_Parameter_PerfQualityValue, &saved_mode))
                && saved_mode == static_cast<int>(mode) && sr::native_resolution::Callback(optimal) == callback,
            "the game keeps its exact callback and requested mode");
      return answer;
    };
    sr::enabled = false;
    const auto performance = query(NVSDK_NGX_PerfQuality_Value_MaxPerf);
    const auto quality = query(NVSDK_NGX_PerfQuality_Value_MaxQuality);
    constexpr auto MODE = sr::GameMode::PERFORMANCE;
    const auto initial_queries = sr::SizeQuerySnapshot(sr::Source::NATIVE, MODE).size_queries;
    sr::game_ratios[static_cast<size_t>(MODE)] = 6667;
    sr::enabled = true;
    const auto overridden = query(NVSDK_NGX_PerfQuality_Value_MaxPerf);
    Check(query(NVSDK_NGX_PerfQuality_Value_MaxQuality) == quality,
          "Quality keeps its SDK recommendation, sharpness and dynamic range");
    const auto feedback = sr::SizeQuerySnapshot(sr::Source::NATIVE, MODE);
    const auto render = overridden.size;
    std::cout << "SR NGX query " << OUTPUT_WIDTH << 'x' << OUTPUT_HEIGHT
              << " Performance=" << performance.size.width << 'x' << performance.size.height
              << " range=" << performance.minimum.width << 'x' << performance.minimum.height
              << '-' << performance.maximum.width << 'x' << performance.maximum.height
              << " basis_points=" << feedback.size_basis_points << " returned=" << render.width << 'x' << render.height
              << " Quality=" << quality.size.width << 'x' << quality.size.height << std::endl;
    const bool supported = performance.minimum.width <= WIDTH && performance.minimum.height <= HEIGHT
        && WIDTH <= performance.maximum.width && HEIGHT <= performance.maximum.height;
    auto expected = performance;
    if (supported) {
      expected.size = {WIDTH, HEIGHT};
    }
    Check(overridden == expected && feedback.size_queries == initial_queries + 1
              && feedback.size_mode == NVSDK_NGX_PerfQuality_Value_MaxPerf && !feedback.size_unified
              && feedback.size_basis_points == 6667
              && feedback.output == sr::RenderExtent{OUTPUT_WIDTH, OUTPUT_HEIGHT}
              && feedback.original == performance.size && feedback.returned == overridden.size,
          "only the Performance recommendation can change within its original dynamic range");
    Check(render.width <= WIDTH && render.height <= HEIGHT, "the actual render rectangle fits the game textures");
    Check(dlss::ContextDx12::Create(&caller,
              {.width = render.width, .height = render.height, .depth_inverted = false, .motion_low_resolution = true},
              &feature, dlss::ContextDx12::ScratchAllocation::INLINE, [](NVSDK_NGX_Parameter* parameters) {
                parameters->Set(NVSDK_NGX_Parameter_OutWidth, OUTPUT_WIDTH);
                parameters->Set(NVSDK_NGX_Parameter_OutHeight, OUTPUT_HEIGHT);
                parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, int(NVSDK_NGX_PerfQuality_Value_MaxPerf));
                parameters->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, 10u);
              }).result == dlss::Result::READY, "prepare native application parameters");
    Check(feature->RecordFeatureCreate(gpu.list.Get()).result == dlss::Result::READY, "native SR creation");
    std::shared_ptr<dlss::StreamDx12::Output> waiting;
    if (proxy) {
      waiting = std::make_shared<dlss::StreamDx12::Output>();
      waiting->device = native_device;
      native::create_contracts.at(feature->feature).waiting_dlaa_output = waiting;
      native::temporal_guide_estimation_enabled = true;
      sr::enabled = true;
    }
    int caller_quality = -1;
    uint32_t caller_preset = 0;
    Check(NVSDK_NGX_SUCCEED(feature->parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &caller_quality))
              && NVSDK_NGX_SUCCEED(feature->parameters->Get(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, &caller_preset))
              && caller_quality == NVSDK_NGX_PerfQuality_Value_MaxPerf && caller_preset == 10,
          "keep the game's Performance mode and restore its original preset");
    restore_source(empty);
    for (auto* resource : {color.Get(), motion.Get(), depth.Get()}) {
      gpu.Transition(resource, INPUT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    gpu.Transition(output.Get(), OUTPUT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Check(NVSDK_NGX_SUCCEED(feature->EvaluateFeature(
              {.commands = gpu.list.Get(), .color = color.Get(), .motion = motion.Get(), .depth = depth.Get(),
               .output = output.Get(), .jitter_x = frame.jitter_x, .jitter_y = frame.jitter_y, .delta_ms = frame.frame_time_ms},
              render.width, render.height, true)), "native application evaluates the returned render rectangle");
    if (proxy) {
      const auto& contract = native::create_contracts.at(feature->feature);
      Check(contract.source_device12_identity.Get() == identity && contract.source_recording_device12 == gpu.device.Get()
                && contract.waiting_dlaa_output.expired() && waiting->recording_device.Get() == gpu.device.Get(),
            "a real game SR evaluation hands its precise device face to the waiting output");
      waiting.reset();
      sr::enabled = false;
      native::temporal_guide_estimation_enabled = false;
    }
    gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, OUTPUT);
    gpu.RecordTextureReadback(output.Get(), readback);
    submit();
    image();
    const auto observed = sr::Snapshot();
    Check(observed.active && observed.source == sr::Source::NATIVE && observed.creates == before.creates + 1
              && observed.evaluations == before.evaluations + 1 && observed.successes == before.successes + 1
              && observed.create_preset == 11 && observed.create_quality == NVSDK_NGX_PerfQuality_Value_MaxPerf
              && observed.game_mode == MODE && observed.render_confirmed
              && observed.render_width == render.width && observed.render_height == render.height
              && observed.output_width == OUTPUT_WIDTH && observed.output_height == OUTPUT_HEIGHT
              && observed.ngx_preset == -1 && !observed.ngx_preset_override,
          "the game's single native evaluation uses the same settings");
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_ReleaseFeature(feature->feature)), "release native feature");
    feature->feature = nullptr;
    Check(dlss::ContextDx12::Destroy(&feature).result == dlss::Result::READY && !sr::Snapshot().active,
          "release native parameters and settings binding");
    std::cout << "SR real calls=" << sr::Snapshot().evaluations << " creates=" << sr::Snapshot().creates
              << " NR reads=" << native_runtime_evaluations.size() << " fence=" << gpu.serial << '\n';
    Check(native::Shutdown(false), "successful add-on teardown");
    Check(query(NVSDK_NGX_PerfQuality_Value_MaxPerf) == performance,
          "the same game capability map remains usable after detour removal");
    ProbeNativeDefault(optimal, OUTPUT_WIDTH, OUTPUT_HEIGHT);
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_DestroyParameters(game_parameters.release())),
          "the application destroys its original capability map once");
    NVSDK_NGX_Parameter* capability = nullptr;
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_GetCapabilityParameters(&capability)) && capability != nullptr
              && NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_DestroyParameters(capability)),
          "the caller still owns its Core after add-on shutdown");
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_Shutdown1(gpu.device.Get())), "caller shuts down the borrowed Core");
    if (messages != nullptr) {
      for (UINT64 index = 0; index < messages->GetNumStoredMessages(); ++index) {
        SIZE_T bytes = 0;
        messages->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(messages->GetMessage(index, message, &bytes)), "read D3D12 validation message");
        Check(message->Severity > D3D12_MESSAGE_SEVERITY_ERROR, message->pDescription);
      }
    }
    std::cout << "PASS case=sr-runtime-dx12 evidence=NATIVE_NGX+NATIVE_GPU\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "SR DX12 failed: " << error.what() << '\n';
    return 1;
  }
}

}  // namespace sr_runtime_dx12_cases
