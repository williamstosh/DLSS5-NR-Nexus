/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#if !defined(_WIN64)
int main() {
  const auto source = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  if (!source) return 1;
  std::printf("%u\n", reinterpret_cast<uintptr_t>(source));
  std::fflush(stdout);
  std::getchar();
  DestroyWindow(source);
  return 0;
}
#else
#define NR_NEXUS_CARRIER_HOST 1
#include "../../presentmon_client.hpp"

#include <cwchar>
#include <string>
#include <string_view>

namespace bridge = renodx::addons::dlss5::bridge;
namespace pm = renodx::addons::dlss5::presentmon;

int wmain(int argc, wchar_t** argv) {
  if (argc > 2 && std::wstring_view(argv[1]) == L"--pid") {
    // Emulate the collector, but deliberately emit helper-local latency
    // evidence too. The game never sent a corresponding input marker.
    for (int i = 3; i < argc; ++i) {
      if (std::wstring_view(argv[i]) == L"--pcl") return 2;
    }
    wchar_t value[32]{};
    if (!GetEnvironmentVariableW(L"NR_NEXUS_TEST_OUTPUT", value, 32)) return 3;
    const auto output = std::wcstoull(value, nullptr, 10);
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(reinterpret_cast<HWND>(output), &pid) || pid != std::wcstoul(argv[2], nullptr, 10)) {
      return 4;
    }
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    std::printf("NPM1 HELLO %lld %lu\nNPM1 STATUS ready 0\n", frequency.QuadPart, pid);
    DWORD available = 0;
    for (unsigned n = 1; n <= 1000 && PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE), nullptr, 0, nullptr, &available, nullptr); ++n) {
      Sleep(10);
      LARGE_INTEGER time{};
      QueryPerformanceCounter(&time);
      const auto end = time.QuadPart;
      const auto start = end - frequency.QuadPart / 200;
      std::printf("NPM1 P 7 %lld S 1 %llu 1 %u %lld %lld\n", start, output, n, start - 10, start - 20);
      std::printf("NPM1 D 7 %lld %lld G 0 0 H 0 1 %u %u 1 2 %lld\n", start, start + 100, 2 * n, n, start + 100);
      std::printf("NPM1 P 7 %lld S 1 %llu 1 %u %lld %lld\n", start + 200, output, n, start - 10, start - 20);
      std::printf("NPM1 D 7 %lld %lld B %lld 0 H 0 1 %u %u 2 2 %lld\n",
                  start + 200, end, start - 20, 2 * n + 1, n, end);
      std::fflush(stdout);
    }
    return 0;
  }

  if (argc != 3 || !bridge::IsCarrierProcess()) return 5;
  const auto output = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  if (!output || !SetEnvironmentVariableW(L"NR_NEXUS_TEST_OUTPUT", std::to_wstring(reinterpret_cast<uintptr_t>(output)).c_str())) {
    return 6;
  }
  bridge::SourceIdentity source{
      .source_pid = std::wcstoul(argv[1], nullptr, 10),
      .source_bits = 32,
      .source_window = std::wcstoull(argv[2], nullptr, 10),
      .output_window = reinterpret_cast<uintptr_t>(output),
      .generation = 1,
      .visible = 1,
  };
  pm::client::Attach(GetModuleHandleW(nullptr));
  const auto read = [&](uintptr_t window) {
    return pm::client::Observe({.hwnd = window, .epoch = 1, .detailed = true,
                                .carrier = pm::client::CarrierOutput::Current()});
  };
  const auto await_display = [&] {
    for (unsigned attempt = 0; attempt < 250; ++attempt) {
      const auto reading = read(source.output_window);
      const auto& m = reading.metrics;
      if (m.state == pm::SourceState::FAILED || m.state == pm::SourceState::DENIED) return false;
      if (m.attributed && m.fresh && m.chain == 7 && m.fps && m.displayed_base_fps && m.interval_p95_ms
          && m.latest_complete_multiplier == 2u && m.base && m.generated && m.hardware_only) {
        const auto snapshot = pm::client::Published();
        if (!snapshot) continue;
        return snapshot->carrier.source_pid == source.source_pid
            && snapshot->carrier.output_pid == GetCurrentProcessId()
            && snapshot->carrier.generation == source.generation && !m.pcl_ms && !m.pcl_median_ms
            && !m.pcl_input_samples && !m.pcl_output_samples && !m.pcl_samples;
      }
      Sleep(10);
    }
    return false;
  };
  bridge::PublishSourceIdentity(source);
  if (pm::client::CarrierOutput::Current().display_epoch || read(source.output_window).requested) return 7;
  ++source.sequence;
  bridge::PublishSourceIdentity(source);
  if (!await_display()) return 8;
  const auto active = pm::client::CarrierOutput::Current();
  ++source.sequence;
  bridge::PublishSourceIdentity(source);
  if (active != pm::client::CarrierOutput::Current() || read(source.source_window).requested) return 9;
  for (auto* field : {&source.redraw, &source.editing, &source.visible}) {
    *field ^= 1;
    bridge::PublishSourceIdentity(source);
    if (pm::client::Published() || read(source.output_window).requested) return 10;
    *field ^= 1;
    bridge::PublishSourceIdentity(source);
    if (pm::client::Published() || read(source.output_window).metrics.fps || !await_display()) return 11;
  }
  ++source.generation;
  bridge::PublishSourceIdentity(source);
  if (pm::client::Published() || read(source.output_window).metrics.fps || !await_display()) return 12;
  source.source_pid = GetCurrentProcessId();
  bridge::PublishSourceIdentity(source);
  if (pm::client::Published() || read(source.output_window).requested) return 13;
  pm::client::Stop(true);
  for (unsigned attempt = 0; attempt < 300; ++attempt) {
    auto& state = pm::client::internal::state;
    AcquireSRWLockShared(&state.lock);
    const bool running = state.running;
    ReleaseSRWLockShared(&state.lock);
    if (!running) {
      DestroyWindow(output);
      std::puts("MOCK: x86 source, x64 output PID, B/G, stale epoch, visibility, editing, redraw and local PCL passed");
      return 0;
    }
    Sleep(10);
  }
  return 14;
}
#endif
