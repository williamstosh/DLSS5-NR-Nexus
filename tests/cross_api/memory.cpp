/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include "../../bridge/memory.hpp"
#include "../../bridge/diagnostics.hpp"

#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <limits>
#include <string>

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
using Microsoft::WRL::ComPtr;

void Check(bool pass, const char* label) {
  if (!pass) {
    std::fprintf(stderr, "Memory fixture failed: %s (last error %lu)\n", label, GetLastError());
    std::exit(1);
  }
}

bridge::ProcessMemory Observe(HANDLE process, const bridge::AddressSpace& space) {
  const auto start = std::chrono::steady_clock::now();
  const auto sample = bridge::SampleProcessMemory(process, space);
  const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
  std::printf("observer=%lu elapsed_us=%lld pid=%u bits=%u flags=%u begin=%u end=%llu total=%llu free=%llu largest=%llu regions=%u "
              "fragmentation_permille=%u committed=%llu private=%llu working=%llu valid=%u\n",
              GetCurrentProcessId(), elapsed.count(),
              sample.pid, space.pointer_bits, space.flags, space.begin, space.end, sample.total_bytes, sample.free_bytes,
              sample.largest_free_bytes, sample.free_regions, sample.fragmentation_permille, sample.committed_bytes,
              sample.private_commit_bytes, sample.working_set_bytes, sample.valid);
  std::fflush(stdout);
  Check(sample.valid == (bridge::ProcessMemory::ADDRESS_SPACE | bridge::ProcessMemory::COUNTERS
                         | bridge::ProcessMemory::FRAGMENTATION), "complete sample");
  Check(sample.total_bytes == space.end - space.begin && sample.largest_free_bytes > 0
            && sample.free_bytes >= sample.largest_free_bytes && sample.free_regions > 0
            && sample.fragmentation_permille == (sample.free_bytes - sample.largest_free_bytes) * 1000 / sample.free_bytes
            && sample.committed_bytes > 0 && sample.committed_bytes + sample.free_bytes <= sample.total_bytes
            && sample.private_commit_bytes && sample.working_set_bytes, "plausible bounds");
  return sample;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc == 8 && std::wcscmp(argv[1], L"observe") == 0) {
    Check(sizeof(void*) == 8, "64-bit observer");
    const auto process = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::wcstoull(argv[2], nullptr, 10)));
    const bridge::AddressSpace source_space{
        .end = std::wcstoull(argv[3], nullptr, 10),
        .begin = static_cast<uint32_t>(std::wcstoul(argv[4], nullptr, 10)),
        .pointer_bits = static_cast<uint16_t>(std::wcstoul(argv[5], nullptr, 10)),
        .flags = static_cast<uint16_t>(std::wcstoul(argv[6], nullptr, 10)),
    };
    const auto sample = Observe(process, source_space);
    Check(sample.pid == std::wcstoul(argv[7], nullptr, 10), "source PID");
#if defined(NR_NEXUS_DEV_CONTROL)
    bridge::Session session{};
    session.route.source_space = source_space;
    session.route.source_pid = sample.pid;
    session.route.source_window = 1234;
    session.route.source = reinterpret_cast<uintptr_t>(process);
    session.route.generation = 1;
    session.route.api = bridge::Api::D3D11;
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    session.route.frequency = frequency.QuadPart;
    session.attempted = 18;
    session.submitted = 16;
    session.busy = 2;
    session.source_us = 34;
    // A synthetic upload checks independent validity of the source's
    // local and non-local segment metrics. Carrier DXGI below is real.
    session.WriteBudget({.local_usage = 1024, .local_budget = 4096, .pid = sample.pid, .valid = bridge::GpuMemory::LOCAL});
    {
      bridge::Diagnostics diagnostics;
      SetEnvironmentVariableW(L"NR_NEXUS_BRIDGE_STATS", nullptr);
      Check(!diagnostics.Start(&session, nullptr), "statistics off by default");
      SetEnvironmentVariableW(L"NR_NEXUS_BRIDGE_STATS", L"10");
      Check(!diagnostics.Start(&session, nullptr), "exact opt-in");
      SetEnvironmentVariableW(L"NR_NEXUS_BRIDGE_STATS", L"1");
      ComPtr<IDXGIFactory1> factory;
      ComPtr<IDXGIAdapter1> adapter;
      ComPtr<IDXGIAdapter3> budget;
      DXGI_ADAPTER_DESC1 description{};
      Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumAdapters1(0, &adapter))
                && SUCCEEDED(adapter.As(&budget)) && SUCCEEDED(adapter->GetDesc1(&description)), "carrier adapter");
      session.route.luid = description.AdapterLuid;
      Check(diagnostics.Start(&session, budget.Get(), 5678), "start diagnostics");
      Check(!diagnostics.Start(&session, budget.Get()), "no duplicate writer");
      budget.Reset();
      adapter.Reset();
      factory.Reset();
      bridge::FenceObservation observation;
      observation.Pending(9, 10);
      observation.Observe(8, 11, 11);
      observation.Observe(9, 12, 12);
      observation.Observe(9, 13, 13);
      Check(!observation.Times(10, 0, 0).source_fence_ready_qpc, "no stamp for another fence");
      // Unique sentinels must never appear in telemetry. The camera is
      // supplied without a depth plane and jitter is an explicit zero.
      bridge::Frame frame{.sequence = 1, .ready_value = 9, .source_qpc = 10, .input_qpc = 3, .submitted_qpc = 12};
      frame.depth.camera.world_to_clip[15] = 1.;
      frame.scene.jitter_known = 1;
      frame.candidate = {.texture = 8321630591874981ull, .key = 8321630591874982ull, .reference = 79,
                         .width = 960, .height = 540, .format = DXGI_FORMAT_R16G16_SNORM};
      diagnostics.Record(frame, 13, 14, 15, true, false, false, 1.25, 33, S_OK, S_FALSE, false, 0, 0,
                         observation.Times(9, 13, 8), {.source_game_reset = true, .source_other_motion = true,
                             .source_other_depth = true, .motion_loaded = true, .other_depth_loaded = true,
                             .decoded = true, .depth = true, .hudless = true, .depth_reversed_known = true,
                             .depth_bottom_up = true, .depth_flipped = false, .source_jitter_declared = true});
      observation.Pending(10, 15);
      observation.Observe(12, 16, 17);
      Check(!observation.value, "superseded fence is not completion evidence");
      diagnostics.Record({.sequence = 2}, 0, 0, 0, false, true, true, -1, 34, DXGI_STATUS_OCCLUDED);
      diagnostics.Record({.sequence = 3, .depth = {.texture = 8321630591874983ull},
                          .scene = {.motion = 8321630591874984ull, .reference = 2, .camera_known = 1}},
                         0, 0, 0, false, false, false, std::numeric_limits<double>::quiet_NaN(), 0, S_OK, S_FALSE,
                         false, 0, 0, {}, {.source_jitter_known = true, .depth_loaded = true,
                                          .imported = true, .source_jitter_mixed = true,
                                          .source_coverage = true, .coverage_loaded = true});
      if (source_space.pointer_bits == 64) {
        // Keep one session live across the low-frequency sampling interval.
        std::this_thread::sleep_for(std::chrono::milliseconds(2250));
        for (uint64_t sequence = 4; sequence <= 50000; ++sequence) {
          diagnostics.Record({.sequence = sequence}, 0, 0, 0, false, false, false, 0);
        }
      }
    }
#endif
    CloseHandle(process);
    return 0;
  }
  Check(argc == 3, "usage: memory.exe path-to-x64-observer.exe expected-laa");
  const auto space = bridge::CurrentAddressSpace();
  const bool laa = std::wcscmp(argv[2], L"1") == 0;
  Check(space.pointer_bits == sizeof(void*) * 8 && (space.flags & bridge::AddressSpace::IMAGE_KNOWN)
            && ((space.flags & bridge::AddressSpace::LARGE_ADDRESS_AWARE) != 0) == laa, "PE identity");
  const auto baseline = Observe(GetCurrentProcess(), space);
  if constexpr (sizeof(void*) == 4) {
    const uint64_t cap = (laa ? (1ull << 32) : (1ull << 31));
    Check(space.end <= cap && space.end > cap - (1ull << 20), "WOW64 address limit");
  } else {
    Check(space.end > (1ull << 32), "native address limit");
  }
  Check(bridge::SampleProcessMemory(nullptr, space).valid == 0, "null process");
  Check(bridge::SampleProcessMemory(GetCurrentProcess(), {}).valid == bridge::ProcessMemory::COUNTERS,
        "unavailable range");
  auto invalid_space = space;
  invalid_space.pointer_bits = 32;
  invalid_space.end = (1ull << 32) + 1;
  Check(bridge::SampleProcessMemory(GetCurrentProcess(), invalid_space).valid == bridge::ProcessMemory::COUNTERS,
        "reject out-of-range WOW64 address");
  HANDLE limited = nullptr;
  Check(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &limited,
                        SYNCHRONIZE, FALSE, 0) != FALSE, "wait-only source");
  Check(bridge::SampleProcessMemory(limited, space).valid == 0, "wait-only handle is not a measurement");
  CloseHandle(limited);
  constexpr size_t BYTES = 32u << 20;
  auto* allocation = VirtualAlloc(nullptr, BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  Check(allocation != nullptr, "commit");
  const auto committed = Observe(GetCurrentProcess(), space);
  Check(committed.private_commit_bytes >= baseline.private_commit_bytes + BYTES
            && committed.free_bytes + BYTES <= baseline.free_bytes, "commit reflected by source");

  HANDLE query = nullptr;
  Check(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &query,
                        PROCESS_QUERY_INFORMATION, TRUE, 0) != FALSE, "duplicate query-only source");
  std::wstring command = L"\"" + std::wstring(argv[1]) + L"\" observe " + std::to_wstring(reinterpret_cast<uintptr_t>(query))
      + L" " + std::to_wstring(space.end) + L" " + std::to_wstring(space.begin) + L" " + std::to_wstring(space.pointer_bits)
      + L" " + std::to_wstring(space.flags) + L" " + std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW startup{.cb = sizeof(startup)};
  PROCESS_INFORMATION child{};
  Check(CreateProcessW(argv[1], command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &child) != FALSE,
        "start observer");
  CloseHandle(query);
  CloseHandle(child.hThread);
  DWORD code = 1;
  Check(WaitForSingleObject(child.hProcess, 15000) == WAIT_OBJECT_0
            && GetExitCodeProcess(child.hProcess, &code) && code == 0, "observer");
  CloseHandle(child.hProcess);
  Check(VirtualFree(allocation, 0, MEM_RELEASE) != FALSE, "release");
  Check(Observe(GetCurrentProcess(), space).private_commit_bytes < committed.private_commit_bytes, "release reflected");
  Check(bridge::SampleGpuMemory(nullptr).valid == 0, "null adapter");
  ComPtr<IDXGIFactory1> factory;
  Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory");
  for (UINT index = 0;; ++index) {
    ComPtr<IDXGIAdapter1> adapter;
    const auto hr = factory->EnumAdapters1(index, &adapter);
    if (hr == DXGI_ERROR_NOT_FOUND) break;
    Check(SUCCEEDED(hr), "DXGI enumeration");
    DXGI_ADAPTER_DESC1 desc{};
    Check(SUCCEEDED(adapter->GetDesc1(&desc)), "adapter description");
    if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;
    ComPtr<IDXGIAdapter3> budget;
    Check(SUCCEEDED(adapter.As(&budget)), "IDXGIAdapter3");
    const auto memory = bridge::SampleGpuMemory(budget.Get());
    Check(memory.pid == GetCurrentProcessId() && (memory.valid & bridge::GpuMemory::LOCAL)
              && memory.local_budget != 0, "current-process local budget");
    std::printf("pid=%u vendor=%04x device=%04x luid=%08lx:%08lx local=%llu/%llu nonlocal=%llu/%llu valid=%u\n",
                memory.pid, desc.VendorId, desc.DeviceId, static_cast<DWORD>(desc.AdapterLuid.HighPart), desc.AdapterLuid.LowPart,
                memory.local_usage, memory.local_budget, memory.nonlocal_usage, memory.nonlocal_budget, memory.valid);
  }
  return 0;
}
