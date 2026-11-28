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
