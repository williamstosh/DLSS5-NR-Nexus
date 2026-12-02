/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <wrl/client.h>
#include <array>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>

#include "../../utils/directx.hpp"

#include "temporal/ffx_pacing_types.hpp"
#include "temporal_backend_api.hpp"
#include "temporal_dxgi.hpp"

namespace renodx::addons::dlss5::temporal_backend::client {

inline constexpr DeviceIdentityDx12 NATIVE_DEVICE_IDENTITY = +[](IUnknown* object) noexcept -> const void* {
  return renodx::utils::directx::NativeIdentity(object);
};

// CRT teardown can drop the last reference from a bridge or Present slot.
// During process termination the OS owns the remaining companion resources.
inline constinit std::atomic_bool process_termination_started{false};

inline void BeginProcessTermination() noexcept {
  process_termination_started.store(true, std::memory_order_relaxed);
}

struct Module {
  HMODULE image = nullptr;
  CreateDx12Fn create = nullptr;
  RecordDx12Fn record = nullptr;
  RecordWithMotionSourceDx12Fn record_motion_source = nullptr;
  EnableStandaloneEstimateDx12Fn enable_standalone_estimate = nullptr;
  EnqueueStandaloneEstimateDx12Fn enqueue_standalone_estimate = nullptr;
  StageNvofDx12Fn stage_nvof = nullptr;
  StageNvofTunedDx12Fn stage_nvof_tuned = nullptr;
  StageNvofWithAnalysisDx12Fn stage_nvof_analysis = nullptr;
  StageNvofWithDeviceIdentityDx12Fn stage_nvof_with_identity = nullptr;
  DiscardNvofDx12Fn discard_nvof = nullptr;
  StageMediaDx12Fn stage_media = nullptr;
  RecordMediaDx12Fn record_media = nullptr;
  RetireMediaDx12Fn retire_media = nullptr;
  RecordAmdFlowDx12Fn record_amd_flow = nullptr;
  RecordAmdFlowWithDepthPrefixDx12Fn record_amd_flow_with_depth_prefix = nullptr;
  RecordSharedGuidesDx12Fn record_shared_guides = nullptr;
  ReadDepthCoverageDx12Fn read_depth_coverage = nullptr;
  ReadAmdFlowStatusDx12Fn read_amd_flow_status = nullptr;
  QueryAmdFlowCompletionDx12Fn query_amd_flow_completion = nullptr;
  CommitDx12Fn commit = nullptr;
  EnableCameraDx12Fn enable_camera = nullptr;
  EnableCameraWithDeviceIdentityDx12Fn enable_camera_with_device_identity = nullptr;
  EnableCameraWithDepthDomainDx12Fn enable_camera_with_depth_domain = nullptr;
  ReadCameraDx12Fn read_camera = nullptr;
  ReadCameraWithStatusDx12Fn read_camera_with_status = nullptr;
  ReadCameraWithDeviceDepthDx12Fn read_camera_with_device_depth = nullptr;
  ReadCameraSamplesDx12Fn read_camera_samples = nullptr;
  DiscardCameraDx12Fn discard_camera = nullptr;
  DestroyDx12Fn destroy = nullptr;
  temporal_dxgi::WindowFunctions window;
  bool (*accepted_output_dxgi)(IDXGISwapChain4*, HWND, uint64_t, bool, double*) noexcept = nullptr;
  double (*read_displayed_sample_dxgi)(IDXGISwapChain4*, HWND, uint64_t, int64_t*) noexcept = nullptr;
  ffx_pacing::Result (*apply_ffx_pacing_dxgi)(IDXGISwapChain4*, uint64_t, const ffx_pacing::Settings*, ffx_pacing::Receipt*) noexcept = nullptr;
  ffx_pacing::Result (*apply_ffx_pacing_vk)(void*, uint64_t, const ffx_pacing::Settings*, ffx_pacing::Receipt*) noexcept = nullptr;
  temporal_dxgi::CreateFrontendDx12Fn create_frontend12 = nullptr;
  CreateFrontendDx11Fn create_frontend11 = nullptr;
  CreateConfiguredFrontendDx11Fn create_configured_frontend11 = nullptr;
  CreateConfiguredFrontendWithReceiptDx11Fn create_configured_frontend_with_receipt11 = nullptr;
  CapturePreEffectsFrontendDx11Fn capture_pre_effects11 = nullptr;
  CapturePreEffectsWithReaderDx11Fn capture_pre_effects_with_reader11 = nullptr;
  CaptureHostGuiFrontendDx11Fn capture_host_gui11 = nullptr;
  CaptureHostGuiWithDeviceIdentityFrontendDx11Fn capture_host_gui_with_device_identity11 = nullptr;
  ObserveHostGuiFrontendDx11Fn observe_host_gui11 = nullptr;
  temporal_dxgi::ObserveHostGuiDx12Fn observe_host_gui12 = nullptr;
  temporal_dxgi::PublishHostGuiDx12Fn publish_host_gui12 = nullptr;
  using OwnsFrontend = bool (*)(const IDXGISwapChain4*) noexcept;
  OwnsFrontend owns_frontend11 = nullptr;
  OwnsFrontend owns_frontend12 = nullptr;
  using ClearFrontends = void (*)(const void*) noexcept;
  ClearFrontends clear_frontends11 = nullptr;
  ClearFrontends clear_frontends12 = nullptr;
  void (*retain_frontend_module)() noexcept = nullptr;
  std::filesystem::path assets;

  ~Module() {
    if (image != nullptr && !process_termination_started.load(std::memory_order_relaxed)) FreeLibrary(image);
  }
};

enum class CompanionStatus : uint8_t { NOT_CHECKED, MISSING_OR_INCOMPATIBLE, LOAD_FAILED, READY };
struct Modules {
  std::shared_mutex mutex;
  std::shared_ptr<Module> current;
  CompanionStatus status = CompanionStatus::NOT_CHECKED;
};
inline Modules modules;

// Called at device creation, outside the frame-recording path. The worker
// loads its model; Record never searches files or starts a download.
inline void Load() {
  std::unique_lock lock(modules.mutex);
  if (modules.current != nullptr) return;
  modules.status = CompanionStatus::LOAD_FAILED;
  auto candidate = std::make_shared<Module>();
  HMODULE self = nullptr;
  std::wstring file(32768, L'\0');
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&modules), &self)) return;
  const auto length = GetModuleFileNameW(self, file.data(), static_cast<DWORD>(file.size()));
  if (length == 0 || length >= file.size()) return;
  file.resize(length);
  const auto directory = std::filesystem::path(file).parent_path();
  candidate->assets = directory / L"nexus-temporal";
  candidate->image = LoadLibraryExW((candidate->assets / L"nexus-temporal.dll").c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (candidate->image == nullptr) {
    const auto error = GetLastError();
    if (error == ERROR_MOD_NOT_FOUND || error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
        || error == ERROR_BAD_EXE_FORMAT || error == ERROR_DLL_NOT_FOUND || error == ERROR_PROC_NOT_FOUND) {
      modules.status = CompanionStatus::MISSING_OR_INCOMPATIBLE;
    }
    return;
  }
  candidate->create = reinterpret_cast<CreateDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalCreateDx12"));
  candidate->record = reinterpret_cast<RecordDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalRecordDx12"));
  candidate->record_motion_source = reinterpret_cast<RecordWithMotionSourceDx12Fn>(
      GetProcAddress(candidate->image, "NexusTemporalRecordWithMotionSourceDx12"));
  candidate->commit = reinterpret_cast<CommitDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalCommitDx12"));
  candidate->enable_camera = reinterpret_cast<EnableCameraDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalEnableCameraDx12"));
  candidate->read_camera = reinterpret_cast<ReadCameraDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalReadCameraDx12"));
  candidate->discard_camera = reinterpret_cast<DiscardCameraDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalDiscardCameraDx12"));
  candidate->destroy = reinterpret_cast<DestroyDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalDestroyDx12"));
  const auto symbol = [&](const char* name) { return GetProcAddress(candidate->image, name); };
  candidate->enable_standalone_estimate = reinterpret_cast<EnableStandaloneEstimateDx12Fn>(
      symbol("NexusTemporalEnableStandaloneEstimateDx12"));
  candidate->enqueue_standalone_estimate = reinterpret_cast<EnqueueStandaloneEstimateDx12Fn>(
      symbol("NexusTemporalEnqueueStandaloneEstimateDx12"));
  candidate->enable_camera_with_device_identity = reinterpret_cast<EnableCameraWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalEnableCameraWithDeviceIdentityDx12"));
  candidate->enable_camera_with_depth_domain = reinterpret_cast<EnableCameraWithDepthDomainDx12Fn>(
      symbol("NexusTemporalEnableCameraWithDepthDomainDx12"));
  candidate->read_camera_with_status = reinterpret_cast<ReadCameraWithStatusDx12Fn>(symbol("NexusTemporalReadCameraWithStatusDx12"));
  candidate->read_camera_with_device_depth = reinterpret_cast<ReadCameraWithDeviceDepthDx12Fn>(
      symbol("NexusTemporalReadCameraWithDeviceDepthDx12"));
  candidate->read_camera_samples = reinterpret_cast<ReadCameraSamplesDx12Fn>(symbol("NexusTemporalReadCameraSamplesDx12"));
  candidate->stage_nvof = reinterpret_cast<StageNvofDx12Fn>(symbol("NexusTemporalStageNvofDx12"));
  candidate->stage_nvof_tuned = reinterpret_cast<StageNvofTunedDx12Fn>(symbol("NexusTemporalStageNvofTunedDx12"));
  candidate->stage_nvof_analysis = reinterpret_cast<StageNvofWithAnalysisDx12Fn>(symbol("NexusTemporalStageNvofWithAnalysisDx12"));
  candidate->stage_nvof_with_identity = reinterpret_cast<StageNvofWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalStageNvofWithDeviceIdentityDx12"));
  candidate->discard_nvof = reinterpret_cast<DiscardNvofDx12Fn>(symbol("NexusTemporalDiscardNvofDx12"));
  candidate->stage_media = reinterpret_cast<StageMediaDx12Fn>(symbol("NexusTemporalStageMediaDx12"));
  candidate->record_media = reinterpret_cast<RecordMediaDx12Fn>(symbol("NexusTemporalRecordMediaDx12"));
  candidate->retire_media = reinterpret_cast<RetireMediaDx12Fn>(symbol("NexusTemporalRetireMediaDx12"));
  candidate->read_amd_flow_status = reinterpret_cast<ReadAmdFlowStatusDx12Fn>(symbol("NexusTemporalReadAmdFlowStatusDx12"));
  candidate->query_amd_flow_completion = reinterpret_cast<QueryAmdFlowCompletionDx12Fn>(
      symbol("NexusTemporalQueryAmdFlowCompletionDx12"));
  if (candidate->query_amd_flow_completion != nullptr) {
    candidate->record_amd_flow = reinterpret_cast<RecordAmdFlowDx12Fn>(symbol("NexusTemporalRecordAmdFlowV2Dx12"));
    candidate->record_amd_flow_with_depth_prefix = reinterpret_cast<RecordAmdFlowWithDepthPrefixDx12Fn>(
        symbol("NexusTemporalRecordAmdFlowWithDepthPrefixDx12"));
    candidate->record_shared_guides = reinterpret_cast<RecordSharedGuidesDx12Fn>(
        symbol("NexusTemporalRecordSharedGuidesDx12"));
    candidate->read_depth_coverage = reinterpret_cast<ReadDepthCoverageDx12Fn>(symbol("NexusTemporalReadDepthCoverageDx12"));
  }
  candidate->window = {
      .create = reinterpret_cast<CreateWindowDx12Fn>(symbol("NexusTemporalCreateWindowDx12")),
      .prepare = reinterpret_cast<PrepareWindowDx12Fn>(symbol("NexusTemporalPrepareWindowDx12")),
      .disable = reinterpret_cast<DisableWindowDx12Fn>(symbol("NexusTemporalDisableWindowDx12")),
      .observe_present = reinterpret_cast<ObserveWindowPresentDx12Fn>(symbol("NexusTemporalObserveWindowPresentDx12")),
      .begin_resize = reinterpret_cast<BeginWindowResizeDx12Fn>(symbol("NexusTemporalBeginWindowResizeDx12")),
      .end_resize = reinterpret_cast<EndWindowResizeDx12Fn>(symbol("NexusTemporalEndWindowResizeDx12")),
      .query = reinterpret_cast<QueryWindowDx12Fn>(symbol("NexusTemporalQueryWindowDx12")),
      .destroy = reinterpret_cast<DestroyWindowDx12Fn>(symbol("NexusTemporalDestroyWindowDx12")),
      .present = reinterpret_cast<PresentWindowDx12Fn>(symbol("NexusTemporalPresentWindowDx12"))};
  candidate->accepted_output_dxgi = reinterpret_cast<decltype(Module::accepted_output_dxgi)>(symbol("NexusTemporalAcceptedOutputDxgi"));
  candidate->read_displayed_sample_dxgi = reinterpret_cast<decltype(Module::read_displayed_sample_dxgi)>(
      symbol("NexusTemporalReadDisplayedSampleDxgi"));
  candidate->apply_ffx_pacing_dxgi = reinterpret_cast<decltype(Module::apply_ffx_pacing_dxgi)>(symbol("NexusTemporalApplyFfxPacingDxgi"));
  candidate->apply_ffx_pacing_vk = reinterpret_cast<decltype(Module::apply_ffx_pacing_vk)>(symbol("NexusTemporalApplyFfxPacingVulkan"));
  candidate->create_frontend11 = reinterpret_cast<CreateFrontendDx11Fn>(symbol("NexusTemporalCreateFrontendDx11"));
  candidate->create_configured_frontend11 = reinterpret_cast<CreateConfiguredFrontendDx11Fn>(symbol("NexusTemporalCreateConfiguredFrontendDx11"));
  candidate->create_configured_frontend_with_receipt11 = reinterpret_cast<CreateConfiguredFrontendWithReceiptDx11Fn>(
      symbol("NexusTemporalCreateConfiguredFrontendWithReceiptDx11"));
  candidate->capture_pre_effects11 = reinterpret_cast<CapturePreEffectsFrontendDx11Fn>(
      symbol("NexusTemporalCapturePreEffectsFrontendDx11"));
  candidate->capture_pre_effects_with_reader11 = reinterpret_cast<CapturePreEffectsWithReaderDx11Fn>(
      symbol("NexusTemporalCapturePreEffectsWithReaderDx11"));
  candidate->capture_host_gui11 = reinterpret_cast<CaptureHostGuiFrontendDx11Fn>(
      symbol("NexusTemporalCaptureHostGuiFrontendDx11"));
  candidate->capture_host_gui_with_device_identity11 = reinterpret_cast<CaptureHostGuiWithDeviceIdentityFrontendDx11Fn>(
      symbol("NexusTemporalCaptureHostGuiWithDeviceIdentityFrontendDx11"));
  candidate->observe_host_gui11 = reinterpret_cast<ObserveHostGuiFrontendDx11Fn>(
      symbol("NexusTemporalObserveHostGuiFrontendDx11"));
  candidate->observe_host_gui12 = reinterpret_cast<temporal_dxgi::ObserveHostGuiDx12Fn>(
      symbol("NexusTemporalObserveHostGuiFrontendDx12"));
  candidate->publish_host_gui12 = reinterpret_cast<temporal_dxgi::PublishHostGuiDx12Fn>(
      symbol("NexusTemporalPublishHostGuiFrontendDx12"));
  candidate->create_frontend12 = reinterpret_cast<temporal_dxgi::CreateFrontendDx12Fn>(symbol("NexusTemporalCreateFrontendDx12"));
  candidate->owns_frontend11 = reinterpret_cast<Module::OwnsFrontend>(symbol("NexusTemporalOwnsFrontendDx11"));
  candidate->owns_frontend12 = reinterpret_cast<Module::OwnsFrontend>(symbol("NexusTemporalOwnsFrontendDx12"));
  candidate->clear_frontends11 = reinterpret_cast<Module::ClearFrontends>(symbol("NexusTemporalClearAllFrontendsDx11"));
  candidate->clear_frontends12 = reinterpret_cast<Module::ClearFrontends>(symbol("NexusTemporalClearAllFrontendsDx12"));
  candidate->retain_frontend_module = reinterpret_cast<decltype(Module::retain_frontend_module)>(
      symbol("NexusTemporalRetainFrontendModule"));
  if (candidate->create && candidate->record && candidate->commit && candidate->destroy) {
    modules.current = std::move(candidate);
    modules.status = CompanionStatus::READY;
  } else {
    modules.status = CompanionStatus::MISSING_OR_INCOMPATIBLE;
  }
}

inline void RefreshAmdFlowReceipt(AmdFlowReceiptDx12* receipt) noexcept {
  const bool pending = receipt->actual == AmdFlowRefinement::PENDING;
  if (receipt->product_id == 0) {
    ApplyAmdFlowObservation(receipt, AmdFlowCompletionState::UNAVAILABLE, {});
    return;
  }
  if (!pending && receipt->write_status != AmdFlowWriteStatus::UNKNOWN) return;
  std::shared_ptr<Module> module;
  {
    const std::shared_lock lock(modules.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    module = modules.current;
  }
  if (module != nullptr && module->query_amd_flow_completion != nullptr) {
    AmdFlowCompletionDx12 completion;
    const auto state = module->query_amd_flow_completion(receipt->product_id, &completion);
    ApplyAmdFlowObservation(receipt, state, completion);
  } else if (pending) {
    ApplyAmdFlowObservation(receipt, AmdFlowCompletionState::UNAVAILABLE, {});
  } else if (module != nullptr && module->read_amd_flow_status != nullptr) {
    receipt->write_status = module->read_amd_flow_status(receipt->product_id);
  }
}

struct Dx12Context {
  std::shared_ptr<Module> module;
  void* native = nullptr;
  ID3D12Device* device = nullptr;
  uint32_t width = 0, height = 0, depth_width = 0, depth_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool estimates_depth = true;
  bool normalizes_depth = false;
  bool splits_current_depth = false;
  AnalysisExtent analysis, requested_analysis;

  Dx12Context(ID3D12Device* face, uint32_t source_width, uint32_t source_height, DXGI_FORMAT source_format, Shader shader, uint32_t guide_width = 0, uint32_t guide_height = 0,
              bool can_estimate_depth = true, bool exports_native_depth = false, bool body_only = false,
              AmdAnalysisSettings settings = {}, AnalysisExtent active = {})
      : device(face), width(source_width), height(source_height), depth_width(guide_width != 0 ? guide_width : source_width), depth_height(guide_height != 0 ? guide_height : source_height), format(source_format), estimates_depth(can_estimate_depth), normalizes_depth(exports_native_depth), analysis(AmdAnalysisExtent(width, height, settings, active)), requested_analysis(analysis) {
    {
      std::shared_lock lock(modules.mutex);
      module = modules.current;
    }
    if (module == nullptr) return;
    // Analysis has the same aspect ratio. The full source grid is preserved
    // independently for guides and for the player's untouched HDR color.
    CreateDx12 info{.device = face, .width = width, .height = height,
        .analysis_width = analysis.width, .analysis_height = analysis.height, .format = format, .depth_width = depth_width, .depth_height = depth_height, .guides_shader = shader, .asset_directory = module->assets.c_str(), .estimate_depth = estimates_depth, .normalize_native_depth = normalizes_depth, .body_only = body_only};
    if (module->create(&info, &native) != Result::READY) {
      const auto standard = AmdAnalysisExtent(width, height);
      if (analysis != standard) {
        analysis = standard;
        info.analysis_width = standard.width;
        info.analysis_height = standard.height;
        module->create(&info, &native);
      }
    }
  }

  NvofOutcomeDx12 StageNvof(const FrameDx12& frame, ID3D12CommandQueue* queue,
                            const NvofOptionDx12& option, ID3D12Fence* available = nullptr, uint64_t value = 0,
                            NvofSettingsReceiptDx12* settings = nullptr) {
    NvofOutcomeDx12 outcome;
    if (!option) return outcome;
    if (native == nullptr || module->discard_nvof == nullptr
        || (module->stage_nvof == nullptr && module->stage_nvof_tuned == nullptr)) {
      return {.result = Result::UNSUPPORTED, .reason = "nvof_companion_unavailable"};
    }
    const StageNvofDx12 stage{.source = &frame, .queue = queue, .source_fence = available, .source_value = value,
                            .shader = option.shader, .quality = option.quality};
    return DispatchNvofStage(native, module->stage_nvof, module->stage_nvof_tuned, module->stage_nvof_analysis,
        stage, option, {.width = width, .height = height}, settings,
        module->stage_nvof_with_identity, NATIVE_DEVICE_IDENTITY);
  }

  void DiscardNvof(const FrameDx12& frame) {
    if (native != nullptr && module->discard_nvof != nullptr) {
      module->discard_nvof(native, &frame);
    }
  }

  void EnableCamera(const Shader& tracking, const Shader* depth_domain = nullptr) const {
    if (native == nullptr) return;
    if (depth_domain != nullptr && module->enable_camera_with_depth_domain != nullptr) {
      module->enable_camera_with_depth_domain(native, &tracking, depth_domain, NATIVE_DEVICE_IDENTITY);
    } else if (module->enable_camera_with_device_identity != nullptr) {
      module->enable_camera_with_device_identity(native, &tracking, NATIVE_DEVICE_IDENTITY);
    } else if (module->enable_camera != nullptr) {
      module->enable_camera(native, &tracking);
    }
  }

  Result Record(FrameDx12 frame, OutputDx12* output, const MediaTicketDx12* media = nullptr,
                MotionSourceDx12* motion_source = nullptr, AmdFlowRefinement refinement = AmdFlowRefinement::STANDARD,
                AmdFlowReceiptDx12* receipt = nullptr, StandaloneDepthPrefixDx12* depth_prefix = nullptr,
                std::optional<DepthPolicy> depth_policy = std::nullopt) {
    if (motion_source != nullptr) {
      *motion_source = MotionSourceDx12::UNAVAILABLE;
    }
    if (receipt != nullptr) {
      *receipt = {};
    }
    if (native == nullptr) return Result::UNSUPPORTED;
    const bool body_only = frame.media_body.sample != 0;
    const auto* ticket = (media != nullptr && media->sample != 0 ? media : nullptr);
    if (depth_policy && *depth_policy != DepthPolicy::INTERMITTENT && module->record_shared_guides == nullptr) {
      frame.want_estimated_depth = false;
    }
    const bool shared_guides = depth_policy.has_value() && module->record_shared_guides != nullptr && ticket == nullptr;
    if (!body_only && (shared_guides || module->record_amd_flow != nullptr)) {
      MotionSourceDx12 local_source;
      AmdFlowReceiptDx12 local_receipt;
      auto* recorded_source = (motion_source != nullptr ? motion_source : &local_source);
      auto* recorded_receipt = (receipt != nullptr ? receipt : &local_receipt);
      Result result;
      if (shared_guides) {
        result = module->record_shared_guides(native, &frame, refinement, output,
                                               recorded_source, recorded_receipt, depth_prefix, *depth_policy);
      } else if (depth_prefix != nullptr && ticket == nullptr && module->record_amd_flow_with_depth_prefix != nullptr) {
        result = module->record_amd_flow_with_depth_prefix(native, &frame, refinement, output,
                                                          recorded_source, recorded_receipt, depth_prefix);
      } else {
        result = module->record_amd_flow(native, &frame, ticket, refinement, output, recorded_source, recorded_receipt);
      }
      if (analysis != requested_analysis && *recorded_source == MotionSourceDx12::AMD_ESTIMATED
          && recorded_receipt->fallback == AmdFlowFallback::NONE) {
        recorded_receipt->fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
      }
      return result;
    }
    if (ticket != nullptr && module->record_media != nullptr) {
      return module->record_media(native, &frame, ticket, output);
    }
    if (motion_source != nullptr && module->record_motion_source != nullptr) {
      const auto result = module->record_motion_source(native, &frame, output, motion_source);
      if (!body_only && receipt != nullptr && *motion_source == MotionSourceDx12::AMD_ESTIMATED) {
        auto fallback = (refinement == AmdFlowRefinement::HIGH ? AmdFlowFallback::COMPANION_UNAVAILABLE : AmdFlowFallback::NONE);
        if (analysis != requested_analysis) {
          fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
        }
        *receipt = {.requested = refinement, .fallback = fallback,
                    .source_generation = output->source_generation, .source_sequence = output->source_sequence,
                    .grid = analysis};
      }
      return result;
    }
    return module->record(native, &frame, output);
  }

  ~Dx12Context() {
    if (native != nullptr && !process_termination_started.load(std::memory_order_relaxed)) module->destroy(native);
  }
};

// The producer's guide delivery is not an observation that a later stage
// took its vectors. Keep this separately on the consumer's output owner.
struct MotionUseReceipt {
  std::optional<MotionSourceDx12> source;
  int64_t observed_ns = 0;
  uint64_t configuration = 0;
  AmdAnalysisUse amd_analysis;

  std::optional<MotionSourceDx12> Read(int64_t now, uint64_t current_configuration) const {
    if (configuration != current_configuration || observed_ns <= 0 || now < observed_ns
        || now - observed_ns > 750'000'000) return std::nullopt;
    return source;
  }
};

struct Delivery {
  std::shared_ptr<Dx12Context> context;
  OutputDx12 guides;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  // True after actual NR color was submitted, including a partial group.
  bool edited = false;
  bool nr_used_estimated_guides = false;
  bool native_depth = false;
  bool native_depth_inverted = true;
  bool native_depth_convention_known = false;
  uintptr_t native_depth_source = 0;
  bool reset = false;
  NvofOutcomeDx12 nvof;
  NvofSettingsReceiptDx12 nvof_settings;
  MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
  bool standalone_estimate_requested = false;
  StandaloneEstimatedGuidesDx12 standalone_estimate;
  Microsoft::WRL::ComPtr<ID3D12Fence> standalone_depth_fence;
  uint64_t standalone_depth_value = 0;
  std::optional<DepthPolicy> depth_policy;
  AmdAnalysisUse amd_analysis;

  bool HasGuides(uint64_t generation, uint64_t sequence) const {
    return fence != nullptr && value != 0 && guides.source_generation == generation
           && guides.source_sequence == sequence;
  }

  DepthCoverage ReadDepthCoverage() const {
    if (!guides.depth_ready) return DepthCoverage::UNAVAILABLE;
    if (native_depth || depth_policy == DepthPolicy::FIXED_PLANE || !depth_policy.has_value()) return DepthCoverage::FULL;
    if (context == nullptr || context->native == nullptr || context->module->read_depth_coverage == nullptr) {
      return DepthCoverage::UNAVAILABLE;
    }
    return context->module->read_depth_coverage(context->native, &guides,
        standalone_depth_fence != nullptr ? standalone_depth_fence.Get() : fence.Get(),
        standalone_depth_fence != nullptr ? standalone_depth_value : value);
  }
};

// An optional, actual consumer on the producer's one-shot direct list.
// The resulting color is not published until the owner's real queue Signal.
struct SceneEditDx12 {
  void* context = nullptr;
  bool (*record)(void*, ID3D12CommandQueue*, const FrameDx12&,
                 const OutputDx12&, MotionSourceDx12) noexcept = nullptr;
  void (*settle)(void*, bool submitted, ID3D12Fence*, uint64_t) noexcept = nullptr;
};

struct GuideSubmission {
  struct ReadPoint {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;

    explicit operator bool() const { return fence != nullptr && value != 0; }
  };

  struct SourceVersion {
    uint64_t generation = 0, sequence = 0;
    uintptr_t color = 0, writer = 0;
    uint64_t write_value = 0;
    DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_CUSTOM;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    bool operator==(const SourceVersion&) const = default;
  };

  SourceVersion claimed_source;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> depth_queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> packed_depth_fence;
  bool tried_depth_queue = false;
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    std::shared_ptr<Dx12Context> source;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> inputs;
    Microsoft::WRL::ComPtr<ID3D12Fence> input_fence;
    SubmittedDx12 pending_commit;
    uint64_t fence_value = 0;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> pack_allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> pack_commands;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> in_flight_depth_queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> depth_input_fence;
    ReadPoint depth_done;
    bool depth_unfenced = false;
    Microsoft::WRL::ComPtr<ID3D12Device> retirement_device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> retirement_queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> retirement_fence;
    bool retirement_needs_signal = false;
    std::unique_ptr<Slot> next_retired;

    bool SignalTail(ID3D12CommandQueue* queue, ID3D12Fence* fence) noexcept {
      if (FAILED(queue->Signal(fence, fence_value))) return false;
      if (pending_commit.value != 0) {
        source->module->commit(source->native, &pending_commit);
        pending_commit = {};
      }
      return true;
    }

    bool SealDepth() noexcept {
      if (!depth_unfenced) return true;
      if (FAILED(in_flight_depth_queue->Signal(depth_done.fence.Get(), depth_done.value))) return false;
      depth_unfenced = false;
      return true;
    }

    bool DepthRetired() const noexcept {
      return !depth_done || (!depth_unfenced && depth_done.fence->GetCompletedValue() >= depth_done.value);
    }

    void ClearDepth() noexcept {
      depth_done.value = 0;
      depth_unfenced = false;
      depth_input_fence.Reset();
      in_flight_depth_queue.Reset();
    }
  };
  std::array<std::unique_ptr<Slot>, RING_SIZE> slots;
  uint64_t submitted = 0, signaled = 0;

  GuideSubmission() = default;
  GuideSubmission(const GuideSubmission&) = delete;
  GuideSubmission& operator=(const GuideSubmission&) = delete;

  GuideSubmission(GuideSubmission&& other) noexcept { Swap(other); }

  GuideSubmission& operator=(GuideSubmission&& other) noexcept {
    if (this == &other) return *this;
    GuideSubmission retired;
    retired.Swap(*this);
    Swap(other);
    return *this;
  }

  ~GuideSubmission() {
    WaitForRetirement();
    if (fence == nullptr) return;
    const auto completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX || FAILED(device->GetDeviceRemovedReason())) return;
    // Move the existing slot ownership. The destructor need not allocate
    // to keep an unfenced Execute and its producer alive.
    std::unique_ptr<Slot> pending;
    for (auto& slot : slots) {
      if (slot != nullptr && (slot->fence_value > std::min(completed, signaled) || !slot->DepthRetired())) {
        slot->retirement_device = device;
        slot->retirement_queue = queue;
        slot->retirement_fence = fence;
        slot->retirement_needs_signal = slot->fence_value > signaled;
        slot->next_retired = std::move(pending);
        pending = std::move(slot);
      }
    }
    KeepRetired(std::move(pending));
  }

  static void CollectRetired() noexcept {
    std::unique_ptr<Slot> retired;
    {
      std::unique_lock lock(retired_mutex_);
      retired = std::move(retired_slots_);
    }
    std::unique_ptr<Slot> pending;
    // Drivers and producer destruction can call back into the host.
    while (retired != nullptr) {
      auto slot = std::move(retired);
      retired = std::move(slot->next_retired);
      auto completed = slot->retirement_fence->GetCompletedValue();
      if (completed == UINT64_MAX || FAILED(slot->retirement_device->GetDeviceRemovedReason())) continue;
      if (slot->retirement_needs_signal && slot->SignalTail(slot->retirement_queue.Get(), slot->retirement_fence.Get())) {
        slot->retirement_needs_signal = false;
        completed = slot->retirement_fence->GetCompletedValue();
      }
      slot->SealDepth();
      if (!slot->retirement_needs_signal && completed >= slot->fence_value && slot->DepthRetired()) continue;
      slot->next_retired = std::move(pending);
      pending = std::move(slot);
    }
    KeepRetired(std::move(pending));
  }

  static void AbandonRetirementsAtProcessExit() noexcept {
    // The process owns the remaining queue and SDK references after its worker
    // threads have stopped. Releasing them from CRT detach would call the driver.
    (void)retired_slots_.release();
  }

  void WaitForRetirement() {
    if (fence == nullptr) return;
    SealTail();
    // A reserved read point may still lack a real queue Signal.
    if (const auto completed = fence->GetCompletedValue(); completed != UINT64_MAX && completed < signaled) {
      fence->SetEventOnCompletion(signaled, nullptr);
    }
    for (const auto& slot : slots) {
      if (slot != nullptr && slot->SealDepth() && !slot->DepthRetired()) {
        slot->depth_done.fence->SetEventOnCompletion(slot->depth_done.value, nullptr);
      }
    }
  }

  void RetireCompleted(Delivery* delivery) {
    if (fence == nullptr) return;
    SealTail();
    const auto completed = fence->GetCompletedValue();
    for (auto& slot : slots) {
      if (slot != nullptr && (completed == UINT64_MAX
          || (slot->fence_value <= std::min(completed, signaled) && slot->SealDepth() && slot->DepthRetired()))) {
        slot->source.reset();
        slot->inputs = {};
        slot->input_fence.Reset();
        slot->pending_commit = {};
        slot->fence_value = 0;
        slot->ClearDepth();
      }
    }
    if (delivery != nullptr && delivery->fence.Get() == fence.Get() && completed >= delivery->value
        && (delivery->standalone_depth_fence == nullptr
            || delivery->standalone_depth_fence->GetCompletedValue() >= delivery->standalone_depth_value)) {
      *delivery = {};
    }
  }

  bool Submit(ID3D12CommandQueue* owner, FrameDx12 frame, Shader shader, Delivery* delivery,
              ID3D12Fence* input_fence = nullptr, uint64_t input_value = 0,
              const MediaTicketDx12* media = nullptr, const NvofOptionDx12& nvof = {},
              const Shader* camera = nullptr, const SceneEditDx12* edit = nullptr,
              AmdAnalysisSettings amd_settings = {}, const Shader* camera_depth_domain = nullptr,
              ReadPoint* read_point = nullptr, bool standalone_estimate = false, bool split_estimated_depth = false,
              std::optional<DepthPolicy> depth_policy = std::nullopt) {
    if (read_point != nullptr) *read_point = {};
    if (owner == nullptr || frame.color == nullptr || delivery == nullptr) return false;
    CollectRetired();
    if (queue != nullptr && queue.Get() != owner) {
      RetireCompleted(delivery);
      const auto completed = fence->GetCompletedValue();
      if (completed != UINT64_MAX && (signaled != submitted || completed < submitted
          || std::ranges::any_of(slots, [](const auto& slot) { return slot != nullptr && !slot->DepthRetired(); }))) {
        return false;
      }
      slots = {};
      fence.Reset();
      depth_queue.Reset();
      packed_depth_fence.Reset();
      tried_depth_queue = false;
      queue.Reset();
      device.Reset();
      submitted = signaled = 0;
      claimed_source = {};
    }
    if (queue == nullptr) {
      if (FAILED(owner->GetDevice(IID_PPV_ARGS(&device)))) return false;
      auto* native_device = device.Get();
      if (renodx::utils::directx::NativeFromReShadeProxy(&native_device)) {
        device = native_device;
      }
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
      queue = owner;
    }
    if (!SealTail()) return false;
    const auto completed = fence->GetCompletedValue();
    const bool body_only = frame.media_body.sample != 0;
    const bool confirmed_media = media != nullptr && media->sample != 0;
    if (confirmed_media) {
      depth_policy.reset();
    }
    if (depth_policy.has_value() && !body_only) {
      const SourceVersion source{.generation = frame.source_generation, .sequence = frame.source_sequence,
          .color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(frame.color)),
          .writer = reinterpret_cast<uintptr_t>(input_fence), .write_value = input_value, .color_space = frame.color_space,
          .x = frame.visible_x, .y = frame.visible_y, .width = frame.visible_width, .height = frame.visible_height};
      if (source == claimed_source) return delivery->HasGuides(source.generation, source.sequence);
      if (source.generation == claimed_source.generation && source.sequence < claimed_source.sequence) return false;
      if (source.generation == claimed_source.generation && source.sequence == claimed_source.sequence) {
        // A newly written S with the same source clock cannot reuse the
        // previous product or its history on the companion.
        *delivery = {};
        frame.reset = true;
      }
      claimed_source = source;
    }
    const bool shared_current = depth_policy == DepthPolicy::EVERY_FRAME
        && frame.want_estimated_depth && frame.native_depth == nullptr;
    const bool request_split = split_estimated_depth && !body_only && !nvof && !confirmed_media
        && edit == nullptr && input_fence != nullptr && input_value != 0;
    bool prefer_split = false;
    if (request_split) {
      std::shared_ptr<Module> module;
      if (delivery->context != nullptr) {
        module = delivery->context->module;
      } else {
        std::shared_lock lock(modules.mutex);
        module = modules.current;
      }
      prefer_split = module != nullptr && module->record_amd_flow_with_depth_prefix != nullptr && OpenDepthQueue();
    }
    auto& ring_slot = slots[submitted % slots.size()];
    if (completed == UINT64_MAX || (ring_slot != nullptr && completed < ring_slot->fence_value)) return false;
    if (ring_slot != nullptr && (!ring_slot->SealDepth() || !ring_slot->DepthRetired())) {
      if (prefer_split || ring_slot->source == nullptr || !ring_slot->source->splits_current_depth) return false;
      // The DIRECT lane can resume with a fresh slot while the former
      // compute lane retains the resources of its unfinished estimate.
      ring_slot->retirement_device = device;
      ring_slot->retirement_queue = queue;
      ring_slot->retirement_fence = fence;
      KeepRetired(std::move(ring_slot));
    }
    if (ring_slot == nullptr) {
      auto created = std::make_unique<Slot>();
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&created->allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, created->allocator.Get(),
                                              nullptr, IID_PPV_ARGS(&created->commands)))
          || FAILED(created->commands->Close())) return false;
      ring_slot = std::move(created);
    }
    auto& slot = *ring_slot;
    slot.ClearDepth();
    if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return false;
    const auto desc = frame.color->GetDesc();
    const auto& current = delivery->context;
    const auto settings = (body_only ? AmdAnalysisSettings{} : amd_settings);
    const auto active = AnalysisSourceExtent(static_cast<uint32_t>(desc.Width), desc.Height,
        frame.visible_x, frame.visible_y, frame.visible_width, frame.visible_height);
    const auto analysis = AmdAnalysisExtent(static_cast<uint32_t>(desc.Width), desc.Height, settings, active);
    if (current == nullptr || current->width != desc.Width || current->height != desc.Height
        || current->format != desc.Format || current->device != device.Get() || current->requested_analysis != analysis
        || current->splits_current_depth != prefer_split) {
      delivery->context = std::make_shared<Dx12Context>(device.Get(), static_cast<uint32_t>(desc.Width),
                                                        desc.Height, desc.Format, shader, 0, 0, !body_only, !body_only, body_only, settings, active);
      delivery->context->splits_current_depth = prefer_split;
    }
    auto producer = delivery->context;
    if (camera != nullptr && !body_only) producer->EnableCamera(*camera, camera_depth_domain);
    const bool estimate_available = producer->native != nullptr
        && (depth_policy.has_value() ? shared_current && producer->module->record_shared_guides != nullptr : standalone_estimate)
        && producer->module->enable_standalone_estimate != nullptr && producer->module->enqueue_standalone_estimate != nullptr;
    const auto value = submitted + 1;
    StandaloneDepthPrefixDx12 prefix;
    if (estimate_available && prefer_split && producer->module->record_amd_flow != nullptr
        && producer->module->record_amd_flow_with_depth_prefix != nullptr && OpenDepthPrefix(slot)) {
      prefix = {.commands = slot.pack_commands.Get(), .owner = queue.Get(), .compute = depth_queue.Get(),
                .depth_fence = slot.depth_done.fence.Get(), .depth_value = value};
    } else if (estimate_available && shared_current) {
      prefix.owner = queue.Get();
    } else if (estimate_available) {
      producer->module->enable_standalone_estimate(producer->native, queue.Get());
    }
    frame.commands = slot.commands.Get();
    frame.slot = static_cast<uint32_t>(submitted % slots.size());
    NvofSettingsReceiptDx12 nvof_settings;
    const auto nvof_outcome = (nvof && !body_only ? producer->StageNvof(frame, queue.Get(), nvof, input_fence, input_value, &nvof_settings)
                                                 : NvofOutcomeDx12{});
    const auto discard_pending = [&] {
      if (camera != nullptr && !body_only && producer->module->discard_camera != nullptr) {
        producer->module->discard_camera(producer->native, &frame);
      }
      if (nvof && !body_only) {
        // Staging can have submitted its own snapshot even when the main
        // list was rejected. Leave its owner to drain the actual GPU use.
        producer->DiscardNvof(frame);
      }
      delivery->context.reset();
    };
    OutputDx12 output;
    MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
    AmdFlowReceiptDx12 amd_flow;
    const auto result = producer->Record(frame, &output, media, &motion_source, settings.refinement, &amd_flow,
                                        prefix.owner != nullptr ? &prefix : nullptr, depth_policy);
    const bool valid_record = (result == Result::READY || result == Result::WARMING);
    const bool claimed_edit = valid_record && edit != nullptr && edit->record != nullptr && edit->settle != nullptr
                              && edit->record(edit->context, owner, frame, output, motion_source);
    const auto prefix_close = prefix.commands != nullptr ? prefix.commands->Close() : S_OK;
    if (FAILED(slot.commands->Close()) || FAILED(prefix_close) || !valid_record) {
      if (claimed_edit) edit->settle(edit->context, false, nullptr, 0);
      discard_pending();
      return false;
    }
    const bool ordered_by_nvof = (nvof_outcome.result == Result::READY || nvof_outcome.result == Result::WARMING);
    if (input_fence != nullptr && !ordered_by_nvof && FAILED(queue->Wait(input_fence, input_value))) {
      if (claimed_edit) edit->settle(edit->context, false, nullptr, 0);
      discard_pending();
      return false;
    }
    slot.source = std::move(producer);
    slot.inputs = {frame.color, frame.native_motion, frame.native_depth};
    slot.input_fence = input_fence;
    StandaloneEstimatedGuidesDx12 estimated_guides;
    ReadPoint depth_ready;
    bool packed_signaled = false;
    if (prefix.recorded) {
      ID3D12CommandList* pack[]{prefix.commands};
      queue->ExecuteCommandLists(1, pack);
      if (prefix.packed) {
        slot.depth_input_fence = packed_depth_fence;
        packed_signaled = SUCCEEDED(queue->Signal(slot.depth_input_fence.Get(), value));
      }
    }
    ID3D12CommandList* lists[]{slot.commands.Get()};
    queue->ExecuteCommandLists(1, lists);
    if (packed_signaled && SUCCEEDED(depth_queue->Wait(slot.depth_input_fence.Get(), value))) {
      // A failing RunQueued can still enqueue work before reporting the
      // error. Retire the slot on the compute queue in either case.
      slot.in_flight_depth_queue = depth_queue;
      slot.depth_done.value = value;
      slot.depth_unfenced = true;
      const bool produced = slot.source->module->enqueue_standalone_estimate(slot.source->native, &frame, &estimated_guides);
      if (slot.SealDepth() && produced) {
        depth_ready = slot.depth_done;
      } else {
        estimated_guides = {};
      }
    } else if (estimate_available && !prefix.packed && (shared_current || (output.motion_ready
               && (motion_source == MotionSourceDx12::AMD_ESTIMATED || motion_source == MotionSourceDx12::NV_ESTIMATED)))) {
      slot.source->module->enqueue_standalone_estimate(slot.source->native, &frame, &estimated_guides);
    }
    slot.fence_value = ++submitted;
    if (read_point != nullptr) {
      // This receipt covers the exact Execute even if its first Signal fails.
      *read_point = {.fence = fence, .value = submitted};
    }
    const SubmittedDx12 commit{.fence = fence.Get(), .value = submitted, .source_generation = frame.source_generation,
                              .source_sequence = frame.source_sequence, .slot = frame.slot};
    if (!SealTail()) {
      const auto removed = device->GetDeviceRemovedReason();
      const bool recovered = claimed_edit && SUCCEEDED(removed) && SealTail();
      if (claimed_edit && !recovered) {
        // Execute happened. Never describe the recorded write as discarded
        // or recycle the consumer's references without its completion proof.
        edit->settle(edit->context, true, nullptr, 0);
      }
      if (!recovered) {
        if (!body_only) {
          slot.pending_commit = commit;
        }
        delivery->context.reset();
        return false;
      }
    }
    if (claimed_edit) edit->settle(edit->context, true, fence.Get(), submitted);
    if (!body_only) {
      slot.source->module->commit(slot.source->native, &commit);
    }
    if (shared_current && estimated_guides.depth != nullptr) {
      output.depth = estimated_guides.depth;
      output.depth_ready = true;
    }
    const auto adopted_policy = (slot.source->module->record_shared_guides != nullptr ? depth_policy : std::nullopt);
    const bool depth_convention_changed = output.depth_ready && frame.native_depth == nullptr && adopted_policy.has_value()
        && delivery->depth_policy.has_value() && adopted_policy != delivery->depth_policy;
    delivery->guides = output;
    delivery->native_depth = frame.native_depth != nullptr;
    delivery->native_depth_inverted = frame.native_depth_inverted;
    delivery->native_depth_convention_known = frame.native_depth != nullptr;
    delivery->native_depth_source = reinterpret_cast<uintptr_t>(frame.native_depth);
    delivery->reset = frame.reset || depth_convention_changed;
    delivery->nvof = nvof_outcome;
    delivery->nvof_settings = nvof_settings;
    delivery->motion_source = motion_source;
    delivery->standalone_estimate_requested = !depth_policy.has_value() && standalone_estimate;
    delivery->standalone_estimate = estimated_guides;
    delivery->standalone_depth_fence = std::move(depth_ready.fence);
    delivery->standalone_depth_value = depth_ready.value;
    delivery->depth_policy = adopted_policy;
    delivery->amd_analysis = ObserveAmdAnalysis(slot.source->analysis, {.width = slot.source->width, .height = slot.source->height},
                                                frame, motion_source, output, amd_flow);
    delivery->fence = fence;
    delivery->value = submitted;
    return true;
  }

 private:
  bool OpenDepthQueue() {
    if (!tried_depth_queue) {
      tried_depth_queue = true;
      const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE, .NodeMask = queue->GetDesc().NodeMask};
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&packed_depth_fence)))
          || FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&depth_queue)))) return false;
    }
    return depth_queue != nullptr;
  }

  bool OpenDepthPrefix(Slot& slot) {
    if (slot.depth_done.fence == nullptr
        && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&slot.depth_done.fence)))) return false;
    if (slot.pack_commands == nullptr) {
      constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
      Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
      if (FAILED(device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator)))
          || FAILED(device->CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&commands)))
          || FAILED(commands->Close())) return false;
      slot.pack_allocator = std::move(allocator);
      slot.pack_commands = std::move(commands);
    }
    return SUCCEEDED(slot.pack_allocator->Reset())
           && SUCCEEDED(slot.pack_commands->Reset(slot.pack_allocator.Get(), nullptr));
  }

  void Swap(GuideSubmission& other) noexcept {
    std::swap(claimed_source, other.claimed_source);
    device.Swap(other.device);
    queue.Swap(other.queue);
    fence.Swap(other.fence);
    depth_queue.Swap(other.depth_queue);
    packed_depth_fence.Swap(other.packed_depth_fence);
    std::swap(tried_depth_queue, other.tried_depth_queue);
    slots.swap(other.slots);
    std::swap(submitted, other.submitted);
    std::swap(signaled, other.signaled);
  }

  bool SealTail() {
    if (signaled == submitted) return true;
    if (!slots[(submitted - 1) % slots.size()]->SignalTail(queue.Get(), fence.Get())) return false;
    signaled = submitted;
    return true;
  }

  static void KeepRetired(std::unique_ptr<Slot> pending) noexcept {
    if (pending == nullptr) return;
    auto* tail = pending.get();
    while (tail->next_retired != nullptr) {
      tail = tail->next_retired.get();
    }
    std::unique_lock lock(retired_mutex_);
    tail->next_retired = std::move(retired_slots_);
    retired_slots_ = std::move(pending);
  }

  inline static std::shared_mutex retired_mutex_;
  inline static std::unique_ptr<Slot> retired_slots_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::client
