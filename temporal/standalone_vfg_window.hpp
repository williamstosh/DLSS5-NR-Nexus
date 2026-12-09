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
#include "standalone_vfg_present_fence.hpp"
#include "vfg_generator_dx12.hpp"
#include "vfg_scrgb_codec_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {
using Microsoft::WRL::ComPtr;

struct Settings {
  bool enabled = false;
  uint32_t model = 1;
  uint32_t multiplier = vfg::DEFAULT_MULTIPLIER;
  bool operator==(const Settings&) const = default;
};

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

struct Batch {
  uint64_t generation = 0;
  uint32_t previous = 0, current = 0, multiplier = vfg::DEFAULT_MULTIPLIER;
  uint64_t input_value = 0;
  uint64_t previous_output_read = 0;
  std::optional<MediaMidpoint> media;
  std::atomic_bool cancelled{false};
  std::atomic_bool finished{false};
  std::atomic<Clock::time_point> observed_input_ready{};
  // A signal advanced during error cleanup does not set a ready bit.
  std::atomic_uint32_t ready_phases{0};
  std::atomic_uint32_t duplicate_phases{0};
  std::array<uint64_t, vfg::MAX_OUTPUT_SLOTS> ready_values{};
#if defined(NR_NEXUS_DEV_CONTROL)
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
};

struct SharedImage {
  ComPtr<ID3D12Resource> buffer;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
};

struct Images {
  std::array<SharedImage, vfg::INPUT_SLOT_COUNT> inputs;
  std::array<SharedImage, vfg::MAX_OUTPUT_SLOTS> outputs;
  std::array<ComPtr<ID3D12Resource>, vfg::INPUT_SLOT_COUNT> gui;
  ComPtr<ID3D12Fence> input_ready, image_ready;
  std::atomic_uint64_t last_d3d_use{0};
  std::atomic_uint64_t last_input_use{0};
  std::array<uint64_t, vfg::INPUT_SLOT_COUNT> gui_read_until{};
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
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12Fence> d3d_done;
  ComPtr<ID3D12Fence> input_done;
  std::filesystem::path sdk_directory;
  GeneratorRequest request;
  bool stopping = false;
  std::shared_ptr<Images> images;
  std::shared_ptr<Batch> batch;
  VfgAvailability availability = VfgAvailability::DISABLED;
  int32_t runtime_result = 0;
  uint64_t output_allocation_failed_generation = 0;
  int32_t output_allocation_result = 0;
  bool retrying_evaluation = false;

  void Cancel(Batch& batch) const noexcept {
    if (!batch.cancelled.exchange(true, std::memory_order_acq_rel)
        && !batch.finished.load(std::memory_order_acquire)) SetEvent(input_cancelled.get());
  }

  void Stop() noexcept {
    std::unique_lock lock(mutex);
    stopping = true;
    if (batch != nullptr) Cancel(*batch);
    wake.notify_all();
  }

  HRESULT WaitUntilReadable(ID3D12Fence* fence, uint64_t value, const Batch& batch,
                            uint64_t* registered_value) const noexcept {
    // NvVFX_Run can block on a queued CUDA input wait. Keep this wait on the
    // worker and let a closed source pair leave before entering the SDK.
    while (!batch.cancelled.load(std::memory_order_acquire)) {
      const auto completed = fence->GetCompletedValue();
      if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
      if (completed >= value) return S_OK;
      if (*registered_value != value) {
        const auto result = fence->SetEventOnCompletion(value, input_arrived.get());
        if (FAILED(result)) return result;
        *registered_value = value;
      }
      const HANDLE events[]{input_cancelled.get(), input_arrived.get()};
      if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
      // A late wake from a prior pair is not this pair's fence completion.
    }
    return S_FALSE;
  }

  HRESULT WaitForInput(ID3D12Fence* fence, const Batch& batch, uint64_t* registered_value) const noexcept {
    return WaitUntilReadable(fence, batch.input_value, batch, registered_value);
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
  ComPtr<ID3D12Resource> source, destination, gui_source, gui_destination;
  fg_ui_composition::Binding gui_binding;
  vfg::ScRgbCodec::Binding color_binding;
  uint64_t value = 0;
};

struct RecordingLane {
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Fence> done;
  std::array<Recording, 8> recordings;
  Recording* unsealed = nullptr;
  uint64_t last = 0;
  bool input = false;
};

enum class InterpolationEnd : uint32_t { NONE, BASE_PRESENTED, BASE_FAILED, PHASES_RESOLVED, DEADLINE, NO_SLOT, OUTPUT_FAILED };

// The native frontend serializes all calls that can copy or flip this chain.
// The CUDA worker owns neither its queue nor any of its backbuffers.
class Window {
 public:
  using ReadSettings = Settings (*)() noexcept;

  explicit Window(ReadSettings read_settings) : settings_(read_settings) {}

  HRESULT Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE space,
                     const wchar_t* sdk_directory, void (*run_worker)(Worker&) = nullptr,
                     ID3D12CommandQueue* input_queue = nullptr);
  ~Window();

  WindowResult Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt);
  HRESULT Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept;
  void Disable() noexcept;
  void BeginResize() noexcept;
  WindowResult EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept;
  void Query(WindowStatusDx12* status) const noexcept { *status = counters_; }

 private:
  struct GeneratedCopy {
    uint32_t phase = 0, destination = 0;
    uint64_t read_done = 0;
  };

  struct Pending {
    Source source;
    ComPtr<ID3D12Resource> base;
    D3D12_RESOURCE_STATES base_state = D3D12_RESOURCE_STATE_COMMON;
    std::shared_ptr<Batch> batch;
    std::shared_ptr<Images> images;
    std::optional<uint32_t> copied_to;
    std::optional<GeneratedCopy> generated_copy;
    uint64_t last_read = 0;
    ComPtr<ID3D12Fence> base_producer;
    uint64_t base_producer_value = 0, input_read = 0;
    uint32_t next_phase = 0;
    Clock::time_point last_generated;
    Clock::time_point base_release;
    bool interpolation_closed = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t arrival_qpc = 0, base_prepared_qpc = 0, previous_phase_reported_qpc = 0;
    uint64_t final_color_producer_fence = 0, final_color_producer_value = 0, producer_completed_at_arrival = 0;
    uint32_t previous_phase_reported_ordinal = 0, base_feedback_probes = 0;
    uint32_t phase_feedback_ordinal = 0, deferred_for_predecessor = 0, skipped_for_predecessor = 0;
    uint64_t queued_generated_value = 0, queued_base_value = 0;
    int64_t queued_generated_target_us = 0, queued_base_target_us = 0;
    int64_t phase_deadline_us = 0, phase_target_us = 0, base_target_us = 0, base_wait_us = 0;
    int64_t balanced_tail_base_probe_us = 0;
    uint32_t considered_phases = 0, remaining_at_close = 0;
    InterpolationEnd end_reason = InterpolationEnd::NONE;
#endif
  };

  void ResetHistory() noexcept;
  void ApplySettings(Settings settings) noexcept;
  void PublishStatus() noexcept;
  void CloseInterpolation(Pending& pending, InterpolationEnd reason) noexcept;
  void WaitForTarget(Clock::time_point target) const noexcept;
  Clock::time_point PhysicalScanTime(uint32_t ordinal, Clock::time_point submit_begin) const noexcept;
  PresentFeedback ObservePredecessor(Clock::time_point from, Clock::time_point until,
                                     uint32_t* observed_ordinal = nullptr, uint32_t* probes = nullptr,
                                     bool follow_queued = false) const noexcept;
  bool LastPresentQueued() const noexcept;
  static Recording* StartRecording(RecordingLane& lane, bool nonblocking, HRESULT* result) noexcept;
  static HRESULT SubmitRecording(RecordingLane& lane, Recording* recording, Clock::time_point deadline = {}) noexcept;
  static HRESULT SealRecording(RecordingLane& lane) noexcept;
  static HRESULT Drain(RecordingLane& lane) noexcept;
  HRESULT CopyToBackbuffer(ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                           const SharedImage* image, ID3D12Resource* ui, bool nonblocking,
                           uint32_t* destination_index, uint64_t* last_read,
                           Clock::time_point deadline = {}) noexcept;
  HRESULT PresentPhysical(Pending& pending, UINT sync, UINT flags, uint32_t phase,
                          uint32_t buffer_index, uint64_t copy_value) noexcept;
  HRESULT PresentGenerated(Pending& pending, ID3D12Resource* gui, UINT sync, UINT flags, uint32_t phase,
                           Clock::time_point target, Clock::time_point deadline,
                           const GamePacing* pacing, Clock::time_point last_generated) noexcept;

  ReadSettings settings_ = nullptr;
  Settings current_settings_;
  ComPtr<IDXGISwapChain4> chain_;
  RecordingLane output_;
  std::optional<RecordingLane> input_;
  PresentFence present_fence_;
  std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, &CloseHandle};
  std::shared_ptr<Worker> worker_;
  Surface surface_;
  uint64_t input_value_ = 0, generation_ = 1;
  std::optional<Source> history_;
  std::optional<Pending> pending_;
  Clock::time_point last_base_submit_begin_;
  Clock::time_point last_base_submitted_;
  Clock::time_point last_base_release_;
  Clock::duration source_period_{};
  Clock::duration refresh_period_{};
  uint32_t last_base_ordinal_ = 0;
  WindowStatusDx12 counters_;
  VfgStatusDxgi status_;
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

inline void RunGeneratorWorker(Worker& worker) {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG");
  uint64_t revision = 0;
  std::shared_ptr<Batch> handled_batch;
  std::shared_ptr<Images> images;
  std::unique_ptr<vfg::Generator> generator;
  uint64_t registered_input = 0, registered_output_read = 0;
  const auto retire = [&] {
    if (generator == nullptr) return;
    const auto wait_for_fence = [&](ID3D12Fence* fence, uint64_t value) {
      while (fence->GetCompletedValue() < value) {
        if (SUCCEEDED(fence->SetEventOnCompletion(value, nullptr)) || FAILED(worker.device->GetDeviceRemovedReason())) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    };
    const auto last_read = images->last_d3d_use.load(std::memory_order_acquire);
    wait_for_fence(worker.d3d_done.Get(), last_read);
    if (worker.input_done != nullptr) {
      wait_for_fence(worker.input_done.Get(), images->last_input_use.load(std::memory_order_acquire));
    }
    wait_for_fence(images->input_ready.Get(), registered_input);
    registered_input = 0;
    generator.reset();
    images.reset();
  };
  for (;;) {
    std::unique_lock lock(worker.mutex);
    worker.wake.wait(lock, [&] {
      return worker.stopping || worker.request.revision != revision
          || (generator != nullptr && worker.batch != nullptr && worker.batch != handled_batch);
    });
    if (worker.stopping) {
      lock.unlock();
      retire();
      return;
    }
    if (worker.request.revision != revision) {
      const auto request = worker.request;
      revision = request.revision;
      worker.retrying_evaluation = false;
      handled_batch.reset();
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
    handled_batch = worker.batch;
    auto& batch = *handled_batch;
    lock.unlock();
    vfg::Error error;
    bool can_retry_evaluation = false;
    bool certified_phase = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool tracing = xefg_stage_timing::Enabled();
    const auto stamp = [&] { return (tracing ? xefg_stage_timing::Qpc() : 0); };
    const auto worker_begin = stamp();
    uint64_t bound_at = 0;
    struct PhaseWork {
      uint64_t submit_begin = 0, submit_end = 0, endpoint_enqueued = 0, endpoint_complete = 0, published = 0;
    };
    std::array<PhaseWork, vfg::MAX_OUTPUT_SLOTS> phase_work{};
    const auto observe_input = [&] {
      if (!tracing || batch.input_ready_qpc.load(std::memory_order_relaxed) != 0) return;
      const auto completed = images->input_ready->GetCompletedValue();
      if (completed >= batch.input_value && completed != UINT64_MAX) {
        batch.input_ready_qpc.store(xefg_stage_timing::Qpc(), std::memory_order_release);
      }
    };
#endif
    auto input_status = worker.WaitForInput(images->input_ready.Get(), batch, &registered_input);
    if (input_status == S_OK && batch.previous_output_read != 0) {
      input_status = worker.WaitUntilReadable(worker.d3d_done.Get(), batch.previous_output_read, batch, &registered_output_read);
    }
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
        const auto submit_phase = [&](uint32_t phase) {
#if defined(NR_NEXUS_DEV_CONTROL)
          auto& work = phase_work[phase - 1];
          work.submit_begin = stamp();
#endif
          auto submitted = generator->SubmitPhase(phase);
#if defined(NR_NEXUS_DEV_CONTROL)
          work.submit_end = stamp();
          if (submitted && tracing) batch.submitted_phases.fetch_or(1u << phase, std::memory_order_release);
#endif
          return submitted;
        };
        auto submitted = submit_phase(batch.FirstPhase());
        error = submitted.error;
        while (submitted && !batch.cancelled.load(std::memory_order_acquire)) {
          error = generator->BeginEndpointCheck(submitted);
#if defined(NR_NEXUS_DEV_CONTROL)
          phase_work[submitted.phase - 1].endpoint_enqueued = stamp();
          observe_input();
#endif
          if (!error.Ok()) break;

          const auto phase = submitted.phase;
          const auto result = generator->FinishEndpointCheck(submitted);
#if defined(NR_NEXUS_DEV_CONTROL)
          phase_work[phase - 1].endpoint_complete = stamp();
#endif
          if (!result) {
            error = result.error;
            break;
          }
          certified_phase = true;
          if (!batch.cancelled.load(std::memory_order_acquire)) {
            if (!result.duplicate_endpoint) {
              const auto output = generator->OutputSlot(result.output_slot);
              images->outputs[phase - 1] = {.buffer = output.resource, .footprint = output.footprint};
              batch.ready_values[phase - 1] = result.ready_value;
#if defined(NR_NEXUS_DEV_CONTROL)
              if (tracing) batch.ready_qpc[phase - 1] = xefg_stage_timing::Qpc();
#endif
            }
            std::unique_lock publish(worker.mutex);
            auto& phases = (result.duplicate_endpoint ? batch.duplicate_phases : batch.ready_phases);
#if defined(NR_NEXUS_DEV_CONTROL)
            phase_work[phase - 1].published = stamp();
#endif
            phases.fetch_or(1u << phase, std::memory_order_release);
            worker.wake.notify_all();
          }
          const auto next_phase = phase + 1;
          if (next_phase >= batch.EndPhase() || batch.cancelled.load(std::memory_order_acquire)) break;
          // A warm SDK call can block for longer than the comparison. Publish
          // this image before letting a later phase use its display opportunity.
          submitted = submit_phase(next_phase);
          error = submitted.error;
        }
      }
      const auto ended = generator->EndPair(&can_retry_evaluation);
      if (!ended.Ok()) error = ended;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto retired_at = stamp();
#endif
    lock.lock();
    if (revision == worker.request.revision) worker.RecordPairResult(batch.generation, error, can_retry_evaluation, certified_phase);
    // An uncertain CUDA retirement makes this instance ineligible for any
    // later pair. Its mappings stay with the worker until real teardown.
    batch.finished.store(true, std::memory_order_release);
    worker.wake.notify_all();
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

inline HRESULT Window::Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE space,
                                  const wchar_t* sdk_directory, void (*run_worker)(Worker&), ID3D12CommandQueue* input_queue) {
  if (queue == nullptr || chain == nullptr || settings_ == nullptr) return E_INVALIDARG;
  auto worker = std::make_shared<Worker>();
  worker->input_arrived.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->input_arrived == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  worker->input_cancelled.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->input_cancelled == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  auto result = queue->GetDevice(IID_PPV_ARGS(&worker->device));
  if (FAILED(result)) return result;
  const auto initialize_lane = [&](RecordingLane& lane, ID3D12CommandQueue* commands_queue) -> HRESULT {
    lane.queue = commands_queue;
    auto hr = worker->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&lane.done));
    if (FAILED(hr)) return hr;
    for (auto& recording : lane.recordings) {
      hr = worker->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&recording.allocator));
      if (FAILED(hr)) return hr;
      hr = worker->device->CreateCommandList(commands_queue->GetDesc().NodeMask, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                            recording.allocator.Get(), nullptr, IID_PPV_ARGS(&recording.commands));
      if (FAILED(hr)) return hr;
      MarkCameraNeutralCommandsDx12(recording.commands.Get());
      hr = recording.commands->Close();
      if (FAILED(hr)) return hr;
    }
    return S_OK;
  };
  if (FAILED(result = initialize_lane(output_, queue))) return result;
  worker->d3d_done = output_.done;
  if (input_queue != nullptr && input_queue != queue) {
    input_.emplace();
    input_->input = true;
    if (FAILED(result = initialize_lane(*input_, input_queue))) return result;
    worker->input_done = input_->done;
  }
  if (sdk_directory != nullptr) worker->sdk_directory = sdk_directory;
  chain_ = chain;
  timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_MODIFY_STATE | SYNCHRONIZE));
  worker_ = worker;
  if (EndResize(space) != WindowResult::READY) return E_FAIL;
  if (input_) present_fence_.Initialize(worker->device.Get());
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
    // Match the frontend's exceptional teardown contract: even a failed
    // queue tail cannot make an outstanding D3D command list safe to destroy.
    const auto abandon = [](RecordingLane& lane) {
      for (auto& recording : lane.recordings) {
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
        if (recording.color_binding.recorded) recording.color_binding.AbandonInFlight();
      }
    };
    abandon(output_);
    if (input_) abandon(*input_);
  }
}

inline Recording* Window::StartRecording(RecordingLane& lane, bool nonblocking, HRESULT* result) noexcept {
  *result = SealRecording(lane);
  if (FAILED(*result)) return nullptr;
  auto completed = lane.done->GetCompletedValue();
  if (completed == UINT64_MAX) {
    *result = DXGI_ERROR_DEVICE_REMOVED;
    return nullptr;
  }
  auto slot = std::ranges::min_element(lane.recordings, {}, &Recording::value);
  if (slot->value > completed) {
    if (nonblocking) {
      *result = DXGI_ERROR_WAS_STILL_DRAWING;
      return nullptr;
    }
    *result = lane.done->SetEventOnCompletion(slot->value, nullptr);
    if (FAILED(*result)) return nullptr;
    completed = lane.done->GetCompletedValue();
    if (completed == UINT64_MAX) {
      *result = DXGI_ERROR_DEVICE_REMOVED;
      return nullptr;
    }
  }
  slot->gui_binding.RetireCompleted();
  slot->color_binding.RetireCompleted();
  slot->images.reset();
  slot->source.Reset();
  slot->destination.Reset();
  slot->gui_source.Reset();
  slot->gui_destination.Reset();
  *result = slot->allocator->Reset();
  if (FAILED(*result)) return nullptr;
  *result = slot->commands->Reset(slot->allocator.Get(), nullptr);
  return (SUCCEEDED(*result) ? std::addressof(*slot) : nullptr);
}

inline HRESULT Window::SealRecording(RecordingLane& lane) noexcept {
  if (lane.unsealed == nullptr) return S_OK;
  const auto value = lane.last + 1;
  const auto result = lane.queue->Signal(lane.done.Get(), value);
  if (FAILED(result)) return result;
  lane.last = value;
  lane.unsealed->value = value;
  if (lane.unsealed->gui_binding.recorded) {
    lane.unsealed->gui_binding.CommitSubmitted(lane.done.Get(), value);
  }
  if (lane.unsealed->color_binding.recorded) {
    lane.unsealed->color_binding.CommitSubmitted(lane.done.Get(), value);
  }
  lane.unsealed = nullptr;
  return S_OK;
}

inline HRESULT Window::SubmitRecording(RecordingLane& lane, Recording* recording, Clock::time_point deadline) noexcept {
  const auto close = recording->commands->Close();
  const bool expired = deadline != Clock::time_point{} && Clock::now() >= deadline;
  if (FAILED(close) || expired) {
    recording->gui_binding.DiscardRecording();
    recording->color_binding.DiscardRecording();
    return (FAILED(close) ? close : S_FALSE);
  }
  if (recording->images != nullptr) {
    // A failed queue Signal is retried with this same reserved value.
    auto& last_use = lane.input ? recording->images->last_input_use : recording->images->last_d3d_use;
    last_use.store(lane.last + 1, std::memory_order_release);
  }
  ID3D12CommandList* commands = recording->commands.Get();
  lane.queue->ExecuteCommandLists(1, &commands);
  lane.unsealed = recording;
  return SealRecording(lane);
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
  auto* recording = StartRecording(output_, nonblocking, &result);
  if (recording == nullptr) return result;
  recording->destination = std::move(backbuffer);
  if (image != nullptr) {
    recording->images = pending_->images;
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
    const std::array before{
        Transition(recording->source.Get(), source_state, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Transition(recording->destination.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST)};
    recording->commands->ResourceBarrier(static_cast<UINT>(before.size()), before.data());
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
        Transition(recording->source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, source_state),
        Transition(recording->destination.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT)};
    recording->commands->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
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
  const auto reserved_read = output_.last + 1;
  result = SubmitRecording(output_, recording, deadline);
  // ExecuteCommandLists can succeed before its fence signal fails. Retain
  // that read and invalidate any previous copy of the physical buffer then too.
  if (result == S_OK || output_.unsealed == recording) {
    if (input_ && ui != nullptr) {
      const auto& batch = *pending_->batch;
      recording->images->gui_read_until[batch.media ? batch.current : batch.previous] = reserved_read;
    }
    pending_->copied_to.reset();
    pending_->generated_copy.reset();
    *last_read = reserved_read;
  }
  return result;
}

inline void Window::ResetHistory() noexcept {
  std::unique_lock lock(worker_->mutex);
  if (worker_->batch != nullptr) worker_->Cancel(*worker_->batch);
  if (pending_.has_value()) {
    pending_->interpolation_closed = true;
    pending_->source.input_slot.reset();
  }
  history_.reset();
  last_base_submit_begin_ = {};
  last_base_submitted_ = {};
  last_base_release_ = {};
  last_base_ordinal_ = 0;
  source_period_ = {};
  generated_presents_ = 0;
  ++generation_;
  ++counters_.reset_dispatches;
  worker_->wake.notify_all();
}

inline void Window::ApplySettings(Settings settings) noexcept {
  if (current_settings_ != settings) {
    ResetHistory();
    current_settings_ = settings;
  }
  const bool admit = settings.enabled && surface_.SupportsInterpolation();
  std::unique_lock lock(worker_->mutex);
  if (worker_->request.enabled != admit || (admit && (worker_->request.surface != surface_
      || worker_->request.model != settings.model))) {
    worker_->request = {.revision = worker_->request.revision + 1, .surface = surface_,
                        .model = settings.model, .enabled = admit};
    worker_->availability = (admit ? VfgAvailability::WARMING : VfgAvailability::DISABLED);
    worker_->runtime_result = 0;
    worker_->images.reset();
    worker_->batch.reset();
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
    if (status.availability == VfgAvailability::READY && worker_->output_allocation_failed_generation == generation_) {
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
}

inline void Window::WaitForTarget(Clock::time_point target) const noexcept {
  const auto remaining = target - Clock::now();
  if (remaining <= Clock::duration::zero()) return;
  const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
  LARGE_INTEGER due{};
  due.QuadPart = -std::max(int64_t{1}, nanoseconds / 100);
  if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)
      && WaitForSingleObject(timer_.get(), INFINITE) == WAIT_OBJECT_0) return;
  std::this_thread::sleep_until(target);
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

inline PresentFeedback Window::ObservePredecessor(Clock::time_point from, Clock::time_point until,
                                                  uint32_t* observed_ordinal, uint32_t* probes,
                                                  bool follow_queued) const noexcept {
  UINT ordinal = 0;
  if (from >= until || Clock::now() >= until || chain_->GetLastPresentCount(&ordinal) != S_OK || ordinal == 0) {
    return PresentFeedback::UNKNOWN;
  }
  // The present ID is display feedback. The refresh time can precede an
  // unsynchronized Present, so it cannot timestamp this observation.
  const auto midpoint = from + (until - from) / 2;
  auto when = from;
  auto feedback = PresentFeedback::UNKNOWN;
  while (when < until) {
    WaitForTarget(when);
    if (Clock::now() >= until) break;
    DXGI_FRAME_STATISTICS stats{};
    const auto result = chain_->GetFrameStatistics(&stats);
    if (probes != nullptr) ++(*probes);
    const auto observed = (result == S_OK ? ReadPresentFeedback(ordinal, stats.PresentCount, stats.PresentRefreshCount)
                                          : PresentFeedback::UNKNOWN);
    if (observed == PresentFeedback::DISPLAYED) {
      if (observed_ordinal != nullptr) *observed_ordinal = ordinal;
      return observed;
    }
    if (observed == PresentFeedback::QUEUED) feedback = observed;
    // A predecessor reported as queued can still display after the second
    // opportunistic probe. Recheck only within the caller's existing cutoff.
    when = (follow_queued ? Clock::now() + std::chrono::milliseconds(1) : (when < midpoint ? midpoint : until));
  }
  return feedback;
}

inline bool Window::LastPresentQueued() const noexcept {
  UINT ordinal = 0;
  DXGI_FRAME_STATISTICS stats{};
  return chain_->GetLastPresentCount(&ordinal) == S_OK && chain_->GetFrameStatistics(&stats) == S_OK
      && ReadPresentFeedback(ordinal, stats.PresentCount, stats.PresentRefreshCount) == PresentFeedback::QUEUED;
}

inline WindowResult Window::Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt) {
  *receipt = {.result = WindowResult::DISABLED, .source_epoch = frame.source_epoch,
              .source_sequence = frame.source_sequence, .color_version = frame.color_version};
  const auto now = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto arrival_qpc = (xefg_stage_timing::Enabled() ? xefg_stage_timing::Qpc() : 0);
#endif
  const auto settings = settings_();
  ApplySettings(settings);
  const auto media_due = (frame.media.identified && !frame.media.observed_timing ? frame.media.base_due_qpc : 0);
  if (pending_.has_value() || frame.discontinuity
      || (history_.has_value() && (history_->epoch != frame.source_epoch
          || history_->sequence + 1 != frame.source_sequence || history_->color_version >= frame.color_version
          || history_->layered != (frame.ui != nullptr)
          || (history_->media_due_qpc > 0) != (media_due > 0)
          || (media_due > 0 && (history_->media_clock != frame.media.clock || history_->media_due_qpc >= media_due))))) {
    ResetHistory();
  }
  pending_.emplace();
  auto& pending = *pending_;
  pending.base = frame.complete_base;
  pending.base_state = D3D12_RESOURCE_STATE_COMMON;
  if (input_) {
    pending.base_producer = frame.producer_fence;
    pending.base_producer_value = frame.producer_value;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  pending.arrival_qpc = arrival_qpc;
  if (arrival_qpc != 0 && settings.enabled && frame.enabled && frame.producer_fence != nullptr
      && frame.producer_value != 0 && frame.final_color != nullptr) {
    pending.final_color_producer_fence = reinterpret_cast<uintptr_t>(frame.producer_fence);
    pending.final_color_producer_value = frame.producer_value;
    pending.producer_completed_at_arrival = frame.producer_fence->GetCompletedValue();
  }
#endif
  pending.source = {.epoch = frame.source_epoch, .sequence = frame.source_sequence,
                    .color_version = frame.color_version, .layered = frame.ui != nullptr,
                    .media_due_qpc = media_due, .media_clock = frame.media.clock, .arrival = now};
  auto result = WindowResult::DISABLED;
  const auto prepare = [&]() -> WindowResult {
    if (pending.base == nullptr) return WindowResult::INVALID_INPUT;
    if (!settings.enabled || !frame.enabled) {
      if (history_.has_value() || generated_presents_ != 0) ResetHistory();
      return WindowResult::DISABLED;
    }
    // The shared media contract can identify the layer only at the midpoint.
    if (frame.media.identified && (media_due <= 0 || settings.multiplier % 2 != 0)) {
      if (history_.has_value()) ResetHistory();
      return WindowResult::MEDIA_BASE_ONLY;
    }
    if (!surface_.SupportsInterpolation() || settings.multiplier < vfg::MIN_MULTIPLIER
        || settings.multiplier > vfg::MAX_MULTIPLIER || frame.final_color == nullptr || frame.source_epoch == 0
        || frame.source_sequence == 0 || frame.color_version == 0 || frame.producer_fence == nullptr
        || frame.producer_value == 0 || !MatchesSurface(frame.final_color->GetDesc(), surface_)) return WindowResult::INVALID_INPUT;
    std::optional<MediaMidpoint> media;
    if (media_due > 0 && !frame.do_not_wait && frame.media.interpolation_ui_known && history_.has_value()) {
      media = ResolveMediaMidpoint(history_->media_due_qpc, media_due, frame.media.interpolation_ui != nullptr);
    }
    if (history_.has_value() && history_->arrival < now) {
      auto observed = now - history_->arrival;
      if (frame.frame_time_ms > 0.f && std::isfinite(frame.frame_time_ms)) {
        observed = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(frame.frame_time_ms));
      }
      // Do not feed the previous empty late wait or its extra base hold
      // back into the next source period estimate.
      if (!frame.media.identified && observed > history_->late_pacing_time) observed -= history_->late_pacing_time;
      source_period_ = (source_period_.count() > 0 ? (source_period_ * 3 + observed) / 4 : observed);
    }
    std::shared_ptr<Images> images;
    std::shared_ptr<Batch> inflight;
    {
      std::shared_lock lock(worker_->mutex);
      if (worker_->availability != VfgAvailability::READY) {
        return (worker_->availability == VfgAvailability::WARMING ? WindowResult::WARMING : WindowResult::FAILED);
      }
      if (worker_->output_allocation_failed_generation == generation_) return WindowResult::FAILED;
      images = worker_->images;
      inflight = worker_->batch;
    }
    if (images == nullptr) return WindowResult::WARMING;
    const bool worker_busy = inflight != nullptr && !inflight->finished.load(std::memory_order_acquire);
    const auto output_completed = input_ ? output_.done->GetCompletedValue() : 0;
    if (output_completed == UINT64_MAX) return WindowResult::FAILED;
    std::optional<uint32_t> index;
    for (uint32_t candidate = 0; candidate < images->inputs.size(); ++candidate) {
      if ((history_.has_value() && history_->input_slot == candidate)
          || (worker_busy && (inflight->previous == candidate || inflight->current == candidate))
          || images->gui_read_until[candidate] > output_completed) continue;
      index = candidate;
      break;
    }
    if (!index.has_value()) return WindowResult::WARMING;
    auto& gui_slot = images->gui[*index];
    auto* gui_source = !frame.media.identified ? frame.ui : (media ? frame.media.interpolation_ui : nullptr);
    if (gui_source != nullptr) {
      if (!images->compositor_ready || !frame.premultiplied_ui) return WindowResult::HOST_GUI_FAILED;
      auto description = gui_source->GetDesc();
      if (description.Width != surface_.width || description.Height != surface_.height
          || description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || description.MipLevels != 1
          || description.DepthOrArraySize != 1 || description.SampleDesc.Count != 1) return WindowResult::HOST_GUI_FAILED;
      if (gui_slot == nullptr || gui_slot->GetDesc().Format != description.Format) {
        // A previously submitted recording owns its earlier GUI texture.
        description.Flags = D3D12_RESOURCE_FLAG_NONE;
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        if (FAILED(worker_->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
              D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(gui_slot.ReleaseAndGetAddressOf())))) {
          return WindowResult::HOST_GUI_FAILED;
        }
      }
    }
    HRESULT hr = S_OK;
    auto& lane = input_ ? *input_ : output_;
    auto* recording = StartRecording(lane, true, &hr);
    if (recording == nullptr) return (hr == DXGI_ERROR_WAS_STILL_DRAWING ? WindowResult::WARMING : WindowResult::FAILED);
    const auto& input = images->inputs[*index];
    recording->images = images;
    recording->source = frame.final_color;
    recording->destination = input.buffer;
    const auto copy = [&](ID3D12Resource* source, D3D12_RESOURCE_STATES source_state, ID3D12Resource* dest,
                          const D3D12_PLACED_SUBRESOURCE_FOOTPRINT* footprint) {
      const std::array before{
          Transition(source, source_state, D3D12_RESOURCE_STATE_COPY_SOURCE),
          Transition(dest, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)};
      recording->commands->ResourceBarrier(static_cast<UINT>(before.size()), before.data());
      if (footprint != nullptr) {
        const D3D12_TEXTURE_COPY_LOCATION from{
            .pResource = source, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        const D3D12_TEXTURE_COPY_LOCATION to{
            .pResource = dest, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = *footprint};
        recording->commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      } else {
        recording->commands->CopyResource(dest, source);
      }
      const std::array after{
          Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, source_state),
          Transition(dest, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON)};
      recording->commands->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
    };
    // The frontend already enqueued the producer wait on this same queue.
    if (images->sc_rgb.has_value()) {
      const auto packed = images->sc_rgb->RecordPack(recording->commands.Get(), frame.final_color, frame.color_state,
                                                     input.buffer.Get(), input.footprint, &recording->color_binding);
      if (FAILED(packed)) {
        recording->commands->Close();
        return WindowResult::FAILED;
      }
    } else {
      copy(frame.final_color, frame.color_state, input.buffer.Get(), &input.footprint);
    }
    if (gui_source != nullptr) {
      recording->gui_source = gui_source;
      recording->gui_destination = gui_slot;
      copy(gui_source, D3D12_RESOURCE_STATE_COMMON, gui_slot.Get(), nullptr);
    }
    const auto reserved_read = lane.last + 1;
    hr = SubmitRecording(lane, recording);
    if (input_ && (hr == S_OK || lane.unsealed == recording)) pending.input_read = reserved_read;
    if (FAILED(hr)) return WindowResult::FAILED;
    if (!input_) pending.last_read = recording->value;
    receipt->first_read_fence = lane.done.Get();
    receipt->first_read_value = recording->value;
    receipt->first_color_read_submitted = true;
    ++counters_.prepared_sources;
    if (FAILED(lane.queue->Signal(images->input_ready.Get(), input_value_ + 1))) return WindowResult::FAILED;
    ++input_value_;
    pending.source.input_slot = index;
    if (frame.media.identified && !media) return WindowResult::MEDIA_BASE_ONLY;
    if (frame.discontinuity || worker_busy || !history_.has_value() || !history_->input_slot.has_value()) return WindowResult::WARMING;
    auto batch = std::make_shared<Batch>();
    batch->generation = generation_;
    batch->previous = *history_->input_slot;
    batch->current = *index;
    batch->multiplier = settings.multiplier;
    batch->input_value = input_value_;
    // Input copies on the game queue can overlap physical pacing. The CUDA
    // worker waits only for the preceding batch's actual output reads before
    // overwriting those images. The game queue never waits for this fence.
    if (input_) batch->previous_output_read = images->last_d3d_use.load(std::memory_order_acquire);
    batch->media = media;
    {
      std::unique_lock lock(worker_->mutex);
      if (worker_->images != images || worker_->availability != VfgAvailability::READY) return WindowResult::FAILED;
      worker_->batch = batch;
      worker_->wake.notify_all();
    }
    pending.next_phase = batch->FirstPhase();
    pending.batch = std::move(batch);
    pending.images = std::move(images);
    receipt->generation_scheduled = true;
    ++counters_.generated_dispatches;
    return WindowResult::READY;
  };
  result = prepare();
  receipt->result = result;
#if defined(NR_NEXUS_DEV_CONTROL)
  preparation_ = result;
#endif
  counters_.enabled = frame.enabled && settings.enabled;
  PublishStatus();
  return result;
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
  worker_->Cancel(batch);
}

inline HRESULT Window::PresentPhysical(
    Pending& pending, UINT sync, UINT flags, uint32_t phase,
    [[maybe_unused]] uint32_t buffer_index, [[maybe_unused]] uint64_t copy_value) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = xefg_stage_timing;
  const bool tracing = trace::Enabled();
  const auto begin = (tracing ? trace::Qpc() : 0);
#endif
  const auto result = chain_->Present(sync, flags);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto end = (tracing ? trace::Qpc() : 0);
#endif
  if (phase == 0 && result != DXGI_ERROR_WAS_STILL_DRAWING) {
    CloseInterpolation(pending, result == S_OK ? InterpolationEnd::BASE_PRESENTED : InterpolationEnd::BASE_FAILED);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (tracing) {
    UINT ordinal = 0;
    if (result == S_OK && FAILED(chain_->GetLastPresentCount(&ordinal))) ordinal = 0;
    const auto* batch = pending.batch.get();
    const bool generated = phase != 0 && batch != nullptr && history_.has_value();
    const auto gate = generated ? pending.queued_generated_value : pending.queued_base_value;
    TraceLoggingWrite(
        trace::Provider(), "StandaloneVfgDx12Present", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
        TraceLoggingUInt64(generation_, "WindowGeneration"),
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
        TraceLoggingInt32(result, "HResult"),
        TraceLoggingUInt64(begin, "PresentBeginQpc"),
        TraceLoggingUInt64(end, "PresentEndQpc"),
        TraceLoggingUInt64(generated ? batch->ready_qpc[phase - 1] : 0, "ImageReadyQpc"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(worker_->d3d_done.Get()), "CopyFence"),
        TraceLoggingUInt64(copy_value, "CopyFenceValue"),
        TraceLoggingUInt64(pending.arrival_qpc, "SourceArrivalQpc"),
        TraceLoggingUInt64(gate == 0 ? 0 : present_fence_.Identity(), "QueuedPresentFence"),
        TraceLoggingUInt64(gate, "QueuedPresentFenceValue"),
        TraceLoggingInt64(gate == 0 ? 0 : (generated ? pending.queued_generated_target_us : pending.queued_base_target_us),
                          "QueuedPresentTargetFromArrivalUs"),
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

inline HRESULT Window::PresentGenerated(Pending& pending, ID3D12Resource* gui,
                                        UINT sync, UINT flags, uint32_t phase,
                                        Clock::time_point target, Clock::time_point deadline, const GamePacing* pacing,
                                        Clock::time_point last_generated) noexcept {
  auto& batch = *pending.batch;
  auto& prepared = pending.generated_copy;
  while (Clock::now() < deadline && !batch.cancelled.load(std::memory_order_acquire)) {
    HRESULT result = S_OK;
    if (!prepared || prepared->phase != phase) {
      GeneratedCopy image{.phase = phase};
      result = CopyToBackbuffer(nullptr, D3D12_RESOURCE_STATE_COMMON, &pending.images->outputs[phase - 1],
                                gui, true, &image.destination, &image.read_done, deadline);
      if (result == S_OK) {
        prepared = image;
      }
    }
    if (result == S_OK) {
      // The GPU can fill the current buffer during the pacing wait. The
      // prepared read stays fenced even if the flip misses its slot.
      if (target != Clock::time_point{}) {
        WaitForTarget(target);
      }
      if (Clock::now() >= deadline) break;
      result = PresentPhysical(pending, sync, flags, phase, prepared->destination, prepared->read_done);
      if (result == S_OK) prepared.reset();
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) batch.busy_phases |= 1u << phase;
#endif
    if (result != DXGI_ERROR_WAS_STILL_DRAWING || pacing == nullptr) return result;

    // A busy flip leaves its copy in the current physical buffer. Retry that
    // flip without recording a second copy of the same image.
    const auto now = Clock::now();
    const auto later_ready = batch.ready_phases.load(std::memory_order_acquire) >> (phase + 1);
    if (later_ready != 0) {
      const auto later_phase = phase + 1 + std::countr_zero(later_ready);
      const auto later_target = pacing->Earliest(later_phase - batch.FirstPhase(), last_generated);
      // After actual backpressure, give an already ready later phase the
      // remaining slot if there is no longer time to keep both in order.
      if (pacing->MissedWhileBusy(now, later_target)) break;
    }
    WaitForTarget(std::min(deadline, now + std::chrono::milliseconds(1)));
  }
  return S_FALSE;
}

inline HRESULT Window::Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
  if ((flags & DXGI_PRESENT_TEST) != 0) return chain_->Present(sync, flags);
  if (!pending_.has_value() || pending_->base == nullptr || receipt == nullptr) return DXGI_ERROR_INVALID_CALL;
#if defined(NR_NEXUS_DEV_CONTROL)
  present_flags_ = flags;
#endif
  ApplySettings(settings_());
  auto& pending = *pending_;
  const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  const bool unsynchronized_feedback = !nonblocking && sync == 0 && (flags & DXGI_PRESENT_ALLOW_TEARING) != 0;
  const auto publish_read = [&] {
    if (pending.last_read == 0) return;
    receipt->first_read_fence = worker_->d3d_done.Get();
    receipt->first_read_value = pending.last_read;
  };
  std::optional<GamePacing> game_pacing;
  std::optional<GamePacing::DeferredTail> balanced_tail;
  std::optional<PresentFence::Values> queued_tail;
  Clock::time_point queued_base_target{};
  Clock::time_point base_target{};
  if (!pending.interpolation_closed && pending.batch != nullptr) {
    auto& batch = *pending.batch;
    const auto multiplier = batch.multiplier;
    auto anchor = std::max(last_base_submitted_, last_base_release_);
    const auto scanned = PhysicalScanTime(last_base_ordinal_, std::max(last_base_submit_begin_, last_base_release_));
    if (scanned != Clock::time_point{}) anchor = scanned;
    const auto& pacing = game_pacing.emplace(pending.source.arrival, anchor, source_period_, refresh_period_, multiplier, sync > 0);
    const auto deadline = (batch.media ? batch.media->base_due : pacing.PhaseDeadline());
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool tracing = xefg_stage_timing::Enabled();
    if (tracing) pending.phase_deadline_us = std::chrono::duration_cast<std::chrono::microseconds>(deadline - pending.source.arrival).count();
#endif
    const bool can_schedule = (batch.media ? (batch.media->target < deadline
                                             && (sync == 0 || deadline - batch.media->target >= refresh_period_))
                                           : pacing.Valid());
    auto& last_generated = pending.last_generated;
    const UINT generated_flags = DXGI_PRESENT_DO_NOT_WAIT | (flags & DXGI_PRESENT_ALLOW_TEARING);
    const auto first_phase = batch.FirstPhase();
    for (; can_schedule && pending.next_phase < batch.EndPhase(); ++pending.next_phase) {
      const auto phase = pending.next_phase;
      if (batch.cancelled.load(std::memory_order_acquire)) break;
      auto earliest = (batch.media ? batch.media->target : pacing.Earliest(phase - first_phase, last_generated));
      const bool can_consult_previous = unsynchronized_feedback && !batch.media && last_generated != Clock::time_point{};
      const auto probe_time = (can_consult_previous ? pacing.PhaseFeedbackTime(phase - first_phase, last_generated) : earliest);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (tracing) {
        pending.considered_phases |= 1u << phase;
        pending.phase_target_us = std::chrono::duration_cast<std::chrono::microseconds>(earliest - pending.source.arrival).count();
      }
#endif
      if (std::min(earliest, probe_time) >= deadline || Clock::now() >= deadline) {
        CloseInterpolation(pending, InterpolationEnd::DEADLINE);
        break;
      }
      // A game phase can still fit after its target while B has a slot.
      // A timed media layer is eligible at its proven midpoint only.
      const auto ready_deadline = (batch.media ? earliest : deadline);
      const auto ready = [&] {
        return (batch.ready_phases.load(std::memory_order_acquire) & (1u << phase)) != 0;
      };
      const auto duplicate = [&] {
        return (batch.duplicate_phases.load(std::memory_order_acquire) & (1u << phase)) != 0;
      };
      if (!nonblocking && !ready() && !duplicate()) {
        const auto wait_begin = Clock::now();
        std::unique_lock lock(worker_->mutex);
        const auto phase_resolved = [&] {
          return ready() || duplicate() || batch.finished.load(std::memory_order_acquire) || batch.cancelled.load(std::memory_order_acquire);
        };
        // The worker can finish preparing an admitted source after the
        // nominal slot. Wait for useful output or a terminal result within B's budget.
        worker_->wake.wait_until(lock, ready_deadline, phase_resolved);
        const auto wake = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
        if (tracing) {
          batch.wait_wake_qpc = xefg_stage_timing::Qpc();
          batch.wait_phase = phase;
        }
#endif
        if (!batch.media && (!ready() || wake >= ready_deadline)) {
          pending.source.late_pacing_time += pacing.UnusedLatePhaseWait(
              wait_begin, wake, batch.observed_input_ready.load(std::memory_order_acquire));
        }
      }
      if (Clock::now() >= deadline) {
        CloseInterpolation(pending, InterpolationEnd::DEADLINE);
        break;
      }
      if (!ready() && nonblocking && !duplicate() && !batch.finished.load(std::memory_order_acquire)) break;
      if (!ready() || batch.cancelled.load(std::memory_order_acquire)) continue;
      if (nonblocking && Clock::now() < earliest) break;
      if (Clock::now() >= ready_deadline) continue;
      std::optional<GamePacing::DeferredTail> deferred_tail;
      [[maybe_unused]] uint32_t confirmed_phase = 0;
      // A completed tail can use the physical queue's release slots while
      // the game continues rendering. Uncertain feedback or a retry keeps
      // the ordinary original-window scheduling path.
      if (input_ && flags == DXGI_PRESENT_ALLOW_TEARING && can_consult_previous
          && !pending.generated_copy && phase + 1 == batch.EndPhase() && LastPresentQueued()) {
        if (const auto plan = pacing.QueueDeferredTail(Clock::now(), earliest)) {
          queued_tail = present_fence_.Reserve(plan->generated, plan->base_limit);
          if (queued_tail) {
            queued_base_target = plan->base_limit;
#if defined(NR_NEXUS_DEV_CONTROL)
            pending.queued_generated_value = queued_tail->generated;
            pending.queued_generated_target_us = std::chrono::duration_cast<std::chrono::microseconds>(
                plan->generated - pending.source.arrival).count();
            pending.queued_base_target_us = std::chrono::duration_cast<std::chrono::microseconds>(
                plan->base_limit - pending.source.arrival).count();
#endif
          }
        }
      }
      if (can_consult_previous && !queued_tail) {
        const auto feedback = ObservePredecessor(probe_time, std::min(earliest, deadline), &confirmed_phase);
        if (feedback == PresentFeedback::DISPLAYED) {
          earliest = Clock::now();
        } else if (feedback == PresentFeedback::QUEUED) {
          // Sync-zero DXGI may accept another image while the previous one
          // is still queued. Give the predecessor the remaining opportunity
          // before placing another I behind it or handing off B. An accepted
          // predecessor uses that display time even if this phase misses.
          const auto observed = ObservePredecessor(earliest, deadline, &confirmed_phase, nullptr, true);
          const auto after = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
          if (tracing) pending.deferred_for_predecessor |= 1u << phase;
#endif
          if (observed != PresentFeedback::DISPLAYED || after >= deadline) {
#if defined(NR_NEXUS_DEV_CONTROL)
            if (tracing) pending.skipped_for_predecessor |= 1u << phase;
#endif
            continue;
          }
          earliest = after;
          if (phase + 1 == batch.EndPhase()) {
            deferred_tail = pacing.BalanceDeferredTail(after);
            if (deferred_tail) earliest = deferred_tail->generated;
          }
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (tracing) {
        pending.phase_feedback_ordinal = confirmed_phase;
        pending.phase_target_us = std::chrono::duration_cast<std::chrono::microseconds>(earliest - pending.source.arrival).count();
      }
#endif
      const auto release_tail = [&] {
        if (!queued_tail) return;
        present_fence_.ReleasePending();
        queued_tail.reset();
#if defined(NR_NEXUS_DEV_CONTROL)
        pending.queued_generated_value = 0;
#endif
      };
      if (earliest >= deadline || Clock::now() >= deadline) {
        release_tail();
        continue;
      }
      const auto image_value = batch.ready_values[phase - 1];
      auto* image_fence = pending.images->image_ready.Get();
      const auto completed = image_fence->GetCompletedValue();
      if (image_value == 0 || completed == UINT64_MAX || completed < image_value) {
        release_tail();
        continue;
      }
      // This is an observed completed value, never a wait for future CUDA work.
      if ((!pending.generated_copy || pending.generated_copy->phase != phase) && FAILED(output_.queue->Wait(image_fence, image_value))) {
        release_tail();
        CloseInterpolation(pending, InterpolationEnd::OUTPUT_FAILED);
        break;
      }
      if (queued_tail && FAILED(present_fence_.QueueWait(output_.queue.Get(), queued_tail->generated))) {
        release_tail();
        CloseInterpolation(pending, InterpolationEnd::OUTPUT_FAILED);
        break;
      }
      auto* gui = batch.media ? (batch.media->has_ui ? pending.images->gui[batch.current].Get() : nullptr)
                              : (history_->layered ? pending.images->gui[batch.previous].Get() : nullptr);
      const auto submission_begin = Clock::now();
      const auto* retry_pacing = (!queued_tail && !batch.media && !nonblocking ? &pacing : nullptr);
      auto presented = PresentGenerated(pending, gui, sync > 0 ? 1u : 0u, generated_flags,
                                        phase, (nonblocking || queued_tail ? Clock::time_point{} : earliest), deadline,
                                        retry_pacing, last_generated);
      if (presented == DXGI_ERROR_WAS_STILL_DRAWING && queued_tail) {
        // DXGI still owns admission. Preserve the copy and retry the same
        // phase if the ordinary predecessor check leaves an opportunity.
        release_tail();
        const auto now = Clock::now();
        if (ObservePredecessor(now, deadline, nullptr, nullptr, true) == PresentFeedback::DISPLAYED) {
          presented = PresentGenerated(pending, gui, 0, generated_flags, phase, Clock::now(), deadline, &pacing, last_generated);
        }
      }
      if (presented != S_OK) {
        release_tail();
        if ((presented == S_FALSE || presented == DXGI_ERROR_WAS_STILL_DRAWING) && !batch.media && !nonblocking) {
          pending.source.late_pacing_time += pacing.UnusedLatePhaseWait(
              submission_begin, Clock::now(), batch.observed_input_ready.load(std::memory_order_acquire));
          continue;
        }
        if (presented != DXGI_ERROR_WAS_STILL_DRAWING) {
          CloseInterpolation(pending, presented == S_FALSE ? InterpolationEnd::DEADLINE : InterpolationEnd::OUTPUT_FAILED);
        }
        break;
      }
      last_generated = Clock::now();
      if (deferred_tail) balanced_tail = deferred_tail;
      ++generated_presents_;
      ++counters_.generated_callbacks;
#if defined(NR_NEXUS_DEV_CONTROL)
      batch.accepted_phases |= 1u << phase;
#endif
    }
    if (!can_schedule) CloseInterpolation(pending, InterpolationEnd::NO_SLOT);
    else if (pending.next_phase >= batch.EndPhase()) CloseInterpolation(pending, InterpolationEnd::PHASES_RESOLVED);
    else if (Clock::now() >= deadline) CloseInterpolation(pending, InterpolationEnd::DEADLINE);
    if (!queued_tail && !nonblocking && last_generated != Clock::time_point{}) {
      base_target = (batch.media ? deadline : pacing.BaseTarget(last_generated));
      if (balanced_tail) base_target = std::min(base_target, balanced_tail->base_limit);
    }
  }
  // A busy B retains this attempt and any phase still eligible before it.
  const auto current = chain_->GetCurrentBackBufferIndex();
  if (pending.copied_to != current) {
    if (input_) {
      // B's read fence also covers any input reads of the frontend slot.
      // Only submitted D3D work is a dependency of the physical queue.
      if (const auto sealed = SealRecording(*input_); FAILED(sealed)) return sealed;
      if (pending.input_read != 0) {
        receipt->first_read_fence = input_->done.Get();
        receipt->first_read_value = pending.input_read;
      }
      auto* producer = pending.input_read != 0 ? input_->done.Get() : pending.base_producer.Get();
      const auto value = pending.input_read != 0 ? pending.input_read : pending.base_producer_value;
      if (producer == nullptr || value == 0) return DXGI_ERROR_INVALID_CALL;
      if (const auto wait = output_.queue->Wait(producer, value); FAILED(wait)) return wait;
    }
    if (queued_tail) {
      if (const auto result = present_fence_.QueueWait(output_.queue.Get(), queued_tail->base); FAILED(result)) return result;
      pending.base_release = queued_base_target;
#if defined(NR_NEXUS_DEV_CONTROL)
      pending.queued_base_value = queued_tail->base;
#endif
    }
    uint32_t destination = 0;
    uint64_t last_read = 0;
    const auto copy = CopyToBackbuffer(pending.base.Get(), pending.base_state, nullptr, nullptr, nonblocking,
                                       &destination, &last_read);
    if (FAILED(copy)) {
      if (last_read != 0) {
        pending.last_read = last_read;
        publish_read();
      }
      if (copy != DXGI_ERROR_WAS_STILL_DRAWING) {
        CloseInterpolation(pending, InterpolationEnd::BASE_FAILED);
        pending_.reset();
        ResetHistory();
      }
      PublishStatus();
      return copy;
    }
    pending.last_read = last_read;
    pending.copied_to = destination;
    pending.generated_copy.reset();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) pending.base_prepared_qpc = xefg_stage_timing::Qpc();
#endif
  }
  publish_read();
  if (base_target != Clock::time_point{}) {
    // Prepare the next physical buffer while the last I is being displayed.
    // Only the B flip itself needs to wait for its pacing target.
    const auto wait_begin = Clock::now();
    if (!pending.batch->media && unsynchronized_feedback) {
      const auto probe_time = (balanced_tail ? balanced_tail->base_probe : game_pacing->BaseFeedbackTime(pending.last_generated));
      uint32_t observed = 0;
      uint32_t probes = 0;
      if (ObservePredecessor(probe_time, base_target, &observed, &probes, balanced_tail.has_value()) == PresentFeedback::DISPLAYED) {
        base_target = std::min(base_target, Clock::now());
#if defined(NR_NEXUS_DEV_CONTROL)
        if (xefg_stage_timing::Enabled()) {
          pending.previous_phase_reported_qpc = xefg_stage_timing::Qpc();
          pending.previous_phase_reported_ordinal = observed;
        }
#endif
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      pending.base_feedback_probes = probes;
      if (balanced_tail && xefg_stage_timing::Enabled()) {
        pending.balanced_tail_base_probe_us =
            std::chrono::duration_cast<std::chrono::microseconds>(probe_time - pending.source.arrival).count();
      }
#endif
    }
    WaitForTarget(base_target);
    const auto waited_until = Clock::now();
    if (!pending.batch->media) pending.source.late_pacing_time += game_pacing->LateBaseWait(wait_begin, waited_until);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      pending.base_target_us = std::chrono::duration_cast<std::chrono::microseconds>(base_target - pending.source.arrival).count();
      pending.base_wait_us = std::chrono::duration_cast<std::chrono::microseconds>(waited_until - wait_begin).count();
    }
#endif
  }
  const auto submit_begin = Clock::now();
  const auto result = PresentPhysical(pending, sync, flags, 0, current, pending.last_read);
  counters_.last_present_result = result;
  if (result == S_OK) {
    ++counters_.accepted_app_presents;
    ++counters_.base_callbacks;
    ++counters_.backend_sequence;
    receipt->backend_sequence = counters_.backend_sequence;
    counters_.last_source_epoch = pending.source.epoch;
    counters_.last_source_sequence = pending.source.sequence;
    last_base_submit_begin_ = submit_begin;
    last_base_submitted_ = Clock::now();
    last_base_release_ = pending.base_release;
    if (FAILED(chain_->GetLastPresentCount(&last_base_ordinal_))) last_base_ordinal_ = 0;
    if (current_settings_.enabled && pending.source.input_slot.has_value() && pending.source.epoch != 0) {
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

inline void Window::Disable() noexcept {
  pending_.reset();
  ResetHistory();
  ApplySettings(settings_());
  counters_.enabled = false;
  PublishStatus();
}

inline HRESULT Window::Drain(RecordingLane& lane) noexcept {
  const auto result = SealRecording(lane);
  if (FAILED(result) || lane.done->GetCompletedValue() >= lane.last) return result;
  return lane.done->SetEventOnCompletion(lane.last, nullptr);
}

inline void Window::BeginResize() noexcept {
  if (worker_ == nullptr) return;
  present_fence_.ReleasePending();
  auto result = input_ ? Drain(*input_) : S_OK;
  if (SUCCEEDED(result)) result = Drain(output_);
  counters_.sdk_return_code = static_cast<uint32_t>(result);
  if (FAILED(result)) return;
  pending_.reset();
  ResetHistory();
  ApplySettings({});
  const auto retire = [](RecordingLane& lane) {
    for (auto& recording : lane.recordings) {
      recording.gui_binding.RetireCompleted();
      recording.color_binding.RetireCompleted();
      recording.images.reset();
      recording.source.Reset();
      recording.destination.Reset();
      recording.gui_source.Reset();
      recording.gui_destination.Reset();
    }
  };
  retire(output_);
  if (input_) retire(*input_);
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
  PublishStatus();
  return WindowResult::READY;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
