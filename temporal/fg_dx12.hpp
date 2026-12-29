/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <ffx_api/dx12/ffx_api_dx12.h>
#include <ffx_api/ffx_framegeneration.h>
#include <FidelityFX/host/backends/dx12/ffx_dx12.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <memory>
#include <mutex>
#include <new>
#include <numeric>
#include <optional>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "../hdr/pass.hpp"
#include "../temporal_fg_api.hpp"
#include "dev_xefg_stage_timing.hpp"
#include "ffx_output_limit.hpp"
#include "ffx_pacing_settings.hpp"
#include "ffx_present_writer.hpp"
#include "fg_ui_composition_dx12.hpp"
#include "fsr_prepare_depth_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::fg_dx12 {
using Microsoft::WRL::ComPtr;

inline FfxApiResource Resource(ID3D12Resource* image, uint32_t state) {
  if (image == nullptr) return {};
  return {.resource = image,
          .description = std::bit_cast<FfxApiResourceDescription>(ffxGetResourceDescriptionDX12(image)),
          .state = state};
}

struct HostGuiTexture {
  ComPtr<ID3D12Resource> image;
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct GenerationTrace {
  uintptr_t frontend = 0, hudless = 0, source_hudless = 0, motion = 0, depth = 0;
  uint64_t epoch = 0, sequence = 0, color_version = 0;
  DXGI_FORMAT source_format = DXGI_FORMAT_UNKNOWN, hudless_format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_CUSTOM;
  bool transformed = false, separate_gui = false;
};
#endif

struct Slot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ComPtr<ID3D12Resource> color;
  ComPtr<ID3D12Resource> hudless;
  bool read_backbuffer = false;
  uint32_t transfer_function = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
  ComPtr<ID3D12Resource> motion, depth, ui;
  std::shared_ptr<HostGuiTexture> interpolation_gui;
  fg_ui_composition::Binding gui_binding;
  uint64_t value = 0;
  uint64_t backend_sequence = 0, source_epoch = 0, source_sequence = 0, color_version = 0;
  D3D12_RESOURCE_STATES color_state = D3D12_RESOURCE_STATE_COMMON;
#if defined(NR_NEXUS_DEV_CONTROL)
  GenerationTrace trace;
#endif
};

struct MediaSource {
  WindowMediaTimingDx12 timing;
  uint64_t epoch = 0, sequence = 0;

  bool SameTimeline(const MediaSource& other) const {
    return timing.identified && other.timing.identified && epoch == other.epoch
           && timing.observed_timing == other.timing.observed_timing && timing.clock == other.timing.clock;
  }
};

struct MediaPresent {
  MediaSource source;
  ComPtr<ID3D12Resource> base_ui, interpolation_ui;
  ComPtr<ID3D12Fence> ui_producer;
  uint64_t ui_producer_value = 0;
  int64_t base_due = 0, interpolation_due = 0;
  size_t slot = 0;
  bool premultiplied_ui = true;
  bool interpolation_ready = false, missed_interpolation = false;
};

static int64_t PresentCounter() {
  LARGE_INTEGER result{};
  QueryPerformanceCounter(&result);
  return result.QuadPart;
}

struct Window {
  std::shared_mutex control_mutex;
  std::shared_mutex observation_mutex;
  WindowStatusDx12 status;
  WindowReceiptDx12 receipt;
  HMODULE library = nullptr;
  PfnFfxCreateContext create = nullptr;
  PfnFfxDestroyContext destroy = nullptr;
  PfnFfxConfigure configure = nullptr;
  PfnFfxQuery query = nullptr;
  PfnFfxDispatch dispatch = nullptr;
  ffxContext swapchain_context = nullptr, generation_context = nullptr;
  IDXGISwapChain4* swapchain = nullptr;  // The primary reference is returned to the host.
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<IDXGIFactory> factory;
  std::shared_ptr<ffx_present_writer::Pending> physical_writer;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D12Resource> reset_output;
  fsr_prepare::Plane fallback_depth;
  D3D12_RESOURCE_STATES reset_state = D3D12_RESOURCE_STATE_COMMON;
  DXGI_SWAP_CHAIN_DESC1 description{};
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen{};
  ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 swapchain_description{};
  ffxCreateBackendDX12Desc backend_description{};
  ffxCreateContextDescFrameGeneration generation_description{};
  std::vector<Slot> slots;
  hdr::PassDx12 hudless_pass;
  bool prior_hudless = false;
  fg_ui_composition::Compositor gui_compositor;
  std::vector<std::shared_ptr<HostGuiTexture>> gui_textures;
  std::shared_ptr<HostGuiTexture> pending_gui, accepted_gui;
  bool prior_separate_gui = false, gui_compositor_ready = false;
  bool gui_composition_fault = false;  // Protected by observation_mutex.
  uint64_t submitted = 0, signaled = 0, warm_sources = 0;
  // Only needed if the queue also rejects the replacement Signal. Motion,
  // depth, UI and all recording resources already belong to the live slot.
  struct BorrowedInputs {
    ComPtr<ID3D12Resource> base, hudless, scene, gui, destination;
    ComPtr<ID3D12Fence> producer, layer_producer;
  } unsealed;
  uint32_t maximum_render_width = 0, maximum_render_height = 0;
  uint64_t source_epoch = 0, source_sequence = 0;
  bool history_valid = false, inverted_depth = true, primary_owned = true, prior_nr_edited = false;
  bool provider_configured = false, media_ui_registered = false;
  ffx_pacing::Application pacing;
  fg_limit::SourceClock output_limit_clock;
  ffx_pacing::OutputLimitWake output_limit_wake;
  ffx_pacing::SourceOutputBudget output_limit_budget;
  OutputLimitRequestDxgi output_limit_request;
  OutputLimitStatusDxgi output_limit_published;
  uint64_t output_limit_revision = 0;
  bool output_limit_source_active = false;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  WindowObserverDx12 observer = nullptr;
  void* observer_context = nullptr;
  MediaSource accepted_media;
  MediaPresent media_present;
  HANDLE media_timer = nullptr;
  int64_t media_qpc_frequency = 0;
  bool prior_media = false;
  uintptr_t prior_media_clock = 0;

  void PublishOutputLimit(bool accepted) noexcept {
    const OutputLimitStatusDxgi next{.buffer_generation = output_limit_request.buffer_generation,
        .limit = {.target_fps = output_limit_request.target_fps,
                  .owner = (accepted && output_limit_request.target_fps != 0 ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED),
                  .software_waits = output_limit_clock.Waits()}};
    if (next != output_limit_published
        && SUCCEEDED(swapchain->SetPrivateData(INDEPENDENT_FG_OUTPUT_LIMIT_STATUS_DXGI, sizeof(next), &next))) {
      output_limit_published = next;
    }
  }

  void SetOutputLimitRequest(OutputLimitRequestDxgi request) noexcept {
    if (request == output_limit_request) return;
    output_limit_request = request;
    ++output_limit_revision;
    output_limit_clock.Reset();
    output_limit_budget = {};
    output_limit_wake.Notify();
    PublishOutputLimit(false);
  }

  void RefreshOutputLimitRequest() noexcept {
    OutputLimitRequestDxgi request{};
    UINT bytes = sizeof(request);
    if (FAILED(swapchain->GetPrivateData(INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI, &bytes, &request))
        || bytes != sizeof(request) || request.buffer_generation == 0) {
      request = {};
    } else if (request.read_current != nullptr) {
      // Missing guides can disable synthesis for this source while the
      // frontend retains the real base and the output budget.
      request.target_fps = request.read_current(request.frontend);
    } else if (!output_limit_source_active) {
      request.target_fps = 0;
    }
    SetOutputLimitRequest(request);
  }

  std::optional<uint32_t> ReadPhysicalPresentCount() noexcept {
    UINT count = 0;
    if (FAILED(swapchain->GetLastPresentCount(&count))) return std::nullopt;
    return count;
  }

  bool WaitForMediaDeadline(int64_t deadline) {
    if (deadline <= 0 || media_qpc_frequency <= 0) return false;
    for (auto remaining = deadline - PresentCounter(); remaining > 0; remaining = deadline - PresentCounter()) {
      if (media_timer == nullptr) {
        media_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (media_timer == nullptr) return false;
      }
      LARGE_INTEGER wait_time{.QuadPart = -static_cast<int64_t>(std::ceil(remaining * 10'000'000. / media_qpc_frequency))};
      if (!SetWaitableTimer(media_timer, &wait_time, 0, nullptr, nullptr, FALSE)
          || WaitForSingleObject(media_timer, INFINITE) != WAIT_OBJECT_0) return false;
    }
    return true;
  }

  void PresentMediaInterpolation(UINT sync, UINT flags, UINT before, WindowReceiptDx12& receipt) noexcept {
    RefreshOutputLimitRequest();
    UINT after = 0;
    if (swapchain->Present(sync, flags) != S_OK
        || FAILED(swapchain->GetLastPresentCount(&after)) || after == before) return;

    const auto cap = output_limit_request.target_fps;
    if (cap != 0) {
      output_limit_budget.AcceptManualInterpolation(before, after);
      const auto now = fg_limit::Clock::now();
      // The media timeline already arranged I. Carry any unpaid turn into B
      // or its retry, with a single application wait for the remaining debt.
      output_limit_clock.Accepted(cap, 1, (std::max)(now, output_limit_clock.Deadline(cap, 1)), false);
      PublishOutputLimit(true);
    }
    media_present.missed_interpolation = false;
    receipt.result = WindowResult::READY;
    receipt.generation_scheduled = true;
    std::unique_lock status_lock(observation_mutex);
    ++status.media_generated_presents;
    ++status.generated_callbacks;
    status.enabled = true;
  }

  uint32_t ConfigureGeneration(const ffxConfigureDescFrameGeneration& configuration) {
    const bool owns_pacer = swapchain_context != nullptr && swapchain != nullptr && configuration.swapChain == swapchain
                            && (configuration.flags & FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY) == 0;
    if (owns_pacer && configuration.frameGenerationEnabled) {
      // A failed call may have reached the swapchain before reporting an error.
      pacing.workers_active = true;
    }
    const auto result = configure(&generation_context, &configuration.header);
    if (owns_pacer && !configuration.frameGenerationEnabled && result == FFX_API_RETURN_OK
        && std::exchange(pacing.workers_active, false)
        && pacing.receipt.result == ffx_pacing::Result::WAITING_FOR_INACTIVE) {
      // The pinned SDK joins its pacing workers in the successful disable.
      // This is the existing transition, not a new wait or feature reset.
      ffx_pacing::ApplyDx12(&pacing, configure, &swapchain_context,
                            pacing.receipt.application_generation, pacing.receipt.requested);
    }
    return result;
  }

  void Disable() {
    history_valid = false;
    warm_sources = 0;
    pending_gui.reset();
    accepted_gui.reset();
    if (!provider_configured && !media_ui_registered) return;
    bool disabled = true;
    if (provider_configured && generation_context != nullptr) {
      const ffxConfigureDescFrameGeneration configuration{
          .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION}, .swapChain = swapchain, .frameGenerationEnabled = false, .flags = (swapchain == nullptr ? uint32_t(FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY) : 0u), .frameID = status.backend_sequence};
      disabled = ConfigureGeneration(configuration) == FFX_API_RETURN_OK;
    }
    if (swapchain_context != nullptr) {
      const ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 empty_ui{
          .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12}};
      const auto ui_cleared = configure(&swapchain_context, &empty_ui.header) == FFX_API_RETURN_OK;
      if (ui_cleared) {
        media_ui_registered = false;
      }
      disabled = disabled && ui_cleared;
    }
    provider_configured = !disabled;
    std::unique_lock lock(observation_mutex);
    status.enabled = false;
  }

  HRESULT SealTail() noexcept {
    if (submitted == signaled) return S_OK;
    const auto result = queue->Signal(fence.Get(), submitted);
    if (SUCCEEDED(result)) signaled = submitted;
    return result;
  }

  HRESULT Wait() {
    if (const auto result = SealTail(); FAILED(result)) return result;
    if (swapchain_context != nullptr) {
      const ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait{
          .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12}};
      dispatch(&swapchain_context, &wait.header);
    }
    if (fence != nullptr && fence->GetCompletedValue() < signaled) {
      if (const auto result = fence->SetEventOnCompletion(signaled, nullptr); FAILED(result)) return result;
    }
    unsealed = {};
    return S_OK;
  }

  bool Load(const wchar_t* path) {
    library = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    return BindPublicExports();
  }

  bool LoadBound(HMODULE module) {
    if (module == nullptr || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                                reinterpret_cast<LPCWSTR>(module), &library)) return false;
    return library == module && BindPublicExports();
  }

  bool BindPublicExports() {
    if (library == nullptr) return false;
    create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(library, "ffxCreateContext"));
    destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(library, "ffxDestroyContext"));
    configure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(library, "ffxConfigure"));
    query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(library, "ffxQuery"));
    dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(library, "ffxDispatch"));
    return create && destroy && configure && query && dispatch;
  }

  bool CreateFeature() {
    if (swapchain != nullptr && FAILED(swapchain->GetDesc1(&description))) return false;
    const bool hdr = color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                     || color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    backend_description = {.header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12}, .device = device.Get()};
    generation_description = {.header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION,
                                         .pNext = &backend_description.header},
                              .flags = (inverted_depth ? uint32_t(FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED) : 0u)
                                       | (hdr ? uint32_t(FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE) : 0u),
                              .displaySize = {description.Width, description.Height},
                              .maxRenderSize = {std::max(description.Width, maximum_render_width), std::max(description.Height, maximum_render_height)},
                              .backBufferFormat = static_cast<uint32_t>(ffxGetSurfaceFormatDX12(description.Format))};
    ffxContext candidate = nullptr;
    if (generation_context != nullptr || create(&candidate, &generation_description.header, nullptr) != FFX_API_RETURN_OK) return false;
    const auto destroy_failed = [&](int*) {
      if (candidate != nullptr) destroy(&candidate, nullptr);
    };
    int candidate_key = 0;
    const std::unique_ptr<int, decltype(destroy_failed)> cleanup(&candidate_key, destroy_failed);
    uint64_t window_bytes = 0;
    if (swapchain != nullptr) {
      std::vector<Slot> candidate_slots;
      try {
        candidate_slots.resize(description.BufferCount);
      } catch (const std::bad_alloc&) {
        return false;
      }
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC color_description{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                                  .Width = description.Width,
                                                  .Height = description.Height,
                                                  .DepthOrArraySize = 1,
                                                  .MipLevels = 1,
                                                  .Format = description.Format,
                                                  .SampleDesc = {1, 0}};
      for (auto& slot : candidate_slots) {
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
            || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                IID_PPV_ARGS(&slot.commands)))
            || FAILED(slot.commands->Close())
            || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color_description,
                                                      D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.color)))) return false;
      }
      auto output_description = color_description;
      output_description.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      ComPtr<ID3D12Resource> candidate_output;
      if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &output_description,
                                                 D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&candidate_output)))) return false;
      window_bytes = device->GetResourceAllocationInfo(0, 1, &color_description).SizeInBytes * candidate_slots.size()
                     + device->GetResourceAllocationInfo(0, 1, &output_description).SizeInBytes;
      slots = std::move(candidate_slots);
      gui_textures.clear();
      gui_compositor = {};
      gui_compositor_ready = false;
      reset_output = std::move(candidate_output);
      reset_state = D3D12_RESOURCE_STATE_COMMON;
    }
    generation_context = std::exchange(candidate, nullptr);
    history_valid = false;
    warm_sources = 0;
    provider_configured = false;
    FfxApiEffectMemoryUsage usage{};
    ffxQueryDescFrameGenerationGetGPUMemoryUsage memory{
        .header = {.type = FFX_API_QUERY_DESC_TYPE_FRAMEGENERATION_GPU_MEMORY_USAGE},
        .gpuMemoryUsageFrameGeneration = &usage};
    if (query(&generation_context, &memory.header) == FFX_API_RETURN_OK) {
      window_bytes += usage.totalUsageInBytes;
    }
    {
      std::unique_lock lock(observation_mutex);
      status.gpu_memory_bytes = window_bytes;
    }
    return true;
  }

  ~Window() {
    pacing.receipt = {};
    Disable();
    Wait();
    if (generation_context != nullptr) destroy(&generation_context, nullptr);
    if (swapchain_context != nullptr) destroy(&swapchain_context, nullptr);
    if (primary_owned && swapchain != nullptr) swapchain->Release();
    if (library != nullptr) FreeLibrary(library);
    if (media_timer != nullptr) CloseHandle(media_timer);
  }
};

inline uint32_t TransferFunction(DXGI_COLOR_SPACE_TYPE space) {
  return (space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_PQ
          : space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709  ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB
                                                               : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB);
}

static uint32_t RecordInterpolation(Window* window, const WindowFrameDx12& input, uint64_t backend_sequence,
                                    ID3D12GraphicsCommandList* commands, FfxApiResource color,
                                    FfxApiResource output, bool reset) {
  const ffxDispatchDescFrameGeneration dispatch{
      .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION},
      .commandList = commands,
      .presentColor = color,
      .outputs = {output},
      .numGeneratedFrames = 1,
      .reset = reset,
      .backbufferTransferFunction = TransferFunction(input.color_space),
      .minMaxLuminance = {input.minimum_luminance, input.maximum_luminance},
      .generationRect = {0, 0, static_cast<int32_t>(window->description.Width), static_cast<int32_t>(window->description.Height)},
      .frameID = backend_sequence};
  return window->dispatch(&window->generation_context, &dispatch.header);
}

static ffxReturnCode_t Generate(ffxDispatchDescFrameGeneration* parameters, void* context) {
  auto* window = static_cast<Window*>(context);
  ComPtr<ID3D12Resource> source;
#if defined(NR_NEXUS_DEV_CONTROL)
  GenerationTrace trace;
#endif
  {
    std::shared_lock lock(window->observation_mutex);
    const auto slot = std::find_if(window->slots.begin(), window->slots.end(), [&](const auto& value) {
      return value.backend_sequence == parameters->frameID;
    });
    if (slot == window->slots.end()) return FFX_API_RETURN_ERROR_PARAMETER;
    if (!slot->read_backbuffer) {
      source = slot->color;
    }
    // A default FP16 swapchain may never receive SetColorSpace1. Use the
    // same transfer as the actual prepared source, retaining SDK luminance.
    parameters->backbufferTransferFunction = slot->transfer_function;
#if defined(NR_NEXUS_DEV_CONTROL)
    trace = slot->trace;
#endif
  }
  if (source) {
    parameters->presentColor = Resource(source.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
  }
  // A genuine reset was already dispatched into scratch for this source epoch.
  // The proxy's enable toggle cannot erase that prepared adjacent-frame history.
  parameters->reset = false;
  const auto result = window->dispatch(&window->generation_context, &parameters->header);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) {
    auto* base = static_cast<ID3D12Resource*>(parameters->presentColor.resource);
    const auto desc = (base ? base->GetDesc() : D3D12_RESOURCE_DESC{});
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneFsrGenerate", TraceLoggingLevel(5),
        TraceLoggingUInt64(trace.frontend, "Frontend"), TraceLoggingUInt64(trace.epoch, "Epoch"),
        TraceLoggingUInt64(trace.sequence, "Sequence"), TraceLoggingUInt64(trace.color_version, "ColorVersion"),
        TraceLoggingUInt64(parameters->frameID, "BackendSequence"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(base), "Base"), TraceLoggingUInt64(trace.hudless, "Hudless"),
        TraceLoggingUInt64(trace.source_hudless, "SourceHudless"), TraceLoggingUInt64(trace.motion, "Motion"),
        TraceLoggingUInt64(trace.depth, "Depth"), TraceLoggingUInt32(desc.Format, "BaseFormat"),
        TraceLoggingUInt32(trace.hudless_format, "HudlessFormat"), TraceLoggingUInt32(trace.source_format, "SourceHudlessFormat"),
        TraceLoggingUInt32(trace.space, "ColorSpace"), TraceLoggingUInt32(parameters->backbufferTransferFunction, "TransferFunction"),
        TraceLoggingUInt32(static_cast<UINT>(desc.Width), "Width"), TraceLoggingUInt32(desc.Height, "Height"),
        TraceLoggingUInt32(result, "SdkResult"), TraceLoggingBool(trace.transformed, "Transformed"),
        TraceLoggingBool(trace.separate_gui, "SeparateGui"));
  }
#endif
  if (result == FFX_API_RETURN_OK) {
    std::unique_lock lock(window->observation_mutex);
    ++window->status.generated_dispatches;
  }
  return result;
}

static ffxReturnCode_t Present(ffxCallbackDescFrameGenerationPresent* parameters, void* context) {
  auto* window = static_cast<Window*>(context);
  auto* commands = static_cast<ID3D12GraphicsCommandList*>(parameters->commandList);
  auto* source = static_cast<ID3D12Resource*>(parameters->currentBackBuffer.resource);
  auto* destination = static_cast<ID3D12Resource*>(parameters->outputSwapChainBuffer.resource);
  const auto transition = [&](ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (before == after) return;
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                         .Transition = {.pResource = image, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after}};
    commands->ResourceBarrier(1, &barrier);
  };
  const auto native_state = [](uint32_t state) {
    switch (state) {
      case FFX_API_RESOURCE_STATE_UNORDERED_ACCESS: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      case FFX_API_RESOURCE_STATE_COPY_SRC:         return D3D12_RESOURCE_STATE_COPY_SOURCE;
      case FFX_API_RESOURCE_STATE_COPY_DEST:        return D3D12_RESOURCE_STATE_COPY_DEST;
      case FFX_API_RESOURCE_STATE_COMPUTE_READ:     return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      case FFX_API_RESOURCE_STATE_PIXEL_READ:       return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      case FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ:
        return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      case FFX_API_RESOURCE_STATE_RENDER_TARGET: return D3D12_RESOURCE_STATE_RENDER_TARGET;
      default:                                   return D3D12_RESOURCE_STATE_COMMON;
    }
  };
  const auto source_state = native_state(parameters->currentBackBuffer.state);
  const auto destination_state = native_state(parameters->outputSwapChainBuffer.state);
  transition(source, source_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
  transition(destination, destination_state, D3D12_RESOURCE_STATE_COPY_DEST);
  commands->CopyResource(destination, source);
  transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, source_state);
  transition(destination, D3D12_RESOURCE_STATE_COPY_DEST, destination_state);
  WindowObservationDx12 observation{.commands = commands, .color = destination, .color_state = destination_state, .backend_sequence = parameters->frameID, .generated = parameters->isGeneratedFrame};
  {
    std::unique_lock lock(window->observation_mutex);
    const auto slot = std::find_if(window->slots.begin(), window->slots.end(), [&](const auto& value) {
      return value.backend_sequence == parameters->frameID;
    });
    if (slot != window->slots.end()) {
      if (parameters->isGeneratedFrame && slot->interpolation_gui != nullptr) {
        const auto& bounds = window->description;
        const auto composited = window->gui_compositor.RecordGeneratedForOwnedFfx(
            {.commands = commands, .destination = destination, .destination_state = destination_state,
             .layer = slot->interpolation_gui->image.Get(),
             .destination_rect = {.width = bounds.Width, .height = bounds.Height}},
            parameters->device, &slot->gui_binding);
        if (composited.result == fg_ui_composition::Result::RECORDED) {
          // The SDK submits this private direct list immediately after the
          // callback. Its replacement-buffer fence owns slot reuse.
          slot->gui_binding.CommitSubmitted();
        } else {
          // The pinned SDK does not cancel a physical Present when a late
          // presentation callback reports an error. Recover before enqueuing
          // further I work; do not describe this one as successfully layered.
          window->gui_composition_fault = true;
        }
      }
      observation.source_epoch = slot->source_epoch;
      observation.source_sequence = slot->source_sequence;
      observation.color_version = slot->color_version;
    }
  }
  if (window->observer != nullptr) window->observer(&observation, window->observer_context);
  if (window->physical_writer && TraceLoggingProviderEnabled(presentmon_writer::Provider(), 5, 0)) {
    window->physical_writer->Record({.destination = reinterpret_cast<uintptr_t>(destination),
                                    .thread = GetCurrentThreadId(),
                                    .epoch = observation.source_epoch,
                                    .sequence = observation.source_sequence,
                                    .generated = observation.generated});
  }
  {
    std::unique_lock lock(window->observation_mutex);
    if (parameters->isGeneratedFrame)
      ++window->status.generated_callbacks;
    else
      ++window->status.base_callbacks;
  }
  return FFX_API_RETURN_OK;
}

}  // namespace renodx::addons::dlss5::temporal_backend::fg_dx12

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateWindowDx12(
    const renodx::addons::dlss5::temporal_backend::CreateWindowDx12* information,
    void** context, IDXGISwapChain4** output) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (information == nullptr || context == nullptr || output == nullptr || information->abi_version != WINDOW_ABI_VERSION
      || information->queue == nullptr || information->factory == nullptr || information->window == nullptr
      || information->description == nullptr || information->library_path == nullptr) return WindowResult::INVALID_INPUT;
  *context = nullptr;
  *output = nullptr;
  try {
    auto window = std::make_unique<fg_dx12::Window>();
    window->queue = information->queue;
    window->factory = information->factory;
    window->description = *information->description;
    window->fullscreen = (information->fullscreen != nullptr ? *information->fullscreen : DXGI_SWAP_CHAIN_FULLSCREEN_DESC{.Windowed = TRUE});
    window->color_space = information->color_space;
    window->observer = information->observer;
    window->observer_context = information->observer_context;
    LARGE_INTEGER frequency{};
    if (QueryPerformanceFrequency(&frequency)) window->media_qpc_frequency = frequency.QuadPart;
    if (FAILED(window->queue->GetDevice(IID_PPV_ARGS(&window->device)))) return WindowResult::FAILED;
    if (!window->Load(information->library_path)) return WindowResult::FAILED;
    window->physical_writer = ffx_present_writer::Observe(information->window, window->factory, window->color_space);
    window->swapchain_description = {.header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12},
                                     .swapchain = &window->swapchain,
                                     .hwnd = information->window,
                                     .desc = &window->description,
                                     .fullscreenDesc = (information->fullscreen != nullptr ? &window->fullscreen : nullptr),
                                     .dxgiFactory = window->factory.Get(),
                                     .gameQueue = window->queue.Get()};
    if (window->create(&window->swapchain_context, &window->swapchain_description.header, nullptr) != FFX_API_RETURN_OK) return WindowResult::FAILED;
    if (FAILED(window->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&window->fence)))
        || !window->CreateFeature()) {
      return WindowResult::FAILED;
    }
    window->primary_owned = false;
    *output = window->swapchain;
    *context = window.release();
    return WindowResult::READY;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

static renodx::addons::dlss5::temporal_backend::WindowResult PrepareWindowWithHostGuiDx12(
    void* context, const renodx::addons::dlss5::temporal_backend::WindowFrameDx12* frame,
    renodx::addons::dlss5::temporal_backend::WindowReceiptDx12* receipt,
    ID3D12Resource* scene_without_gui, ID3D12Resource* host_gui_layer,
    renodx::addons::dlss5::temporal_backend::ResolveFsrHudlessDx12Fn resolve_hudless = nullptr,
    IDXGISwapChain4* application = nullptr) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (context == nullptr || frame == nullptr || receipt == nullptr) return WindowResult::INVALID_INPUT;
  *receipt = {};
  try {
    FsrHudlessDx12 hudless;
    const bool resolved = resolve_hudless && application && frame->enabled && !frame->media.identified
                          && frame->final_color && frame->motion && resolve_hudless(application, frame, &hudless);
    auto* window = static_cast<fg_dx12::Window*>(context);
    std::unique_lock control_lock(window->control_mutex);
    if (window->unsealed.destination && FAILED(window->Wait())) return WindowResult::FAILED;
    window->output_limit_source_active = frame->enabled;
    if (!window->output_limit_source_active) {
      window->RefreshOutputLimitRequest();
    }
    window->media_present = {};
    window->pending_gui.reset();
    bool completed = false;
    const auto settle = [&](int*) { if (!completed) window->Disable(); };
    int settle_key = 0;
    const std::unique_ptr<int, decltype(settle)> settling(&settle_key, settle);
    const bool media = frame->media.identified;
    const bool observed_media = media && frame->media.observed_timing;
    if (!frame->enabled && !observed_media) {
      window->Disable();
      completed = true;
      receipt->result = WindowResult::DISABLED;
      return receipt->result;
    }
    if ((observed_media && window->swapchain == nullptr)
        || (!observed_media && window->generation_context == nullptr)) return WindowResult::FAILED;
    if (frame->final_color == nullptr || frame->source_epoch == 0 || frame->source_sequence == 0
        || frame->color_version == 0) return WindowResult::INVALID_INPUT;
    const bool can_prepare = frame->enabled && window->generation_context != nullptr
                             && frame->motion != nullptr && (!observed_media || frame->depth != nullptr)
                             && std::isfinite(frame->frame_time_ms) && frame->frame_time_ms > 0.f
                             && frame->motion_scale_x != 0.f && frame->motion_scale_y != 0.f
                             && frame->near_plane > 0.f && frame->far_plane > frame->near_plane;
    if (!observed_media && !can_prepare) return WindowResult::INVALID_INPUT;
    if (media) {
      const auto& previous = window->accepted_media;
      auto& pending = window->media_present;
      pending.source = {.timing = {.identified = true, .observed_timing = frame->media.observed_timing,
                                    .base_due_qpc = frame->media.base_due_qpc, .clock = frame->media.clock},
                        .epoch = frame->source_epoch,
                        .sequence = frame->source_sequence};
      pending.base_ui = frame->ui;
      if (frame->media.interpolation_ui_known) {
        pending.interpolation_ui = frame->media.interpolation_ui;
      }
      if (pending.base_ui || pending.interpolation_ui) {
        pending.ui_producer = frame->producer_fence;
        pending.ui_producer_value = frame->producer_value;
      }
      pending.premultiplied_ui = frame->premultiplied_ui;
      const bool same_media = previous.SameTimeline(pending.source) && !frame->discontinuity;
      if (same_media && previous.sequence == frame->source_sequence) {
        // An overlay-only update is its own physical base present. It keeps
        // the body clock and must never request another interpolation.
        *receipt = {.result = WindowResult::REPEATED, .source_epoch = frame->source_epoch, .source_sequence = frame->source_sequence, .color_version = frame->color_version};
        {
          std::unique_lock status_lock(window->observation_mutex);
          window->status.enabled = false;
        }
        completed = true;
        return receipt->result;
      }
      const bool adjacent_content = same_media && previous.sequence + 1 == frame->source_sequence;
      if (observed_media) {
        // An inferred clock does not reserve a display slot. This frontend
        // only receives the final B inside the original application Present.
        // Submit that B normally; an I or scratch ahead of it can displace it.
        if (window->provider_configured) {
          window->Disable();
        }
        pending.missed_interpolation = can_prepare && adjacent_content;
        *receipt = {.result = WindowResult::MEDIA_BASE_ONLY, .source_epoch = frame->source_epoch,
                    .source_sequence = frame->source_sequence, .color_version = frame->color_version};
        // The backend sequence still describes its last real dispatch. A gap
        // therefore triggers an actual reset when a later frame can run FI.
        std::unique_lock status_lock(window->observation_mutex);
        window->status.enabled = false;
        completed = true;
        return receipt->result;
      }
      const auto now = fg_dx12::PresentCounter();
      const auto due = frame->media.base_due_qpc;
      const auto interval = static_cast<double>(frame->frame_time_ms) * window->media_qpc_frequency / 1000.;
      const bool can_time_base = window->media_qpc_frequency > 0 && due > now && due - now <= interval;
      const bool adjacent = adjacent_content && previous.timing.base_due_qpc > 0 && due > previous.timing.base_due_qpc;
      const auto midpoint = (adjacent ? std::midpoint(previous.timing.base_due_qpc, due) : 0);
      pending.base_due = (can_time_base ? due : 0);
      pending.interpolation_due = midpoint;
      // The final color is already in the owner's base path. A missed video
      // midpoint must not add a full scratch dispatch in front of that base.
      if (!can_time_base || (midpoint != 0 && now >= midpoint) || (!adjacent && due - now < interval / 2.)) {
        window->Disable();
        pending.base_due = 0;
        pending.missed_interpolation = adjacent;
        *receipt = {.result = WindowResult::MEDIA_BASE_ONLY, .source_epoch = frame->source_epoch, .source_sequence = frame->source_sequence, .color_version = frame->color_version};
        completed = true;
        return receipt->result;
      }
    }
    if (!media && window->history_valid && !window->prior_media
        && frame->source_epoch == window->source_epoch && frame->source_sequence == window->source_sequence) {
      const ffxConfigureDescFrameGeneration repeated{.header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION},
                                                     .swapChain = window->swapchain,
                                                     .frameGenerationEnabled = false,
                                                     .frameID = window->status.backend_sequence};
      window->ConfigureGeneration(repeated);
      *receipt = window->receipt;
      receipt->result = WindowResult::REPEATED;
      receipt->generation_scheduled = false;
      receipt->first_color_read_submitted = false;
      receipt->color_version = frame->color_version;
      {
        std::unique_lock lock(window->observation_mutex);
        window->status.enabled = false;
      }
      completed = true;
      return receipt->result;
    }
    const auto color = frame->final_color->GetDesc();
    const auto motion = frame->motion->GetDesc();
    if (color.Width != window->description.Width || color.Height != window->description.Height
        || color.Format != window->description.Format || motion.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
        || motion.Width == 0 || motion.Height == 0 || motion.DepthOrArraySize != 1 || motion.SampleDesc.Count != 1
        || (frame->depth != nullptr && !fsr_prepare::MatchesRaster(frame->depth, static_cast<uint32_t>(motion.Width), motion.Height))) {
      return WindowResult::INVALID_INPUT;
    }
    if (window->color_space != frame->color_space || window->inverted_depth != frame->inverted_depth
        || motion.Width > std::max(window->description.Width, window->maximum_render_width)
        || motion.Height > std::max(window->description.Height, window->maximum_render_height)) {
      window->Disable();
      if (FAILED(window->Wait())) return WindowResult::FAILED;
      window->destroy(&window->generation_context, nullptr);
      window->generation_context = nullptr;
      window->slots.clear();
      window->hudless_pass = {};
      window->reset_output.Reset();
      window->color_space = frame->color_space;
      window->inverted_depth = frame->inverted_depth;
      window->maximum_render_width = static_cast<uint32_t>(motion.Width);
      window->maximum_render_height = motion.Height;
      if (!window->CreateFeature()) return WindowResult::FAILED;
    }
    const auto index = window->swapchain->GetCurrentBackBufferIndex();
    if (index >= window->slots.size()) return WindowResult::FAILED;
    auto& slot = window->slots[index];
    // The SDK blocks before handing this application buffer out again, after
    // its previous physical use. This slot follows that same buffer lifetime.
    if (window->fence->GetCompletedValue() < slot.value) return WindowResult::FAILED;
    {
      std::unique_lock lock(window->observation_mutex);
      if (slot.gui_binding.recorded && !slot.gui_binding.RetireCompleted()) return WindowResult::FAILED;
      slot.interpolation_gui.reset();
      if (std::exchange(window->gui_composition_fault, false)) {
        receipt->result = WindowResult::HOST_GUI_FAILED;
        return receipt->result;
      }
    }
    std::shared_ptr<fg_dx12::HostGuiTexture> current_gui;
    const bool gui_capture = !media && frame->ui == nullptr
                             && scene_without_gui != nullptr && host_gui_layer != nullptr;
    if (gui_capture) {
      const auto scene = scene_without_gui->GetDesc();
      const auto layer = host_gui_layer->GetDesc();
      if (scene.Width == color.Width && scene.Height == color.Height && scene.Format == color.Format
          && layer.Width == color.Width && layer.Height == color.Height && layer.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        if (!window->gui_compositor_ready) {
          std::unique_lock lock(window->observation_mutex);
          window->gui_compositor_ready = window->gui_compositor.Initialize(window->device.Get(), color.Format)
                                             .result == fg_ui_composition::Result::READY;
        }
        if (window->gui_compositor_ready) {
          const auto available = std::find_if(window->gui_textures.begin(), window->gui_textures.end(),
                                              [](const auto& texture) { return texture.use_count() == 1; });
          if (available != window->gui_textures.end()) {
            current_gui = *available;
          } else if (window->gui_textures.size() < window->slots.size() + 1) {
            auto snapshot = std::make_shared<fg_dx12::HostGuiTexture>();
            const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
            auto snapshot_description = layer;
            snapshot_description.Flags = D3D12_RESOURCE_FLAG_NONE;
            if (SUCCEEDED(window->device->CreateCommittedResource(
                    &heap, D3D12_HEAP_FLAG_NONE, &snapshot_description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                    nullptr, IID_PPV_ARGS(&snapshot->image)))) {
              const auto bytes = window->device->GetResourceAllocationInfo(0, 1, &snapshot_description).SizeInBytes;
              window->gui_textures.push_back(snapshot);
              current_gui = std::move(snapshot);
              std::unique_lock lock(window->observation_mutex);
              window->status.gpu_memory_bytes += bytes;
            }
          }
        }
      }
    }
    if (gui_capture && current_gui == nullptr) {
      // The already closed application B remains on this same window. Do not
      // feed its baked GUI into FI just because separate allocation failed.
      receipt->result = WindowResult::HOST_GUI_FAILED;
      return receipt->result;
    }
    const bool separate_gui = current_gui != nullptr;
    if (frame->depth == nullptr && !window->fallback_depth.Ensure(window->device.Get(), motion)) return WindowResult::FAILED;
    Microsoft::WRL::ComPtr<ID3D12Resource> application_buffer;
    if (FAILED(window->swapchain->GetBuffer(index, IID_PPV_ARGS(&application_buffer)))
        || FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return WindowResult::FAILED;
    const auto transition = [&](ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      if (before == after) return;
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                           .Transition = {.pResource = image, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after}};
      slot.commands->ResourceBarrier(1, &barrier);
    };
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    const auto snapshot = [&](ID3D12Resource* source, D3D12_RESOURCE_STATES state,
                              ID3D12Resource* target, D3D12_RESOURCE_STATES previous) {
      transition(source, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      transition(target, previous, D3D12_RESOURCE_STATE_COPY_DEST);
      slot.commands->CopyResource(target, source);
      transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
      transition(target, D3D12_RESOURCE_STATE_COPY_DEST, read);
    };

    // FFX reads both a composited color and an optional HUD-less color. Its
    // swapchain already keeps the former alive through the interpolation
    // callback, so the regular slot snapshot can usually hold the latter.
    bool use_hudless = resolved && hudless.texture && hudless.texture != frame->final_color
                       && hudless.texture != application_buffer.Get() && hudless.texture != scene_without_gui
                       && (hudless.producer_fence != nullptr) == (hudless.producer_value != 0)
                       && hudless.producer_value != UINT64_MAX;
    if (use_hudless) {
      const auto image = hudless.texture->GetDesc();
      const auto family = fg_ui_composition::FormatFamily(color.Format);
      const auto mode = hudless.color_transform.mode;
      const bool compatible = (hudless.transform_color ? mode != 3 && mode != 4 && mode <= 7
                               : image.Format == color.Format || (family != DXGI_FORMAT_UNKNOWN
                                                                  && family == fg_ui_composition::FormatFamily(image.Format)));
      use_hudless = compatible && image.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
                    && image.Width == color.Width && image.Height == color.Height && image.DepthOrArraySize == 1
                    && image.MipLevels == 1 && image.SampleDesc.Count == 1;
    }
    if (use_hudless && hudless.producer_fence && (hudless.producer_fence != frame->producer_fence
        || hudless.producer_value > frame->producer_value)) {
      const auto done = hudless.producer_fence->GetCompletedValue();
      use_hudless = done != UINT64_MAX && (done >= hudless.producer_value
          || SUCCEEDED(window->queue->Wait(hudless.producer_fence, hudless.producer_value)));
    }
    const bool read_backbuffer = use_hudless && !separate_gui && !hudless.transform_color
        && !(application_buffer->GetDesc().Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
    // With an independent host GUI, presentColor must exclude only that
    // GUI. Keep the game's own HUD in it so FFX can extract the difference.
    if (use_hudless && !read_backbuffer && !slot.hudless) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      auto desc = slot.color->GetDesc();
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      use_hudless = SUCCEEDED(window->device->CreateCommittedResource(
          &heap, D3D12_HEAP_FLAG_NONE, &desc, read, nullptr, IID_PPV_ARGS(&slot.hudless)));
      if (use_hudless) {
        const auto bytes = window->device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
        std::unique_lock lock(window->observation_mutex);
        window->status.gpu_memory_bytes += bytes;
      }
    }
    const bool touches_hudless = use_hudless;
    if (use_hudless && !read_backbuffer) {
      if (hudless.transform_color) {
        transition(hudless.texture, hudless.state, common);
        transition(slot.hudless.Get(), read, common);
        const auto previous_bytes = window->hudless_pass.ScratchBytes();
        use_hudless = SUCCEEDED(window->hudless_pass.Record(
            {.queue = window->queue.Get(), .commands = slot.commands.Get(), .input = hudless.texture,
             .output = slot.hudless.Get(), .slot = index}, hudless.color_transform));
        transition(hudless.texture, common, hudless.state);
        transition(slot.hudless.Get(), common, read);
        if (window->hudless_pass.ScratchBytes() != previous_bytes) {
          std::unique_lock lock(window->observation_mutex);
          window->status.gpu_memory_bytes += window->hudless_pass.ScratchBytes() - previous_bytes;
        }
      } else {
        snapshot(hudless.texture, hudless.state, slot.hudless.Get(), read);
      }
    } else if (slot.hudless) {
      const auto desc = slot.hudless->GetDesc();
      const auto bytes = window->device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
      slot.hudless.Reset();
      std::unique_lock lock(window->observation_mutex);
      window->status.gpu_memory_bytes -= bytes;
    }
    const bool reset = separate_gui != window->prior_separate_gui || use_hudless != window->prior_hudless
                       || !window->history_valid || frame->discontinuity || frame->source_epoch != window->source_epoch
                       || frame->source_sequence != window->source_sequence + 1 || frame->nr_edited != window->prior_nr_edited
                       || media != window->prior_media || (media && frame->media.clock != window->prior_media_clock);
    if (reset) {
      window->Disable();
      if (FAILED(window->Wait())) {
        slot.commands->Close();
        return WindowResult::FAILED;
      }
      if ((!use_hudless || !hudless.transform_color) && window->hudless_pass.ScratchBytes()) {
        const auto bytes = window->hudless_pass.ScratchBytes();
        window->hudless_pass.RetireBuffers();
        std::unique_lock lock(window->observation_mutex);
        window->status.gpu_memory_bytes -= bytes;
      }
    }
    if (separate_gui && !reset && window->warm_sources >= 6 && window->accepted_gui != nullptr
        && window->gui_compositor.PrepareOwnedFfxDescriptors(
            &slot.gui_binding, window->accepted_gui->image.Get()).result != fg_ui_composition::Result::READY) {
      slot.commands->Close();
      receipt->result = WindowResult::HOST_GUI_FAILED;
      return receipt->result;
    }
    slot.motion = frame->motion;
    slot.depth = frame->depth;
    // A missing depth here has already passed the independent owner's motion and view checks.
    if (slot.depth == nullptr) {
      slot.depth = window->fallback_depth.Record(slot.commands.Get());
    }
    slot.ui = frame->ui;
    auto* estimation_color = (read_backbuffer ? hudless.texture : frame->final_color);
    auto estimation_color_state = (read_backbuffer ? hudless.state : frame->color_state);
    if (separate_gui) {
      estimation_color = scene_without_gui;
      estimation_color_state = D3D12_RESOURCE_STATE_COMMON;
      transition(host_gui_layer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      transition(current_gui->image.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      slot.commands->CopyResource(current_gui->image.Get(), host_gui_layer);
      transition(current_gui->image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      transition(host_gui_layer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    }
    snapshot(estimation_color, estimation_color_state, slot.color.Get(), slot.color_state);
    if (application_buffer.Get() != frame->final_color) {
      transition(application_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      // The physical B remains the complete, once-composited host color.
      auto* base = (separate_gui || read_backbuffer ? frame->final_color : slot.color.Get());
      const auto base_state = (separate_gui || read_backbuffer ? frame->color_state : read);
      transition(base, base_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      slot.commands->CopyResource(application_buffer.Get(), base);
      transition(base, D3D12_RESOURCE_STATE_COPY_SOURCE, base_state);
      transition(application_buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    }
    uint64_t backend_sequence = 0;
    {
      std::unique_lock lock(window->observation_mutex);
      backend_sequence = ++window->status.backend_sequence;
      slot.backend_sequence = backend_sequence;
      slot.source_epoch = frame->source_epoch;
      slot.source_sequence = frame->source_sequence;
      slot.color_version = frame->color_version;
      slot.read_backbuffer = read_backbuffer;
      slot.transfer_function = fg_dx12::TransferFunction(frame->color_space);
      if (separate_gui) slot.interpolation_gui = window->accepted_gui;
    }
    const ffxDispatchDescFrameGenerationPrepare prepare{
        .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE}, .frameID = backend_sequence, .commandList = slot.commands.Get(), .renderSize = {static_cast<uint32_t>(motion.Width), motion.Height}, .jitterOffset = {frame->jitter_x, frame->jitter_y}, .motionVectorScale = {frame->motion_scale_x, frame->motion_scale_y}, .frameTimeDelta = frame->frame_time_ms, .cameraNear = frame->near_plane, .cameraFar = frame->far_plane, .cameraFovAngleVertical = frame->vertical_fov, .viewSpaceToMetersFactor = frame->world_units_to_meters, .depth = fg_dx12::Resource(slot.depth.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ), .motionVectors = fg_dx12::Resource(slot.motion.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ)};
    const bool stable = !reset && window->warm_sources >= 6;
    const bool generate = !media && stable;
    // Closed colors retain whatever overlays they already contain. A
    // separate UI requires its own midpoint layer identity; never apply the
    // subsequent base's subtitle twice or at the wrong presentation time.
    const bool manual = media && stable && window->media_present.interpolation_due > 0
                        && (frame->ui == nullptr || frame->media.interpolation_ui_known);
    auto* const clean = (read_backbuffer ? slot.color.Get() : slot.hudless.Get());
    const ffxConfigureDescFrameGeneration configuration{
        .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION},
        .swapChain = window->swapchain,
        .presentCallback = (!media && frame->ui == nullptr ? fg_dx12::Present : nullptr),
        .presentCallbackUserContext = window,
        .frameGenerationCallback = fg_dx12::Generate, .frameGenerationCallbackUserContext = window,
        .frameGenerationEnabled = generate, .allowAsyncWorkloads = false,
        .HUDLessColor = fg_dx12::Resource(use_hudless ? clean : nullptr, FFX_API_RESOURCE_STATE_COMPUTE_READ),
        .generationRect = {0, 0, static_cast<int32_t>(color.Width), static_cast<int32_t>(color.Height)},
        .frameID = backend_sequence};
    window->provider_configured = true;
    uint32_t code = window->ConfigureGeneration(configuration);
    if (code == FFX_API_RETURN_OK) code = window->dispatch(&window->generation_context, &prepare.header);
    const ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 ui{
        .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12},
        .uiResource = fg_dx12::Resource(frame->ui, FFX_API_RESOURCE_STATE_COMPUTE_READ),
        .flags = (frame->premultiplied_ui ? uint32_t(FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_USE_PREMUL_ALPHA) : 0u)};
    if (code == FFX_API_RETURN_OK && !media) code = window->configure(&window->swapchain_context, &ui.header);
    if (code == FFX_API_RETURN_OK && !generate) {
      transition(window->reset_output.Get(), window->reset_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const auto present_color = (read_backbuffer ? fg_dx12::Resource(application_buffer.Get(), FFX_API_RESOURCE_STATE_PRESENT)
                                                  : fg_dx12::Resource(slot.color.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ));
      code = fg_dx12::RecordInterpolation(window, *frame, backend_sequence, slot.commands.Get(), present_color,
                                          fg_dx12::Resource(window->reset_output.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS), reset);
    }
    FgGuideTicketDx12 layer_view;
    if (code == FFX_API_RETURN_OK && FgGuideTicketDx12::Wanted()) {
      layer_view.Record({.commands = slot.commands.Get(), .motion = slot.motion.Get(), .depth = slot.depth.Get(),
          .color = (use_hudless ? clean : slot.color.Get()), .fence = window->fence.Get(),
          .context = reinterpret_cast<uintptr_t>(window),
          .epoch = frame->source_epoch, .sequence = frame->source_sequence,
          .width = static_cast<uint32_t>(motion.Width), .height = motion.Height,
          .output_width = static_cast<uint32_t>(color.Width), .output_height = color.Height,
          .scale_x = frame->motion_scale_x, .scale_y = frame->motion_scale_y,
          .jitter_x = frame->jitter_x, .jitter_y = frame->jitter_y, .color_space = frame->color_space,
          .inverted_depth = frame->inverted_depth, .reset = reset, .fixed_depth = frame->depth == nullptr});
    }
    const auto closed = slot.commands->Close();
    if (code != FFX_API_RETURN_OK || FAILED(closed)) {
      window->history_valid = false;
      std::unique_lock lock(window->observation_mutex);
      window->status.sdk_return_code = code;
      return WindowResult::FAILED;
    }
    if (frame->producer_fence != nullptr && frame->producer_value != 0
        && FAILED(window->queue->Wait(frame->producer_fence, frame->producer_value))) return WindowResult::FAILED;
    ID3D12CommandList* lists[]{slot.commands.Get()};
    window->queue->ExecuteCommandLists(1, lists);
    slot.color_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (!generate) window->reset_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    slot.value = ++window->submitted;
    layer_view.Submitted(slot.value);
    if (FAILED(window->SealTail())) {
      // Execute already consumed the inputs. Keep the failure visible, but
      // give the caller a real read point if the same tail can be sealed.
      *receipt = {.result = WindowResult::FAILED, .backend_sequence = backend_sequence, .source_epoch = frame->source_epoch,
                  .source_sequence = frame->source_sequence, .color_version = frame->color_version};
      if (SUCCEEDED(window->SealTail())) {
        receipt->first_read_fence = window->fence.Get();
        receipt->first_read_value = slot.value;
      } else {
        window->unsealed = {.base = frame->final_color, .hudless = touches_hudless ? hudless.texture : nullptr,
                            .scene = separate_gui ? scene_without_gui : nullptr, .gui = separate_gui ? host_gui_layer : nullptr,
                            .destination = application_buffer, .producer = frame->producer_fence,
                            .layer_producer = touches_hudless ? hudless.producer_fence : nullptr};
      }
      return WindowResult::FAILED;
    }
    layer_view.Accept();
    ++window->warm_sources;
    window->source_epoch = frame->source_epoch;
    window->source_sequence = frame->source_sequence;
    window->prior_nr_edited = frame->nr_edited;
    window->prior_separate_gui = separate_gui;
    window->prior_hudless = use_hudless;
    window->pending_gui = std::move(current_gui);
    window->prior_media = media;
    window->prior_media_clock = frame->media.clock;
    window->history_valid = true;
    if (media) {
      window->media_present.slot = index;
      window->media_present.interpolation_ready = manual;
    }
    {
      std::unique_lock lock(window->observation_mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
      slot.trace = {
          .frontend = reinterpret_cast<uintptr_t>(application),
          .hudless = reinterpret_cast<uintptr_t>(configuration.HUDLessColor.resource),
          .source_hudless = reinterpret_cast<uintptr_t>(resolved ? hudless.texture : nullptr),
          .motion = reinterpret_cast<uintptr_t>(slot.motion.Get()), .depth = reinterpret_cast<uintptr_t>(slot.depth.Get()),
          .epoch = frame->source_epoch, .sequence = frame->source_sequence, .color_version = frame->color_version,
          .source_format = (resolved && hudless.texture ? hudless.texture->GetDesc().Format : DXGI_FORMAT_UNKNOWN),
          .hudless_format = (use_hudless ? clean->GetDesc().Format : DXGI_FORMAT_UNKNOWN),
          .space = frame->color_space, .transformed = use_hudless && hudless.transform_color, .separate_gui = separate_gui};
#endif
      ++window->status.prepared_sources;
      if (manual) ++window->status.generated_dispatches;
      if (reset) ++window->status.reset_dispatches;
      window->status.last_source_epoch = frame->source_epoch;
      window->status.last_source_sequence = frame->source_sequence;
      window->status.enabled = generate;
    }
    *receipt = {.result = (generate                     ? WindowResult::READY
                           : media && stable && !manual ? WindowResult::MEDIA_BASE_ONLY
                                                        : WindowResult::WARMING),
                .backend_sequence = backend_sequence,
                .source_epoch = frame->source_epoch,
                .source_sequence = frame->source_sequence,
                .color_version = frame->color_version,
                .first_read_fence = window->fence.Get(),
                .first_read_value = slot.value,
                .first_color_read_submitted = true,
                .generation_scheduled = generate,
                .reset_to_scratch = reset};
    window->receipt = *receipt;
    completed = true;
    return receipt->result;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

extern "C" __declspec(dllexport) void NexusTemporalSetFgGuideObserverDx12(
    renodx::addons::dlss5::temporal_backend::FgGuideObserverDx12 observer) noexcept {
  renodx::addons::dlss5::temporal_backend::fg_guide_observer.store(observer, std::memory_order_release);
}

extern "C" __declspec(dllexport) void NexusTemporalSetPhysicalDiagnosticObserverDx12(
    const renodx::addons::dlss5::temporal_backend::PhysicalDiagnosticObserverDx12* observer) noexcept {
  renodx::addons::dlss5::temporal_backend::physical_diagnostic_observer.store(observer, std::memory_order_release);
}

extern "C" __declspec(dllexport) void NexusTemporalSetNativePhysicalDiagnosticObserverDx12(
    const renodx::addons::dlss5::temporal_backend::NativePhysicalDiagnosticObserverDx12* observer) noexcept {
  renodx::addons::dlss5::temporal_backend::native_physical_diagnostic_observer.store(observer, std::memory_order_release);
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalPrepareWindowDx12(
    void* context, const renodx::addons::dlss5::temporal_backend::WindowFrameDx12* frame,
    renodx::addons::dlss5::temporal_backend::WindowReceiptDx12* receipt) noexcept {
  return PrepareWindowWithHostGuiDx12(context, frame, receipt, nullptr, nullptr);
}

extern "C" __declspec(dllexport) HRESULT NexusTemporalPresentWindowDx12(
    void* context, UINT sync, UINT flags, renodx::addons::dlss5::temporal_backend::WindowReceiptDx12* receipt) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (context == nullptr) return E_INVALIDARG;
  auto* window = static_cast<fg_dx12::Window*>(context);
  std::unique_lock lock(window->control_mutex);
  if (receipt == nullptr || (flags & DXGI_PRESENT_TEST) != 0) return window->swapchain->Present(sync, flags);
  if (window->unsealed.base && receipt->result == WindowResult::FAILED
      && receipt->backend_sequence == window->status.backend_sequence && SUCCEEDED(window->SealTail())) {
    receipt->first_read_fence = window->fence.Get();
    receipt->first_read_value = window->signaled;
  }
  window->RefreshOutputLimitRequest();
  const auto cap = window->output_limit_request.target_fps;
  const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  auto& pending = window->media_present;
  const bool media = pending.source.timing.identified
      && pending.source.epoch == receipt->source_epoch && pending.source.sequence == receipt->source_sequence;
  const auto allows_extra = [&] { return !media || !receipt->generation_scheduled; };
  auto& budget = window->output_limit_budget;
  if (cap != 0 && (nonblocking || !budget.HasBaseline())) {
    budget.Observe(window->ReadPhysicalPresentCount());
  }
  if (nonblocking && cap != 0 && fg_limit::Clock::now() < window->output_limit_clock.Deadline(
          cap, budget.NextBaseFrames(allows_extra()))) {
    return DXGI_ERROR_WAS_STILL_DRAWING;
  }
  const auto finish_base = [&](HRESULT result) {
    const auto current_cap = window->output_limit_request.target_fps;
    const auto revision = window->output_limit_revision;
    if (result != S_OK || current_cap == 0) return result;
    const auto frames = budget.AcceptBase(window->ReadPhysicalPresentCount(), allows_extra());
    const auto due = window->output_limit_clock.Deadline(current_cap, frames);
    bool waited = false;
    // The proxy owns synthesis and presentation. Leave its render and queue
    // work in the budget, then hold only the application's remaining turn.
    while (!nonblocking && window->output_limit_revision == revision) {
      const auto now = fg_limit::Clock::now();
      if (due <= now) break;
      const auto recheck = (std::min)(due, now + std::chrono::milliseconds(16));
      waited = true;
      window->output_limit_wake.Until(lock, recheck);
      if (window->output_limit_revision == revision) {
        window->RefreshOutputLimitRequest();
      }
    }
    if (window->output_limit_revision == revision) {
      // A nonblocking turn can discover an extra physical output after the
      // driver call. Preserve its remaining debt for the next source.
      window->output_limit_clock.Accepted(current_cap, frames, (std::max)(fg_limit::Clock::now(), due), waited);
      window->PublishOutputLimit(true);
    }
    return result;
  };
  if (!media) {
    return finish_base(window->swapchain->Present(sync, flags));
  }
  // Restart, nonblocking retries, and multi-refresh holds preserve their
  // usual application transaction. They must never become a two-Present call.
  const bool accepts_two_presents = (flags & ~static_cast<UINT>(DXGI_PRESENT_ALLOW_TEARING)) == 0 && sync <= 1;
  const auto register_ui = [&](ID3D12Resource* image) -> HRESULT {
    const auto index = window->swapchain->GetCurrentBackBufferIndex();
    if (index >= window->slots.size()) {
      // Feature recreation can temporarily leave no slot. An empty layer
      // still allows the application's actual physical base through.
      return (image == nullptr ? S_OK : E_FAIL);
    }
    if (image != nullptr && pending.ui_producer != nullptr
        && pending.ui_producer->GetCompletedValue() < pending.ui_producer_value) {
      const auto hr = window->queue->Wait(pending.ui_producer.Get(), pending.ui_producer_value);
      if (FAILED(hr)) return hr;
    }
    const ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 ui{
        .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12},
        .uiResource = fg_dx12::Resource(image, FFX_API_RESOURCE_STATE_COMPUTE_READ),
        .flags = (pending.premultiplied_ui ? uint32_t(FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_USE_PREMUL_ALPHA) : 0u)};
    if (window->configure(&window->swapchain_context, &ui.header) != FFX_API_RETURN_OK) return E_FAIL;
    // The SDK waits the corresponding replacement buffer before advancing
    // GetCurrentBackBufferIndex back to this slot. Keep the selected layer
    // until that actual compositor read, including independent B and I.
    window->slots[index].ui = image;
    window->media_ui_registered = image != nullptr;
    return S_OK;
  };
  auto deliver_base = [&] {
    if (accepts_two_presents && pending.base_due > 0) {
      window->WaitForMediaDeadline(pending.base_due);
    }
    const auto registered = register_ui(pending.base_ui.Get());
    if (FAILED(registered)) return registered;
    return finish_base(window->swapchain->Present(sync, flags));
  };
  if (!pending.interpolation_ready) return deliver_base();

  pending.interpolation_ready = false;
  pending.missed_interpolation = true;
  receipt->result = WindowResult::MEDIA_BASE_ONLY;
  auto& slot = window->slots[pending.slot];
  if (!accepts_two_presents || fg_dx12::PresentCounter() >= pending.interpolation_due
      || !window->WaitForMediaDeadline(pending.interpolation_due)
      || window->fence->GetCompletedValue() < slot.value
      || fg_dx12::PresentCounter() >= std::midpoint(pending.interpolation_due, pending.base_due)
      || FAILED(slot.allocator->Reset())) {
    // Check completion without waiting for the GPU. An I that cannot
    // retire in its reserved half-interval is discarded; B keeps its slot.
    return deliver_base();
  }
  const auto copy_to_current = [&](ID3D12Resource* color, D3D12_RESOURCE_STATES color_state, bool generated) -> HRESULT {
    Microsoft::WRL::ComPtr<ID3D12Resource> destination;
    auto hr = window->swapchain->GetBuffer(window->swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&destination));
    if (FAILED(hr)) return hr;
    if (FAILED(hr = slot.commands->Reset(slot.allocator.Get(), nullptr))) return hr;
    D3D12_RESOURCE_BARRIER barriers[]{
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {.pResource = color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = color_state, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {.pResource = destination.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_PRESENT, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}},
    };
    slot.commands->ResourceBarrier(static_cast<UINT>(std::size(barriers)), barriers);
    slot.commands->CopyResource(destination.Get(), color);
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    slot.commands->ResourceBarrier(static_cast<UINT>(std::size(barriers)), barriers);
    if (generated && window->observer != nullptr) {
      const WindowObservationDx12 observation{
          .commands = slot.commands.Get(), .color = destination.Get(), .color_state = D3D12_RESOURCE_STATE_PRESENT, .backend_sequence = receipt->backend_sequence, .source_epoch = receipt->source_epoch, .source_sequence = receipt->source_sequence, .color_version = receipt->color_version, .generated = true};
      window->observer(&observation, window->observer_context);
    }
    if (FAILED(hr = slot.commands->Close())) return hr;
    ID3D12CommandList* lists[]{slot.commands.Get()};
    window->queue->ExecuteCommandLists(1, lists);
    slot.value = ++window->submitted;
    const auto result = window->SealTail();
    if (FAILED(result)) window->unsealed.destination = destination;
    return result;
  };
  UINT before = 0;
  if (FAILED(window->swapchain->GetLastPresentCount(&before))
      || FAILED(register_ui(pending.interpolation_ui.Get()))) return deliver_base();
  const auto inserted = copy_to_current(window->reset_output.Get(), window->reset_state, true);
  if (FAILED(inserted)) {
    // A successful Execute with a failing queue Signal may already have
    // replaced the buffer. Restore B before making any application Present.
    const auto restore = copy_to_current(slot.color.Get(), slot.color_state, false);
    if (FAILED(restore)) return restore;
    return deliver_base();
  }
  window->PresentMediaInterpolation(sync, flags, before, *receipt);
  // The SDK's input index advanced on the I attempt independently of the
  // application's index. Re-read that same owner's current buffer for B.
  const auto restored = copy_to_current(slot.color.Get(), slot.color_state, false);
  if (FAILED(restored)) return restored;
  return deliver_base();
}

extern "C" __declspec(dllexport) void NexusTemporalDisableWindowDx12(void* context) noexcept {
  if (context == nullptr) return;
  auto* window = static_cast<renodx::addons::dlss5::temporal_backend::fg_dx12::Window*>(context);
  std::unique_lock lock(window->control_mutex);
  window->output_limit_source_active = false;
  window->RefreshOutputLimitRequest();
  window->Disable();
  window->accepted_media = {};
  window->media_present = {};
}

extern "C" __declspec(dllexport) void NexusTemporalObserveWindowPresentDx12(void* context, HRESULT result) noexcept {
  if (context == nullptr) return;
  auto* window = static_cast<renodx::addons::dlss5::temporal_backend::fg_dx12::Window*>(context);
  std::unique_lock control_lock(window->control_mutex);
  std::unique_lock lock(window->observation_mutex);
  window->status.last_present_result = result;
  if (result == S_OK) {
    ++window->status.accepted_app_presents;
    window->accepted_gui = std::move(window->pending_gui);
    const auto& pending = window->media_present;
    const auto& source = pending.source;
    if (!source.SameTimeline(window->accepted_media) || source.sequence != window->accepted_media.sequence) {
      window->accepted_media = source;
    }
    if (pending.missed_interpolation) {
      ++window->status.media_generation_misses;
    }
    window->media_present = {};
  } else if (result != DXGI_ERROR_WAS_STILL_DRAWING) {
    window->pending_gui.reset();
    window->accepted_gui.reset();
    window->media_present = {};
    window->accepted_media = {};
  }
}

extern "C" __declspec(dllexport) void NexusTemporalBeginWindowResizeDx12(void* context) noexcept {
  if (context == nullptr) return;
  auto* window = static_cast<renodx::addons::dlss5::temporal_backend::fg_dx12::Window*>(context);
  std::unique_lock lock(window->control_mutex);
  window->output_limit_source_active = false;
  window->SetOutputLimitRequest({});
  window->Disable();
  window->accepted_media = {};
  window->media_present = {};
  const auto drained = window->Wait();
  {
    std::unique_lock status_lock(window->observation_mutex);
    window->status.sdk_return_code = drained;
  }
  if (FAILED(drained)) return;
  if (window->generation_context != nullptr) window->destroy(&window->generation_context, nullptr);
  window->generation_context = nullptr;
  window->slots.clear();
  window->hudless_pass = {};
  window->reset_output.Reset();
  window->maximum_render_width = 0;
  window->maximum_render_height = 0;
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalEndWindowResizeDx12(
    void* context, DXGI_COLOR_SPACE_TYPE color_space) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (context == nullptr) return WindowResult::INVALID_INPUT;
  auto* window = static_cast<fg_dx12::Window*>(context);
  std::unique_lock lock(window->control_mutex);
  window->color_space = color_space;
  return (window->CreateFeature() ? WindowResult::READY : WindowResult::FAILED);
}

extern "C" __declspec(dllexport) void NexusTemporalQueryWindowDx12(
    void* context, renodx::addons::dlss5::temporal_backend::WindowStatusDx12* result) noexcept {
  if (context == nullptr || result == nullptr) return;
  auto* window = static_cast<renodx::addons::dlss5::temporal_backend::fg_dx12::Window*>(context);
  {
    std::shared_lock lock(window->observation_mutex);
    *result = window->status;
  }
  result->display_statistics_valid = SUCCEEDED(window->swapchain->GetFrameStatistics(&result->display_statistics));
}

extern "C" __declspec(dllexport) void NexusTemporalDestroyWindowDx12(void* context) noexcept {
  auto* window = static_cast<renodx::addons::dlss5::temporal_backend::fg_dx12::Window*>(context);
  if (window && window->unsealed.destination && FAILED(window->Wait()) && SUCCEEDED(window->device->GetDeviceRemovedReason())) {
    // Even destruction cannot release an executing list or its FFX context
    // without completion proof. Keep its operands alive on a live device.
    window->Disable();
    return;
  }
  delete window;
}

static renodx::addons::dlss5::temporal_backend::WindowResult CreateTemporalGeneratorDx12(
    const renodx::addons::dlss5::temporal_backend::CreateGeneratorDx12* information, HMODULE public_library, void** context) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (information == nullptr || context == nullptr || information->abi_version != WINDOW_ABI_VERSION
      || information->device == nullptr || information->width == 0 || information->height == 0
      || information->library_path == nullptr) return WindowResult::INVALID_INPUT;
  *context = nullptr;
  try {
    auto owner = std::make_unique<fg_dx12::Window>();
    owner->device = information->device;
    owner->description = {.Width = information->width, .Height = information->height, .Format = information->format, .SampleDesc = {1, 0}};
    owner->color_space = information->color_space;
    owner->inverted_depth = information->inverted_depth;
    if (!(public_library != nullptr ? owner->LoadBound(public_library) : owner->Load(information->library_path))
        || !owner->CreateFeature()) return WindowResult::FAILED;
    *context = owner.release();
    return WindowResult::READY;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateGeneratorDx12(
    const renodx::addons::dlss5::temporal_backend::CreateGeneratorDx12* information, void** context) noexcept {
  return CreateTemporalGeneratorDx12(information, nullptr, context);
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateBoundGeneratorDx12(
    const renodx::addons::dlss5::temporal_backend::CreateGeneratorDx12* information, HMODULE public_library, void** context) noexcept {
  if (public_library == nullptr) return renodx::addons::dlss5::temporal_backend::WindowResult::INVALID_INPUT;
  return CreateTemporalGeneratorDx12(information, public_library, context);
}
extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalRecordGeneratorDx12(
    void* context, const renodx::addons::dlss5::temporal_backend::GeneratorFrameDx12* frame) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (context == nullptr || frame == nullptr || frame->commands == nullptr || frame->input == nullptr
      || frame->output == nullptr || frame->backend_sequence == 0) return WindowResult::INVALID_INPUT;
  auto* owner = static_cast<fg_dx12::Window*>(context);
  const auto& source = *frame->input;
  if (source.final_color == nullptr || source.motion == nullptr || source.depth == nullptr
      || source.source_epoch == 0 || source.source_sequence == 0 || source.frame_time_ms <= 0.f
      || source.motion_scale_x == 0.f || source.motion_scale_y == 0.f
      || source.near_plane <= 0.f || source.far_plane <= source.near_plane) return WindowResult::INVALID_INPUT;
  try {
    std::unique_lock lock(owner->control_mutex);
    if (owner->swapchain != nullptr || frame->backend_sequence != owner->status.backend_sequence + 1) return WindowResult::INVALID_INPUT;
    const auto color = source.final_color->GetDesc();
    const auto motion = source.motion->GetDesc();
    const auto depth = source.depth->GetDesc();
    const auto output = frame->output->GetDesc();
    if (color.Width != owner->description.Width || color.Height != owner->description.Height
        || motion.Width == 0 || motion.Height == 0 || depth.Width != motion.Width || depth.Height != motion.Height
        || motion.Width > owner->description.Width || motion.Height > owner->description.Height
        || output.Width != color.Width || output.Height != color.Height
        || source.color_space != owner->color_space || source.inverted_depth != owner->inverted_depth
        || !std::isfinite(source.frame_time_ms)) return WindowResult::INVALID_INPUT;
    const bool reset = frame->reset || source.discontinuity || !owner->history_valid || source.source_epoch != owner->source_epoch
                       || source.source_sequence != owner->source_sequence + 1 || source.nr_edited != owner->prior_nr_edited;
    if (reset) owner->warm_sources = 0;
    const auto state = [](D3D12_RESOURCE_STATES value) -> uint32_t {
      switch (value) {
        case D3D12_RESOURCE_STATE_UNORDERED_ACCESS:      return FFX_API_RESOURCE_STATE_UNORDERED_ACCESS;
        case D3D12_RESOURCE_STATE_PRESENT:               return FFX_API_RESOURCE_STATE_PRESENT;
        case D3D12_RESOURCE_STATE_COPY_SOURCE:           return FFX_API_RESOURCE_STATE_COPY_SRC;
        case D3D12_RESOURCE_STATE_COPY_DEST:             return FFX_API_RESOURCE_STATE_COPY_DEST;
        case D3D12_RESOURCE_STATE_RENDER_TARGET:         return FFX_API_RESOURCE_STATE_RENDER_TARGET;
        case D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE: return FFX_API_RESOURCE_STATE_PIXEL_READ;
        case D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE:
          return FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;
        default: return FFX_API_RESOURCE_STATE_COMPUTE_READ;
      }
    };
    const ffxConfigureDescFrameGeneration configuration{
        .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION}, .frameGenerationEnabled = true, .flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY, .generationRect = {0, 0, static_cast<int32_t>(owner->description.Width), static_cast<int32_t>(owner->description.Height)}, .frameID = frame->backend_sequence};
    const ffxDispatchDescFrameGenerationPrepare prepare{
        .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE}, .frameID = frame->backend_sequence, .commandList = frame->commands, .renderSize = {static_cast<uint32_t>(motion.Width), motion.Height}, .jitterOffset = {source.jitter_x, source.jitter_y}, .motionVectorScale = {source.motion_scale_x, source.motion_scale_y}, .frameTimeDelta = source.frame_time_ms, .cameraNear = source.near_plane, .cameraFar = source.far_plane, .cameraFovAngleVertical = source.vertical_fov, .viewSpaceToMetersFactor = source.world_units_to_meters, .depth = fg_dx12::Resource(source.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ), .motionVectors = fg_dx12::Resource(source.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ)};
    owner->provider_configured = true;
    if (owner->configure(&owner->generation_context, &configuration.header) != FFX_API_RETURN_OK
        || owner->dispatch(&owner->generation_context, &prepare.header) != FFX_API_RETURN_OK
        || fg_dx12::RecordInterpolation(owner, source, frame->backend_sequence, frame->commands,
                                        fg_dx12::Resource(source.final_color, state(source.color_state)),
                                        fg_dx12::Resource(frame->output, state(frame->output_state)), reset)
               != FFX_API_RETURN_OK) {
      owner->history_valid = false;
      return WindowResult::FAILED;
    }
    owner->status.backend_sequence = frame->backend_sequence;
    owner->source_epoch = source.source_epoch;
    owner->source_sequence = source.source_sequence;
    owner->prior_nr_edited = source.nr_edited;
    owner->history_valid = true;
    ++owner->warm_sources;
    return (owner->warm_sources > 6 ? WindowResult::READY : WindowResult::WARMING);
  } catch (...) {
    return WindowResult::FAILED;
  }
}

extern "C" __declspec(dllexport) void NexusTemporalReleaseRevokedGeneratorDx12(void* context) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  auto* owner = static_cast<fg_dx12::Window*>(context);
  if (owner == nullptr) return;
  // This companion wrapper is already fenced by its external source owner.
  // The stock FFX effect has moved away: even a stale Disable or Destroy
  // would affect the new owner. Release only our local object/resources.
  owner->provider_configured = false;
  owner->media_ui_registered = false;
  owner->generation_context = nullptr;
  owner->swapchain_context = nullptr;
  delete owner;
}

extern "C" __declspec(dllexport) void NexusTemporalDestroyGeneratorDx12(void* context) noexcept {
  delete static_cast<renodx::addons::dlss5::temporal_backend::fg_dx12::Window*>(context);
}

namespace renodx::addons::dlss5::temporal_backend::fg_dx12 {

inline ffx_pacing::Result ApplyOwnedPacing(const WindowFunctionsDx12& functions, void* context,
                                           uint64_t generation, const ffx_pacing::Settings& settings,
                                           ffx_pacing::Receipt* receipt) {
  if (context == nullptr || functions.create != &NexusTemporalCreateWindowDx12
      || functions.prepare != &NexusTemporalPrepareWindowDx12 || functions.present != &NexusTemporalPresentWindowDx12
      || functions.disable != &NexusTemporalDisableWindowDx12 || functions.destroy != &NexusTemporalDestroyWindowDx12
      || functions.begin_resize != &NexusTemporalBeginWindowResizeDx12
      || functions.end_resize != &NexusTemporalEndWindowResizeDx12) return ffx_pacing::Result::UNAVAILABLE;
  auto* window = static_cast<Window*>(context);
  std::unique_lock lock(window->control_mutex);
  const auto result = ffx_pacing::ApplyDx12(&window->pacing, window->configure, &window->swapchain_context,
                                            generation, settings);
  *receipt = window->pacing.receipt;
  return result;
}

}  // namespace renodx::addons::dlss5::temporal_backend::fg_dx12
