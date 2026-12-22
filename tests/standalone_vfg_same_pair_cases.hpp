/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>

#include "../temporal/vfg_endpoint_dx12.hpp"
#include "standalone_vfg_native_intake_cases.hpp"

namespace standalone_vfg_same_pair_cases {
namespace native = standalone_vfg_native_intake_cases;
namespace vfg = native::vfg;
namespace abi = native::backend::vfg::internal;
namespace detours = native::detours;
using native::Check;
using native::ComPtr;
using namespace std::chrono_literals;

inline constexpr std::array<uint8_t, 3> PHASE_STAMPS{61, 113, 179};
inline constexpr uint32_t ALPHA_BYTE = 3;
inline constexpr uint32_t ALL_PHASES = (1u << 1) | (1u << 2) | (1u << 3);
inline constexpr uint32_t FIRST_PHASE_BIT = 1u << 1;
inline constexpr uint32_t LAST_PHASE_BIT = 1u << PHASE_STAMPS.size();
inline constexpr uint64_t RELEASE_EXPORT_VALUE = 2;
inline constexpr int CUDA_EXPORT_ERROR = 999;

enum class Scenario { NORMAL, CUDA_EXPORT_FAILURE, D3D_OBSERVATION_FAILURE };

struct SdkCall {
  abi::Effect effect = nullptr;
  uint32_t phase = 0;
  int asynchronous = 0;
  const void* previous = nullptr;
  const void* current = nullptr;
  void* destination = nullptr;
  unsigned int copies = 0;
  abi::CudaPointer copied_from = 0, copied_to = 0;
  size_t copied_bytes = 0;
  abi::CudaStream copy_stream = nullptr;
  uint64_t output_value = 0;
};

struct PhaseProbe {
  std::atomic<DWORD> worker_thread{0};
  std::array<abi::SharedHandle, PHASE_STAMPS.size()> observation_permits;
  std::array<std::atomic<abi::CudaEvent>, PHASE_STAMPS.size()> output_events{};
  std::atomic_uint observation_entered{0}, observation_released{0};
  abi::CudaStream stream = nullptr;
  abi::CudaSemaphore input_semaphore = nullptr;
  ID3D12Fence* output_fence = nullptr;
  Scenario scenario = Scenario::NORMAL;
  size_t output_bytes = 0;
  int (WINAPI* stamp_pixel)(abi::CudaPointer, unsigned char, size_t, abi::CudaStream) = nullptr;
  SdkCall binding;
  std::array<SdkCall, PHASE_STAMPS.size()> calls;
  std::atomic_uint entered_phase{0}, returned_phase{0}, exported{0};
  std::atomic_uint output_imports{0};
  std::atomic_bool inject_export_failure{false};
  std::atomic_uint export_failures{0};
  std::atomic_uint d3d_lag_reads{0}, d3d_registration_failures{0};
  unsigned int destination_binds = 0;
  bool pending_export = false, pending_event = false;
};

inline std::atomic<PhaseProbe*> active{nullptr};
inline decltype(abi::VfxApi::set_u32) real_set_u32 = nullptr;
inline decltype(abi::VfxApi::set_image) real_set_image = nullptr;
inline decltype(abi::VfxApi::run) real_run = nullptr;
inline decltype(abi::CudaApi::copy_device_to_device) real_copy = nullptr;
inline decltype(abi::CudaApi::import_memory) real_import = nullptr;
inline decltype(abi::CudaApi::wait) real_wait = nullptr;
inline decltype(abi::CudaApi::signal) real_signal = nullptr;
inline decltype(abi::CudaApi::record_event) real_record_event = nullptr;
inline decltype(abi::CudaApi::synchronize_event) real_sync_event = nullptr;
using FenceCompletedValue = UINT64(STDMETHODCALLTYPE*)(ID3D12Fence*);
using FenceRegisterWait = HRESULT(STDMETHODCALLTYPE*)(ID3D12Fence*, UINT64, HANDLE);
inline FenceCompletedValue real_completed_value = nullptr;
inline FenceRegisterWait real_register_wait = nullptr;
inline thread_local bool observe_first_d3d_export = false;

inline PhaseProbe* OnWorker() noexcept {
  auto* probe = active.load(std::memory_order_acquire);
  return (probe != nullptr && probe->worker_thread.load(std::memory_order_acquire) == GetCurrentThreadId()
              ? probe : nullptr);
}

inline int WINAPI RecordImport(abi::CudaMemory* memory, const abi::MemoryImport* desc) {
  const auto result = real_import(memory, desc);
  if (auto* probe = OnWorker(); probe != nullptr && result == 0) probe->output_imports.fetch_add(1, std::memory_order_release);
  return result;
}

inline int __cdecl RecordPhase(abi::Effect effect, const char* selector, unsigned int value) {
  const auto result = real_set_u32(effect, selector, value);
  if (auto* probe = OnWorker(); result == 0 && probe != nullptr && std::strcmp(selector, "FrameIndex") == 0) {
    probe->binding.phase = value;
  }
  return result;
}

inline int __cdecl RecordImage(abi::Effect effect, const char* selector, abi::Image* image) {
  const auto result = real_set_image(effect, selector, image);
  if (auto* probe = OnWorker(); result == 0 && probe != nullptr && image != nullptr) {
    if (std::strcmp(selector, "SrcImage0") == 0) {
      probe->binding.previous = image->pixels;
    } else if (std::strcmp(selector, "SrcImage1") == 0) {
      probe->binding.current = image->pixels;
    } else if (std::strcmp(selector, "DstImage0") == 0) {
      probe->binding.destination = image->pixels;
      ++probe->destination_binds;
    }
  }
  return result;
}

inline int WINAPI RecordStream(const abi::CudaSemaphore* fences, const abi::FenceWait* values,
                               unsigned int count, abi::CudaStream stream) {
  const auto result = real_wait(fences, values, count, stream);
  if (auto* probe = OnWorker(); result == 0 && probe != nullptr && probe->stream == nullptr && count == 1) {
    probe->stream = stream;
    probe->input_semaphore = fences[0];
  }
  return result;
}

inline int __cdecl StampRun(abi::Effect effect, int asynchronous) {
  auto* probe = OnWorker();
  if (probe == nullptr) return real_run(effect, asynchronous);
  const auto phase = probe->binding.phase;
  probe->entered_phase.store(phase, std::memory_order_release);
  const auto result = real_run(effect, asynchronous);
  probe->returned_phase.store(phase, std::memory_order_release);
  if (result != 0) return result;
  const auto index = probe->exported.load(std::memory_order_relaxed);
  const auto& binding = probe->binding;
  if (probe->pending_export || index >= probe->calls.size() || probe->stream == nullptr
      || binding.previous == nullptr || binding.destination == nullptr) {
    return abi::NVCV_ERR_GENERAL;
  }
  probe->calls[index] = binding;
  probe->calls[index].effect = effect;
  probe->calls[index].asynchronous = asynchronous;
  // Make I1 match the first endpoint's RGB after the SDK Run. The independent
  // alpha stamps still detect overwritten outputs without changing that RGB.
  if (index == 0) {
    const auto copied = real_copy(reinterpret_cast<abi::CudaPointer>(binding.destination),
                                  reinterpret_cast<abi::CudaPointer>(binding.previous), probe->output_bytes, probe->stream);
    if (copied != 0) return abi::NVCV_ERR_GENERAL;
  }
  const auto stamped = probe->stamp_pixel(reinterpret_cast<abi::CudaPointer>(binding.destination) + ALPHA_BYTE,
                                         PHASE_STAMPS[index], 1, probe->stream);
  probe->pending_export = (stamped == 0);
  return (stamped == 0 ? result : abi::NVCV_ERR_GENERAL);
}

inline int WINAPI RecordExportCopy(abi::CudaPointer destination, abi::CudaPointer source,
                                   size_t bytes, abi::CudaStream stream) {
  const auto result = real_copy(destination, source, bytes, stream);
  // The export interval starts after the real Run and ends at the phase
  // signal. Any copies issued inside the SDK are outside that interval.
  if (auto* probe = OnWorker(); result == 0 && probe != nullptr && probe->pending_export) {
    auto& call = probe->calls[probe->exported.load(std::memory_order_relaxed)];
    ++call.copies;
    call.copied_from = source;
    call.copied_to = destination;
    call.copied_bytes = bytes;
    call.copy_stream = stream;
  }
  return result;
}

inline int WINAPI RecordOutputSignal(const abi::CudaSemaphore* fences, const abi::FenceSignal* values,
                                     unsigned int count, abi::CudaStream stream) {
  auto* probe = OnWorker();
  if (probe == nullptr || !probe->pending_export || probe->stream != stream) return real_signal(fences, values, count, stream);
  const auto index = probe->exported.load(std::memory_order_relaxed);
  if (index + 1 == probe->calls.size()) {
    // The input semaphore belongs to this fixture's one pair. Hold the real
    // GPU timeline before the last export signal, even after the CPU is let through.
    const abi::FenceWait gate{.value = RELEASE_EXPORT_VALUE};
    if (const auto waited = real_wait(&probe->input_semaphore, &gate, 1, stream); waited != 0) return waited;
  }
  const auto result = real_signal(fences, values, count, stream);
  probe->pending_export = false;
  if (result == 0 && count == 1) {
    probe->calls[index].output_value = values[0].value;
    probe->pending_event = true;
    probe->exported.store(index + 1, std::memory_order_release);
  }
  return result;
}

inline int WINAPI RecordOutputEvent(abi::CudaEvent event, abi::CudaStream stream) {
  const auto result = real_record_event(event, stream);
  if (auto* probe = OnWorker(); probe != nullptr && probe->pending_event && probe->stream == stream) {
    probe->pending_event = false;
    if (result == 0) {
      probe->output_events[probe->exported.load(std::memory_order_relaxed) - 1].store(event, std::memory_order_release);
    }
  }
  return result;
}

inline int WINAPI ObserveExportCompletion(abi::CudaEvent event) {
  auto* probe = active.load(std::memory_order_acquire);
  if (probe == nullptr || event == nullptr || GetCurrentThreadId() == probe->worker_thread.load(std::memory_order_acquire)) {
    return real_sync_event(event);
  }
  for (size_t index = 0; index < probe->output_events.size(); ++index) {
    if (probe->output_events[index].load(std::memory_order_acquire) != event) continue;
    // Match only the per-export events created by the generator, outside the
    // SDK and on the background output path.
    const auto bit = 1u << (index + 1);
    probe->observation_entered.fetch_or(bit, std::memory_order_release);
    if (WaitForSingleObject(probe->observation_permits[index].handle, 20000) == WAIT_OBJECT_0) {
      probe->observation_released.fetch_or(bit, std::memory_order_release);
    }
    const auto result = real_sync_event(event);
    if (result == 0 && bit == LAST_PHASE_BIT && probe->inject_export_failure.exchange(false, std::memory_order_acq_rel)) {
      probe->export_failures.fetch_add(1, std::memory_order_release);
      return CUDA_EXPORT_ERROR;
    }
    if (result == 0 && bit == FIRST_PHASE_BIT && probe->scenario == Scenario::D3D_OBSERVATION_FAILURE) {
      observe_first_d3d_export = true;
    }
    return result;
  }
  return real_sync_event(event);
}

inline UINT64 STDMETHODCALLTYPE LagFirstD3DObservation(ID3D12Fence* fence) {
  const auto completed = real_completed_value(fence);
  auto* probe = active.load(std::memory_order_acquire);
  if (!observe_first_d3d_export || probe == nullptr || fence != probe->output_fence || completed == UINT64_MAX) return completed;
  const auto first_value = probe->calls.front().output_value;
  if (completed < first_value) return completed;
  // Only the publisher of I1 sees the stale value, before the failed
  // registration and on its recheck. The underlying fence stays signalled.
  const auto reads = probe->d3d_lag_reads.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (reads == 2) observe_first_d3d_export = false;
  return first_value - 1;
}

inline HRESULT STDMETHODCALLTYPE FailFirstD3DRegistration(ID3D12Fence* fence, UINT64 value, HANDLE event) {
  auto* probe = active.load(std::memory_order_acquire);
  if (observe_first_d3d_export && probe != nullptr && fence == probe->output_fence && event == nullptr
      && value == probe->calls.front().output_value && probe->d3d_lag_reads.load(std::memory_order_acquire) == 1
      && probe->d3d_registration_failures.load(std::memory_order_relaxed) == 0) {
    probe->d3d_registration_failures.fetch_add(1, std::memory_order_release);
    return E_FAIL;
  }
  return real_register_wait(fence, value, event);
}

inline void Run(const std::filesystem::path& sdk_root, Scenario scenario) {
  using native::HEIGHT;
  using native::WIDTH;
  constexpr auto FORMAT = native::fixture::FORMAT;
  const bool fail_last_export = scenario == Scenario::CUDA_EXPORT_FAILURE;
  const bool fail_first_d3d = scenario == Scenario::D3D_OBSERVATION_FAILURE;
  Check(sdk_root.is_absolute() && std::filesystem::is_directory(sdk_root), "VFG same-pair requires an absolute SDK root");
  d3d12_test::Gpu gpu(true, WIDTH, HEIGHT);
  auto pair = std::make_shared<vfg::Batch>();
  pair->generation = 1;
  pair->previous = 0;
  pair->current = 1;
  pair->reference_sequence = 1;
  pair->input_value = 1;
  pair->multiplier = 4;
  pair->on_demand = scenario == Scenario::NORMAL;
  if (scenario != Scenario::CUDA_EXPORT_FAILURE) pair->streamline_multiplier = pair->multiplier;

  vfg::Worker worker;
  worker.device = gpu.device;
  worker.d3d_done = gpu.fence;
  worker.model_done = gpu.fence;
  worker.sdk_directory = sdk_root;
  worker.request = {.revision = 1, .surface = {.width = WIDTH, .height = HEIGHT, .format = FORMAT}, .enabled = true};
  worker.ResetPhaseTiming(pair->generation);
  worker.input_arrived.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  worker.input_cancelled.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  worker.output_changed.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  Check(worker.input_arrived && worker.input_cancelled && worker.output_changed, "VFG same-pair worker events");
  PhaseProbe probe{.scenario = scenario};
  for (auto& permit : probe.observation_permits) {
    permit.handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Check(permit.handle != nullptr, "VFG same-pair output observation permit");
  }
  abi::Module driver, core;
  ComPtr<ID3D12Fence> input_fence;
  std::array<detours::Record, 2> d3d_records;
  const std::array d3d_hooks{
      detours::Hook{"VFG fixture D3D fence observation", reinterpret_cast<void**>(&real_completed_value),
                    reinterpret_cast<void*>(&LagFirstD3DObservation), &d3d_records[0]},
      detours::Hook{"VFG fixture D3D fence wait registration", reinterpret_cast<void**>(&real_register_wait),
                    reinterpret_cast<void*>(&FailFirstD3DRegistration), &d3d_records[1]},
  };
  std::array<detours::Record, 9> records;
  const std::array hooks{
      detours::Hook{"VFG fixture phase index", reinterpret_cast<void**>(&real_set_u32), reinterpret_cast<void*>(&RecordPhase), &records[0]},
      detours::Hook{"VFG fixture image", reinterpret_cast<void**>(&real_set_image), reinterpret_cast<void*>(&RecordImage), &records[1]},
      detours::Hook{"VFG fixture Run", reinterpret_cast<void**>(&real_run), reinterpret_cast<void*>(&StampRun), &records[2]},
      detours::Hook{"VFG fixture stream", reinterpret_cast<void**>(&real_wait), reinterpret_cast<void*>(&RecordStream), &records[3]},
      detours::Hook{"VFG fixture output fence", reinterpret_cast<void**>(&real_signal), reinterpret_cast<void*>(&RecordOutputSignal), &records[4]},
      detours::Hook{"VFG fixture output event", reinterpret_cast<void**>(&real_record_event), reinterpret_cast<void*>(&RecordOutputEvent), &records[5]},
      detours::Hook{"VFG fixture output copy", reinterpret_cast<void**>(&real_copy), reinterpret_cast<void*>(&RecordExportCopy), &records[6]},
      detours::Hook{"VFG fixture export observation", reinterpret_cast<void**>(&real_sync_event),
                    reinterpret_cast<void*>(&ObserveExportCompletion), &records[7]},
      detours::Hook{"VFG fixture output import", reinterpret_cast<void**>(&real_import), reinterpret_cast<void*>(&RecordImport), &records[8]},
  };
  std::promise<void> stopped;
  auto worker_stopped = stopped.get_future();
  std::thread generator([&] {
    probe.worker_thread.store(GetCurrentThreadId(), std::memory_order_release);
    vfg::RunGeneratorWorker(worker);
    stopped.set_value();
  });
  const auto cleanup = [&](void*) {
    for (const auto& permit : probe.observation_permits) {
      SetEvent(permit.handle);
    }
    if (input_fence != nullptr && input_fence->GetCompletedValue() < RELEASE_EXPORT_VALUE) {
      input_fence->Signal(RELEASE_EXPORT_VALUE);
    }
    pair->output_closed.store(true, std::memory_order_release);
    worker.Stop();
    if (!native::PumpUntil(15s, [&] { return worker_stopped.wait_for(0s) == std::future_status::ready; })) {
      std::cerr << "FAIL VFG same-pair worker retirement timed out\n" << std::flush;
      std::_Exit(EXIT_FAILURE);
    }
    generator.join();
    for (const auto& hook : hooks) {
      if (hook.record->target != nullptr) detours::Detach(hook);
    }
    for (const auto& hook : d3d_hooks) {
      if (hook.record->target != nullptr) detours::Detach(hook);
    }
    active.store(nullptr, std::memory_order_release);
  };
  const std::unique_ptr<void, decltype(cleanup)> stop_worker(&worker, cleanup);
  Check(native::PumpUntil(30s, [&] {
          std::shared_lock lock(worker.mutex);
          return worker.availability != native::backend::VfgAvailability::DISABLED
              && worker.availability != native::backend::VfgAvailability::WARMING;
        }), "VFG same-pair SDK model load timed out");
  std::shared_ptr<vfg::Images> images;
  {
    std::shared_lock lock(worker.mutex);
    Check(worker.availability == native::backend::VfgAvailability::READY, "VFG same-pair SDK model did not become ready");
    images = worker.images;
  }
  Check(images && GetModuleHandleExW(0, L"NVVideoEffects.dll", &core.handle)
            && GetModuleHandleExW(0, L"nvcuda.dll", &driver.handle), "VFG same-pair loaded SDK and driver");
  input_fence = images->input_ready;
  probe.output_fence = images->image_ready.Get();
  probe.output_bytes = static_cast<size_t>(images->inputs[pair->previous].buffer->GetDesc().Width);
  probe.inject_export_failure.store(fail_last_export, std::memory_order_release);
  const auto resolve = [](HMODULE module, const char* name, auto* target) {
    *target = std::bit_cast<std::remove_reference_t<decltype(*target)>>(GetProcAddress(module, name));
    Check(*target != nullptr, name);
  };
  resolve(core.handle, "NvVFX_SetU32", &real_set_u32);
  resolve(core.handle, "NvVFX_SetImage", &real_set_image);
  resolve(core.handle, "NvVFX_Run", &real_run);
  resolve(driver.handle, "cuMemcpyDtoDAsync_v2", &real_copy);
  resolve(driver.handle, "cuImportExternalMemory", &real_import);
  resolve(driver.handle, "cuWaitExternalSemaphoresAsync", &real_wait);
  resolve(driver.handle, "cuSignalExternalSemaphoresAsync", &real_signal);
  resolve(driver.handle, "cuEventRecord", &real_record_event);
  resolve(driver.handle, "cuEventSynchronize", &real_sync_event);
  resolve(driver.handle, "cuMemsetD8Async", &probe.stamp_pixel);
  size_t failed = 0;
  Check(detours::AttachAll(hooks, &failed) == hooks.size(), "VFG same-pair observation detours");
  if (fail_first_d3d) {
    const auto vtable = *reinterpret_cast<void***>(probe.output_fence);
    real_completed_value = reinterpret_cast<FenceCompletedValue>(vtable[8]);
    real_register_wait = reinterpret_cast<FenceRegisterWait>(vtable[9]);
    Check(detours::AttachAll(d3d_hooks, &failed) == d3d_hooks.size(), "VFG same-pair bounded D3D observation fault detours");
  }
  active.store(&probe, std::memory_order_release);

  const auto before = gpu.Texture(WIDTH, HEIGHT, FORMAT);
  const auto after = gpu.Texture(WIDTH, HEIGHT, FORMAT);
  native::fixture::Upload(&gpu, before.Get(), native::MovingColor(304));
  native::fixture::Upload(&gpu, after.Get(), native::MovingColor(344));
  for (const auto& [texture, slot] : std::array{std::pair{before.Get(), pair->previous}, std::pair{after.Get(), pair->current}}) {
    const auto& input = images->inputs[slot];
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = input.buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                                .PlacedFootprint = input.footprint};
    gpu.Transition(texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.Transition(input.buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    gpu.Transition(input.buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  }
  gpu.Submit();
  const auto release_input = [&] {
    Check(gpu.queue->Signal(images->input_ready.Get(), pair->input_value) == S_OK, "VFG same-pair ordered input fence");
  };
  if (!pair->streamline_multiplier) release_input();
  {
    std::unique_lock lock(worker.mutex);
    pair->queued_at = vfg::Clock::now();
    worker.jobs.push_back(pair);
    worker.wake.notify_all();
  }
  if (pair->streamline_multiplier) {
    Check(native::PumpUntil(8s, [&] { return probe.output_imports.load(std::memory_order_acquire) == PHASE_STAMPS.size(); })
              && probe.entered_phase.load(std::memory_order_acquire) == 0
              && images->input_ready->GetCompletedValue() < pair->input_value,
          "VFG imported three requested outputs without running ahead of the input fence");
    release_input();
  }

  const auto submitted = [&](uint32_t phase) {
    return pair->phases[phase - 1].entered[static_cast<size_t>(vfg::ModelStage::CUDA)].load(std::memory_order_acquire)
        != vfg::Clock::time_point{};
  };
  if (!native::PumpUntil(8s, [&] {
        return probe.exported.load(std::memory_order_acquire) == PHASE_STAMPS.size() && submitted(3)
            && probe.observation_entered.load(std::memory_order_acquire) == FIRST_PHASE_BIT;
      })) {
    const auto returned = probe.returned_phase.load(std::memory_order_acquire);
    const auto entered = probe.entered_phase.load(std::memory_order_acquire);
    std::cerr << "VFG export observation held: SDK Run entered=" << entered << " returned=" << returned
              << " exports=" << probe.exported.load(std::memory_order_acquire)
              << " observation_entered=" << probe.observation_entered.load(std::memory_order_acquire)
              << " observation_released=" << probe.observation_released.load(std::memory_order_acquire)
              << " fence=" << images->image_ready->GetCompletedValue() << '\n';
    Check(entered <= returned, "VFG timed out inside NvVFX_Run while I1 observation was held");
    Check(false, "VFG timed out reaching three submitted phases with output observation still at I1");
  }
  const auto& first = probe.calls.front();
  Check(probe.destination_binds == 1 && first.destination != nullptr,
        "VFG binds one shared SDK destination for the three-phase pair");
  for (uint32_t phase = 1; phase <= PHASE_STAMPS.size(); ++phase) {
    const auto& call = probe.calls[phase - 1];
    const auto output_event = probe.output_events[phase - 1].load(std::memory_order_acquire);
    Check(output_event != nullptr && call.output_value != 0, "VFG records a real CUDA event and fence value for each export");
    for (uint32_t earlier = 0; earlier + 1 < phase; ++earlier) {
      Check(output_event != probe.output_events[earlier].load(std::memory_order_acquire)
                && probe.calls[earlier].output_value < call.output_value,
            "VFG uses different CUDA events and ordered export fence values");
    }
    Check(submitted(phase) && call.phase == phase && call.asynchronous == 1 && call.effect != nullptr
              && call.effect == first.effect && call.previous != nullptr && call.current != nullptr
              && call.previous != call.current && call.previous == first.previous && call.current == first.current
              && call.destination == first.destination && call.destination != call.previous && call.destination != call.current,
          "VFG uses one effect, one input pair and one SDK destination in phase order");
    if (phase < PHASE_STAMPS.size()) {
      const auto sdk_destination = reinterpret_cast<abi::CudaPointer>(call.destination);
      Check(call.copies == 1 && call.copy_stream == probe.stream && call.copied_from == sdk_destination
                && call.copied_to != 0 && call.copied_to != sdk_destination,
            "VFG exports each earlier phase once on the model stream before signaling its output");
    } else {
      Check(call.copies == 0, "VFG publishes the final phase directly from the SDK destination");
    }
  }
  Check(probe.calls[0].copied_to != probe.calls[1].copied_to, "VFG exports the first two phases to distinct CUDA destinations");
  Check(native::PumpUntil(8s, [&] {
          return images->image_ready->GetCompletedValue() == probe.calls[1].output_value;
        }), "VFG GPU completes I1 and I2 before CPU observation while I3's export remains held");
  Check(probe.observation_released.load(std::memory_order_acquire) == 0 && pair->ready_phases.load() == 0
            && !pair->finished.load() && pair->HoldsInput(pair->previous) && pair->HoldsInput(pair->current),
        "VFG keeps both inputs and publishes nothing before observing completed exports");

  namespace playout = vfg::pacing::playout;
  constexpr playout::Group group{.source = {1, 1, 2, 1}, .base_at = 32., .base_tail_ms = 1., .step_ms = 8.,
                                 .multiplier = 4, .natural_base_at = 32.};
  constexpr std::array opportunities{playout::Opportunity{16., 15.}, playout::Opportunity{24., 23.},
                                      playout::Opportunity{32., 31.}};
  const auto held_base = playout::Choose(group, {.source = group.source, .now = opportunities.back().writable_at,
      .opportunities = std::span(opportunities).last(1), .base_ready = true, .output = playout::Output::FIXED_GRID});
  Check(held_base.action == playout::Action::BASE && held_base.display_at == group.base_at,
        "VFG can select the ready B at its opportunity while output observation is held");

  const uint32_t expected_unavailable = (fail_first_d3d ? FIRST_PHASE_BIT : 0u);
  const uint32_t expected_ready = ALL_PHASES & ~(expected_unavailable | (fail_last_export ? LAST_PHASE_BIT : 0u));
  for (uint32_t phase = 1; phase <= PHASE_STAMPS.size(); ++phase) {
    const auto bit = 1u << phase;
    const auto mask = ((bit << 1) - 1u) & ALL_PHASES;
    const auto earlier = mask & ~bit;
    Check(native::PumpUntil(5s, [&] { return probe.observation_entered.load(std::memory_order_acquire) == mask; })
              && probe.observation_released.load(std::memory_order_acquire) == earlier,
          "VFG observes each export event in phase order");
    Check(SetEvent(probe.observation_permits[phase - 1].handle) != FALSE, "release one VFG export observation");
    if (phase == PHASE_STAMPS.size()) {
      Check(native::PumpUntil(5s, [&] { return probe.observation_released.load(std::memory_order_acquire) == mask; })
                && images->image_ready->GetCompletedValue() == probe.calls[1].output_value
                && pair->ready_phases.load(std::memory_order_acquire) == (earlier & expected_ready)
                && !pair->finished.load() && pair->HoldsInput(pair->previous) && pair->HoldsInput(pair->current),
            "VFG cannot publish I3 or retire its inputs while the real export fence is held");
      Check(input_fence->Signal(RELEASE_EXPORT_VALUE) == S_OK, "release the held VFG CUDA export on the input semaphore");
    }
    const auto ready = mask & expected_ready;
    const auto unavailable = mask & expected_unavailable;
    Check(native::PumpUntil(5s, [&] {
            const auto completed = images->image_ready->GetCompletedValue();
            return probe.observation_released.load(std::memory_order_acquire) == mask
                && completed != UINT64_MAX && completed >= probe.calls[phase - 1].output_value
                && pair->ready_phases.load(std::memory_order_acquire) == ready
                && pair->unavailable_phases.load(std::memory_order_acquire) == unavailable
                && (((ready | unavailable) & bit) != 0 || pair->finished.load(std::memory_order_acquire));
          }), "VFG publishes each successful GPU-ready phase independently");
    if ((unavailable & bit) != 0) {
      Check(probe.d3d_lag_reads.load(std::memory_order_acquire) == 2
                && probe.d3d_registration_failures.load(std::memory_order_acquire) == 1
                && gpu.device->GetDeviceRemovedReason() == S_OK
                && pair->outputs[phase - 1].buffer == nullptr && pair->ready_values[phase - 1] == 0,
            "VFG marks only I1 unavailable after the healthy-device D3D fence observation failure");
    } else if ((ready & bit) == 0) {
      Check(probe.export_failures.load(std::memory_order_acquire) == 1
                && pair->outputs[phase - 1].buffer == nullptr && pair->ready_values[phase - 1] == 0,
            "VFG withholds I3 when CUDA export observation fails despite a signalled D3D12 fence");
    } else {
      Check(pair->outputs[phase - 1].buffer != nullptr
                && pair->ready_values[phase - 1] == probe.calls[phase - 1].output_value,
            "VFG publishes the completed phase with its own output resource and fence value");
    }
    if (phase < PHASE_STAMPS.size()) {
      Check(!pair->finished.load() && pair->HoldsInput(pair->previous) && pair->HoldsInput(pair->current),
            "VFG retains both inputs while a later CUDA export is outstanding");
    }
  }
  Check(native::PumpUntil(5s, [&] { return pair->finished.load(std::memory_order_acquire); })
            && pair->inputs_retired.load() && !pair->HoldsInput(pair->previous) && !pair->HoldsInput(pair->current),
        "VFG retires the pair and its CUDA stream dependencies after the last phase");

  if (fail_first_d3d) {
    std::shared_lock lock(worker.mutex);
    Check(worker.availability == native::backend::VfgAvailability::READY && !worker.retrying_evaluation
              && gpu.device->GetDeviceRemovedReason() == S_OK,
          "VFG leaves the healthy backend available after the pair retires with only I1 unavailable");
  }
  if (fail_last_export || fail_first_d3d) {
    if (fail_last_export) {
      std::shared_lock lock(worker.mutex);
      Check(worker.runtime_result == CUDA_EXPORT_ERROR && worker.availability == native::backend::VfgAvailability::READY
                && worker.retrying_evaluation,
            "VFG reports the retired CUDA export error and leaves a retry available for the next pair");
    }
    // Let the production selector consume the two actual ready outputs.
    std::array<playout::Phase, PHASE_STAMPS.size()> phases{};
    const auto ready = pair->ready_phases.load(std::memory_order_acquire)
        & ~pair->unavailable_phases.load(std::memory_order_acquire);
    for (uint32_t phase = 1; phase <= phases.size(); ++phase) {
      if ((ready & (1u << phase)) != 0) {
        phases[phase - 1] = {.index = phase, .state = playout::PhaseState::READABLE, .readable_at = 0., .tail_ms = 1.};
      }
    }
    playout::Observation observed{.source = group.source, .phases = phases, .base_ready = true,
                                    .output = playout::Output::FIXED_GRID};
    for (size_t slot = 0; slot < opportunities.size(); ++slot) {
      observed.now = opportunities[slot].writable_at;
      observed.opportunities = std::span(opportunities).subspan(slot);
      const auto choice = playout::Choose(group, observed);
      if (slot < 2) {
        const auto expected_phase = slot + (fail_first_d3d ? 2 : 1);
        Check(choice.action == playout::Action::IMAGE && choice.phase == expected_phase
                  && choice.display_at == opportunities[slot].display_at,
              "VFG selects the two GPU-ready phases in order after a single phase failure");
        observed.last_phase = choice.phase;
      } else {
        Check(choice.action == playout::Action::BASE && choice.display_at == group.base_at,
              "VFG selects B at its assigned opportunity after the two successful exports");
      }
    }
  }

  if (!fail_first_d3d) {
    const auto& first_output = pair->outputs.front();
    native::backend::vfg::EndpointComparison endpoints;
    Check(endpoints.Initialize(gpu.device.Get(), WIDTH, HEIGHT, first_output.footprint.Footprint.RowPitch, FORMAT) == S_OK,
          "VFG initializes the offline comparison after retiring the real pair");
    bool matches_endpoint = false;
    Check(endpoints.Compare(images->inputs[pair->previous].buffer.Get(), images->inputs[pair->current].buffer.Get(),
                            first_output.buffer.Get(), &matches_endpoint) == S_OK && matches_endpoint,
          "VFG published a GPU-ready I1 whose RGB matches one endpoint");
  }

  const auto stamps = gpu.Buffer(PHASE_STAMPS.size(), D3D12_HEAP_TYPE_READBACK);
  const size_t first_published = (fail_first_d3d ? 1 : 0);
  const size_t end_published = PHASE_STAMPS.size() - (fail_last_export ? 1 : 0);
  for (size_t index = first_published; index < end_published; ++index) {
    const auto& output = pair->outputs[index];
    if (const auto& call = probe.calls[index]; call.copies != 0) {
      Check(call.copied_bytes == output.buffer->GetDesc().Width, "VFG exports the complete phase buffer");
    }
    for (size_t earlier = first_published; earlier < index; ++earlier) {
      Check(output.buffer.Get() != pair->outputs[earlier].buffer.Get() && pair->ready_values[earlier] < pair->ready_values[index],
            "VFG publishes one stable resource and increasing fence value per phase");
    }
    gpu.Transition(output.buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.list->CopyBufferRegion(stamps.Get(), index, output.buffer.Get(), output.footprint.Offset + ALPHA_BYTE, 1);
    gpu.Transition(output.buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  }
  gpu.Retain(stamps.Get());
  gpu.Submit();
  void* pixels = nullptr;
  const D3D12_RANGE observed{first_published, end_published}, unwritten{0, 0};
  Check(stamps->Map(0, &observed, &pixels) == S_OK && pixels != nullptr, "VFG phase stamp readback");
  const bool matches = std::memcmp(static_cast<const uint8_t*>(pixels) + first_published,
                                   PHASE_STAMPS.data() + first_published, end_published - first_published) == 0;
  stamps->Unmap(0, &unwritten);
  Check(matches, "VFG each output retains its own Run's image after the third Run and pair retirement");
  std::cout << "PASS standalone NVIDIA VFG same-pair async SDK Run, per-phase publication and pixels"
            << " sdk_destination_binds=" << probe.destination_binds
            << " export_copies=" << probe.calls[0].copies << '/' << probe.calls[1].copies << '/' << probe.calls[2].copies
            << " observation_entered=" << probe.observation_entered.load()
            << " observation_released=" << probe.observation_released.load()
            << " injected_export_failures=" << probe.export_failures.load()
            << " injected_d3d_lag_reads=" << probe.d3d_lag_reads.load()
            << " injected_d3d_registration_failures=" << probe.d3d_registration_failures.load()
            << " ready_mask=" << pair->ready_phases.load() << " unavailable_mask=" << pair->unavailable_phases.load()
            << " evidence=NATIVE_GPU\n";
}

}  // namespace standalone_vfg_same_pair_cases

#endif
