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
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "../brand.h"
#include "../temporal_fg_api.hpp"
#include "dev_xefg_stage_timing.hpp"
#include "fg_ui_composition_dx12.hpp"
#include "standalone_vfg_pacing.hpp"
#include "standalone_vfg_forecast.hpp"
#include "standalone_vfg_opportunities.hpp"
#include "vfg_generator_dx12.hpp"
#include "vfg_scrgb_codec_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {
using Microsoft::WRL::ComPtr;

inline pacing::exact::Rational ExactMilliseconds(Clock::duration time) {
  return pacing::exact::Rational(time.count(), Clock::period::den) * (Clock::period::num * 1000);
}

inline Clock::time_point TimeFromQpc(int64_t ticks, int64_t frequency) noexcept {
  // MSVC steady_clock uses the QPC epoch. Convert the supplied sample instead
  // of trying to align two successive clock reads.
  static_assert(Clock::period::num == 1);
  const auto whole = (ticks / frequency) * Clock::period::den;
  const auto fraction = (ticks % frequency) * Clock::period::den / frequency;
  return Clock::time_point{Clock::duration{whole + fraction}};
}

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
  Clock::time_point source_clock;
};

struct MediaMidpoint {
  Clock::time_point previous_due;
  Clock::time_point target;
  Clock::time_point base_due;
  bool has_ui = false;
  int64_t previous_qpc = 0, current_qpc = 0;
  uint64_t frequency = 0;

  Clock::time_point PhaseDue(uint32_t phase, uint32_t multiplier) const noexcept {
    if (phase * 2 == multiplier) return target;
    return previous_due + (base_due - previous_due) * phase / multiplier;
  }
};

inline std::optional<MediaMidpoint> ResolveMediaMidpoint(int64_t previous, int64_t current, bool has_ui) noexcept {
  if (previous <= 0 || current <= previous) return std::nullopt;
  LARGE_INTEGER qpc{}, frequency{};
  if (!QueryPerformanceCounter(&qpc) || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
    return std::nullopt;
  }
  const auto middle = std::midpoint(previous, current);
  if (current <= qpc.QuadPart) return std::nullopt;
  return MediaMidpoint{.previous_due = TimeFromQpc(previous, frequency.QuadPart),
                       .target = TimeFromQpc(middle, frequency.QuadPart),
                       .base_due = TimeFromQpc(current, frequency.QuadPart), .has_ui = has_ui,
                       .previous_qpc = previous, .current_qpc = current,
                       .frequency = static_cast<uint64_t>(frequency.QuadPart)};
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

struct EarlyModelColor {
  ComPtr<ID3D12Resource> image;
  ComPtr<ID3D12Fence> producer;
  uint64_t value = 0;
};

enum class ModelStage { QUEUED, INPUT_READY, SUBMITTING, CUDA, VERIFYING, COUNT };
inline constexpr size_t MODEL_STAGE_COUNT = static_cast<size_t>(ModelStage::COUNT);
static_assert(MODEL_STAGE_COUNT <= pacing::MAX_FORECAST_STAGES);

struct PhaseProgress {
  std::array<std::atomic<Clock::time_point>, MODEL_STAGE_COUNT> entered{};
  void Enter(ModelStage stage, Clock::time_point time = Clock::now()) noexcept {
    entered[static_cast<size_t>(stage)].store(time, std::memory_order_release);
  }
};

struct Batch {
  uint64_t generation = 0;
  uint32_t previous = 0, current = 0, multiplier = vfg::DEFAULT_MULTIPLIER, model = 1;
  uint64_t reference_sequence = 0;
  uint64_t input_value = 0;
  std::optional<MediaMidpoint> media;
  bool media_full_color = false;
  bool early_color_input = false;
  std::shared_ptr<const SourceTextures> overlay;
  std::array<SharedImage, vfg::MAX_OUTPUT_SLOTS> outputs;
  std::atomic_bool cancelled{false};
  std::atomic_bool finished{false};
  std::atomic_bool inputs_retired{false};
  std::atomic_bool output_closed{false};
  std::atomic_bool base_presented{false};
  std::atomic_uint64_t last_display_read{0};
  std::array<PhaseProgress, vfg::MAX_OUTPUT_SLOTS> phases;
  // A signal advanced during error cleanup does not set a ready bit.
  std::atomic_uint32_t ready_phases{0};
  std::atomic_uint32_t duplicate_phases{0};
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
  uint32_t FirstPhase() const noexcept { return media && !media_full_color ? multiplier / 2 : 1; }
  uint32_t EndPhase() const noexcept { return media && !media_full_color ? multiplier / 2 + 1 : multiplier; }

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
  ComPtr<ID3D12Fence> input_ready, image_ready, model_read_done;
  std::atomic_uint64_t last_d3d_use{0};
  std::atomic_uint64_t last_model_use{0};
  fg_ui_composition::Compositor compositor;
  std::optional<vfg::ScRgbCodec> sc_rgb;
  bool compositor_ready = false;
  bool packed_on_copy_queue = false;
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
  ComPtr<ID3D12Fence> d3d_done, display_tail, model_done, packed_model_done;
  std::filesystem::path sdk_directory;
  GeneratorRequest request;
  bool stopping = false;
  std::shared_ptr<Images> images;
  std::deque<std::shared_ptr<Batch>> jobs;
  std::shared_ptr<Batch> active_batch;
  VfgAvailability availability = VfgAvailability::DISABLED;
  int32_t runtime_result = 0;
  std::array<std::array<pacing::SampleHistory, MODEL_STAGE_COUNT>, vfg::MAX_OUTPUT_SLOTS> phase_times;
  uint64_t timing_generation = 0;
  bool first_phase_timed = false;
  std::atomic_uint64_t output_revision{0};
  uint64_t output_allocation_failed_generation = 0;
  int32_t output_allocation_result = 0;
  bool retrying_evaluation = false;

  void ResetPhaseTiming(uint64_t generation) noexcept {
    phase_times = {};
    timing_generation = generation;
    first_phase_timed = false;
  }

  bool CanTimeClosedPhase(const Batch& batch, uint64_t request_revision) const noexcept {
    return !stopping && request.revision == request_revision && timing_generation == batch.generation
        && !first_phase_timed && batch.base_presented.load(std::memory_order_acquire);
  }

  void RecordSubmittedPhase(const Batch& batch, uint32_t phase, uint64_t revision) {
    std::unique_lock lock(mutex);
    if (stopping || request.revision != revision || timing_generation != batch.generation
        || (batch.cancelled.load(std::memory_order_acquire) && !batch.base_presented.load(std::memory_order_acquire))) return;

    // These milestones already occurred, even if B overtook the Run. Learn
    // their durations without processing another image from a closed pair.
    const auto& progress = batch.phases[phase - 1].entered;
    auto& samples = phase_times[phase - 1];
    for (size_t stage = 0; stage < static_cast<size_t>(ModelStage::CUDA); ++stage) {
      const auto entered = progress[stage].load(std::memory_order_acquire);
      const auto advanced = progress[stage + 1].load(std::memory_order_acquire);
      if (entered != Clock::time_point{} && advanced > entered) {
        samples[stage].Record(Milliseconds(advanced - entered));
      }
    }
  }

  void NotifyOutput() noexcept {
    output_revision.fetch_add(1, std::memory_order_release);
    SetEvent(output_changed.get());
  }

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
    if (output_changed != nullptr) NotifyOutput();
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

enum class InterpolationEnd : uint32_t { NONE, BASE_PRESENTED, BASE_FAILED, NO_SLOT = 5 };

// The native frontend serializes all calls that can copy or flip this chain.
// The CUDA worker owns neither its queue nor any of its backbuffers.
class Window {
 public:
  using ReadSettings = Settings (*)() noexcept;

  struct PreparedModel {
    std::shared_ptr<Batch> batch;
    std::shared_ptr<Images> images;
    WindowResult result = WindowResult::DISABLED;
    ID3D12Fence* read_fence = nullptr;
    uint64_t read_value = 0, generation = 0;
    bool layered = false;
  };

  struct QueuedBase {
    uint64_t value = 0;
    uint64_t epoch = 0, sequence = 0;
    Clock::time_point arrival;
    Clock::time_point accepted;
    // The consumer has one queued successor. model_ready publishes its
    // immutable model packet until the consumer takes that successor.
    const PreparedModel* model = nullptr;
    const std::atomic_bool* model_ready = nullptr;
  };

  struct Backpressure {
    ID3D12Fence* snapshots;
    const std::atomic<const QueuedBase*>& queued_base;
    const std::atomic_bool& draining;
    const std::atomic_bool& source_cancelled;

    bool Cancelled() const noexcept {
      return draining.load(std::memory_order_acquire) || source_cancelled.load(std::memory_order_acquire);
    }

  };

  explicit Window(ReadSettings read_settings) : settings_(read_settings) {}

  HRESULT Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE space,
                     const wchar_t* sdk_directory, void (*run_worker)(Worker&) = nullptr,
                     ID3D12CommandQueue* input_queue = nullptr, ID3D12Fence* display_tail = nullptr);
  ~Window();

  PreparedModel PrepareModel(const WindowFrameDx12& frame, std::shared_ptr<const SourceTextures> textures,
                              const std::atomic_bool* cancelled = nullptr, const EarlyModelColor* early_color = nullptr);
  bool CanPackOnCopyQueue() const noexcept { return packed_input_queue_ != nullptr; }
  HRESULT SignalClosedColorRead(ID3D12Fence* snapshot, uint64_t value, ID3D12Fence* released) noexcept {
    std::scoped_lock lock(model_mutex_);
    // The current model's input-ready signal was queued before this join.
    // Retire the frontend slot after both reads, on the private copy queue.
    const auto wait = packed_input_queue_->Wait(snapshot, value);
    return FAILED(wait) ? wait : packed_input_queue_->Signal(released, value);
  }
  void ReclaimModelCopies() noexcept {
    std::scoped_lock lock(model_mutex_);
    model_recordings_.RetireCompleted();
    if (packed_model_recordings_) packed_model_recordings_->RetireCompleted();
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
    worker_->NotifyOutput();
  }
  void Disable(bool reset_model = true) noexcept;
  void BeginResize() noexcept;
  WindowResult EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept;
  void Query(WindowStatusDx12* status) const noexcept { *status = counters_; }

 private:
  friend struct WindowPacingFixture;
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

  struct SlotTime {
    double time;
    pacing::exact::Rational exact;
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
    std::optional<SlotTime> first_base_opportunity;
    uint32_t failed_phases = 0;
    bool async_intake = false;
    bool interpolation_closed = false;
    bool used_optional_slot = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t arrival_qpc = 0, base_prepared_qpc = 0, previous_phase_reported_qpc = 0;
    uint64_t final_color_producer_fence = 0, final_color_producer_value = 0, producer_completed_at_arrival = 0;
    uint32_t previous_phase_reported_ordinal = 0, base_feedback_probes = 0;
    uint32_t phase_feedback_ordinal = 0, deferred_for_predecessor = 0, skipped_for_predecessor = 0;
    int64_t phase_target_us = 0, base_target_us = 0, base_wait_us = 0;
    int64_t balanced_tail_base_probe_us = 0;
    uint32_t considered_phases = 0, remaining_at_close = 0;
    uint32_t reachable_phases = 0, optional_holds = 0;
    int64_t opportunity_us = 0, opportunity_width_us = 0, natural_base_us = 0;
    bool reachable_base = false, used_rolling_plan = false, fixed_opportunity = false, observed_cadence = false;
    InterpolationEnd end_reason = InterpolationEnd::NONE;
#endif
  };

  struct OpportunityWake {
    double opportunity;
    double submit_at;
  };

  struct ForecastPhase {
    uint64_t generation = 0;
    ModelStage stage = ModelStage::COUNT;
    Clock::time_point entered;
    bool operator==(const ForecastPhase&) const = default;
  };

  struct PlannedSlot {
    uint64_t generation = 0, observed_revision = 0;
    pacing::Picture last{};
    pacing::ReadyMask ready = 0;
    std::array<pacing::Candidate, pacing::MAX_CANDIDATES> candidates{};
    std::array<ForecastPhase, pacing::MAX_CANDIDATES> phase_progress{};
    std::array<pacing::Opportunity, pacing::MAX_SLOTS> opportunities{};
    size_t candidate_count = 0, slot_count = 0;
    std::optional<uint64_t> next_base_was_pending;
    bool last_can_be_kept = false;
    bool fixed_grid = false;

    bool Matches(const PlannedSlot& other, size_t step, const std::optional<OpportunityWake>& wake = {},
                 double sampled = 0.) const noexcept {
      if (generation != other.generation || last != other.last || step >= slot_count || fixed_grid != other.fixed_grid
          || candidate_count != other.candidate_count || next_base_was_pending != other.next_base_was_pending
          || last_can_be_kept != other.last_can_be_kept) {
        return false;
      }
      const auto& planned = opportunities[step];
      const auto& live = other.opportunities[0];
      if (planned.exact_width != live.exact_width || planned.capacity != live.capacity
          || (!planned.exact_width && planned.width != live.width)) return false;
      if (fixed_grid && planned.exact_time != live.exact_time) return false;
      if (planned.time != live.time && (fixed_grid || !wake || !pacing::SameContinuousOpportunity(
          planned.time, live.time, planned.width, wake->opportunity, sampled - wake->submit_at))) {
        return false;
      }
      for (size_t i = 0; i < candidate_count; ++i) {
        if (candidates[i].picture != other.candidates[i].picture
            || candidates[i].exact_nominal != other.candidates[i].exact_nominal
            || (!candidates[i].exact_nominal && candidates[i].nominal != other.candidates[i].nominal)) return false;
        const auto bit = pacing::ReadyMask{1} << i;
        if (!(other.ready & bit) && phase_progress[i] != other.phase_progress[i]) return false;
        const auto& predicted_base = candidates[i].exact_first_base_opportunity;
        const auto& observed_base = other.candidates[i].exact_first_base_opportunity;
        if (predicted_base && predicted_base != observed_base) return false;
        if (!predicted_base && observed_base && planned.exact_time && *observed_base < *planned.exact_time) return false;
      }
      return true;
    }

    pacing::Input Input(uint32_t multiplier, std::span<const pacing::SourceKnot> reference) const noexcept {
      return {multiplier, last, {candidates.data(), candidate_count}, reference, {opportunities.data(), slot_count},
              next_base_was_pending, last_can_be_kept};
    }
  };

  struct PlanRequest {
    PlannedSlot slot;
    uint32_t multiplier = 0;
    double now = 0.;
    std::vector<pacing::SourceKnot> reference;
    std::array<pacing::CandidateForecast, pacing::MAX_CANDIDATES> forecasts{};
  };

  struct PlanResult {
    PlannedSlot slot;
    pacing::Plan plan;
    std::optional<pacing::Branch> ready_branch;
    size_t step = 0;
  };

  void ResetHistory() noexcept;
  void ApplySettings(Settings settings) noexcept;
  void ApplyModelSettings(Settings settings) noexcept;
  void PublishStatus() noexcept;
  void CloseInterpolation(Pending& pending, InterpolationEnd reason) noexcept;
  void WaitForTarget(Clock::time_point target, const Backpressure* backpressure) noexcept;
  void ObserveBaseReadiness(BaseReadiness* base, Clock::time_point now) noexcept;
  HRESULT PrepareBaseCopy(Pending& pending, bool nonblocking) noexcept;
  void ObserveOutput() noexcept;
  void RefineSourceToOutput(Clock::duration sample, uint64_t source, bool from_scan) noexcept;
  void ResetDisplayClock() noexcept;
  void RunPlanner(std::stop_token stop) noexcept;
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
  uint64_t armed_snapshot_ = 0, armed_base_ = 0, armed_display_copy_ = 0;
  Surface surface_;
  RecordingPool display_recordings_;
  std::mutex model_mutex_;
  RecordingPool model_recordings_;
  ComPtr<ID3D12CommandQueue> input_queue_;
  std::optional<RecordingPool> packed_model_recordings_;
  ComPtr<ID3D12CommandQueue> packed_input_queue_;
  std::optional<ModelSource> model_history_;
  Settings model_settings_;
  uint64_t input_value_ = 0, model_generation_ = 1, generation_ = 1;
  uint64_t pacing_epoch_ = 0;
  uint64_t presented_model_generation_ = 0;
  std::optional<Source> history_;
  std::vector<pacing::SourceKnot> source_knots_;
  std::optional<Clock::duration> source_to_output_;
  uint64_t source_to_output_sample_ = 0;
  bool source_to_output_from_scan_ = false;
  std::optional<std::pair<uint64_t, SlotTime>> successor_opportunity_;
  std::optional<uint64_t> next_base_was_pending_;
  std::optional<Pending> pending_;
  // At most two accepted B packets can be in flight in AsyncWindow.
  std::array<BaseReadiness, 2> accepted_base_readiness_;
  Clock::time_point last_output_submit_begin_, last_output_submitted_;
  Clock::time_point last_output_scan_;
  Clock::time_point last_output_budget_wait_;
  Clock::time_point cap_idle_begin_, cap_idle_end_;
  bool last_output_was_base_ = false;
  bool last_base_used_optional_slot_ = false, output_queued_ = false;
  bool last_output_displayed_ = false;
  Clock::duration source_period_{};
  DXGI_RATIONAL refresh_rate_{};
  HMONITOR monitor_ = nullptr;
  HWND hwnd_ = nullptr;
  UINT pacing_sync_ = 0;
  uint32_t refresh_raw_ = 0;
  int64_t refresh_ordinal_ = 0;
  Clock::time_point refresh_clock_at_;
  std::optional<pacing::exact::Rational> refresh_exact_time_;
  pacing::FixedRefreshClassifier fixed_classifier_;
  pacing::FixedOpportunityClock fixed_clock_;
  pacing::VariableRefresh variable_refresh_;
  std::optional<int64_t> last_fixed_slot_;
  std::optional<SlotTime> next_held_slot_;
  pacing::Picture last_picture_{};
  pacing::SampleHistory base_ready_samples_, base_copy_ready_samples_;
  Clock::duration base_copy_gpu_cost_{}, base_display_cost_{};
  Clock::duration copy_cost_{}, submit_cost_{}, display_cost_{}, output_period_{};
  Clock::duration timer_latency_{};
  uint32_t last_output_ordinal_ = 0;
  WindowStatusDx12 counters_;
  VfgStatusDxgi status_;
  VfgOutputLimitDxgi output_limit_, published_output_limit_;
#if defined(NR_NEXUS_DEV_CONTROL)
  WindowResult preparation_ = WindowResult::DISABLED;
  uint32_t present_flags_ = 0;
#endif
  uint64_t generated_presents_ = 0;
  std::mutex planner_mutex_;
  std::condition_variable_any planner_wake_;
  std::optional<PlanRequest> planner_request_;
  std::optional<PlanResult> planner_result_, held_plan_;
  std::optional<PlannedSlot> requested_slot_;
  std::jthread planner_thread_;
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
    uint64_t request_revision;
    bool time_after_base = false;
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
    if (!result_.error.Ok()) return false;
    if (work.batch.cancelled.load(std::memory_order_acquire)
        && (!work.time_after_base || !work.batch.base_presented.load(std::memory_order_acquire))) return false;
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
    if (batch.cancelled.load(std::memory_order_acquire)) {
      std::shared_lock lock(work.worker.mutex);
      if (!work.time_after_base || !work.worker.CanTimeClosedPhase(batch, work.request_revision)) return {};
    }
    Clock::time_point cuda_complete;
    const auto started = generator.BeginEndpointCheck(submitted, &cuda_complete);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) {
      work.timing->endpoint_enqueued = xefg_stage_timing::Qpc();
    }
#endif
    if (!started.Ok()) return {.error = started};
    const auto phase = submitted.phase;
    auto& progress = batch.phases[phase - 1];
    progress.Enter(ModelStage::VERIFYING, cuda_complete);
    work.worker.NotifyOutput();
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
    const bool live = !batch.cancelled.load(std::memory_order_acquire);
    // A normal B acceptance can overtake the first Run. Learn from the
    // completed result once so the next pair has a real measured duration.
    const bool measure_closed = work.time_after_base && work.worker.CanTimeClosedPhase(batch, work.request_revision);
    if (!live && !measure_closed) return {.certified_phase = true};
    if (!result.duplicate_endpoint) {
      if (work.worker.timing_generation == batch.generation && work.worker.request.revision == work.request_revision) {
        const auto published = Clock::now();
        auto& samples = work.worker.phase_times[phase - 1];
        const auto cuda = static_cast<size_t>(ModelStage::CUDA);
        const auto verifying = static_cast<size_t>(ModelStage::VERIFYING);
        const auto submitted_at = progress.entered[cuda].load(std::memory_order_acquire);
        if (submitted_at != Clock::time_point{}) {
          samples[cuda].Record(Milliseconds(cuda_complete - submitted_at));
        }
        samples[verifying].Record(Milliseconds(published - cuda_complete));
        if (phase == batch.FirstPhase() && !samples[cuda].Durations().empty() && !samples[verifying].Durations().empty()) {
          work.worker.first_phase_timed = true;
        }
      }
      if (!live) return {.certified_phase = true};
      const auto output = generator.OutputSlot(result.output_slot);
      batch.outputs[phase - 1] = {.buffer = output.resource, .footprint = output.footprint};
      batch.ready_values[phase - 1] = result.ready_value;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (work.timing != nullptr) {
        batch.ready_qpc[phase - 1] = xefg_stage_timing::Qpc();
      }
#endif
    }
    if (!live) return {.certified_phase = true};
    auto& phases = (result.duplicate_endpoint ? batch.duplicate_phases : batch.ready_phases);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) {
      work.timing->published = xefg_stage_timing::Qpc();
    }
#endif
    phases.fetch_or(1u << phase, std::memory_order_release);
    work.worker.wake.notify_all();
    work.worker.NotifyOutput();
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
    wait_for_fence(images->model_read_done.Get(), images->last_model_use.load(std::memory_order_acquire));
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
        images->packed_on_copy_queue = (!images->sc_rgb && worker.packed_model_done != nullptr);
        images->model_read_done = (images->packed_on_copy_queue ? worker.packed_model_done : worker.model_done);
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
    if (input_status == S_OK) {
      const auto ready_at = Clock::now();
      for (auto phase = batch.FirstPhase(); phase < batch.EndPhase(); ++phase) {
        batch.phases[phase - 1].Enter(ModelStage::INPUT_READY, ready_at);
      }
      worker.NotifyOutput();
    }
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
          batch.phases[phase - 1].Enter(ModelStage::SUBMITTING);
          worker.NotifyOutput();
          bool time_after_base = false;
          if (phase == batch.FirstPhase()) {
            std::shared_lock timing_lock(worker.mutex);
            time_after_base = !worker.first_phase_timed && worker.timing_generation == batch.generation;
          }
          const auto submitted = generator->SubmitPhase(phase, *bank * vfg::MAX_OUTPUT_SLOTS + phase - 1, run_trace);
          if (submitted) {
            batch.phases[phase - 1].Enter(ModelStage::CUDA);
            worker.RecordSubmittedPhase(batch, phase, revision);
            worker.NotifyOutput();
          }
#if defined(NR_NEXUS_DEV_CONTROL)
          work.submit_end = stamp();
          if (submitted && tracing) {
            batch.submitted_phases.fetch_or(1u << phase, std::memory_order_release);
          }
#endif
          error = submitted.error;
          if (!submitted) break;
          PhaseVerifier::Work check{
              .worker = worker, .batch = batch, .generator = *generator, .submitted = submitted,
              .request_revision = revision, .time_after_base = time_after_base,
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
    worker.NotifyOutput();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) {
      lock.unlock();
      const auto fence = reinterpret_cast<uintptr_t>(images->input_ready.Get());
      for (auto phase = batch.FirstPhase(); phase < batch.EndPhase(); ++phase) {
        const auto& work = phase_work[phase - 1];
        if (phase != batch.FirstPhase() && work.submit_begin == 0) break;
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgDx12Work", TraceLoggingLevel(5),
            TraceLoggingUInt64(batch.generation, "WindowGeneration"), TraceLoggingUInt64(fence, "InputFence"),
            TraceLoggingBool(images->packed_on_copy_queue, "InputPackedOnCopyQueue"),
            TraceLoggingUInt32(batch.early_color_input ? 1u : 0u, "InputReadFromClosedColor"),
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
  const auto description = queue->GetDesc();
  const auto initialize = [&](Recording& recording) {
    auto created = device->CreateCommandAllocator(description.Type, IID_PPV_ARGS(&recording.allocator));
    if (FAILED(created)) return created;
    created = device->CreateCommandList(description.NodeMask, description.Type,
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
  if (display_tail != nullptr) {
    // Async snapshots are immutable COMMON textures until our own read fence
    // retires. Upload packed SDR/HDR10 inputs without contending for the
    // graphics queue used for the complete B. scRGB needs the shader path.
    const D3D12_COMMAND_QUEUE_DESC copy_queue{.Type = D3D12_COMMAND_LIST_TYPE_COPY,
                                             .NodeMask = input_queue_->GetDesc().NodeMask};
    if (SUCCEEDED(worker->device->CreateCommandQueue(&copy_queue, IID_PPV_ARGS(&packed_input_queue_)))) {
      if (SUCCEEDED(packed_model_recordings_.emplace().Initialize(worker->device.Get(), packed_input_queue_.Get()))) {
        worker->packed_model_done = packed_model_recordings_->Fence();
      } else {
        packed_model_recordings_.reset();
        packed_input_queue_.Reset();
      }
    }
  }
  if (sdk_directory != nullptr) worker->sdk_directory = sdk_directory;
  chain_ = chain;
  queue_ = queue;
  timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_MODIFY_STATE | SYNCHRONIZE));
  worker_ = worker;
  chain_->GetHwnd(&hwnd_);
  if (EndResize(space) != WindowResult::READY) return E_FAIL;
  source_knots_.reserve(pacing::MAX_SLOTS + 1);
  planner_thread_ = std::jthread([this](std::stop_token stop) { RunPlanner(stop); });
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
  if (planner_thread_.joinable()) {
    planner_thread_.request_stop();
    planner_thread_.join();
  }
  // Invalidate generation even if the subsequent D3D tail signal fails.
  // SubmitRecording reserves its read lease before executing the work.
  worker_->Stop();
  BeginResize();
  if (FAILED(static_cast<HRESULT>(counters_.sdk_return_code)) && SUCCEEDED(worker_->device->GetDeviceRemovedReason())) {
    display_recordings_.AbandonInFlight();
    model_recordings_.AbandonInFlight();
    if (packed_model_recordings_) packed_model_recordings_->AbandonInFlight();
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
  source_knots_.clear();
  source_to_output_.reset();
  source_to_output_sample_ = 0;
  source_to_output_from_scan_ = false;
  successor_opportunity_.reset();
  next_base_was_pending_.reset();
  requested_slot_.reset();
  held_plan_.reset();
  last_picture_ = {};
  next_held_slot_.reset();
  armed_base_ = 0;
  armed_display_copy_ = 0;
  ++pacing_epoch_;
  source_period_ = {};
  accepted_base_readiness_ = {};
  base_ready_samples_ = {};
  base_copy_ready_samples_ = {};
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
  if (current_settings_.output_fps != settings.output_fps) {
    next_held_slot_.reset();
    requested_slot_.reset();
    held_plan_.reset();
    ++pacing_epoch_;
  }
  current_settings_ = settings;
}

inline void Window::ApplyModelSettings(Settings settings) noexcept {
  settings.output_fps = 0;
  const bool changed = model_settings_ != settings;
  const bool admit = settings.enabled && surface_.SupportsInterpolation();
  std::unique_lock lock(worker_->mutex);
  const bool request_changed = (worker_->request.enabled != admit || (admit && (worker_->request.surface != surface_
                               || worker_->request.model != settings.model)));
  if (changed) {
    worker_->CancelBatches();
    model_history_.reset();
    ++model_generation_;
    model_settings_ = settings;
  }
  if (changed || request_changed) {
    worker_->ResetPhaseTiming(model_generation_);
  }
  if (request_changed) {
    worker_->CancelBatches();
    model_history_.reset();
    worker_->request = {.revision = worker_->request.revision + 1, .surface = surface_,
                        .model = settings.model, .enabled = admit};
    worker_->availability = (admit ? VfgAvailability::WARMING : VfgAvailability::DISABLED);
    worker_->runtime_result = 0;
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
  if (pending_ && pending_->base_readiness.Pending()
      && pending_->base_readiness.value != armed_base_) {
    auto& base = pending_->base_readiness;
    if (SUCCEEDED(base.fence->SetEventOnCompletion(base.value, changed))) {
      armed_base_ = base.value;
    }
  }
  if (pending_ && pending_->copied_to && pending_->base_readiness.display_ready == Clock::time_point{}) {
    const auto copy = pending_->base_readiness.display_copy;
    if (copy != 0 && copy != armed_display_copy_
        && SUCCEEDED(worker_->d3d_done->SetEventOnCompletion(copy, changed))) {
      armed_display_copy_ = copy;
    }
  }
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
    const auto result = WaitForMultipleObjects(2, events, FALSE, INFINITE);
    if (result == WAIT_OBJECT_0 + 1) {
      MeasureDuration(Clock::now() - target, &timer_latency_);
    }
    if (result != WAIT_FAILED) return;
  }
  const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
  if (WaitForSingleObject(changed, static_cast<DWORD>(std::min<int64_t>(milliseconds, INFINITE - 1))) == WAIT_TIMEOUT) {
    MeasureDuration(Clock::now() - target, &timer_latency_);
  }
}

inline void Window::ResetDisplayClock() noexcept {
  source_to_output_sample_ = 0;
  source_to_output_from_scan_ = false;
  last_output_displayed_ = false;
  fixed_clock_ = {};
  last_fixed_slot_.reset();
  next_held_slot_.reset();
  requested_slot_.reset();
  held_plan_.reset();
  refresh_raw_ = 0;
  refresh_ordinal_ = 0;
  refresh_clock_at_ = {};
  refresh_exact_time_.reset();
  refresh_rate_ = {};
  cap_idle_begin_ = {};
  cap_idle_end_ = {};
  ++pacing_epoch_;
  monitor_ = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
  double seed_ms = 0.;
  ComPtr<IDXGIOutput> output;
  DXGI_OUTPUT_DESC monitor{};
  const bool described = SUCCEEDED(chain_->GetContainingOutput(&output)) && SUCCEEDED(output->GetDesc(&monitor));
  if (!described && monitor_ != nullptr) {
    MONITORINFOEXW fallback{};
    fallback.cbSize = sizeof(fallback);
    if (GetMonitorInfoW(monitor_, reinterpret_cast<MONITORINFO*>(&fallback))) {
      std::ranges::copy(fallback.szDevice, monitor.DeviceName);
    }
  }
  if (monitor.DeviceName[0] != L'\0') {
    DEVMODEW mode{.dmSize = sizeof(mode)};
    if (EnumDisplaySettingsW(monitor.DeviceName, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1) {
      seed_ms = 1000. / mode.dmDisplayFrequency;
    }
    try {
      UINT32 path_count = 0, mode_count = 0;
      if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) == ERROR_SUCCESS) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr)
            == ERROR_SUCCESS) {
          for (UINT32 i = 0; i < path_count; ++i) {
            const auto& path = paths[i];
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            name.header.size = sizeof(name);
            name.header.adapterId = path.sourceInfo.adapterId;
            name.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS
                || CompareStringOrdinal(name.viewGdiDeviceName, -1, monitor.DeviceName, -1, TRUE) != CSTR_EQUAL) {
              continue;
            }
            const auto rate = path.targetInfo.refreshRate;
            if (rate.Numerator == 0 || rate.Denominator == 0) continue;
            if (refresh_rate_.Numerator != 0
                && static_cast<uint64_t>(refresh_rate_.Numerator) * rate.Denominator
                    != static_cast<uint64_t>(rate.Numerator) * refresh_rate_.Denominator) {
              refresh_rate_ = {};
              break;
            }
            refresh_rate_ = {rate.Numerator, rate.Denominator};
          }
        }
      }
    } catch (const std::bad_alloc&) {
      refresh_rate_ = {};
    }
    if (refresh_rate_.Numerator != 0) {
      seed_ms = 1000. * refresh_rate_.Denominator / refresh_rate_.Numerator;
    }
  }
  fixed_classifier_.Reset(refresh_rate_.Numerator, refresh_rate_.Denominator);
  variable_refresh_.Reset(current_settings_.multiplier, seed_ms);
}

inline void Window::RunPlanner(std::stop_token stop) noexcept {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG Schedule");
  std::unique_lock lock(planner_mutex_);
  while (planner_wake_.wait(lock, stop, [&] { return planner_request_.has_value(); })) {
    auto request = std::move(*planner_request_);
    planner_request_.reset();
    lock.unlock();
    pacing::Plan plan;
    try {
      std::array<std::array<pacing::SampleHistory, MODEL_STAGE_COUNT - 1>, pacing::MAX_CANDIDATES> following_stages{};
      {
        std::shared_lock samples_lock(worker_->mutex);
        for (size_t i = 0; i < request.slot.candidate_count; ++i) {
          const auto& phase = request.slot.phase_progress[i];
          if (phase.stage == ModelStage::COUNT || phase.generation != worker_->timing_generation
              || (request.slot.ready & (pacing::ReadyMask{1} << i)) != 0) continue;
          auto& forecast = request.forecasts[i];
          forecast.elapsed = request.now - Milliseconds(phase.entered);
          forecast.sampled_at = request.now;
          const auto stage = static_cast<size_t>(phase.stage);
          const auto& samples = worker_->phase_times[request.slot.candidates[i].picture.phase - 1];
          const auto* first_following = samples.data() + stage + 1;
          forecast.stage_samples = samples[stage];
          std::copy(first_following, samples.data() + samples.size(), following_stages[i].begin());
          forecast.following_stages = {following_stages[i].data(), samples.size() - stage - 1};
        }
      }
      const auto input = request.slot.Input(request.multiplier, request.reference);
      const auto worlds = pacing::BuildWorlds({request.forecasts.data(), request.slot.candidate_count},
                                              input.opportunities, request.slot.ready,
                                              request.slot.opportunities[0].time > request.now);
      plan = pacing::Solve(input, worlds.View());
    } catch (const std::bad_alloc&) {
      // The submitting thread continues to evaluate the current opportunity.
    }
    lock.lock();
    if (!stop.stop_requested() && !plan.branches.empty()) {
      planner_result_ = PlanResult{.slot = request.slot, .plan = std::move(plan)};
      SetEvent(worker_->output_changed.get());
    }
  }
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
        base_ready_samples_.Record(Milliseconds(estimated_completion - base->arrival));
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
    // A blocked CPU Present can span most of this bracket after the copy
    // already completed. Only charge time the actual fence was still pending.
    const auto copy_start = std::max(base->display_submitted, base->observed_ready);
    MeasureDuration(base->display_pending - copy_start, &base_copy_gpu_cost_);
    const auto completed_at = base->display_pending + (now - base->display_pending) / 2;
    base_copy_ready_samples_.Record(Milliseconds(completed_at - copy_start));
  }
}

inline HRESULT Window::PrepareBaseCopy(Pending& pending, bool nonblocking) noexcept {
  auto& base = pending.base_readiness;
  if (base.fence != nullptr && !pending.base_dependency_queued) {
    const auto ready = queue_->Wait(base.fence.Get(), base.value);
    if (FAILED(ready)) return ready;
    pending.base_dependency_queued = true;
  }
  uint32_t destination = 0;
  uint64_t last_read = 0;
  const auto begin = Clock::now();
  const auto result = CopyToBackbuffer(pending.base.Get(), pending.base_state, nullptr, nullptr, nonblocking,
                                       &destination, &last_read);
  if (result != S_OK) return result;
  MeasureDuration(Clock::now() - begin, &copy_cost_);
  pending.last_read = last_read;
  pending.copied_to = destination;
  pending.generated_copy.reset();
  base.display_copy = last_read;
  base.display_submitted = Clock::now();
  base.display_pending = {};
  base.display_ready = {};
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) pending.base_prepared_qpc = xefg_stage_timing::Qpc();
#endif
  return S_OK;
}

inline void Window::RefineSourceToOutput(Clock::duration sample, uint64_t source, bool from_scan) noexcept {
  if (sample < Clock::duration{} || source < source_to_output_sample_
      || (source == source_to_output_sample_ && source_to_output_from_scan_ && !from_scan)) return;
  const auto prior = source_to_output_.value_or(sample);
  const auto next = (from_scan && !source_to_output_from_scan_ ? sample : (prior * 3 + sample) / 4);
  source_to_output_ = next;
  source_to_output_sample_ = source;
  source_to_output_from_scan_ = from_scan;
  for (auto& knot : source_knots_) {
    if (!knot.exact_time) knot.exact_time.emplace(pacing::exact::Rational::FromLegacyMilliseconds(knot.time));
    knot.time += Milliseconds(next - prior);
    knot.exact_time = *knot.exact_time + ExactMilliseconds(next - prior);
  }
}

inline void Window::ObserveOutput() noexcept {
  const auto now = Clock::now();
  for (auto& base : accepted_base_readiness_) {
    ObserveBaseReadiness(&base, now);
  }
  DXGI_FRAME_STATISTICS statistics{};
  const auto status = chain_->GetFrameStatistics(&statistics);
  const bool has_clock = (status == S_OK && statistics.SyncQPCTime.QuadPart > 0 && statistics.SyncRefreshCount != 0);
  if (status == DXGI_ERROR_FRAME_STATISTICS_DISJOINT || (!has_clock && fixed_clock_.IsValid())) {
    fixed_clock_ = {};
    last_fixed_slot_.reset();
    refresh_clock_at_ = {};
    refresh_exact_time_.reset();
    fixed_classifier_.Reset(refresh_rate_.Numerator, refresh_rate_.Denominator);
    output_queued_ = false;
    last_output_displayed_ = false;
    ++pacing_epoch_;
  }
  if (!has_clock) return;
  LARGE_INTEGER frequency{}, qpc{};
  if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&qpc)
      || qpc.QuadPart < statistics.SyncQPCTime.QuadPart || frequency.QuadPart <= 0) return;
  const auto observed_at = TimeFromQpc(qpc.QuadPart, frequency.QuadPart);
  const auto clock_sample = TimeFromQpc(statistics.SyncQPCTime.QuadPart, frequency.QuadPart);
  const bool matched_scan = MatchesPresentRefresh(last_output_ordinal_, statistics.PresentCount,
                                                  statistics.PresentRefreshCount, statistics.SyncRefreshCount)
      && InPhysicalPresentInterval(clock_sample, last_output_submit_begin_, observed_at);
  const bool previously_queued = output_queued_;
  const auto feedback = ReadPresentFeedback(last_output_ordinal_, statistics.PresentCount, statistics.PresentRefreshCount);
  output_queued_ = feedback == PresentFeedback::QUEUED;
  last_output_displayed_ |= feedback == PresentFeedback::DISPLAYED;
  const auto refresh_delta = static_cast<int32_t>(statistics.SyncRefreshCount - refresh_raw_);
  const auto preceding_refresh = refresh_clock_at_;
  const bool new_clock = (clock_sample > preceding_refresh && (refresh_delta > 0 || preceding_refresh == Clock::time_point{}));
  if (new_clock) {
    if (refresh_clock_at_ == Clock::time_point{}) {
      refresh_ordinal_ = statistics.SyncRefreshCount;
    } else {
      refresh_ordinal_ += refresh_delta;
    }
    refresh_raw_ = statistics.SyncRefreshCount;
    refresh_clock_at_ = clock_sample;
    refresh_exact_time_ = pacing::exact::FromQpc(statistics.SyncQPCTime.QuadPart, 0, frequency.QuadPart);
  }
  if (new_clock || (matched_scan && last_output_scan_ == Clock::time_point{} && refresh_delta == 0)) {
    const auto fixed = fixed_classifier_.Observe(refresh_ordinal_, Milliseconds(clock_sample), matched_scan);
    if (fixed != fixed_clock_.IsValid()) {
      if (fixed) {
        fixed_clock_.Reset(refresh_ordinal_, Milliseconds(clock_sample),
                            refresh_rate_.Numerator, refresh_rate_.Denominator, output_limit_.target_fps, 0.,
                            refresh_exact_time_);
      } else {
        fixed_clock_ = {};
      }
      last_fixed_slot_.reset();
      next_held_slot_.reset();
      ++pacing_epoch_;
    }
    const bool queue_backed = (refresh_delta == 1 && previously_queued && last_output_submitted_ <= preceding_refresh);
    const bool cap_gap = (cap_idle_end_ > preceding_refresh && cap_idle_begin_ < clock_sample);
    if (new_clock && preceding_refresh != Clock::time_point{} && !fixed
        && pacing::CanObserveVariableRefresh(queue_backed, cap_gap)) {
      variable_refresh_.Observe(Milliseconds(clock_sample - preceding_refresh));
    }
  }

  if (last_output_scan_ != Clock::time_point{} || !matched_scan) return;
  last_output_scan_ = clock_sample;
  if (fixed_clock_.IsValid()) {
    const auto retired_slot = refresh_ordinal_ + (last_output_was_base_ && pacing_sync_ > 1 ? pacing_sync_ - 1 : 0);
    if (!last_fixed_slot_ || *last_fixed_slot_ < retired_slot) {
      last_fixed_slot_ = retired_slot;
    }
  }
  if (!last_output_was_base_) {
    MeasureDuration(last_output_scan_ - last_output_submitted_, &display_cost_);
    return;
  }
  if (!history_) return;
  const auto& base = accepted_base_readiness_[history_->sequence % accepted_base_readiness_.size()];
  if (base.display_ready != Clock::time_point{}) {
    MeasureDuration(last_output_scan_ - std::max(base.display_ready, last_output_submitted_), &base_display_cost_);
  }
  if (!last_base_used_optional_slot_ && history_->source_clock != Clock::time_point{}) {
    RefineSourceToOutput(last_output_scan_ - history_->source_clock, history_->sequence, true);
  }
}

inline Window::PreparedModel Window::PrepareModel(
    const WindowFrameDx12& frame, std::shared_ptr<const SourceTextures> textures,
    const std::atomic_bool* cancelled, const EarlyModelColor* early_color) {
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
    std::unique_lock timing_lock(worker_->mutex);
    worker_->ResetPhaseTiming(model_generation_);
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
        && source.textures->clean != source.textures->complete_base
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
  bool media_full_color = false;
  bool media_clean = false;
  if (previous && frame.media.identified && previous->source.media_clock == frame.media.clock) {
    media_clean = settings.multiplier % 2 == 0 && frame.media.interpolation_ui_known
        && has_scene(current) && has_scene(*previous)
        && (current.textures->media_ui == nullptr || valid_layer(current.textures->media_ui.Get()));
    // Both sources have their complete color from the same stage. An extra
    // scene or GUI snapshot does not change the stage of either complete B.
    media_full_color = !media_clean;
    media = ResolveMediaMidpoint(previous->source.media_due_qpc, media_due,
                                 media_clean && current.textures->media_ui != nullptr);
  }
  if (frame.media.identified && !media) {
    prepared.result = WindowResult::MEDIA_BASE_ONLY;
    return prepared;
  }
  const bool ordinary_layer = !frame.media.identified && current.premultiplied_ui && has_scene(current)
      && valid_layer(current.textures->ui.Get()) && (!previous || (previous->premultiplied_ui && has_scene(*previous)
          && valid_layer(previous->textures->ui.Get())));
  const bool clean = ordinary_layer || media_clean;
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
  auto& recordings = (images->packed_on_copy_queue ? *packed_model_recordings_ : model_recordings_);
  auto* input_queue = (images->packed_on_copy_queue ? packed_input_queue_.Get() : input_queue_.Get());
  const auto pack = [&](const ModelSource& model, uint32_t index) -> HRESULT {
    const auto* borrowed = (&model == &current && !clean && images->packed_on_copy_queue ? early_color : nullptr);
    auto* color = (borrowed != nullptr ? borrowed->image.Get()
                                      : clean ? model.textures->clean.Get() : model.textures->complete_base.Get());
    const auto state = (clean ? model.scene_state : D3D12_RESOURCE_STATE_COMMON);
    auto* producer = (borrowed != nullptr ? borrowed->producer.Get() : model.textures->producer.Get());
    const auto value = (borrowed != nullptr ? borrowed->value : clean ? model.textures->clean_value : model.textures->full_value);
    HRESULT result = S_OK;
    auto* recording = recordings.Start(true, &result);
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
    result = input_queue->Wait(producer, value);
    if (FAILED(result)) {
      recording->commands->Close();
      recording->color_binding.DiscardRecording();
      return result;
    }
    result = recordings.Submit(recording);
    if (SUCCEEDED(result)) {
      prepared.read_fence = recordings.Fence();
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
  if (FAILED(input_queue->Signal(images->input_ready.Get(), input_value))) {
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
  batch->media_full_color = media_full_color;
  batch->early_color_input = (early_color != nullptr && !clean && images->packed_on_copy_queue);
  const auto queued = Clock::now();
  for (auto phase = batch->FirstPhase(); phase < batch->EndPhase(); ++phase) {
    batch->phases[phase - 1].Enter(ModelStage::QUEUED, queued);
  }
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
    worker_->NotifyOutput();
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
      receipt->first_read_fence = direct.read_fence;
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
  auto source_clock = now;
  if (history_ && history_->source_clock != Clock::time_point{} && now > history_->arrival) {
    const auto interval = now - history_->arrival;
    source_clock = history_->source_clock + std::max(Clock::duration{1}, interval - history_->late_pacing_time);
  }
  pending.source = {.epoch = frame.source_epoch, .sequence = frame.source_sequence,
                    .color_version = frame.color_version, .layered = model.layered, .arrival = now,
                    .late_pacing_time = intake_wait, .source_clock = source_clock};
  if (successor_opportunity_ && successor_opportunity_->first == frame.source_sequence) {
    pending.first_base_opportunity = successor_opportunity_->second;
    successor_opportunity_.reset();
  }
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
  if (reason == InterpolationEnd::BASE_PRESENTED) batch.base_presented.store(true, std::memory_order_release);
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
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
      // A blocking Present can return after the opportunity it consumed.
      // Its wall time is not all pre-scan work for the following picture.
      MeasureDuration(returned - called, &submit_cost_);
    }
    last_output_submit_begin_ = called;
    last_output_submitted_ = returned;
    last_output_ordinal_ = ordinal;
    last_output_scan_ = {};
    last_output_was_base_ = phase == 0;
    output_queued_ = false;
    last_output_displayed_ = false;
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
        TraceLoggingUInt32(pending.reachable_phases, "ReachablePhaseMask"),
        TraceLoggingBool(pending.reachable_base, "ReachableBase"),
        TraceLoggingBool(pending.used_rolling_plan, "UsedRollingPlan"),
        TraceLoggingBool(pending.fixed_opportunity, "FixedOpportunity"),
        TraceLoggingBool(pending.observed_cadence, "ObservedCadence"),
        TraceLoggingUInt32(pending.optional_holds, "OptionalHoldCount"),
        TraceLoggingBool(pending.first_base_opportunity.has_value(), "HasBaseFirstOpportunity"),
        TraceLoggingInt64(pending.first_base_opportunity
                              ? static_cast<int64_t>(1000. * (pending.first_base_opportunity->time
                                                             - Milliseconds(pending.source.arrival)))
                              : 0, "BaseFirstOpportunityFromArrivalUs"),
        TraceLoggingInt64(pending.opportunity_us, "OpportunityFromArrivalUs"),
        TraceLoggingInt64(pending.opportunity_width_us, "OpportunityWidthUs"),
        TraceLoggingInt64(pending.natural_base_us, "NaturalBaseFromArrivalUs"),
        TraceLoggingUInt32(pending.remaining_at_close, "RemainingPhaseMaskAtClose"),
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

inline HRESULT Window::Present(UINT sync, UINT flags, WindowReceiptDx12* receipt, bool* base_attempted,
                               const Backpressure* backpressure) noexcept {
  if (base_attempted != nullptr) *base_attempted = false;
  if ((flags & DXGI_PRESENT_TEST) != 0) return Test(sync, flags);
  if (!pending_ || pending_->base == nullptr || receipt == nullptr) return DXGI_ERROR_INVALID_CALL;
#if defined(NR_NEXUS_DEV_CONTROL)
  present_flags_ = flags;
#endif
  auto& pending = *pending_;
  const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  const UINT generated_flags = DXGI_PRESENT_DO_NOT_WAIT | (flags & DXGI_PRESENT_ALLOW_TEARING);
  const auto cancelled = [&] {
    return (backpressure != nullptr && backpressure->Cancelled())
        || (pending.batch != nullptr && pending.batch->cancelled.load(std::memory_order_acquire));
  };
  const auto base_copy_failed = [&](HRESULT result) {
    if (!pending.async_intake && result != DXGI_ERROR_WAS_STILL_DRAWING) {
      CloseInterpolation(pending, InterpolationEnd::BASE_FAILED);
      pending_.reset();
      ResetHistory();
    }
    PublishStatus();
    return result;
  };
  if (pacing_sync_ != sync || (hwnd_ != nullptr && MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST) != monitor_)) {
    pacing_sync_ = sync;
    ResetDisplayClock();
  }

  std::optional<OpportunityWake> waited_opportunity;
  for (;;) {
    ApplySettings(settings_());
    const auto cap = (current_settings_.enabled && counters_.enabled && surface_.SupportsInterpolation() && !cancelled()
                          ? current_settings_.output_fps : 0u);
    if (cap != output_limit_.target_fps) {
      output_limit_ = {.target_fps = cap, .owner = (cap != 0 ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED)};
      last_output_budget_wait_ = {};
      if (fixed_clock_.IsValid()) {
        const auto phase = fixed_clock_.PhaseAt(refresh_ordinal_);
        fixed_clock_.Reset(refresh_ordinal_, Milliseconds(refresh_clock_at_),
                            refresh_rate_.Numerator, refresh_rate_.Denominator, cap, phase,
                            refresh_exact_time_);
      }
      next_held_slot_.reset();
      requested_slot_.reset();
      held_plan_.reset();
      ++pacing_epoch_;
    }
    ObserveOutput();
    const auto sampled = Clock::now();
    const auto wake = std::exchange(waited_opportunity, std::nullopt);
    const auto now = Milliseconds(sampled);
    ObserveBaseReadiness(&pending.base_readiness, sampled);
    const bool full_base_ready = !pending.base_readiness.Pending() && pending.base_readiness.completed != UINT64_MAX;
    const bool active_pair = (pending.batch != nullptr && !pending.interpolation_closed && !cancelled()
                              && pending.next_phase < pending.batch->EndPhase());
    const bool prior_picture = (last_picture_.source != 0 && last_output_displayed_);
    const bool retained_picture = (prior_picture && counters_.enabled && !cancelled()
        && (!last_picture_.IsBase() || next_base_was_pending_ == pending.source.sequence));
    const bool planning = ((active_pair || retained_picture) && pending.source.sequence != 0);
    const auto multiplier = active_pair ? pending.batch->multiplier : current_settings_.multiplier;

    const double cap_period = (cap != 0 ? 1000. / cap : 0.);
    const double refresh_period = variable_refresh_.PeriodMs();
    const double source_step = Milliseconds(source_period_) / std::max(current_settings_.multiplier, 1u);
    const double display_period = (refresh_period > 0. ? refresh_period
                                    : source_step > 0. ? source_step : 1.);
    const double copy_submit = Milliseconds(copy_cost_ + submit_cost_ + base_copy_gpu_cost_);
    const double period = std::max(display_period, cap_period);
    const auto budget_floor = (cap != 0 && last_output_submitted_ != Clock::time_point{}
                                   ? Milliseconds(last_output_submitted_) + cap_period : now);
    double physical_submit_at = now;
    double submit_at = std::max(now, budget_floor);
    std::optional<int64_t> fixed_slot;
    bool fixed_budget_wait = false;
    const bool use_fixed = (fixed_clock_.IsValid() && !cancelled() && (planning || cap != 0));
    const double lead = copy_submit + (use_fixed ? 0. : Milliseconds(display_cost_));
    const double base_tail = copy_submit + (use_fixed ? 0. : Milliseconds(base_display_cost_));
    const double continuous_lead = std::max(lead, base_tail);
    const double wake_latency = Milliseconds(timer_latency_);
    double first = submit_at + continuous_lead;
    if (use_fixed) {
      auto physical_slot = fixed_clock_.FirstAtOrAfter(now);
      if (physical_slot && last_fixed_slot_ && *physical_slot <= *last_fixed_slot_) {
        physical_slot = *last_fixed_slot_ + 1;
      }
      if (physical_slot) {
        fixed_slot = (fixed_clock_.Allowed(*physical_slot) ? physical_slot : fixed_clock_.NextAllowed(*physical_slot));
      }
      if (fixed_slot && physical_slot) {
        fixed_budget_wait = (*fixed_slot > *physical_slot);
        first = fixed_clock_.TimeOf(*fixed_slot);
        submit_at = pacing::FixedDecisionAt(first, fixed_clock_.PeriodMs(), continuous_lead, wake_latency);
      }
    } else {
      if (last_output_submitted_ != Clock::time_point{} && (!last_output_was_base_ || output_queued_)) {
        // A later acceptance can replace a queued predecessor on the same scan.
        // Use same-chain feedback when present, otherwise the causal period estimate.
        const auto distinct_from = Milliseconds(last_output_submitted_) + display_period;
        physical_submit_at = std::max(physical_submit_at, distinct_from);
        if (last_output_scan_ != Clock::time_point{}) {
          physical_submit_at = std::max(physical_submit_at, Milliseconds(last_output_scan_));
        }
      }
      submit_at = std::max(budget_floor, physical_submit_at);
      first = submit_at + continuous_lead;
      if (next_held_slot_ && first < next_held_slot_->time) {
        first = next_held_slot_->time;
        submit_at = std::max(submit_at, first - continuous_lead);
      }
    }

    const double opportunity_submit_at = submit_at;
    const bool output_budget_wait = (cap != 0 && (fixed_slot ? fixed_budget_wait : budget_floor > physical_submit_at));
#if defined(NR_NEXUS_DEV_CONTROL)
    pending.fixed_opportunity = fixed_slot.has_value();
    pending.observed_cadence = fixed_slot.has_value() || variable_refresh_.HasObservations();
#endif
    auto& batch = pending.batch;
    const auto* next = (backpressure != nullptr ? backpressure->queued_base.load(std::memory_order_acquire) : nullptr);
    if (next != nullptr && (next->epoch != pending.source.epoch || next->sequence != pending.source.sequence + 1)) {
      next = nullptr;
    }
    uint32_t phase = 0;
    bool hold = false;
    bool base_reachable = false;
    PlannedSlot slot{};
    if (planning) {
      slot.generation = pacing_epoch_;
      slot.fixed_grid = fixed_slot.has_value();
      slot.observed_revision = worker_->output_revision.load(std::memory_order_acquire);
      slot.last = last_picture_;
      slot.next_base_was_pending = next_base_was_pending_;
      slot.last_can_be_kept = prior_picture;
      slot.slot_count = multiplier + 1 + (next != nullptr ? 2 : 1);
      auto following = fixed_slot;
      double time = first;
      const auto exact_now = ExactMilliseconds(sampled.time_since_epoch());
      const auto exact_display_period = pacing::exact::Rational::FromLegacyMilliseconds(display_period);
      const auto exact_cap_period = (cap != 0 ? pacing::exact::Rational(1000, cap) : pacing::exact::Rational{});
      const auto exact_period = std::max(exact_display_period, exact_cap_period);
      auto exact_first = exact_now + pacing::exact::Rational::FromLegacyMilliseconds(continuous_lead);
      if (fixed_slot) {
        exact_first = fixed_clock_.ExactTimeOf(*fixed_slot);
      } else if (next_held_slot_ && first == next_held_slot_->time) {
        exact_first = next_held_slot_->exact;
      } else if (first > now + continuous_lead) {
        auto floor = ExactMilliseconds(last_output_submitted_.time_since_epoch())
            + (budget_floor >= physical_submit_at ? exact_cap_period : exact_display_period);
        if (physical_submit_at > budget_floor && physical_submit_at == Milliseconds(last_output_scan_)) {
          floor = ExactMilliseconds(last_output_scan_.time_since_epoch());
        }
        exact_first = floor + pacing::exact::Rational::FromLegacyMilliseconds(continuous_lead);
      }
      auto exact_time = exact_first;
      for (size_t j = 0; j < slot.slot_count; ++j) {
        double end = time + period;
        auto exact_end = exact_time + exact_period;
        if (following) {
          following = fixed_clock_.NextAllowed(*following);
          if (following) {
            end = fixed_clock_.TimeOf(*following);
            exact_end = fixed_clock_.ExactTimeOf(*following);
          }
        }
        slot.opportunities[j] = {.time = time, .width = fixed_slot ? end - time : period,
                                 .exact_time = exact_time, .exact_width = exact_end - exact_time};
        time = end;
        exact_time = std::move(exact_end);
      }

      const auto current_source = pending.source.source_clock;
      const auto natural_delay = source_to_output_.value_or(Clock::duration{});
      const auto* current_media = (batch != nullptr && batch->media ? &*batch->media : nullptr);
      const auto media_due = (current_media != nullptr ? std::optional(Milliseconds(current_media->base_due)) : std::nullopt);
      const auto current_natural = current_source + natural_delay;

      auto next_clock = current_source;
      bool next_ready = false;
      if (next != nullptr) {
        const auto interval = std::max(Clock::duration{1}, next->arrival - pending.source.arrival);
        next_clock += std::max(Clock::duration{1}, interval - pending.source.late_pacing_time);
        const auto completed = backpressure->snapshots->GetCompletedValue();
        next_ready = (completed != UINT64_MAX && completed >= next->value);
      }

      std::array<pacing::CandidateForecast, pacing::MAX_CANDIDATES> forecasts{};
      const auto writable_buffer = chain_->GetCurrentBackBufferIndex();
      const bool base_staged = (pending.copied_to == writable_buffer);
      const auto& base_copy = pending.base_readiness;
      const bool base_copy_pending = (base_staged && base_copy.display_copy != 0
                                      && base_copy.display_ready == Clock::time_point{});
      const auto writable_at = (fixed_slot ? std::optional(first - fixed_clock_.PeriodMs()) : std::nullopt);
      const auto append_pair = [&](uint64_t source, Clock::time_point nominal, uint32_t from, uint32_t failed,
                                   const std::shared_ptr<Batch>& model, const std::shared_ptr<Images>& images,
                                    bool base_readable, Clock::time_point arrived, std::optional<SlotTime> base_opportunity) {
        const auto push = [&](uint32_t index, Clock::time_point prefer, const std::optional<SlotTime>& earliest,
                              pacing::CandidateForecast forecast) {
          const size_t i = slot.candidate_count++;
          if (pacing::CanReach(forecast, first)) {
            slot.ready |= pacing::ReadyMask{1} << i;
          }
          slot.candidates[i] = {.picture = {source, index}, .nominal = Milliseconds(prefer),
                                .first_base_opportunity = (earliest ? std::optional(earliest->time) : std::nullopt),
                                .exact_nominal = ExactMilliseconds(prefer.time_since_epoch()),
                                .exact_first_base_opportunity = (earliest ? std::optional(earliest->exact) : std::nullopt)};
          forecasts[i] = std::move(forecast);
        };
        if (model != nullptr && !model->cancelled.load(std::memory_order_acquire)) {
          const auto complete = images->image_ready->GetCompletedValue();
          const auto ready = model->ready_phases.load(std::memory_order_acquire);
          const auto unusable = failed | model->duplicate_phases.load(std::memory_order_acquire);
          for (auto k = from; k < model->EndPhase(); ++k) {
            if ((unusable & (1u << k)) != 0) continue;
            const bool readable = ((ready & (1u << k)) != 0 && complete != UINT64_MAX
                                   && model->ready_values[k - 1] != 0 && model->ready_values[k - 1] <= complete);
            if (!readable && (model->finished.load(std::memory_order_acquire) || complete == UINT64_MAX)) continue;
            const auto phase_due = (model->media ? std::optional(Milliseconds(model->media->PhaseDue(k, model->multiplier)))
                                                 : std::nullopt);
            const auto media_end = (model->media ? std::optional(Milliseconds(model->media->base_due)) : std::nullopt);
            if (!readable) {
              const auto& progress = model->phases[k - 1];
              for (size_t stage = MODEL_STAGE_COUNT; stage-- > 0;) {
                const auto entered = progress.entered[stage].load(std::memory_order_acquire);
                if (entered == Clock::time_point{} || entered > sampled) continue;
                slot.phase_progress[slot.candidate_count] = {model->generation, static_cast<ModelStage>(stage), entered};
                break;
              }
            }
            const bool prepared = (source == pending.source.sequence && pending.generated_copy
                                   && pending.generated_copy->phase == k
                                   && pending.generated_copy->destination == writable_buffer);
            const auto remaining = (prepared ? std::max(0., lead - Milliseconds(copy_cost_)) : lead);
            push(k, nominal, {}, {.sampled_at = now, .copy_tail = remaining,
                 .ready_at = (readable ? std::optional(now) : std::nullopt),
                  .writable_at = writable_at, .not_before = phase_due, .expires_before = media_end});
          }
        }
        const auto not_before = (model != nullptr && model->media
                                     ? std::optional(Milliseconds(model->media->base_due)) : std::nullopt);
        const bool staged = (source == pending.source.sequence && base_staged);
        const bool waiting_copy = (staged && base_copy_pending);
        const auto remaining = (staged
             ? Milliseconds(submit_cost_ + (fixed_slot ? Clock::duration{} : base_display_cost_))
            : base_tail);
        const auto stage_started_at = (waiting_copy ? std::max(base_copy.display_submitted, base_copy.observed_ready) : arrived);
        const pacing::CandidateForecast base{.stage_samples = (waiting_copy ? base_copy_ready_samples_ : base_ready_samples_),
             .sampled_at = now, .elapsed = Milliseconds(sampled - stage_started_at), .copy_tail = remaining,
             .ready_at = (base_readable && !waiting_copy ? std::optional(now) : std::nullopt),
            .writable_at = writable_at, .not_before = not_before};
        if (submit_at <= now && !base_opportunity && pacing::CanReach(base, first)) {
          if (source == pending.source.sequence) {
            base_opportunity = pending.first_base_opportunity.emplace(SlotTime{first, exact_first});
          } else if (pending.first_base_opportunity && pending.first_base_opportunity->exact < exact_first) {
            base_opportunity = SlotTime{first, exact_first};
            successor_opportunity_.emplace(source, *base_opportunity);
          }
        }
        push(pacing::BASE_PHASE, model != nullptr && model->media ? model->media->base_due : nominal, base_opportunity, base);
      };
      append_pair(pending.source.sequence, current_natural, pending.next_phase, pending.failed_phases,
                  batch, pending.images, full_base_ready, pending.source.arrival, pending.first_base_opportunity);
      base_reachable = (slot.ready & (pacing::ReadyMask{1} << (slot.candidate_count - 1))) != 0;
      if (next != nullptr) {
        const auto* prepared = (next->model_ready->load(std::memory_order_acquire) ? next->model : nullptr);
         const auto next_batch = (prepared != nullptr && (batch == nullptr || prepared->generation == batch->generation)
                                     && prepared->batch != nullptr
                                     && prepared->batch->reference_sequence == pending.source.sequence
                                    ? prepared->batch : nullptr);
        const auto next_nominal = next_clock + natural_delay;
        append_pair(next->sequence, next_nominal, (next_batch == nullptr ? 1u : next_batch->FirstPhase()), 0,
                    next_batch, (next_batch == nullptr ? nullptr : prepared->images), next_ready, next->arrival,
                    (successor_opportunity_ ? std::optional(successor_opportunity_->second) : std::nullopt));
      }

      const auto add_knot = [&](uint64_t source, Clock::time_point at) {
        if (source_knots_.empty() || source_knots_.back().source < source) {
          try {
            source_knots_.push_back({Milliseconds(at), source, ExactMilliseconds(at.time_since_epoch())});
          } catch (const std::bad_alloc&) {
            // An accepted B still belongs to this output even without a forecast.
          }
        }
      };
      if (source_knots_.empty() && history_) {
        add_knot(history_->sequence, history_->source_clock + natural_delay);
      }
      add_knot(pending.source.sequence, current_natural);
      if (next != nullptr) {
        add_knot(next->sequence, next_clock + natural_delay);
      }
        const auto future = std::upper_bound(source_knots_.begin(), source_knots_.end(), exact_first,
                                             [](const auto& t, const auto& knot) { return t < *knot.exact_time; });
      if (future != source_knots_.begin()) {
        source_knots_.erase(source_knots_.begin(), future - 1);
      }
      std::array<pacing::SourceKnot, 2> media_reference{};
      std::span<const pacing::SourceKnot> reference = source_knots_;
      if (current_media != nullptr) {
        media_reference = {{{Milliseconds(current_media->previous_due), batch->reference_sequence,
                             pacing::exact::FromQpc(current_media->previous_qpc, 0, current_media->frequency)},
                            {*media_due, pending.source.sequence,
                             pacing::exact::FromQpc(current_media->current_qpc, 0, current_media->frequency)}}};
        reference = media_reference;
      }

      pacing::ReadyDecision decision;
      bool from_plan = false;
      std::optional<PlanResult> proposal;
      const auto use_plan = [&](PlanResult* result) {
        if (!result->slot.Matches(slot, result->step, wake, now)) return false;
        const auto step = result->step;
        const pacing::Branch* projected = nullptr;
        if (result->ready_branch) {
          if (result->ready_branch->ready[step] != slot.ready) return false;
          projected = &*result->ready_branch;
        } else {
          auto& branches = result->plan.branches;
          std::erase_if(branches, [&](const auto& branch) { return branch.ready[step] != slot.ready; });
          if (branches.empty()) return false;
          projected = &branches.front();
          for (const auto& branch : branches) {
            if (branch.actions[step] != projected->actions[step] || branch.hold_kinds[step] != projected->hold_kinds[step]) {
              return false;
            }
          }
        }
        if (nonblocking && projected->actions[step] == pacing::HOLD) return false;
        for (size_t i = 0; i < slot.candidate_count; ++i) {
          auto& candidate = result->slot.candidates[i];
          if (!candidate.exact_first_base_opportunity && slot.candidates[i].exact_first_base_opportunity) {
            candidate.first_base_opportunity = slot.candidates[i].first_base_opportunity;
            candidate.exact_first_base_opportunity = slot.candidates[i].exact_first_base_opportunity;
          }
        }
        decision = {.action = projected->actions[step], .hold_kind = projected->hold_kinds[step],
                    .slot_count = result->slot.slot_count - step};
        return true;
      };
      if (!held_plan_ && submit_at <= now) {
        std::unique_lock lock(planner_mutex_, std::try_to_lock);
        if (lock.owns_lock() && planner_result_ && use_plan(&*planner_result_)) {
          proposal = std::exchange(planner_result_, std::nullopt);
          from_plan = true;
        }
      }
      if (held_plan_ && submit_at <= now) {
        if (use_plan(&*held_plan_)) {
          proposal = std::exchange(held_plan_, std::nullopt);
          from_plan = true;
        } else {
          held_plan_.reset();
        }
      }
      if (!from_plan && !held_plan_ && (submit_at > now || !full_base_ready)) {
        const bool requested = (requested_slot_ && requested_slot_->Matches(slot, 0)
                                && requested_slot_->ready == slot.ready
                                && requested_slot_->observed_revision == slot.observed_revision);
        if (!requested) {
          std::unique_lock lock(planner_mutex_, std::try_to_lock);
          if (lock.owns_lock()) {
            try {
              planner_request_ = PlanRequest{.slot = slot, .multiplier = multiplier, .now = now,
                  .reference = {reference.begin(), reference.end()},
                   .forecasts = forecasts};
              requested_slot_ = slot;
              planner_wake_.notify_one();
            } catch (const std::bad_alloc&) {
              // The immediate choice below does not depend on planner storage.
            }
          }
        }
      }
      if (!from_plan) {
        const auto immediate = slot.Input(multiplier, reference);
        pacing::Branch ready_branch;
        std::array<pacing::ReadyMask, 4> confirmed{};
        std::span<const pacing::ReadyMask> confirmed_slots;
        if (current_media != nullptr) {
          const auto count = std::min(confirmed.size(), slot.slot_count);
          confirmed[0] = slot.ready;
          for (size_t i = 1; i < count; ++i) {
            for (size_t c = 0; c < slot.candidate_count; ++c) {
              const auto bit = pacing::ReadyMask{1} << c;
              if ((slot.ready & bit) && pacing::CanReach(forecasts[c], slot.opportunities[i].time)) confirmed[i] |= bit;
            }
          }
          confirmed_slots = {confirmed.data(), count};
        }
        decision = pacing::ChooseReadyDecision(immediate, slot.ready, &ready_branch, !nonblocking, confirmed_slots);
        if (decision.hold_kind == pacing::HoldKind::WAIT_FOR_NEW_PHASE) {
          proposal = PlanResult{.slot = slot, .ready_branch = ready_branch};
          proposal->slot.slot_count = decision.slot_count;
        }
      }

      const auto action = decision.action;
      const bool legal = (action != pacing::HOLD && action < slot.candidate_count
                          && (slot.ready & (pacing::ReadyMask{1} << action)) != 0
                          && slot.candidates[action].picture.source == pending.source.sequence);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        pending.reachable_phases = 0;
        pending.reachable_base = base_reachable;
        for (size_t i = 0; i < slot.candidate_count; ++i) {
          const auto picture = slot.candidates[i].picture;
          if (picture.source != pending.source.sequence || (slot.ready & (pacing::ReadyMask{1} << i)) == 0) continue;
          if (!picture.IsBase()) {
            pending.reachable_phases |= 1u << picture.phase;
          }
        }
        pending.opportunity_us = static_cast<int64_t>(1000. * (first - Milliseconds(pending.source.arrival)));
        pending.opportunity_width_us = static_cast<int64_t>(1000. * slot.opportunities[0].width);
        pending.natural_base_us = static_cast<int64_t>(1000. * (media_due.value_or(Milliseconds(current_natural))
                                                               - Milliseconds(pending.source.arrival)));
        pending.used_rolling_plan = from_plan;
      }
#endif
      if (legal && !slot.candidates[action].picture.IsBase()) {
        phase = slot.candidates[action].picture.phase;
      } else if (action == pacing::HOLD && base_reachable && decision.slot_count > 1
                 && decision.hold_kind == pacing::HoldKind::WAIT_FOR_NEW_PHASE && proposal) {
        hold = true;
        held_plan_ = std::move(proposal);
      } else if (action == pacing::HOLD && base_reachable && decision.hold_kind == pacing::HoldKind::KEEP_VISIBLE) {
        hold = true;
      }
      if (!legal && !hold && !full_base_ready && pending.base_readiness.Pending() && submit_at <= now) {
        if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
        WaitForTarget(sampled + std::chrono::milliseconds(1), backpressure);
        continue;
      }
      if (!legal && !hold && media_due && first < *media_due) {
        auto next_media_time = *media_due - base_tail;
        for (size_t c = 0; c < slot.candidate_count; ++c) {
          const auto picture = slot.candidates[c].picture;
          const auto& forecast = forecasts[c];
          if (picture.source == pending.source.sequence && !picture.IsBase() && forecast.not_before
              && *forecast.not_before > first) {
            next_media_time = std::min(next_media_time, *forecast.not_before - forecast.copy_tail);
          }
        }
        submit_at = std::max(submit_at, next_media_time);
      }
      if (!legal && !hold && fixed_slot && full_base_ready && !media_due && !cancelled()) {
        if (!base_staged && submit_at <= now) {
          // Start the owed B's copy on the real writable buffer when its
          // remaining work spans a refresh. This does not spend a slot.
          const auto result = PrepareBaseCopy(pending, true);
          if (result == S_OK) continue;
          if (result != DXGI_ERROR_WAS_STILL_DRAWING && result != S_FALSE) return base_copy_failed(result);
        }
        if (!base_staged || base_copy_pending) {
          if (base_copy_pending && worker_->d3d_done->GetCompletedValue() == UINT64_MAX) {
            return base_copy_failed(DXGI_ERROR_DEVICE_REMOVED);
          }
          submit_at = std::max(submit_at, pacing::FixedDecisionAt(slot.opportunities[1].time, fixed_clock_.PeriodMs(),
                                                                 continuous_lead, wake_latency));
        }
      }
      if (action != pacing::HOLD && !legal) {
        held_plan_.reset();
      }
    }

    if (cancelled() || settings_() != current_settings_) {
      if (settings_() != current_settings_) continue;
      phase = 0;
      hold = false;
      // Drain may still need the application's real DXGI interval.
      submit_at = now;
      fixed_slot.reset();
      held_plan_.reset();
    }
    if (submit_at > now) {
      if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
      const auto target = TimeAt(submit_at);
      if (output_budget_wait && last_output_budget_wait_ != target) {
        last_output_budget_wait_ = target;
        ++output_limit_.software_waits;
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        const auto delta = std::chrono::duration_cast<std::chrono::microseconds>(target - pending.source.arrival).count();
        if (phase == 0) {
          pending.base_target_us = delta;
        } else {
          pending.phase_target_us = delta;
        }
      }
#endif
      WaitForTarget(target, backpressure);
      if (planning && !fixed_slot && submit_at == opportunity_submit_at) {
        waited_opportunity = OpportunityWake{first, submit_at};
      }
      if (output_budget_wait && !output_queued_) {
        cap_idle_begin_ = sampled;
        cap_idle_end_ = std::min(Clock::now(), target);
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        if (phase == 0) pending.base_wait_us += std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now() - sampled).count();
        if (batch != nullptr) {
          batch->wait_wake_qpc = xefg_stage_timing::Qpc();
          batch->wait_phase = phase;
        }
      }
#endif
      continue;
    }
    if (hold) {
      pending.used_optional_slot = true;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) ++pending.optional_holds;
#endif
      if (fixed_slot) last_fixed_slot_ = fixed_slot;
      const auto& next_slot = (held_plan_ ? held_plan_->slot.opportunities[++held_plan_->step] : slot.opportunities[1]);
      next_held_slot_ = SlotTime{next_slot.time, *next_slot.exact_time};
      const auto resume_at = (fixed_slot ? pacing::FixedDecisionAt(next_slot.time, fixed_clock_.PeriodMs(),
                                                                   continuous_lead, wake_latency)
                                          : next_slot.time - continuous_lead);
      const auto target = TimeAt(resume_at);
      WaitForTarget(target, backpressure);
      if (!fixed_slot) waited_opportunity = OpportunityWake{next_slot.time, resume_at};
      continue;
    }

    // The plan only proposes one action. Acquire the real backbuffer and
    // retain an already issued copy if DXGI could not accept it yet.
    auto current = chain_->GetCurrentBackBufferIndex();
    requested_slot_.reset();
    held_plan_.reset();
    next_held_slot_.reset();
    if (phase != 0) {
#if defined(NR_NEXUS_DEV_CONTROL)
      pending.considered_phases |= 1u << phase;
#endif
      if (!pending.generated_copy || pending.generated_copy->phase != phase
          || pending.generated_copy->destination != current) {
        auto* gui = (batch->overlay == nullptr ? nullptr
                     : batch->media ? batch->overlay->media_ui.Get() : batch->overlay->ui.Get());
        GeneratedCopy copy{.phase = phase};
        const auto start = Clock::now();
        const auto result = CopyToBackbuffer(nullptr, D3D12_RESOURCE_STATE_COMMON, &batch->outputs[phase - 1], gui, true,
                                             &copy.destination, &copy.read_done);
        if (result == S_OK) {
          MeasureDuration(Clock::now() - start, &copy_cost_);
          pending.generated_copy = copy;
        } else {
          if (result != DXGI_ERROR_WAS_STILL_DRAWING && result != S_FALSE) {
            pending.failed_phases |= 1u << phase;
            continue;
          }
          if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
          WaitForTarget(Clock::now() + std::chrono::milliseconds(1), backpressure);
          continue;
        }
      }
      if (cancelled() || settings_() != current_settings_) continue;
      if (fixed_slot && Milliseconds(Clock::now()) + Milliseconds(submit_cost_) > first) {
        last_fixed_slot_ = fixed_slot;
        continue;
      }
      const auto copy = *pending.generated_copy;
      const auto result = PresentPhysical(pending, (sync > 0 ? 1u : 0u), generated_flags,
                                          phase, copy.destination, copy.read_done);
      if (result == S_OK) {
        last_fixed_slot_ = fixed_slot;
        last_picture_ = {pending.source.sequence, phase};
        next_base_was_pending_.reset();
        pending.used_optional_slot |= base_reachable;
        pending.next_phase = phase + 1;
        pending.generated_copy.reset();
        ++generated_presents_;
        ++counters_.generated_callbacks;
#if defined(NR_NEXUS_DEV_CONTROL)
        batch->accepted_phases |= 1u << phase;
#endif
      } else if (result == DXGI_ERROR_WAS_STILL_DRAWING || result == S_FALSE) {
#if defined(NR_NEXUS_DEV_CONTROL)
        batch->busy_phases |= 1u << phase;
#endif
        if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
        WaitForTarget(Clock::now() + std::chrono::milliseconds(1), backpressure);
      } else {
        pending.failed_phases |= 1u << phase;
      }
      continue;
    }

    if (pending.copied_to != current) {
      const auto copy = PrepareBaseCopy(pending, nonblocking);
      if (copy != S_OK) return base_copy_failed(copy);
      current = *pending.copied_to;
    }
    if (pending.last_read != 0) {
      receipt->first_read_fence = worker_->d3d_done.Get();
      receipt->first_read_value = pending.last_read;
    }
    if (base_attempted != nullptr) *base_attempted = true;
    const auto result = PresentPhysical(pending, sync, flags, 0, current, pending.last_read);
    ObserveBaseReadiness(&pending.base_readiness, Clock::now());
    counters_.last_present_result = result;
    if (result == S_OK) {
      last_fixed_slot_ = fixed_slot;
      if (last_fixed_slot_ && sync > 1) *last_fixed_slot_ += sync - 1;
      last_picture_ = {pending.source.sequence, pacing::BASE_PHASE};
      next_base_was_pending_.reset();
      const auto* successor = (backpressure != nullptr ? backpressure->queued_base.load(std::memory_order_acquire) : nullptr);
      if (successor != nullptr && successor->epoch == pending.source.epoch && successor->sequence == pending.source.sequence + 1
          && successor->accepted <= last_output_submitted_) {
        next_base_was_pending_ = successor->sequence;
      }
      last_base_used_optional_slot_ = pending.used_optional_slot
          || (pending.first_base_opportunity && first > pending.first_base_opportunity->time);
      if (pending.source.sequence != 0 && !last_base_used_optional_slot_) {
        if (pending.first_base_opportunity) {
          // Under missing scan feedback, a verified opportunity for B
          // reflects the producer's readiness better than the intake seed.
          RefineSourceToOutput(TimeAt(pending.first_base_opportunity->time) - pending.source.source_clock,
                               pending.source.sequence, false);
        } else if (!source_to_output_) {
          RefineSourceToOutput(last_output_submitted_ - pending.source.source_clock, pending.source.sequence, false);
        }
      }
      ++counters_.accepted_app_presents;
      ++counters_.base_callbacks;
      ++counters_.backend_sequence;
      receipt->backend_sequence = counters_.backend_sequence;
      counters_.last_source_epoch = pending.source.epoch;
      counters_.last_source_sequence = pending.source.sequence;
      if (pending.source.epoch != 0) {
        accepted_base_readiness_[pending.source.sequence % accepted_base_readiness_.size()] = std::move(pending.base_readiness);
        history_ = pending.source;
      } else {
        history_.reset();
      }
    } else if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
      if (!pending.used_optional_slot && pending.first_base_opportunity && pending.first_base_opportunity->time == first) {
        pending.first_base_opportunity.reset();
      }
    } else {
      ResetHistory();
    }
    if (result != DXGI_ERROR_WAS_STILL_DRAWING) pending_.reset();
    PublishStatus();
    return result;
  }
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
  fixed_clock_ = {};
  last_fixed_slot_.reset();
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
    if (packed_model_recordings_) {
      const auto copy_drain = packed_model_recordings_->Drain();
      if (SUCCEEDED(result)) result = copy_drain;
    }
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
  ApplySettings(settings_());
  ResetDisplayClock();
  {
    std::scoped_lock lock(model_mutex_);
    ApplyModelSettings(current_settings_);
  }
  PublishStatus();
  return WindowResult::READY;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
