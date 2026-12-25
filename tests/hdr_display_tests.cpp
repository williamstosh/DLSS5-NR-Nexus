/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../hdr/display.hpp"

#include <cstdio>
#include <cstdlib>

using namespace renodx::addons::dlss5::hdr;

static BOOL CALLBACK Enumerate(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
  reinterpret_cast<std::vector<HMONITOR>*>(data)->push_back(monitor);
  return TRUE;
}

int main() {
  unsigned checks = 0;
  const auto check = [&](bool result) {
    ++checks;
    if (!result) {
      std::fprintf(stderr, "Failed check %u\n", checks);
      std::exit(1);
    }
  };
  DisplayBrightness sample{.peak_nits = 720, .hdr_active = true};
  backend = static_cast<unsigned>(Backend::HANS);
  check(DEFAULT_PEAK_NITS == 0);
  check(ReadSettings().peak_nits == FALLBACK_PEAK_NITS);
  check(ResolvePeak(sample, Backend::HANS).source == PeakSource::DISPLAY);
  check(ReadSettings(sample).peak_nits == 720);
  rhi_peak_nits = 850;
  check(ReadSettings(sample).peak_nits == 850);
  check(ResolvePeak(sample, Backend::HANS).source == PeakSource::RHI);
  peak_nits = 4000;
  check(ReadSettings(sample).peak_nits == 4000);
  check(ResolvePeak(sample, Backend::HANS).source == PeakSource::MANUAL);
  backend = static_cast<unsigned>(Backend::TRUEHDR);
  check(ReadSettings(sample).peak_nits == 2000);
  peak_nits = 0;
  check(ReadSettings(sample).peak_nits == 850);
  rhi_peak_nits = 0;
  check(ReadSettings(sample).peak_nits == 720);
  sample.peak_nits = 2800;
  check(ReadSettings(sample).peak_nits == 2000);
  sample.hdr_active = false;
  check(ReadSettings(sample).peak_nits == FALLBACK_PEAK_NITS);
  check(ResolvePeak(sample, Backend::TRUEHDR).source == PeakSource::FALLBACK);
  check(!ValidPeakOverride(399) && ValidPeakOverride(0) && ValidPeakOverride(400)
        && ValidPeakOverride(4000) && !ValidPeakOverride(4001));
  std::printf("CPU peak resolver: %u pass\n", checks);

  std::vector<HMONITOR> monitors;
  EnumDisplayMonitors(nullptr, nullptr, Enumerate, reinterpret_cast<LPARAM>(&monitors));
  if (monitors.empty()) {
    std::puts("Display probe skipped: no active desktop display.");
    return 0;
  }
  // Never activate the window or change system display/HDR settings.
  const HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"Nexus display verification",
                                        WS_POPUP, 0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  check(window != nullptr);
  {
    BrightnessProbe probe(window, {});
    ComPtr<IDXGIFactory1> factory;
    check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    const auto visit = [&](HMONITOR expected) {
      MONITORINFOEXW info{};
      info.cbSize = sizeof(info);
      check(GetMonitorInfoW(expected, &info));
      const int x = (info.rcMonitor.left + info.rcMonitor.right) / 2;
      const int y = (info.rcMonitor.top + info.rcMonitor.bottom) / 2;
      check(SetWindowPos(window, nullptr, x, y, 32, 32, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER));
      const auto observed = QueryDisplayBrightness(window, factory.Get());
      check(observed.monitor == reinterpret_cast<uintptr_t>(expected));
      DisplayBrightness cached{};
      for (unsigned t = 0; t < 60; ++t) {
        cached = probe.Read();
        if (cached == observed) break;
        Sleep(100);
      }
      check(cached == observed);
      std::printf("monitor=%p hdr=%d peak=%u full=%f minimum=%f sdr_white=%f profile_scope=%u effective=%u cached_match=1\n",
                  expected, cached.hdr_active, cached.peak_nits, cached.fullscreen_nits, cached.minimum_nits,
                  cached.sdr_white_nits, static_cast<unsigned>(cached.advanced_profile), ResolvePeak(cached, Backend::HANS).nits);
    };
    for (const auto monitor : monitors) visit(monitor);
    if (monitors.size() > 1) visit(monitors.front());
  }
  DestroyWindow(window);
  std::printf("Active monitors=%zu; %u checks pass.\n", monitors.size(), checks);
}
