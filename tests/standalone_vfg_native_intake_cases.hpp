/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <vector>

#include "standalone_vfg_window_cases.hpp"

namespace standalone_vfg_native_intake_cases {
namespace fixture = standalone_vfg_window_cases;
namespace backend = fixture::backend;
namespace vfg = fixture::vfg;
namespace trace = backend::xefg_stage_timing;
namespace detours = fixture::detours;
using fixture::Check;
using fixture::ComPtr;
using namespace std::chrono_literals;

inline constexpr UINT WIDTH = 960, HEIGHT = 544;
inline constexpr uint64_t EPOCH = 1, REFERENCE = 1, SOURCE = 2;

struct NativePresent {
  uint64_t begin = 0, end = 0;
  HRESULT result = E_UNEXPECTED;
  UINT sync = 0, flags = 0;
  std::vector<uint8_t> pixels;
};

struct Case {
  IDXGISwapChain4* physical = nullptr;
  d3d12_test::Gpu* capture_gpu = nullptr;
  ID3D12CommandQueue* output = nullptr;
  ComPtr<ID3D12Fence> copy_ready;
  uint64_t copy_serial = 0;
  std::atomic_bool capture_failed{false};
  std::exception_ptr capture_error;
  std::atomic<vfg::Worker*> worker{nullptr};
  std::atomic_bool worker_stopped{false}, hold_base{false};
  std::atomic_uint busy{0}, runs{0}, base_accepts{0}, native_count{0};
  std::atomic_uint64_t run_begin{0}, run_end{0};
  std::shared_ptr<vfg::Batch> pair;
  int sdk_result = 0;
  std::array<NativePresent, 32> native;
};

inline std::atomic<Case*> active{nullptr};
inline fixture::NativePresent real_present = nullptr;
inline decltype(backend::vfg::internal::VfxApi::run) real_run = nullptr;
inline detours::Record present_record, run_record;

inline HRESULT STDMETHODCALLTYPE ObservePresent(IDXGISwapChain4* chain, UINT sync, UINT flags) {
  auto* test = active.load(std::memory_order_acquire);
  if (test == nullptr || chain != test->physical || (flags & DXGI_PRESENT_TEST) != 0) {
    return real_present(chain, sync, flags);
  }
  // AsyncWindow strips the application's DO_NOT_WAIT from each B. Generated
  // phases set it on their own physical calls.
  const bool generated = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  if (!generated && test->hold_base.load(std::memory_order_acquire)) {
    const auto injected = trace::Qpc();
    test->busy.fetch_add(1, std::memory_order_release);
    TraceLoggingWrite(trace::Provider(), "StandaloneVfgNativeFixtureBusy", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain), "PhysicalSwapChain"),
        TraceLoggingUInt64(EPOCH, "SourceEpoch"), TraceLoggingUInt64(REFERENCE, "SourceSequence"),
        TraceLoggingUInt64(REFERENCE, "ColorVersion"), TraceLoggingUInt64(injected, "InjectedQpc"),
        TraceLoggingInt32(DXGI_ERROR_WAS_STILL_DRAWING, "HResult"));
    return DXGI_ERROR_WAS_STILL_DRAWING;
  }
  std::vector<uint8_t> pixels;
  if (test->capture_failed.load(std::memory_order_relaxed)) return E_FAIL;
  if (auto* gpu = test->capture_gpu) {
    try {
      ComPtr<ID3D12Resource> target;
      Check(SUCCEEDED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target)))
                && target->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_FLOAT, "physical scRGB buffer");
      auto transfer = gpu->CreateTextureTransfer(target.Get());
      Check(SUCCEEDED(test->output->Signal(test->copy_ready.Get(), ++test->copy_serial))
                && SUCCEEDED(gpu->queue->Wait(test->copy_ready.Get(), test->copy_serial)), "scRGB source copy fence");
      gpu->Transition(target.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu->RecordTextureReadback(target.Get(), transfer);
      gpu->Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
      gpu->Submit();
      pixels = gpu->ReadTexture(transfer);
    } catch (...) {
      test->capture_error = std::current_exception();
      test->capture_failed.store(true, std::memory_order_release);
      return E_FAIL;
    }
  }
  const auto begin = trace::Qpc();
  const auto result = real_present(chain, sync, flags);
  const auto end = trace::Qpc();
  const auto index = test->native_count.load(std::memory_order_relaxed);
  if (index < test->native.size()) test->native[index] = {begin, end, result, sync, flags, std::move(pixels)};
  test->native_count.store(index + 1, std::memory_order_release);
  if (!generated && result == S_OK) test->base_accepts.fetch_add(1, std::memory_order_release);
  return result;
}

inline int __cdecl ObserveRun(backend::vfg::internal::Effect effect, int asynchronous) {
  auto* test = active.load(std::memory_order_acquire);
  const auto begin = trace::Qpc();
  if (test != nullptr && test->runs.fetch_add(1, std::memory_order_relaxed) == 0) {
    if (auto* worker = test->worker.load(std::memory_order_acquire)) {
      std::shared_lock lock(worker->mutex);
      test->pair = worker->active_batch;
    }
    test->run_begin.store(begin, std::memory_order_release);
    const auto result = real_run(effect, asynchronous);
    test->sdk_result = result;
    test->run_end.store(trace::Qpc(), std::memory_order_release);
    return result;
  }
  return real_run(effect, asynchronous);
}

inline void RunWorker(vfg::Worker& worker) {
  auto& test = *active.load(std::memory_order_acquire);
  const auto stopped = [&test](void*) { test.worker_stopped.store(true, std::memory_order_release); };
  const std::unique_ptr<void, decltype(stopped)> completion(&test, stopped);
  test.worker.store(&worker, std::memory_order_release);
  vfg::RunGeneratorWorker(worker);
}

inline bool PumpUntil(std::chrono::milliseconds timeout, const auto& ready) {
  const auto deadline = vfg::Clock::now() + timeout;
  do {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message == WM_QUIT) continue;
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (ready()) return true;
    MsgWaitForMultipleObjectsEx(0, nullptr, 2, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  } while (vfg::Clock::now() < deadline);
  return false;
}

inline std::filesystem::path ModulePath(HMODULE module) {
  std::wstring path(32768, L'\0');
  const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
  Check(length != 0 && length < path.size(), "native VFG module path");
  path.resize(length);
  return path;
}

inline std::vector<uint8_t> MovingColor(UINT offset, bool scrgb = false) {
  std::vector<uint8_t> pixels(static_cast<size_t>(WIDTH) * HEIGHT * (scrgb ? 8 : 4));
  for (UINT y = 0; y < HEIGHT; ++y) {
    for (UINT x = 0; x < WIDTH; ++x) {
      const bool object = x >= offset && x < offset + 148 && y >= 168 && y < 358;
      const bool tile = ((x / 24 + y / 24) % 2) == 0;
      const auto index = (static_cast<size_t>(y) * WIDTH + x) * 4;
      if (scrgb) {
        // Binary16: two neutral HDR patches (2.0/4.0), crossed by a colored moving object.
        const uint16_t gray = tile ? 0x4000 : 0x4400;
        const std::array<uint16_t, 4> rgba = object ? std::array<uint16_t, 4>{0x4800, 0x4000, 0x3400, 0x3c00}
                                                    : std::array<uint16_t, 4>{gray, gray, gray, 0x3c00};
        std::memcpy(pixels.data() + index * 2, rgba.data(), sizeof(rgba));
        continue;
      }
      pixels[index] = object ? 220 : (tile ? 46 : 75);
      pixels[index + 1] = object ? (tile ? 173 : 117) : (tile ? 88 : 109);
      pixels[index + 2] = object ? 36 : (tile ? 130 : 166);
      pixels[index + 3] = 255;
    }
  }
  return pixels;
}

// Invoke in an isolated DEV test process from the visible HWND's message
// thread. Start the capture externally before launch and retain the same ETL
// for Nexus, DXGI, and PresentMon. The SDK root contains nvvfx/libs or bin.
inline void Run(HWND hwnd, const std::filesystem::path& sdk_root, bool scrgb) {
  DWORD window_pid = 0;
  const auto window_tid = GetWindowThreadProcessId(hwnd, &window_pid);
  Check(window_pid == GetCurrentProcessId() && window_tid == GetCurrentThreadId() && IsWindowVisible(hwnd),
        "native VFG requires a visible HWND owned by this fixture thread");
  Check(sdk_root.is_absolute() && std::filesystem::is_directory(sdk_root), "native VFG requires an absolute SDK root");
  Check(PumpUntil(3s, [] { return trace::Enabled(); }), "enable the Nexus Verbose ETW provider before running native VFG");

  d3d12_test::Gpu gpu(true, WIDTH, HEIGHT);
  auto desc = fixture::DESCRIPTION;
  desc.Width = WIDTH;
  desc.Height = HEIGHT;
  if (scrgb) desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  const auto space = (scrgb ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : fixture::SDR_SPACE);
  const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> output;
  ComPtr<IDXGISwapChain1> swapchain;
  ComPtr<IDXGISwapChain4> physical;
  Check(SUCCEEDED(gpu.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&output)))
            && gpu.factory->CreateSwapChainForHwnd(output.Get(), hwnd, &desc, nullptr, nullptr, &swapchain) == S_OK
            && SUCCEEDED(swapchain.As(&physical)), "native VFG original HWND chain");
  if (scrgb) Check(SUCCEEDED(physical->SetColorSpace1(space)), "select scRGB on the original window");
  HWND physical_hwnd = nullptr;
  Check(physical->GetHwnd(&physical_hwnd) == S_OK && physical_hwnd == hwnd, "native VFG swap chain HWND identity");
  const auto dxgi = GetModuleHandleW(L"dxgi.dll");
  Check(dxgi != nullptr, "native VFG DXGI image");
  FILETIME creation{}, exit{}, kernel{}, user{};
  LARGE_INTEGER frequency{};
  Check(GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)
            && QueryPerformanceFrequency(&frequency), "native VFG process and QPC identity");
  const auto creation_filetime = (uint64_t{creation.dwHighDateTime} << 32) | creation.dwLowDateTime;
  const auto executable = ModulePath(nullptr);
  const auto dxgi_image = ModulePath(dxgi);
  const auto luid = gpu.device->GetAdapterLuid();
  std::wcout << L"native_vfg pid=" << window_pid << L" hwnd=" << static_cast<void*>(hwnd)
             << L" physical=" << static_cast<void*>(physical.Get()) << L" ui_tid=" << window_tid
             << L" creation_filetime=" << creation_filetime
             << L" qpc_frequency=" << frequency.QuadPart << L" adapter_luid=" << luid.HighPart << L':' << luid.LowPart
             << L" exe=\"" << executable.native() << L"\" dxgi=\"" << dxgi_image.native() << L"\"\n"
             << std::flush;

  const auto before = gpu.Texture(WIDTH, HEIGHT, desc.Format);
  const auto after = gpu.Texture(WIDTH, HEIGHT, desc.Format);
  fixture::Upload(&gpu, before.Get(), MovingColor(304, scrgb));
  fixture::Upload(&gpu, after.Get(), MovingColor(344, scrgb));
  gpu.Submit();

  Case test{.physical = physical.Get(), .capture_gpu = (scrgb ? &gpu : nullptr), .output = output.Get()};
  if (scrgb) Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&test.copy_ready))),
                   "create physical scRGB readback fence");
  Case* idle = nullptr;
  Check(active.compare_exchange_strong(idle, &test), "only one native VFG fixture may run per process");
  std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> core(nullptr, &FreeLibrary);
  std::unique_ptr<vfg::AsyncWindow> window;
  bool worker_started = false;
  std::array hooks{
      detours::Hook{"native VFG fixture Present", reinterpret_cast<void**>(&real_present),
                    reinterpret_cast<void*>(&ObservePresent), &present_record},
      detours::Hook{"native VFG fixture NvVFX_Run", reinterpret_cast<void**>(&real_run),
                    reinterpret_cast<void*>(&ObserveRun), &run_record},
  };
  const auto cleanup = [&](void*) {
    test.hold_base.store(false, std::memory_order_release);
    auto closed = std::async(std::launch::async, [&] { window.reset(); });
    if (!PumpUntil(20s, [&] { return closed.wait_for(0s) == std::future_status::ready; })
        || (worker_started && !PumpUntil(10s, [&] { return test.worker_stopped.load(std::memory_order_acquire); }))) {
      std::cerr << "FAIL native VFG fixture retirement timed out\n" << std::flush;
      std::_Exit(EXIT_FAILURE);
    }
    closed.get();
    for (auto& hook : hooks) {
      if (hook.record->target != nullptr) detours::Detach(hook);
    }
    active.store(nullptr, std::memory_order_release);
  };
  const std::unique_ptr<void, decltype(cleanup)> registration(&test, cleanup);
  window = std::make_unique<vfg::AsyncWindow>(+[]() noexcept {
    return vfg::Settings{.enabled = true, .model = 1, .multiplier = 2};
  });
  Check(window->Initialize(gpu.queue.Get(), output.Get(), physical.Get(), space,
                           sdk_root.c_str(), &RunWorker) == S_OK, "native VFG async intake initialization");
  worker_started = true;

  backend::VfgAvailability availability = backend::VfgAvailability::WARMING;
  int32_t runtime_result = 0;
  const bool sdk_loaded = PumpUntil(30s, [&] {
    auto* worker = test.worker.load(std::memory_order_acquire);
    if (worker == nullptr) return false;
    std::shared_lock lock(worker->mutex);
    availability = worker->availability;
    runtime_result = worker->runtime_result;
    return availability != backend::VfgAvailability::WARMING;
  });
  std::cout << "native_vfg availability=" << static_cast<uint32_t>(availability) << " runtime_result=" << runtime_result << '\n';
  Check(sdk_loaded && availability == backend::VfgAvailability::READY, "native VFG official SDK/model did not become ready");
  HMODULE core_handle = nullptr;
  Check(GetModuleHandleExW(0, L"NVVideoEffects.dll", &core_handle), "native VFG loaded Maxine Core");
  core.reset(core_handle);
  const auto feature = GetModuleHandleW(L"nvVFXVideoFrameGeneration.dll");
  Check(feature != nullptr, "native VFG loaded feature image");
  const auto loaded_core = ModulePath(core.get());
  const auto loaded_feature = ModulePath(feature);
  const auto wheel_libs = sdk_root / L"nvvfx" / L"libs";
  const bool installer_layout = std::filesystem::is_regular_file(sdk_root / L"bin" / L"NVVideoEffects.dll");
  const auto core_path = (installer_layout ? sdk_root / L"bin" : wheel_libs) / L"NVVideoEffects.dll";
  const auto feature_path = (installer_layout ? sdk_root / L"features" / L"nvvfxvideoframegeneration" / L"bin"
                                              : wheel_libs) / L"nvVFXVideoFrameGeneration.dll";
  Check(std::filesystem::equivalent(loaded_core, core_path) && std::filesystem::equivalent(loaded_feature, feature_path),
        "native VFG loaded images match the supplied root");
  std::wcout << L"native_vfg core=\"" << loaded_core.native() << L"\" feature=\"" << loaded_feature.native() << L"\"\n"
             << std::flush;
  TraceLoggingWrite(trace::Provider(), "StandaloneVfgNativeFixtureIdentity", TraceLoggingLevel(5),
      TraceLoggingUInt32(window_pid, "Pid"), TraceLoggingUInt64(creation_filetime, "ProcessCreationFiletime"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(hwnd), "Hwnd"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical.Get()), "PhysicalSwapChain"),
      TraceLoggingUInt64(static_cast<uint64_t>(frequency.QuadPart), "QpcFrequency"),
      TraceLoggingWideString(executable.c_str(), "Executable"), TraceLoggingWideString(dxgi_image.c_str(), "DxgiImage"),
      TraceLoggingWideString(loaded_core.c_str(), "SdkCore"), TraceLoggingWideString(loaded_feature.c_str(), "SdkFeature"));
  real_present = reinterpret_cast<fixture::NativePresent>((*reinterpret_cast<void***>(physical.Get()))[8]);
  real_run = std::bit_cast<decltype(real_run)>(GetProcAddress(core.get(), "NvVFX_Run"));
  size_t failed = 0;
  Check(real_run != nullptr && detours::AttachAll(hooks, &failed) == hooks.size(), "native VFG fixture detours");

  const auto intake = [&](uint64_t sequence, ID3D12Resource* texture) {
    const backend::WindowFrameDx12 frame{.final_color = texture, .color_state = D3D12_RESOURCE_STATE_COMMON,
        .producer_fence = gpu.fence.Get(), .producer_value = gpu.serial, .source_epoch = EPOCH,
        .source_sequence = sequence, .color_version = sequence, .frame_time_ms = 200.f,
        .color_space = space, .enabled = true, .do_not_wait = true, .complete_base = texture};
    backend::WindowReceiptDx12 receipt;
    window->Prepare(frame, &receipt);
    const auto entry = trace::Qpc();
    const auto result = window->Present(1, DXGI_PRESENT_DO_NOT_WAIT, &receipt);
    const auto returned = trace::Qpc();
    TraceLoggingWrite(trace::Provider(), "StandaloneVfgNativeFixtureApplicationPresent", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical.Get()), "PhysicalSwapChain"),
        TraceLoggingUInt64(EPOCH, "SourceEpoch"), TraceLoggingUInt64(sequence, "SourceSequence"),
        TraceLoggingUInt64(receipt.backend_sequence, "BackendSequence"),
        TraceLoggingUInt64(entry, "EntryQpc"), TraceLoggingUInt64(returned, "ReturnQpc"),
        TraceLoggingInt32(result, "HResult"));
    std::cout << "native_vfg intake source=" << sequence << " hresult=" << result
              << " backend_sequence=" << receipt.backend_sequence << " entry_qpc=" << entry
              << " return_qpc=" << returned << '\n' << std::flush;
    Check(result == S_OK && receipt.backend_sequence == sequence, "native VFG accepts the closed B");
  };
  test.hold_base.store(true, std::memory_order_release);
  intake(REFERENCE, before.Get());
  Check(PumpUntil(5s, [&] { return test.busy.load(std::memory_order_acquire) != 0; }), "reference B reached the injected gate");
  // The fixture declares a 200-ms source cadence. Let the two real intakes follow it.
  const auto next_source = vfg::Clock::now() + 200ms;
  PumpUntil(250ms, [&] { return vfg::Clock::now() >= next_source; });
  intake(SOURCE, after.Get());
  Check(PumpUntil(10s, [&] { return test.run_begin.load(std::memory_order_acquire) != 0; }),
        "adjacent pair did not enter the actual SDK while B was gated");
  const auto run_begin = test.run_begin.load(std::memory_order_acquire);
  std::cout << "native_vfg sdk pair=" << REFERENCE << ',' << SOURCE << " phase=1 entry_qpc=" << run_begin << '\n' << std::flush;
  Check(PumpUntil(10s, [&] { return test.run_end.load(std::memory_order_acquire) != 0; }),
        "adjacent pair did not return from the actual SDK while B was gated");
  const auto run_end = test.run_end.load(std::memory_order_acquire);
  std::cout << "native_vfg sdk end_qpc=" << run_end << " sdk_result=" << test.sdk_result
            << " injected_busy=" << test.busy.load() << '\n' << std::flush;
  Check(test.sdk_result == 0, "native VFG SDK Run returned an error");
  Check(test.pair && test.pair->reference_sequence == REFERENCE && test.pair->multiplier == 2
            && PumpUntil(5s, [&] { return (test.pair->ready_phases.load(std::memory_order_acquire) & 2u) != 0; }),
        "the same native pair must publish a readable I1 before releasing the staged reference");
  const auto phase_value = test.pair->ready_values[0];
  Check(phase_value != 0, "native I1 requires a real publication fence");
  std::cout << "native_vfg published ref=" << test.pair->reference_sequence << " phase=1 fence=" << phase_value << '\n';
  test.hold_base.store(false, std::memory_order_release);
  const auto delivered = PumpUntil(8s, [&] {
    return test.base_accepts.load(std::memory_order_acquire) == 2 || test.capture_failed.load(std::memory_order_acquire);
  });
  if (test.capture_failed.load(std::memory_order_acquire)) std::rethrow_exception(test.capture_error);
  Check(delivered, "both native bases must reach the original physical chain after release");
  const auto count = test.native_count.load(std::memory_order_acquire);
  Check(count <= test.native.size(), "native VFG physical trace capacity");
  std::string order;
  for (unsigned index = 0; index < count; ++index) {
    const auto& call = test.native[index];
    const bool generated = (call.flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    if (call.result == S_OK) {
      if (order.empty()) Check(!generated && run_end <= call.begin, "actual SDK call must precede the first actual B Present");
      if (scrgb) {
        if (generated) {
          // The centers of the two stationary HDR patches survive PQ packing and unpacking.
          for (UINT x : {12u, 36u}) {
            std::array<uint16_t, 4> sample{};
            Check(call.pixels.size() == static_cast<size_t>(WIDTH) * HEIGHT * sizeof(sample), "scRGB insert byte extent");
            std::memcpy(sample.data(), call.pixels.data() + (12u * WIDTH + x) * sizeof(sample), sizeof(sample));
            const uint16_t expected = x == 12 ? 0x4000 : 0x4400;
            for (size_t c = 0; c < 3; ++c) {
              Check(std::abs(int(sample[c]) - int(expected)) < 96, "physical I1 restored linear scRGB HDR patch");
            }
          }
        } else {
          Check(call.pixels == MovingColor(order.empty() ? 304 : 344, true), "physical B preserves every FP16 source bit");
        }
      }
      order += generated ? 'I' : 'B';
    }
    std::cout << "native_vfg dxgi begin_qpc=" << call.begin << " end_qpc=" << call.end << " sync=" << call.sync
              << " flags=" << call.flags << " hresult=" << call.result << '\n';
  }
  std::cout << "native_vfg driver_accept_order=" << order << '\n' << std::flush;
  const auto display_tail = vfg::Clock::now() + 500ms;
  PumpUntil(600ms, [&] { return vfg::Clock::now() >= display_tail; });
  Check(test.runs.load() == 1 && order == "BIB", "native VFG expected one real SDK phase and accepted order B I B");
}

}  // namespace standalone_vfg_native_intake_cases

#endif
