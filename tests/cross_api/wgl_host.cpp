/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <gl/gl.h>
#include <psapi.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <stdexcept>
#include <thread>
#include <type_traits>

#include "../../bridge/wgl_host/client.hpp"

using WglControl = renodx::addons::dlss5::bridge::wgl_host::Control;

#if defined(NR_TEST_WGL_MODULE)
namespace {
unsigned int reads = 0;
bool found_scope = false;
// System OpenGL imports GLU32, which in turn imports GL 1.1 from the first
// opengl32.dll. A mock host missing those declarations fails to load the
// real system module before the WGL forwarding code can be exercised.
template <typename Function>
Function Resolve(const char*) { return nullptr; }
template <typename Function, typename... Args>
auto Forward(Function, Args...) -> std::invoke_result_t<Function, Args...> {
  if constexpr (!std::is_void_v<std::invoke_result_t<Function, Args...>>) return {};
}
}
#include "wgl_exports.inc"
extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void*, uint32_t) { return true; }
extern "C" __declspec(dllexport) bool ReShadeGetConfigValue(void*, void*, const char*, const char*, char* text, size_t* n) {
  ++reads;
  if (*n < 3) return false;
  text[0] = '1';
  text[1] = text[2] = 0;
  *n = 2;
  return true;
}
extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char* text) {
  if (std::strstr(text, "NR-WGL-SWAP/1 import=1")) found_scope = true;
}
extern "C" __declspec(dllexport) unsigned TestReads() { return reads; }
extern "C" __declspec(dllexport) bool TestScope() { return found_scope; }
extern "C" __declspec(dllexport) bool TestForeignControl(WglControl control, HMODULE addon, HMODULE host, DWORD request) {
  const volatile auto result = control(addon, host, request);
  return result != FALSE;
}
#else
#include "../../bridge/wgl_host/imports.hpp"
#include "../../bridge/wgl_host/swap.hpp"
#include "../../bridge/wgl_presentation.hpp"

namespace bridge = renodx::addons::dlss5::bridge;
namespace companion = bridge::wgl_host;
namespace {
void Check(bool result, const char* message) {
  if (!result) throw std::runtime_error(message);
}

void Scope() {
  using Swap = companion::Swap;
  int chain = 1;
  const Swap::Target source{reinterpret_cast<HDC>(uintptr_t{1}), reinterpret_cast<HGLRC>(uintptr_t{2}),
                            reinterpret_cast<HWND>(uintptr_t{3}), reinterpret_cast<HWND>(uintptr_t{4}), 7};
  Check(!Swap::Prepare(&chain, source) && !Swap::Consume(source), "claimed outside a source swap");
  {
    Swap scope(source);
    Check(Swap::Prepare(&chain, source), "missing prepare");
    bool leaked = false;
    std::thread probe([&]() { leaked = Swap::Consume(source); });
    probe.join();
    Check(!leaked && Swap::Consume(source) && !Swap::Consume(source), "wrong thread or duplicate consume");
  }
  {
    Swap scope(source);
    Check(!Swap::Consume(source) && !Swap::Prepare(&chain, source), "late claim");
  }
  {
    Swap scope(source);
    Check(Swap::Prepare(&chain, source) && !Swap::Prepare(&chain, source) && !Swap::Consume(source), "duplicate grant");
  }
  {
    Swap scope(source);
    Check(Swap::Prepare(&chain, source), "outer grant");
    {
      Swap nested(source);
      Check(!Swap::Prepare(&chain, source) && !Swap::Consume(source), "recursive grant");
    }
    Check(!Swap::Consume(source), "reused outer grant");
  }
  for (int field = 0; field < 5; ++field) {
    auto other = source;
    if (field == 0) other.dc = nullptr;
    if (field == 1) other.context = nullptr;
    if (field == 2) other.window = nullptr;
    if (field == 3) other.foreground = nullptr;
    if (field == 4) other.epoch = 8;
    Swap scope(source);
    Check(Swap::Prepare(&chain, source) && !Swap::Consume(other) && !Swap::Consume(source), "target mismatch");
  }
  {
    Swap scope(source);
    Check(Swap::Prepare(&chain, source), "abandoned swap");
  }
  {
    Swap scope(source);
    Check(!Swap::Consume(source), "failed swap retained grant");
  }
}

BOOL WINAPI Substitute(HDC) { return 42; }
BOOL WINAPI Other(HDC) { return 24; }
__declspec(noinline) BOOL Probe() { return SwapBuffers(nullptr); }

// Examine the real public import without issuing any display-mode request.
__declspec(noinline) HMODULE DisplayOwner() {
  HMODULE owner = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&ChangeDisplaySettingsA), &owner);
  return owner;
}

void Imports() {
  companion::Imports slots;
  const auto source = GetModuleHandleW(nullptr);
  const auto swap = std::bit_cast<decltype(&SwapBuffers)>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "SwapBuffers"));
  Check(!slots.Attach(source, "GDI32.dll", "SwapBuffers", &Other, &Substitute), "accepted an unknown original");
  Check(slots.Attach(source, "GDI32.dll", "SwapBuffers", swap, &Substitute), "import not found");
  Check(Probe() == 42, "missing imported boundary");
  Check(!slots.Attach(source, "GDI32.dll", "SwapBuffers", swap, &Other), "double binding");
  slots.Detach();
  Check(slots.Attach(source, "GDI32.dll", "SwapBuffers", swap, &Other) && Probe() == 24, "did not restore original");
  slots.Detach();
}

template <typename Fn>
Fn Entry(HMODULE module, const char* name) {
  const auto fn = std::bit_cast<Fn>(GetProcAddress(module, name));
  Check(fn != nullptr, name);
  return fn;
}

// A separate process keeps the ABI test's opengl32.dll stub out of the
// native ICD path. Neither window is ever shown or presented.
struct Bootstrap {
  const WNDCLASSW wc{.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr),
                     .lpszClassName = L"NrWglBootstrapFixture"};
  HMODULE system_gl = nullptr, proxy = nullptr;
  decltype(&wglMakeCurrent) bind = nullptr;
  decltype(&wglDeleteContext) destroy = nullptr;
  ATOM registered = 0;
  HWND window = nullptr;
  HDC dc = nullptr;
  HGLRC context = nullptr;

  Bootstrap() = default;
  Bootstrap(const Bootstrap&) = delete;
  Bootstrap& operator=(const Bootstrap&) = delete;
  ~Bootstrap() {
    if (!Close()) std::fputs("FAIL WGL bootstrap cleanup\n", stderr);
  }

  void OpenWindow() {
    window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP,
                             0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    Check(window && !IsWindowVisible(window), "hidden WGL window");
    dc = GetDC(window);
    Check(dc && WindowFromDC(dc) == window && !GetPixelFormat(dc), "new WGL DC");
  }

  bool CloseWindow() noexcept {
    if (context && (!bind(nullptr, nullptr) || !destroy(context))) return false;
    context = nullptr;
    // A CS_OWNDC device context belongs to the window until DestroyWindow.
    if (dc) ReleaseDC(window, dc);
    dc = nullptr;
    if (window && !DestroyWindow(window)) return false;
    window = nullptr;
    return true;
  }

  bool Close() noexcept {
    if (!CloseWindow()) return false;
    if (registered && !UnregisterClassW(wc.lpszClassName, wc.hInstance)) return false;
    registered = 0;
    if (proxy && !FreeLibrary(proxy)) return false;
    proxy = nullptr;
    if (system_gl && !FreeLibrary(system_gl)) return false;
    system_gl = nullptr;
    return true;
  }
};

void NativeBootstrap(const wchar_t* system_path, const wchar_t* proxy_path) {
  using ChooseArb = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*);
  constexpr char EXTENSION[] = "wglChoosePixelFormatARB";
  const auto valid = [](PROC fn) {
    const auto address = reinterpret_cast<uintptr_t>(fn);
    return address > 3 && address != UINTPTR_MAX;
  };
  Bootstrap test;
  test.system_gl = LoadLibraryExW(system_path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  Check(test.system_gl && test.system_gl == GetModuleHandleW(system_path), "system OpenGL");
  test.proxy = LoadLibraryExW(proxy_path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  Check(test.proxy && test.proxy != test.system_gl, "WGL proxy");
  const auto create = Entry<decltype(&wglCreateContext)>(test.system_gl, "wglCreateContext");
  test.bind = Entry<decltype(&wglMakeCurrent)>(test.system_gl, "wglMakeCurrent");
  test.destroy = Entry<decltype(&wglDeleteContext)>(test.system_gl, "wglDeleteContext");
  const auto current = Entry<decltype(&wglGetCurrentContext)>(test.system_gl, "wglGetCurrentContext");
  const auto current_dc = Entry<decltype(&wglGetCurrentDC)>(test.system_gl, "wglGetCurrentDC");
  const auto native_get = Entry<decltype(&wglGetProcAddress)>(test.system_gl, "wglGetProcAddress");
  const auto proxy_get = Entry<decltype(&wglGetProcAddress)>(test.proxy, "wglGetProcAddress");
  test.registered = RegisterClassW(&test.wc);
  Check(test.registered && !current() && !current_dc(), "WGL initial state");
  test.OpenWindow();
  constexpr DWORD REQUIRED = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  const PIXELFORMATDESCRIPTOR request{.nSize = sizeof(PIXELFORMATDESCRIPTOR), .nVersion = 1,
      .dwFlags = REQUIRED, .iPixelType = PFD_TYPE_RGBA, .cColorBits = 32, .cAlphaBits = 8,
      .cDepthBits = 24, .cStencilBits = 8};
  const int initial = ChoosePixelFormat(test.dc, &request);
  Check(initial > 0 && SetPixelFormat(test.dc, initial, &request), "bootstrap pixel format");
  test.context = create(test.dc);
  Check(test.context && test.bind(test.dc, test.context) && current() == test.context && current_dc() == test.dc,
        "bootstrap WGL context");
  const auto native = native_get(EXTENSION);
  const auto wrapped = proxy_get(EXTENSION);
  Check(valid(native) && valid(wrapped), "bootstrap extension lookup");
  Check(test.CloseWindow() && !current() && !current_dc(), "retire bootstrap context and window");
  test.OpenWindow();

  constexpr int ATTRIBUTES[] = {
      0x2001, TRUE, 0x2010, TRUE, 0x2011, TRUE, 0x2012, FALSE,  // window, OpenGL, double buffer, no stereo
      0x2013, 0x202B, 0x2015, 8, 0x2017, 8, 0x2019, 8, 0x201B, 8,  // RGBA, eight bits per channel
      0x2022, 24, 0x2023, 8, 0};  // depth, stencil, end
  const auto choose = [&](PROC saved, const char* route) {
    int format = 0;
    UINT count = 0;
    SetLastError(ERROR_SUCCESS);
    const BOOL result = std::bit_cast<ChooseArb>(saved)(test.dc, ATTRIBUTES, nullptr, 1, &format, &count);
    const auto error = GetLastError();
    PIXELFORMATDESCRIPTOR pfd{};
    const bool ok = result && count && format > 0 && DescribePixelFormat(test.dc, format, sizeof(pfd), &pfd) >= format
        && (pfd.dwFlags & (REQUIRED | PFD_STEREO | PFD_GENERIC_FORMAT)) == REQUIRED && pfd.iPixelType == PFD_TYPE_RGBA
        && pfd.cRedBits >= 8 && pfd.cGreenBits >= 8 && pfd.cBlueBits >= 8 && pfd.cAlphaBits >= 8
        && pfd.cDepthBits >= 24 && pfd.cStencilBits >= 8 && !current() && !current_dc();
    std::printf("NATIVE_GPU WGL bootstrap bits=%zu route=%s result=%d error=%lu count=%u format=%d "
                "rgba=%u/%u/%u/%u depth=%u stencil=%u flags=%08lx valid=%d\n",
                sizeof(void*) * 8, route, result, error, count, format, unsigned(pfd.cRedBits), unsigned(pfd.cGreenBits),
                unsigned(pfd.cBlueBits), unsigned(pfd.cAlphaBits), unsigned(pfd.cDepthBits), unsigned(pfd.cStencilBits),
                pfd.dwFlags, int(ok));
    std::fflush(stdout);
    return ok ? format : 0;
  };
  // Each result must satisfy the request. A preferred copy-swap format
  // may legitimately have a different index. Only set the DC format once.
  Check(choose(native, "driver") != 0, "driver bootstrap baseline");
  const int selected = choose(wrapped, "proxy");
  const bool fresh_native = valid(native_get(EXTENSION));
  const bool fresh_proxy = valid(proxy_get(EXTENSION));
  PIXELFORMATDESCRIPTOR selected_format{};
  const bool applied = selected && DescribePixelFormat(test.dc, selected, sizeof(selected_format), &selected_format)
      && SetPixelFormat(test.dc, selected, &selected_format) && GetPixelFormat(test.dc) == selected;
  const bool cleaned = !current() && !current_dc() && test.Close();
  std::printf("NATIVE_GPU WGL bootstrap bits=%zu fresh_driver=%d fresh_proxy=%d applied=%d cleanup=%d\n",
              sizeof(void*) * 8, int(fresh_native), int(fresh_proxy), int(applied), int(cleaned));
  Check(cleaned, "WGL bootstrap cleanup");
  Check(!fresh_native && !fresh_proxy, "fresh lookup without a current context");
  Check(selected && applied, "proxy lost the saved bootstrap extension");
  std::printf("PASS NATIVE_GPU WGL bootstrap bits=%zu\n", sizeof(void*) * 8);
}
}  // namespace

extern "C" __declspec(dllexport) void AddonInit() {}
extern "C" __declspec(dllexport) void AddonUninit() {}
#ifndef _WIN64
#pragma comment(linker, "/EXPORT:ReShadeNexusDelegateWglSwap=_ReShadeNexusDelegateWglSwap@8")
#endif
extern "C" __declspec(dllexport) BOOL WINAPI ReShadeNexusDelegateWglSwap(const void*, HDC) { return FALSE; }

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 3, "missing fixture path");
    wchar_t path[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(path, MAX_PATH);
    Check(length && length < MAX_PATH - 14 && !wcscat_s(path, L"\\opengl32.dll"), "system module path");
    if (!std::wcscmp(argv[1], L"--native-bootstrap")) {
      NativeBootstrap(path, argv[2]);
      return 0;
    }
    Scope();
    Imports();
    const auto display_owner = DisplayOwner();
    Check(display_owner != nullptr, "missing native display import");
    const auto addon = GetModuleHandleW(nullptr);
    const auto host = LoadLibraryExW(argv[2], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    Check(host && host == GetModuleHandleW(L"opengl32.dll"), "mock source host");
    const auto queries = Entry<unsigned (*)()>(host, "TestReads");
    const auto scoped = Entry<bool (*)()>(host, "TestScope");
    const auto proxy = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    Check(proxy && !queries(), "config queried under loader lock");
    Check(DisplayOwner() == proxy, "early CDS boundary");
    Check(!GetModuleHandleW(path), "eager GL load");
    const auto choose = Entry<decltype(&ChoosePixelFormat)>(proxy, "wglChoosePixelFormat");
    const auto current = Entry<decltype(&wglGetCurrentContext)>(proxy, "wglGetCurrentContext");
    const auto get = Entry<decltype(&wglGetProcAddress)>(proxy, "wglGetProcAddress");
    SetLastError(0);
    Check(!current(), "unexpected GL context");
    Check(GetLastError() != ERROR_PROC_NOT_FOUND, "system GL initialization");
    Check(!get(nullptr) && !get("NR_unsupported_ext"), "unexpected GL extension");
    HMODULE modules[256]{};
    DWORD bytes = 0;
    Check(K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &bytes) && bytes <= sizeof(modules),
          "module enumeration");
    bool resolved = false;
    for (size_t i = 0; i < bytes / sizeof(HMODULE); ++i) {
      wchar_t actual[MAX_PATH]{};
      if (modules[i] == host || !GetModuleFileNameW(modules[i], actual, MAX_PATH)) continue;
      if (!_wcsicmp(path, actual) && GetProcAddress(modules[i], "wglGetCurrentContext")) resolved = true;
    }
    Check(resolved, "wrong GL forwarding target");
    const PIXELFORMATDESCRIPTOR pfd{.nSize = sizeof(PIXELFORMATDESCRIPTOR), .nVersion = 1};
    Check(!choose(nullptr, &pfd), "invalid DC accepted");
    Check(bridge::WglPresentation::Bind(addon, addon, true, true) == &ReShadeNexusDelegateWglSwap && !scoped(),
          "companion took precedence over v6b");
    const auto control = Entry<WglControl>(proxy, "NexusWglControlV1");
    const auto foreign = Entry<bool (*)(WglControl, HMODULE, HMODULE, DWORD)>(host, "TestForeignControl");
    Check(!foreign(control, addon, host, companion::ENABLED), "accepted a foreign registration");
    for (unsigned i = 0; i < 2; ++i) {
      const auto delegate = bridge::WglPresentation::Bind(addon, host, true, i + 1);
      const auto reader = bridge::WglPresentation::Reader();
      Check(delegate && scoped() && reader && !reader(nullptr), "Force and Auto bind the companion receipt");
      Check(!delegate(&i, nullptr), "delegated without a live source");
      Check(!foreign(control, addon, host, companion::UNBIND), "foreign caller detached the frontend");
      bridge::WglPresentation::Policy(false);
      bridge::WglPresentation::Unbind();
      Check(!control(addon, host, companion::UNBIND), "binding survived frontend unload");
    }
    Check(FreeLibrary(proxy) && FreeLibrary(host), "unload");
    Check(DisplayOwner() == display_owner, "CDS import was not restored");
    Imports();
    std::printf("PASS WGL ABI bits=%zu, early CDS, scoped import, TLS, native fallback, bind/rebind and unload\n", sizeof(void*) * 8);
    return 0;
  } catch (const std::exception& failure) {
    std::fprintf(stderr, "FAIL %s (%lu)\n", failure.what(), GetLastError());
    return 1;
  }
}
#endif
