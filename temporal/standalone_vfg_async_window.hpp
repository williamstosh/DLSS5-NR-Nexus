/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <condition_variable>
#include <mutex>

#include "standalone_vfg_window.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

// FE callbacks are serialized by the application's frontend. After intake,
// one consumer owns the physical chain, its history and all generated phases.
class AsyncWindow {
 public:
  explicit AsyncWindow(Window::ReadSettings settings) : output_(settings) {}
  ~AsyncWindow();

  HRESULT Initialize(ID3D12CommandQueue* producer, ID3D12CommandQueue* output, IDXGISwapChain4* chain,
                     DXGI_COLOR_SPACE_TYPE space, const wchar_t* sdk_directory, void (*run_worker)(Worker&) = nullptr);
  WindowResult Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt);
  HRESULT Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept;
  void Disable() noexcept;
  void BeginResize() noexcept;
  WindowResult EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept;
  void Query(WindowStatusDx12* status) const noexcept;

 private:
  enum class State { FREE, STAGING, QUEUED, PRESENTING, RETIRING };
  struct Snapshot {
    ComPtr<ID3D12Resource> image;
    ComPtr<ID3D12Resource> source;
  };
  struct Slot {
    State state = State::FREE;
    WindowFrameDx12 frame;
    Clock::time_point arrival;
    Clock::duration intake_wait{};
    uint64_t arrival_qpc = 0;
    Snapshot base, scene, gui, media;
    EarlyModelColor early_color;
    std::shared_ptr<SourceTextures> textures;
    Window::PreparedModel model;
    Window::QueuedBase queued_base;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    uint64_t copy_value = 0, early_scene_value = 0, read_value = 0, closed_color_read = 0;
    UINT sync = 0, flags = 0;
    bool base_closed = false, model_preparing = false;
    std::atomic_bool model_prepared{false};
    std::atomic_bool model_cancelled{false};
  };
  struct UnstagedBase {
    WindowFrameDx12 frame;
    ComPtr<ID3D12Resource> image;
    Clock::time_point arrival;
    uint64_t arrival_qpc = 0;
  };

  static HRESULT WaitForFence(ID3D12Fence* fence, uint64_t value) noexcept;
  HRESULT Copy(Snapshot& destination, ID3D12Resource* source, D3D12_RESOURCE_STATES state, Slot& slot) noexcept;
  HRESULT Execute(Slot& slot) noexcept;
  void Reclaim() noexcept;
  void DiscardStaged() noexcept;
  void PrepareQueuedModels() noexcept;
  void CancelModelPreparation() noexcept;
  void Consume() noexcept;
  HRESULT Drain() noexcept;

  Window output_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> producer_, physical_;
  IDXGISwapChain4* chain_ = nullptr;
  ComPtr<ID3D12Fence> copied_, displayed_reads_, closed_color_reads_;
  std::array<Slot, 3> slots_;
  Slot* staged_ = nullptr;
  std::optional<UnstagedBase> unstaged_;
  Slot* queued_ = nullptr;
  Slot* presenting_ = nullptr;
  uint64_t copy_value_ = 0, read_value_ = 0, intake_count_ = 0;
  uint64_t closed_color_read_ = 0, prepared_closed_color_read_ = 0;
  HRESULT transfer_error_ = S_OK;
  bool stop_ = false, reset_requested_ = false, model_reset_requested_ = false;
  std::atomic_bool draining_{false};
  std::atomic<const Window::QueuedBase*> queued_base_{nullptr};
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  WindowStatusDx12 status_;
  std::thread model_thread_, thread_;
};

inline HRESULT AsyncWindow::Initialize(ID3D12CommandQueue* producer, ID3D12CommandQueue* output, IDXGISwapChain4* chain,
                                       DXGI_COLOR_SPACE_TYPE space, const wchar_t* sdk_directory,
                                       void (*run_worker)(Worker&)) {
  producer_ = producer;
  physical_ = output;
  chain_ = chain;
  auto result = producer_->GetDevice(IID_PPV_ARGS(&device_));
  if (FAILED(result)) return result;
  result = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copied_));
  if (FAILED(result)) return result;
  result = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&displayed_reads_));
  if (FAILED(result)) return result;
  for (auto& slot : slots_) {
    result = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator));
    if (FAILED(result)) return result;
    result = device_->CreateCommandList(producer_->GetDesc().NodeMask, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                        slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.commands));
    if (FAILED(result)) return result;
    MarkCameraNeutralCommandsDx12(slot.commands.Get());
    result = slot.commands->Close();
    if (FAILED(result)) return result;
  }
  ComPtr<ID3D12CommandQueue> model_queue;
  auto model_desc = producer->GetDesc();
  model_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
  device_->CreateCommandQueue(&model_desc, IID_PPV_ARGS(&model_queue));
  result = output_.Initialize(output, chain, space, sdk_directory, run_worker,
                              (model_queue != nullptr ? model_queue.Get() : producer), displayed_reads_.Get());
  if (FAILED(result)) return result;
  if (output_.CanPackOnCopyQueue()) {
    device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&closed_color_reads_));
  }
  try {
    model_thread_ = std::thread([this] { PrepareQueuedModels(); });
    thread_ = std::thread([this] { Consume(); });
  } catch (...) {
    {
      std::scoped_lock lock(mutex_);
      stop_ = true;
      wake_.notify_all();
    }
    if (model_thread_.joinable()) model_thread_.join();
    return E_FAIL;
  }
  return S_OK;
}

inline HRESULT AsyncWindow::WaitForFence(ID3D12Fence* fence, uint64_t value) noexcept {
  const auto completed = fence->GetCompletedValue();
  if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
  return completed >= value ? S_OK : fence->SetEventOnCompletion(value, nullptr);
}

inline HRESULT AsyncWindow::Copy(Snapshot& destination, ID3D12Resource* source, D3D12_RESOURCE_STATES state,
                                 Slot& slot) noexcept {
  auto description = source->GetDesc();
  const bool implicit_source = state == D3D12_RESOURCE_STATE_COMMON
      && (description.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0;
  description.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
  description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  if (destination.image != nullptr) {
    const auto current = destination.image->GetDesc();
    if (current.Width != description.Width || current.Height != description.Height || current.Format != description.Format
        || current.SampleDesc.Count != description.SampleDesc.Count || current.SampleDesc.Quality != description.SampleDesc.Quality
        || current.Dimension != description.Dimension || current.MipLevels != description.MipLevels
        || current.DepthOrArraySize != description.DepthOrArraySize) destination.image.Reset();
  }
  if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return E_INVALIDARG;
  if (destination.image == nullptr) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const auto result = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&destination.image));
    if (FAILED(result)) return result;
  }
  destination.source = source;
  const std::array before{Transition(source, state, D3D12_RESOURCE_STATE_COPY_SOURCE),
                         Transition(destination.image.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)};
  const std::array after{Transition(destination.image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON),
                        Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, state)};
  if (state == D3D12_RESOURCE_STATE_COPY_SOURCE || implicit_source) {
    slot.commands->ResourceBarrier(1, &before[1]);
    slot.commands->CopyResource(destination.image.Get(), source);
    slot.commands->ResourceBarrier(1, &after[0]);
  } else {
    slot.commands->ResourceBarrier(static_cast<UINT>(before.size()), before.data());
    slot.commands->CopyResource(destination.image.Get(), source);
    slot.commands->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
  }
  return S_OK;
}

inline HRESULT AsyncWindow::Execute(Slot& slot) noexcept {
  const auto closed = slot.commands->Close();
  if (FAILED(closed)) return closed;
  ID3D12CommandList* lists[]{slot.commands.Get()};
  producer_->ExecuteCommandLists(1, lists);
  const auto value = ++copy_value_;
  slot.copy_value = value;
  const auto result = producer_->Signal(copied_.Get(), value);
  if (FAILED(result)) {
    std::scoped_lock lock(mutex_);
    transfer_error_ = result;
  }
  return result;
}

inline void AsyncWindow::Reclaim() noexcept {
  const auto copied = copied_->GetCompletedValue();
  const auto read = displayed_reads_->GetCompletedValue();
  const auto closed_read = (closed_color_reads_ != nullptr ? closed_color_reads_->GetCompletedValue() : 0);
  for (auto& slot : slots_) {
    if (slot.state != State::RETIRING || slot.model_preparing || copied < slot.copy_value || read < slot.read_value
        || closed_read < slot.closed_color_read) continue;
    slot.model = {};
    if (slot.textures.use_count() > 1) {
      // A source can still seed a new pair or supply its GUI. Keep that
      // immutable content even though its intake slot can accept another B.
      for (auto* snapshot : {&slot.base, &slot.scene, &slot.gui, &slot.media}) {
        snapshot->image.Reset();
      }
    }
    slot.textures.reset();
    slot.base.source.Reset();
    slot.scene.source.Reset();
    slot.gui.source.Reset();
    slot.media.source.Reset();
    slot.early_color = {};
    slot.copy_value = 0;
    slot.early_scene_value = 0;
    slot.read_value = 0;
    slot.closed_color_read = 0;
    slot.state = State::FREE;
  }
}

inline void AsyncWindow::DiscardStaged() noexcept {
  unstaged_.reset();
  if (staged_ == nullptr) return;
  staged_->state = State::RETIRING;
  staged_ = nullptr;
}

inline WindowResult AsyncWindow::Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt) {
  *receipt = {.result = WindowResult::FAILED, .source_epoch = frame.source_epoch,
              .source_sequence = frame.source_sequence, .color_version = frame.color_version};
  if (frame.complete_base == nullptr) return WindowResult::FAILED;
  const auto arrival = Clock::now();
  uint64_t arrival_qpc = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) {
    arrival_qpc = xefg_stage_timing::Qpc();
  }
#endif
  {
    std::scoped_lock lock(mutex_);
    DiscardStaged();
    Reclaim();
    if (FAILED(transfer_error_) || FAILED(device_->GetDeviceRemovedReason())) return receipt->result;
    const auto slot = std::ranges::find(slots_, State::FREE, &Slot::state);
    if (slot == slots_.end()) {
      // The frontend retains the closed B across retries. An early GUI
      // capture can retire before a slot opens, so keep the full-color route.
      unstaged_.emplace(UnstagedBase{.frame = frame, .image = frame.complete_base,
                                    .arrival = arrival, .arrival_qpc = arrival_qpc});
      auto& waiting = unstaged_->frame;
      waiting.final_color = frame.complete_base;
      waiting.ui = nullptr;
      waiting.media.interpolation_ui = nullptr;
      waiting.media.interpolation_ui_known = false;
      receipt->result = WindowResult::WARMING;
      return receipt->result;
    }
    staged_ = &*slot;
    staged_->state = State::STAGING;
  }
  auto& slot = *staged_;
  slot.arrival = arrival;
  slot.intake_wait = {};
  slot.base_closed = false;
  slot.arrival_qpc = arrival_qpc;
  slot.frame = frame;
  slot.frame.motion = nullptr;
  slot.frame.depth = nullptr;
  slot.frame.producer_fence = nullptr;
  slot.frame.producer_value = 0;
  slot.base.source = frame.complete_base;
  if (closed_color_reads_ != nullptr && frame.enabled && frame.final_color == frame.complete_base && frame.ui == nullptr
      && frame.color_state == D3D12_RESOURCE_STATE_COMMON && frame.producer_fence != nullptr && frame.producer_value != 0) {
    uint32_t version = 0;
    UINT bytes = sizeof(version);
    if (SUCCEEDED(frame.complete_base->GetPrivateData(NVIDIA_VFG_CLOSED_COLOR_READS, &bytes, &version))
        && bytes == sizeof(version) && version == NVIDIA_VFG_CLOSED_COLOR_READS_VERSION) {
      slot.early_color = {.image = frame.complete_base, .producer = frame.producer_fence, .value = frame.producer_value};
    }
  }
  const auto distinct_scene = frame.enabled && frame.final_color != nullptr && frame.final_color != frame.complete_base;
  const auto copy_gui = frame.enabled ? frame.ui : nullptr;
  const auto copy_media = frame.enabled ? frame.media.interpolation_ui : nullptr;
  if (distinct_scene || copy_gui != nullptr || copy_media != nullptr) {
    auto result = slot.allocator->Reset();
    if (SUCCEEDED(result)) result = slot.commands->Reset(slot.allocator.Get(), nullptr);
    if (FAILED(result)) {
      slot.frame.enabled = false;
      return receipt->result;
    }
    if (distinct_scene) result = Copy(slot.scene, frame.final_color, frame.color_state, slot);
    if (SUCCEEDED(result) && copy_gui != nullptr) result = Copy(slot.gui, copy_gui, D3D12_RESOURCE_STATE_COMMON, slot);
    if (SUCCEEDED(result) && copy_media != nullptr) result = Copy(slot.media, copy_media, D3D12_RESOURCE_STATE_COMMON, slot);
    if (SUCCEEDED(result)) result = Execute(slot);
    else slot.commands->Close();
    if (FAILED(result)) {
      slot.frame.enabled = false;
      return receipt->result;
    }
    receipt->first_read_fence = copied_.Get();
    receipt->first_read_value = slot.copy_value;
    receipt->first_color_read_submitted = true;
    if (distinct_scene) slot.early_scene_value = slot.copy_value;
  }
  slot.frame.final_color = distinct_scene ? slot.scene.image.Get() : nullptr;
  slot.frame.ui = copy_gui != nullptr ? slot.gui.image.Get() : nullptr;
  slot.frame.media.interpolation_ui = copy_media != nullptr ? slot.media.image.Get() : nullptr;
  slot.frame.color_state = D3D12_RESOURCE_STATE_COMMON;
  receipt->result = frame.enabled ? WindowResult::WARMING : WindowResult::DISABLED;
  return receipt->result;
}

inline HRESULT AsyncWindow::Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
  if ((flags & DXGI_PRESENT_TEST) != 0) return output_.Test(sync, flags);
  if (receipt == nullptr) return E_INVALIDARG;
  std::unique_lock lock(mutex_);
  if (FAILED(transfer_error_)) return transfer_error_;
  if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) return removed;
  while (staged_ == nullptr && unstaged_) {
    Reclaim();
    const auto available = std::ranges::find(slots_, State::FREE, &Slot::state);
    if (available != slots_.end()) {
      available->state = State::STAGING;
      available->frame = unstaged_->frame;
      available->base.source = unstaged_->image;
      available->frame.final_color = nullptr;
      available->frame.color_state = D3D12_RESOURCE_STATE_COMMON;
      available->arrival = unstaged_->arrival;
      available->intake_wait = {};
      available->arrival_qpc = unstaged_->arrival_qpc;
      available->base_closed = false;
      staged_ = &*available;
      unstaged_.reset();
      break;
    }
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) return DXGI_ERROR_WAS_STILL_DRAWING;
    wake_.wait_for(lock, std::chrono::milliseconds(1));
    if (FAILED(transfer_error_)) return transfer_error_;
    if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) return removed;
  }
  if (staged_ == nullptr) return DXGI_ERROR_INVALID_CALL;
  auto& slot = *staged_;
  if (!slot.base_closed) {
    lock.unlock();
    // Bridge has now enqueued B's dependency even when the clean scene was
    // available during Prepare. Stage it while the preceding B can still be
    // on the worker, and retain this copy across a nonblocking intake retry.
    auto result = slot.copy_value == 0 ? slot.allocator->Reset() : S_OK;
    if (SUCCEEDED(result)) result = slot.commands->Reset(slot.allocator.Get(), nullptr);
    if (SUCCEEDED(result)) {
      result = Copy(slot.base, slot.base.source.Get(), D3D12_RESOURCE_STATE_COMMON, slot);
      if (SUCCEEDED(result)) result = Execute(slot);
      else slot.commands->Close();
    }
    lock.lock();
    if (FAILED(result)) {
      DiscardStaged();
      return result;
    }
    slot.base_closed = true;
  }
  receipt->first_read_fence = copied_.Get();
  receipt->first_read_value = slot.copy_value;
  const auto capacity = [&] {
    Reclaim();
    const auto outstanding = std::ranges::count_if(slots_, [](const Slot& slot) {
      return slot.state == State::QUEUED || slot.state == State::PRESENTING || slot.state == State::RETIRING;
    });
    // Retain room for one producer turn while the preceding frame is
    // handled by the physical owner, including its resource read retirement.
    return queued_ == nullptr && outstanding < 2;
  };
  while (!capacity()) {
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) return DXGI_ERROR_WAS_STILL_DRAWING;
    if (FAILED(transfer_error_)) return transfer_error_;
    if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) return removed;
    // Charge only capacity wait during which the source is already copied.
    // Earlier GPU production still belongs to the real source interval.
    const auto before = Clock::now();
    const auto copied = copied_->GetCompletedValue();
    wake_.wait_for(lock, std::chrono::milliseconds(1));
    if (copied != UINT64_MAX && copied >= slot.copy_value) slot.intake_wait += Clock::now() - before;
  }
  if (FAILED(transfer_error_)) {
    DiscardStaged();
    return transfer_error_;
  }
  slot.frame.complete_base = slot.base.image.Get();
  if (!slot.frame.enabled || slot.frame.final_color == nullptr) slot.frame.final_color = slot.frame.complete_base;
  if (!slot.frame.enabled) {
    slot.frame.ui = nullptr;
    slot.frame.media.interpolation_ui = nullptr;
  }
  slot.frame.producer_fence = copied_.Get();
  slot.frame.producer_value = slot.early_scene_value != 0 && slot.frame.enabled ? slot.early_scene_value : slot.copy_value;
  slot.sync = sync;
  slot.flags = flags;
  slot.model_prepared.store(false, std::memory_order_relaxed);
  slot.model_cancelled.store(false, std::memory_order_relaxed);
  if (slot.early_color.image != nullptr) {
    slot.closed_color_read = closed_color_read_ = slot.copy_value;
    receipt->first_read_fence = closed_color_reads_.Get();
    receipt->first_read_value = slot.closed_color_read;
  }
  slot.queued_base = {.value = slot.copy_value, .epoch = slot.frame.source_epoch,
                      .sequence = slot.frame.source_sequence, .arrival = slot.arrival,
                      .accepted = Clock::now(),
                      .model = &slot.model, .model_ready = &slot.model_prepared};
  slot.state = State::QUEUED;
  queued_ = std::exchange(staged_, nullptr);
  queued_base_.store(&slot.queued_base, std::memory_order_release);
  output_.NotifySourceAccepted();
  receipt->backend_sequence = ++intake_count_;
  receipt->result = slot.frame.enabled ? WindowResult::WARMING : WindowResult::DISABLED;
  receipt->generation_scheduled = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (slot.arrival_qpc != 0) {
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgIntake", TraceLoggingLevel(5),
                      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_), "PhysicalSwapChain"),
                      TraceLoggingUInt64(slot.arrival_qpc, "SourceArrivalQpc"),
                      TraceLoggingUInt64(slot.frame.source_epoch, "SourceEpoch"),
                      TraceLoggingUInt64(slot.frame.source_sequence, "SourceSequence"),
                      TraceLoggingUInt64(slot.frame.color_version, "ColorVersion"),
                      TraceLoggingUInt64(xefg_stage_timing::Qpc(), "IntakeQpc"),
                      TraceLoggingUInt64(slot.copy_value, "SnapshotFenceValue"));
  }
#endif
  wake_.notify_all();
  return S_OK;
}

inline void AsyncWindow::PrepareQueuedModels() noexcept {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG Model Input");
  std::unique_lock lock(mutex_);
  const auto next = [&]() -> Slot* {
    Slot* first = (presenting_ != nullptr && !presenting_->model_prepared ? presenting_
                  : queued_ != nullptr && !queued_->model_prepared ? queued_ : nullptr);
    for (auto& slot : slots_) {
      if (slot.state == State::RETIRING && slot.closed_color_read != 0 && !slot.model_prepared
          && (first == nullptr || slot.copy_value < first->copy_value)) first = &slot;
    }
    return first;
  };
  for (;;) {
    wake_.wait(lock, [&] { return stop_ || model_reset_requested_ || next() != nullptr; });
    if (stop_) return;
    if (model_reset_requested_) {
      lock.unlock();
      output_.DisableModel();
      lock.lock();
      model_reset_requested_ = false;
      wake_.notify_all();
      continue;
    }

    auto& slot = *next();
    // Consume can deliver a cancelled source as B-only while this thread
    // still reads the immutable packet. Reclaim waits for that borrow.
    slot.model_preparing = true;
    lock.unlock();
    output_.ReclaimModelCopies();
    std::shared_ptr<SourceTextures> textures;
    Window::PreparedModel model;
    try {
      if (!slot.model_cancelled.load(std::memory_order_acquire)) {
        if (slot.frame.enabled) {
          textures = std::make_shared<SourceTextures>(SourceTextures{
              .complete_base = slot.base.image, .clean = slot.frame.final_color, .ui = slot.frame.ui,
              .media_ui = slot.frame.media.interpolation_ui, .producer = copied_,
              .full_value = slot.copy_value, .clean_value = slot.frame.producer_value,
          });
        }
        model = output_.PrepareModel(slot.frame, textures, &slot.model_cancelled,
                                     slot.closed_color_read != 0 ? &slot.early_color : nullptr);
      }
    } catch (...) {
      model.result = WindowResult::FAILED;
    }
    const auto release = (slot.closed_color_read != 0
        ? output_.SignalClosedColorRead(copied_.Get(), slot.closed_color_read, closed_color_reads_.Get()) : S_OK);
    lock.lock();
    if (slot.model_cancelled.load(std::memory_order_acquire)) output_.CloseModelOutput(model);
    slot.textures = std::move(textures);
    slot.model = std::move(model);
    slot.model_preparing = false;
    slot.model_prepared.store(true, std::memory_order_release);
    if (slot.closed_color_read != 0) prepared_closed_color_read_ = slot.closed_color_read;
    if (FAILED(release)) transfer_error_ = release;
    output_.NotifySourceAccepted();
    wake_.notify_all();
  }
}

inline void AsyncWindow::CancelModelPreparation() noexcept {
  model_reset_requested_ = true;
  output_.CancelPreparedInterpolation(presenting_ != nullptr ? &presenting_->model_cancelled : nullptr,
                                      queued_ != nullptr ? &queued_->model_cancelled : nullptr);
  wake_.notify_all();
}

inline void AsyncWindow::Consume() noexcept {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG Present");
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [&] { return queued_ != nullptr || reset_requested_ || stop_; });
    if (queued_ == nullptr && stop_) return;
    if (reset_requested_) {
      reset_requested_ = false;
      output_.Disable(false);
    }
    if (queued_ == nullptr) continue;
    auto& slot = *std::exchange(queued_, nullptr);
    const Window::Backpressure backpressure{copied_.Get(), queued_base_, draining_, slot.model_cancelled};
    queued_base_.store(nullptr, std::memory_order_release);
    presenting_ = &slot;
    slot.state = State::PRESENTING;
    wake_.notify_all();
    wake_.wait(lock, [&] { return slot.model_prepared || slot.model_cancelled.load(std::memory_order_acquire); });
    auto frame = slot.frame;
    if (slot.model_cancelled.load(std::memory_order_acquire)) frame.enabled = false;
    const auto model = (slot.model_prepared ? slot.model : Window::PreparedModel{});
    lock.unlock();
    HRESULT result = S_OK;
    bool prepared = false;
    WindowReceiptDx12 receipt;
    for (;;) {
      if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) {
        result = removed;
        break;
      }
      try {
        if (!prepared) {
          output_.Prepare(frame, &receipt, slot.arrival, slot.arrival_qpc, copied_.Get(), slot.copy_value,
                          &model, slot.intake_wait);
          prepared = true;
        }
        if (prepared) {
          if (draining_.load(std::memory_order_acquire)) output_.CancelPreparedInterpolation();
          // Intake already honored the application's DO_NOT_WAIT. The
          // accepted B still belongs to this owner during a resize or handoff.
          bool base_attempted = false;
          result = output_.Present(slot.sync, slot.flags & ~DXGI_PRESENT_DO_NOT_WAIT, &receipt, &base_attempted, &backpressure);
          if (base_attempted && result != DXGI_ERROR_WAS_STILL_DRAWING) break;
        }
      } catch (...) {
        result = E_FAIL;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    output_.CloseModelOutput(model);
    uint64_t value = 0;
    const auto sealed = output_.SignalDisplayTail(&value);
    lock.lock();
    read_value_ = value;
    slot.read_value = value;
    slot.state = State::RETIRING;
    presenting_ = nullptr;
    if (FAILED(sealed)) transfer_error_ = sealed;
    output_.Query(&status_);
    status_.last_present_result = result;
    wake_.notify_all();
  }
}

inline void AsyncWindow::Disable() noexcept {
  std::scoped_lock lock(mutex_);
  DiscardStaged();
  reset_requested_ = true;
  CancelModelPreparation();
}

inline HRESULT AsyncWindow::Drain() noexcept {
  std::unique_lock lock(mutex_);
  draining_.store(true, std::memory_order_release);
  DiscardStaged();
  CancelModelPreparation();
  wake_.wait(lock, [&] {
    return presenting_ == nullptr && queued_ == nullptr && !model_reset_requested_
        && prepared_closed_color_read_ >= closed_color_read_;
  });
  if (FAILED(transfer_error_) && SUCCEEDED(device_->GetDeviceRemovedReason())) {
    // A failed queue signal may have followed an executed command list.
    // Take a fresh tail on both queues before freeing any of their operands.
    const auto new_copy = producer_->Signal(copied_.Get(), copy_value_);
    const auto new_read = physical_->Signal(displayed_reads_.Get(), read_value_);
    if (FAILED(new_copy)) return new_copy;
    if (FAILED(new_read)) return new_read;
    if (closed_color_read_ != 0) {
      const auto new_closed_read = output_.SignalClosedColorRead(copied_.Get(), closed_color_read_, closed_color_reads_.Get());
      if (FAILED(new_closed_read)) return new_closed_read;
    }
  }
  auto result = WaitForFence(copied_.Get(), copy_value_);
  if (SUCCEEDED(result)) result = WaitForFence(displayed_reads_.Get(), read_value_);
  if (SUCCEEDED(result) && closed_color_read_ != 0) {
    result = WaitForFence(closed_color_reads_.Get(), closed_color_read_);
  }
  if (SUCCEEDED(result)) {
    Reclaim();
    transfer_error_ = S_OK;
  }
  draining_.store(false, std::memory_order_release);
  return result;
}

inline void AsyncWindow::BeginResize() noexcept {
  const auto result = Drain();
  std::scoped_lock lock(mutex_);
  if (SUCCEEDED(result)) {
    output_.BeginResize();
    output_.Query(&status_);
  } else {
    status_.sdk_return_code = static_cast<uint32_t>(result);
  }
}

inline WindowResult AsyncWindow::EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept {
  std::scoped_lock lock(mutex_);
  const auto result = output_.EndResize(space);
  output_.Query(&status_);
  return result;
}

inline void AsyncWindow::Query(WindowStatusDx12* status) const noexcept {
  std::scoped_lock lock(mutex_);
  *status = status_;
  status->accepted_app_presents = intake_count_;
}

inline AsyncWindow::~AsyncWindow() {
  if (!thread_.joinable()) return;
  const auto result = Drain();
  {
    std::scoped_lock lock(mutex_);
    stop_ = true;
    wake_.notify_all();
  }
  thread_.join();
  model_thread_.join();
  if (FAILED(result) && SUCCEEDED(device_->GetDeviceRemovedReason())) {
    for (auto& slot : slots_) {
      slot.allocator.Detach();
      slot.commands.Detach();
      slot.early_color.image.Detach();
      slot.early_color.producer.Detach();
      for (auto* texture : {&slot.base, &slot.scene, &slot.gui, &slot.media}) {
        texture->source.Detach();
        texture->image.Detach();
      }
    }
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
