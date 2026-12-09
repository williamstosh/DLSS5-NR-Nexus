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
};

struct PhaseProbe {
  std::atomic<DWORD> worker_thread{0};
  HANDLE gate_handle = nullptr;
  abi::CudaSemaphore gate = nullptr;
  abi::CudaStream stream = nullptr;
  decltype(abi::CudaApi::import_fence) import_fence = nullptr;
  decltype(abi::CudaApi::destroy_fence) destroy_fence = nullptr;
  int (WINAPI* stamp_pixel)(abi::CudaPointer, unsigned char, size_t, abi::CudaStream) = nullptr;
  SdkCall binding;
  std::array<SdkCall, PHASE_STAMPS.size()> calls;
  std::atomic_uint entered_phase{0}, returned_phase{0}, exported{0};
  std::atomic_bool fail_first_map{false};
  std::atomic_uint injected_maps{0};
  const vfg::Batch* pair = nullptr;
  unsigned int destination_binds = 0;
  bool pending_export = false;
};

inline std::atomic<PhaseProbe*> active{nullptr};
inline decltype(abi::VfxApi::set_u32) real_set_u32 = nullptr;
inline decltype(abi::VfxApi::set_image) real_set_image = nullptr;
inline decltype(abi::VfxApi::run) real_run = nullptr;
inline decltype(abi::CudaApi::copy_device_to_device) real_copy = nullptr;
inline decltype(abi::CudaApi::wait) real_wait = nullptr;
inline decltype(abi::CudaApi::signal) real_signal = nullptr;
inline decltype(abi::CudaApi::synchronize) real_sync = nullptr;
using ResourceMap = HRESULT(STDMETHODCALLTYPE*)(ID3D12Resource*, UINT, const D3D12_RANGE*, void**);
inline ResourceMap real_map = nullptr;

inline PhaseProbe* OnWorker() noexcept {
  auto* probe = active.load(std::memory_order_acquire);
  return (probe != nullptr && probe->worker_thread.load(std::memory_order_acquire) == GetCurrentThreadId()
              ? probe : nullptr);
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
  if (auto* probe = OnWorker(); result == 0 && probe != nullptr && probe->stream == nullptr) {
    probe->stream = stream;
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
  if (probe->pending_export || index >= probe->calls.size() || probe->stream == nullptr || binding.destination == nullptr) {
    return abi::NVCV_ERR_GENERAL;
  }
  probe->calls[index] = binding;
  probe->calls[index].effect = effect;
  probe->calls[index].asynchronous = asynchronous;
  // Use alpha so the stamp cannot turn an RGB endpoint duplicate into a
  // certified new image. The same-stream export must preserve this byte.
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

inline int WINAPI HoldCompletion(const abi::CudaSemaphore* fences, const abi::FenceSignal* values,
                                 unsigned int count, abi::CudaStream stream) {
  auto* probe = OnWorker();
  if (probe == nullptr || !probe->pending_export || probe->stream != stream) {
    return real_signal(fences, values, count, stream);
  }
  probe->pending_export = false;
  if (probe->gate == nullptr) {
    const abi::FenceImport import{.type = abi::D3D12_FENCE_HANDLE, .win32 = {.handle = probe->gate_handle}};
    if (const int result = probe->import_fence(&probe->gate, &import); result != 0) return result;
  }
  const auto index = probe->exported.load(std::memory_order_relaxed);
  const abi::FenceWait gate{.value = index + 1};
  if (const int result = real_wait(&probe->gate, &gate, 1, stream); result != 0) return result;
  const auto result = real_signal(fences, values, count, stream);
  if (result == 0) {
    probe->exported.store(index + 1, std::memory_order_release);
  }
  return result;
}

inline int WINAPI RetireGate(abi::CudaStream stream) {
  const auto result = real_sync(stream);
  if (auto* probe = OnWorker(); result == 0 && probe != nullptr && probe->stream == stream && probe->gate != nullptr) {
    const auto retired = probe->destroy_fence(probe->gate);
    if (retired != 0) return retired;
    probe->gate = nullptr;
  }
  return result;
}

inline HRESULT STDMETHODCALLTYPE FailFirstEndpointMap(ID3D12Resource* resource, UINT subresource,
                                                       const D3D12_RANGE* reads, void** mapped) {
  auto* probe = active.load(std::memory_order_acquire);
  if (probe != nullptr && probe->fail_first_map.load(std::memory_order_acquire) && subresource == 0
      && reads != nullptr && reads->Begin == 0 && reads->End > 0
      && reads->End == resource->GetDesc().Width && mapped != nullptr
      && probe->pair->phases[0].entered[static_cast<size_t>(vfg::ModelStage::VERIFYING)].load(std::memory_order_acquire)
          != vfg::Clock::time_point{}) {
    D3D12_HEAP_PROPERTIES heap{};
    if (SUCCEEDED(resource->GetHeapProperties(&heap, nullptr)) && heap.Type == D3D12_HEAP_TYPE_READBACK
        && probe->fail_first_map.exchange(false, std::memory_order_acq_rel)) {
      // The fixture releases only I1 here. EndpointComparison::Finish
      // reaches Map after retiring its actual comparison fence.
      *mapped = nullptr;
      probe->injected_maps.fetch_add(1, std::memory_order_release);
      return E_FAIL;
    }
  }
  return real_map(resource, subresource, reads, mapped);
}

inline void Run(const std::filesystem::path& sdk_root, bool fail_first_map = false) {
  using native::HEIGHT;
  using native::WIDTH;
  constexpr auto FORMAT = native::fixture::FORMAT;
  Check(sdk_root.is_absolute() && std::filesystem::is_directory(sdk_root), "VFG same-pair requires an absolute SDK root");
  d3d12_test::Gpu gpu(true, WIDTH, HEIGHT);
  ComPtr<ID3D12Fence> gate;
  abi::SharedHandle gate_handle;
  Check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&gate)) == S_OK
            && gpu.device->CreateSharedHandle(gate.Get(), nullptr, GENERIC_ALL, nullptr, &gate_handle.handle) == S_OK,
        "VFG same-pair shared CUDA completion gate");
  auto pair = std::make_shared<vfg::Batch>();
  pair->generation = 1;
  pair->previous = 0;
  pair->current = 1;
  pair->reference_sequence = 1;
  pair->input_value = 1;
  pair->multiplier = 4;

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
  PhaseProbe probe{.gate_handle = gate_handle.handle, .pair = pair.get()};
  abi::Module driver, core;
  ComPtr<ID3D12Resource> map_vtable_source;
  detours::Record map_record;
  const detours::Hook map_hook{"VFG fixture endpoint Map", reinterpret_cast<void**>(&real_map),
                               reinterpret_cast<void*>(&FailFirstEndpointMap), &map_record};
  std::array<detours::Record, 7> records;
  const std::array hooks{
      detours::Hook{"VFG fixture phase index", reinterpret_cast<void**>(&real_set_u32), reinterpret_cast<void*>(&RecordPhase), &records[0]},
      detours::Hook{"VFG fixture image", reinterpret_cast<void**>(&real_set_image), reinterpret_cast<void*>(&RecordImage), &records[1]},
      detours::Hook{"VFG fixture Run", reinterpret_cast<void**>(&real_run), reinterpret_cast<void*>(&StampRun), &records[2]},
      detours::Hook{"VFG fixture stream", reinterpret_cast<void**>(&real_wait), reinterpret_cast<void*>(&RecordStream), &records[3]},
      detours::Hook{"VFG fixture output fence", reinterpret_cast<void**>(&real_signal), reinterpret_cast<void*>(&HoldCompletion), &records[4]},
      detours::Hook{"VFG fixture stream retirement", reinterpret_cast<void**>(&real_sync), reinterpret_cast<void*>(&RetireGate), &records[5]},
      detours::Hook{"VFG fixture output copy", reinterpret_cast<void**>(&real_copy), reinterpret_cast<void*>(&RecordExportCopy), &records[6]},
  };
  std::promise<void> stopped;
  auto worker_stopped = stopped.get_future();
  std::thread generator([&] {
    probe.worker_thread.store(GetCurrentThreadId(), std::memory_order_release);
    vfg::RunGeneratorWorker(worker);
    stopped.set_value();
  });
  const auto cleanup = [&](void*) {
    // Release the complete timeline before Stop or join. A later NvVFX_Run
    // may itself wait for the stream, including on an error path.
    gate->Signal(PHASE_STAMPS.size());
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
    if (map_record.target != nullptr) {
      detours::Detach(map_hook);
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
  const auto resolve = [](HMODULE module, const char* name, auto* target) {
    *target = std::bit_cast<std::remove_reference_t<decltype(*target)>>(GetProcAddress(module, name));
    Check(*target != nullptr, name);
  };
  resolve(core.handle, "NvVFX_SetU32", &real_set_u32);
  resolve(core.handle, "NvVFX_SetImage", &real_set_image);
  resolve(core.handle, "NvVFX_Run", &real_run);
  resolve(driver.handle, "cuMemcpyDtoDAsync_v2", &real_copy);
  resolve(driver.handle, "cuWaitExternalSemaphoresAsync", &real_wait);
  resolve(driver.handle, "cuSignalExternalSemaphoresAsync", &real_signal);
  resolve(driver.handle, "cuStreamSynchronize", &real_sync);
  resolve(driver.handle, "cuImportExternalSemaphore", &probe.import_fence);
  resolve(driver.handle, "cuDestroyExternalSemaphore", &probe.destroy_fence);
  resolve(driver.handle, "cuMemsetD8Async", &probe.stamp_pixel);
  size_t failed = 0;
  Check(detours::AttachAll(hooks, &failed) == hooks.size(), "VFG same-pair observation detours");
  if (fail_first_map) {
    map_vtable_source = gpu.Buffer(sizeof(uint32_t), D3D12_HEAP_TYPE_READBACK);
    real_map = reinterpret_cast<ResourceMap>((*reinterpret_cast<void***>(map_vtable_source.Get()))[8]);
    Check(detours::AttachAll(std::span{&map_hook, 1}, &failed) == 1, "VFG endpoint Map fault detour");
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
  Check(gpu.queue->Signal(images->input_ready.Get(), pair->input_value) == S_OK, "VFG same-pair ordered input fence");
  {
    std::unique_lock lock(worker.mutex);
    pair->queued_at = vfg::Clock::now();
    worker.jobs.push_back(pair);
    worker.wake.notify_all();
  }

  const auto submitted = [&](uint32_t phase) {
    return pair->phases[phase - 1].entered[static_cast<size_t>(vfg::ModelStage::CUDA)].load(std::memory_order_acquire)
        != vfg::Clock::time_point{};
  };
  if (!native::PumpUntil(8s, [&] { return probe.exported.load(std::memory_order_acquire) == 3 && submitted(3); })) {
    const auto returned = probe.returned_phase.load(std::memory_order_acquire);
    const auto entered = probe.entered_phase.load(std::memory_order_acquire);
    std::cerr << "VFG gate held: SDK Run entered=" << entered << " returned=" << returned
              << " exports=" << probe.exported.load(std::memory_order_acquire)
              << " fence=" << images->image_ready->GetCompletedValue() << '\n';
    Check(entered <= returned, "VFG native gate timed out inside NvVFX_Run with the stream held");
    Check(false, "VFG timed out reaching three submitted phases while CUDA completion was held");
  }
  const auto& first = probe.calls.front();
  Check(probe.destination_binds == 1 && first.destination != nullptr,
        "VFG binds one shared SDK destination for the three-phase pair");
  for (uint32_t phase = 1; phase <= PHASE_STAMPS.size(); ++phase) {
    const auto& call = probe.calls[phase - 1];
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
  Check(images->image_ready->GetCompletedValue() == 0 && pair->ready_phases.load() == 0
            && pair->duplicate_phases.load() == 0 && pair->HoldsInput(pair->previous) && pair->HoldsInput(pair->current),
        "VFG does not publish or release either input with all CUDA completion points held");

  const uint32_t expected_unverified = (fail_first_map ? FIRST_PHASE_BIT : 0u);
  probe.fail_first_map.store(fail_first_map, std::memory_order_release);
  for (uint32_t phase = 1; phase <= PHASE_STAMPS.size(); ++phase) {
    const auto mask = ((1u << (phase + 1)) - 1u) & ALL_PHASES;
    const auto unverified = mask & expected_unverified;
    const auto ready = mask & ~unverified;
    Check(gate->Signal(phase) == S_OK, "release one VFG completion point");
    Check(native::PumpUntil(5s, [&] {
            return pair->ready_phases.load(std::memory_order_acquire) == ready
                && pair->unverified_phases.load(std::memory_order_acquire) == unverified;
          }), "VFG reports the released phase without waiting for later CUDA work");
    Check(pair->duplicate_phases.load() == 0, "VFG Map failure must not masquerade as a duplicate endpoint");
    if ((unverified & (1u << phase)) != 0) {
      Check(probe.injected_maps.load(std::memory_order_acquire) == 1 && images->image_ready->GetCompletedValue() != 0
                && pair->outputs[phase - 1].buffer == nullptr && pair->ready_values[phase - 1] == 0,
            "VFG reports only I1 as unverified after its completed export and failed Map");
    } else {
      Check(pair->outputs[phase - 1].buffer != nullptr && pair->ready_values[phase - 1] != 0
                && images->image_ready->GetCompletedValue() == pair->ready_values[phase - 1],
            "VFG publishes genuinely completed, endpoint-checked phase output");
    }
    if (phase < PHASE_STAMPS.size()) {
      Check(!pair->finished.load() && pair->HoldsInput(pair->previous) && pair->HoldsInput(pair->current),
            "VFG retains both inputs while a later submitted phase still has GPU work");
    }
  }
  Check(native::PumpUntil(5s, [&] { return pair->finished.load(std::memory_order_acquire); })
            && pair->inputs_retired.load() && !pair->HoldsInput(pair->previous) && !pair->HoldsInput(pair->current)
            && probe.gate == nullptr,
        "VFG retires the pair and its CUDA stream dependencies after the last phase");

  if (fail_first_map) {
    {
      std::shared_lock lock(worker.mutex);
      Check(worker.availability == native::backend::VfgAvailability::READY && worker.runtime_result == E_FAIL,
            "VFG reports the injected Map error and leaves the retired worker available");
    }
    // Feed the actual verifier masks to the production selector on three
    // known opportunities, using the same eligibility as the window.
    namespace playout = vfg::pacing::playout;
    constexpr playout::Group group{.source = {1, 1, 2, 1}, .base_at = 32., .base_tail_ms = 1., .step_ms = 8.,
                                   .multiplier = 4, .natural_base_at = 32.};
    constexpr std::array opportunities{playout::Opportunity{16., 15.}, playout::Opportunity{24., 23.},
                                        playout::Opportunity{32., 31.}};
    std::array<playout::Phase, PHASE_STAMPS.size()> phases{};
    const auto verified = pair->ready_phases.load(std::memory_order_acquire);
    const auto unavailable = pair->unverified_phases.load(std::memory_order_acquire);
    for (uint32_t phase = 1; phase <= phases.size(); ++phase) {
      if ((verified & (1u << phase)) != 0 && (unavailable & (1u << phase)) == 0) {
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
        Check(choice.action == playout::Action::IMAGE && choice.phase == slot + 2
                  && choice.display_at == opportunities[slot].display_at,
              "VFG selects I2 and I3 in order after I1 Map failure");
        observed.last_phase = choice.phase;
      } else {
        Check(choice.action == playout::Action::BASE && choice.display_at == group.base_at,
              "VFG selects B at its assigned opportunity after the two verified phases");
      }
    }
  }

  const auto stamps = gpu.Buffer(PHASE_STAMPS.size(), D3D12_HEAP_TYPE_READBACK);
  const size_t first_verified = (fail_first_map ? 1 : 0);
  for (size_t index = first_verified; index < PHASE_STAMPS.size(); ++index) {
    const auto& output = pair->outputs[index];
    if (const auto& call = probe.calls[index]; call.copies != 0) {
      Check(call.copied_bytes == output.buffer->GetDesc().Width, "VFG exports the complete phase buffer");
    }
    for (size_t earlier = first_verified; earlier < index; ++earlier) {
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
  const D3D12_RANGE observed{first_verified, PHASE_STAMPS.size()}, unwritten{0, 0};
  Check(stamps->Map(0, &observed, &pixels) == S_OK && pixels != nullptr, "VFG phase stamp readback");
  const bool matches = std::memcmp(static_cast<const uint8_t*>(pixels) + first_verified,
                                   PHASE_STAMPS.data() + first_verified, PHASE_STAMPS.size() - first_verified) == 0;
  stamps->Unmap(0, &unwritten);
  Check(matches, "VFG each output retains its own Run's image after the third Run and pair retirement");
  std::cout << "PASS standalone NVIDIA VFG same-pair async SDK Run, per-phase publication and pixels"
            << " sdk_destination_binds=" << probe.destination_binds
            << " export_copies=" << probe.calls[0].copies << '/' << probe.calls[1].copies << '/' << probe.calls[2].copies
            << " injected_endpoint_maps=" << probe.injected_maps.load()
            << " evidence=NATIVE_GPU\n";
}

}  // namespace standalone_vfg_same_pair_cases

#endif
