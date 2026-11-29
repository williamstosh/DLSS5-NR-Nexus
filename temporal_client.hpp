/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <wrl/client.h>
#include <array>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>

#include "../../utils/directx.hpp"

#include "temporal_backend_api.hpp"
#include "temporal_dxgi.hpp"

namespace renodx::addons::dlss5::temporal_backend::client {

struct Module {
  HMODULE image = nullptr;
  CreateDx12Fn create = nullptr;
  RecordDx12Fn record = nullptr;
  StageMediaDx12Fn stage_media = nullptr;
  RecordMediaDx12Fn record_media = nullptr;
  RetireMediaDx12Fn retire_media = nullptr;
  CommitDx12Fn commit = nullptr;
  DestroyDx12Fn destroy = nullptr;
  temporal_dxgi::WindowFunctions window;
  temporal_dxgi::CreateFrontendDx12Fn create_frontend12 = nullptr;
  CreateFrontendDx11Fn create_frontend11 = nullptr;
  CapturePreEffectsFrontendDx11Fn capture_pre_effects11 = nullptr;
  using OwnsFrontend = bool (*)(const IDXGISwapChain4*) noexcept;
  OwnsFrontend owns_frontend11 = nullptr;
  OwnsFrontend owns_frontend12 = nullptr;
  using ClearFrontends = void (*)(const void*) noexcept;
  ClearFrontends clear_frontends11 = nullptr;
  ClearFrontends clear_frontends12 = nullptr;
  void (*retain_frontend_module)() noexcept = nullptr;
  std::filesystem::path assets;

  ~Module() {
    if (image != nullptr) FreeLibrary(image);
  }
};

struct Modules {
  std::shared_mutex mutex;
  std::shared_ptr<Module> current;
};
inline Modules modules;

// Called at device creation, outside the frame-recording path. The worker
// loads its model; Record never searches files or starts a download.
inline void Load() {
  std::unique_lock lock(modules.mutex);
  if (modules.current != nullptr) return;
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
  if (candidate->image == nullptr) return;
  candidate->create = reinterpret_cast<CreateDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalCreateDx12"));
  candidate->record = reinterpret_cast<RecordDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalRecordDx12"));
  candidate->commit = reinterpret_cast<CommitDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalCommitDx12"));
  candidate->destroy = reinterpret_cast<DestroyDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalDestroyDx12"));
  const auto symbol = [&](const char* name) { return GetProcAddress(candidate->image, name); };
  candidate->stage_media = reinterpret_cast<StageMediaDx12Fn>(symbol("NexusTemporalStageMediaDx12"));
  candidate->record_media = reinterpret_cast<RecordMediaDx12Fn>(symbol("NexusTemporalRecordMediaDx12"));
  candidate->retire_media = reinterpret_cast<RetireMediaDx12Fn>(symbol("NexusTemporalRetireMediaDx12"));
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
  candidate->create_frontend11 = reinterpret_cast<CreateFrontendDx11Fn>(symbol("NexusTemporalCreateFrontendDx11"));
  candidate->capture_pre_effects11 = reinterpret_cast<CapturePreEffectsFrontendDx11Fn>(
      symbol("NexusTemporalCapturePreEffectsFrontendDx11"));
  candidate->create_frontend12 = reinterpret_cast<temporal_dxgi::CreateFrontendDx12Fn>(symbol("NexusTemporalCreateFrontendDx12"));
  candidate->owns_frontend11 = reinterpret_cast<Module::OwnsFrontend>(symbol("NexusTemporalOwnsFrontendDx11"));
  candidate->owns_frontend12 = reinterpret_cast<Module::OwnsFrontend>(symbol("NexusTemporalOwnsFrontendDx12"));
  candidate->clear_frontends11 = reinterpret_cast<Module::ClearFrontends>(symbol("NexusTemporalClearAllFrontendsDx11"));
  candidate->clear_frontends12 = reinterpret_cast<Module::ClearFrontends>(symbol("NexusTemporalClearAllFrontendsDx12"));
  candidate->retain_frontend_module = reinterpret_cast<decltype(Module::retain_frontend_module)>(
      symbol("NexusTemporalRetainFrontendModule"));
  if (candidate->create && candidate->record && candidate->commit && candidate->destroy) {
    modules.current = std::move(candidate);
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

  Dx12Context(ID3D12Device* face, uint32_t source_width, uint32_t source_height, DXGI_FORMAT source_format, Shader shader, uint32_t guide_width = 0, uint32_t guide_height = 0,
              bool can_estimate_depth = true, bool exports_native_depth = false, bool body_only = false)
      : device(face), width(source_width), height(source_height), depth_width(guide_width != 0 ? guide_width : source_width), depth_height(guide_height != 0 ? guide_height : source_height), format(source_format), estimates_depth(can_estimate_depth), normalizes_depth(exports_native_depth) {
    {
      std::shared_lock lock(modules.mutex);
      module = modules.current;
    }
    if (module == nullptr) return;
    // Analysis has the same aspect ratio. The full source grid is preserved
    // independently for guides and for the player's untouched HDR color.
    const float scale = std::min(1.f, 960.f / static_cast<float>(width));
    const CreateDx12 info{.device = face, .width = width, .height = height, .analysis_width = std::max(64u, (static_cast<uint32_t>(width * scale) + 7u) & ~7u), .analysis_height = std::max(64u, (static_cast<uint32_t>(height * scale) + 7u) & ~7u), .format = format, .depth_width = depth_width, .depth_height = depth_height, .guides_shader = shader, .asset_directory = module->assets.c_str(), .estimate_depth = estimates_depth, .normalize_native_depth = normalizes_depth, .body_only = body_only};
    module->create(&info, &native);
  }

  Result Record(const FrameDx12& frame, OutputDx12* output, const MediaTicketDx12* media = nullptr) {
    if (native == nullptr) return Result::UNSUPPORTED;
    if (media != nullptr && media->sample != 0 && module->record_media != nullptr) {
      return module->record_media(native, &frame, media, output);
    }
    return module->record(native, &frame, output);
  }

  ~Dx12Context() {
    if (native != nullptr) module->destroy(native);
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

  bool HasGuides(uint64_t generation, uint64_t sequence) const {
    return fence != nullptr && value != 0 && guides.source_generation == generation
           && guides.source_sequence == sequence;
  }
};

struct GuideSubmission {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    std::shared_ptr<Dx12Context> source;
    uint64_t fence_value = 0;
  };
  std::array<Slot, RING_SIZE> slots;
  uint64_t submitted = 0;

  ~GuideSubmission() {
    if (fence != nullptr && submitted != 0) {
      // Retirement, not a per-frame wait. The last queue point owns every
      // earlier submission, including resources shared with a worker.
      if (const auto completed = fence->GetCompletedValue(); completed != UINT64_MAX && completed < submitted) {
        fence->SetEventOnCompletion(submitted, nullptr);
      }
    }
  }

  void RetireCompleted(Delivery* delivery) {
    if (fence == nullptr || delivery == nullptr) return;
    const auto completed = fence->GetCompletedValue();
    for (auto& slot : slots) {
      if (completed >= slot.fence_value) {
        slot.source.reset();
      }
    }
    if (completed >= delivery->value) {
      *delivery = {};
    }
  }

  bool Submit(ID3D12CommandQueue* owner, FrameDx12 frame, Shader shader, Delivery* delivery,
              ID3D12Fence* input_fence = nullptr, uint64_t input_value = 0,
              const MediaTicketDx12* media = nullptr) {
    if (owner == nullptr || frame.color == nullptr || delivery == nullptr) return false;
    if (queue != nullptr && queue.Get() != owner) {
      if (fence == nullptr || fence->GetCompletedValue() < submitted) return false;
      RetireCompleted(delivery);
      slots = {};
      fence.Reset();
      queue.Reset();
      device.Reset();
      submitted = 0;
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
    if (owner != queue.Get()) return false;
    const auto completed = fence->GetCompletedValue();
    auto& slot = slots[submitted % slots.size()];
    if (completed == UINT64_MAX || completed < slot.fence_value) return false;
    if (slot.allocator == nullptr) {
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
                                              nullptr, IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close())) return false;
    }
    if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return false;
    const auto desc = frame.color->GetDesc();
    const auto& current = delivery->context;
    const bool body_only = frame.media_body.sample != 0;
    if (current == nullptr || current->width != desc.Width || current->height != desc.Height
        || current->format != desc.Format || current->device != device.Get()) {
      delivery->context = std::make_shared<Dx12Context>(device.Get(), static_cast<uint32_t>(desc.Width),
                                                        desc.Height, desc.Format, shader, 0, 0, !body_only, !body_only, body_only);
    }
    auto producer = delivery->context;
    frame.commands = slot.commands.Get();
    frame.slot = static_cast<uint32_t>(submitted % slots.size());
    OutputDx12 output;
    const auto result = producer->Record(frame, &output, media);
    if (FAILED(slot.commands->Close()) || (result != Result::READY && result != Result::WARMING)) {
      delivery->context.reset();
      return false;
    }
    if (input_fence != nullptr && FAILED(queue->Wait(input_fence, input_value))) {
      delivery->context.reset();
      return false;
    }
    slot.source = std::move(producer);
    ID3D12CommandList* lists[]{slot.commands.Get()};
    queue->ExecuteCommandLists(1, lists);
    slot.fence_value = ++submitted;
    if (FAILED(queue->Signal(fence.Get(), submitted))) {
      const auto removed = device->GetDeviceRemovedReason();
      if (SUCCEEDED(removed)) queue->Signal(fence.Get(), submitted);
      delivery->context.reset();
      return false;
    }
    const SubmittedDx12 commit{.fence = fence.Get(), .value = submitted, .source_generation = frame.source_generation, .source_sequence = frame.source_sequence, .slot = frame.slot};
    if (!body_only) {
      slot.source->module->commit(slot.source->native, &commit);
    }
    delivery->guides = output;
    delivery->fence = fence;
    delivery->value = submitted;
    return true;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::client
