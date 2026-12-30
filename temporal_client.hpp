/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <wrl/client.h>
#include <array>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>

#include "../../utils/directx.hpp"

#include "bridge/depth_delivery.hpp"
#include "bridge/scene_audit_dx12.hpp"
#include "bridge/scene_feedback.hpp"
#include "third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"
#include "output_framerate.hpp"
#include "scene_feed.hpp"
#include "temporal/dev_xefg_stage_timing.hpp"
#include "temporal/ffx_pacing_types.hpp"
#include "temporal/scene_depth_direction.hpp"
#include "temporal/standalone_xefg_guides.hpp"
#include "temporal_backend_api.hpp"
#include "temporal_depth_policy.hpp"
#include "temporal_dxgi.hpp"
#include "temporal_vulkan_api.hpp"

#include "ui/layer_view_fsr_companion.hpp"
#include "ui/layer_view_final_dx12.hpp"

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
  StageNvofDx12Fn stage_nvof = nullptr;
  StageNvofTunedDx12Fn stage_nvof_tuned = nullptr;
  StageNvofWithAnalysisDx12Fn stage_nvof_analysis = nullptr;
  StageNvofWithDeviceIdentityDx12Fn stage_nvof_with_identity = nullptr;
  StageNvofWithDeviceIdentityDx12Fn stage_nvof_deferred = nullptr;
  DiscardNvofDx12Fn discard_nvof = nullptr;
  void (*release_completed_nvof_sources)(void*) noexcept = nullptr;
  RecordAmdFlowDx12Fn record_amd_flow = nullptr;
  RecordSharedGuidesDx12Fn record_shared_guides = nullptr;
  ReadDepthCoverageDx12Fn read_depth_coverage = nullptr;
  ReadAmdFlowStatusDx12Fn read_amd_flow_status = nullptr;
  QueryAmdFlowCompletionDx12Fn query_amd_flow_completion = nullptr;
  QueryAmdFlowLocalCompletionV1Dx12Fn query_amd_flow_local_completion = nullptr;
  CommitDx12Fn commit = nullptr;
  CommitDx12Fn commit_camera = nullptr;
  EnableCameraDx12Fn enable_camera = nullptr;
  EnableCameraWithDeviceIdentityDx12Fn enable_camera_with_device_identity = nullptr;
  EnableCameraWithDepthDomainDx12Fn enable_camera_with_depth_domain = nullptr;
  ReadCameraDx12Fn read_camera = nullptr;
  ReadCameraWithStatusDx12Fn read_camera_with_status = nullptr;
  ReadCameraWithDeviceDepthDx12Fn read_camera_with_device_depth = nullptr;
  ReadCameraSamplesDx12Fn read_camera_samples = nullptr;
  DiscardCameraDx12Fn discard_camera = nullptr;
  DestroyDx12Fn destroy = nullptr;
  CreateDx12Fn create_native_guides = nullptr;
  RecordWithMotionSourceDx12Fn record_native_guides = nullptr;
  RecordCurrentGuidesDx12Fn record_current_guides = nullptr;
  RecordSceneGuidesDx12Fn record_scene_guides = nullptr;
  RecordSceneComposeDx12Fn record_scene_compose = nullptr;
  RecordSceneComposeOptionsDx12Fn record_scene_compose_options = nullptr;
  SubmitSceneComposeDx12Fn submit_scene_compose = nullptr;
  ReadSceneGeneratorCameraDx12Fn read_generator_camera = nullptr;
  temporal_dxgi::WindowFunctions window;
  SetFgGuideObserverDx12Fn set_fg_guide_observer = nullptr;
  SetPhysicalDiagnosticObserverDx12 set_physical_diagnostic_observer = nullptr;
  SetNativePhysicalDiagnosticObserverDx12 set_native_physical_diagnostic_observer = nullptr;
  vulkan::SetPhysicalDiagnosticObserver set_physical_diagnostic_vk = nullptr;
  bool (*accepted_output_dxgi)(IDXGISwapChain4*, HWND, uint64_t, bool, double*) noexcept = nullptr;
  void (*read_display_intervals_dxgi)(IDXGISwapChain4*, HWND, uint64_t, output_framerate::DisplayIntervals*) noexcept = nullptr;
  ffx_pacing::Result (*apply_ffx_pacing_dxgi)(IDXGISwapChain4*, uint64_t, const ffx_pacing::Settings*, ffx_pacing::Receipt*) noexcept = nullptr;
  ffx_pacing::Result (*apply_ffx_pacing_vk)(void*, uint64_t, const ffx_pacing::Settings*, ffx_pacing::Receipt*) noexcept = nullptr;
  temporal_dxgi::CreateFrontendDx12Fn create_frontend12 = nullptr;
  CreateFrontendDx11Fn create_frontend11 = nullptr;
  CreateConfiguredFrontendDx11Fn create_configured_frontend11 = nullptr;
  CreateConfiguredFrontendWithReceiptDx11Fn create_configured_frontend_with_receipt11 = nullptr;
  CapturePreEffectsFrontendDx11Fn capture_pre_effects11 = nullptr;
  CapturePreEffectsWithReaderDx11Fn capture_pre_effects_with_reader11 = nullptr;
  CapturePreEffectsWithLayerDx11Fn capture_pre_effects_with_layer11 = nullptr;
  bool hdr_transport_frontend = false;
  CaptureHostGuiFrontendDx11Fn capture_host_gui11 = nullptr;
  CaptureHostGuiWithDeviceIdentityFrontendDx11Fn capture_host_gui_with_device_identity11 = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  void (*mark_host_gui_composite11)(IDXGISwapChain4*, ID3D11DeviceContext*, bool) noexcept = nullptr;
#endif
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
    if (image != nullptr && !process_termination_started.load(std::memory_order_relaxed)) {
      if (set_fg_guide_observer) set_fg_guide_observer(nullptr);
      if (set_physical_diagnostic_observer) set_physical_diagnostic_observer(nullptr);
      if (set_native_physical_diagnostic_observer) set_native_physical_diagnostic_observer(nullptr);
      if (set_physical_diagnostic_vk) set_physical_diagnostic_vk(nullptr);
      native_physical_diagnostic_observer.store(nullptr, std::memory_order_release);
      physical_diagnostic_observer.store(nullptr, std::memory_order_release);
      fg_guide_observer.store(nullptr, std::memory_order_release);
      FreeLibrary(image);
    }
  }
};

enum class CompanionStatus : uint8_t { NOT_CHECKED, MISSING_OR_INCOMPATIBLE, LOAD_FAILED, READY };
struct Modules {
  std::shared_mutex mutex;
  std::shared_ptr<Module> current;
  CompanionStatus status = CompanionStatus::NOT_CHECKED;
};
inline Modules modules;

inline output_framerate::DisplayIntervals ReadDisplayIntervalsDxgi(uintptr_t frontend, HWND window, uint64_t generation) {
  if (frontend == 0 || window == nullptr || generation == 0) return {};
  std::shared_ptr<Module> module;
  {
    std::shared_lock lock(modules.mutex);
    module = modules.current;
  }
  output_framerate::DisplayIntervals intervals{};
  if (module != nullptr && module->read_display_intervals_dxgi != nullptr) {
    module->read_display_intervals_dxgi(reinterpret_cast<IDXGISwapChain4*>(frontend), window, generation, &intervals);
  }
  return intervals;
}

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
  candidate->assets = directory / L"NR-Nexus";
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
  fg_guide_observer.store(&ui::layer_view::ObserveCompanionFg, std::memory_order_release);
  candidate->set_fg_guide_observer = reinterpret_cast<SetFgGuideObserverDx12Fn>(symbol("NexusTemporalSetFgGuideObserverDx12"));
  if (candidate->set_fg_guide_observer) candidate->set_fg_guide_observer(&ui::layer_view::ObserveCompanionFg);
  candidate->set_physical_diagnostic_observer = reinterpret_cast<SetPhysicalDiagnosticObserverDx12>(
      symbol("NexusTemporalSetPhysicalDiagnosticObserverDx12"));
  physical_diagnostic_observer.store(&ui::layer_view::PHYSICAL_DX12_OBSERVER, std::memory_order_release);
  if (candidate->set_physical_diagnostic_observer)
    candidate->set_physical_diagnostic_observer(&ui::layer_view::PHYSICAL_DX12_OBSERVER);
  candidate->set_native_physical_diagnostic_observer = reinterpret_cast<SetNativePhysicalDiagnosticObserverDx12>(
      symbol("NexusTemporalSetNativePhysicalDiagnosticObserverDx12"));
  candidate->set_physical_diagnostic_vk = reinterpret_cast<vulkan::SetPhysicalDiagnosticObserver>(
      symbol("NexusTemporalSetPhysicalDiagnosticObserverVk"));
  native_physical_diagnostic_observer.store(&ui::layer_view::NATIVE_PHYSICAL_DX12_OBSERVER, std::memory_order_release);
  if (candidate->set_native_physical_diagnostic_observer) {
    candidate->set_native_physical_diagnostic_observer(&ui::layer_view::NATIVE_PHYSICAL_DX12_OBSERVER);
  }
  candidate->create_native_guides = reinterpret_cast<CreateDx12Fn>(symbol("NexusTemporalCreateNativeGuidesDx12"));
  candidate->record_native_guides = reinterpret_cast<RecordWithMotionSourceDx12Fn>(symbol("NexusTemporalRecordNativeGuidesDx12"));
  candidate->record_current_guides = reinterpret_cast<RecordCurrentGuidesDx12Fn>(symbol("NexusTemporalRecordCurrentGuidesDx12"));
  candidate->record_scene_guides = reinterpret_cast<RecordSceneGuidesDx12Fn>(symbol("NexusTemporalRecordSceneGuidesDx12"));
  candidate->record_scene_compose = reinterpret_cast<RecordSceneComposeDx12Fn>(symbol("NexusTemporalRecordSceneComposeSourceDx12"));
  candidate->record_scene_compose_options = reinterpret_cast<RecordSceneComposeOptionsDx12Fn>(
      symbol("NexusTemporalRecordSceneComposeOptionsDx12"));
  candidate->submit_scene_compose = reinterpret_cast<SubmitSceneComposeDx12Fn>(symbol("NexusTemporalSubmitSceneComposeDx12"));
  candidate->read_generator_camera = reinterpret_cast<ReadSceneGeneratorCameraDx12Fn>(symbol("NexusTemporalReadSceneGeneratorCameraDx12"));
  candidate->enable_camera_with_device_identity = reinterpret_cast<EnableCameraWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalEnableCameraWithDeviceIdentityDx12"));
  candidate->enable_camera_with_depth_domain = reinterpret_cast<EnableCameraWithDepthDomainDx12Fn>(
      symbol("NexusTemporalEnableCameraWithDepthDomainDx12"));
  candidate->read_camera_with_status = reinterpret_cast<ReadCameraWithStatusDx12Fn>(symbol("NexusTemporalReadCameraWithStatusDx12"));
  candidate->read_camera_with_device_depth = reinterpret_cast<ReadCameraWithDeviceDepthDx12Fn>(
      symbol("NexusTemporalReadCameraWithDeviceDepthDx12"));
  candidate->read_camera_samples = reinterpret_cast<ReadCameraSamplesDx12Fn>(symbol("NexusTemporalReadCameraSamplesDx12"));
  candidate->commit_camera = reinterpret_cast<CommitDx12Fn>(symbol("NexusTemporalCommitCameraDx12"));
  candidate->stage_nvof = reinterpret_cast<StageNvofDx12Fn>(symbol("NexusTemporalStageNvofDx12"));
  candidate->stage_nvof_tuned = reinterpret_cast<StageNvofTunedDx12Fn>(symbol("NexusTemporalStageNvofTunedDx12"));
  candidate->stage_nvof_analysis = reinterpret_cast<StageNvofWithAnalysisDx12Fn>(symbol("NexusTemporalStageNvofWithAnalysisDx12"));
  candidate->stage_nvof_with_identity = reinterpret_cast<StageNvofWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalStageNvofWithDeviceIdentityDx12"));
  candidate->stage_nvof_deferred = reinterpret_cast<StageNvofWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalStageNvofDeferredDx12"));
  candidate->discard_nvof = reinterpret_cast<DiscardNvofDx12Fn>(symbol("NexusTemporalDiscardNvofDx12"));
  candidate->release_completed_nvof_sources = reinterpret_cast<decltype(candidate->release_completed_nvof_sources)>(
      symbol("NexusTemporalReleaseCompletedNvofSourcesDx12"));
  candidate->read_amd_flow_status = reinterpret_cast<ReadAmdFlowStatusDx12Fn>(symbol("NexusTemporalReadAmdFlowStatusDx12"));
  candidate->query_amd_flow_completion = reinterpret_cast<QueryAmdFlowCompletionDx12Fn>(
      symbol("NexusTemporalQueryAmdFlowCompletionDx12"));
  candidate->query_amd_flow_local_completion = reinterpret_cast<QueryAmdFlowLocalCompletionV1Dx12Fn>(
      symbol("NexusTemporalQueryAmdFlowLocalCompletionV1Dx12"));
  if (candidate->query_amd_flow_completion != nullptr) {
    candidate->record_amd_flow = reinterpret_cast<RecordAmdFlowDx12Fn>(symbol("NexusTemporalRecordAmdFlowV2Dx12"));
    candidate->record_shared_guides = reinterpret_cast<RecordSharedGuidesDx12Fn>(
        symbol("NexusTemporalRecordResolvedGuidesDx12"));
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
  candidate->read_display_intervals_dxgi = reinterpret_cast<decltype(Module::read_display_intervals_dxgi)>(
      symbol("NexusTemporalReadDisplayIntervalsDxgi"));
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
  candidate->capture_pre_effects_with_layer11 = reinterpret_cast<CapturePreEffectsWithLayerDx11Fn>(
      symbol("NexusTemporalCapturePreEffectsWithLayerDx11"));
  candidate->hdr_transport_frontend = symbol(SUPPORTS_HDR_TRANSPORT_FRONTEND) != nullptr;
  candidate->capture_host_gui11 = reinterpret_cast<CaptureHostGuiFrontendDx11Fn>(
      symbol("NexusTemporalCaptureHostGuiFrontendDx11"));
  candidate->capture_host_gui_with_device_identity11 = reinterpret_cast<CaptureHostGuiWithDeviceIdentityFrontendDx11Fn>(
      symbol("NexusTemporalCaptureHostGuiWithDeviceIdentityFrontendDx11"));
#if defined(NR_NEXUS_DEV_CONTROL)
  candidate->mark_host_gui_composite11 = reinterpret_cast<decltype(Module::mark_host_gui_composite11)>(
      symbol("NexusTemporalMarkDx11GuiComposite"));
#endif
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

enum class AmdFlowLocalObservation { NOT_APPLICABLE, PENDING, CONFIRMED, UNCONFIRMED, DOWNLEVEL };

inline AmdFlowLocalObservation RefreshAmdFlowReceipt(
    AmdFlowReceiptDx12* receipt, AmdFlowLocalWorkDx12* work = nullptr) noexcept {
  if (work != nullptr) {
    *work = {};
  }
  const bool observe_local = work != nullptr && receipt->requested == AmdFlowRefinement::HIGH;
  const bool pending = receipt->actual == AmdFlowRefinement::PENDING;
  if (receipt->product_id == 0) {
    ApplyAmdFlowObservation(receipt, AmdFlowCompletionState::UNAVAILABLE, {});
    return (observe_local && pending ? AmdFlowLocalObservation::UNCONFIRMED : AmdFlowLocalObservation::NOT_APPLICABLE);
  }
  const bool refresh_completion = pending || receipt->write_status == AmdFlowWriteStatus::UNKNOWN;
  if (!observe_local && !refresh_completion) return AmdFlowLocalObservation::NOT_APPLICABLE;
  std::shared_ptr<Module> module;
  {
    const std::shared_lock lock(modules.mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
      return (observe_local ? AmdFlowLocalObservation::PENDING : AmdFlowLocalObservation::NOT_APPLICABLE);
    }
    module = modules.current;
  }
  if (observe_local && module != nullptr && module->query_amd_flow_local_completion != nullptr) {
    AmdFlowLocalCompletionV1Dx12 local;
    const auto state = module->query_amd_flow_local_completion(receipt->product_id, &local);
    ApplyAmdFlowObservation(receipt, state, local.completion);
    switch (state) {
      case AmdFlowCompletionState::PENDING: return AmdFlowLocalObservation::PENDING;
      case AmdFlowCompletionState::UNAVAILABLE: return AmdFlowLocalObservation::UNCONFIRMED;
      case AmdFlowCompletionState::COMPLETE:
        *work = local.work;
        return (work->available ? AmdFlowLocalObservation::CONFIRMED : AmdFlowLocalObservation::NOT_APPLICABLE);
    }
  }
  if (module != nullptr && module->query_amd_flow_completion != nullptr) {
    if (refresh_completion) {
      AmdFlowCompletionDx12 completion;
      const auto state = module->query_amd_flow_completion(receipt->product_id, &completion);
      ApplyAmdFlowObservation(receipt, state, completion);
    }
    return (observe_local ? AmdFlowLocalObservation::DOWNLEVEL : AmdFlowLocalObservation::NOT_APPLICABLE);
  } else if (pending) {
    ApplyAmdFlowObservation(receipt, AmdFlowCompletionState::UNAVAILABLE, {});
  } else if (refresh_completion && module != nullptr && module->read_amd_flow_status != nullptr) {
    receipt->write_status = module->read_amd_flow_status(receipt->product_id);
  }
  return (observe_local ? AmdFlowLocalObservation::UNCONFIRMED : AmdFlowLocalObservation::NOT_APPLICABLE);
}

struct Dx12Context {
  std::shared_ptr<Module> module;
  void* native = nullptr;
  ID3D12Device* device = nullptr;
  uint32_t width = 0, height = 0, depth_width = 0, depth_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool estimates_depth = true;
  bool normalizes_depth = false;
  bool native_only = false;
  AnalysisExtent analysis, requested_analysis;
  using VelocityAudit = bridge::MotionAuditRing12<RING_SIZE>;
  std::shared_ptr<VelocityAudit> velocity_audit;
  uint64_t velocity_epoch = 0, velocity_generation = 0;

  Dx12Context(ID3D12Device* face, uint32_t source_width, uint32_t source_height, DXGI_FORMAT source_format, Shader shader, uint32_t guide_width = 0, uint32_t guide_height = 0,
              bool can_estimate_depth = true, bool exports_native_depth = false, bool body_only = false,
              AmdAnalysisSettings settings = {}, AnalysisExtent active = {}, bool only_native = false)
      : device(face), width(source_width), height(source_height), depth_width(guide_width != 0 ? guide_width : source_width), depth_height(guide_height != 0 ? guide_height : source_height), format(source_format), estimates_depth(can_estimate_depth && !only_native), normalizes_depth(exports_native_depth), native_only(only_native), analysis(AmdAnalysisExtent(width, height, settings, active)), requested_analysis(analysis) {
    {
      std::shared_lock lock(modules.mutex);
      module = modules.current;
    }
    if (module == nullptr) return;
    // Analysis has the same aspect ratio. The full source grid is preserved
    // independently for guides and for the player's untouched HDR color.
    CreateDx12 info{.device = face, .width = width, .height = height,
        .analysis_width = analysis.width, .analysis_height = analysis.height, .format = format, .depth_width = depth_width, .depth_height = depth_height, .guides_shader = shader, .asset_directory = module->assets.c_str(), .estimate_depth = estimates_depth, .normalize_native_depth = normalizes_depth, .body_only = body_only};
    if (native_only) {
      // The older general entry can silently run optical flow on invalid
      // motion. An older companion must leave this source on its base frame.
      if (module->create_native_guides != nullptr && module->record_native_guides != nullptr) {
        module->create_native_guides(&info, &native);
      }
    } else if (module->create(&info, &native) != Result::READY) {
      const auto standard = AmdAnalysisExtent(width, height);
      if (analysis != standard) {
        analysis = standard;
        info.analysis_width = standard.width;
        info.analysis_height = standard.height;
        module->create(&info, &native);
      }
    }
  }

  bool CanComposePicture() const noexcept {
    return native && module && (module->record_scene_compose_options || module->record_scene_compose)
        && module->submit_scene_compose
        && scene_feed::UsePictureMotion();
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

  Result Record(FrameDx12 frame, OutputDx12* output, const MediaTicketDx12* = nullptr,
                MotionSourceDx12* motion_source = nullptr, AmdFlowRefinement refinement = AmdFlowRefinement::STANDARD,
                AmdFlowReceiptDx12* receipt = nullptr, StandaloneDepthPrefixDx12* = nullptr,
                std::optional<DepthPolicy> depth_policy = std::nullopt,
                const SceneMotionDx12* scene = nullptr, bool known_current_motion = false) {
    if (motion_source != nullptr) {
      *motion_source = MotionSourceDx12::UNAVAILABLE;
    }
    if (receipt != nullptr) {
      *receipt = {};
    }
    if (native == nullptr) return Result::UNSUPPORTED;
    if (known_current_motion && module->record_current_guides) {
      MotionSourceDx12 local_source;
      return module->record_current_guides(native, &frame, output,
          motion_source != nullptr ? motion_source : &local_source, depth_policy.has_value());
    }
    if (scene) {
      if (!module->record_scene_guides) return Result::UNSUPPORTED;
      MotionSourceDx12 local_source;
      return module->record_scene_guides(native, &frame, output,
          motion_source != nullptr ? motion_source : &local_source, scene);
    }
    if (native_only) {
      MotionSourceDx12 local_source;
      return module->record_native_guides(native, &frame, output,
          motion_source != nullptr ? motion_source : &local_source);
    }
    const bool body_only = frame.media_body.sample != 0;
    if (depth_policy && *depth_policy != DepthPolicy::INTERMITTENT && module->record_shared_guides == nullptr) {
      frame.want_estimated_depth = false;
    }
    const bool shared_guides = depth_policy.has_value() && module->record_shared_guides != nullptr;
    if (!body_only && (shared_guides || module->record_amd_flow != nullptr)) {
      MotionSourceDx12 local_source;
      AmdFlowReceiptDx12 local_receipt;
      auto* recorded_source = (motion_source != nullptr ? motion_source : &local_source);
      auto* recorded_receipt = (receipt != nullptr ? receipt : &local_receipt);
      Result result;
      if (shared_guides) {
        result = module->record_shared_guides(native, &frame, refinement, output,
                                               recorded_source, recorded_receipt, nullptr, DepthPolicy::FIXED_PLANE);
      } else {
        result = module->record_amd_flow(native, &frame, nullptr, refinement, output, recorded_source, recorded_receipt);
      }
      if (analysis != requested_analysis && *recorded_source == MotionSourceDx12::AMD_ESTIMATED
          && recorded_receipt->fallback == AmdFlowFallback::NONE) {
        recorded_receipt->fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
      }
      return result;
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

enum class DepthBindingDx12 : uint8_t {
  UNAVAILABLE,
  NATIVE,
  FIXED_PLANE,
};

// Original resource identities for the selected fields of an embedded
// temporal pass. The recording retains the actual SRV copies independently.
struct DiscoveredSr12 {
  uintptr_t motion = 0;
  uintptr_t depth = 0;
};

struct Delivery {
  std::shared_ptr<Dx12Context> context;
  OutputDx12 guides;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  // True after actual NR color was submitted, including a partial group.
  bool edited = false;
  uint64_t nr_workload = 0;
  bool nr_used_estimated_guides = false;
  bool native_depth = false;
  bool native_depth_inverted = true;
  // Evidence about the imported plane. guides.depth, when ready, has
  // already been converted to near-one Z by the producer.
  bool native_depth_convention_known = false;
  uint64_t native_pair_capture = 0;
  std::array<float, 2> native_jitter_pixels{};
  uintptr_t native_motion_source = 0;
  uintptr_t native_depth_source = 0;
  bool reset = false;
  NvofOutcomeDx12 nvof;
  NvofSettingsReceiptDx12 nvof_settings;
  MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
  std::optional<DepthPolicy> depth_policy;
  DepthBindingDx12 depth_binding = DepthBindingDx12::UNAVAILABLE;
  AmdAnalysisUse amd_analysis;
  std::shared_ptr<const standalone_xefg::EarlyGuides> xefg_snapshot;
  // The companion ABI labels every supplied motion texture NATIVE. Keep
  // the origin of decoded fields on the client that submitted them.
  bool reconstructed_motion = false;
  // A normalized picture fit or camera-only field is reusable by all readers.
  // A late SDK vector can still supersede it on the same frame's supplement slot.
  bool picture_motion = false;
  bool discovered_motion = false;
  bool discovered_depth = false;
  bool discovered_sr_motion = false;
  bool discovered_sr_depth = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  scene_feed::database::RuleUse motion_decoder;
#endif
  // Metadata of the imported source, never a loan on the rotating IPC slot.
  bridge::DepthHistory carrier_depth{};
  std::optional<std::array<float, 16>> carrier_projection;
  SceneGeneratorCameraDx12 generator_camera;
  bool game_motion_phase_known = false;
  // Keep the measured raster phase with the normalized view. A missing
  // depth field does not invalidate the motion field's sampling phase.
  std::optional<std::array<float, 2>> raster_jitter_uv;
  // A depth-only submission may carry S's phase before normalized motion
  // arrives. It must not attach that phase to an optical-flow estimate.
  std::optional<std::array<float, 2>> depth_jitter_uv;
  // A single application turn can contain several Streamline viewports or tokens.
  // Only the fields actually read from a tag inherit its SDK identity.
  struct StreamlineTag {
    uint32_t viewport;
    std::optional<uint32_t> frame;

    bool Conflicts(const StreamlineTag& other) const {
      return viewport != other.viewport || (frame && other.frame && frame != other.frame);
    }
  };
  std::optional<StreamlineTag> motion_tag;
  std::optional<StreamlineTag> depth_tag;

  bool HasSceneMotion() const {
    return reconstructed_motion || discovered_motion;
  }

  bool HasNativeMotion() const {
    return motion_source == MotionSourceDx12::NATIVE && !reconstructed_motion;
  }

  bool HasGameMotion() const {
    return HasNativeMotion() && !discovered_motion;
  }

  bool HasGuides(uint64_t generation, uint64_t sequence) const {
    return fence != nullptr && value != 0 && guides.source_generation == generation
           && guides.source_sequence == sequence;
  }

  bool SuppliedMotion() const {
    return guides.motion_ready && guides.motion && motion_source == MotionSourceDx12::NATIVE;
  }

  bool SuppliedDepth() const {
    return guides.depth_ready && guides.depth && native_depth;
  }

  void AttributeDiscoveredSr12(DiscoveredSr12 inputs) {
    if (inputs.motion && SuppliedMotion()) {
      native_motion_source = inputs.motion;
      discovered_motion = true;
      discovered_sr_motion = true;
    }
    if (inputs.depth && SuppliedDepth()) {
      native_depth_source = inputs.depth;
      discovered_depth = true;
      discovered_sr_depth = true;
      depth_binding = DepthBindingDx12::NATIVE;
    }
  }

  void UseDepthPhase() {
    if (depth_jitter_uv && !raster_jitter_uv && SuppliedMotion() && SuppliedDepth()) {
      raster_jitter_uv = depth_jitter_uv;
    }
  }

  bool HasReadyGuides(uint64_t generation, uint64_t sequence) const {
    return HasGuides(generation, sequence) && guides.motion_ready && guides.motion
        && motion_source != MotionSourceDx12::UNAVAILABLE && guides.depth_ready && guides.depth;
  }

  // A receipt proves the queue turn, not that both fields were supplied.
  bool HasSuppliedGuides(uint64_t generation, uint64_t sequence) const {
    return HasGuides(generation, sequence) && SuppliedMotion() && SuppliedDepth();
  }

  bool HasNativePair(uint64_t generation, uint64_t sequence) const {
    return native_pair_capture != 0 && native_motion_source != 0 && native_depth_source != 0
        && native_depth && HasGameMotion() && !discovered_depth
        && guides.motion_ready && guides.depth_ready && guides.motion != nullptr && guides.depth != nullptr
        && HasGuides(generation, sequence);
  }

  bool StampGameMotionPhase(uintptr_t motion, uintptr_t depth, uint64_t generation,
                            uint64_t sequence, std::array<float, 2> jitter_pixels) {
    if (motion == 0 || depth == 0 || !HasGuides(generation, sequence)
        || (native_motion_source != 0 && native_motion_source != motion)
        || !HasGameMotion() || !native_depth
        || native_depth_source != depth || !guides.motion_ready || !guides.depth_ready
        || guides.motion == nullptr || guides.depth == nullptr
        || std::ranges::any_of(jitter_pixels, [](float value) { return !std::isfinite(value) || std::abs(value) > .5f; })) return false;
    native_jitter_pixels = jitter_pixels;
    native_motion_source = motion;
    game_motion_phase_known = true;
    return true;
  }

  bool StampNativePair(uint64_t capture, uintptr_t motion, uintptr_t depth, uint64_t generation,
                       uint64_t sequence, std::array<float, 2> jitter_pixels) {
    if (capture == 0 || discovered_depth || !StampGameMotionPhase(motion, depth, generation, sequence, jitter_pixels)) return false;
    native_pair_capture = capture;
    return true;
  }

  DepthCoverage ReadDepthCoverage() const {
    if (!guides.depth_ready) return DepthCoverage::UNAVAILABLE;
    if (native_depth || depth_policy == DepthPolicy::FIXED_PLANE || !depth_policy.has_value()) return DepthCoverage::FULL;
    if (context == nullptr || context->native == nullptr || context->module->read_depth_coverage == nullptr) {
      return DepthCoverage::UNAVAILABLE;
    }
    return context->module->read_depth_coverage(context->native, &guides, fence.Get(), value);
  }
};

// An optional consumer on the producer's DIRECT queue. The output is
// published only after the queue has signaled past the actual edit.
struct SceneEditDx12 {
  void* context = nullptr;
  // An SDK initialized through a proxy needs a matching private list for
  // its own heaps. Guide production and actual submission stay native.
  ID3D12Device* recording_device = nullptr;
  bool (*record)(void*, ID3D12CommandQueue*, const FrameDx12&,
                 const OutputDx12&, MotionSourceDx12, DepthBindingDx12) noexcept = nullptr;
  void (*settle)(void*, bool submitted, ID3D12Fence*, uint64_t) noexcept = nullptr;
};

// The same DIRECT queue orders setup, color editing and its fence. Only
// unwrap after closing the list so a proxy SDK can bind its own heaps.
inline void ExecuteSceneEditDx12(ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* commands) {
  renodx::utils::directx::NativeFromReShadeProxy(&commands);
  renodx::utils::directx::NativeFromReShadeProxy(&queue);
  ID3D12CommandList* lists[]{commands};
  queue->ExecuteCommandLists(1, lists);
}

struct GuideSubmission {
  struct NativeStates {
    D3D12_RESOURCE_STATES motion = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES depth = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    // Only a through-Present DSV without a legal SRV needs a copy on the
    // reader's list. The alias retains the pool lease, not just the texture.
    struct DepthCopy {
      ID3D12Resource* source = nullptr;
      D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
      std::shared_ptr<ID3D12Resource> target;
      void (*record)(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*, D3D12_RESOURCE_STATES) = nullptr;

      bool Prepare(ID3D12GraphicsCommandList* commands, ID3D12Resource* selected) const {
        if (!selected || selected != target.get()) return false;
        record(commands, selected, source, state);
        return true;
      }
    } depth_copy;

    // Optional transform from the same SDK receipt as the selected depth.
    std::optional<SceneMotionDx12> depth_camera;

    const SceneMotionDx12* DepthCamera(const FrameDx12& frame) const noexcept {
      return depth_camera && frame.native_depth && !frame.native_motion && !frame.reset && scene_feed::Enabled()
          ? &*depth_camera : nullptr;
    }

    // Owned by the Carrier's synchronous application Present. Not retained by a slot.
    bridge::DepthDelivery* carrier = nullptr;

    bridge::SceneDelivery* scene = nullptr;

    // R8_UINT uses the same active rectangle at (0,0) as decoded UV.
    // Ordinary DX11 and Carrier lend both until the guide signal.
    ID3D12Resource* coverage = nullptr;
    bool current_motion = false;
    D3D12_RESOURCE_STATES coverage_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    // The command queue turn owns the raw attachment until Execute. The
    // guide slot keeps the resource and its audit allocations to the fence.
    struct Velocity {
      std::shared_ptr<void> owner;
      uint64_t key = 0, reference = 0;
      uint32_t width = 0, height = 0;
      DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
      D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
      ::scene_feed::engine_motion::Family family = ::scene_feed::engine_motion::Family::eNone;
      uint64_t motion_layout = 0;
    } velocity;

    struct Candidates {
      bridge::MotionAlternates12 views;
      bool depth_phase = false;
      std::array<std::shared_ptr<void>, 2> owners;
      uint64_t device = 0, queue = 0;
      void (*feedback)(uint64_t, uint64_t, uint64_t, const bridge::MotionFeedback&) = nullptr;
    } candidates;

    bool BindCarrier(bridge::DepthDelivery* view, FrameDx12& frame, bridge::SceneDelivery* incoming = nullptr,
                     bool need_motion = true, bool need_depth = true, bool retained_motion = false) {
      if (!view) return false;
      const auto* sample = incoming && scene_feed::Enabled() ? bridge::CurrentSceneSample(view->key) : nullptr;
      const auto* facts = sample ? &sample->facts : nullptr;
      // A source cut breaks the link to the previous Carrier colour.
      // The current D stays readable and an SDK vector keeps its own reset.
      if (facts && facts->reset && !frame.native_motion && !retained_motion) frame.reset = true;
      // The fence retires the imported planes, not this Present's metadata.
      // The source's coverage identifies actual current object vectors even
      // on a camera cut. Reset history, not those covered pixels.
      const bool readable = !view->reading && !view->value;
      // A recognized direct source motion contract is valid without a mask.
      // A local raw audit does not supply the source's wire motion handle.
      const bool source_current = facts && facts->reset && incoming->fields.motion
          && incoming->fields.kind == bridge::MotionKind::DISCOVERED;
      const bool take_motion = readable && need_motion && !frame.native_motion && incoming && incoming->have_motion
          && (!frame.reset || source_current || (sample && sample->coverage));
      const bool take_depth = readable && need_depth && !frame.native_depth && view->image && (!incoming || incoming->have_depth);
      // The phase belongs to this source frame even when no imported plane
      // was consumable. Keep any existing SDK phase unless M itself changed.
      if (incoming && (take_motion || !frame.native_jitter_known)
          && bridge::ResolveCarrierPhase(incoming->fields, facts).known) {
        frame.native_jitter_known = true;
        frame.native_jitter_u = incoming->fields.jitter_u;
        frame.native_jitter_v = incoming->fields.jitter_v;
      }
      if (!take_motion && !take_depth) return false;
      carrier = view;
      scene = incoming;
      if (take_motion) {
        motion = D3D12_RESOURCE_STATE_COMMON;
        frame.native_motion = incoming->motion;
        coverage = sample ? sample->coverage : nullptr;
        current_motion = source_current;
        coverage_state = D3D12_RESOURCE_STATE_COMMON;
        frame.motion_to_uv_x = frame.motion_to_uv_y = 1.f;
        frame.motion_view_scale_x = static_cast<float>(incoming->fields.width) / view->width;
        frame.motion_view_scale_y = static_cast<float>(incoming->fields.height) / view->height;
        frame.motion_view_offset_x = frame.motion_view_offset_y = 0.f;
        frame.motion_includes_jitter = false;
      }
      if (take_depth) {
        depth = D3D12_RESOURCE_STATE_COMMON;
        frame.native_depth = view->image;
        frame.native_depth_inverted = scene_depth::NORMALIZED_INVERTED;
        frame.depth_view_scale_x = frame.depth_view_scale_y = 1.f;
        if (scene && scene->fields.has_depth) {
          const auto& fields = scene->fields;
          const bool separate = fields.has_depth == bridge::SceneFrame::SEPARATE_DEPTH;
          frame.depth_view_scale_x = static_cast<float>(separate ? fields.depth_width : fields.width) / view->width;
          frame.depth_view_scale_y = static_cast<float>(separate ? fields.depth_height : fields.height) / view->height;
        }
        if (facts && facts->depth_flipped) frame.depth_view_scale_y = -frame.depth_view_scale_y;
        frame.depth_view_offset_x = frame.depth_view_offset_y = 0.f;
      }
      return true;
    }
  };

  // A discarded recording never read the imported slot. Once Execute ran,
  // a failed Signal leaves it armed for the Carrier's same-queue recovery.
  struct CarrierRead {
    bridge::DepthDelivery* view = nullptr;
    bool executed = false;

    bool motion = false, depth = false;
    const bridge::SceneFrame* fields = nullptr;

    CarrierRead(FrameDx12& frame, const NativeStates* states) {
      if (!states || !states->carrier) return;
      depth = frame.native_depth && frame.native_depth == states->carrier->image;
      motion = frame.native_motion && states->scene && frame.native_motion == states->scene->motion;
      if (!motion && !depth) return;
      if (states->carrier->BeginRead(motion)) {
        view = states->carrier;
        if (states->scene) fields = &states->scene->fields;
        return;
      }
      if (motion) frame.native_motion = nullptr;
      if (depth) frame.native_depth = nullptr;
      motion = depth = false;
    }
    CarrierRead(const CarrierRead&) = delete;
    CarrierRead& operator=(const CarrierRead&) = delete;
    ~CarrierRead() {
      if (view && view->reading) {
        view->Resolve(nullptr, executed ? UINT64_MAX : 0, renodx::utils::directx::SameNativeObject);
      }
    }
  };

  // Each list borrows the selected game inputs in their declared states.
  // A later reader on the same queue enters a new, independent interval.
  struct NativeRead {
    ID3D12GraphicsCommandList* commands;
    std::array<D3D12_RESOURCE_BARRIER, 2> transitions;
    UINT count = 0;

    NativeRead(ID3D12GraphicsCommandList* list, ID3D12Resource* motion, ID3D12Resource* depth,
               const NativeStates* states) : commands(list) {
      if (!states) return;
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      for (const auto& [resource, state] : {std::pair{motion, states->motion}, std::pair{depth, states->depth}}) {
        if (!resource || state == read) continue;
        transitions[count++] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                .Transition = {resource, 0, state, read}};
      }
      if (count) commands->ResourceBarrier(count, transitions.data());
    }
    NativeRead(const FrameDx12& frame, const NativeStates* states)
        : NativeRead(frame.commands, frame.native_motion, frame.native_depth, states) {}
    NativeRead(const NativeRead&) = delete;
    NativeRead& operator=(const NativeRead&) = delete;

    void Restore() {
      if (!count) return;
      for (UINT i = 0; i < count; ++i) {
        std::swap(transitions[i].Transition.StateBefore, transitions[i].Transition.StateAfter);
      }
      commands->ResourceBarrier(count, transitions.data());
      count = 0;
    }
    ~NativeRead() { Restore(); }
  };

  struct ReadPoint {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
    bool copied_depth = false;

    explicit operator bool() const { return fence != nullptr && value != 0; }
  };

  // A second list can sample this slot after the guide producer has
  // finished. Its consumer may still be recording when the producer retires.
  struct Reader {
    ReadPoint completion;
    std::atomic_bool recording{false};
    // A supplement publishes a fresh view of one of this slot's textures.
    // Its edit and its independent downstream reader both keep that field alive.
    std::shared_ptr<Reader> supplement;
    ReadPoint producer;

    bool Retired(bool include_supplement = true) const noexcept {
      if (recording.load(std::memory_order_acquire)) return false;
      if (include_supplement && supplement && (!supplement->Retired()
          || supplement->producer.fence->GetCompletedValue() < supplement->producer.value)) return false;
      return completion.value == 0 || (completion.fence && completion.fence->GetCompletedValue() >= completion.value);
    }

    void Submitted(ID3D12Fence* fence, uint64_t value) noexcept {
      completion = {.fence = fence, .value = value};
      recording.store(false, std::memory_order_release);
    }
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
  bool may_normalize_failed_claim = false;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  Microsoft::WRL::ComPtr<ID3D12Fence> camera_fence;
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    std::shared_ptr<Dx12Context> source;
    std::shared_ptr<Reader> reader;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 4> inputs;
    // Retaining the texture alone would not prevent another recording from
    // writing the same private storage while this submission still reads it.
    std::shared_ptr<ID3D12Resource> scene_depth_input;
    std::shared_ptr<void> velocity_input;
    std::array<std::shared_ptr<void>, 2> alternate_inputs;
    std::shared_ptr<Dx12Context::VelocityAudit> velocity_audit;
    // The image and command list already belong to this slot. A late
    // verdict only needs the original queue identity and callback.
    struct AuditTarget {
      uint64_t device = 0, queue = 0, epoch = 0, generation = 0;
      decltype(NativeStates::Candidates::feedback) feedback = nullptr;
    } report;
    std::shared_ptr<ID3D12Resource> tagged_depth_copy;
    // Keep the probe's shared graphics objects alive through an outstanding Signal.
    std::shared_ptr<void> layer_detector;
    Microsoft::WRL::ComPtr<ID3D12Fence> input_fence;
    Microsoft::WRL::ComPtr<ID3D12Fence> submitted_camera_fence;
    SubmittedDx12 pending_commit;
    uint64_t fence_value = 0, guide_value = 0, edit_value = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    xefg_stage_timing::GuideSample sparse_sample;
#endif

    void CollectAudit(uint64_t completed) noexcept {
      if (!report.feedback || !guide_value || completed < guide_value) return;
      const auto target = std::exchange(report, {});
      if (!velocity_audit || !scene_feed::Enabled() || target.generation != scene_feed::Generation()
          || !velocity_audit->CollectPending(guide_value)) return;
      bridge::MotionFeedback answer;
      if (velocity_audit->TakeFeedback(answer)) target.feedback(target.device, target.queue, target.epoch, answer);
    }

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> edit_allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> edit_commands;
    ID3D12Device* edit_device = nullptr;  // Compared only, retained by edit_commands.
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> xefg_snapshot_commands;
    std::shared_ptr<standalone_xefg::EarlyGuides> xefg_snapshot;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> scene_motion_commands;
    std::shared_ptr<Dx12Context> scene_motion_source;
    OutputDx12 scene_motion;
    MotionSourceDx12 scene_motion_provenance = MotionSourceDx12::UNAVAILABLE;
    AmdAnalysisUse scene_motion_amd_analysis;
    NvofOutcomeDx12 scene_nvof;
    NvofSettingsReceiptDx12 scene_nvof_settings;
    Microsoft::WRL::ComPtr<ID3D12Device> retirement_device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> retirement_queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> retirement_fence;
    bool retirement_needs_signal = false;
    std::unique_ptr<Slot> next_retired;

    void ReleaseEdit() noexcept {
      edit_commands.Reset();
      edit_allocator.Reset();
      edit_device = nullptr;
    }

    bool SignalTail(ID3D12CommandQueue* queue, ID3D12Fence* fence) noexcept {
      if (FAILED(queue->Signal(fence, fence_value))) return false;
      if (pending_commit.value != 0) {
        source->module->commit(source->native, &pending_commit);
        if (scene_motion_source != nullptr) {
          scene_motion_source->module->commit(scene_motion_source->native, &pending_commit);
        }
        pending_commit = {};
      }
      return true;
    }

    bool ReaderRetired() const noexcept { return !reader || reader->Retired(); }

    void BindSceneMotion(OutputDx12& guides, MotionSourceDx12& motion) const {
      guides.result = scene_motion.result;
      guides.motion = scene_motion.motion;
      guides.confidence = scene_motion.confidence;
      guides.motion_ready = scene_motion.motion_ready;
      motion = scene_motion_provenance;
    }
  };
  std::array<std::unique_ptr<Slot>, RING_SIZE> slots;
  std::shared_ptr<Dx12Context> scene_motion_context;
  uint32_t next_guide_slot = 0, tail_slot = 0;
  uint64_t submitted = 0, signaled = 0;

 private:
  struct StagedNvof {
    std::shared_ptr<Dx12Context> context;
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    Microsoft::WRL::ComPtr<ID3D12Fence> input_fence;
    uint64_t input_value = 0;
    FrameDx12 frame;
    Shader shader;
    NvofOptionDx12 nvof;
    AmdAnalysisSettings amd;
    std::optional<DepthPolicy> depth;
    NvofOutcomeDx12 outcome;
    NvofSettingsReceiptDx12 settings;
  } staged_;
  // The first guide tail after the snapshot covers its source read, even
  // if a skipped Present cancelled the consumer before it could submit.
  uint64_t video_source_tail_ = 0;

 public:
  bool Staged(ID3D12CommandQueue* owner, const IUnknown* color, uint64_t generation, uint64_t sequence,
              const ID3D12Fence* input_fence = nullptr, uint64_t input_value = 0) const noexcept {
    using renodx::utils::directx::SameNativeObject;
    return staged_.context && staged_.frame.source_generation == generation && staged_.frame.source_sequence == sequence
        && staged_.frame.slot == next_guide_slot && staged_.input_value == input_value
        && staged_.input_fence.Get() == input_fence && SameNativeObject(queue.Get(), owner)
        && SameNativeObject(staged_.color.Get(), const_cast<IUnknown*>(color));
  }

  void CancelStaged() noexcept {
    if (!staged_.context) return;
    if (!process_termination_started.load(std::memory_order_relaxed)) {
      staged_.context->DiscardNvof(staged_.frame);
    }
    staged_ = {};
  }

  bool RetireVideoSourceForResize() noexcept {
    if (!video_source_tail_) return true;
    CancelStaged();
    ReadPoint point{fence, video_source_tail_};
    if (point.value > submitted) {
      // No guide list followed the snapshot. Fence just this queue once,
      // without inventing a guide submission or advancing its history.
      point = {.value = 1};
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&point.fence)))
          || FAILED(queue->Signal(point.fence.Get(), point.value))) return false;
    } else if (point.value > signaled && !SealTail()) {
      return false;
    }
    if (point.fence->GetCompletedValue() < point.value) {
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (event == nullptr) return false;
      const auto hr = point.fence->SetEventOnCompletion(point.value, event);
      const auto wait = SUCCEEDED(hr) ? WaitForSingleObject(event, 5000) : WAIT_FAILED;
      CloseHandle(event);
      if (wait != WAIT_OBJECT_0) return false;
    }
    const auto completed = point.fence->GetCompletedValue();
    if (completed == UINT64_MAX || completed < point.value) return false;
    video_source_tail_ = 0;
    return true;
  }

  // Only the already established producer may snapshot the source early.
  // A cold or changed stream still has its ordinary pre-effects Submit turn.
  bool TryStage(ID3D12CommandQueue* owner, FrameDx12 frame, Shader shader, Delivery* delivery,
                ID3D12Fence* input_fence, uint64_t input_value, NvofOptionDx12 nvof,
                AmdAnalysisSettings amd_settings, std::optional<DepthPolicy> depth_policy) {
    if (staged_.context) {
      if (Staged(owner, frame.color, frame.source_generation, frame.source_sequence, input_fence, input_value)) return true;
      CancelStaged();
    }
    if (!nvof || !owner || queue.Get() != owner || !frame.color || !delivery || !delivery->context
        || frame.native_motion || frame.native_depth || frame.media_body.sample || frame.reset
        || !frame.source_sequence || !delivery->HasGuides(frame.source_generation, frame.source_sequence - 1)
        || delivery->fence != fence || delivery->value != submitted || submitted != signaled) return false;
    const auto& context = delivery->context;
    // Carrier and the video frontend can both hold an application frame.
    // Let Submit try its scene inputs before choosing a deferred OF product.
    if (context->CanComposePicture()) return false;
    if (!context->native || !context->module->stage_nvof_deferred || !context->module->discard_nvof
        || context->device != device.Get() || context->native_only) return false;
    const auto completed = fence->GetCompletedValue();
    const auto& slot = slots[next_guide_slot];
    if (completed == UINT64_MAX || (slot && (slot->fence_value > completed
        || !slot->ReaderRetired()))) return false;
    const auto desc = frame.color->GetDesc();
    const auto active = AnalysisSourceExtent(context->width, context->height,
        frame.visible_x, frame.visible_y, frame.visible_width, frame.visible_height);
    if (context->width != desc.Width || context->height != desc.Height || context->format != desc.Format
        || context->requested_analysis != AmdAnalysisExtent(context->width, context->height, amd_settings, active)) return false;
    frame.slot = next_guide_slot;
    frame.commands = nullptr;
    const StageNvofDx12 request{.source = &frame, .queue = owner, .source_fence = input_fence, .source_value = input_value,
                               .shader = nvof.shader, .quality = nvof.quality};
    NvofSettingsReceiptDx12 settings;
    const auto outcome = DispatchNvofStage(context->native, nullptr, nullptr, nullptr, request, nvof,
        {context->width, context->height}, &settings, context->module->stage_nvof_deferred, NATIVE_DEVICE_IDENTITY);
    if (outcome.result == Result::READY || outcome.result == Result::WARMING) video_source_tail_ = submitted + 1;
    if (outcome.result != Result::READY) return false;
    staged_ = {.context = context, .color = frame.color, .input_fence = input_fence, .input_value = input_value,
               .frame = frame, .shader = shader, .nvof = nvof, .amd = amd_settings, .depth = depth_policy,
               .outcome = outcome, .settings = settings};
    return true;
  }

  bool SubmitStaged(Delivery* delivery) {
    if (!staged_.context) return false;
    struct Cleanup {
      GuideSubmission* owner;
      ~Cleanup() { owner->CancelStaged(); }
    } cleanup{this};
    if (!delivery || delivery->context != staged_.context || next_guide_slot != staged_.frame.slot
        || delivery->fence != fence || delivery->value != submitted) return false;
    return Submit(queue.Get(), staged_.frame, staged_.shader, delivery, staged_.input_fence.Get(), staged_.input_value,
                  nullptr, staged_.nvof, nullptr, nullptr, staged_.amd, nullptr, nullptr, false, false,
                  staged_.depth, false, false, false, nullptr, &staged_);
  }

  std::shared_ptr<Reader> ReserveReader(const Delivery& delivery) {
    if (!delivery.context || !delivery.value || delivery.fence.Get() != fence.Get()) return {};
    for (auto& slot : slots) {
      if (!slot || slot->guide_value != delivery.value || slot->source != delivery.context) continue;
      if (slot->reader && !slot->reader->Retired(false)) return {};
      if (!slot->reader) slot->reader = std::make_shared<Reader>();
      slot->reader->recording.store(true, std::memory_order_release);
      return slot->reader;
    }
    return {};
  }

  // The same slot and queue tail own both motion fields. Keep the original
  // delivery (and its reader) for callers that require game motion.
  std::optional<Delivery> EstimatedMotion(const Delivery& original) const {
    if (!original.HasNativeMotion() || !original.context || !original.value || original.fence != fence) return {};
    // A later depth normalization can retain both original motion views.
    const Reader* shared_reader = nullptr;
    for (const auto& slot : slots) {
      if (slot && slot->guide_value == original.value && slot->source == original.context) {
        if (slot->reader && slot->reader->producer) shared_reader = slot->reader.get();
        break;
      }
    }
    for (const auto& slot : slots) {
      if (!slot || slot->source != original.context || !slot->scene_motion_source) continue;
      if (slot->guide_value != original.value
          && (!shared_reader || !slot->reader || slot->reader->supplement.get() != shared_reader)) continue;
      const auto& flow = slot->scene_motion;
      if (flow.result != Result::READY || !flow.motion_ready || !flow.motion
          || !original.HasGuides(flow.source_generation, flow.source_sequence)
          || flow.width != original.guides.width || flow.height != original.guides.height
          || (slot->scene_motion_provenance != MotionSourceDx12::AMD_ESTIMATED
              && slot->scene_motion_provenance != MotionSourceDx12::NV_ESTIMATED)) return {};
      auto view = original;
      slot->BindSceneMotion(view.guides, view.motion_source);
      view.context = slot->scene_motion_source;
      view.amd_analysis = slot->scene_motion_amd_analysis;
      view.nvof = slot->scene_nvof;
      view.nvof_settings = slot->scene_nvof_settings;
      view.native_pair_capture = 0;
      view.native_jitter_pixels = {};
      view.native_motion_source = 0;
      view.motion_tag.reset();
      view.discovered_motion = false;
#if defined(NR_NEXUS_DEV_CONTROL)
      view.motion_decoder = {};
#endif
      view.discovered_sr_motion = false;
      view.game_motion_phase_known = false;
      view.raster_jitter_uv.reset();
      view.xefg_snapshot.reset();
      return view;
    }
    return {};
  }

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
      if (slot != nullptr && (slot->fence_value > std::min(completed, signaled)
          || !slot->ReaderRetired())) {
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
      if (!slot->retirement_needs_signal && completed >= slot->fence_value
          && slot->ReaderRetired()) continue;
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
    CancelStaged();
    if (fence == nullptr) return;
    SealTail();
    // A reserved read point may still lack a real queue Signal.
    if (const auto completed = fence->GetCompletedValue(); completed != UINT64_MAX && completed < signaled) {
      fence->SetEventOnCompletion(signaled, nullptr);
    }
  }

  bool HasSceneDepthReaders() const noexcept {
    return std::ranges::any_of(slots, [](const auto& slot) {
      return slot && (slot->scene_depth_input || slot->velocity_input || slot->report.feedback);
    });
  }

  void ReleaseCompletedSceneDepth() noexcept {
    if (!fence || !HasSceneDepthReaders()) return;
    const auto completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX) return;
    for (const auto& slot : slots) {
      if (slot) slot->CollectAudit(std::min(completed, signaled));
      if (slot && (slot->scene_depth_input || slot->velocity_input) && slot->fence_value && slot->fence_value <= std::min(completed, signaled)
          && slot->ReaderRetired()) {
        if (slot->scene_depth_input) slot->inputs[2].Reset();
        slot->scene_depth_input.reset();
        slot->velocity_input.reset();
        slot->alternate_inputs = {};
        slot->velocity_audit.reset();
      }
    }
  }

  void ReleaseCompletedSourceColors(const Delivery& delivery) noexcept {
    CancelStaged();
    const auto completed = (fence != nullptr ? fence->GetCompletedValue() : UINT64_MAX);
    const auto release_uploads = [](const std::shared_ptr<Dx12Context>& source) noexcept {
      if (source != nullptr && source->native != nullptr && source->module != nullptr
          && source->module->release_completed_nvof_sources != nullptr) {
        source->module->release_completed_nvof_sources(source->native);
      }
    };
    release_uploads(delivery.context);
    release_uploads(scene_motion_context);
    for (auto& slot : slots) {
      if (slot == nullptr) continue;
      release_uploads(slot->source);
      release_uploads(slot->scene_motion_source);
      if (completed != UINT64_MAX && slot->fence_value != 0 && slot->fence_value <= std::min(completed, signaled)) {
        slot->inputs[0].Reset();
      }
    }
  }

  void RetireCompleted(Delivery* delivery) {
    CancelStaged();
    if (fence == nullptr) return;
    SealTail();
    const auto completed = fence->GetCompletedValue();
    for (auto& slot : slots) {
      if (slot != nullptr && (completed == UINT64_MAX
          || (slot->fence_value <= std::min(completed, signaled)
              && slot->ReaderRetired()))) {
        slot->source.reset();
        slot->scene_motion_source.reset();
        slot->submitted_camera_fence.Reset();
        slot->xefg_snapshot_commands.Reset();
        slot->xefg_snapshot.reset();
        slot->inputs = {};
        slot->scene_depth_input.reset();
        slot->velocity_input.reset();
        slot->alternate_inputs = {};
        slot->velocity_audit.reset();
        slot->report = {};
        slot->tagged_depth_copy.reset();
        slot->input_fence.Reset();
        slot->pending_commit = {};
        slot->fence_value = slot->guide_value = slot->edit_value = 0;
        slot->ReleaseEdit();
      }
    }
    if (delivery != nullptr && delivery->fence.Get() == fence.Get() && completed >= delivery->value) {
      *delivery = {};
    }
  }

  // FG can normalize the game's tags before the application color turn.
  // Reuse that submission without consuming the tags or producing guides again.
  bool EditSubmitted(ID3D12CommandQueue* owner, FrameDx12 frame, const Delivery& delivery,
                     const SceneEditDx12& edit, ReadPoint* read_point = nullptr) {
    if (owner == nullptr || queue.Get() != owner || delivery.fence != fence || delivery.edited
        || !delivery.HasGuides(frame.source_generation, frame.source_sequence) || !SealTail()) return false;
    for (uint32_t index = 0; index < slots.size(); ++index) {
      auto* slot = slots[index].get();
      if (!slot || slot->guide_value != delivery.value || slot->source != delivery.context) continue;
      if (!renodx::utils::directx::SameNativeObject(slot->inputs[0].Get(), frame.color)) return false;
      frame.slot = index;
      if (!QueueSceneEdit(slot, frame, delivery.guides, delivery.motion_source, delivery.depth_binding,
                          edit, fence->GetCompletedValue(), &delivery)) return true;
      tail_slot = index;
      slot->fence_value = slot->edit_value = ++submitted;
      if (slot->reader && slot->reader->producer) slot->reader->producer.value = submitted;
      if (read_point != nullptr) *read_point = {.fence = fence, .value = submitted};
      const bool sealed = SealTail() || (SUCCEEDED(device->GetDeviceRemovedReason()) && SealTail());
      edit.settle(edit.context, true, sealed ? fence.Get() : nullptr, sealed ? submitted : 0);
      return sealed;
    }
    return false;
  }

  bool Submit(ID3D12CommandQueue* owner, FrameDx12 frame, Shader shader, Delivery* delivery,
              ID3D12Fence* input_fence = nullptr, uint64_t input_value = 0,
              const MediaTicketDx12* = nullptr, NvofOptionDx12 nvof = {},
              const Shader* camera = nullptr, const SceneEditDx12* edit = nullptr,
              AmdAnalysisSettings amd_settings = {}, const Shader* camera_depth_domain = nullptr,
              ReadPoint* read_point = nullptr, bool = false, bool = false,
              std::optional<DepthPolicy> depth_policy = std::nullopt, bool snapshot_for_xefg = false,
              bool early_camera_completion = false, bool native_only = false,
              const NativeStates* native_states = nullptr, const StagedNvof* staged = nullptr,
              bool separate_flow = false, const std::shared_ptr<ID3D12Resource>& confirmed_scene_depth = {},
              bool video_nr = false, const SceneMotionDx12* scene = nullptr, DiscoveredSr12 discovered_sr = {},
              CompositionSourceDx12 composition_source = {}, uint32_t composition_flags = 0) {
    if (read_point != nullptr) *read_point = {};
    if (owner == nullptr || frame.color == nullptr || delivery == nullptr) return false;
    if (staged_.context && !staged) {
      if (frame.source_generation == staged_.frame.source_generation
          && frame.source_sequence == staged_.frame.source_sequence) return false;
      CancelStaged();
    }
    // A camera-only producer cannot displace an independently supplied game M.
    // Keep its transform for an explicitly marked hole in a borrowed field.
    const auto* offered_camera = scene;
    if (scene && frame.native_motion && scene->velocity_format == DXGI_FORMAT_UNKNOWN) scene = nullptr;
    const bool discovered_depth = scene != nullptr;
    if (!scene && native_states) scene = native_states->DepthCamera(frame);
    const bool scene_input = scene != nullptr;
    if (scene) {
      depth_policy = DepthPolicy::FIXED_PLANE;
      if (!frame.native_motion) frame.motion_includes_jitter = false;
      if (staged || frame.reset) {
        frame.native_motion = nullptr;
        scene = nullptr;
      }
    }
    const bool video_flow = !scene && native_only && video_nr && separate_flow && native_states != nullptr;
    const auto flow_nvof = nvof;
    // The dedicated native recorder also supports a single supplied
    // field. Consumers decide whether that result is sufficient.
    const auto normalize_only = [&](bool partial) {
      if (frame.motion_includes_jitter && (!frame.native_jitter_known
          || !std::isfinite(frame.native_jitter_u) || !std::isfinite(frame.native_jitter_v))) {
        frame.native_motion = nullptr;
      }
      if (frame.media_body.sample != 0
          || (partial ? !frame.native_motion && !frame.native_depth && !scene : !frame.native_motion || !frame.native_depth)) return false;
      frame.want_estimated_depth = false;
      nvof = {};
      camera = nullptr;
      return true;
    };
    if (native_only && !normalize_only(scene_input || (!edit && (video_nr || native_states != nullptr)))) return false;
    CollectRetired();
    if (queue != nullptr && queue.Get() != owner) {
      RetireCompleted(delivery);
      const auto completed = fence->GetCompletedValue();
      if (completed != UINT64_MAX && (signaled != submitted || completed < submitted
          || std::ranges::any_of(slots, [](const auto& slot) {
               return slot != nullptr && (!slot->ReaderRetired());
             }))) {
        return false;
      }
      slots = {};
      scene_motion_context.reset();
      fence.Reset();
      camera_fence.Reset();
      queue.Reset();
      device.Reset();
      submitted = signaled = 0;
      video_source_tail_ = 0;
      next_guide_slot = tail_slot = 0;
      claimed_source = {};
      may_normalize_failed_claim = false;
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
    if (depth_policy.has_value()) {
      depth_policy = DepthPolicy::FIXED_PLANE;
    }
    Slot* earlier = nullptr;
    if (depth_policy.has_value() && !body_only) {
      const SourceVersion source{.generation = frame.source_generation, .sequence = frame.source_sequence,
          .color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(frame.color)),
          .writer = reinterpret_cast<uintptr_t>(input_fence), .write_value = input_value, .color_space = frame.color_space,
          .x = frame.visible_x, .y = frame.visible_y, .width = frame.visible_width, .height = frame.visible_height};
      // An early producer that never executed cannot block a later read of
      // the same frame's already captured native fields.
      const bool recover_native_fields = source == claimed_source && may_normalize_failed_claim && !edit && !staged
          && (!native_only || native_states != nullptr);
      // Only this exact writer and frame can lend its normalized depth.
      // A plane or another frame never supplies a camera reconstruction.
      if (scene && !frame.native_depth && (source != claimed_source || recover_native_fields || !delivery->SuppliedDepth())) {
        if (native_only) return false;
        scene = nullptr;
        frame.native_motion = nullptr;
      }
      if (recover_native_fields && !native_only) {
        // The host may reach Present without any effects. Reclaim only the
        // current raw fields, never a second optical-flow attempt on S.
        if (!normalize_only(true)) return false;
        native_only = true;
      }
      if (source == claimed_source && !recover_native_fields) {
        if (!delivery->HasGuides(source.generation, source.sequence) || delivery->fence.Get() != fence.Get()
            || delivery->context == nullptr) return false;
        const bool replace_picture = delivery->picture_motion && (frame.native_motion || !delivery->SuppliedDepth());
        const bool current_motion = frame.native_motion && native_states
            && (native_states->coverage || native_states->current_motion) && !frame.motion_includes_jitter;
        if (current_motion && delivery->reset) frame.reset = true;
        if (frame.reset) scene = nullptr;
        if ((delivery->SuppliedMotion() && !replace_picture) || ((delivery->reset || frame.reset) && !current_motion)
            || (frame.motion_includes_jitter && (!frame.native_jitter_known
                || !std::isfinite(frame.native_jitter_u) || !std::isfinite(frame.native_jitter_v)))) {
          frame.native_motion = nullptr;
          scene = nullptr;
        }
        // A Carrier import can be resolved only once. Project from its
        // private guide when S already read it. A separate raw t2 is legal.
        if (delivery->SuppliedDepth() && (!scene || (native_states && native_states->carrier
            && frame.native_depth == native_states->carrier->image
            && delivery->carrier_depth == native_states->carrier->history
            && delivery->native_depth_source == reinterpret_cast<uintptr_t>(frame.native_depth)))) {
          frame.native_depth = nullptr;
        }
        if (!frame.native_motion && !frame.native_depth && !scene) {
          if (edit == nullptr || delivery->depth_binding == DepthBindingDx12::UNAVAILABLE) return true;
          return EditSubmitted(owner, frame, *delivery, *edit, read_point);
        }
        for (const auto& prior : slots) {
          if (prior && prior->guide_value == delivery->value && prior->source == delivery->context) earlier = prior.get();
        }
        if (!earlier || (earlier->reader && earlier->reader->supplement)
            || (edit && (delivery->edited || earlier->edit_value)) || staged) return false;
        // Record only the newly supplied fields on the same color history.
        // A late native-only read can safely use an existing shared recorder.
        nvof = {};
        camera = nullptr;
        snapshot_for_xefg = false;
        frame.want_estimated_depth = false;
      }
      if (source.generation == claimed_source.generation && source.sequence < claimed_source.sequence) return false;
      if (!earlier && source.generation == claimed_source.generation && source.sequence == claimed_source.sequence) {
        // A newly written S with the same source clock cannot reuse the
        // previous product or its history on the companion.
        *delivery = {};
        frame.reset = true;
      }
      claimed_source = source;
      may_normalize_failed_claim = !earlier && !native_only && !edit;
    }
    const auto index = next_guide_slot;
    auto& ring_slot = slots[index];
    if (completed == UINT64_MAX || (ring_slot != nullptr
        && (completed < ring_slot->fence_value || !ring_slot->ReaderRetired()))) return false;
    if (ring_slot == nullptr) {
      auto created = std::make_unique<Slot>();
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&created->allocator)))) return false;
      ring_slot = std::move(created);
    }
    auto& slot = *ring_slot;
    if (earlier == &slot) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    slot.sparse_sample.Collect(queue.Get(), fence.Get());
#endif
    if (slot.reader && (slot.reader->supplement || slot.reader->producer)) slot.reader.reset();
    if (earlier) {
      if (!earlier->reader) earlier->reader = std::make_shared<Reader>();
      if (!slot.reader) slot.reader = std::make_shared<Reader>();
    }
    if (completed != UINT64_MAX && !frame.reset) slot.CollectAudit(std::min(completed, signaled));
    slot.report = {};
    slot.guide_value = slot.edit_value = 0;
    if (edit == nullptr && slot.edit_device != nullptr) slot.ReleaseEdit();
    slot.scene_motion_source.reset();
    if (!snapshot_for_xefg) {
      slot.xefg_snapshot_commands.Reset();
      slot.xefg_snapshot.reset();
    }
    // Reserve only after same-frame supplements have dropped any depth
    // already provided by a prior reader. Both inputs have a fenced owner.
    const bool retained_depth = scene && earlier && !frame.native_depth && delivery->SuppliedDepth();
    CarrierRead carrier(frame, native_states);
    // A supplement can drop an already delivered D. Carrier D is always
    // normalized to near-one, regardless of the original projection.
    if (!frame.native_depth || carrier.depth) composition_flags &= ~SCENE_COMPOSE_DEPTH_DIRECTION_UNKNOWN;
    const bool scene_depth = frame.native_depth && !frame.reset
        && (carrier.depth || frame.native_depth == confirmed_scene_depth.get());
    bool snapshot_available = snapshot_for_xefg && edit == nullptr && !body_only
        && depth_policy.has_value() && frame.native_motion == nullptr && (frame.native_depth == nullptr || scene_depth)
        && (slot.xefg_snapshot == nullptr || slot.xefg_snapshot.use_count() == 1);
    if (snapshot_available && slot.xefg_snapshot == nullptr) {
      try {
        slot.xefg_snapshot = std::make_shared<standalone_xefg::EarlyGuides>();
      } catch (const std::bad_alloc&) {
        snapshot_available = false;
      }
    }
    if (FAILED(slot.allocator->Reset())) return false;
    const auto guide_open = slot.commands != nullptr
        ? slot.commands->Reset(slot.allocator.Get(), nullptr)
        : device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                    IID_PPV_ARGS(&slot.commands));
    if (FAILED(guide_open)) return false;
    const auto desc = frame.color->GetDesc();
    const auto& current = delivery->context;
    const auto settings = (body_only || video_flow ? AmdAnalysisSettings{} : amd_settings);
    const auto active = AnalysisSourceExtent(static_cast<uint32_t>(desc.Width), desc.Height,
        frame.visible_x, frame.visible_y, frame.visible_width, frame.visible_height);
    const auto analysis = AmdAnalysisExtent(static_cast<uint32_t>(desc.Width), desc.Height, settings, active);
    if (!earlier && (current == nullptr || current->width != desc.Width || current->height != desc.Height
        || current->format != desc.Format || current->device != device.Get() || current->requested_analysis != analysis
        || current->native_only != native_only)) {
      if (staged) {
        if (FAILED(slot.commands->Close())) slot.commands.Reset();
        return false;
      }
      delivery->context = std::make_shared<Dx12Context>(device.Get(), static_cast<uint32_t>(desc.Width),
                                                        desc.Height, desc.Format, shader, 0, 0, !body_only, !body_only, body_only, settings, active, native_only);
    }
    auto producer = delivery->context;
    // An abandoned command list must not publish its luminance history,
    // pending costs or future fence point. Older submitted slots keep their
    // own references. A supplied SDK vector always wins before this stage.
    std::shared_ptr<Dx12Context::VelocityAudit> audit;
    uint64_t audit_generation = 0;
    bool decoded_motion = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    scene_feed::database::RuleUse decoder;
#endif
    const auto* scene_input_camera = scene;
    SparseMotionDx12 sparse;
    if (frame.native_motion && native_states && producer->CanComposePicture()) {
      // Only the new options entry understands a separate coverage
      // plane. An older companion keeps using the original decoded UVs.
      if (native_states->coverage && producer->module->record_scene_compose_options) {
        const auto size = frame.native_motion->GetDesc();
        sparse = {.packed = native_states->coverage, .format = DXGI_FORMAT_R8_UINT,
                  .width = static_cast<UINT>(std::lround(static_cast<float>(size.Width) * frame.motion_view_scale_x)),
                  .height = static_cast<UINT>(std::lround(static_cast<float>(size.Height) * frame.motion_view_scale_y)),
                  .empty = SparseMotionDx12::Empty::COVERAGE_R8};
      } else if (carrier.motion && frame.native_depth) {
        if (const auto* extra = bridge::CurrentSceneEx(carrier.view->key)) sparse = extra->sparse;
      }
    }
    // Audit, decode and compose the same selected DSV. A through-Present
    // snapshot is populated once, before any of these readers run.
    const bool copied_depth = native_states && native_states->depth_copy.Prepare(slot.commands.Get(), frame.native_depth);
    const bool audit_motion = !frame.native_motion && native_states && native_states->velocity.owner;
    const bool audit_depth = native_states && frame.native_depth && native_states->candidates.views.depth.key
        && native_states->candidates.views.depth.resource == frame.native_depth;
    if (!earlier && !staged && (audit_motion || audit_depth)) {
      const auto& raw = native_states->velocity;
      audit = std::move(producer->velocity_audit);
      if (!audit) audit = std::make_shared<Dx12Context::VelocityAudit>();
      audit_generation = scene_feed::Generation();
      if (frame.reset || producer->velocity_epoch != frame.source_generation
          || producer->velocity_generation != audit_generation) audit->Discontinuity();
      auto inputs = native_states->candidates.views;
      const auto depth_view = frame.native_depth ? frame.native_depth->GetDesc() : D3D12_RESOURCE_DESC{};
      if (!audit_motion) inputs.motion = {};
      if (!audit_depth) inputs.other_depth = {};
      if (frame.native_depth != inputs.depth.resource) {
        inputs.depth = {};
        if (frame.native_depth) {
          const auto pixels = [](float fraction, UINT64 size) {
            return std::isfinite(fraction) && fraction >= 0 && fraction <= 1
                       ? static_cast<UINT>(std::lround(fraction * static_cast<float>(size))) : 0u;
          };
          inputs.depth = {.resource = frame.native_depth,
                          .format = dx12::NativeDepthSrvFormat(depth_view),
                          .width = pixels(frame.depth_view_scale_x, depth_view.Width),
                          .height = pixels(std::abs(frame.depth_view_scale_y), depth_view.Height),
                          .state = native_states->depth, .reversed = frame.native_depth_inverted,
                          .x = pixels(frame.depth_view_offset_x, depth_view.Width),
                          .y = pixels(frame.depth_view_offset_y, depth_view.Height)};
        }
      }
      inputs.camera = scene_input_camera;
      const auto width = audit_motion ? raw.width : inputs.depth.width;
      const auto height = audit_motion ? raw.height : inputs.depth.height;
      audit->SetReadingLayout({.depth = depth_view.Format,
          .same_grid = inputs.depth.width == width && inputs.depth.height == height,
          .offset = inputs.depth.x || inputs.depth.y, .source_layout = raw.motion_layout});
      // A cropped Present color does not move either attachment's origin.
      audit->SetSourceView(DXGI_FORMAT_UNKNOWN, frame.visible_x, frame.visible_y,
                           frame.visible_width, frame.visible_height, false);
      const auto sequence = frame.source_sequence;
      auto* decoded = audit->Record(device.Get(), slot.commands.Get(), frame.color,
          audit_motion ? static_cast<ID3D12Resource*>(raw.owner.get()) : nullptr, audit_motion ? raw.key : 0,
          sequence, frame.reset ? 0 : raw.reference, index, completed, submitted + 1, width, height, frame.color_state,
          raw.state, raw.format, raw.family, audit_motion ? &sparse : nullptr, &inputs);
      if (decoded && audit_motion) {
        scene = nullptr;
        nvof = {};
        frame.native_motion = decoded;
        frame.motion_to_uv_x = frame.motion_to_uv_y = 1.f;
        frame.motion_view_scale_x = static_cast<float>(raw.width) / static_cast<float>(desc.Width);
        frame.motion_view_scale_y = static_cast<float>(raw.height) / static_cast<float>(desc.Height);
        frame.motion_view_offset_x = frame.motion_view_offset_y = 0.f;
        frame.motion_includes_jitter = false;
        decoded_motion = true;
#if defined(NR_NEXUS_DEV_CONTROL)
        decoder = audit->Decoder();
#endif
      }
    }
    SceneMotionDx12 turned;
    const auto* rows = audit ? audit.get() : producer->velocity_audit.get();
    if (audit_depth && rows && (audit || (producer->velocity_epoch == frame.source_generation
                                          && producer->velocity_generation == scene_feed::Generation()))
        && rows->DepthRows(native_states->candidates.views.depth.key).flipped) {
      frame.depth_view_scale_y = -std::abs(frame.depth_view_scale_y);
      if (native_states->candidates.depth_phase) frame.native_jitter_v = -frame.native_jitter_v;
      if (scene_input_camera && scene_input_camera == offered_camera) {
        turned = *scene_input_camera;
        ::scene_feed::live_policy::TurnCameraRows(turned.camera);
        scene_input_camera = &turned;
        if (scene) scene = &turned;
      }
    }
    if (scene && ((!frame.native_depth && !retained_depth) || !producer->module
        || !producer->module->record_scene_guides || !scene->Matches(frame))) {
      // Keep the ordinary estimation choice and independent D. Never feed
      // packed velocity to an older companion as dense floating-point M.
      scene = nullptr;
      frame.native_motion = nullptr;
      if ((native_only && !frame.native_depth) || (earlier && (!frame.native_depth || delivery->SuppliedDepth()))) {
        if (FAILED(slot.commands->Close())) slot.commands.Reset();
        return earlier != nullptr;
      }
    }
    if (scene) camera = nullptr;
    if (camera != nullptr && !body_only) producer->EnableCamera(*camera, camera_depth_domain);
    const auto value = submitted + 1;
    frame.commands = slot.commands.Get();
    frame.slot = index;
    NativeRead guide_read(frame, native_states);
    auto* const motion_input = frame.native_motion;
    SceneCompositionDx12 composition;
    bool recorded_composition = false;
    const bool masked = sparse.Masked();
    const bool fill_sparse = sparse.packed && (frame.native_depth || masked);
    const bool compose = !staged && !body_only && producer->CanComposePicture()
        && (masked || (!earlier && (fill_sparse || scene || (!native_only && !motion_input))));
    // The decoded UV and its R8 plane share the slot through guide
    // normalization. Raw attachment reads still finish after composition.
    NativeStates packed_states;
    if (compose && fill_sparse) {
      packed_states.motion = masked ? native_states->coverage_state
          : carrier.motion ? D3D12_RESOURCE_STATE_COMMON : native_states->velocity.state;
    }
    NativeRead packed_read(frame.commands, sparse.packed, nullptr, compose && fill_sparse
        && !(packed_states.motion & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) ? &packed_states : nullptr);
    if (compose) {
      const auto* camera_for_fill = carrier.motion || masked ? offered_camera : scene_input_camera;
      if (masked && !camera_for_fill && native_states->depth_camera) camera_for_fill = &*native_states->depth_camera;
      if (fill_sparse && camera_for_fill && !camera_for_fill->MatchesCamera(frame)) camera_for_fill = nullptr;
      if (!frame.native_depth) composition_source.observed_depth = 0;
      else if (carrier.depth) composition_source.observed_depth = carrier.view->history.resource_generation;
      recorded_composition = scene_feed::RecordSceneComposition(*producer->module,
          producer->native, &frame, fill_sparse ? camera_for_fill : scene, scene_feed::Generation(), &composition,
          fill_sparse ? &sparse : nullptr, composition_source, composition_flags);
      if (!masked) packed_read.Restore();
    }
    const bool composed_motion = recorded_composition && composition.Bind(frame);
#if defined(NR_NEXUS_DEV_CONTROL)
    scene_feed::refinements.Bound(composed_motion, composition);
#endif
    // Do not ask the legacy projector to reconstruct with the camera
    // the composer just put to rest. Direct vectors and D stay intact.
    if (composed_motion || (recorded_composition && composition.camera_resting && !motion_input)) scene = nullptr;
    if (composed_motion || scene) nvof = {};
    NvofSettingsReceiptDx12 nvof_settings;
    NvofOutcomeDx12 nvof_outcome;
    if (staged) {
      nvof_settings = staged->settings;
      nvof_outcome = staged->outcome;
    } else if (nvof && !body_only) {
      nvof_outcome = producer->StageNvof(frame, queue.Get(), nvof, input_fence, input_value, &nvof_settings);
    }
    const auto discard_pending = [&] {
      if (camera != nullptr && !body_only && producer->module->discard_camera != nullptr) {
        producer->module->discard_camera(producer->native, &frame);
      }
      if (nvof && !body_only && !staged) {
        // Staging can have submitted its own snapshot even when the main
        // list was rejected. Leave its owner to drain the actual GPU use.
        producer->DiscardNvof(frame);
      }
      if (!earlier) delivery->context.reset();
    };
    OutputDx12 output;
    MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
    AmdFlowReceiptDx12 amd_flow;
    const auto result = producer->Record(frame, &output, nullptr, &motion_source, settings.refinement, &amd_flow,
                                         nullptr, depth_policy, scene, carrier.motion && native_states && native_states->current_motion);
#if defined(NR_NEXUS_DEV_CONTROL)
    // Before restoring the shared inputs, read the exact three resources used
    // on this list. Never map until the same guide slot's real signal retires.
    constexpr auto sample_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const bool sampled = masked && compose && result == Result::READY && output.motion_ready
        && motion_source == MotionSourceDx12::NATIVE && sparse.width == output.width && sparse.height == output.height
        && xefg_stage_timing::SparseGuideSamplesEnabled()
        && slot.sparse_sample.Record(device.Get(), frame.commands,
            {.epoch = frame.source_generation, .sequence = frame.source_sequence, .fixed_view = true,
             .sparse_view = true, .normalization = true, .composed = composed_motion},
            0, 0, output.width, output.height,
            {{{motion_input, sample_state}, {output.motion, sample_state}, {sparse.packed, sample_state}}});
#endif
    packed_read.Restore();
    guide_read.Restore();
    // A late fallback would copy the application's post-effects colour.
    // Only submit a recording that consumed the exact staged NVOF product.
    const bool valid_record = staged
        ? result == Result::READY && motion_source == MotionSourceDx12::NV_ESTIMATED
            && output.motion_ready && output.source_generation == frame.source_generation
            && output.source_sequence == frame.source_sequence
        : (result == Result::READY || result == Result::WARMING);
    const auto guide_close = slot.commands->Close();
    // Older companions can replay the earlier receipt unchanged. Never
    // relabel such a replay as a new SDK read or a real depth plane.
    const bool new_motion = earlier && (frame.native_motion || scene) && motion_source == MotionSourceDx12::NATIVE
        && output.motion_ready && output.motion && output.motion != delivery->guides.motion;
    const bool new_depth = earlier && frame.native_depth && output.depth_ready
        && output.depth && output.depth != delivery->guides.depth;
    if (FAILED(guide_close) || !valid_record || (earlier && ((!new_motion && !new_depth)
        || output.source_generation != frame.source_generation || output.source_sequence != frame.source_sequence
        || output.width != delivery->guides.width || output.height != delivery->guides.height))) {
      discard_pending();
      if (FAILED(guide_close)) slot.commands.Reset();
      return false;
    }
    if (earlier) {
      if (!new_motion) {
        output.motion = delivery->guides.motion;
        output.motion_ready = delivery->guides.motion_ready;
        output.confidence = delivery->guides.confidence;
        motion_source = delivery->motion_source;
        output.result = delivery->guides.result;
      }
      if (!new_depth) {
        output.depth = delivery->guides.depth;
        output.depth_ready = delivery->guides.depth_ready;
      }
      output.source_color = delivery->guides.source_color;
      output.dispatched_sources = delivery->guides.dispatched_sources;
    }
    bool ordered_by_nvof = (nvof_outcome.result == Result::READY || nvof_outcome.result == Result::WARMING);
    const bool use_native_motion = !scene && !composed_motion && frame.native_motion != nullptr
        && (!frame.motion_includes_jitter || (frame.native_jitter_known && std::isfinite(frame.native_jitter_u)
                                              && std::isfinite(frame.native_jitter_v)));
    if (!earlier && use_native_motion && (video_flow || (separate_flow && !native_only && motion_source == MotionSourceDx12::NATIVE))) {
      // Only an explicit second flow reader needs a separate estimate.
      const auto flow_analysis = video_flow
          ? AmdAnalysisExtent(producer->width, producer->height, amd_settings, active) : analysis;
      if (scene_motion_context == nullptr || scene_motion_context->width != producer->width
          || scene_motion_context->height != producer->height || scene_motion_context->format != producer->format
          || scene_motion_context->requested_analysis != flow_analysis) {
        scene_motion_context = std::make_shared<Dx12Context>(device.Get(), producer->width, producer->height,
            producer->format, shader, 0, 0, false, false, false, amd_settings, active);
      }
      const auto opened = (slot.scene_motion_commands != nullptr
          ? slot.scene_motion_commands->Reset(slot.allocator.Get(), nullptr)
          : device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
                                      nullptr, IID_PPV_ARGS(&slot.scene_motion_commands)));
      if (FAILED(opened)) {
        slot.scene_motion_commands.Reset();
      } else {
        auto scene_frame = frame;
        scene_frame.commands = slot.scene_motion_commands.Get();
        scene_frame.native_motion = nullptr;
        // SDK tags have returned to the game's declared states. The NR
        // estimate reads only color and reuses the normalized depth later.
        if (video_flow) scene_frame.native_depth = nullptr;
        scene_frame.want_estimated_depth = false;
        slot.scene_nvof = {};
        slot.scene_nvof_settings = {};
        if (flow_nvof) {
          slot.scene_nvof = scene_motion_context->StageNvof(scene_frame, queue.Get(), flow_nvof, input_fence,
                                                           input_value, &slot.scene_nvof_settings);
          ordered_by_nvof |= (slot.scene_nvof.result == Result::READY || slot.scene_nvof.result == Result::WARMING);
        }
        AmdFlowReceiptDx12 flow;
        const auto result = [&] {
          const NativeRead read(scene_frame, native_states);
          return scene_motion_context->Record(scene_frame, &slot.scene_motion, nullptr,
              &slot.scene_motion_provenance, amd_settings.refinement, &flow);
        }();
        const auto closed = slot.scene_motion_commands->Close();
        if (SUCCEEDED(closed) && (result == Result::READY || result == Result::WARMING)) {
          slot.scene_motion_source = scene_motion_context;
          slot.scene_motion_amd_analysis = ObserveAmdAnalysis(scene_motion_context->analysis,
              {.width = producer->width, .height = producer->height}, frame, slot.scene_motion_provenance,
              slot.scene_motion, flow);
        } else {
          scene_motion_context->DiscardNvof(scene_frame);
          scene_motion_context.reset();
        }
      }
    }
    if (input_fence != nullptr && !ordered_by_nvof && FAILED(queue->Wait(input_fence, input_value))) {
      if (slot.scene_motion_source != nullptr) {
        slot.scene_motion_source->DiscardNvof(frame);
        slot.scene_motion_source.reset();
        scene_motion_context.reset();
      }
      discard_pending();
      return false;
    }
    slot.velocity_input = audit && audit_motion ? native_states->velocity.owner : nullptr;
    if (audit) slot.alternate_inputs = native_states->candidates.owners;
    else slot.alternate_inputs = {};
    slot.velocity_audit = audit;
    slot.source = std::move(producer);
    slot.inputs = {frame.color, motion_input, copied_depth ? native_states->depth_copy.source : frame.native_depth,
                   compose && masked ? sparse.packed : nullptr};
    slot.tagged_depth_copy = copied_depth ? native_states->depth_copy.target : nullptr;
    slot.scene_depth_input = frame.native_depth == confirmed_scene_depth.get() ? confirmed_scene_depth : nullptr;
    slot.input_fence = input_fence;
    ID3D12CommandList* lists[]{slot.commands.Get()};
    const auto commit_camera = slot.source->module->commit_camera;
    if (early_camera_completion && !body_only && camera != nullptr && commit_camera != nullptr
        && frame.native_motion != nullptr && frame.native_depth != nullptr && camera_fence == nullptr) {
      device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&camera_fence));
    }
    if (depth_policy.has_value() && !body_only) may_normalize_failed_claim = false;
    queue->ExecuteCommandLists(1, lists);
    carrier.executed = true;
    if (recorded_composition) slot.source->module->submit_scene_compose(slot.source->native, queue.Get());
    if (audit) {
      // Report only to the stream whose submitted views supplied the pair.
      const auto& candidates = native_states->candidates;
      bridge::MotionFeedback feedback;
      if (candidates.feedback && audit->TakeFeedback(feedback)) {
        candidates.feedback(candidates.device, candidates.queue, frame.source_generation, feedback);
      }
      if (candidates.feedback && audit->HasPending()) {
        slot.report = {candidates.device, candidates.queue, frame.source_generation, audit_generation, candidates.feedback};
      }
      slot.source->velocity_epoch = frame.source_generation;
      slot.source->velocity_generation = audit_generation;
      slot.source->velocity_audit = std::move(audit);
    }
    // From Execute onward only the actual queue tail may release this read.
    if (staged) staged_ = {};
    if (early_camera_completion && !body_only && camera != nullptr && commit_camera != nullptr
        && frame.native_motion != nullptr && frame.native_depth != nullptr && camera_fence != nullptr
        && SUCCEEDED(queue->Signal(camera_fence.Get(), value))) {
      // The gather/readback is in the guide list. This earlier point does not
      // release any guide, edit, or input resources; those use the full tail.
      slot.submitted_camera_fence = camera_fence;
      const SubmittedDx12 receipt{.fence = slot.submitted_camera_fence.Get(), .value = value,
          .source_generation = frame.source_generation, .source_sequence = frame.source_sequence, .slot = frame.slot};
      commit_camera(slot.source->native, &receipt);
    }
    if (slot.scene_motion_source != nullptr) {
      ID3D12CommandList* motion_lists[]{slot.scene_motion_commands.Get()};
      queue->ExecuteCommandLists(1, motion_lists);
    }
    const auto adopted_policy = (slot.source->module->record_shared_guides != nullptr ? depth_policy : std::nullopt);
    auto depth_binding = DepthBindingDx12::UNAVAILABLE;
    if (earlier && !new_depth) {
      depth_binding = delivery->depth_binding;
    } else if (output.depth_ready && frame.native_depth != nullptr) {
      depth_binding = DepthBindingDx12::NATIVE;
    } else if (output.depth_ready && adopted_policy.has_value()) {
      depth_binding = DepthBindingDx12::FIXED_PLANE;
    }
    std::shared_ptr<const standalone_xefg::EarlyGuides> xefg_snapshot;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t xefg_snapshot_submit_qpc = 0;
#endif
    // The early turn precedes the color edit. Seal a pair written on this queue.
    if (snapshot_available && adopted_policy.has_value()
        && (!scene_depth || (depth_binding == DepthBindingDx12::NATIVE && result == Result::READY
            && output.depth != frame.native_depth))
        && (motion_source == MotionSourceDx12::AMD_ESTIMATED || motion_source == MotionSourceDx12::NV_ESTIMATED)
        && output.motion_ready && output.depth_ready && output.motion != nullptr && output.depth != nullptr
        && frame.source_generation != 0 && frame.source_sequence != 0
        && output.source_generation == frame.source_generation && output.source_sequence == frame.source_sequence
        && output.width == desc.Width && output.height == desc.Height) {
      const std::array originals{output.motion, output.depth};
      const std::array formats{DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16_FLOAT};
      std::array descriptions{output.motion->GetDesc(), output.depth->GetDesc()};
      const bool compatible = std::ranges::all_of(descriptions, [&](const auto& image) {
        return image.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && image.Width == output.width
            && image.Height == output.height && image.DepthOrArraySize == 1 && image.MipLevels == 1
            && image.SampleDesc.Count == 1 && image.SampleDesc.Quality == 0;
      });
      if (compatible && descriptions[0].Format == formats[0] && descriptions[1].Format == formats[1]) {
        auto& snapshot = *slot.xefg_snapshot;
        constexpr auto read_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        bool images_ready = true;
        for (size_t i = 0; i < descriptions.size(); ++i) {
          auto& image = snapshot.images[i];
          auto& shape = descriptions[i];
          if (image != nullptr) {
            const auto existing = image->GetDesc();
            if (existing.Width == shape.Width && existing.Height == shape.Height && existing.Format == shape.Format) {
              continue;
            }
          }
          shape.Alignment = 0;
          shape.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
          shape.Flags = D3D12_RESOURCE_FLAG_NONE;
          if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape, D3D12_RESOURCE_STATE_COMMON,
                                                     nullptr, IID_PPV_ARGS(image.ReleaseAndGetAddressOf())))) {
            images_ready = false;
            break;
          }
        }
        if (images_ready) {
          auto& commands = slot.xefg_snapshot_commands;
          const auto opened = (commands != nullptr ? commands->Reset(slot.allocator.Get(), nullptr)
              : device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
                                          nullptr, IID_PPV_ARGS(&commands)));
          if (SUCCEEDED(opened)) {
            std::array<D3D12_RESOURCE_BARRIER, 4> barriers;
            for (size_t i = 0; i < originals.size(); ++i) {
              barriers[2 * i] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                  .Transition = {originals[i], 0, read_state, D3D12_RESOURCE_STATE_COPY_SOURCE}};
              barriers[2 * i + 1] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                  .Transition = {snapshot.images[i].Get(), 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST}};
            }
            commands->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            for (size_t i = 0; i < originals.size(); ++i) {
              commands->CopyResource(snapshot.images[i].Get(), originals[i]);
            }
            for (auto& barrier : barriers) {
              std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            }
            commands->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            if (SUCCEEDED(commands->Close())) {
              snapshot.originals = {originals[0], originals[1]};
              snapshot.fence = fence;
              snapshot.value = value;
              snapshot.source_epoch = frame.source_generation;
              snapshot.source_sequence = frame.source_sequence;
#if defined(NR_NEXUS_DEV_CONTROL)
              if (xefg_stage_timing::Enabled()) {
                xefg_snapshot_submit_qpc = xefg_stage_timing::Qpc();
              }
#endif
              ID3D12CommandList* copies[]{commands.Get()};
              queue->ExecuteCommandLists(1, copies);
              xefg_snapshot = slot.xefg_snapshot;
            } else {
              commands.Reset();
            }
          } else {
            commands.Reset();
          }
        }
      }
    }
    // The SDK reads the ordered guide pair, including the fixed plane when needed.
    const bool claimed_edit = edit != nullptr && (!depth_policy.has_value() || depth_binding != DepthBindingDx12::UNAVAILABLE)
        && QueueSceneEdit(&slot, frame, output, motion_source, depth_binding, *edit, completed, earlier ? delivery : nullptr);
    tail_slot = index;
    next_guide_slot = (index + 1) % RING_SIZE;
    slot.fence_value = slot.guide_value = ++submitted;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (sampled) slot.sparse_sample.Submitted(submitted);
#endif
    if (earlier) {
      slot.reader->producer = {.fence = fence, .value = submitted};
      earlier->reader->supplement = slot.reader;
    }
    if (claimed_edit) slot.edit_value = submitted;
    if (read_point != nullptr) {
      // This receipt covers the exact Execute even if its first Signal fails.
      *read_point = {.fence = fence, .value = submitted, .copied_depth = copied_depth};
    }
    const SubmittedDx12 commit{.fence = fence.Get(), .value = submitted, .source_generation = frame.source_generation,
                              .source_sequence = frame.source_sequence, .slot = frame.slot};
    if (!body_only) {
      slot.pending_commit = commit;
    }
    if (!SealTail()) {
      const auto removed = device->GetDeviceRemovedReason();
      const bool recovered = claimed_edit && SUCCEEDED(removed) && SealTail();
      if (claimed_edit && !recovered) {
        // Execute happened. Never describe the recorded write as discarded
        // or recycle the consumer's references without its completion proof.
        edit->settle(edit->context, true, nullptr, 0);
      }
      if (!recovered) {
        if (!earlier) delivery->context.reset();
        return false;
      }
    }
    if (carrier.view) carrier.view->Resolve(fence.Get(), submitted, renodx::utils::directx::SameNativeObject);
    if (claimed_edit) edit->settle(edit->context, true, fence.Get(), submitted);
    delivery->guides = output;
    // The delivery (including its context) may be reused. Only the owner
    // of this SR capture can associate native identity and phase with it.
    delivery->native_pair_capture = 0;
    std::optional<std::array<float, 2>> phase;
    if (frame.native_jitter_known && std::isfinite(frame.native_jitter_u) && std::isfinite(frame.native_jitter_v)) {
      phase = std::array{frame.native_jitter_u, frame.native_jitter_v};
    }
    if (!earlier || new_motion) {
      delivery->motion_tag.reset();
      delivery->native_motion_source = 0;
      delivery->discovered_sr_motion = false;
      const bool supplied = output.motion_ready && output.motion && motion_source == MotionSourceDx12::NATIVE;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (supplied && compose && masked) {
        scene_feed::refinements.masked_submissions.fetch_add(1, std::memory_order_relaxed);
        if (composed_motion && !composition.decoded_only) {
          scene_feed::refinements.masked_compositions.fetch_add(1, std::memory_order_relaxed);
        }
      }
#endif
      // A camera-only field, like a picture fit, may yield to a later
      // native vector on the same base frame.
      delivery->picture_motion = supplied && ((composed_motion && !composition.with_vectors) || (scene && !motion_input));
      delivery->reconstructed_motion = supplied && (composed_motion ? !composition.decoded_only
          : scene || (carrier.motion && carrier.fields->kind == bridge::MotionKind::RECONSTRUCTED));
      delivery->discovered_motion = supplied && (composed_motion ? composition.decoded_only
          : decoded_motion || (carrier.motion && carrier.fields->kind == bridge::MotionKind::DISCOVERED));
#if defined(NR_NEXUS_DEV_CONTROL)
      if (delivery->discovered_motion && carrier.motion && carrier.view) {
        decoder = bridge::CurrentSceneDecoder(*carrier.view);
      }
      delivery->motion_decoder = delivery->discovered_motion ? decoder : scene_feed::database::RuleUse{};
#endif
      delivery->game_motion_phase_known = false;
      delivery->raster_jitter_uv = motion_source == MotionSourceDx12::NATIVE ? phase : std::nullopt;
      delivery->nvof = nvof_outcome;
      delivery->nvof_settings = nvof_settings;
      delivery->motion_source = motion_source;
      delivery->amd_analysis = ObserveAmdAnalysis(slot.source->analysis, {.width = slot.source->width, .height = slot.source->height},
                                                  frame, motion_source, output, amd_flow);
    }
    if (!earlier || new_depth) {
      delivery->depth_tag.reset();
      delivery->discovered_sr_depth = false;
      delivery->depth_jitter_uv = frame.native_depth && !frame.native_motion ? phase : std::nullopt;
      delivery->carrier_depth = carrier.depth && output.depth_ready && output.depth
          ? carrier.view->history : bridge::DepthHistory{};
      delivery->discovered_depth = delivery->carrier_depth.resource_generation != 0
          || (discovered_depth && frame.native_depth && output.depth_ready && output.depth);
      delivery->native_depth = frame.native_depth != nullptr;
      delivery->native_depth_inverted = frame.native_depth_inverted;
      delivery->native_depth_convention_known = frame.native_depth && !(composition_flags & SCENE_COMPOSE_DEPTH_DIRECTION_UNKNOWN);
      delivery->native_depth_source = reinterpret_cast<uintptr_t>(frame.native_depth);
      delivery->depth_policy = adopted_policy;
      delivery->depth_binding = depth_binding;
    }
    // A supplement retains the other field and its original producer.
    if (!use_native_motion || (earlier && !new_motion)) {
      discovered_sr.motion = 0;
    }
    if (!frame.native_depth || (earlier && !new_depth)) {
      discovered_sr.depth = 0;
    }
    delivery->AttributeDiscoveredSr12(discovered_sr);
    if (!earlier) {
      delivery->carrier_projection.reset();
      delivery->generator_camera = {};
    }
    if (recorded_composition && slot.source->module->read_generator_camera) {
      slot.source->module->read_generator_camera(slot.source->native, frame.source_generation, frame.source_sequence,
                                                 &delivery->generator_camera);
    }
    if (!composition_source.orthographic && !recorded_composition) {
      // Dense motion skips composition. Keep any game lens independently.
      scene_feed::SupplyGeneratorLens(delivery->generator_camera, composition_source.lens.y > 0.f
          ? composition_source.lens.y : composition_source.vertical_focal);
    }
    if (carrier.fields && carrier.fields->camera_known) {
      delivery->carrier_projection = carrier.fields->view_to_clip;
      scene_feed::SupplyGeneratorLens(delivery->generator_camera, carrier.fields->view_to_clip[5]);
    }
    delivery->UseDepthPhase();
    delivery->reset = frame.reset || (earlier && delivery->reset);
    delivery->fence = fence;
    delivery->value = submitted;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_snapshot_submit_qpc != 0 && xefg_snapshot != nullptr) {
      TraceLoggingWrite(
          xefg_stage_timing::Provider(), "StandaloneXeFGEarlyGuides", TraceLoggingLevel(5),
          TraceLoggingUInt64(xefg_snapshot->source_epoch, "SourceEpoch"),
          TraceLoggingUInt64(xefg_snapshot->source_sequence, "SourceSequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->originals[0].Get()), "SourceMotion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->originals[1].Get()), "SourceDepth"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->images[0].Get()), "Motion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->images[1].Get()), "Depth"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->fence.Get()), "Fence"),
          TraceLoggingUInt64(xefg_snapshot->value, "FenceValue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue.Get()), "Queue"),
          TraceLoggingUInt64(xefg_snapshot_submit_qpc, "SubmitQpc"));
    }
#endif
    delivery->xefg_snapshot = std::move(xefg_snapshot);
    return true;
  }

 private:
  bool QueueSceneEdit(Slot* slot, FrameDx12 frame, const OutputDx12& guides, MotionSourceDx12 motion_source,
                      DepthBindingDx12 depth_binding, const SceneEditDx12& edit,
                      uint64_t completed, const Delivery* prior) {
    if (edit.record == nullptr || edit.settle == nullptr || completed == UINT64_MAX || completed < slot->edit_value) return false;
    auto* recording_device = (edit.recording_device != nullptr ? edit.recording_device : device.Get());
    if (slot->edit_commands == nullptr || slot->edit_device != recording_device) {
      if (!renodx::utils::directx::SameNativeObject(device.Get(), recording_device)) return false;
      constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
      Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
      if (FAILED(recording_device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator)))
          || FAILED(recording_device->CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&commands)))
          || FAILED(commands->Close())) return false;
      slot->edit_allocator = std::move(allocator);
      slot->edit_commands = std::move(commands);
      slot->edit_device = recording_device;
    }
    if (FAILED(slot->edit_allocator->Reset()) || FAILED(slot->edit_commands->Reset(slot->edit_allocator.Get(), nullptr))) return false;
    if (prior) {
      // A replay or a one-field supplement keeps the selected vector's
      // phase. A late replacement M can also use an earlier D's phase.
      frame.reset |= prior->reset;
      const bool retained = guides.motion == prior->guides.motion;
      const auto& phase = retained ? prior->raster_jitter_uv : prior->depth_jitter_uv;
      if (motion_source == MotionSourceDx12::NATIVE && phase && (retained || !frame.native_jitter_known)) {
        frame.native_jitter_known = true;
        frame.native_jitter_u = (*phase)[0];
        frame.native_jitter_v = (*phase)[1];
      }
    }
    frame.commands = slot->edit_commands.Get();
    const bool recorded = edit.record(edit.context, queue.Get(), frame, guides, motion_source, depth_binding);
    const auto closed = frame.commands->Close();
    if (!recorded) return false;
    if (FAILED(closed)) {
      edit.settle(edit.context, false, nullptr, 0);
      return false;
    }
    ExecuteSceneEditDx12(queue.Get(), frame.commands);
    return true;
  }

  void Swap(GuideSubmission& other) noexcept {
    std::swap(staged_, other.staged_);
    std::swap(video_source_tail_, other.video_source_tail_);
    std::swap(claimed_source, other.claimed_source);
    std::swap(may_normalize_failed_claim, other.may_normalize_failed_claim);
    device.Swap(other.device);
    queue.Swap(other.queue);
    fence.Swap(other.fence);
    camera_fence.Swap(other.camera_fence);
    slots.swap(other.slots);
    scene_motion_context.swap(other.scene_motion_context);
    std::swap(next_guide_slot, other.next_guide_slot);
    std::swap(tail_slot, other.tail_slot);
    std::swap(submitted, other.submitted);
    std::swap(signaled, other.signaled);
  }

  bool SealTail() {
    if (signaled == submitted) return true;
    if (!slots[tail_slot]->SignalTail(queue.Get(), fence.Get())) return false;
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
