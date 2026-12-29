/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "parity_receipt.hpp"

#ifdef NR_TEST_WGL_DECLARATIONS
#include <dll_log.hpp>
#include <hook_manager.hpp>
#include <ini_file.hpp>
#define NR_NEXUS_WGL_FULLSCREEN_HOST 1
#include <nexus_wgl_fullscreen.hpp>
#include <nexus_wgl_swap.hpp>

void WglHostContract(const reshade::ini_file& config) {
  renodx::addons::dlss5::bridge::wgl::Attach(config);
  renodx::addons::dlss5::bridge::wgl::AttachDxvk(config);
}

#else
#include "../../bridge/protocol.hpp"

namespace {

void Check(bool value, const char* why) {
  if (!value) throw std::runtime_error(why);
}

template <typename Mode>
Mode Description(DWORD width = 1920, DWORD height = 1080) {
  Mode mode{};
  mode.dmSize = sizeof(mode);
  mode.dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS;
  mode.dmPelsWidth = width;
  mode.dmPelsHeight = height;
  mode.dmBitsPerPel = 32;
  mode.dmDisplayFrequency = 120;
  return mode;
}

constexpr wchar_t DISPLAY[] = L"\\\\.\\DISPLAY1";
constexpr wchar_t SECOND[] = L"\\\\.\\DISPLAY2";
const auto game = reinterpret_cast<HMODULE>(uintptr_t{1});
const auto sdl = reinterpret_cast<HMODULE>(uintptr_t{2});
const auto other = reinterpret_cast<HMODULE>(uintptr_t{3});
const auto d3d9 = reinterpret_cast<HMODULE>(uintptr_t{4});
const auto dxgi = reinterpret_cast<HMODULE>(uintptr_t{5});
const auto embedded_module = reinterpret_cast<HMODULE>(uintptr_t{8});
const auto renderer_module = reinterpret_cast<HMODULE>(uintptr_t{9});
bool source_renderer = false;
bool converted = false;
bool symbols = true;
bool replaced = false;
HMODULE caller_module = game;
unsigned hooks = 0, reads = 0, calls = 0;
unsigned exw_hooks = 0;
unsigned prefix_tests = 0;
DWORD last_flags = 0;
bool carrier = false;
bool change_during_test = false;
bool real_mode = false;
bool refresh_only = false;
bool simulate_native_switch = false;
bool fail_native_restore = false;
LONG test_result = DISP_CHANGE_SUCCESSFUL;

HMODULE Module(const WCHAR* name) {
  if (name && !_wcsicmp(name, L"dxvk_d3d9.dll")) return embedded_module;
  if (name && !_wcsicmp(name, L"shaderapivk.dll")) return source_renderer ? renderer_module : nullptr;
  if (name && !_wcsicmp(name, L"d3d9.dll")) return d3d9;
  if (name && !_wcsicmp(name, L"dxgi.dll")) return dxgi;
  return !name ? game : !_wcsicmp(name, L"SDL2.dll") ? sdl : other;
}
BOOL FromAddress(DWORD, const WCHAR*, HMODULE* result) {
  *result = caller_module;
  return TRUE;
}
void* Symbol(HMODULE module, const char* name) {
  if (IS_INTRESOURCE(name)) {
    return module == d3d9 && symbols && (name == MAKEINTRESOURCEA(28257) || name == MAKEINTRESOURCEA(28258))
        ? reinterpret_cast<void*>(module) : nullptr;
  }
  if (module == dxgi && !strcmp(name, "CreateDXGIFactory2") && !symbols) return nullptr;
  if (module == embedded_module && !strcmp(name, "Direct3D9EnableMaximizedWindowedModeShim") && !symbols) return nullptr;
  if (module == game && !strcmp(name, "NexusReadSourceIdentityV1") && !carrier) return nullptr;
  return reinterpret_cast<void*>(module);
}

constexpr WCHAR D3D9_VERSION[] = L"OriginalFilename\0D3D9.dll\0\0ProductName\0\0DXVK";
constexpr WCHAR DXGI_VERSION[] = L"OriginalFilename\0dxgi.dll\0\0ProductName\0\0DXVK";
constexpr WCHAR SYSTEM_VERSION[] = L"OriginalFilename\0dxgi.dll\0\0ProductName\0\0WARP";
constexpr WCHAR EMBEDDED_VERSION[] =
    L"OriginalFilename\0D3D9.dll\0\0ProductName\0\0DXVK\0\0FileDescription\0\0Direct3D 9 Runtime";
const WCHAR* Version(HMODULE module, const WCHAR* name, const WCHAR* type) {
  Check(type == MAKEINTRESOURCEW(16) && name == MAKEINTRESOURCEW(1), "wrong version key");
  if (!converted) return SYSTEM_VERSION;
  if (module == embedded_module) return replaced ? D3D9_VERSION : EMBEDDED_VERSION;
  if (replaced) return module == d3d9 ? DXGI_VERSION : D3D9_VERSION;
  return module == d3d9 ? D3D9_VERSION : DXGI_VERSION;
}
DWORD VersionBytes(HMODULE, const WCHAR* value) {
  return value == EMBEDDED_VERSION ? sizeof(EMBEDDED_VERSION) : sizeof(D3D9_VERSION);
}
const WCHAR* Resource(HMODULE, const WCHAR* data) { return data; }
const WCHAR* Bytes(const WCHAR* data) { return data; }

BOOL Devices(const WCHAR*, DWORD index, DISPLAY_DEVICEW* device, DWORD) {
  if (index > 1) return FALSE;
  wcscpy_s(device->DeviceName, index ? SECOND : DISPLAY);
  device->StateFlags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | (index ? 0 : DISPLAY_DEVICE_PRIMARY_DEVICE);
  return TRUE;
}
BOOL Settings(const WCHAR* target, DWORD index, DEVMODEW* mode) {
  ++reads;
  *mode = Description<DEVMODEW>(3840, 2160);
  if (!_wcsicmp(target, SECOND)) mode->dmPosition.x = 3840;
  if (real_mode && index == ENUM_CURRENT_SETTINGS) mode->dmPelsWidth = 1600;
  if (refresh_only && index == ENUM_CURRENT_SETTINGS) mode->dmDisplayFrequency = 60;
  return TRUE;
}

const auto window_handle = reinterpret_cast<HWND>(uintptr_t{6});
const auto screen = reinterpret_cast<HMONITOR>(uintptr_t{7});
ULONGLONG clock_ms = 1000;
ULONGLONG ClockMs() { return clock_ms; }
HWND Foreground() { return window_handle; }
HWND Root(HWND window, UINT) { return window; }
DWORD WindowOwner(HWND, DWORD*) { return 0; }
HMONITOR Monitor(HWND window, DWORD) { return window == window_handle ? screen : nullptr; }
BOOL DisplayInfo(HMONITOR monitor, MONITORINFOEXW* info) {
  info->rcMonitor = {0, 0, 3840, 2160};
  wcscpy_s(info->szDevice, DISPLAY);
  return monitor == screen;
}
BOOL ToScreen(HWND window, POINT*) { return window == window_handle; }

template <typename Mode>
LONG WINAPI Original(Mode* mode, DWORD flags) {
  ++calls;
  last_flags = flags;
  if (flags == CDS_TEST) {
    if (mode && mode->dmSize < sizeof(Mode)) {
      Check(mode->dmICMMethod == 0 && mode->dmPanningHeight == 0, "short request copied bytes beyond dmSize");
      ++prefix_tests;
    }
    if (change_during_test) real_mode = true;
    if (mode) mode->dmPelsHeight = 7;
    return test_result;
  }
  if (simulate_native_switch) {
    if (mode && flags == CDS_FULLSCREEN) real_mode = true;
    else if (!flags) {
      if (fail_native_restore) return DISP_CHANGE_FAILED;
      real_mode = false;
    }
  }
  return DISP_CHANGE_SUCCESSFUL;
}
template <typename Char, typename Mode>
LONG WINAPI OriginalEx(const Char*, Mode* mode, HWND, DWORD flags, void*) {
  return Original(mode, flags);
}
}  // namespace

// Exercise the actual ABI wrappers with no USER32 dependency or desktop
// access. The test executable is linked without user32.lib.
namespace reshade {
struct hook {
  static bool apply_queued_actions() { return true; }
};
namespace log {
enum class level { info };
void message(level, const char*, ...) {}
}  // namespace log
namespace hooks {
bool is_hooked(void*) { return false; }
bool install(const char* name, void*, void*, bool) {
  ++::hooks;
  if (!strcmp(name, "ChangeDisplaySettingsExW")) ++exw_hooks;
  return true;
}
template <typename Mode>
auto call(LONG(WINAPI*)(Mode*, DWORD)) { return &Original<Mode>; }
template <typename Char, typename Mode>
auto call(LONG(WINAPI*)(const Char*, Mode*, HWND, DWORD, void*)) { return &OriginalEx<Char, Mode>; }
}  // namespace hooks
}  // namespace reshade

#define NR_NEXUS_WGL_FULLSCREEN_HOST 1
#define GetModuleHandleW Module
#define GetModuleHandleExW FromAddress
#define GetProcAddress Symbol
#define FindResourceW Version
#define SizeofResource VersionBytes
#define LoadResource Resource
#define LockResource Bytes
#define EnumDisplayDevicesW Devices
#define EnumDisplaySettingsW Settings
#define MonitorFromWindow Monitor
#define GetMonitorInfoW DisplayInfo
#ifdef NR_TEST_STAGED_WGL
#include <nexus_wgl_fullscreen.hpp>
#include <nexus_wgl_swap.hpp>
#else
#include "../../bridge/wgl_fullscreen.hpp"
#include "../../bridge/wgl_swap.hpp"
#endif
#undef EnumDisplayDevicesW
#undef LockResource
#undef LoadResource
#undef SizeofResource
#undef FindResourceW
#undef GetProcAddress
#undef GetModuleHandleExW
#undef GetModuleHandleW

#define GetTickCount64 ClockMs
#define GetForegroundWindow Foreground
#define GetAncestor Root
#define GetWindowThreadProcessId WindowOwner
#define ClientToScreen ToScreen
#include "../../bridge/wgl_presentation.hpp"
#undef ClientToScreen
#undef GetMonitorInfoW
#undef MonitorFromWindow
#undef GetWindowThreadProcessId
#undef GetAncestor
#undef GetForegroundWindow
#undef GetTickCount64
#undef EnumDisplaySettingsW

namespace {
using Fse = renodx::addons::dlss5::bridge::WglFullscreen;
namespace host = renodx::addons::dlss5::bridge::wgl;
namespace bridge = renodx::addons::dlss5::bridge;

struct Config {
  bool force = false;
  const char* enabled = nullptr;
  bool missing = false;
  const char* legacy = nullptr;
  bool get(const char* section, const char* key, std::vector<std::string>& values) const {
    if (!strcmp(section, "NR-Nexus-Bridge") && !strcmp(key, "Enabled")) {
      if (!enabled) return false;
      values = {enabled};
      return true;
    }
    if (!strcmp(section, "NR-Nexus-Bridge") && !strcmp(key, "SourceWindowed")) return false;
    if (!strcmp(section, "NR-Nexus-Bridge") && !strcmp(key, "SourceBorderless")) {
      Check(missing, "explicit fullscreen setting must take precedence");
      if (!legacy) return false;
      values = {legacy};
      return true;
    }
    Check(strcmp(section, "RenoDX.DLSS5") == 0 && strcmp(key, "NRFullscreenMode") == 0, "wrong key");
    if (missing) return false;
    values = {force ? "1" : "0"};
    return true;
  }
};

void Set(bool enabled) {
  host::Update(Fse::SECTION, Fse::KEY, {enabled ? "1" : "0"});
}

void Startup() {
  auto mode = Description<DEVMODEA>();
  host::AttachDxvk(Config{true});
  converted = true;
  symbols = false;
  host::AttachDxvk(Config{true});
  symbols = true;
  replaced = true;
  host::AttachDxvk(Config{true});
  replaced = false;
  carrier = true;
  host::AttachDxvk(Config{true});
  host::Attach(Config{});
  Set(true);
  Check(!hooks && !host::eligible.load(), "unrecognized DXVK or carrier enabled hooks");
  Check(!host::PreferCopy(), "pixel override before installation");
  carrier = false;
  converted = false;
  host::Attach(Config{});
  host::Update("wrong", Fse::KEY, {"1"});
  host::Update(Fse::SECTION, "SourceBorderless", {"1"});
  host::Update(Fse::SECTION, Fse::KEY, {"1", "0"});
  host::Update(Fse::SECTION, Fse::KEY, {"01"});
  host::Change(&mode, CDS_FULLSCREEN);
  Check(!hooks && !reads && calls == 1 && last_flags == CDS_FULLSCREEN, "non opt-in");
  Check(!host::PreferCopy(), "pixel override in follow mode");
  Set(true);
  Check(hooks == 4, "expected four ABI entries");
  Check(host::PreferCopy(), "missing default-enabled pixel selection");
  mode.dmFields |= DM_DISPLAYORIENTATION | DM_POSITION | DM_DISPLAYFIXEDOUTPUT;
  Check(host::Change(&mode, CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL && calls == 2 && last_flags == CDS_TEST
            && mode.dmPelsHeight == 1080 && reads == 4, "original Xonotic mode altered");
  host::Change<DEVMODEA>(nullptr, CDS_FULLSCREEN);
  Check(calls == 2, "focus loss");
  host::Change(&mode, CDS_FULLSCREEN);
  Set(false);
  Check(!host::PreferCopy(), "pixel selection retained after hot-off");
  host::Change<DEVMODEA>(nullptr, 0);
  Check(calls == 3, "hot-off pairing");
  host::Change<DEVMODEA>(nullptr, 0);
  Check(calls == 4 && !last_flags, "duplicate restore");
  Set(true);
  test_result = DISP_CHANGE_BADMODE;
  Check(host::Change(&mode, CDS_FULLSCREEN) == DISP_CHANGE_BADMODE && last_flags == CDS_TEST, "test failure");
  test_result = DISP_CHANGE_SUCCESSFUL;
  host::Change<DEVMODEA>(nullptr, 0);
  Check(calls == 6, "failed validation left a receipt");
  change_during_test = true;
  Check(host::Change(&mode, CDS_FULLSCREEN) == DISP_CHANGE_FAILED, "racing mode change reported success");
  change_during_test = real_mode = false;
}

void HotNativeHandoff() {
  auto mode = Description<DEVMODEA>(1600, 2160);
  host::ledger.Configure(false, true);
  simulate_native_switch = true;
  const auto original = calls;
  Check(host::Change(&mode, CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL && real_mode
            && calls == original + 1 && !host::ReadExclusive(window_handle)
            && !host::ledger.HasNativeHandoff(), "Follow did not preserve the real game request");
  host::ledger.Configure(true, true);
  Check(host::ledger.HasNativeHandoff() && !host::AdoptExclusive(nullptr), "native handoff not pending");
  Check(host::AdoptExclusive(window_handle) && !real_mode && calls == original + 2
            && host::ReadExclusive(window_handle), "actual native display did not restore and transfer ownership");
  Check(host::Change<DEVMODEA>(nullptr, CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL
            && !host::ReadExclusive(window_handle) && calls == original + 2,
        "the game's matching restore was not consumed after hot virtualization");

  host::ledger.Configure(false, true);
  host::Change(&mode, CDS_FULLSCREEN);
  host::ledger.Configure(true, true);
  fail_native_restore = true;
  const auto failure = calls;
  Check(!host::AdoptExclusive(window_handle) && real_mode && calls == failure + 1
            && !host::ledger.HasNativeHandoff() && !host::ReadExclusive(window_handle),
        "failed restore was retried or claimed as virtual");
  fail_native_restore = false;
  host::ledger.Configure(false, true);
  host::Change<DEVMODEA>(nullptr, 0);
  Check(!real_mode && !host::ReadExclusive(window_handle), "native game restore was not forwarded");

  // A foreign mode change is never converted, even when the monitor happens to
  // be on the game's window. An ordinary window does not cause a mode change.
  caller_module = other;
  host::Change(&mode, CDS_FULLSCREEN);
  caller_module = game;
  host::ledger.Configure(true, true);
  Check(!host::ledger.HasNativeHandoff() && !host::AdoptExclusive(window_handle) && real_mode,
        "unowned native mode was converted");
  host::Change<DEVMODEA>(nullptr, 0);
  host::ledger.Configure(false);
  simulate_native_switch = false;
}

void PixelFormat() {
  host::Attach(Config{false, nullptr, true, "1"});
  Check(host::PreferCopy(), "legacy borderless at bootstrap");
  host::Attach(Config{false, nullptr, false, "1"});
  Check(!host::PreferCopy(), "follow overrides legacy borderless");
  host::Attach(Config{false, nullptr, true, nullptr});
  Check(!host::PreferCopy() && host::automatic.load() && host::ledger.Forced(),
        "fresh Auto waits for an actual virtual fullscreen request before preferring copy");
  auto auto_mode = Description<DEVMODEA>();
  Check(host::Change(&auto_mode, CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL && host::ledger.Owned(DISPLAY)
            && !host::ledger.Owned(SECOND) && host::ReadExclusive(window_handle) && !host::ReadExclusive(nullptr)
            && host::PreferCopy(), "Auto selects only the requested display");
  host::Change<DEVMODEA>(nullptr, CDS_FULLSCREEN);
  Check(!host::ledger.Owned() && !host::PreferCopy(), "Auto leaves ordinary windows untouched after virtual exit");
  host::Attach(Config{true, "0"});
  Check(!host::PreferCopy(), "disabled bridge overrode WGL selection");
  host::Attach(Config{true, "1"});
  Check(host::PreferCopy(), "enabled bridge retained the previous disabled state");

  // Xonotic's legacy GDI request and the exchange flags observed on the driver.
  PIXELFORMATDESCRIPTOR request{};
  request.nSize = sizeof(request);
  request.nVersion = 1;
  request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  request.cColorBits = 24;
  request.cDepthBits = 24;
  request.cStencilBits = 8;
  std::array<PIXELFORMATDESCRIPTOR, 14> table{};
  auto& selected = table[12];
  selected = request;
  selected.dwFlags = 0x8225;
  selected.cAlphaBits = 8;
  auto copy = selected;
  copy.dwFlags = (selected.dwFlags & ~PFD_SWAP_EXCHANGE) | PFD_SWAP_COPY;
  for (int i = 1; i <= 6; ++i) table[i] = copy;
  table[1].cDepthBits = 16;
  table[2].cStencilBits = 0;
  table[3].cAlphaBits = 0;
  table[4].dwFlags |= PFD_STEREO;
  table[5].bReserved = 1;
  table[6].iLayerType = PFD_OVERLAY_PLANE;
  int queries = 0;
  const auto describe = [&](int format, PIXELFORMATDESCRIPTOR* value) {
    ++queries;
    if (format <= 0 || format >= static_cast<int>(table.size())) return 0;
    *value = table[format];
    return static_cast<int>(table.size()) - 1;
  };
  Check(host::PreferredPixelFormat(12, &request, describe) == 12, "selected a non-equivalent format");
  table[13] = copy;
  Check(host::PreferredPixelFormat(12, &request, describe) == 13 && request.dwFlags == 0x25 &&
            bridge::WglPresentation::BackBuffer(copy.dwFlags), "matching copy format was not preferred");
  Check(host::PreferredPixelFormat(13, &request, describe) == 13, "replaced native copy format");
  Check(host::PreferredPixelFormat(12, &request, [](int, PIXELFORMATDESCRIPTOR*) { return 0; }) == 12,
        "failed descriptor query lost the native format");
  queries = 0;
  for (const DWORD flag : {PFD_SWAP_EXCHANGE, PFD_SWAP_COPY, PFD_STEREO, PFD_DRAW_TO_BITMAP, PFD_SWAP_LAYER_BUFFERS}) {
    auto explicit_request = request;
    explicit_request.dwFlags |= flag;
    Check(host::PreferredPixelFormat(12, &explicit_request, describe) == 12, "explicit pixel hint changed");
  }
  request.dwFlags &= ~PFD_DOUBLEBUFFER;
  Check(host::PreferredPixelFormat(12, &request, describe) == 12 &&
            host::PreferredPixelFormat(12, nullptr, describe) == 12 &&
            host::PreferredPixelFormat(0, &request, describe) == 0 && !queries, "unrelated GDI request queried");
}

void ArbFormat() {
  // Window, double buffer, depth, sample buffers and samples must be preserved.
  const int attributes[] = {0x2001, 1, 0x2011, 1, 0x2022, 24, 0x2041, 1, 0x2042, 4, 0};
  int selected = 12;
  UINT matches = 91;
  int attempts = 0;
  const auto choose = [&](const int* hints, int* format, UINT* count) {
    ++attempts;
    if (std::memcmp(hints, attributes, sizeof(attributes) - sizeof(int)) ||
        hints[10] != 0x2007 || hints[11] != 0x2029 || hints[12] != 0) return false;
    *format = 13;
    *count = 1;
    return true;
  };
  const int exchange[] = {0x2001, 1, 0x2011, 1, 0x2007, 0x2028, 0};
  const int stereo[] = {0x2001, 1, 0x2011, 1, 0x2012, 1, 0};
  const int single[] = {0x2001, 1, 0x2011, 0, 0};
  const int offscreen[] = {0x2011, 1, 0};
  const FLOAT floating[] = {0x2022, 24, 0};
  std::array<int, 129> large{};
  large.fill(1);
  large[0] = 0x2001;
  large[2] = 0x2011;
  large.back() = 0;
  for (const auto* list : {exchange, stereo, single, offscreen, static_cast<const int*>(large.data())}) {
    Check(!host::ChooseCopy(list, nullptr, 1, &selected, &matches, choose), "explicit ARB selection changed");
  }
  Check(!host::ChooseCopy(attributes, nullptr, 2, &selected, &matches, choose) &&
            !host::ChooseCopy(attributes, floating, 1, &selected, &matches, choose) && !attempts,
        "ARB enumeration or floating attributes rewritten");
  for (int failure = 0; failure < 3; ++failure) {
    const auto fail = [failure](const int*, int* format, UINT* count) {
      *format = failure == 2 ? 0 : 13;
      *count = failure == 1 ? 0u : 1u;
      return failure != 0;
    };
    Check(!host::ChooseCopy(attributes, nullptr, 1, &selected, &matches, fail) && selected == 12 && matches == 91,
          "failed ARB trial contaminated the native retry");
  }
  const FLOAT empty[] = {0};
  Check(host::ChooseCopy(attributes, empty, 1, &selected, &matches, choose) && selected == 13 && matches == 1 &&
            attempts == 1 && attributes[10] == 0, "ARB copy selection lost attributes");
  const int implicit[] = {0x2011, 1, 0x2012, 0, 0x2022, 24, 0x2023, 8, 0};
  const int bitmap[] = {0x2011, 1, 0x2002, 1, 0};
  const int pbuffer[] = {0x2011, 1, 0x202D, 1, 0};
  const int no_window[] = {0x2011, 1, 0x2001, 0, 0};
  attempts = 0;
  const auto window = [&](const int* hints, int* format, UINT* count) {
    ++attempts;
    const int expected[] = {0x2011, 1, 0x2012, 0, 0x2022, 24, 0x2023, 8, 0x2001, 1, 0x2007, 0x2029, 0};
    *format = 24;
    *count = 1;
    return !std::memcmp(hints, expected, sizeof(expected));
  };
  for (const auto* list : {exchange, stereo, single, bitmap, pbuffer, no_window}) {
    Check(!host::ChooseCopy(list, empty, 1, &selected, &matches, window, true), "non-window ARB selection changed");
  }
  Check(!host::ChooseCopy(implicit, empty, 1, &selected, &matches, window) && !attempts,
        "implicit window requires DC evidence");
  Check(host::ChooseCopy(implicit, empty, 1, &selected, &matches, window, true)
            && selected == 24 && matches == 1 && attempts == 1, "implicit window copy with depth and stencil");
}

void Dxvk() {
  converted = true;
  Check(!host::DxvkModule(embedded_module), "a same-named DLL alone is not the embedded renderer");
  source_renderer = true;
  Check(host::DxvkModule(embedded_module), "embedded DXVK recognition");
  replaced = true;
  Check(!host::DxvkModule(embedded_module), "missing DXVK renderer description");
  replaced = false;
  symbols = false;
  Check(!host::DxvkModule(embedded_module), "missing embedded renderer export");
  symbols = true;
  source_renderer = false;
  auto mode = Description<DEVMODEW>(1024, 768);
  mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
  mode.dmDisplayFrequency = 0;
  const auto change = [&](const WCHAR* target, DWORD flags = CDS_FULLSCREEN) {
    return host::ChangeEx(target, &mode, nullptr, flags, nullptr);
  };
  caller_module = d3d9;
  change(DISPLAY);
  Check(last_flags == CDS_FULLSCREEN, "OpenGL proxy claimed a DXVK caller");
  refresh_only = true;
  decltype(host::ledger)::Display desktop{};
  Check(!host::Win32{}.Read(DISPLAY, desktop), "WGL consumed a real refresh transition");
  refresh_only = false;
  host::ChangeEx<WCHAR, DEVMODEW>(DISPLAY, nullptr, nullptr, 0, nullptr);
  host::AttachDxvk(Config{true});
  Check(!host::PreferCopy(), "Vulkan host changed WGL pixel selection");
  // Both host variants run in this one executable. The OpenGL startup test
  // consumed the once_flag, so check the layer's install list directly.
  const auto installed = hooks;
  const auto wide = exw_hooks;
  host::Install();
  Check(hooks == installed + 1 && exw_hooks == wide + 1, "layer installed unrelated APIs");
  const auto baseline = reads;
  for (const auto module : {game, sdl, other}) {
    caller_module = module;
    change(DISPLAY);
    Check(last_flags == CDS_FULLSCREEN, "layer intercepted an unrelated module");
  }
  caller_module = d3d9;
  converted = false;
  change(DISPLAY);
  Check(last_flags == CDS_FULLSCREEN, "reused module address");
  converted = true;
  for (const DWORD flags : {DWORD(CDS_TEST | CDS_FULLSCREEN), DWORD(CDS_FULLSCREEN | CDS_UPDATEREGISTRY),
                            DWORD(CDS_NORESET | CDS_UPDATEREGISTRY), DWORD(CDS_RESET), DWORD(0)}) {
    change(DISPLAY, flags);
    Check(last_flags == flags, "layer intercepted a system request");
  }
  change(nullptr);
  Check(last_flags == CDS_FULLSCREEN, "unnamed display");
  mode.dmFields |= DM_DISPLAYFLAGS;
  change(DISPLAY);
  Check(last_flags == CDS_FULLSCREEN, "registry restore swallowed");
  mode.dmFields &= ~DM_DISPLAYFLAGS;
  Set(false);
  change(DISPLAY);
  Check(last_flags == CDS_FULLSCREEN && reads == baseline, "follow mode or unrelated call read the desktop");
  Set(true);
  real_mode = true;
  change(DISPLAY);
  Check(last_flags == CDS_FULLSCREEN, "native mode lost its restore");
  real_mode = false;
  refresh_only = true;
  Check(change(DISPLAY) == DISP_CHANGE_SUCCESSFUL && last_flags == CDS_FULLSCREEN,
        "DXVK claimed another caller's refresh change");
  refresh_only = false;
  Check(change(DISPLAY) == DISP_CHANGE_SUCCESSFUL && last_flags == CDS_TEST && mode.dmPelsHeight == 768,
        "LFS D3D8 -> D3D9 WSI mode changed");
  // No ExW restore arrives when the physical display still equals the desktop.
  Check(change(SECOND) == DISP_CHANGE_SUCCESSFUL && last_flags == CDS_TEST, "stale DXVK display receipt");
  caller_module = dxgi;
  mode.dmFields |= DM_DISPLAYFREQUENCY;
  mode.dmDisplayFrequency = 144;
  test_result = DISP_CHANGE_BADMODE;
  Check(change(DISPLAY) == DISP_CHANGE_BADMODE && last_flags == CDS_TEST, "DXGI invalid frequency accepted");
  test_result = DISP_CHANGE_SUCCESSFUL;
  mode.dmFields &= ~DM_DISPLAYFREQUENCY;
  Check(change(DISPLAY) == DISP_CHANGE_SUCCESSFUL && last_flags == CDS_TEST, "DXVK frequency retry");
  const auto before = calls;
  host::ChangeEx<WCHAR, DEVMODEW>(DISPLAY, nullptr, nullptr, CDS_FULLSCREEN, nullptr);
  Check(calls == before + 1 && last_flags == CDS_FULLSCREEN, "layer consumed an unrelated release");
}

void Passthrough() {
  auto mode = Description<DEVMODEW>();
  for (const DWORD flags : {DWORD(CDS_TEST | CDS_FULLSCREEN), DWORD(CDS_UPDATEREGISTRY | CDS_NORESET),
                            DWORD(CDS_GLOBAL | CDS_UPDATEREGISTRY), DWORD(CDS_RESET), DWORD(CDS_SET_PRIMARY), DWORD(0)}) {
    const auto before = calls;
    host::ChangeEx(DISPLAY, &mode, nullptr, flags, nullptr);
    Check(calls == before + 1 && last_flags == flags, "system call intercepted");
  }
  for (int i = 0; i < 11; ++i) {
    auto input = mode;
    if (i == 0) input.dmDriverExtra = 4;
    if (i == 1) input.dmFields &= ~DM_PELSHEIGHT;
    if (i == 2) input.dmSize = 0;
    if (i == 3) input.dmFields |= DM_POSITION;
    if (i == 4) { input.dmFields |= DM_DISPLAYORIENTATION; input.dmDisplayOrientation = DMDO_90; }
    if (i == 5) input.dmPelsWidth = 0;
    if (i == 6) input.dmFields |= DM_PRINTQUALITY;
    if (i == 7) caller_module = other;
    if (i == 8) real_mode = true;
    host::ChangeEx(SECOND, &input, i == 9 ? reinterpret_cast<HWND>(game) : nullptr,
                   CDS_FULLSCREEN, i == 10 ? &input : nullptr);
    Check(last_flags == CDS_FULLSCREEN, "unsafe target intercepted");
    host::ChangeEx<WCHAR, DEVMODEW>(SECOND, nullptr, nullptr, CDS_FULLSCREEN, nullptr);
    caller_module = game;
    real_mode = false;
  }
}

void Lifetime() {
  auto wide = Description<DEVMODEW>();
  const auto before = calls;
  caller_module = sdl;
  host::ChangeEx(SECOND, &wide, nullptr, CDS_FULLSCREEN, nullptr);
  Check(last_flags == CDS_TEST, "SDL request");
  host::ChangeEx<WCHAR, DEVMODEW>(DISPLAY, nullptr, nullptr, CDS_FULLSCREEN, nullptr);
  host::ChangeEx<WCHAR, DEVMODEW>(SECOND, nullptr, nullptr, CDS_FULLSCREEN, nullptr);
  Check(calls == before + 2, "secondary display pairing");
  host::ChangeEx(DISPLAY, &wide, nullptr, CDS_FULLSCREEN, nullptr);
  host::ChangeEx<WCHAR, DEVMODEW>(nullptr, nullptr, nullptr, 0, nullptr);
  Check(calls == before + 4 && last_flags == 0, "multi-display commit");
  caller_module = game;
  Set(false);
  host::Change(&wide, CDS_FULLSCREEN);
  host::ChangeEx<WCHAR, DEVMODEW>(SECOND, nullptr, nullptr, CDS_FULLSCREEN, nullptr);
  Set(true);
  host::Change(&wide, CDS_FULLSCREEN);
  Check(last_flags == CDS_FULLSCREEN, "lost native mode");
  host::Change<DEVMODEW>(nullptr, 0);
  Check(calls == before + 8 && last_flags == 0, "native reset was swallowed");
  host::Change(&wide, CDS_FULLSCREEN);
  auto desktop = Description<DEVMODEW>(3840, 2160);
  host::Change(&desktop, 0);
  Check(calls == before + 9 && last_flags == CDS_TEST, "explicit desktop restore");
  auto ansi = Description<DEVMODEA>();
  host::ChangeEx("\\\\.\\DISPLAY1", &ansi, nullptr, CDS_FULLSCREEN, nullptr);
  Check(last_flags == CDS_TEST, "ExA request");
  host::Update(Fse::SECTION, Fse::KEY, {});
  host::ChangeEx<char, DEVMODEA>("\\\\.\\DISPLAY1", nullptr, nullptr, CDS_FULLSCREEN, nullptr);
  Check(calls == before + 10 && hooks == 4, "removal dropped virtual exit");
}

BOOL WINAPI DelegateSwap(const void* chain, HDC dc) {
  return host::SwapScope::Delegate(chain, dc);
}

void SwapScope() {
  const auto dc = reinterpret_cast<HDC>(uintptr_t{8});
  const auto different_dc = reinterpret_cast<HDC>(uintptr_t{9});
  using Scope = host::SwapScope;
  int chain = 0, context = 0, other_context = 0;
  Check(!DelegateSwap(&chain, dc), "delegated outside a swap");
  {
    Scope outer(&chain, &context, dc);
    Check(!DelegateSwap(&context, dc) && !DelegateSwap(&chain, different_dc), "wrong chain or HDC");
    bool foreign = true;
    std::thread thread([&] { foreign = DelegateSwap(&chain, dc) != FALSE; });
    thread.join();
    Check(!foreign, "swap crossed threads");
    {
      Scope nested(&chain, &context, dc);
      Check(!DelegateSwap(&chain, dc) && !nested.Complete(&context), "recursive grant");
    }
    Check(DelegateSwap(&chain, dc) && !DelegateSwap(&chain, dc), "grant was not unique");
    Check(outer.Complete(&context) && !outer.Complete(&context), "grant consumed twice");
  }
  {
    Scope changed(&chain, &context, dc);
    Check(DelegateSwap(&chain, dc) && !changed.Complete(&other_context) && !changed.Complete(&context),
          "stale context delegated");
  }
  {
    Scope abandoned(&chain, &context, dc);
    Check(DelegateSwap(&chain, dc), "missing grant before scope exit");
  }
  Check(!DelegateSwap(&chain, dc), "grant survived scope exit");
  Scope next(&chain, &context, dc);
  Check(!next.Complete(&context), "grant leaked to next frame");
}

void Presentation() {
  using Wgl = bridge::WglPresentation;
  Check(Wgl::BackBuffer(PFD_DOUBLEBUFFER) && Wgl::BackBuffer(PFD_DOUBLEBUFFER | PFD_SWAP_COPY)
            && !Wgl::BackBuffer(0) && !Wgl::BackBuffer(PFD_DOUBLEBUFFER | PFD_SWAP_EXCHANGE)
            && !Wgl::BackBuffer(PFD_DOUBLEBUFFER | PFD_STEREO), "invalid backbuffer type");
  bridge::Session session{};
  session.status = static_cast<LONG>(bridge::Status::RUNNING);
  session.processor_pid = 42;
  session.visible = 1;
  session.route.generation = 1;
  session.presented = 17;
  Wgl output;
  Check(!output.Progress(&session, true, 0, 0), "inherited presented count");
  session.presented = 18;
  Check(output.Progress(&session, true, 0, 1) && output.Progress(&session, true, 0, 200)
            && !output.Progress(&session, true, 0, 201), "200 ms stall boundary");
  session.route.generation = 2;
  session.presented = 19;
  Check(!output.Progress(&session, true, 0, 202), "generation carried progress");
  session.presented = 20;
  session.busy = 1;
  Check(!output.Progress(&session, false, 0, 203) && !output.Progress(&session, false, 1, 204),
        "unsubmitted frame started delegation");
  session.visible = 0;
  Check(!output.Progress(&session, true, 1, 205), "hidden carrier");
  session.visible = 1;
  Check(!output.Progress(&session, true, 1, 206), "stale progress after visibility change");
  session.status = static_cast<LONG>(bridge::Status::STOPPING);
  session.presented = 21;
  Check(!output.Progress(&session, true, 1, 207), "stopped carrier");
  session.status = static_cast<LONG>(bridge::Status::RUNNING);
  session.processor_pid = 0;
  Check(!output.Progress(&session, true, 1, 208), "missing carrier PID");
  session.presented = 22;
  Check(!output.Progress(&session, true, 1, 209), "detached carrier progress");
  session.processor_pid = 42;
  session.route.width = 3840;
  session.route.height = 2160;
  session.route.source_window = reinterpret_cast<uintptr_t>(window_handle);
  const auto dc = reinterpret_cast<HDC>(uintptr_t{8});
  int chain = 0, context = 0;
  const auto handoff = [&](bool submitted, LONG previous_busy) {
    host::SwapScope scope(&chain, &context, dc);
    const auto delay = output.Handoff(DelegateSwap, &chain, dc, window_handle, {0, 0, 3840, 2160},
                                      &session, submitted, previous_busy, PFD_DOUBLEBUFFER, 0);
    Check(!delay.timer && !delay.timeout, "unsynchronized swap added pacing");
    const bool delegated = scope.Complete(&context);
    Check(output.Delegated() == delegated, "grant and producer disagree");
    return delegated;
  };
  Check(!handoff(true, 1), "stale progress after restart");
  session.presented = 23;
  Check(handoff(true, 1), "current visible carrier failed to delegate");
  session.busy = 2;
  clock_ms += 199;
  Check(handoff(false, 1), "busy ring lost a live grant");
  clock_ms += 1;
  session.busy = 3;
  Check(!handoff(false, 2), "stalled carrier retained a grant");
  session.presented = 24;
  Check(handoff(true, 3) && !handoff(false, 3), "submission failure did not restore native swap");
}

template <typename Mode>
void ShortMode(WORD bytes, DWORD fields) {
  Set(true);
  auto mode = Description<Mode>(3840, 2160);
  mode.dmSize = bytes;
  mode.dmFields = fields;
  mode.dmICMMethod = mode.dmPanningHeight = 0xcafebeef;
  const auto before = calls;
  const auto observed = prefix_tests;
  Check(host::Change(&mode, CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL && last_flags == CDS_TEST
            && prefix_tests == observed + 1 && mode.dmICMMethod == 0xcafebeef, "enumerated DEVMODE rejected");
  host::Change<Mode>(nullptr, CDS_FULLSCREEN);
  Check(calls == before + 1, "short mode restore");
  for (const auto size : {bytes - 1, bytes + 1, int(sizeof(Mode)) + 1}) {
    mode.dmSize = static_cast<WORD>(size);
    host::Change(&mode, CDS_FULLSCREEN);
    Check(last_flags == CDS_FULLSCREEN, "unrecognized descriptor length accepted");
    host::Change<Mode>(nullptr, CDS_FULLSCREEN);
  }
}
}  // namespace

int main() {
  try {
    Startup();
    Passthrough();
    Lifetime();
    ShortMode<DEVMODEA>(124, 0x007c0080);
    ShortMode<DEVMODEA>(124, 0x207c00a0);
    ShortMode<DEVMODEW>(188, 0x207c00a0);
    HotNativeHandoff();
    PixelFormat();
    ArbFormat();
    Dxvk();
    SwapScope();
    Presentation();
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen wgl-enter follow=unchanged fullscreen=virtual test=preserved layout=native unsupported=declined");
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen wgl-lifetime focus=paired hot-off=paired native=retained batch=passthrough changed=failed");
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen wgl-size a124=virtual w188=virtual truncated=native tail=zero");
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen dxvk-wsi d3d9=virtual dxgi=virtual missing=native follow=native restore=native retry=verified");
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen wgl-swap grant=single recursive=native thread=local context=checked progress=required busy=bounded timeout=200");
    std::puts("NR_RELEASE_PARITY cross-api-fullscreen wgl-format gdi=exact arb=attributes explicit=native mismatch=native failed=unchanged policy=checked");
    nr::test::cross_api::Receipt("cross-api-wgl-fullscreen");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
#endif
