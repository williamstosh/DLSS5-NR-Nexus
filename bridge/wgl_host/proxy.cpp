/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <windows.h>
#include <gl/gl.h>
#include <intrin.h>

#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <type_traits>

#include "../wgl_swap.hpp"
#include "client.hpp"
#include "display.hpp"
#include "swap.hpp"

namespace bridge = renodx::addons::dlss5::bridge;
namespace wgl = bridge::wgl;
namespace companion = bridge::wgl_host;

namespace {
std::atomic<HMODULE> frontend{nullptr};
std::atomic<HWND> hot_fullscreen_window{nullptr};
std::atomic_uint64_t epoch{1};
std::atomic<DWORD> frontend_bytes{0};
std::atomic<DWORD> host_bytes{0};
bool scoped = false;

// Resolve module boundaries only on the control path. A foreign call made
// inside an add-on callback must not claim or consume the game's permission.
bool Origin(HMODULE module, DWORD bytes, const void* caller) noexcept {
  return module && reinterpret_cast<uintptr_t>(caller) - reinterpret_cast<uintptr_t>(module) < bytes;
}

// Never resolve a bare "opengl32.dll" here. That is the official ReShade
// proxy itself. The Windows GL module is acquired once on the first GL call.
HMODULE SystemGl() noexcept {
  static const auto library = []() -> HMODULE {
    wchar_t path[MAX_PATH]{};
    const auto n = GetSystemDirectoryW(path, MAX_PATH);
    constexpr wchar_t SUFFIX[] = L"\\opengl32.dll";
    if (!n || n > MAX_PATH - std::size(SUFFIX)) return nullptr;
    std::wmemcpy(path + n, SUFFIX, std::size(SUFFIX));
    const auto module = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module && module != companion::host ? module : nullptr;
  }();
  return library;
}

template <typename Function>
Function Resolve(const char* name) noexcept {
  const auto error = GetLastError();
  const auto module = SystemGl();
  const auto fn = module ? std::bit_cast<Function>(GetProcAddress(module, name)) : nullptr;
  SetLastError(fn ? error : ERROR_PROC_NOT_FOUND);
  return fn;
}

template <typename Function, typename... Args>
auto Forward(Function function, Args... args) noexcept -> std::invoke_result_t<Function, Args...> {
  if (function) return function(args...);
  SetLastError(ERROR_PROC_NOT_FOUND);
  if constexpr (!std::is_void_v<std::invoke_result_t<Function, Args...>>) return {};
}

companion::Swap::Target Current(HDC dc) noexcept {
  static const auto context = Resolve<decltype(&wglGetCurrentContext)>("wglGetCurrentContext");
  static const auto current = Resolve<decltype(&wglGetCurrentDC)>("wglGetCurrentDC");
  if (!dc || !context || !current || current() != dc || !frontend.load() || bridge::HostTerminating()) return {};
  return {dc, context(), WindowFromDC(dc), GetForegroundWindow(), epoch.load()};
}

template <typename Function>
BOOL SourceSwap(HDC dc, Function original) noexcept {
  const auto error = GetLastError();
  const auto target = Current(dc);
  BOOL result;
  bool outermost;
  {
    companion::Swap scope(target);
    outermost = scope.Outermost();
    SetLastError(error);
    result = original(dc);
  }
  // The renderer's outer swap has returned, outside the ReShade graphics
  // callback lock. Restore only the actual source's verified native mode.
  const auto last_error = GetLastError();
  auto requested = hot_fullscreen_window.load(std::memory_order_relaxed);
  if (outermost && result && requested && requested == target.window
      && hot_fullscreen_window.compare_exchange_strong(requested, nullptr)) {
    [[maybe_unused]] const auto adopted = wgl::AdoptExclusive(requested);
#if defined(NR_NEXUS_DEV_CONTROL)
    companion::message(companion::level::info, "NR-WGL-SWAP/1 hot-handoff outer=1 window=%p adopted=%u",
                       requested, unsigned(adopted));
#endif
  }
  SetLastError(last_error);
  return result;
}

BOOL WINAPI GameSwap(HDC dc) {
  return SourceSwap(dc, &SwapBuffers);
}

using NativeSwap = BOOL(WINAPI*)(HDC);
NativeSwap host_swap = nullptr;

BOOL WINAPI GameWglSwap(HDC dc) {
  return SourceSwap(dc, host_swap);
}

bool AttachSwap() noexcept {
  bool installed = false;
  host_swap = std::bit_cast<NativeSwap>(GetProcAddress(companion::host, "wglSwapBuffers"));
  for (const auto owner : companion::owners) {
    if (!owner) continue;
    installed |= companion::imports.Attach(owner, "GDI32.dll", "SwapBuffers", &SwapBuffers, &GameSwap);
    if (host_swap) {
      installed |= companion::imports.Attach(owner, "OPENGL32.dll", "wglSwapBuffers", host_swap, &GameWglSwap);
    }
  }
  return installed;
}

using ChooseArb = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*);

// Engines can destroy the bootstrap context before calling the address
// they obtained from it. WGL addresses can differ between pixel formats.
// Bind each returned entry permanently to its original driver function.
std::atomic<ChooseArb> arb_functions[8]{};

template <size_t Slot>
BOOL WINAPI ChooseArbProxy(HDC dc, const int* attributes, const FLOAT* floats, UINT maximum,
                           int* formats, UINT* count) {
  const auto native = arb_functions[Slot].load();
  const auto error = GetLastError();
  companion::ReadPolicy();
  if (wgl::PreferCopy() && wgl::ChooseCopy(attributes, floats, maximum, formats, count,
        [&](const int* preferred, int* selected, UINT* matches) {
          SetLastError(error);
          return native(dc, preferred, floats, 1, selected, matches);
        }, wgl::UnformattedWindow(dc))) {
    const auto selected_error = GetLastError();
    companion::message(companion::level::info, "NR-WGL-PFD/1 ARB selected=%d", *formats);
    SetLastError(selected_error);
    return TRUE;
  }
  SetLastError(error);
  return native(dc, attributes, floats, maximum, formats, count);
}

template <size_t Slot = 0>
ChooseArb BindChooseArb(ChooseArb native) noexcept {
  ChooseArb previous = nullptr;
  if (arb_functions[Slot].compare_exchange_strong(previous, native) || previous == native) {
    return &ChooseArbProxy<Slot>;
  }
  if constexpr (Slot + 1 < std::size(arb_functions)) return BindChooseArb<Slot + 1>(native);
  // Never reassign a live entry. Additional ICDs retain their native choice.
  return native;
}
}  // namespace

// The export list consists of real functions. ReShade takes each export
// RVA directly and cannot call a PE forwarder string.
#include "wgl_exports.inc"

extern "C" int WINAPI Proxy_wglChoosePixelFormat(HDC dc, const PIXELFORMATDESCRIPTOR* request) {
  static const auto choose = Resolve<decltype(&ChoosePixelFormat)>("wglChoosePixelFormat");
  const int native = Forward(choose, dc, request);
  if (!native) return native;
  const auto error = GetLastError();
  companion::ReadPolicy();
  int selected = native;
  if (wgl::PreferCopy()) {
    selected = wgl::PreferredPixelFormat(native, request, [dc](int index, PIXELFORMATDESCRIPTOR* pfd) {
      return DescribePixelFormat(dc, index, sizeof(*pfd), pfd);
    });
    companion::message(companion::level::info, "NR-WGL-PFD/1 GDI native=%d selected=%d", native, selected);
  }
  SetLastError(error);
  return selected;
}

extern "C" PROC WINAPI Proxy_wglGetProcAddress(LPCSTR name) {
  static const auto get = Resolve<decltype(&wglGetProcAddress)>("wglGetProcAddress");
  const auto function = name ? Forward(get, name) : nullptr;
  const auto address = reinterpret_cast<uintptr_t>(function);
  if (address > 3 && address != UINTPTR_MAX && !std::strcmp(name, "wglChoosePixelFormatARB")) {
    return std::bit_cast<PROC>(BindChooseArb(std::bit_cast<ChooseArb>(function)));
  }
  return function;
}

extern "C" BOOL WINAPI Proxy_wglSwapBuffers(HDC dc) {
  static const auto original = Resolve<NativeSwap>("wglSwapBuffers");
  const auto error = GetLastError();
  if (companion::Swap::Active() && companion::Swap::Consume(Current(dc)) &&
      Origin(companion::host, host_bytes.load(), _ReturnAddress())) {
    static const auto flush = Resolve<decltype(&glFlush)>("glFlush");
    if (flush) {
      flush();
      SetLastError(error);
      return TRUE;
    }
  }
  SetLastError(error);
  return Forward(original, dc);
}

extern "C" BOOL WINAPI NexusWglControlV1(HMODULE addon, HMODULE host, DWORD request) {
  if (!addon || !host || host != companion::host || !companion::Official(host) ||
      (request != companion::UNBIND && (request & ~(companion::ENABLED | companion::FORCED | companion::AUTO)))) return FALSE;
  if (request == companion::UNBIND) {
    if (!Origin(addon, frontend_bytes.load(), _ReturnAddress())) return FALSE;
    if (!frontend.compare_exchange_strong(addon, nullptr)) return FALSE;
    hot_fullscreen_window.store(nullptr, std::memory_order_relaxed);
    epoch.fetch_add(1);
    // A temporary context can drop every add-on before the matching CDS
    // restore. The display ledger is owned by this component, not the addon.
    return TRUE;
  }
  MODULEINFO source_image{}, host_image{};
  if (!K32GetModuleInformation(GetCurrentProcess(), addon, &source_image, sizeof(source_image)) ||
      !K32GetModuleInformation(GetCurrentProcess(), host, &host_image, sizeof(host_image)) ||
      !Origin(addon, source_image.SizeOfImage, _ReturnAddress())) return FALSE;
  HMODULE owner = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(addon), &owner) || owner != addon ||
      !GetProcAddress(addon, "AddonInit") || !GetProcAddress(addon, "AddonUninit")) return FALSE;
  HMODULE expected = nullptr;
  if (!frontend.compare_exchange_strong(expected, addon) && expected != addon) return FALSE;
  frontend_bytes.store(source_image.SizeOfImage);
  host_bytes.store(host_image.SizeOfImage);
  const bool enabled = (request & companion::ENABLED) != 0;
  companion::configured.store(true);
  companion::Configure(enabled, (request & companion::AUTO) ? 2u : (request & companion::FORCED) ? 1u : 0u);
  epoch.fetch_add(1);
  if (enabled && !wgl::dxvk_host.load() && !bridge::engine_display::direct && !scoped) {
    scoped = AttachSwap();
    companion::message(companion::level::info, "NR-WGL-SWAP/1 import=%u rejected=%s",
                       unsigned(scoped), companion::imports.Rejection());
  }
  return TRUE;
}

extern "C" BOOL WINAPI NexusWglExclusiveV1(HWND window) {
  if (wgl::ReadExclusive(window) || (bridge::engine_display::owner && bridge::engine_display::ledger.OwnsWindow(window))) {
    return TRUE;
  }
  const bool pending = window && scoped && wgl::ledger.HasNativeHandoff();
#if defined(NR_NEXUS_DEV_CONTROL)
  static std::atomic_int last{-1};
  const int state = pending ? 1 : scoped ? 0 : 2;
  if (last.exchange(state) != state) {
    companion::message(companion::level::info, "NR-WGL-SWAP/1 hot-handoff request pending=%u scoped=%u window=%p",
                       unsigned(pending), unsigned(scoped), window);
  }
#endif
  if (pending) hot_fullscreen_window.store(window, std::memory_order_relaxed);
  return FALSE;
}

extern "C" BOOL WINAPI NexusWglDelegateV1(const void* chain, HDC dc) {
  if (!companion::Swap::Active() || !wgl::bridge_enabled.load() ||
      !Origin(frontend.load(), frontend_bytes.load(), _ReturnAddress())) return FALSE;
  return companion::Swap::Prepare(chain, Current(dc)) ? TRUE : FALSE;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) companion::AttachDisplay();
  if (reason == DLL_PROCESS_DETACH && !reserved) companion::imports.Detach();
  return TRUE;
}
