/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include "dx12.hpp"
#include "fg_dx12.hpp"
#include "dx11_frontend.hpp"
#define NR_NEXUS_TEMPORAL_DXGI_EXPORTS
#include "../temporal_dxgi.hpp"
#undef NR_NEXUS_TEMPORAL_DXGI_EXPORTS

namespace backend = renodx::addons::dlss5::temporal_backend;

extern "C" __declspec(dllexport) backend::Result NexusTemporalCreateDx12(
    const backend::CreateDx12* info, void** context) noexcept {
  if (info == nullptr || context == nullptr || info->abi_version != backend::ABI_VERSION
      || info->device == nullptr || info->width == 0 || info->height == 0
      || info->analysis_width == 0 || info->analysis_height == 0
      || info->guides_shader.data == nullptr || info->guides_shader.size == 0) return backend::Result::INVALID_INPUT;
  *context = nullptr;
  try {
    auto result = std::make_unique<backend::dx12::Context>();
    if (!result->Initialize(*info)) return backend::Result::FAILED;
    *context = result.release();
    return backend::Result::READY;
  } catch (...) { return backend::Result::FAILED; }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordDx12(
    void* context, const backend::FrameDx12* input, backend::OutputDx12* output) noexcept {
  if (context == nullptr || input == nullptr || output == nullptr) return backend::Result::INVALID_INPUT;
  *output = {};
  try { return static_cast<backend::dx12::Context*>(context)->Record(*input, output); }
  catch (...) { return backend::Result::FAILED; }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordWithMotionSourceDx12(
    void* context, const backend::FrameDx12* input, backend::OutputDx12* output,
    backend::MotionSourceDx12* origin) noexcept {
  if (output != nullptr) *output = {};
  if (origin != nullptr) *origin = backend::MotionSourceDx12::UNAVAILABLE;
  if (context == nullptr || input == nullptr || output == nullptr || origin == nullptr) {
    return backend::Result::INVALID_INPUT;
  }
  try {
    return static_cast<backend::dx12::Context*>(context)->Record(*input, output, nullptr, origin);
  } catch (...) {
    return backend::Result::FAILED;
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofDx12(
    void* context, const backend::StageNvofDx12* stage, backend::NvofOutcomeDx12* outcome) noexcept {
  if (context == nullptr || stage == nullptr || stage->source == nullptr || outcome == nullptr) {
    return backend::Result::INVALID_INPUT;
  }
  *outcome = {};
  try { return static_cast<backend::dx12::Context*>(context)->StageNvof(*stage, outcome); }
  catch (...) {
    *outcome = {.result = backend::Result::FAILED, .reason = "nvof_setup_failed"};
    return outcome->result;
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofWithDeviceIdentityDx12(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    const backend::AnalysisExtent* analysis, backend::NvofOutcomeDx12* outcome,
    backend::NvofSettingsReceiptDx12* settings, backend::DeviceIdentityDx12 identify_device) noexcept {
  if (outcome == nullptr || settings == nullptr) return backend::Result::INVALID_INPUT;
  *outcome = {};
  *settings = {};
  if (context == nullptr || stage == nullptr || stage->source == nullptr || tuning == nullptr) {
    return outcome->result = backend::Result::INVALID_INPUT;
  }
  try { return static_cast<backend::dx12::Context*>(context)->StageNvof(*stage, outcome, *tuning, settings, analysis, identify_device); }
  catch (...) {
    *outcome = {.result = backend::Result::FAILED, .reason = "nvof_setup_failed"};
    return outcome->result;
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofWithAnalysisDx12(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    const backend::AnalysisExtent* analysis, backend::NvofOutcomeDx12* outcome,
    backend::NvofSettingsReceiptDx12* settings) noexcept {
  return NexusTemporalStageNvofWithDeviceIdentityDx12(context, stage, tuning, analysis, outcome, settings, nullptr);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofTunedDx12(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    backend::NvofOutcomeDx12* outcome, backend::NvofSettingsReceiptDx12* settings) noexcept {
  return NexusTemporalStageNvofWithAnalysisDx12(context, stage, tuning, nullptr, outcome, settings);
}

extern "C" __declspec(dllexport) void NexusTemporalDiscardNvofDx12(
    void* context, const backend::FrameDx12* frame) noexcept {
  if (context == nullptr || frame == nullptr || frame->slot >= backend::RING_SIZE) return;
  auto* owner = static_cast<backend::dx12::Context*>(context);
  if (owner->nvof_motion != nullptr) {
    owner->nvof_motion->Discard(*frame);
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageMediaDx12(
    void* context, const backend::StageMediaDx12* frame, backend::StagedMediaDx12* staged) noexcept {
  if (context == nullptr || frame == nullptr || staged == nullptr) return backend::Result::INVALID_INPUT;
  *staged = {};
  try { return static_cast<backend::dx12::Context*>(context)->StageMedia(*frame, staged); }
  catch (...) { return backend::Result::FAILED; }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordMediaDx12(
    void* context, const backend::FrameDx12* input, const backend::MediaTicketDx12* ticket,
    backend::OutputDx12* output) noexcept {
  if (context == nullptr || input == nullptr || ticket == nullptr || output == nullptr) {
    return backend::Result::INVALID_INPUT;
  }
  *output = {};
  try { return static_cast<backend::dx12::Context*>(context)->Record(*input, output, ticket); }
  catch (...) { return backend::Result::FAILED; }
}


extern "C" __declspec(dllexport) void NexusTemporalRetireMediaDx12(void* context, uint64_t owner) noexcept {
  if (context == nullptr || owner == 0) return;
  try { static_cast<backend::dx12::Context*>(context)->RetireMedia(owner); }
  catch (...) {}
}

extern "C" __declspec(dllexport) void NexusTemporalDestroyDx12(void* context) noexcept {
  delete static_cast<backend::dx12::Context*>(context);
}
extern "C" __declspec(dllexport) void NexusTemporalCommitDx12(
    void* context, const renodx::addons::dlss5::temporal_backend::SubmittedDx12* submitted) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (context == nullptr || submitted == nullptr || submitted->fence == nullptr || submitted->value == 0
      || submitted->slot >= RING_SIZE) return;
  static_cast<dx12::Context*>(context)->Commit(*submitted);
}

extern "C" __declspec(dllexport) void NexusTemporalRetainFrontendModule() noexcept {
  // Virtual COM calls can outlive a ReShade add-on registration. Keep one
  // reference to the module that implements them; individual windows still
  // release every device, buffer, and SDK context in their final Release.
  static const HMODULE frontend_code = [] {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(&NexusTemporalRetainFrontendModule), &module);
    return module;
  }();
  (void)frontend_code;
}
