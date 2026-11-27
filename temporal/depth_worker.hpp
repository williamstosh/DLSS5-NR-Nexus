/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <utility>

#include "depth.hpp"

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

struct Anchor {
  Buffer input;
  Buffer output;
  Microsoft::WRL::ComPtr<ID3D12Fence> producer_fence;
  uint64_t producer_value = 0;
  uint64_t generation = 0, sequence = 0;
  uint32_t width = 0, height = 0;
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
  bool initialized = false;
  bool busy = false;
  bool stopping = false;
  uint32_t width = 0, height = 0;
  std::string error;
  double initialization_ms = 0, inference_ms = 0;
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
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    const D3D12_COMMAND_QUEUE_DESC description{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE};
    DepthSession session;
    const auto initialization_started = std::chrono::steady_clock::now();
    const bool initialized = SUCCEEDED(state->device->CreateCommandQueue(&description, IID_PPV_ARGS(&queue)))
                             && session.Initialize(state->device.Get(), queue.Get(), state->assets);
    Microsoft::WRL::ComPtr<ID3D12Fence> completed;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t completed_value = 0;
    bool completion_ready = initialized && event != nullptr
                            && SUCCEEDED(state->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&completed)));
    decltype(state->pool) pool;
    if (completion_ready) {
      const uint64_t pixels = uint64_t{session.width} * session.height;
      for (auto& slot : pool) {
        slot = std::make_shared<Anchor>();
        slot->width = session.width;
        slot->height = session.height;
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
        state->width = session.width;
        state->height = session.height;
      }
      state->error = session.error;
      state->initialization_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - initialization_started)
                                     .count();
    }
    while (completion_ready) {
      std::shared_ptr<Anchor> anchor;
      {
        std::unique_lock lock(state->mutex);
        state->condition.wait(lock, [&] { return state->stopping || state->pending != nullptr; });
        if (state->stopping) break;
        anchor = std::move(state->pending);
      }
      const auto inference_started = std::chrono::steady_clock::now();
      const bool inferred = SUCCEEDED(queue->Wait(anchor->producer_fence.Get(), anchor->producer_value))
                            && session.Run(anchor->input.resource.Get(), anchor->output.resource.Get())
                            && SUCCEEDED(queue->Signal(completed.Get(), ++completed_value))
                            && SUCCEEDED(completed->SetEventOnCompletion(completed_value, event))
                            && WaitForSingleObject(event, INFINITE) == WAIT_OBJECT_0
                            && completed->GetCompletedValue() != UINT64_MAX;
      // Only an actual completion fence publishes the anchor across queues.
      // Waiting is confined to this worker, never a frame-recording callback.
      {
        std::unique_lock lock(state->mutex);
        if (inferred) state->completed = std::move(anchor);
        state->inference_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - inference_started)
                                  .count();
        state->error = session.error;
        state->busy = false;
      }
    }
    if (event != nullptr) CloseHandle(event);
  }
  if (module != nullptr) FreeLibraryAndExitThread(module, 0);
  return 0;
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
