/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <shared_mutex>
#include <thread>
#include <utility>

#include "../brand.h"
#include "../temporal_fg_api.hpp"
#include "dev_xefg_stage_timing.hpp"
#include "fg_ui_composition_dx12.hpp"
#include "standalone_vfg_pacing.hpp"
#include "vfg_generator_dx12.hpp"
#include "vfg_scrgb_codec_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {
using Microsoft::WRL::ComPtr;

struct Settings {
  bool enabled = false;
  uint32_t model = 1;
  uint32_t multiplier = vfg::DEFAULT_MULTIPLIER;
  uint32_t output_fps = 0;
  bool operator==(const Settings&) const = default;
};

inline void MeasureDuration(Clock::duration sample, Clock::duration* estimate) noexcept {
  if (sample <= Clock::duration::zero()) return;
  *estimate = (*estimate > Clock::duration::zero() ? (*estimate * 3 + sample) / 4 : sample);
}

struct Surface {
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  DXGI_ALPHA_MODE alpha = DXGI_ALPHA_MODE_UNSPECIFIED;
  bool operator==(const Surface&) const = default;

  bool IsScRgb() const noexcept {
    return format == DXGI_FORMAT_R16G16B16A16_FLOAT && space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  }

  DXGI_FORMAT GeneratorFormat() const noexcept {
    if (width == 0 || height == 0 || (alpha != DXGI_ALPHA_MODE_UNSPECIFIED && alpha != DXGI_ALPHA_MODE_IGNORE)) {
      return DXGI_FORMAT_UNKNOWN;
    }
    if (format == DXGI_FORMAT_R10G10B10A2_UNORM
        && (space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 || space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)) {
      return format;
    }
    if (space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
        && (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM)) {
      return format;
    }
    if (IsScRgb()) return DXGI_FORMAT_R10G10B10A2_UNORM;
    return DXGI_FORMAT_UNKNOWN;
  }

  bool SupportsInterpolation() const noexcept {
    return GeneratorFormat() != DXGI_FORMAT_UNKNOWN;
  }
};

struct Source {
  uint64_t epoch = 0, sequence = 0, color_version = 0;
  std::optional<uint32_t> input_slot;
  bool layered = false;
  int64_t media_due_qpc = 0;
  uintptr_t media_clock = 0;
  Clock::time_point arrival;
  Clock::duration late_pacing_time{};
};

struct MediaMidpoint {
  Clock::time_point target;
  Clock::time_point base_due;
  bool has_ui = false;
};

inline std::optional<MediaMidpoint> ResolveMediaMidpoint(int64_t previous, int64_t current, bool has_ui) noexcept {
  if (previous <= 0 || current <= previous) return std::nullopt;
  LARGE_INTEGER qpc{}, frequency{};
  if (!QueryPerformanceCounter(&qpc) || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
    return std::nullopt;
  }
  const auto middle = std::midpoint(previous, current);
  if (middle <= qpc.QuadPart || current - qpc.QuadPart > current - previous) return std::nullopt;
  const auto now = Clock::now();
  const auto shift = [&](int64_t target) {
    const auto offset = std::chrono::duration<double>(static_cast<double>(target - qpc.QuadPart) / frequency.QuadPart);
    return now + std::chrono::duration_cast<Clock::duration>(offset);
  };
  return MediaMidpoint{.target = shift(middle), .base_due = shift(current), .has_ui = has_ui};
}

struct SharedImage {
  ComPtr<ID3D12Resource> buffer;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
};

struct SourceTextures {
  ComPtr<ID3D12Resource> complete_base, clean, ui, media_ui;
  ComPtr<ID3D12Fence> producer;
  uint64_t full_value = 0, clean_value = 0;
};

struct Batch {
  uint64_t generation = 0;
  uint32_t previous = 0, current = 0, multiplier = vfg::DEFAULT_MULTIPLIER, model = 1;
  uint64_t reference_sequence = 0;
  uint64_t input_value = 0;
  std::optional<MediaMidpoint> media;
  std::shared_ptr<const SourceTextures> overlay;
  std::array<SharedImage, vfg::MAX_OUTPUT_SLOTS> outputs;
  std::atomic_bool cancelled{false};
  std::atomic_bool finished{false};
  std::atomic_bool inputs_retired{false};
  std::atomic_bool output_closed{false};
  std::atomic_uint64_t last_display_read{0};
  std::atomic<Clock::time_point> observed_input_ready{};
  // A signal advanced during error cleanup does not set a ready bit.
  std::atomic_uint32_t ready_phases{0};
  std::atomic_uint32_t duplicate_phases{0};
  std::array<std::atomic<Clock::time_point>, vfg::MAX_OUTPUT_SLOTS> started_at{};
  std::array<uint64_t, vfg::MAX_OUTPUT_SLOTS> ready_values{};
#if defined(NR_NEXUS_DEV_CONTROL)
  vfg::RunTraceContext run_trace;
  std::array<uint64_t, vfg::MAX_OUTPUT_SLOTS> ready_qpc{};
  std::atomic_uint64_t input_ready_qpc{0};
  std::atomic_uint32_t submitted_phases{0};
  uint64_t closed_qpc = 0, input_ready_at_close_qpc = 0, input_completed_at_close = 0;
  uint64_t wait_wake_qpc = 0;
  uint32_t wait_phase = 0;
  uint32_t submitted_at_close = 0, ready_at_close = 0, duplicates_at_close = 0, accepted_phases = 0, busy_phases = 0;
  bool finished_at_close = false;
#endif
  uint32_t FirstPhase() const noexcept { return media ? multiplier / 2 : 1; }
  uint32_t EndPhase() const noexcept { return media ? multiplier / 2 + 1 : multiplier; }

  void Finish(bool retired) noexcept {
    inputs_retired.store(retired, std::memory_order_release);
    finished.store(true, std::memory_order_release);
  }

  bool HoldsInput(uint32_t slot) const noexcept {
    return (previous == slot || current == slot) && !inputs_retired.load(std::memory_order_acquire);
  }
};

struct Images {
  std::array<SharedImage, vfg::INPUT_SLOT_COUNT> inputs;
  ComPtr<ID3D12Fence> input_ready, image_ready;
  std::atomic_uint64_t last_d3d_use{0};
  std::atomic_uint64_t last_model_use{0};
  fg_ui_composition::Compositor compositor;
  std::optional<vfg::ScRgbCodec> sc_rgb;
  bool compositor_ready = false;
};

struct GeneratorRequest {
  uint64_t revision = 0;
  Surface surface;
  uint32_t model = 1;
  bool enabled = false;
  bool operator==(const GeneratorRequest&) const = default;
};

struct Worker {
  std::shared_mutex mutex;
  std::condition_variable_any wake;
  std::unique_ptr<void, decltype(&CloseHandle)> input_arrived{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> input_cancelled{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> output_changed{nullptr, &CloseHandle};
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12Fence> d3d_done, display_tail, model_done;
  std::filesystem::path sdk_directory;
  GeneratorRequest request;
  bool stopping = false;
  std::shared_ptr<Images> images;
  std::deque<std::shared_ptr<Batch>> jobs;
  std::shared_ptr<Batch> active_batch;
  VfgAvailability availability = VfgAvailability::DISABLED;
  int32_t runtime_result = 0;
  std::array<Clock::duration, vfg::MAX_OUTPUT_SLOTS> phase_cost{};
  Clock::duration first_submission_cost{};
  uint64_t output_allocation_failed_generation = 0;
  int32_t output_allocation_result = 0;
  bool retrying_evaluation = false;

  uint64_t CompletedDisplayReads() const noexcept {
    const auto completed = d3d_done->GetCompletedValue();
    return display_tail != nullptr ? std::max(completed, display_tail->GetCompletedValue()) : completed;
  }

  void Cancel(Batch& batch) const noexcept {
    if (!batch.cancelled.exchange(true, std::memory_order_acq_rel)
        && !batch.finished.load(std::memory_order_acquire)) SetEvent(input_cancelled.get());
  }

  void CancelQueued() noexcept {
    for (const auto& job : jobs) {
      Cancel(*job);
      job->Finish(true);
    }
    jobs.clear();
  }

  void CancelBatches() noexcept {
    CancelQueued();
    if (active_batch != nullptr) {
      Cancel(*active_batch);
    }
    if (output_changed != nullptr) SetEvent(output_changed.get());
  }

  void CloseOutput(Batch& batch) noexcept {
    std::unique_lock lock(mutex);
    Cancel(batch);
    batch.output_closed.store(true, std::memory_order_release);
    wake.notify_all();
  }

  void Stop() noexcept {
    std::unique_lock lock(mutex);
    stopping = true;
    CancelBatches();
    wake.notify_all();
  }

  HRESULT WaitForInput(ID3D12Fence* fence, const Batch& batch, uint64_t* registered_value) const noexcept {
    // NvVFX_Run can block on a queued CUDA input wait. Keep this wait on the
    // worker and let a closed source pair leave before entering the SDK.
    while (!batch.cancelled.load(std::memory_order_acquire)) {
      const auto completed = fence->GetCompletedValue();
      if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
      if (completed >= batch.input_value) return S_OK;
      if (*registered_value != batch.input_value) {
        const auto result = fence->SetEventOnCompletion(batch.input_value, input_arrived.get());
        if (FAILED(result)) return result;
        *registered_value = batch.input_value;
      }
      const HANDLE events[]{input_cancelled.get(), input_arrived.get()};
      if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
      // A late wake from a prior pair is not this pair's fence completion.
    }
    return S_FALSE;
  }

  void RecordPairResult(uint64_t generation, const vfg::Error& error, bool can_retry_evaluation, bool certified_phase) noexcept {
    if (certified_phase) retrying_evaluation = false;
    if (error.Ok()) {
      if (certified_phase) runtime_result = 0;
      return;
    }
    if (error.status == vfg::Status::OUTPUT_ALLOCATION_FAILED) {
      output_allocation_failed_generation = generation;
      output_allocation_result = static_cast<int32_t>(error.native_code);
      return;
    }
    runtime_result = static_cast<int32_t>(error.native_code);
    // A safely retired fault gets a fresh source pair. Stop this instance if
    // that retry also fails without certifying any phase.
    if (!can_retry_evaluation || retrying_evaluation) availability = VfgAvailability::EVALUATION_FAILED;
    retrying_evaluation = can_retry_evaluation;
  }
};

struct Recording {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  std::shared_ptr<Images> images;
  std::shared_ptr<Batch> batch;
  std::shared_ptr<const SourceTextures> textures;
  ComPtr<ID3D12Resource> source, destination, gui_source, gui_destination;
  fg_ui_composition::Binding gui_binding;
  vfg::ScRgbCodec::Binding color_binding;
  uint64_t value = 0;
  ID3D12Fence* completion = nullptr;
  std::atomic_uint64_t* last_use = nullptr;
  std::atomic_uint64_t* last_image_read = nullptr;
  bool submitted = false, recovery = false;

  void CommitSubmitted(ID3D12Fence* fence, uint64_t completed_value) noexcept {
    completion = fence;
    value = completed_value;
    if (gui_binding.recorded) {
      gui_binding.CommitSubmitted(fence, value);
    }
    if (color_binding.recorded) {
      color_binding.CommitSubmitted(fence, value);
    }
  }

  void RetireViews() noexcept {
    gui_binding.RetireCompleted();
    color_binding.RetireCompleted();
    images.reset();
    batch.reset();
    textures.reset();
    source.Reset();
    destination.Reset();
    gui_source.Reset();
    gui_destination.Reset();
    last_use = nullptr;
    last_image_read = nullptr;
    completion = nullptr;
    value = 0;
    submitted = false;
  }
};

class RecordingPool {
 public:
  HRESULT Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Fence* display_tail = nullptr) noexcept;
  Recording* Start(bool nonblocking, HRESULT* result, bool async_base = false) noexcept;
  HRESULT Submit(Recording* recording, Clock::time_point deadline = {}) noexcept;
  HRESULT SignalDisplayTail(uint64_t* value) noexcept;
  HRESULT Drain() noexcept;
  void RetireCompleted() noexcept;
  void AbandonInFlight() noexcept;
  ID3D12Fence* Fence() const noexcept { return fence_.Get(); }

 private:
  HRESULT Seal() noexcept;
  void CommitDisplayTail(uint64_t value) noexcept;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_, display_tail_;
  std::array<Recording, 8> recordings_;
  // The async owner can owe one presenting B and one queued B after a seal failure.
  std::array<Recording, 2> recovery_recordings_;
  Recording* unsealed_ = nullptr;
  HRESULT seal_error_ = S_OK;
  uint64_t value_ = 0;
};

enum class InterpolationEnd : uint32_t { NONE, BASE_PRESENTED, BASE_FAILED, PHASES_RESOLVED, DEADLINE, NO_SLOT, OUTPUT_FAILED };

// The native frontend serializes all calls that can copy or flip this chain.
// The CUDA worker owns neither its queue nor any of its backbuffers.
class Window {
 public:
  using ReadSettings = Settings (*)() noexcept;

  struct PreparedModel {
    std::shared_ptr<Batch> batch;
    std::shared_ptr<Images> images;
    WindowResult result = WindowResult::DISABLED;
    uint64_t read_value = 0, generation = 0;
    bool layered = false;
  };

  struct QueuedBase {
    uint64_t value = 0;
    Clock::time_point arrival;
  };

  struct Backpressure {
    ID3D12Fence* snapshots;
    const std::atomic<const QueuedBase*>& queued_base;
    const std::atomic_bool& draining;
    const std::atomic_bool& source_cancelled;

    bool Cancelled() const noexcept {
      return draining.load(std::memory_order_acquire) || source_cancelled.load(std::memory_order_acquire);
    }

    const QueuedBase* NextReadyBase() const noexcept {
      const auto* queued = queued_base.load(std::memory_order_acquire);
      if (queued == nullptr) return nullptr;
      const auto completed = snapshots->GetCompletedValue();
      return completed != UINT64_MAX && completed >= queued->value ? queued : nullptr;
    }
  };

  explicit Window(ReadSettings read_settings) : settings_(read_settings) {}

  HRESULT Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE space,
                     const wchar_t* sdk_directory, void (*run_worker)(Worker&) = nullptr,
                     ID3D12CommandQueue* input_queue = nullptr, ID3D12Fence* display_tail = nullptr);
  ~Window();

  PreparedModel PrepareModel(const WindowFrameDx12& frame, std::shared_ptr<const SourceTextures> textures,
                             const std::atomic_bool* cancelled = nullptr);
  void ReclaimModelCopies() noexcept {
    std::scoped_lock lock(model_mutex_);
    model_recordings_.RetireCompleted();
  }
  void CloseModelOutput(const PreparedModel& model) noexcept {
    if (model.batch != nullptr) {
      worker_->CloseOutput(*model.batch);
    }
  }
  HRESULT SignalDisplayTail(uint64_t* value) noexcept { return display_recordings_.SignalDisplayTail(value); }
  WindowResult Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt,
                       Clock::time_point arrival = Clock::now(), uint64_t arrival_qpc = 0,
                       ID3D12Fence* base_ready = nullptr, uint64_t base_ready_value = 0,
                       const PreparedModel* prepared_model = nullptr, Clock::duration intake_wait = {});
  HRESULT Present(UINT sync, UINT flags, WindowReceiptDx12* receipt, bool* base_attempted = nullptr,
                  const Backpressure* backpressure = nullptr) noexcept;
  HRESULT Test(UINT sync, UINT flags) noexcept {
    std::scoped_lock lock(flip_mutex_);
    return chain_->Present(sync, flags);
  }
  void DisableModel() noexcept {
    std::scoped_lock lock(model_mutex_);
    ApplyModelSettings({});
  }
  void CancelPreparedInterpolation(std::atomic_bool* presenting = nullptr, std::atomic_bool* queued = nullptr) noexcept {
    if (worker_ == nullptr) return;
    std::unique_lock lock(worker_->mutex);
    for (auto* cancelled : {presenting, queued}) {
      if (cancelled != nullptr) cancelled->store(true, std::memory_order_release);
    }
    worker_->CancelBatches();
    worker_->wake.notify_all();
  }
  void NotifySourceAccepted() noexcept {
    SetEvent(worker_->output_changed.get());
  }
  void Disable(bool reset_model = true) noexcept;
  void BeginResize() noexcept;
  WindowResult EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept;
  void Query(WindowStatusDx12* status) const noexcept { *status = counters_; }

 private:
  struct ModelSource {
    Source source;
    std::shared_ptr<const SourceTextures> textures;
    std::shared_ptr<Images> images;
    D3D12_RESOURCE_STATES scene_state = D3D12_RESOURCE_STATE_COMMON;
    bool nr_edited = false;
    bool identified_media = false;
    bool premultiplied_ui = true;
  };

  struct GeneratedCopy {
    uint32_t phase = 0, destination = 0;
    uint64_t read_done = 0;
  };

  struct BaseReadiness {
    ComPtr<ID3D12Fence> fence;
    uint64_t value = 0, completed = 0;
    Clock::time_point arrival, last_pending, observed_ready;
    bool pending_at_present = false;
    uint64_t display_copy = 0;
    Clock::time_point display_submitted, display_pending, display_ready;

    [[nodiscard]] bool Pending() const noexcept { return fence != nullptr && completed < value; }
  };

  struct Pending {
    Source source;
    ComPtr<ID3D12Resource> base;
    BaseReadiness base_readiness;
    bool base_dependency_queued = false;
    D3D12_RESOURCE_STATES base_state = D3D12_RESOURCE_STATE_COMMON;
    std::shared_ptr<Batch> batch;
    std::shared_ptr<Images> images;
    std::optional<uint32_t> copied_to;
    std::optional<GeneratedCopy> generated_copy;
    uint64_t last_read = 0;
    uint32_t next_phase = 0;
    Clock::time_point pacing_start;
    Clock::time_point generated_capacity;
    Clock::time_point reserved_base_slot;
    std::optional<GamePacing::Schedule> schedule;
    std::optional<GamePacing::Accepted> latest_generated;
    UINT schedule_sync = 0;
    bool async_intake = false;
    bool interpolation_closed = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t arrival_qpc = 0, base_prepared_qpc = 0, previous_phase_reported_qpc = 0;
    uint64_t final_color_producer_fence = 0, final_color_producer_value = 0, producer_completed_at_arrival = 0;
    uint32_t previous_phase_reported_ordinal = 0, base_feedback_probes = 0;
    uint32_t phase_feedback_ordinal = 0, deferred_for_predecessor = 0, skipped_for_predecessor = 0;
    int64_t phase_deadline_us = 0, phase_target_us = 0, base_target_us = 0, base_wait_us = 0;
    int64_t balanced_tail_base_probe_us = 0;
    uint32_t considered_phases = 0, remaining_at_close = 0;
    InterpolationEnd end_reason = InterpolationEnd::NONE;
#endif
  };

  void ResetHistory() noexcept;
  void ApplySettings(Settings settings) noexcept;
  void ApplyModelSettings(Settings settings) noexcept;
  void PublishStatus() noexcept;
  void CloseInterpolation(Pending& pending, InterpolationEnd reason) noexcept;
  enum class OutputWait { DUE, BUSY, REPLAN };
  void WaitForTarget(Clock::time_point target, const Backpressure* backpressure) noexcept;
  OutputWait WaitForOutput(Clock::time_point target, bool nonblocking, const Backpressure* backpressure) noexcept;
  Clock::time_point PhysicalScanTime(uint32_t ordinal, Clock::time_point submit_begin) const noexcept;
  void ObserveBaseReadiness(BaseReadiness* base, Clock::time_point now) noexcept;
  std::optional<GamePacing::Accepted> ObserveOutput() noexcept;
  GamePacing::Image DescribeBase(Pending& pending, Clock::time_point now) noexcept;
  Clock::time_point PaceInterpolation(Pending& pending, UINT sync, UINT flags,
                                      const Backpressure* backpressure) noexcept;
  HRESULT CopyToBackbuffer(ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                           const SharedImage* image, ID3D12Resource* ui, bool nonblocking,
                           uint32_t* destination_index, uint64_t* last_read,
                           Clock::time_point deadline = {}) noexcept;
  HRESULT PresentPhysical(Pending& pending, UINT sync, UINT flags, uint32_t phase,
                          uint32_t buffer_index, uint64_t copy_value) noexcept;

  ReadSettings settings_ = nullptr;
  Settings current_settings_;
  ComPtr<IDXGISwapChain4> chain_;
  ComPtr<ID3D12CommandQueue> queue_;
  std::mutex flip_mutex_;
  std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, &CloseHandle};
  std::shared_ptr<Worker> worker_;
  uint64_t armed_snapshot_ = 0;
  Surface surface_;
  RecordingPool display_recordings_;
  std::mutex model_mutex_;
  RecordingPool model_recordings_;
  ComPtr<ID3D12CommandQueue> input_queue_;
  std::optional<ModelSource> model_history_;
  Settings model_settings_;
  uint64_t input_value_ = 0, model_generation_ = 1, generation_ = 1;
  uint64_t presented_model_generation_ = 0;
  std::optional<Source> history_;
  std::optional<Pending> pending_;
  Clock::time_point last_base_submit_begin_;
  // At most two accepted B packets can be in flight in AsyncWindow.
  std::array<BaseReadiness, 2> accepted_base_readiness_;
  Clock::time_point last_output_submit_begin_, last_output_submitted_;
  Clock::time_point last_output_scan_, last_base_scan_, last_scanned_base_arrival_;
  Clock::time_point last_output_budget_wait_;
  bool last_output_was_base_ = false;
  uint64_t last_scanned_base_sequence_ = 0;
  Clock::duration source_period_{};
  Clock::duration refresh_period_{};
  Clock::duration base_ready_delay_{};
  Clock::duration base_copy_gpu_cost_{}, base_display_cost_{};
  Clock::duration copy_cost_{}, submit_cost_{}, display_cost_{}, output_period_{};
  uint32_t last_output_ordinal_ = 0;
  OutputLimiter limiter_;
  WindowStatusDx12 counters_;
  VfgStatusDxgi status_;
  VfgOutputLimitDxgi output_limit_, published_output_limit_;
#if defined(NR_NEXUS_DEV_CONTROL)
  WindowResult preparation_ = WindowResult::DISABLED;
  uint32_t present_flags_ = 0;
#endif
  uint64_t generated_presents_ = 0;
};

inline D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES from,
                                        D3D12_RESOURCE_STATES to) noexcept {
  return {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore = from, .StateAfter = to}};
}

inline bool MatchesSurface(const D3D12_RESOURCE_DESC& description, const Surface& surface) noexcept {
  const auto family = fg_ui_composition::FormatFamily(surface.format);
  const bool format_matches = description.Format == surface.format
      || (family != DXGI_FORMAT_UNKNOWN && family == fg_ui_composition::FormatFamily(description.Format));
  return description.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && description.Width == surface.width
      && description.Height == surface.height && description.DepthOrArraySize == 1 && description.MipLevels == 1
      && description.SampleDesc.Count == 1 && format_matches;
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct PhaseWorkTiming {
  uint64_t submit_begin = 0, submit_end = 0, endpoint_enqueued = 0, endpoint_complete = 0, published = 0;
};
#endif

// Advance the effect once this phase's CUDA commands have completed. The
// comparison can then publish the earlier phase while the next Run submits.
class PhaseVerifier {
 public:
  struct Work {
    Worker& worker;
    Batch& batch;
    vfg::Generator& generator;
    vfg::PhaseSubmission submitted;
#if defined(NR_NEXUS_DEV_CONTROL)
    PhaseWorkTiming* timing = nullptr;
#endif
  };

  struct Result {
    vfg::Error error;
    bool certified_phase = false;
  };

  PhaseVerifier() : thread_([this](std::stop_token stop) { Run(stop); }) {}

  bool Enqueue(const Work& work) {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [&] { return !work_; });
    if (!result_.error.Ok() || work.batch.cancelled.load(std::memory_order_acquire)) return false;
    comparison_started_ = false;
    work_.emplace(work);
    wake_.notify_all();
    // A later SDK call can contend with the execution of an earlier phase.
    // The completion event gives the earlier phase priority on the effect's stream.
    wake_.wait(lock, [&] { return comparison_started_ || !work_; });
    return result_.error.Ok();
  }

  Result Finish() {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [&] { return !work_; });
    return std::exchange(result_, {});
  }

 private:
  Result Verify(const Work& work) {
    auto& batch = work.batch;
    auto& generator = work.generator;
    const auto& submitted = work.submitted;
    if (batch.cancelled.load(std::memory_order_acquire)) return {};
    const auto started = generator.BeginEndpointCheck(submitted);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) {
      work.timing->endpoint_enqueued = xefg_stage_timing::Qpc();
    }
#endif
    if (!started.Ok()) return {.error = started};
    {
      std::unique_lock lock(mutex_);
      comparison_started_ = true;
      wake_.notify_all();
    }
    const auto result = generator.FinishEndpointCheck(submitted);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) {
      work.timing->endpoint_complete = xefg_stage_timing::Qpc();
    }
#endif
    if (!result) return {.error = result.error};
    std::unique_lock publish(work.worker.mutex);
    if (batch.cancelled.load(std::memory_order_acquire)) return {.certified_phase = true};
    const auto phase = submitted.phase;
    const auto phase_started = batch.started_at[phase - 1].load(std::memory_order_acquire);
    if (phase_started != Clock::time_point{}) {
      MeasureDuration(Clock::now() - phase_started, &work.worker.phase_cost[phase - 1]);
    }
    if (!result.duplicate_endpoint) {
      const auto output = generator.OutputSlot(result.output_slot);
      batch.outputs[phase - 1] = {.buffer = output.resource, .footprint = output.footprint};
      batch.ready_values[phase - 1] = result.ready_value;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (work.timing != nullptr) {
        batch.ready_qpc[phase - 1] = xefg_stage_timing::Qpc();
      }
#endif
    }
    auto& phases = (result.duplicate_endpoint ? batch.duplicate_phases : batch.ready_phases);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) {
      work.timing->published = xefg_stage_timing::Qpc();
    }
#endif
    phases.fetch_or(1u << phase, std::memory_order_release);
    work.worker.wake.notify_all();
    SetEvent(work.worker.output_changed.get());
    return {.certified_phase = true};
  }

  void Run(std::stop_token stop) {
    SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG verification");
    std::unique_lock lock(mutex_);
    while (wake_.wait(lock, stop, [&] { return work_.has_value(); })) {
      const auto work = *work_;
      lock.unlock();
      const auto verified = Verify(work);
      lock.lock();
      result_.error = verified.error;
      result_.certified_phase |= verified.certified_phase;
      work_.reset();
      wake_.notify_all();
    }
  }

  std::shared_mutex mutex_;
  std::condition_variable_any wake_;
  std::optional<Work> work_;
  Result result_;
  bool comparison_started_ = false;
  std::jthread thread_;
};

inline void RunGeneratorWorker(Worker& worker) {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG");
  uint64_t revision = 0;
  std::array<std::shared_ptr<Batch>, vfg::OUTPUT_BANK_COUNT> banks;
  std::shared_ptr<Images> images;
  std::unique_ptr<vfg::Generator> generator;
  uint64_t registered_input = 0;
  PhaseVerifier verifier;
  const auto retire = [&] {
    if (generator == nullptr) return;
    {
      std::unique_lock lock(worker.mutex);
      worker.wake.wait(lock, [&] {
        return std::ranges::all_of(banks, [](const auto& batch) {
          return batch == nullptr || batch->output_closed.load(std::memory_order_acquire);
        });
      });
    }
    const auto wait_for_fence = [&](ID3D12Fence* fence, uint64_t value) {
      while (fence->GetCompletedValue() < value) {
        if (SUCCEEDED(fence->SetEventOnCompletion(value, nullptr)) || FAILED(worker.device->GetDeviceRemovedReason())) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    };
    const auto last_read = images->last_d3d_use.load(std::memory_order_acquire);
    if (worker.display_tail != nullptr) {
      while (worker.CompletedDisplayReads() < last_read && SUCCEEDED(worker.device->GetDeviceRemovedReason())) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    } else {
      wait_for_fence(worker.d3d_done.Get(), last_read);
    }
    wait_for_fence(worker.model_done.Get(), images->last_model_use.load(std::memory_order_acquire));
    wait_for_fence(images->input_ready.Get(), registered_input);
    registered_input = 0;
    generator.reset();
    images.reset();
    banks = {};
  };
  const auto available_bank = [&]() -> std::optional<uint32_t> {
    for (uint32_t index = 0; index < banks.size(); ++index) {
      const auto& previous = banks[index];
      if (previous == nullptr || (previous->inputs_retired.load(std::memory_order_acquire)
          && previous->output_closed.load(std::memory_order_acquire)
          && worker.CompletedDisplayReads() >= previous->last_display_read.load(std::memory_order_acquire))) {
        return index;
      }
    }
    return std::nullopt;
  };
  for (;;) {
    std::unique_lock lock(worker.mutex);
    std::optional<uint32_t> bank;
    while (!worker.stopping && worker.request.revision == revision) {
      while (!worker.jobs.empty() && worker.jobs.front()->cancelled.load(std::memory_order_acquire)) {
        worker.jobs.front()->Finish(true);
        worker.jobs.pop_front();
      }
      if (generator == nullptr || worker.availability != VfgAvailability::READY || worker.jobs.empty()) {
        worker.wake.wait(lock);
      } else if ((bank = available_bank()).has_value()) {
        break;
      } else {
        // A physical read fence can retire between display notifications.
        worker.wake.wait_for(lock, std::chrono::milliseconds(1));
      }
    }
    if (worker.stopping) {
      lock.unlock();
      retire();
      return;
    }
    if (worker.request.revision != revision) {
      const auto request = worker.request;
      revision = request.revision;
      worker.retrying_evaluation = false;
      worker.active_batch.reset();
      lock.unlock();
      retire();
      if (!request.enabled) continue;
      // Allocate the D3D view holder first: the generator and its descriptors
      // remain owned by this thread even if a model reload invalidates the view.
      images = std::make_shared<Images>();
      vfg::Error error;
      generator = vfg::Generator::Create({.device = worker.device.Get(), .width = request.surface.width,
          .height = request.surface.height, .format = request.surface.GeneratorFormat(),
          .model = request.model, .sdk_root = worker.sdk_directory}, &error);
      auto availability = VfgAvailability::MODEL_LOAD_FAILED;
      if (generator != nullptr && request.surface.IsScRgb()) {
        const auto initialized = images->sc_rgb.emplace().Initialize(worker.device.Get(), request.surface.width, request.surface.height);
        if (FAILED(initialized)) {
          availability = VfgAvailability::EVALUATION_FAILED;
          error = {vfg::Status::D3D12_FAILED, "scRGB codec initialization", initialized};
          generator.reset();
        }
      }
      if (generator != nullptr) {
        for (uint32_t slot = 0; slot < images->inputs.size(); ++slot) {
          const auto input = generator->InputSlot(slot);
          images->inputs[slot] = {.buffer = input.resource, .footprint = input.footprint};
        }
        images->input_ready = generator->InputFence();
        images->image_ready = generator->OutputFence();
        images->compositor_ready = images->compositor.Initialize(worker.device.Get(), request.surface.format).result
            == fg_ui_composition::Result::READY;
        availability = VfgAvailability::READY;
      } else if (error.status == vfg::Status::SDK_NOT_INSTALLED || error.status == vfg::Status::SDK_VERSION_MISMATCH
                 || error.status == vfg::Status::SDK_LOAD_FAILED || error.status == vfg::Status::ABI_UNAVAILABLE) {
        availability = VfgAvailability::MISSING_RUNTIME;
      } else if (error.status == vfg::Status::DEVICE_UNSUPPORTED || error.status == vfg::Status::DEVICE_REMOVED) {
        availability = VfgAvailability::UNSUPPORTED_DEVICE;
      }
      lock.lock();
      if (!worker.stopping && worker.request.revision == revision) {
        worker.availability = availability;
        worker.runtime_result = static_cast<int32_t>(error.native_code);
        if (generator != nullptr) worker.images = images;
      }
      continue;
    }
    auto handled_batch = std::move(worker.jobs.front());
    worker.jobs.pop_front();
    worker.active_batch = handled_batch;
    banks[*bank] = handled_batch;
    auto& batch = *handled_batch;
    lock.unlock();
    vfg::Error error;
    bool can_retry_evaluation = false;
    bool certified_phase = false;
    bool inputs_retired = true;
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool tracing = xefg_stage_timing::Enabled();
    const auto* run_trace = (tracing ? &batch.run_trace : nullptr);
    const auto stamp = [&] { return (tracing ? xefg_stage_timing::Qpc() : 0); };
    const auto worker_begin = stamp();
    uint64_t bound_at = 0;
    std::array<PhaseWorkTiming, vfg::MAX_OUTPUT_SLOTS> phase_work{};
    const auto observe_input = [&] {
      if (!tracing || batch.input_ready_qpc.load(std::memory_order_relaxed) != 0) return;
      const auto completed = images->input_ready->GetCompletedValue();
      if (completed >= batch.input_value && completed != UINT64_MAX) {
        batch.input_ready_qpc.store(xefg_stage_timing::Qpc(), std::memory_order_release);
      }
    };
#else
    constexpr const vfg::RunTraceContext* run_trace = nullptr;
#endif
    const auto input_status = worker.WaitForInput(images->input_ready.Get(), batch, &registered_input);
    if (FAILED(input_status)) {
      error = {input_status == DXGI_ERROR_DEVICE_REMOVED ? vfg::Status::DEVICE_REMOVED : vfg::Status::D3D12_FAILED,
               "Wait for VFG input", input_status};
    }
    if (input_status == S_OK) batch.observed_input_ready.store(Clock::now(), std::memory_order_release);
    if (input_status == S_OK && !batch.cancelled.load(std::memory_order_acquire)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      observe_input();
#endif
      error = generator->BindPair(batch.previous, batch.current, batch.input_value, batch.multiplier);
#if defined(NR_NEXUS_DEV_CONTROL)
      bound_at = stamp();
#endif
      if (error.Ok() && !batch.cancelled.load(std::memory_order_acquire)) {
        for (auto phase = batch.FirstPhase(); phase < batch.EndPhase(); ++phase) {
          if (batch.cancelled.load(std::memory_order_acquire)) break;
#if defined(NR_NEXUS_DEV_CONTROL)
          auto& work = phase_work[phase - 1];
          work.submit_begin = stamp();
#endif
          const auto started = Clock::now();
          batch.started_at[phase - 1].store(started, std::memory_order_release);
          if (phase == batch.FirstPhase()) SetEvent(worker.output_changed.get());
          const auto submitted = generator->SubmitPhase(phase, *bank * vfg::MAX_OUTPUT_SLOTS + phase - 1, run_trace);
#if defined(NR_NEXUS_DEV_CONTROL)
          work.submit_end = stamp();
          if (submitted && tracing) {
            batch.submitted_phases.fetch_or(1u << phase, std::memory_order_release);
          }
#endif
          if (submitted && phase == batch.FirstPhase()) {
            const auto elapsed = Clock::now() - started;
            std::unique_lock cost_lock(worker.mutex);
            // A cancelled turn can still measure the SDK submission. Only
            // the verifier learns the full cost of a readable phase.
            MeasureDuration(elapsed, &worker.first_submission_cost);
          }
          error = submitted.error;
          if (!submitted) break;
          PhaseVerifier::Work check{
              .worker = worker, .batch = batch, .generator = *generator, .submitted = submitted,
          };
#if defined(NR_NEXUS_DEV_CONTROL)
          check.timing = (tracing ? &work : nullptr);
#endif
          if (!verifier.Enqueue(check)) break;
        }
      }
      const auto verification = verifier.Finish();
      certified_phase = verification.certified_phase;
      const auto ended = generator->EndPair(&can_retry_evaluation, verification.error);
      inputs_retired = ended.Ok();
      if (!ended.Ok()) {
        error = ended;
      } else if (!verification.error.Ok()) {
        error = verification.error;
        can_retry_evaluation = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto retired_at = stamp();
#endif
    lock.lock();
    if (revision == worker.request.revision) worker.RecordPairResult(batch.generation, error, can_retry_evaluation, certified_phase);
    if (revision == worker.request.revision && (worker.availability != VfgAvailability::READY
        || batch.generation == worker.output_allocation_failed_generation)) {
      worker.CancelQueued();
    }
    // An uncertain CUDA retirement makes this instance ineligible for any
    // later pair. Its mappings stay with the worker until real teardown.
    batch.Finish(inputs_retired);
    worker.wake.notify_all();
    SetEvent(worker.output_changed.get());
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) {
      lock.unlock();
      const auto fence = reinterpret_cast<uintptr_t>(images->input_ready.Get());
      for (auto phase = batch.FirstPhase(); phase < batch.EndPhase(); ++phase) {
        const auto& work = phase_work[phase - 1];
        if (phase != batch.FirstPhase() && work.submit_begin == 0) break;
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgDx12Work", TraceLoggingLevel(5),
            TraceLoggingUInt64(batch.generation, "WindowGeneration"), TraceLoggingUInt64(fence, "InputFence"),
            TraceLoggingUInt64(batch.input_value, "InputFenceValue"), TraceLoggingUInt32(phase, "Phase"),
            TraceLoggingUInt64(worker_begin, "WorkerBeginQpc"), TraceLoggingUInt64(bound_at, "BoundAtQpc"),
            TraceLoggingUInt64(work.submit_begin, "SubmitBeginQpc"), TraceLoggingUInt64(work.submit_end, "SubmitEndQpc"),
            TraceLoggingUInt64(work.endpoint_enqueued, "EndpointEnqueuedQpc"),
            TraceLoggingUInt64(work.endpoint_complete, "EndpointCompleteQpc"),
            TraceLoggingUInt64(work.published, "PhasePublishedQpc"), TraceLoggingUInt64(retired_at, "RetiredAtQpc"));
      }
    }
#endif
  }
}

inline HRESULT RecordingPool::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue,
                                         ID3D12Fence* display_tail) noexcept {
  queue_ = queue;
  display_tail_ = display_tail;
  auto result = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
  if (FAILED(result)) return result;
  const auto initialize = [&](Recording& recording) {
    auto created = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&recording.allocator));
    if (FAILED(created)) return created;
    created = device->CreateCommandList(queue->GetDesc().NodeMask, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                        recording.allocator.Get(), nullptr, IID_PPV_ARGS(&recording.commands));
    if (FAILED(created)) return created;
    MarkCameraNeutralCommandsDx12(recording.commands.Get());
    return recording.commands->Close();
  };
  for (auto& recording : recordings_) {
    result = initialize(recording);
    if (FAILED(result)) return result;
  }
  if (display_tail_ != nullptr) {
    for (auto& recording : recovery_recordings_) {
      recording.recovery = true;
      result = initialize(recording);
      if (FAILED(result)) return result;
    }
  }
  return S_OK;
}

inline HRESULT Window::Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE space,
                                  const wchar_t* sdk_directory, void (*run_worker)(Worker&),
                                   ID3D12CommandQueue* input_queue, ID3D12Fence* display_tail) {
  if (queue == nullptr || chain == nullptr || settings_ == nullptr) return E_INVALIDARG;
  auto worker = std::make_shared<Worker>();
  worker->input_arrived.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->input_arrived == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  worker->input_cancelled.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->input_cancelled == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  worker->output_changed.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->output_changed == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  auto result = queue->GetDevice(IID_PPV_ARGS(&worker->device));
  if (FAILED(result)) return result;
  result = display_recordings_.Initialize(worker->device.Get(), queue, display_tail);
  if (FAILED(result)) return result;
  worker->d3d_done = display_recordings_.Fence();
  // Both fences use the same sequence of commands on this physical queue.
  worker->display_tail = display_tail;
  input_queue_ = (input_queue != nullptr ? input_queue : queue);
  result = model_recordings_.Initialize(worker->device.Get(), input_queue_.Get());
  if (FAILED(result)) return result;
  worker->model_done = model_recordings_.Fence();
  if (sdk_directory != nullptr) worker->sdk_directory = sdk_directory;
  chain_ = chain;
  queue_ = queue;
  timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_MODIFY_STATE | SYNCHRONIZE));
  worker_ = worker;
  if (EndResize(space) != WindowResult::READY) return E_FAIL;
  // The caller pins this module before publication. A stalled CUDA stream
  // can retain its private operands after the game has released the HWND.
  std::thread([worker = std::move(worker), run_worker] {
    try {
      if (run_worker != nullptr) {
        run_worker(*worker);
      } else {
        RunGeneratorWorker(*worker);
      }
    } catch (...) {
      std::unique_lock lock(worker->mutex);
      worker->availability = VfgAvailability::MODEL_LOAD_FAILED;
      worker->runtime_result = E_FAIL;
      worker->wake.notify_all();
    }
  }).detach();
  return S_OK;
}

inline Window::~Window() {
  if (worker_ == nullptr) return;
  // Invalidate generation even if the subsequent D3D tail signal fails.
  // SubmitRecording reserves its read lease before executing the work.
  worker_->Stop();
  BeginResize();
  if (FAILED(static_cast<HRESULT>(counters_.sdk_return_code)) && SUCCEEDED(worker_->device->GetDeviceRemovedReason())) {
    display_recordings_.AbandonInFlight();
    model_recordings_.AbandonInFlight();
  }
}

inline void RecordingPool::AbandonInFlight() noexcept {
  // A failed queue tail cannot make a submitted D3D list safe to destroy.
  const auto abandon = [](Recording& recording) {
    recording.allocator.Detach();
    recording.commands.Detach();
    recording.source.Detach();
    recording.destination.Detach();
    recording.gui_source.Detach();
    recording.gui_destination.Detach();
    recording.gui_binding.layer.Detach();
    recording.gui_binding.shader_views.Detach();
    recording.gui_binding.render_targets.Detach();
    recording.gui_binding.destination.Detach();
    recording.gui_binding.pipeline.Detach();
    recording.gui_binding.root.Detach();
    if (recording.color_binding.recorded) {
      recording.color_binding.AbandonInFlight();
    }
  };
  for (auto& recording : recordings_) abandon(recording);
  for (auto& recording : recovery_recordings_) abandon(recording);
}

inline Recording* RecordingPool::Start(bool nonblocking, HRESULT* result, bool async_base) noexcept {
  // After a failed display seal, only B may attempt recovery. Model copies
  // and the direct (non-async) presenter keep their ordinary receipt contract.
  if (display_tail_ != nullptr && FAILED(seal_error_) && !async_base) {
    *result = seal_error_;
    return nullptr;
  }
  *result = Seal();
  const bool recovery = FAILED(*result) && async_base && display_tail_ != nullptr;
  if (FAILED(*result) && !recovery) return nullptr;
  const auto retirement_value = [](const Recording& recording) {
    return recording.submitted && recording.completion == nullptr ? UINT64_MAX : recording.value;
  };
  auto* slot = recovery ? std::addressof(*std::ranges::min_element(recovery_recordings_, {}, retirement_value))
                        : std::addressof(*std::ranges::min_element(recordings_, {}, retirement_value));
  if (retirement_value(*slot) == UINT64_MAX) return nullptr;
  auto* fence = (slot->completion != nullptr ? slot->completion : fence_.Get());
  auto completed = fence->GetCompletedValue();
  if (completed == UINT64_MAX) {
    *result = DXGI_ERROR_DEVICE_REMOVED;
    return nullptr;
  }
  if (slot->value > completed) {
    if (nonblocking) {
      *result = DXGI_ERROR_WAS_STILL_DRAWING;
      return nullptr;
    }
    *result = fence->SetEventOnCompletion(slot->value, nullptr);
    if (FAILED(*result)) return nullptr;
    completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
      *result = DXGI_ERROR_DEVICE_REMOVED;
      return nullptr;
    }
  }
  slot->RetireViews();
  *result = slot->allocator->Reset();
  if (FAILED(*result)) return nullptr;
  *result = slot->commands->Reset(slot->allocator.Get(), nullptr);
  return (SUCCEEDED(*result) ? slot : nullptr);
}

inline HRESULT RecordingPool::Seal() noexcept {
  if (unsealed_ == nullptr && SUCCEEDED(seal_error_)) return S_OK;
  seal_error_ = queue_->Signal(fence_.Get(), value_);
  if (SUCCEEDED(seal_error_) && unsealed_ != nullptr) {
    unsealed_->CommitSubmitted(fence_.Get(), value_);
    unsealed_ = nullptr;
  }
  return seal_error_;
}

inline HRESULT RecordingPool::Submit(Recording* recording, Clock::time_point deadline) noexcept {
  const auto close = recording->commands->Close();
  const bool expired = deadline != Clock::time_point{} && Clock::now() >= deadline;
  if (FAILED(close) || expired) {
    recording->gui_binding.DiscardRecording();
    recording->color_binding.DiscardRecording();
    return (FAILED(close) ? close : S_FALSE);
  }
  // Reserve the lease before Execute. A later signal on either fence must
  // come from this queue after the read it proves.
  recording->value = ++value_;
  for (auto* lease : {recording->last_use, recording->last_image_read}) {
    if (lease != nullptr) {
      lease->store(recording->value, std::memory_order_release);
    }
  }
  ID3D12CommandList* commands = recording->commands.Get();
  queue_->ExecuteCommandLists(1, &commands);
  recording->submitted = true;
  if (recording->recovery) return S_OK;
  unsealed_ = recording;
  return Seal();
}

inline void RecordingPool::CommitDisplayTail(uint64_t value) noexcept {
  if (unsealed_ != nullptr) {
    unsealed_->CommitSubmitted(display_tail_.Get(), value);
    unsealed_ = nullptr;
  }
  for (auto& recording : recovery_recordings_) {
    if (recording.submitted && recording.completion == nullptr) {
      recording.CommitSubmitted(display_tail_.Get(), value);
    }
  }
}

inline HRESULT RecordingPool::SignalDisplayTail(uint64_t* value) noexcept {
  *value = ++value_;
  const auto result = queue_->Signal(display_tail_.Get(), *value);
  if (SUCCEEDED(result)) CommitDisplayTail(*value);
  return result;
}

inline HRESULT RecordingPool::Drain() noexcept {
  HRESULT result = S_OK;
  if (display_tail_ != nullptr) {
    const auto completed = display_tail_->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    if (completed >= value_) {
      CommitDisplayTail(value_);
    } else {
      uint64_t value = 0;
      result = SignalDisplayTail(&value);
      if (SUCCEEDED(result)) result = display_tail_->SetEventOnCompletion(value, nullptr);
    }
  } else {
    result = Seal();
    if (SUCCEEDED(result) && fence_->GetCompletedValue() < value_) {
      result = fence_->SetEventOnCompletion(value_, nullptr);
    }
  }
  if (FAILED(result)) return result;
  for (auto& recording : recordings_) {
    recording.RetireViews();
  }
  for (auto& recording : recovery_recordings_) recording.RetireViews();
  return S_OK;
}

inline void RecordingPool::RetireCompleted() noexcept {
  if (fence_ == nullptr) return;
  const auto completed = fence_->GetCompletedValue();
  for (auto& recording : recordings_) {
    if (&recording != unsealed_ && recording.value <= completed) {
      recording.RetireViews();
    }
  }
}

inline HRESULT Window::CopyToBackbuffer(ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                                        const SharedImage* image, ID3D12Resource* ui, bool nonblocking,
                                        uint32_t* destination_index, uint64_t* last_read,
                                        Clock::time_point deadline) noexcept {
  *destination_index = chain_->GetCurrentBackBufferIndex();
  ComPtr<ID3D12Resource> backbuffer;
  auto result = chain_->GetBuffer(*destination_index, IID_PPV_ARGS(&backbuffer));
  if (FAILED(result)) return result;
  if (texture != nullptr && !MatchesSurface(texture->GetDesc(), surface_)) return E_INVALIDARG;
  const bool async_base = image == nullptr && pending_->async_intake;
  auto* recording = display_recordings_.Start(nonblocking, &result, async_base);
  if (recording == nullptr) return result;
  recording->destination = std::move(backbuffer);
  if (image != nullptr) {
    recording->images = pending_->images;
    recording->batch = pending_->batch;
    recording->last_use = &recording->images->last_d3d_use;
    recording->last_image_read = &recording->batch->last_display_read;
    recording->source = image->buffer;
  } else {
    recording->source = texture;
  }
  if (image != nullptr && recording->images->sc_rgb.has_value()) {
    const auto unpacked = recording->images->sc_rgb->RecordUnpack(recording->commands.Get(), recording->destination.Get(),
        D3D12_RESOURCE_STATE_PRESENT, image->buffer.Get(), image->footprint, &recording->color_binding);
    if (FAILED(unpacked)) {
      recording->commands->Close();
      return unpacked;
    }
  } else {
    const auto source_state = (image != nullptr ? D3D12_RESOURCE_STATE_COMMON : state);
    const bool shared_read = source_state == D3D12_RESOURCE_STATE_COMMON
        && (recording->source->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0;
    const std::array before{
        Transition(recording->destination.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST),
        Transition(recording->source.Get(), source_state, D3D12_RESOURCE_STATE_COPY_SOURCE)};
    // Immutable intake snapshots can be read on both queues. The COPY_SOURCE
    // access promotes from COMMON without an exclusive state transition.
    const auto barriers = (shared_read ? 1u : static_cast<UINT>(before.size()));
    recording->commands->ResourceBarrier(barriers, before.data());
    if (image != nullptr) {
      const D3D12_TEXTURE_COPY_LOCATION source{
          .pResource = image->buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = image->footprint};
      const D3D12_TEXTURE_COPY_LOCATION destination{
          .pResource = recording->destination.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      recording->commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    } else {
      recording->commands->CopyResource(recording->destination.Get(), recording->source.Get());
    }
    const std::array after{
        Transition(recording->destination.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
        Transition(recording->source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, source_state)};
    recording->commands->ResourceBarrier(barriers, after.data());
  }
  if (ui != nullptr) {
    auto& compositor = pending_->images->compositor;
    const auto descriptors = compositor.PrepareOwnedFfxDescriptors(&recording->gui_binding, ui);
    const auto composition = (descriptors.result != fg_ui_composition::Result::READY ? descriptors
        : compositor.RecordGeneratedForOwnedFfx({
        .commands = recording->commands.Get(), .destination = recording->destination.Get(),
        .layer = ui, .layer_state = D3D12_RESOURCE_STATE_COMMON, .layer_view_format = ui->GetDesc().Format,
        .destination_rect = {.width = surface_.width, .height = surface_.height}},
        worker_->device.Get(), &recording->gui_binding));
    if (composition.result != fg_ui_composition::Result::RECORDED) {
      recording->commands->Close();
      recording->gui_binding.DiscardRecording();
      recording->color_binding.DiscardRecording();
      return E_FAIL;
    }
  }
  result = display_recordings_.Submit(recording, deadline);
  // ExecuteCommandLists can succeed before its fence signal fails. Retain
  // that read and invalidate any previous copy of the physical buffer then too.
  if (recording->submitted) {
    pending_->copied_to.reset();
    pending_->generated_copy.reset();
    // The copy and the ensuing physical Present are ordered on the same
    // queue. The async owner publishes their independent tail after Present.
    if (async_base && FAILED(result)) return S_OK;
  }
  if (result == S_OK && recording->completion == display_recordings_.Fence()) {
    *last_read = recording->value;
  }
  return result;
}

inline void Window::ResetHistory() noexcept {
  if (pending_.has_value()) {
    CloseInterpolation(*pending_, InterpolationEnd::NO_SLOT);
  }
  history_.reset();
  last_base_submit_begin_ = {};
  last_base_scan_ = {};
  last_scanned_base_arrival_ = {};
  last_scanned_base_sequence_ = 0;
  source_period_ = {};
  accepted_base_readiness_ = {};
  base_ready_delay_ = {};
  base_copy_gpu_cost_ = {};
  base_display_cost_ = {};
  display_cost_ = {};
  generated_presents_ = 0;
  ++generation_;
  ++counters_.reset_dispatches;
}

inline void Window::ApplySettings(Settings settings) noexcept {
  if (current_settings_.enabled != settings.enabled || current_settings_.model != settings.model
      || current_settings_.multiplier != settings.multiplier) {
    ResetHistory();
  }
  if (pending_ && current_settings_.output_fps != settings.output_fps) pending_->schedule.reset();
  current_settings_ = settings;
}

inline void Window::ApplyModelSettings(Settings settings) noexcept {
  settings.output_fps = 0;
  const bool changed = model_settings_ != settings;
  const bool admit = settings.enabled && surface_.SupportsInterpolation();
  std::unique_lock lock(worker_->mutex);
  if (changed) {
    worker_->CancelBatches();
    model_history_.reset();
    ++model_generation_;
    model_settings_ = settings;
  }
  if (worker_->request.enabled != admit || (admit && (worker_->request.surface != surface_
      || worker_->request.model != settings.model))) {
    worker_->CancelBatches();
    model_history_.reset();
    worker_->request = {.revision = worker_->request.revision + 1, .surface = surface_,
                        .model = settings.model, .enabled = admit};
    worker_->availability = (admit ? VfgAvailability::WARMING : VfgAvailability::DISABLED);
    worker_->runtime_result = 0;
    worker_->phase_cost = {};
    worker_->first_submission_cost = {};
    worker_->images.reset();
  }
  if (changed || worker_->availability == VfgAvailability::WARMING) {
    worker_->wake.notify_all();
  }
}

inline void Window::PublishStatus() noexcept {
  auto status = status_;
  status.generation = generation_;
  status.multiplier = current_settings_.multiplier;
  status.model = current_settings_.model;
  status.generated_presents = generated_presents_;
#if defined(NR_NEXUS_DEV_CONTROL)
  status.present_flags = present_flags_;
  status.preparation = preparation_;
  status.prepared_sources = counters_.prepared_sources;
  status.scheduled_pairs = counters_.generated_dispatches;
#endif
  {
    std::shared_lock lock(worker_->mutex);
    status.availability = worker_->availability;
    status.runtime_result = worker_->runtime_result;
    if (status.availability == VfgAvailability::READY && presented_model_generation_ != 0
        && worker_->output_allocation_failed_generation == presented_model_generation_) {
      status.availability = VfgAvailability::EVALUATION_FAILED;
      status.runtime_result = worker_->output_allocation_result;
    }
  }
  if (current_settings_.enabled && !surface_.SupportsInterpolation()) {
    status.availability = VfgAvailability::UNSUPPORTED_COLOR;
  }
  if (status_ != status) {
    if (SUCCEEDED(chain_->SetPrivateData(NVIDIA_VFG_STATUS_DXGI, sizeof(status), &status))) {
      status_ = status;
    }
  }
  if (output_limit_ != published_output_limit_
      && SUCCEEDED(chain_->SetPrivateData(NVIDIA_VFG_OUTPUT_LIMIT_DXGI, sizeof(output_limit_), &output_limit_))) {
    published_output_limit_ = output_limit_;
  }
}

inline void Window::WaitForTarget(Clock::time_point target, const Backpressure* backpressure) noexcept {
  const auto remaining = target - Clock::now();
  if (remaining <= Clock::duration::zero()) return;
  const auto changed = worker_->output_changed.get();
  if (backpressure != nullptr) {
    const auto* next = backpressure->queued_base.load(std::memory_order_acquire);
    if (next != nullptr && next->value != armed_snapshot_
        && SUCCEEDED(backpressure->snapshots->SetEventOnCompletion(next->value, changed))) {
      armed_snapshot_ = next->value;
    }
  }
  const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
  LARGE_INTEGER due{};
  due.QuadPart = -std::max(int64_t{1}, nanoseconds / 100);
  if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) {
    const HANDLE events[]{changed, timer_.get()};
    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_FAILED) return;
  }
  const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
  WaitForSingleObject(changed, static_cast<DWORD>(std::min<int64_t>(milliseconds, INFINITE - 1)));
}

inline Window::OutputWait Window::WaitForOutput(Clock::time_point target, bool nonblocking,
                                                const Backpressure* backpressure) noexcept {
  const auto now = Clock::now();
  if (backpressure != nullptr && backpressure->Cancelled()) return OutputWait::DUE;
  const auto budget = limiter_.Earliest(now);
  const auto when = std::max(target, budget);
  if (when <= now) return OutputWait::DUE;
  if (nonblocking) return OutputWait::BUSY;
  if (budget > now && budget >= target && last_output_budget_wait_ != budget) {
    last_output_budget_wait_ = budget;
    ++output_limit_.software_waits;
  }
  WaitForTarget(when, backpressure);
  return OutputWait::REPLAN;
}

inline Clock::time_point Window::PhysicalScanTime(
    uint32_t ordinal, Clock::time_point submit_begin) const noexcept {
  DXGI_FRAME_STATISTICS stats{};
  if (ordinal == 0 || chain_->GetFrameStatistics(&stats) != S_OK
      || !MatchesPresentRefresh(ordinal, stats.PresentCount, stats.PresentRefreshCount, stats.SyncRefreshCount)
      || stats.SyncQPCTime.QuadPart <= 0) return {};
  LARGE_INTEGER qpc{}, frequency{};
  if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 || !QueryPerformanceCounter(&qpc)
      || qpc.QuadPart < stats.SyncQPCTime.QuadPart) return {};
  const auto sampled = Clock::now();
  const auto elapsed = std::chrono::duration<double>(
      static_cast<double>(qpc.QuadPart - stats.SyncQPCTime.QuadPart) / static_cast<double>(frequency.QuadPart));
  const auto scanned = sampled - std::chrono::duration_cast<Clock::duration>(elapsed);
  if (!InPhysicalPresentInterval(scanned, submit_begin, sampled)) return {};
  return scanned;
}

inline void Window::ObserveBaseReadiness(BaseReadiness* base, Clock::time_point now) noexcept {
  if (base->Pending()) {
    base->completed = base->fence->GetCompletedValue();
    if (base->completed == UINT64_MAX) return;
    if (base->Pending()) {
      base->last_pending = now;
    } else {
      base->observed_ready = now;
      if (base->last_pending != Clock::time_point{}) {
        const auto estimated_completion = base->last_pending + (now - base->last_pending) / 2;
        MeasureDuration(estimated_completion - base->arrival, &base_ready_delay_);
      }
    }
  }
  if (base->display_copy == 0 || base->display_ready != Clock::time_point{}) return;
  const auto completed_copy = worker_->d3d_done->GetCompletedValue();
  if (completed_copy == UINT64_MAX) return;
  if (completed_copy < base->display_copy) {
    base->display_pending = now;
    return;
  }
  base->display_ready = now;
  if (base->display_pending != Clock::time_point{}) {
    const auto estimate = base->display_pending + (now - base->display_pending) / 2;
    // Measure the output queue after the source is readable. Using its
    // observed completion is conservative when the source and copy finished
    // between the same two probes.
    const auto copy_start = std::max(base->display_submitted, base->observed_ready);
    MeasureDuration(estimate - copy_start, &base_copy_gpu_cost_);
  }
}

inline std::optional<GamePacing::Accepted> Window::ObserveOutput() noexcept {
  if (last_output_submitted_ == Clock::time_point{}) return std::nullopt;
  const auto now = Clock::now();
  for (auto& base : accepted_base_readiness_) {
    ObserveBaseReadiness(&base, now);
  }
  const auto* base = (last_output_was_base_ && history_
      ? &accepted_base_readiness_[history_->sequence % accepted_base_readiness_.size()] : nullptr);
  const auto producer_pending_at_present = (base != nullptr && base->pending_at_present);
  if (last_output_scan_ == Clock::time_point{}) {
    last_output_scan_ = PhysicalScanTime(last_output_ordinal_, last_output_submit_begin_);
    if (last_output_scan_ != Clock::time_point{}) {
      if (!last_output_was_base_) {
        MeasureDuration(last_output_scan_ - last_output_submitted_, &display_cost_);
      } else if (base != nullptr && base->display_ready != Clock::time_point{}) {
        MeasureDuration(last_output_scan_ - std::max(base->display_ready, last_output_submitted_), &base_display_cost_);
      }
      if (last_output_was_base_ && history_) {
        last_base_scan_ = last_output_scan_;
        last_scanned_base_arrival_ = history_->arrival;
        last_scanned_base_sequence_ = history_->sequence;
      }
    }
  }
  auto estimated_display = last_output_submitted_ + (last_output_was_base_ ? base_display_cost_ : display_cost_);
  if (producer_pending_at_present) {
    const auto readable = (base->Pending() ? std::max(now, base->arrival + base_ready_delay_) : base->observed_ready);
    estimated_display = std::max(estimated_display, readable + base_copy_gpu_cost_ + base_display_cost_);
  } else if (base != nullptr && base->display_copy != 0) {
    const auto copy_ready = (base->display_ready == Clock::time_point{}
        ? std::max(now, base->display_submitted + base_copy_gpu_cost_) : base->display_ready);
    estimated_display = std::max(estimated_display, copy_ready + base_display_cost_);
  }
  return GamePacing::Accepted{.accepted_at = last_output_submitted_,
      .display_at = (last_output_scan_ != Clock::time_point{} ? last_output_scan_ : estimated_display)};
}

inline GamePacing::Image Window::DescribeBase(Pending& pending, Clock::time_point now) noexcept {
  auto& base = pending.base_readiness;
  ObserveBaseReadiness(&base, now);
  const auto gpu_copy_tail = (base.display_ready == Clock::time_point{} ? base_copy_gpu_cost_ : Clock::duration{});
  GamePacing::Image image{.readable_at = now, .budget_at = limiter_.Earliest(now),
      .copy_cost = (pending.copied_to ? Clock::duration{} : copy_cost_),
      .submit_cost = submit_cost_, .display_cost = gpu_copy_tail + base_display_cost_};
  if (base.completed == UINT64_MAX) {
    image.readable_at.reset();
  } else if (base.Pending()) {
    const auto delay = (base_ready_delay_ > Clock::duration{} ? base_ready_delay_ : std::max(source_period_, refresh_period_));
    image.base_producer_at = base.arrival + delay;
    image.readable_at = std::max(now, *image.base_producer_at);
  } else if (base.fence != nullptr) {
    image.base_producer_at = (base.last_pending == Clock::time_point{} ? base.arrival : base.observed_ready);
  }
  return image;
}

inline Window::PreparedModel Window::PrepareModel(
    const WindowFrameDx12& frame, std::shared_ptr<const SourceTextures> textures,
    const std::atomic_bool* cancelled) {
  std::scoped_lock admission(model_mutex_);
  if (cancelled != nullptr && cancelled->load(std::memory_order_acquire)) return {};
  const auto settings = settings_();
  ApplyModelSettings(settings);
  PreparedModel prepared{.generation = model_generation_};
  if (!settings.enabled || !frame.enabled) {
    model_history_.reset();
    return prepared;
  }
  if (!surface_.SupportsInterpolation() || settings.multiplier < vfg::MIN_MULTIPLIER
      || settings.multiplier > vfg::MAX_MULTIPLIER || textures == nullptr || textures->complete_base == nullptr
      || frame.source_epoch == 0 || frame.source_sequence == 0 || frame.color_version == 0
      || frame.color_space != surface_.space
      || textures->producer == nullptr || textures->full_value == 0
      || !MatchesSurface(textures->complete_base->GetDesc(), surface_)) {
    model_history_.reset();
    prepared.result = WindowResult::INVALID_INPUT;
    return prepared;
  }

  const auto media_due = (frame.media.identified && !frame.media.observed_timing ? frame.media.base_due_qpc : 0);
  auto previous = std::move(model_history_);
  if (frame.discontinuity || (previous && (previous->source.epoch != frame.source_epoch
      || previous->source.sequence + 1 != frame.source_sequence || previous->source.color_version >= frame.color_version
      || previous->nr_edited != frame.nr_edited || previous->identified_media != frame.media.identified))) {
    previous.reset();
    ++model_generation_;
    prepared.generation = model_generation_;
  }
  auto& current = model_history_.emplace(ModelSource{
      .source = {.epoch = frame.source_epoch, .sequence = frame.source_sequence, .color_version = frame.color_version,
                 .media_due_qpc = media_due, .media_clock = frame.media.clock},
      .textures = std::move(textures), .scene_state = frame.color_state, .nr_edited = frame.nr_edited,
      .identified_media = frame.media.identified, .premultiplied_ui = frame.premultiplied_ui,
  });
  std::shared_ptr<Images> images;
  uint32_t borrowed_inputs = 0;
  {
    std::shared_lock lock(worker_->mutex);
    if (worker_->availability != VfgAvailability::READY || worker_->images == nullptr
        || worker_->output_allocation_failed_generation == model_generation_) {
      prepared.result = (worker_->availability == VfgAvailability::WARMING ? WindowResult::WARMING : WindowResult::FAILED);
      return prepared;
    }
    images = worker_->images;
    for (uint32_t index = 0; index < images->inputs.size(); ++index) {
      if ((worker_->active_batch != nullptr && worker_->active_batch->HoldsInput(index))
          || std::ranges::any_of(worker_->jobs, [index](const auto& job) { return job->HoldsInput(index); })) {
        borrowed_inputs |= 1u << index;
      }
    }
  }

  const auto has_scene = [&](const ModelSource& source) {
    return source.textures->clean != nullptr && source.textures->clean_value != 0
        && MatchesSurface(source.textures->clean->GetDesc(), surface_);
  };
  const auto valid_layer = [&](ID3D12Resource* layer) {
    if (layer == nullptr || !images->compositor_ready) return false;
    const auto desc = layer->GetDesc();
    return desc.Width == surface_.width && desc.Height == surface_.height
        && desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.MipLevels == 1
        && desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1;
  };
  std::optional<MediaMidpoint> media;
  if (previous && frame.media.identified && settings.multiplier % 2 == 0 && !frame.do_not_wait
      && frame.media.interpolation_ui_known && previous->source.media_clock == frame.media.clock
      && has_scene(current) && has_scene(*previous)
      && (current.textures->media_ui == nullptr || valid_layer(current.textures->media_ui.Get()))) {
    media = ResolveMediaMidpoint(previous->source.media_due_qpc, media_due, current.textures->media_ui != nullptr);
  }
  if (frame.media.identified && !media) {
    prepared.result = WindowResult::MEDIA_BASE_ONLY;
    return prepared;
  }
  const bool ordinary_layer = !frame.media.identified && current.premultiplied_ui && has_scene(current)
      && valid_layer(current.textures->ui.Get()) && (!previous || (previous->premultiplied_ui && has_scene(*previous)
          && valid_layer(previous->textures->ui.Get())));
  const bool clean = ordinary_layer || media.has_value();
  prepared.layered = clean;

  std::optional<uint32_t> previous_input;
  if (previous && previous->images == images && previous->source.layered == clean) {
    previous_input = previous->source.input_slot;
    if (previous_input) {
      borrowed_inputs |= 1u << *previous_input;
    }
  }
  const auto claim_input = [&]() -> std::optional<uint32_t> {
    for (uint32_t index = 0; index < images->inputs.size(); ++index) {
      if ((borrowed_inputs & (1u << index)) == 0) {
        borrowed_inputs |= 1u << index;
        return index;
      }
    }
    return std::nullopt;
  };
  const auto current_input = claim_input();
  if (!current_input) {
    prepared.result = WindowResult::WARMING;
    return prepared;
  }
  const auto pack = [&](const ModelSource& model, uint32_t index) -> HRESULT {
    auto* color = (clean ? model.textures->clean.Get() : model.textures->complete_base.Get());
    const auto state = (clean ? model.scene_state : D3D12_RESOURCE_STATE_COMMON);
    const auto value = (clean ? model.textures->clean_value : model.textures->full_value);
    HRESULT result = S_OK;
    auto* recording = model_recordings_.Start(true, &result);
    if (recording == nullptr) return result;
    const auto& input = images->inputs[index];
    recording->images = images;
    recording->textures = model.textures;
    recording->last_use = &images->last_model_use;
    recording->source = color;
    recording->destination = input.buffer;
    const bool shared_read = state == D3D12_RESOURCE_STATE_COMMON
        && (color->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0;
    if (images->sc_rgb) {
      const auto packed = images->sc_rgb->RecordPack(recording->commands.Get(), color, state,
          input.buffer.Get(), input.footprint, &recording->color_binding, shared_read);
      if (FAILED(packed)) {
        recording->commands->Close();
        return packed;
      }
    } else {
      if (!shared_read) {
        const auto barrier = Transition(color, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        recording->commands->ResourceBarrier(1, &barrier);
      }
      const auto begin = Transition(input.buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      recording->commands->ResourceBarrier(1, &begin);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                            .SubresourceIndex = 0};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = input.buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                          .PlacedFootprint = input.footprint};
      recording->commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      const auto end = Transition(input.buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      recording->commands->ResourceBarrier(1, &end);
      if (!shared_read) {
        const auto barrier = Transition(color, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
        recording->commands->ResourceBarrier(1, &barrier);
      }
    }
    result = input_queue_->Wait(model.textures->producer.Get(), value);
    if (FAILED(result)) {
      recording->commands->Close();
      recording->color_binding.DiscardRecording();
      return result;
    }
    result = model_recordings_.Submit(recording);
    if (SUCCEEDED(result)) {
      prepared.read_value = recording->value;
    }
    return result;
  };

  if (previous && !previous_input) {
    if (const auto slot = claim_input(); slot && pack(*previous, *slot) == S_OK) {
      previous_input = slot;
    }
  }
  const auto packed = pack(current, *current_input);
  if (packed != S_OK) {
    prepared.result = (packed == DXGI_ERROR_WAS_STILL_DRAWING ? WindowResult::WARMING : WindowResult::FAILED);
    return prepared;
  }
  current.images = images;
  current.source.input_slot = current_input;
  current.source.layered = clean;
  const auto input_value = ++input_value_;
  if (FAILED(input_queue_->Signal(images->input_ready.Get(), input_value))) {
    prepared.result = WindowResult::FAILED;
    return prepared;
  }
  if (!previous_input || !previous) {
    prepared.result = WindowResult::WARMING;
    return prepared;
  }
  auto batch = std::make_shared<Batch>();
  batch->generation = model_generation_;
  batch->previous = *previous_input;
  batch->current = *current_input;
  batch->reference_sequence = previous->source.sequence;
  batch->multiplier = settings.multiplier;
  batch->model = settings.model;
  batch->input_value = input_value;
  batch->media = media;
#if defined(NR_NEXUS_DEV_CONTROL)
  batch->run_trace = {.physical_swapchain = reinterpret_cast<uintptr_t>(chain_.Get()),
      .model_generation = batch->generation, .source_epoch = frame.source_epoch,
      .reference_sequence = previous->source.sequence, .reference_color_version = previous->source.color_version,
      .source_sequence = frame.source_sequence, .color_version = frame.color_version};
#endif
  if (ordinary_layer) {
    batch->overlay = previous->textures;
  } else if (media && media->has_ui) {
    batch->overlay = current.textures;
  }
  {
    std::unique_lock lock(worker_->mutex);
    // Cancellation takes the same worker lock to remove jobs already
    // published. A delayed pack may retire, but must not register a new Run.
    if (cancelled != nullptr && cancelled->load(std::memory_order_acquire)) return prepared;
    if (worker_->images != images || worker_->availability != VfgAvailability::READY
        || worker_->output_allocation_failed_generation == model_generation_) {
      prepared.result = WindowResult::FAILED;
      return prepared;
    }
    worker_->jobs.push_back(batch);
    worker_->wake.notify_all();
  }
  prepared.batch = std::move(batch);
  prepared.images = std::move(images);
  prepared.result = WindowResult::READY;
  return prepared;
}

inline WindowResult Window::Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt,
                                    Clock::time_point now, [[maybe_unused]] uint64_t arrival_qpc,
                                    ID3D12Fence* base_ready, uint64_t base_ready_value,
                                    const PreparedModel* prepared_model, Clock::duration intake_wait) {
  *receipt = {.result = WindowResult::DISABLED, .source_epoch = frame.source_epoch,
              .source_sequence = frame.source_sequence, .color_version = frame.color_version};
#if defined(NR_NEXUS_DEV_CONTROL)
  if (arrival_qpc == 0 && xefg_stage_timing::Enabled()) arrival_qpc = xefg_stage_timing::Qpc();
#endif
  const auto settings = settings_();
  ApplySettings(settings);
  if (pending_ || frame.discontinuity || (history_ && (history_->epoch != frame.source_epoch
      || history_->sequence + 1 != frame.source_sequence || history_->color_version >= frame.color_version))) {
    ResetHistory();
  }
  if (history_ && history_->arrival < now) {
    auto observed = now - history_->arrival;
    if (frame.frame_time_ms > 0.f && std::isfinite(frame.frame_time_ms)) {
      observed = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(frame.frame_time_ms));
    }
    if (observed > history_->late_pacing_time) {
      observed -= history_->late_pacing_time;
    }
    MeasureDuration(observed, &source_period_);
  }

  PreparedModel direct;
  if (prepared_model == nullptr) {
    direct = PrepareModel(frame, std::make_shared<SourceTextures>(SourceTextures{
        .complete_base = frame.complete_base, .clean = frame.final_color, .ui = frame.ui,
        .media_ui = frame.media.interpolation_ui, .producer = frame.producer_fence,
        .full_value = frame.producer_value, .clean_value = frame.producer_value,
    }));
    if (direct.read_value != 0) {
      receipt->first_read_fence = model_recordings_.Fence();
      receipt->first_read_value = direct.read_value;
      receipt->first_color_read_submitted = true;
    }
  }
  const auto& model = (prepared_model != nullptr ? *prepared_model : direct);
  presented_model_generation_ = model.generation;
  auto& pending = pending_.emplace();
  pending.base = frame.complete_base;
  pending.base_readiness = {.fence = base_ready, .value = base_ready_value, .arrival = now};
  pending.async_intake = prepared_model != nullptr;
  pending.pacing_start = (pending.async_intake ? Clock::now() : now);
  pending.source = {.epoch = frame.source_epoch, .sequence = frame.source_sequence,
                    .color_version = frame.color_version, .layered = model.layered, .arrival = now,
                    .late_pacing_time = intake_wait};
  pending.images = model.images;
  pending.batch = model.batch;
#if defined(NR_NEXUS_DEV_CONTROL)
  pending.arrival_qpc = arrival_qpc;
  if (arrival_qpc != 0 && settings.enabled && frame.enabled && frame.producer_fence != nullptr && frame.producer_value != 0) {
    pending.final_color_producer_fence = reinterpret_cast<uintptr_t>(frame.producer_fence);
    pending.final_color_producer_value = frame.producer_value;
    pending.producer_completed_at_arrival = frame.producer_fence->GetCompletedValue();
  }
#endif
  if (model.read_value != 0) {
    ++counters_.prepared_sources;
  }
  receipt->result = model.result;
  if (pending.batch != nullptr) {
    pending.next_phase = pending.batch->FirstPhase();
    if (history_ && history_->sequence == pending.batch->reference_sequence && frame.enabled
        && settings.enabled && settings.multiplier == pending.batch->multiplier && settings.model == pending.batch->model
        && !pending.batch->cancelled.load(std::memory_order_acquire)) {
      ++counters_.generated_dispatches;
      receipt->generation_scheduled = true;
    } else {
      CloseInterpolation(pending, InterpolationEnd::NO_SLOT);
      receipt->result = WindowResult::WARMING;
    }
  }
  counters_.enabled = frame.enabled && settings.enabled;
#if defined(NR_NEXUS_DEV_CONTROL)
  preparation_ = receipt->result;
#endif
  PublishStatus();
  return receipt->result;
}

inline void Window::CloseInterpolation(Pending& pending, [[maybe_unused]] InterpolationEnd reason) noexcept {
  if (pending.interpolation_closed) return;
  pending.interpolation_closed = true;
  if (pending.batch == nullptr) return;
  auto& batch = *pending.batch;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) {
    pending.end_reason = reason;
    pending.remaining_at_close = (1u << batch.EndPhase()) - (1u << pending.next_phase);
    batch.closed_qpc = xefg_stage_timing::Qpc();
    batch.input_ready_at_close_qpc = batch.input_ready_qpc.load(std::memory_order_acquire);
    batch.input_completed_at_close = pending.images->input_ready->GetCompletedValue();
    batch.ready_at_close = batch.ready_phases.load(std::memory_order_acquire);
    batch.duplicates_at_close = batch.duplicate_phases.load(std::memory_order_acquire);
    batch.submitted_at_close = batch.submitted_phases.load(std::memory_order_acquire);
    batch.finished_at_close = batch.finished.load(std::memory_order_acquire);
  }
#endif
  worker_->CloseOutput(batch);
}

inline HRESULT Window::PresentPhysical(
    Pending& pending, UINT sync, UINT flags, uint32_t phase,
    [[maybe_unused]] uint32_t buffer_index, [[maybe_unused]] uint64_t copy_value) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = xefg_stage_timing;
  const bool tracing = trace::Enabled();
  uint64_t begin = 0, end = 0;
#endif
  HRESULT result;
  UINT ordinal = 0;
  Clock::time_point called, returned;
  {
    std::scoped_lock lock(flip_mutex_);
    called = Clock::now();
    if (phase == 0) {
      ObserveBaseReadiness(&pending.base_readiness, called);
      pending.base_readiness.pending_at_present = pending.base_readiness.Pending();
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) begin = trace::Qpc();
#endif
    result = chain_->Present(sync, flags);
    returned = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) end = trace::Qpc();
#endif
    if (result == S_OK && FAILED(chain_->GetLastPresentCount(&ordinal))) ordinal = 0;
  }
  if (result == S_OK) {
    if (last_output_submitted_ != Clock::time_point{}) {
      MeasureDuration(returned - last_output_submitted_, &output_period_);
    }
    MeasureDuration(returned - called, &submit_cost_);
    last_output_submit_begin_ = called;
    last_output_submitted_ = returned;
    last_output_ordinal_ = ordinal;
    last_output_scan_ = {};
    last_output_was_base_ = phase == 0;
    limiter_.RecordSuccess(returned);
    if (output_limit_.owner == PacingOwner::NEXUS && output_period_ > Clock::duration::zero()) {
      output_limit_.accepted_fps = static_cast<float>(1. / std::chrono::duration<double>(output_period_).count());
    }
  }
  if (phase == 0 && result != DXGI_ERROR_WAS_STILL_DRAWING) {
    CloseInterpolation(pending, result == S_OK ? InterpolationEnd::BASE_PRESENTED : InterpolationEnd::BASE_FAILED);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (tracing) {
    const auto* batch = pending.batch.get();
    const bool generated = phase != 0 && batch != nullptr && history_.has_value();
    TraceLoggingWrite(
        trace::Provider(), "StandaloneVfgDx12Present", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
        TraceLoggingUInt64(batch != nullptr ? batch->generation : generation_, "WindowGeneration"),
        TraceLoggingUInt64(presented_model_generation_, "ModelGeneration"),
        TraceLoggingUInt64(generation_, "OutputGeneration"),
        TraceLoggingUInt64(pending.source.epoch, "SourceEpoch"),
        TraceLoggingUInt64(pending.source.sequence, "SourceSequence"),
        TraceLoggingUInt64(pending.source.color_version, "ColorVersion"),
        TraceLoggingUInt64(generated ? history_->sequence : 0, "ReferenceSequence"),
        TraceLoggingUInt32(phase, "Phase"),
        TraceLoggingUInt32(batch != nullptr ? batch->multiplier : current_settings_.multiplier, "Multiplier"),
        TraceLoggingUInt32(buffer_index, "PhysicalBufferIndex"),
        TraceLoggingUInt32(ordinal, "PresentOrdinal"),
        TraceLoggingUInt32(sync, "SyncInterval"),
        TraceLoggingUInt32(flags, "PresentFlags"),
        TraceLoggingUInt32(output_limit_.target_fps, "OutputLimitFps"),
        TraceLoggingUInt8(static_cast<uint8_t>(output_limit_.owner), "OutputLimitOwner"),
        TraceLoggingUInt64(output_limit_.software_waits, "OutputLimitWaitCount"),
        TraceLoggingInt32(result, "HResult"),
        TraceLoggingUInt64(begin, "PresentBeginQpc"),
        TraceLoggingUInt64(end, "PresentEndQpc"),
        TraceLoggingUInt64(generated ? batch->ready_qpc[phase - 1] : 0, "ImageReadyQpc"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(worker_->d3d_done.Get()), "CopyFence"),
        TraceLoggingUInt64(copy_value, "CopyFenceValue"),
        TraceLoggingUInt64(pending.arrival_qpc, "SourceArrivalQpc"),
        TraceLoggingUInt64(!generated ? pending.final_color_producer_fence : 0, "FinalColorProducerFence"),
        TraceLoggingUInt64(!generated ? pending.final_color_producer_value : 0, "FinalColorProducerValue"),
        TraceLoggingUInt64(!generated ? pending.producer_completed_at_arrival : 0, "FinalColorProducerCompletedAtArrival"),
        TraceLoggingBool(!generated && pending.source.layered, "SeparateHostLayer"),
        TraceLoggingUInt32(static_cast<uint32_t>(preparation_), "Preparation"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->closed_qpc : 0, "PhaseCloseQpc"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->wait_wake_qpc : 0, "LastPhaseWaitWakeQpc"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->wait_phase : 0, "LastWaitPhase"),
        TraceLoggingUInt32(static_cast<uint32_t>(pending.end_reason), "PhaseCloseReason"),
        TraceLoggingUInt32(pending.considered_phases, "ConsideredPhaseMask"),
        TraceLoggingUInt32(pending.remaining_at_close, "RemainingPhaseMaskAtClose"),
        TraceLoggingInt64(pending.phase_deadline_us, "PhaseDeadlineFromArrivalUs"),
        TraceLoggingInt64(pending.phase_target_us, "PhaseTargetFromArrivalUs"),
        TraceLoggingUInt64(!generated ? pending.base_prepared_qpc : 0, "BasePreparedQpc"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(pending.base_readiness.fence.Get()), "CompleteBaseFence"),
        TraceLoggingUInt64(pending.base_readiness.value, "CompleteBaseFenceValue"),
        TraceLoggingUInt64(pending.base_readiness.completed, "CompleteBaseFenceCompletedAtPlan"),
        TraceLoggingInt64(!generated ? pending.base_target_us : 0, "BaseTargetFromArrivalUs"),
        TraceLoggingInt64(!generated ? pending.base_wait_us : 0, "BasePacingWaitUs"),
        TraceLoggingInt64(!generated ? pending.balanced_tail_base_probe_us : 0, "BalancedTailBaseProbeFromArrivalUs"),
        TraceLoggingUInt64(!generated ? pending.previous_phase_reported_qpc : 0, "PreviousPhaseReportedQpc"),
        TraceLoggingUInt32(!generated ? pending.previous_phase_reported_ordinal : 0, "PreviousPhaseReportedOrdinal"),
        TraceLoggingUInt32(!generated ? pending.base_feedback_probes : 0, "BaseFeedbackProbes"),
        TraceLoggingUInt32(generated ? pending.phase_feedback_ordinal : 0, "PhaseFeedbackOrdinal"),
        TraceLoggingUInt32(!generated ? pending.deferred_for_predecessor : 0, "DeferredForPredecessorMask"),
        TraceLoggingUInt32(!generated ? pending.skipped_for_predecessor : 0, "SkippedForPredecessorMask"),
        TraceLoggingUInt64(batch != nullptr ? reinterpret_cast<uintptr_t>(pending.images->input_ready.Get()) : 0, "InputFence"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->input_ready_at_close_qpc : 0, "InputReadyAtCloseQpc"),
        TraceLoggingUInt64(batch != nullptr ? batch->input_value : 0, "InputFenceValue"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->input_completed_at_close : 0, "InputFenceCompletedAtClose"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->submitted_at_close : 0, "SubmittedPhaseMaskAtClose"),
        TraceLoggingUInt64(generated ? reinterpret_cast<uintptr_t>(pending.images->image_ready.Get()) : 0, "ImageFence"),
        TraceLoggingUInt64(generated ? batch->ready_values[phase - 1] : 0, "ImageFenceValue"),
        TraceLoggingUInt64(generated ? pending.images->image_ready->GetCompletedValue() : 0, "ImageFenceCompletedAtPresent"),
        TraceLoggingInt64(std::chrono::duration_cast<std::chrono::microseconds>(pending.source.late_pacing_time).count(), "LatePacingUs"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->ready_at_close : 0, "ReadyPhaseMaskAtClose"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->duplicates_at_close : 0, "DuplicatePhaseMaskAtClose"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->accepted_phases : 0, "AcceptedPhaseMask"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->busy_phases : 0, "BusyPhaseMask"),
        TraceLoggingBool(!generated && batch != nullptr && batch->finished_at_close, "WorkerFinishedAtClose"));
  }
#endif
  return result;
}

inline Clock::time_point Window::PaceInterpolation(
    Pending& pending, UINT sync, UINT flags, const Backpressure* backpressure) noexcept {
  if (pending.batch == nullptr) return {};
  auto& batch = *pending.batch;
  const auto closing = [&] {
    return batch.cancelled.load(std::memory_order_acquire)
        || (backpressure != nullptr && backpressure->Cancelled());
  };
  if (closing()) {
    CloseInterpolation(pending, InterpolationEnd::NO_SLOT);
    return {};
  }
  const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  const UINT generated_flags = DXGI_PRESENT_DO_NOT_WAIT | (flags & DXGI_PRESENT_ALLOW_TEARING);
  const auto now = Clock::now();
  const auto observe_output = [&] {
    const auto observed = ObserveOutput();
    if (pending.schedule && last_base_scan_ != Clock::time_point{} && history_
        && last_scanned_base_sequence_ <= history_->sequence) {
      const auto projected = last_base_scan_ + (history_->arrival - last_scanned_base_arrival_);
      if (projected >= last_base_submit_begin_ && projected <= Clock::now()) {
        pending.schedule->ObserveBaseScan(projected, last_base_scan_);
      }
    }
    return observed;
  };
  auto previous = ObserveOutput();
  if (!pending.schedule || pending.schedule_sync != sync) {
    const auto period = std::max(source_period_, limiter_.Interval() * batch.multiplier);
    const auto spacing = period / batch.multiplier;
    const auto gap = (refresh_period_ > Clock::duration{} ? std::min(refresh_period_, spacing) : spacing);
    GamePacing::Settings pacing{
        .source_period = period, .multiplier = batch.multiplier,
        .refresh_period = (sync > 0 ? refresh_period_ : Clock::duration{}),
        .minimum_display_interval = gap, .output_interval = limiter_.Interval(),
        .optional_base_delay = std::max(refresh_period_, limiter_.Interval())};
    pacing.previous_base = (last_output_was_base_ ? previous : std::nullopt);
    if (last_base_scan_ != Clock::time_point{} && history_ && last_scanned_base_sequence_ <= history_->sequence) {
      const auto projected = last_base_scan_ + (history_->arrival - last_scanned_base_arrival_);
      if (projected >= last_base_submit_begin_ && projected <= now) pacing.scanned_base_at = projected;
      pacing.refresh_anchor = last_base_scan_;
    }
    pending.schedule.emplace(pacing, pending.pacing_start);
    pending.schedule_sync = sync;
  }
  const auto& schedule = *pending.schedule;
  const auto next_base = [&](Clock::time_point sampled) -> std::optional<Clock::time_point> {
    if (batch.media || backpressure == nullptr) return std::nullopt;
    const auto* next = backpressure->NextReadyBase();
    if (next == nullptr) return std::nullopt;
    const auto spacing = std::max(Clock::duration::zero(), next->arrival - pending.source.arrival);
    const auto queued_due = (base_ready_delay_ > Clock::duration{}
        ? next->arrival + base_ready_delay_ + copy_cost_ + base_copy_gpu_cost_ + submit_cost_ + base_display_cost_
        : schedule.NominalPhaseTime(batch.multiplier) + spacing);
    return std::max(sampled, queued_due);
  };
  const auto resolved = [&](uint32_t phase) {
    return ((batch.ready_phases.load(std::memory_order_acquire)
             | batch.duplicate_phases.load(std::memory_order_acquire)) & (1u << phase)) != 0
        || batch.finished.load(std::memory_order_acquire) || closing();
  };
  const auto describe_base = [&](Clock::time_point at) {
    auto base = DescribeBase(pending, at);
    if (batch.media) {
      base.budget_at = std::max(base.budget_at, batch.media->base_due - base.submit_cost - base.display_cost);
    }
    return base;
  };
  const auto media_slot_missed = [&](const GamePacing::Decision& decision) {
    return batch.media && (decision.phase->display_at >= batch.media->base_due
        || decision.base_after_phase->display_at > decision.base->display_at);
  };
  auto make_phase = [&](uint32_t phase, Clock::time_point at, bool copied = false) -> GamePacing::Phase {
    return {.index = phase,
            .image = {.readable_at = at, .capacity_at = pending.generated_capacity,
                      .budget_at = limiter_.Earliest(at), .copy_cost = (copied ? Clock::duration{} : copy_cost_),
                      .submit_cost = submit_cost_, .display_cost = display_cost_},
            .target = (batch.media ? std::optional(batch.media->target) : std::nullopt)};
  };
  bool missed = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool tracing = xefg_stage_timing::Enabled();
  const auto since_arrival = [&](Clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::microseconds>(time - pending.source.arrival).count();
  };
#endif
  while (!pending.interpolation_closed && pending.next_phase < batch.EndPhase() && !closing()) {
    const auto phase = pending.next_phase;
    const auto bit = 1u << phase;
    const auto sampled = Clock::now();
    previous = observe_output();
    const auto base = describe_base(sampled);
    const auto queued = next_base(sampled);
    const auto ready_mask = batch.ready_phases.load(std::memory_order_acquire);
    const bool ready = (ready_mask & bit) != 0;
    const bool copied = pending.generated_copy && pending.generated_copy->phase == phase
        && pending.generated_copy->destination == chain_->GetCurrentBackBufferIndex();
    const auto candidate = make_phase(phase, sampled, copied);
    auto choice = schedule.Plan(sampled, base, candidate, queued, previous, pending.reserved_base_slot);
    const auto latest_readable = [&] {
      const auto boundary = schedule.BaseBoundary(base, choice.base ? choice.base->display_at : Clock::time_point{},
                                                  queued, pending.reserved_base_slot);
      return boundary - schedule.SlotInterval() - candidate.image.copy_cost
          - candidate.image.submit_cost - candidate.image.display_cost;
    };
    auto cutoff = latest_readable();
    if (pending.async_intake && !batch.media && !nonblocking && limiter_.Interval() == Clock::duration{}
        && pending.reserved_base_slot == Clock::time_point{} && phase == batch.FirstPhase()) {
      const auto started = batch.started_at[phase - 1].load(std::memory_order_acquire);
      if (started != Clock::time_point{}) {
        Clock::duration cost{};
        {
          std::shared_lock lock(worker_->mutex);
          cost = std::max(worker_->phase_cost[phase - 1], worker_->first_submission_cost);
        }
        if (ready) cost = std::max(cost, sampled - started);
        const auto predicted = (ready ? sampled : std::max(sampled, started + cost));
        if (!choice.phase || predicted > cutoff) {
          pending.reserved_base_slot = schedule.ReserveLateBaseSlot(
              sampled, base, make_phase(phase, predicted, copied), cost, queued, previous);
          if (pending.reserved_base_slot != Clock::time_point{}) {
            choice = schedule.Plan(sampled, base, candidate, queued, previous, pending.reserved_base_slot);
            cutoff = latest_readable();
          }
        }
      }
    }
    if (batch.media) cutoff = std::min(cutoff, batch.media->target);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) {
      pending.considered_phases |= bit;
      pending.phase_deadline_us = since_arrival(cutoff);
      if (choice.phase) pending.phase_target_us = since_arrival(choice.phase->submit_at);
    }
#endif
    const bool producer_pending = pending.base_readiness.Pending();
    const bool can_wait_for_producer = producer_pending && !queued && !batch.media && !nonblocking;
    if (!choice.phase && can_wait_for_producer && (ready || !resolved(phase))) {
      // A forecast has no right to close a source whose own B cannot scan
      // yet. Actual D3D completion, a successor, and cancellation all replan.
      WaitForTarget(sampled + std::chrono::milliseconds(1), backpressure);
      if (settings_() != current_settings_) break;
      continue;
    }
    if (!choice.phase || media_slot_missed(choice)) {
      missed = true;
      ++pending.next_phase;
      continue;
    }
    const auto later = ready_mask >> (phase + 1);
    const auto later_ready = (later != 0 ? phase + 1 + std::countr_zero(later) : 0);
    const auto next_without_phase = later_ready != 0 && (!ready || sampled < pending.generated_capacity)
        ? schedule.Plan(sampled, base, make_phase(later_ready, sampled), queued, previous, pending.reserved_base_slot).phase
        : std::nullopt;
    const auto fits_before_later = [&](const GamePacing::Opportunity& first) {
      return !next_without_phase || schedule.Plan(sampled, base, make_phase(later_ready, sampled), queued,
          GamePacing::Accepted{.accepted_at = first.accepted_at, .display_at = first.display_at},
          pending.reserved_base_slot).phase.has_value();
    };
    if (!ready) {
      if (!resolved(phase) && !nonblocking && (sampled < cutoff || can_wait_for_producer)) {
        const auto started = batch.started_at[phase - 1].load(std::memory_order_acquire);
        Clock::duration cost{};
        {
          std::shared_lock lock(worker_->mutex);
          cost = worker_->phase_cost[phase - 1];
        }
        const auto estimated_ready = (started != Clock::time_point{} && cost > Clock::duration{}
            ? std::max(sampled, started + cost) : sampled);
        if (next_without_phase) {
          const auto first = schedule.Plan(sampled, base, make_phase(phase, estimated_ready), queued, previous,
                                           pending.reserved_base_slot).phase;
          cutoff = (first && fits_before_later(*first)
              ? std::min(cutoff, next_without_phase->readable_by - schedule.SlotInterval()) : sampled);
        }
        if (sampled < cutoff || (can_wait_for_producer && !next_without_phase)) {
          // Observe current B's producer during the existing cutoff window.
          // A successor's fence is armed by WaitForTarget itself.
          const auto poll = sampled + std::chrono::milliseconds(1);
          const auto recheck = (can_wait_for_producer && sampled >= cutoff) ? poll
              : (producer_pending ? std::min(cutoff, poll) : cutoff);
          WaitForTarget(recheck, backpressure);
#if defined(NR_NEXUS_DEV_CONTROL)
          if (tracing) {
            batch.wait_wake_qpc = xefg_stage_timing::Qpc();
            batch.wait_phase = phase;
          }
#endif
          if (!pending.async_intake && Clock::now() >= cutoff
              && (batch.ready_phases.load(std::memory_order_acquire) & bit) == 0) {
            const auto input = batch.observed_input_ready.load(std::memory_order_acquire);
            if (input != Clock::time_point{}) pending.source.late_pacing_time += std::max(Clock::duration{}, cutoff - std::max(input, sampled));
          }
          if (settings_() == current_settings_) continue;
          break;
        }
      }
      if ((batch.ready_phases.load(std::memory_order_acquire) & bit) != 0) continue;
      missed |= !resolved(phase);
      ++pending.next_phase;
      continue;
    }

    if (Clock::now() < pending.generated_capacity) {
      if (!fits_before_later(*choice.phase)) {
        missed = true;
        ++pending.next_phase;
        continue;
      }
      if (nonblocking) break;
      WaitForTarget(std::min(pending.generated_capacity, choice.phase->submit_at), backpressure);
      if (settings_() != current_settings_) break;
      continue;
    }
    HRESULT result = S_OK;
    if (!copied) {
      const auto value = batch.ready_values[phase - 1];
      auto* fence = pending.images->image_ready.Get();
      const auto completed = fence->GetCompletedValue();
      if (value == 0 || completed == UINT64_MAX || completed < value) {
        ++pending.next_phase;
        continue;
      }
      // D3D only receives a wait for an already completed image value.
      result = queue_->Wait(fence, value);
      if (SUCCEEDED(result)) {
        auto* gui = (batch.overlay == nullptr ? nullptr
            : (batch.media ? batch.overlay->media_ui.Get() : batch.overlay->ui.Get()));
        GeneratedCopy copy{.phase = phase};
        const auto begin = Clock::now();
        result = CopyToBackbuffer(nullptr, D3D12_RESOURCE_STATE_COMMON, &batch.outputs[phase - 1],
                                  gui, true, &copy.destination, &copy.read_done,
                                  std::max(choice.phase->submit_by, cutoff + candidate.image.copy_cost));
        if (result == S_OK) {
          MeasureDuration(Clock::now() - begin, &copy_cost_);
          pending.generated_copy = copy;
          continue;
        }
      }
    } else {
      const auto waited = WaitForOutput(choice.phase->submit_at, nonblocking, backpressure);
      if (waited == OutputWait::BUSY) break;
      if (settings_() != current_settings_) break;
      if (waited == OutputWait::REPLAN) continue;
      if (closing()) break;
      const auto turn = Clock::now();
      const auto observed = observe_output();
      const auto current = schedule.Plan(turn, describe_base(turn), make_phase(phase, turn, true),
                                         next_base(turn), observed, pending.reserved_base_slot);
      if (!current.phase || media_slot_missed(current)) {
        missed = true;
        ++pending.next_phase;
        continue;
      }
      if (current.phase->submit_at > turn) continue;
      const auto copy = *pending.generated_copy;
      result = PresentPhysical(pending, (sync > 0 ? 1u : 0u), generated_flags, phase, copy.destination, copy.read_done);
      if (result == S_OK) {
        pending.generated_copy.reset();
        pending.generated_capacity = {};
        pending.latest_generated = ObserveOutput();
        ++pending.next_phase;
        ++generated_presents_;
        ++counters_.generated_callbacks;
#if defined(NR_NEXUS_DEV_CONTROL)
        batch.accepted_phases |= bit;
#endif
        continue;
      }
    }
    if (result == DXGI_ERROR_WAS_STILL_DRAWING || result == S_FALSE) {
      if (nonblocking) break;
      // Busy leaves the prepared pixels in their actual physical buffer.
      // Re-evaluate this phase and the base with the next capacity estimate.
      pending.generated_capacity = Clock::now() + std::chrono::milliseconds(1);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (result == DXGI_ERROR_WAS_STILL_DRAWING) batch.busy_phases |= bit;
#endif
      continue;
    }
    CloseInterpolation(pending, InterpolationEnd::OUTPUT_FAILED);
  }
  if (closing()) {
    CloseInterpolation(pending, InterpolationEnd::NO_SLOT);
    return {};
  }
  if (pending.next_phase >= batch.EndPhase()) {
    CloseInterpolation(pending, missed ? InterpolationEnd::DEADLINE : InterpolationEnd::PHASES_RESOLVED);
  }
  if (!pending.latest_generated || nonblocking) return {};
  const auto after = Clock::now();
  const auto observed = observe_output();
  const auto base = schedule.Plan(after, describe_base(after), {}, {}, observed).base;
  if (!base) return {};
  return (batch.media ? std::max(base->submit_at, batch.media->base_due - submit_cost_ - display_cost_)
                      : base->submit_at);
}

inline HRESULT Window::Present(UINT sync, UINT flags, WindowReceiptDx12* receipt, bool* base_attempted,
                               const Backpressure* backpressure) noexcept {
  if (base_attempted != nullptr) *base_attempted = false;
  if ((flags & DXGI_PRESENT_TEST) != 0) return Test(sync, flags);
  if (!pending_ || pending_->base == nullptr || receipt == nullptr) return DXGI_ERROR_INVALID_CALL;
#if defined(NR_NEXUS_DEV_CONTROL)
  present_flags_ = flags;
#endif
  ApplySettings(settings_());
  auto& pending = *pending_;
  const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  const auto configure_limit = [&](const Settings& settings) {
    const bool cancelled = backpressure != nullptr && backpressure->Cancelled();
    const auto target_fps = (settings.enabled && counters_.enabled && !cancelled && surface_.SupportsInterpolation()
                             ? settings.output_fps : 0);
    if (output_limit_.target_fps != target_fps) {
      output_limit_ = {.target_fps = target_fps, .owner = (target_fps != 0 ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED)};
      last_output_budget_wait_ = {};
    }
    limiter_.SetFps(target_fps);
  };
  configure_limit(current_settings_);
  DescribeBase(pending, Clock::now());
  auto base_target = PaceInterpolation(pending, sync, flags, backpressure);
  const auto current = chain_->GetCurrentBackBufferIndex();
  if (pending.copied_to != current) {
    if (pending.base_readiness.fence != nullptr && !pending.base_dependency_queued) {
      const auto ready = queue_->Wait(pending.base_readiness.fence.Get(), pending.base_readiness.value);
      if (FAILED(ready)) return ready;
      pending.base_dependency_queued = true;
    }
    uint32_t destination = 0;
    uint64_t last_read = 0;
    const auto begin = Clock::now();
    const auto copy = CopyToBackbuffer(pending.base.Get(), pending.base_state, nullptr, nullptr, nonblocking,
                                       &destination, &last_read);
    if (FAILED(copy)) {
      if (!pending.async_intake && copy != DXGI_ERROR_WAS_STILL_DRAWING) {
        CloseInterpolation(pending, InterpolationEnd::BASE_FAILED);
        pending_.reset();
        ResetHistory();
      }
      PublishStatus();
      return copy;
    }
    MeasureDuration(Clock::now() - begin, &copy_cost_);
    pending.last_read = last_read;
    pending.copied_to = destination;
    pending.generated_copy.reset();
    pending.base_readiness.display_copy = last_read;
    pending.base_readiness.display_submitted = Clock::now();
    pending.base_readiness.display_pending = {};
    pending.base_readiness.display_ready = {};
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) pending.base_prepared_qpc = xefg_stage_timing::Qpc();
#endif
  }
  if (pending.last_read != 0) {
    receipt->first_read_fence = worker_->d3d_done.Get();
    receipt->first_read_value = pending.last_read;
  }
  if (base_target != Clock::time_point{} && pending.schedule && !pending.batch->media) {
    // The B copy can overlap the preceding scan. Reuse its real completion
    // of recording and refresh the predecessor instead of waiting twice.
    const auto now = Clock::now();
    auto queued_base = DescribeBase(pending, now);
    // This B has a physical copy in the queue behind its submitted D3D
    // dependency. Only order and output pacing can limit CPU submission now.
    queued_base.readable_at = now;
    const auto base = pending.schedule->Plan(now, queued_base, {}, {}, ObserveOutput()).base;
    if (base) base_target = base->submit_at;
  }
  [[maybe_unused]] const auto wait_begin = Clock::now();
  for (;;) {
    const auto now_settings = settings_();
    if (now_settings != current_settings_ || (backpressure != nullptr && backpressure->Cancelled())) base_target = {};
    configure_limit(now_settings);
    const auto waited = WaitForOutput(base_target, nonblocking, backpressure);
    if (waited == OutputWait::DUE) break;
    if (waited == OutputWait::BUSY) return DXGI_ERROR_WAS_STILL_DRAWING;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled() && base_target != Clock::time_point{}) {
    pending.base_target_us = std::chrono::duration_cast<std::chrono::microseconds>(base_target - pending.source.arrival).count();
    pending.base_wait_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - wait_begin).count();
  }
#endif
  if (base_attempted != nullptr) *base_attempted = true;
  const auto result = PresentPhysical(pending, sync, flags, 0, current, pending.last_read);
  ObserveBaseReadiness(&pending.base_readiness, Clock::now());
  counters_.last_present_result = result;
  if (result == S_OK) {
    ++counters_.accepted_app_presents;
    ++counters_.base_callbacks;
    ++counters_.backend_sequence;
    receipt->backend_sequence = counters_.backend_sequence;
    counters_.last_source_epoch = pending.source.epoch;
    counters_.last_source_sequence = pending.source.sequence;
    last_base_submit_begin_ = last_output_submit_begin_;
    if (pending.source.epoch != 0) {
      accepted_base_readiness_[pending.source.sequence % accepted_base_readiness_.size()] = std::move(pending.base_readiness);
      history_ = pending.source;
    } else {
      history_.reset();
    }
  } else if (result != DXGI_ERROR_WAS_STILL_DRAWING) {
    ResetHistory();
  }
  if (result != DXGI_ERROR_WAS_STILL_DRAWING) pending_.reset();
  PublishStatus();
  return result;
}

inline void Window::Disable(bool reset_model) noexcept {
  ResetHistory();
  pending_.reset();
  last_output_submit_begin_ = {};
  last_output_submitted_ = {};
  last_output_ordinal_ = 0;
  last_output_scan_ = {};
  last_output_was_base_ = false;
  last_output_budget_wait_ = {};
  output_period_ = {};
  limiter_.SetFps(0);
  limiter_.Reset();
  output_limit_ = {};
  if (reset_model) {
    DisableModel();
  }
  ApplySettings(settings_());
  counters_.enabled = false;
  PublishStatus();
}

inline void Window::BeginResize() noexcept {
  if (worker_ == nullptr) return;
  Disable();
  auto result = display_recordings_.Drain();
  if (SUCCEEDED(result)) {
    std::scoped_lock lock(model_mutex_);
    result = model_recordings_.Drain();
  }
  counters_.sdk_return_code = static_cast<uint32_t>(result);
  if (FAILED(result)) return;
  ApplySettings({});
  PublishStatus();
}

inline WindowResult Window::EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept {
  DXGI_SWAP_CHAIN_DESC1 desc{};
  const auto result = chain_->GetDesc1(&desc);
  counters_.sdk_return_code = static_cast<uint32_t>(result);
  if (FAILED(result)) return WindowResult::FAILED;
  surface_ = {.width = desc.Width, .height = desc.Height, .format = desc.Format, .space = space, .alpha = desc.AlphaMode};
  refresh_period_ = {};
  ComPtr<IDXGIOutput> output;
  DXGI_OUTPUT_DESC monitor{};
  DEVMODEW mode{.dmSize = sizeof(DEVMODEW)};
  if (SUCCEEDED(chain_->GetContainingOutput(&output)) && SUCCEEDED(output->GetDesc(&monitor))
      && EnumDisplaySettingsW(monitor.DeviceName, ENUM_CURRENT_SETTINGS, &mode)
      && mode.dmDisplayFrequency > 1) {
    refresh_period_ = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(1. / static_cast<double>(mode.dmDisplayFrequency)));
  }
  ApplySettings(settings_());
  {
    std::scoped_lock lock(model_mutex_);
    ApplyModelSettings(current_settings_);
  }
  PublishStatus();
  return WindowResult::READY;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
