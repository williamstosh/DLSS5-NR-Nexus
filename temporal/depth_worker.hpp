/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <string_view>
#include <utility>

#include "../temporal_backend_api.hpp"
#include "depth.hpp"
#include "dev_xefg_stage_timing.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

struct Buffer {
  Microsoft::WRL::ComPtr<ID3D12Resource> resource;

  bool Create(ID3D12Device* device, uint64_t bytes) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                          .Width = bytes,
                                          .Height = 1,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .SampleDesc = {1, 0},
                                          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                          .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&resource)));
  }
};

struct CurrentDepthModel : std::enable_shared_from_this<CurrentDepthModel> {
  mutable std::shared_mutex mutex;
  std::shared_ptr<DepthSession> ready;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> preferred_queue;
  std::filesystem::path assets;
  HMODULE module = nullptr;

  std::shared_ptr<DepthSession> OpenSession(DepthGraphPreference preference = DepthGraphPreference::PREFER_PACKED) const {
    const auto open = [&](ID3D12CommandQueue* target, std::string_view purpose) -> std::shared_ptr<DepthSession> {
      auto session = std::make_shared<DepthSession>();
      const bool initialized = session->Initialize(device.Get(), target, assets, true, preference);
      session->ReportSelection(purpose);
      if (!initialized) return {};
#if defined(NR_NEXUS_DEV_CONTROL)
      xefg_stage_timing::CurrentDepthGraphSelected(target, session->graph == DepthGraph::PACKED);
#endif
      return session;
    };
    if (preferred_queue != nullptr) {
      if (auto session = open(preferred_queue.Get(), "on-queue (preferred)")) return session;
    }
    return open(queue.Get(), "on-queue");
  }

  // A null snapshot means unavailable for this source. Callers compare the
  // session identity before recording or submitting a slot, and retire an old
  // slot with its existing queue fences before destroying or rebinding it.
  std::shared_ptr<DepthSession> ReadySession() const {
    std::shared_lock lock(mutex, std::try_to_lock);
    return (lock.owns_lock() ? ready : nullptr);
  }

 private:
  struct StockReload {
    std::shared_ptr<CurrentDepthModel> state;
    HMODULE module = nullptr;
  };

  static DWORD WINAPI LoadStock(void* argument) {
    HMODULE module = nullptr;
    {
      const std::unique_ptr<StockReload> job(static_cast<StockReload*>(argument));
      module = job->module;
      try {
        auto session = job->state->OpenSession(DepthGraphPreference::STOCK_ONLY);
        if (session != nullptr) {
          std::unique_lock lock(job->state->mutex);
          job->state->ready = std::move(session);
        }
      } catch (...) {
        OutputDebugStringA("[" NR_NEXUS_NAME "] DA2 on-queue stock reload failed\n");
      }
    }
    FreeLibraryAndExitThread(module, 0);
  }

 public:
  // Called after a failed RunQueued. The caller still owns the failed slot,
  // and must fence any work that RunQueued may already have submitted.
  void RequestStockFallback(const std::shared_ptr<DepthSession>& failed_session) {
    if (failed_session == nullptr || failed_session->graph != DepthGraph::PACKED) return;
    {
      std::unique_lock lock(mutex);
      if (ready != failed_session) return;
      ready.reset();
    }
    OutputDebugStringA("[" NR_NEXUS_NAME "] DA2 on-queue packed inference failed; reloading stock\n");
    auto state = weak_from_this().lock();
    auto* job = (state != nullptr ? new (std::nothrow) StockReload{.state = std::move(state)} : nullptr);
    if (job != nullptr) {
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&LoadStock), &job->module)) {
        if (const auto thread = CreateThread(nullptr, 0, LoadStock, job, 0, nullptr); thread != nullptr) {
          CloseHandle(thread);
          return;
        }
        FreeLibrary(job->module);
      }
      delete job;
    }
    OutputDebugStringA("[" NR_NEXUS_NAME "] DA2 on-queue stock reload could not start\n");
  }
};

static DWORD WINAPI LoadCurrentDepthModel(void* argument) {
  HMODULE module = nullptr;
  {
    std::unique_ptr<std::shared_ptr<CurrentDepthModel>> initializer(
        static_cast<std::shared_ptr<CurrentDepthModel>*>(argument));
    const auto& state = *initializer;
    module = state->module;
    try {
      if (auto session = state->OpenSession()) {
        std::unique_lock lock(state->mutex);
        state->ready = std::move(session);
      }
    } catch (...) {
      // An unavailable session leaves the ordinary window's base path active.
    }
  }
  FreeLibraryAndExitThread(module, 0);
}

struct Anchor {
  Buffer input;
  Buffer output;
  Microsoft::WRL::ComPtr<ID3D12Fence> producer_fence;
  uint64_t producer_value = 0;
  uint64_t generation = 0, sequence = 0;
  uint32_t width = 0, height = 0;
  DepthGraph graph = DepthGraph::NONE;
};

struct GuideConstants {
  uint32_t width, height, analysis_width, analysis_height;
  uint32_t mode, warmed, transfer_function, history_ready;
  uint32_t anchor_width, anchor_height, chain_count, anchor_ready;
  float scale_x, scale_y, offset_x, offset_y;
  float motion_view[4];
  float motion_to_uv[2];
  uint32_t has_native_motion, has_native_depth;
  float depth_view[4];
  uint32_t padding[4];
  float source_visible[4];
};
static_assert(sizeof(GuideConstants) == 144);

inline uint32_t GuideTransfer(DXGI_COLOR_SPACE_TYPE space) {
  return (space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 1u
          : space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? 2u
                                                            : 0u);
}

struct MediaPreparation {
  Microsoft::WRL::ComPtr<ID3D12Resource> color;
  Microsoft::WRL::ComPtr<ID3D12Fence> available;
  uint64_t available_value = 0;
  MediaTicketDx12 ticket;
  MediaImageDx12 analysis;
  MediaImageDx12 target;
  int64_t deadline_qpc = 0;
  int64_t retain_until_qpc = 0;
  uint64_t retired_value = 0;
};


struct AnchorWorker {
  mutable std::shared_mutex mutex;
  std::condition_variable_any condition;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  std::filesystem::path assets;
  HMODULE worker_module = nullptr;
  std::array<std::shared_ptr<Anchor>, 3> pool;
  std::shared_ptr<Anchor> pending;
  std::shared_ptr<Anchor> completed;
  uint32_t recording_mask = 0;
  std::optional<MediaPreparation> media_pending;
  std::shared_ptr<Anchor> media_ready;
  MediaTicketDx12 last_media;
  MediaImageDx12 media_target;
  int64_t media_retain_until_qpc = 0;
  bool media_running = false;
  std::atomic<bool> media_needs_slot{false};
  Microsoft::WRL::ComPtr<ID3D12Fence> media_retired;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> guide_root;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> guide_pipeline;
  uint64_t media_retire_value = 0;

  bool initialized = false;
  bool busy = false;
  bool stopping = false;
  uint32_t width = 0, height = 0;
  uint64_t failed_generation = 0, failed_sequence = 0;
  std::string error;
  double initialization_ms = 0, inference_ms = 0;

  void ExpireMedia(int64_t now_qpc) {
    if (media_ready != nullptr && now_qpc >= media_retain_until_qpc) media_ready.reset();
  }
};

// The worker owns its module reference and all GPU resources it still reads.
// Device/stream retirement requests stop; it never joins a model initializer
// on a rendering callback or frees an in-flight GPU allocation.
static DWORD WINAPI AnchorWorkerEntry(void* argument) {
  HMODULE module = nullptr;
  {
    std::unique_ptr<std::shared_ptr<AnchorWorker>> argument_owner(
        static_cast<std::shared_ptr<AnchorWorker>*>(argument));
    const auto state = *argument_owner;
    module = state->worker_module;
    struct Dispatch {
      std::unique_ptr<DepthSession> session = std::make_unique<DepthSession>();
      std::shared_ptr<Anchor> anchor;
      std::optional<MediaPreparation> media;
      Microsoft::WRL::ComPtr<ID3D12Fence> completed;
      Microsoft::WRL::ComPtr<ID3D12CommandAllocator> media_allocator;
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> media_commands;
      Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> media_descriptors;
      Microsoft::WRL::ComPtr<ID3D12RootSignature> guide_root;
      Microsoft::WRL::ComPtr<ID3D12PipelineState> guide_pipeline;
      std::optional<DepthSession::Binding> binding;
    };
    // Keep submitted operands and their binding together when GPU completion
    // cannot be proven. Allocate this holder once before any submission.
    auto dispatch = std::make_unique<Dispatch>();
    auto& session = dispatch->session;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    const D3D12_COMMAND_QUEUE_DESC description{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE};
    const auto initialization_started = std::chrono::steady_clock::now();
    const bool queue_ready = SUCCEEDED(state->device->CreateCommandQueue(&description, IID_PPV_ARGS(&queue)));
    if (!queue_ready) {
      session->error = "Depth worker compute queue creation failed";
    }
    const bool initialized = queue_ready && session->Initialize(state->device.Get(), queue.Get(), state->assets);
    session->ReportSelection("anchor worker");
    auto& completed = dispatch->completed;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t completed_value = 0;
    bool completion_ready = initialized && event != nullptr
                            && SUCCEEDED(state->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&completed)));
    decltype(state->pool) pool;
    if (completion_ready) {
      const uint64_t pixels = uint64_t{session->width} * session->height;
      for (auto& slot : pool) {
        slot = std::make_shared<Anchor>();
        slot->width = session->width;
        slot->height = session->height;
        slot->graph = session->graph;
        if (!slot->input.Create(state->device.Get(), pixels * 3 * sizeof(float))
            || !slot->output.Create(state->device.Get(), pixels * sizeof(float))) {
          completion_ready = false;
          break;
        }
      }
    }
    {
      std::unique_lock lock(state->mutex);
      state->initialized = completion_ready;
      if (completion_ready) {
        state->pool = std::move(pool);
        if (state->guide_root != nullptr && state->guide_pipeline != nullptr) {
          state->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state->media_retired));
        }
        state->width = session->width;
        state->height = session->height;
      }
      state->error = session->error;
      state->initialization_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - initialization_started)
                                     .count();
    }
    auto& media_allocator = dispatch->media_allocator;
    auto& media_commands = dispatch->media_commands;
    auto& media_descriptors = dispatch->media_descriptors;
    const auto prepare_media = [&](const MediaPreparation& media, const Anchor& anchor) {
      if (media_allocator == nullptr || media_commands == nullptr || media_descriptors == nullptr) {
        constexpr D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                   .NumDescriptors = 26, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        if (FAILED(state->device->CreateCommandAllocator(description.Type, IID_PPV_ARGS(&media_allocator)))
            || FAILED(state->device->CreateCommandList(0, description.Type, media_allocator.Get(),
                                                       state->guide_pipeline.Get(), IID_PPV_ARGS(&media_commands)))
            || FAILED(media_commands->Close())
            || FAILED(state->device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&media_descriptors)))) return false;
      }
      const auto stride = state->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      const auto cpu = media_descriptors->GetCPUDescriptorHandleForHeapStart();
      const auto gpu = media_descriptors->GetGPUDescriptorHandleForHeapStart();
      const D3D12_SHADER_RESOURCE_VIEW_DESC color_view{.Format = media.analysis.format,
                                                       .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                                       .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                       .Texture2D = {.MipLevels = 1}};
      const D3D12_UNORDERED_ACCESS_VIEW_DESC tensor_view{.Format = DXGI_FORMAT_UNKNOWN,
                                                        .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
                                                        .Buffer = {.NumElements = anchor.width * anchor.height * 3,
                                                                   .StructureByteStride = sizeof(float)}};
      state->device->CreateShaderResourceView(media.color.Get(), &color_view, cpu);
      state->device->CreateUnorderedAccessView(anchor.input.resource.Get(), nullptr, &tensor_view, {cpu.ptr + 23 * stride});
      if (FAILED(media_allocator->Reset()) || FAILED(media_commands->Reset(media_allocator.Get(), state->guide_pipeline.Get()))) {
        return false;
      }
      D3D12_RESOURCE_BARRIER source{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Transition = {.pResource = media.color.Get(),
                                                   .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                   .StateBefore = D3D12_RESOURCE_STATE_COMMON,
                                                   .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
      const auto& image = media.analysis;
      const float fit = std::min(static_cast<float>(anchor.width) / image.visible_width,
                                 static_cast<float>(anchor.height) / image.visible_height);
      const float sx = image.visible_width * fit / anchor.width;
      const float sy = image.visible_height * fit / anchor.height;
      const GuideConstants constants{.mode = 2, .transfer_function = GuideTransfer(image.space),
                                     .anchor_width = anchor.width, .anchor_height = anchor.height,
                                     .scale_x = sx, .scale_y = sy, .offset_x = (1.f - sx) * 0.5f,
                                     .offset_y = (1.f - sy) * 0.5f,
                                     .source_visible = {static_cast<float>(image.visible_width) / image.width,
                                                        static_cast<float>(image.visible_height) / image.height,
                                                        static_cast<float>(image.left) / image.width,
                                                        static_cast<float>(image.top) / image.height}};
      media_commands->ResourceBarrier(1, &source);
      ID3D12DescriptorHeap* heaps[]{media_descriptors.Get()};
      media_commands->SetDescriptorHeaps(1, heaps);
      media_commands->SetComputeRootSignature(state->guide_root.Get());
      media_commands->SetComputeRoot32BitConstants(0, 36, &constants, 0);
      media_commands->SetComputeRootDescriptorTable(1, gpu);
      media_commands->SetComputeRootDescriptorTable(2, {gpu.ptr + 20 * stride});
      media_commands->Dispatch((anchor.width + 7) / 8, (anchor.height + 7) / 8, 1);
      std::swap(source.Transition.StateBefore, source.Transition.StateAfter);
      const D3D12_RESOURCE_BARRIER tensor{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = anchor.input.resource.Get()}};
      const D3D12_RESOURCE_BARRIER finish[]{source, tensor};
      media_commands->ResourceBarrier(2, finish);
      if (FAILED(media_commands->Close())) return false;
      ID3D12CommandList* lists[]{media_commands.Get()};
      queue->ExecuteCommandLists(1, lists);
      return true;
    };
    const auto wait_completed = [&](DWORD timeout) {
      const auto value = ++completed_value;
      if (FAILED(queue->Signal(completed.Get(), value))) return false;
      if (SUCCEEDED(completed->SetEventOnCompletion(value, event))) {
        WaitForSingleObject(event, timeout);
      }
      const auto reached = completed->GetCompletedValue();
      return reached != UINT64_MAX && reached >= value;
    };
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    while (completion_ready) {
      auto& anchor = dispatch->anchor;
      auto& media = dispatch->media;
      bool stop = false;
      {
        std::unique_lock lock(state->mutex);
        while (!state->stopping && state->pending == nullptr && !state->media_pending.has_value()) {
          if (state->media_ready == nullptr) {
            state->condition.wait(lock);
            continue;
          }
          LARGE_INTEGER now{};
          QueryPerformanceCounter(&now);
          state->ExpireMedia(now.QuadPart);
          if (state->media_ready != nullptr) {
            // An unconsumed result must return its shared model slot even if
            // playback has stopped and there is no next Stage or Record.
            const auto remaining = static_cast<double>(state->media_retain_until_qpc - now.QuadPart) / frequency.QuadPart;
            state->condition.wait_for(lock, std::chrono::duration<double>((std::min)(remaining, 1.0)));
          }
        }
        stop = state->stopping;
        if (!stop && state->pending != nullptr) {
          anchor = std::move(state->pending);
        } else if (state->media_pending.has_value()) {
          const auto& pending = *state->media_pending;
          LARGE_INTEGER now;
          QueryPerformanceCounter(&now);
          const auto available = pending.available->GetCompletedValue();
          if (!stop && state->last_media == pending.ticket && now.QuadPart < pending.deadline_qpc && available != UINT64_MAX) {
            if (available >= pending.available_value && state->recording_mask == 0) {
              // Leave one of the shared model slots for the next ordinary request.
              const auto free = [](const auto& value) { return value.use_count() == 1; };
              if (std::ranges::count_if(state->pool, free) > 1) {
                anchor = *std::ranges::find_if(state->pool, free);
                anchor->generation = 0;
                anchor->sequence = 0;
                anchor->producer_fence.Reset();
                anchor->producer_value = 0;
              }
            }
            if (anchor == nullptr) {
              // No producer wait is placed ahead of ordinary inference on the model queue.
              state->condition.wait_for(lock, std::chrono::milliseconds(1), [&] {
                return state->stopping || state->pending != nullptr || state->last_media != pending.ticket;
              });
              continue;
            }
          }
          media = std::exchange(state->media_pending, std::nullopt);
          state->media_running = true;
          state->media_needs_slot.store(false, std::memory_order_relaxed);
        }
      }
      if (stop && !media.has_value()) break;
      const auto inference_started = std::chrono::steady_clock::now();
      const auto infer = [&] {
        dispatch->binding.emplace();
        return session->Bind(anchor->input.resource.Get(), anchor->output.resource.Get(), &*dispatch->binding)
            && session->Run(*dispatch->binding);
      };
      if (media.has_value()) {
        const bool recorded = anchor != nullptr && prepare_media(*media, *anchor);
        const bool inferred = recorded && infer();
        const bool drained = !recorded || wait_completed(INFINITE) || wait_completed(5000);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        {
          std::unique_lock lock(state->mutex);
          if (inferred && drained && !state->stopping && state->last_media == media->ticket
              && now.QuadPart < media->deadline_qpc) {
            state->media_ready = std::move(anchor);
            state->media_target = media->target;
            state->media_retain_until_qpc = media->retain_until_qpc;
          }
          if (!drained) {
            // A failed GPU completion can't return write ownership to the producer.
            state->stopping = true;
          } else {
            state->media_retired->Signal(media->retired_value);
          }
          state->media_running = false;
        }
        if (!drained) {
          if (SUCCEEDED(state->device->GetDeviceRemovedReason())) {
            dispatch->guide_root = state->guide_root;
            dispatch->guide_pipeline = state->guide_pipeline;
            (void)dispatch.release();
            module = nullptr;  // The unfenced dispatch retains this reference until process exit.
          }
          break;
        }
        dispatch->binding.reset();
        anchor.reset();
        media.reset();
        if (stop) break;
        continue;
      }
      const bool ordered = SUCCEEDED(queue->Wait(anchor->producer_fence.Get(), anchor->producer_value));
      const bool inferred = ordered && infer();
      const bool drained = !ordered || wait_completed(INFINITE) || wait_completed(5000);
      if (!drained) {
        {
          std::unique_lock lock(state->mutex);
          state->stopping = true;
          state->initialized = false;
          state->error = "Depth model work has no proven completion";
        }
        if (SUCCEEDED(state->device->GetDeviceRemovedReason())) {
          (void)dispatch.release();
          module = nullptr;
        }
        break;
      }
      dispatch->binding.reset();
      const auto inference_error = session->error;
      if (ordered && !inferred && session->graph == DepthGraph::PACKED) {
        auto stock = std::make_unique<DepthSession>();
        const bool opened = stock->Initialize(state->device.Get(), queue.Get(), state->assets, false,
                                               DepthGraphPreference::STOCK_ONLY);
        stock->ReportSelection("anchor worker after packed inference failed");
        std::unique_lock lock(state->mutex);
        state->completed.reset();
        if (opened) {
          session = std::move(stock);
        } else {
          state->initialized = false;
          completion_ready = false;
        }
      }
      // Only an actual completion fence publishes the anchor across queues.
      // Waiting is confined to this worker, never a frame-recording callback.
      {
        std::unique_lock lock(state->mutex);
        if (inferred) {
          anchor->graph = session->graph;
          state->failed_generation = state->failed_sequence = 0;
          state->completed = std::move(anchor);
        } else {
          state->failed_generation = anchor->generation;
          state->failed_sequence = anchor->sequence;
        }
        state->inference_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - inference_started)
                                  .count();
        state->error = inference_error;
        state->busy = false;
      }
      anchor.reset();
    }

    if (event != nullptr) CloseHandle(event);
  }
  if (module != nullptr) FreeLibraryAndExitThread(module, 0);
  return 0;
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
