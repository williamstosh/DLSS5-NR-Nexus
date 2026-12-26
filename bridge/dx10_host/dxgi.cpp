/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <dxgi.h>

#include <bit>
#include <utility>

namespace {

// The application-local dxgi.dll is ReShade itself. Always use absolute
// system paths, including under WOW64, to avoid routing back to that module.
HMODULE LoadSystem(const wchar_t* filename) noexcept {
  wchar_t path[MAX_PATH];
  const auto length = GetSystemDirectoryW(path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH || wcscat_s(path, filename) != 0) return nullptr;
  return LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

HMODULE SystemDxgi() noexcept {
  static const HMODULE dxgi = LoadSystem(L"\\dxgi.dll");
  return dxgi;
}

template <class Entry>
Entry Lookup(const char* name) noexcept {
  const auto dxgi = SystemDxgi();
  return dxgi ? std::bit_cast<Entry>(GetProcAddress(dxgi, name)) : nullptr;
}

// ReShade 6.9.1 forwards both runtimes' D3D10CompileShader to the first
// registered implementation. On Windows, 10.1 delegates compilation to 10.0.
// Prime that target in the application's first factory call, outside module
// initialization and before the application loads 10.1.
bool PrimeCompiler() noexcept {
  static const HMODULE runtime = LoadSystem(L"\\d3d10.dll");
  return runtime != nullptr;
}

template <class Entry, class... Args>
HRESULT Factory(const char* name, Args&&... args) noexcept {
  const auto create = Lookup<Entry>(name);
  if (!create) return DXGI_ERROR_UNSUPPORTED;
  if (!PrimeCompiler()) return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
  return create(std::forward<Args>(args)...);
}

}  // namespace

extern "C" HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** factory) {
  return Factory<decltype(&CreateDXGIFactory)>("CreateDXGIFactory", riid, factory);
}

extern "C" HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** factory) {
  return Factory<decltype(&CreateDXGIFactory1)>("CreateDXGIFactory1", riid, factory);
}

extern "C" HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID riid, void** factory) {
  return Factory<decltype(&CreateDXGIFactory2)>("CreateDXGIFactory2", flags, riid, factory);
}

// ReShade obtains its other DXGI entry points from this same module. Resolve
// each against the real system DLL; these calls must not create a device.
#define NR_DXGI_FORWARD(name, params, args)                    \
  extern "C" HRESULT WINAPI name params {                     \
    const auto proc = Lookup<decltype(&name)>(#name);         \
    return proc ? proc args : E_NOTIMPL;                      \
  }

NR_DXGI_FORWARD(DXGIGetDebugInterface1, (UINT flags, REFIID riid, void** result), (flags, riid, result))
NR_DXGI_FORWARD(DXGIDeclareAdapterRemovalSupport, (), ())
NR_DXGI_FORWARD(DXGIDisableVBlankVirtualization, (), ())
NR_DXGI_FORWARD(DXGIDumpJournal, (void* callback), (callback))
NR_DXGI_FORWARD(DXGIReportAdapterConfiguration, (void* info), (info))
NR_DXGI_FORWARD(DXGID3D10CreateDevice,
                (HMODULE module, IDXGIFactory* factory, IDXGIAdapter* adapter, UINT flags,
                 const void* levels, UINT count, void** device),
                (module, factory, adapter, flags, levels, count, device))
NR_DXGI_FORWARD(DXGID3D10CreateLayeredDevice,
                (IDXGIAdapter* adapter, UINT flags, void* object, REFIID riid, void** device),
                (adapter, flags, object, riid, device))
NR_DXGI_FORWARD(DXGID3D10GetLayeredDeviceSize, (const void* layers, UINT count), (layers, count))
NR_DXGI_FORWARD(DXGID3D10RegisterLayers, (const void* layers, UINT count), (layers, count))
#undef NR_DXGI_FORWARD

extern "C" BOOL WINAPI CompatValue(LPCSTR name, UINT64* value) {
  const auto proc = Lookup<decltype(&CompatValue)>("CompatValue");
  return proc && proc(name, value);
}

extern "C" BOOL WINAPI CompatString(LPCSTR name, ULONG* size, LPSTR value, bool flag) {
  const auto proc = Lookup<decltype(&CompatString)>("CompatString");
  return proc && proc(name, size, value, flag);
}

extern "C" void WINAPI DXGID3D10ETWRundown() {
  const auto proc = Lookup<decltype(&DXGID3D10ETWRundown)>("DXGID3D10ETWRundown");
  if (proc) proc();
}
