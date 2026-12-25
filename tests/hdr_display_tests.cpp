/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../hdr/display.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <cstdlib>

using namespace renodx::addons::dlss5::hdr;

static_assert(SelectOutputEncoding(OutputPolicy::EITHER, true, true) == Encoding::HDR10);
static_assert(SelectOutputEncoding(OutputPolicy::EITHER, false, true) == Encoding::SCRGB);
static_assert(SelectOutputEncoding(OutputPolicy::EITHER, false, false) == Encoding::UNKNOWN);
static_assert(SelectOutputEncoding(OutputPolicy::PQ_REQUIRED, true, true) == Encoding::HDR10);
static_assert(SelectOutputEncoding(OutputPolicy::PQ_REQUIRED, false, true) == Encoding::UNKNOWN);
static_assert(SelectOutputEncoding(OutputPolicy::SCRGB_REQUIRED, true, true) == Encoding::SCRGB);
static_assert(SelectOutputEncoding(OutputPolicy::SCRGB_REQUIRED, true, false) == Encoding::UNKNOWN);

static BOOL CALLBACK Enumerate(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
  reinterpret_cast<std::vector<HMONITOR>*>(data)->push_back(monitor);
  return TRUE;
}

// CPU-only COM fixtures. No device, flip chain, or physical output is created.
struct MockOutput final : IDXGIOutput6 {
  std::atomic_ulong references{1};
  HMONITOR monitor = nullptr;
  HANDLE entered = nullptr, continue_query = nullptr;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (!value) return E_POINTER;
    *value = nullptr;
    if (iid != IID_IUnknown && iid != __uuidof(IDXGIOutput6)) return E_NOINTERFACE;
    *value = static_cast<IDXGIOutput6*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_OUTPUT_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDisplayModeList(DXGI_FORMAT, UINT, UINT*, DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE FindClosestMatchingMode(const DXGI_MODE_DESC*, DXGI_MODE_DESC*, IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE WaitForVBlank() override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE TakeOwnership(IUnknown*, BOOL) override { return E_NOTIMPL; }
  void STDMETHODCALLTYPE ReleaseOwnership() override {}
  HRESULT STDMETHODCALLTYPE GetGammaControlCapabilities(DXGI_GAMMA_CONTROL_CAPABILITIES*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetGammaControl(const DXGI_GAMMA_CONTROL*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetGammaControl(DXGI_GAMMA_CONTROL*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetDisplaySurface(IDXGISurface*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData(IDXGISurface*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDisplayModeList1(DXGI_FORMAT, UINT, UINT*, DXGI_MODE_DESC1*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE FindClosestMatchingMode1(const DXGI_MODE_DESC1*, DXGI_MODE_DESC1*, IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData1(IDXGIResource*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE DuplicateOutput(IUnknown*, IDXGIOutputDuplication**) override { return E_NOTIMPL; }
  BOOL STDMETHODCALLTYPE SupportsOverlays() override { return FALSE; }
  HRESULT STDMETHODCALLTYPE CheckOverlaySupport(DXGI_FORMAT, IUnknown*, UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE CheckOverlayColorSpaceSupport(DXGI_FORMAT, DXGI_COLOR_SPACE_TYPE, IUnknown*, UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE DuplicateOutput1(IUnknown*, UINT, UINT, const DXGI_FORMAT*, IDXGIOutputDuplication**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_OUTPUT_DESC1* desc) override {
    if (entered) SetEvent(entered);
    if (continue_query) WaitForSingleObject(continue_query, 2000);
    *desc = {};
    desc->Monitor = monitor;
    desc->AttachedToDesktop = TRUE;
    desc->ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE CheckHardwareCompositionSupport(UINT*) override { return E_NOTIMPL; }
};

struct MockSwapchain final : IDXGISwapChain {
  ULONG references = 1;
  unsigned containing_calls = 0, fullscreen_calls = 0;
  bool fullscreen = false;
  MockOutput* window_output = nullptr;
  MockOutput* fullscreen_output = nullptr;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* active, IDXGIOutput** output) override {
    ++fullscreen_calls;
    *active = fullscreen;
    *output = fullscreen ? fullscreen_output : nullptr;
    if (*output) (*output)->AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override {
    ++containing_calls;
    *value = window_output;
    if (*value) (*value)->AddRef();
    return *value ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
};

int main(int argc, char** argv) {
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
  // RHI Auto stores zero, even if its other consumers use a different monitor's
  // detected snapshot. The game can move between real display observations.
  const DisplayBrightness second_display{.peak_nits = 850, .monitor = 2, .hdr_active = true};
  check(ResolvePeak(second_display, Backend::HANS).source == PeakSource::DISPLAY);
  check(ReadSettings(second_display).peak_nits == 850);
  rhi_peak_nits = 1200;
  check(ReadSettings(sample).peak_nits == 1200 && ReadSettings(second_display).peak_nits == 1200);
  rhi_peak_nits = 5000;
  check(ReadSettings(sample).peak_nits == 720 && ReadSettings(second_display).peak_nits == 850);
  rhi_peak_nits = 0;
  check(ReadSettings(sample).peak_nits == 720 && ReadSettings(second_display).peak_nits == 850);
  sample.peak_nits = 2800;
  check(ReadSettings(sample).peak_nits == 2000);
  sample.hdr_active = false;
  check(ReadSettings(sample).peak_nits == FALLBACK_PEAK_NITS);
  check(ResolvePeak(sample, Backend::TRUEHDR).source == PeakSource::FALLBACK);
  check(!ValidPeakOverride(399) && ValidPeakOverride(0) && ValidPeakOverride(400)
        && ValidPeakOverride(4000) && !ValidPeakOverride(4001));
  MockOutput window_output, fullscreen_output;
  window_output.monitor = reinterpret_cast<HMONITOR>(0x2001);
  fullscreen_output.monitor = reinterpret_cast<HMONITOR>(0x2002);
  MockSwapchain chain;
  chain.window_output = &window_output;
  chain.fullscreen_output = &fullscreen_output;
  check(SwapchainDisplayOutput(&chain).Get() == &window_output);
  chain.fullscreen = true;
  check(SwapchainDisplayOutput(&chain).Get() == &fullscreen_output);
  check(chain.containing_calls == 1 && chain.fullscreen_calls == 2);
  const auto window_desc = DescribeDisplayOutput(&window_output);
  const auto restricted_desc = DescribeDisplayOutput(&fullscreen_output);
  check(window_desc && restricted_desc && !SameDisplayDescription(*window_desc, *restricted_desc));
  auto clone = *window_desc;
  check(SameDisplayDescription(clone, *window_desc));
  clone.MaxLuminance = 2000.f;
  // Conflicting effective descriptions of the same desktop monitor must not
  // be silently accepted as equivalent by the provisional HWND enumeration.
  check(clone.Monitor == window_desc->Monitor && !SameDisplayDescription(clone, *window_desc));
  // A restriction alone is not a physical-window or fullscreen target.
  check(InitialDisplayDescription(window_desc, restricted_desc)->Monitor == window_output.monitor);
  check(InitialDisplayDescription({}, restricted_desc)->Monitor == fullscreen_output.monitor);
  check(InitialDisplayDescription(window_desc, window_desc)->Monitor == window_output.monitor);
  const auto fake_window = reinterpret_cast<HWND>(1);
  {
    BrightnessProbe probe(fake_window, {});
    auto wait_monitor = [&](uint64_t generation, HMONITOR monitor) {
      for (int i = 0; i < 100; ++i) {
        if (probe.Read(&chain, generation).monitor == reinterpret_cast<uintptr_t>(monitor)) return true;
        Sleep(10);
      }
      return false;
    };
    check(wait_monitor(1, fullscreen_output.monitor));
    const auto calls = chain.fullscreen_calls;
    for (int i = 0; i < 500; ++i) probe.Read(&chain, 1);
    check(chain.fullscreen_calls == calls && chain.references == 1);
    chain.fullscreen = false;
    check(wait_monitor(2, window_output.monitor));
    check(chain.containing_calls == 2 && chain.fullscreen_calls == calls + 1);
  }
  // Destruction cannot wait for a pending independent output query, and the
  // asynchronous request must not retain the application swapchain.
  window_output.entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  window_output.continue_query = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  check(window_output.entered && window_output.continue_query);
  auto probe = std::make_unique<BrightnessProbe>(fake_window, DisplayBrightness{});
  probe->Read(&chain, 3);
  check(WaitForSingleObject(window_output.entered, 2000) == WAIT_OBJECT_0);
  const auto start = std::chrono::steady_clock::now();
  probe.reset();
  const auto elapsed = std::chrono::steady_clock::now() - start;
  check(elapsed < std::chrono::milliseconds(100) && chain.references == 1);
  SetEvent(window_output.continue_query);
  for (int i = 0; i < 200 && window_output.references != 1; ++i) Sleep(10);
  check(window_output.references == 1);
  CloseHandle(window_output.entered);
  CloseHandle(window_output.continue_query);
  std::printf("CPU peak resolver/physical output/generation/retirement: %u pass\n", checks);
  if (argc == 2 && std::strcmp(argv[1], "--cpu-only") == 0) return 0;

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
  {
    // Simulate a bridge whose rendering adapter has no containing output.
    // The actual window is on the desktop output of another adapter.
    MockSwapchain bridge;
    ComPtr<IDXGIFactory1> factory;
    check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    const auto observed = QueryDisplayBrightness(window, factory.Get());
    check(observed.monitor != 0);
    MockOutput physical, unavailable;
    physical.monitor = reinterpret_cast<HMONITOR>(0x3001);
    {
      BrightnessProbe cross_adapter(window, {});
      const auto wait_sample = [&](uint64_t generation, const DisplayBrightness& wanted) {
        for (unsigned t = 0; t < 60; ++t) {
          if (cross_adapter.Read(&bridge, generation) == wanted) return true;
          Sleep(100);
        }
        return false;
      };
      check(wait_sample(1, observed));
      check(bridge.containing_calls > 0 && bridge.references == 1);
      // An available physical output still takes priority; an unavailable
      // descriptor must then return to the same actual HWND observation.
      bridge.window_output = &physical;
      check(wait_sample(2, DisplayBrightness{.monitor = reinterpret_cast<uintptr_t>(physical.monitor)}));
      bridge.window_output = &unavailable;
      check(wait_sample(3, observed));
    }
    for (unsigned t = 0; t < 200 && (physical.references != 1 || unavailable.references != 1); ++t) Sleep(10);
    check(physical.references == 1 && unavailable.references == 1);
    std::printf("Cross-adapter fallback: monitor=%p hdr=%d peak=%u sdr_white=%f\n",
                reinterpret_cast<void*>(observed.monitor), observed.hdr_active, observed.peak_nits, observed.sdr_white_nits);
  }
  DestroyWindow(window);
  std::printf("Active monitors=%zu; %u checks pass.\n", monitors.size(), checks);
}
