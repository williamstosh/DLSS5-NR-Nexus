/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <reshade_api_device.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <type_traits>
#include <utility>
#include <vector>

#include <nexus_reshade_691/com_ptr.hpp>
#include <nexus_reshade_691/reshade_api_object_impl.hpp>
#include <nexus_reshade_691/d3d9/d3d9_swapchain.hpp>

#include "../official_dxgi/identity.hpp"

namespace renodx::addons::dlss5::bridge::official_dx9 {

using Chain = reshade::api::swapchain;

namespace detail {

using official_dxgi::detail::Copy;
using official_dxgi::detail::Image;
using Microsoft::WRL::ComPtr;
using Proxy = IDirect3DSwapChain9;
using Table = std::array<void*, 13>;  // IDirect3DSwapChain9Ex including IUnknown.
enum Slot : size_t { DISPLAY = 7, PARAMETERS = 9, DISPLAY_EX = 12 };
using Device = IDirect3DDevice9;
using DeviceTable = std::array<void*, 134>;  // ReShade derives from IDirect3DDevice9Ex, including on classic D3D9.
inline constexpr size_t DEVICE_DISPLAY = 8;
// ReShade 6.9.1 source/d3d9/d3d9_device.hpp, Direct3DDevice9.
inline constexpr GUID RESHADE_DEVICE{0xf1006e9a, 0x1c51, 0x4af4, {0xac, 0xef, 0x36, 0x05, 0xd2, 0xd4, 0xc8, 0xee}};

struct Request {
  HWND window = nullptr;
  uint64_t generation = 0;
  UINT width = 0, height = 0, refresh = 0;
};

inline std::atomic<HMODULE> host{nullptr};
inline std::atomic_uint64_t policy{0};
inline thread_local Request pending;
inline std::atomic_uint32_t records{0};

inline bool Reject(const char* reason, const char* face = "chain", size_t slot = 0) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  if (const auto module = host.load(); module && GetProcAddress(module, "ReShadeLogMessage")) {
    char message[176];
    std::snprintf(message, sizeof(message), "NR-BRIDGE D3D9 proxy unavailable reason=%s face=%s slot=%zu",
                  reason, face, slot);
    reshade::log::message(reshade::log::level::warning, message);
  }
#else
  (void)reason;
  (void)face;
  (void)slot;
#endif
  return false;
}

struct Binding {
  Binding() noexcept { ++records; }
  ~Binding() {
    if (apphelp) FreeLibrary(apphelp);
    --records;
  }
  Chain* chain = nullptr;
  Proxy* proxy = nullptr;
  void** base = nullptr;
  Table original{}, replacement{};
  Device* device = nullptr;
  HMODULE apphelp = nullptr;
  void** device_base = nullptr;
  DeviceTable device_original{}, device_replacement{};
  Request request;
  std::atomic_bool live{false};
  bool retired_slot_only = false;

  bool Attached() const noexcept {
    void** current = nullptr;
    if (!live.load() || !Copy(proxy, &current) || current != replacement.data() || !Copy(device, &current)) return false;
    if (!apphelp) return current == device_replacement.data();
    void* method = nullptr;
    return current == device_base && Copy(current + DEVICE_DISPLAY, &method)
        && method == device_replacement[DEVICE_DISPLAY];
  }

  bool Current() const noexcept { return request.generation == policy.load() && Attached(); }
};

inline std::shared_mutex registry;
inline std::vector<std::shared_ptr<Binding>> bindings;
inline HMODULE owner_lease = nullptr;
inline HMODULE host_lease = nullptr;

// Under registry. A retired record may still be needed for pass-through
// when another component retained our method before taking over the slot.
inline std::shared_ptr<Binding> SharedDeviceOwner(void** base, bool active_only = true) noexcept {
  for (const auto& entry : bindings) {
    if (entry->apphelp && entry->device_base == base && (!active_only || entry->live.load())) return entry;
  }
  return {};
}

// Called exclusively for the D3D9 init_swapchain event. Use the exact pinned
// public base classes to cross from the API view to the IUnknown view. No
// private members or guessed displacements. Erase the concrete (final) type
// before invoking COM so MSVC never needs to link a ReShade implementation.
__declspec(noinline) inline Proxy* Face(Chain* chain) noexcept {
  return static_cast<Proxy*>(static_cast<::Direct3DSwapChain9*>(chain));
}

inline bool Writable(IUnknown* proxy) noexcept {
  MEMORY_BASIC_INFORMATION page{};
  return proxy && !(reinterpret_cast<uintptr_t>(proxy) % alignof(void*))
      && VirtualQuery(proxy, &page, sizeof(page)) == sizeof(page) && page.State == MEM_COMMIT
      && page.Type == MEM_PRIVATE && page.Protect == PAGE_READWRITE;
}

inline bool SameObject(IUnknown* a, IUnknown* b) noexcept {
  ComPtr<IUnknown> first, second;
  return a && b && a->QueryInterface(IID_PPV_ARGS(&first)) == S_OK && first
      && b->QueryInterface(IID_PPV_ARGS(&second)) == S_OK && first.Get() == second.Get();
}

inline bool SystemAppHelp(const wchar_t* path) noexcept {
  wchar_t expected[MAX_PATH]{};
  const auto matches = [&](UINT length) {
    return length && length <= MAX_PATH - std::size(L"\\apphelp.dll") && !wcscat_s(expected, L"\\apphelp.dll")
        && CompareStringOrdinal(path, -1, expected, -1, TRUE) == CSTR_EQUAL;
  };
  return matches(GetSystemDirectoryW(expected, MAX_PATH)) || matches(GetSystemWow64DirectoryW(expected, MAX_PATH));
}

// Windows application compatibility can own QueryInterface, Release,
// CreateAdditionalSwapChain, Reset and ResetEx on the ReShade device.
// Retain that exact image and pass those slots through unchanged.
inline bool DeviceShim(size_t slot, void* method, HMODULE& apphelp) noexcept {
  if (slot != 0 && slot != 2 && slot != 13 && slot != 16 && slot != 132) return false;
  if (!apphelp) {
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, static_cast<LPCWSTR>(method), &owner)) return false;
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(owner, path, MAX_PATH);
    if (!length || length >= MAX_PATH || !SystemAppHelp(path)) {
      FreeLibrary(owner);
      return false;
    }
    apphelp = owner;
  }
  return Image(apphelp, method, PAGE_EXECUTE_READ);
}

template <typename T, typename Methods>
inline bool VerifyFace(HMODULE module, T* proxy, T* native, REFIID id, void*** base, Methods* original,
                       HMODULE* apphelp = nullptr) noexcept {
  constexpr auto name = sizeof(Methods) == sizeof(Table) ? "chain" : "device";
  if (!native || proxy == native || !Writable(proxy) || !Copy(proxy, base)) return Reject("instance", name);
  {
    std::shared_lock lock(registry);
    if (!Image(module, *base, PAGE_READONLY) || !Copy(*base, original)) return Reject("table", name);
    if constexpr (std::is_same_v<Methods, DeviceTable>) {
      if (const auto owner = SharedDeviceOwner(*base)) {
        if (*original != owner->device_replacement) return Reject("changed_shared_table", name);
        *original = owner->device_original;
      }
    }
  }
  for (size_t i = 0; i < original->size(); ++i) {
    if (!Image(module, (*original)[i], PAGE_EXECUTE_READ)
        && (!apphelp || !DeviceShim(i, (*original)[i], *apphelp))) {
      return Reject("method", name, i);
    }
  }
  // Do not ask for Ex here: the constructor has not completed its upgrade.
  ComPtr<IUnknown> self, raw;
  ComPtr<T> face;
  if (proxy->QueryInterface(id, reinterpret_cast<void**>(self.GetAddressOf())) != S_OK || self.Get() != proxy) {
    return Reject("host_identity", name);
  }
  if (proxy->QueryInterface(IID_PPV_ARGS(&face)) != S_OK || face.Get() != proxy) return Reject("interface", name);
  if (proxy->QueryInterface(official_dxgi::detail::UNWRAPPED, reinterpret_cast<void**>(raw.GetAddressOf())) != S_OK) {
    return Reject("unwrapped", name);
  }
  return SameObject(raw.Get(), native) || Reject("native_identity", name);
}

inline bool Verify(HMODULE module, Binding& entry, Proxy* native) noexcept {
  void** api = nullptr;
  if (!Copy(entry.chain, &api) || !Image(module, api, PAGE_READONLY)) return Reject("api_identity");
  entry.proxy = Face(entry.chain);
  if (!VerifyFace(module, entry.proxy, native, __uuidof(::Direct3DSwapChain9), &entry.base, &entry.original)) return false;
  // The proxy's implicit chain is not assigned until its constructor
  // returns. Only the native device can safely confirm chain zero here.
  ComPtr<Device> device, physical;
  ComPtr<Proxy> primary;
  if (entry.proxy->GetDevice(&device) != D3D_OK || native->GetDevice(&physical) != D3D_OK) return Reject("get_device");
  if (!VerifyFace(module, device.Get(), physical.Get(), RESHADE_DEVICE, &entry.device_base,
                  &entry.device_original, &entry.apphelp)) return false;
  if (physical->GetSwapChain(0, &primary) != D3D_OK) return Reject("get_primary");
  if (!SameObject(native, primary.Get())) return Reject("primary_identity");
  entry.device = device.Get();
  return true;
}

inline std::shared_ptr<Binding> Find(Proxy* face) noexcept {
  std::shared_lock lock(registry);
  for (const auto& entry : bindings) {
    if (entry->proxy == face) return entry;
  }
  return {};
}

// The host provides the exclusive back-buffer extent and refresh, but its
// event omits the distinct D3DDISPLAYMODEEX format and scan-line ordering.
// Keep the successful system display answers for those and for rotation.
template <typename T>
inline void Apply(T& mode, const Request& request) noexcept {
  mode.Width = request.width;
  mode.Height = request.height;
  if (request.refresh) mode.RefreshRate = request.refresh;
}

inline HRESULT STDMETHODCALLTYPE GetDisplayMode(Proxy* proxy, D3DDISPLAYMODE* mode) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return D3DERR_INVALIDCALL;
  using Original = HRESULT(STDMETHODCALLTYPE*)(Proxy*, D3DDISPLAYMODE*);
  const auto hr = std::bit_cast<Original>(entry->original[DISPLAY])(proxy, mode);
  if (hr == D3D_OK && mode && entry->Current()) Apply(*mode, entry->request);
  return hr;
}

// The 6.9.1 device can call the final swap-chain implementation directly.
// Its Ex path already goes through the chain's virtual GetDisplayModeEx.
inline HRESULT STDMETHODCALLTYPE DeviceDisplayMode(Device* device, UINT index, D3DDISPLAYMODE* mode) noexcept {
  std::shared_ptr<Binding> entry;
  {
    std::shared_lock lock(registry);
    const auto it = std::ranges::find(bindings, device, &Binding::device);
    if (it != bindings.end()) {
      entry = *it;
    } else {
      // Unregistered devices share the ReShade method table. Hold its
      // original target and module leases until the peer call completes.
      void** base = nullptr;
      if (!Copy(device, &base) || !(entry = SharedDeviceOwner(base, false))) return D3DERR_INVALIDCALL;
    }
  }
  using Original = HRESULT(STDMETHODCALLTYPE*)(Device*, UINT, D3DDISPLAYMODE*);
  const auto hr = std::bit_cast<Original>(entry->device_original[DEVICE_DISPLAY])(device, index, mode);
  if (device == entry->device && !index && hr == D3D_OK && mode && entry->Current()) Apply(*mode, entry->request);
  return hr;
}

inline HRESULT STDMETHODCALLTYPE GetDisplayModeEx(IDirect3DSwapChain9Ex* proxy, D3DDISPLAYMODEEX* mode,
                                                  D3DDISPLAYROTATION* rotation) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return D3DERR_INVALIDCALL;
  using Original = HRESULT(STDMETHODCALLTYPE*)(IDirect3DSwapChain9Ex*, D3DDISPLAYMODEEX*, D3DDISPLAYROTATION*);
  const auto hr = std::bit_cast<Original>(entry->original[DISPLAY_EX])(proxy, mode, rotation);
  if (hr == D3D_OK && mode && entry->Current()) Apply(*mode, entry->request);
  return hr;
}

inline HRESULT STDMETHODCALLTYPE GetPresentParameters(Proxy* proxy, D3DPRESENT_PARAMETERS* pp) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return D3DERR_INVALIDCALL;
  using Original = HRESULT(STDMETHODCALLTYPE*)(Proxy*, D3DPRESENT_PARAMETERS*);
  const auto hr = std::bit_cast<Original>(entry->original[PARAMETERS])(proxy, pp);
  if (hr == D3D_OK && pp && pp->Windowed && entry->Current()) {
    pp->Windowed = FALSE;
    pp->FullScreen_RefreshRateInHz = entry->request.refresh;
  }
  return hr;
}

inline Table Intercept(Table methods) noexcept {
  methods[DISPLAY] = std::bit_cast<void*>(&GetDisplayMode);
  methods[DISPLAY_EX] = std::bit_cast<void*>(&GetDisplayModeEx);
  methods[PARAMETERS] = std::bit_cast<void*>(&GetPresentParameters);
  return methods;
}

inline DeviceTable Intercept(DeviceTable methods) noexcept {
  methods[DEVICE_DISPLAY] = std::bit_cast<void*>(&DeviceDisplayMode);
  return methods;
}

inline bool Exchange(IUnknown* proxy, void** before, void** after) noexcept {
  return Writable(proxy) &&
      InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(proxy), after, before) == before;
}

// The Windows D3D9 compatibility handlers depend on the original device
// vptr. Keep it and all shim slots intact. Only the ReShade-owned query
// slot may change, once for the first owner and back for the last one.
inline bool ExchangeDisplaySlot(HMODULE module, void** base, void* before, void* after) noexcept {
  auto** slot = base + DEVICE_DISPLAY;
  void* observed = nullptr;
  if (reinterpret_cast<uintptr_t>(slot) % alignof(void*) || !Image(module, slot, PAGE_READONLY)
      || !Copy(slot, &observed) || observed != before) return false;
  DWORD old = 0;
  if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
  const bool changed = old == PAGE_READONLY && InterlockedCompareExchangePointer(slot, after, before) == before;
  DWORD ignored = 0;
  if (VirtualProtect(slot, sizeof(void*), old, &ignored)) return changed;
  if (changed) InterlockedCompareExchangePointer(slot, before, after);
  VirtualProtect(slot, sizeof(void*), old, &ignored);
  return false;
}

template <typename Methods>
inline bool Restore(IUnknown* proxy, void** base, const Methods& original, Methods& replacement) noexcept {
  void** observed = nullptr;
  return replacement == Intercept(original) && Copy(proxy, &observed)
      && (observed == base || Exchange(proxy, replacement.data(), base));
}

inline bool RestoreDevice(Binding& entry) noexcept {
  if (!entry.apphelp) return Restore(entry.device, entry.device_base, entry.device_original, entry.device_replacement);
  if (SharedDeviceOwner(entry.device_base)) return true;
  void* observed = nullptr;
  if (!Copy(entry.device_base + DEVICE_DISPLAY, &observed)) return false;
  const auto original = entry.device_original[DEVICE_DISPLAY];
  return observed == original ||
      ExchangeDisplaySlot(host_lease, entry.device_base, entry.device_replacement[DEVICE_DISPLAY], original);
}

inline bool Attach(HMODULE module, const std::shared_ptr<Binding>& entry) {
  entry->replacement = detail::Intercept(entry->original);
  entry->device_replacement = detail::Intercept(entry->device_original);
  std::unique_lock lock(detail::registry);
  if (module != detail::host.load() || entry->request.generation != detail::policy.load()) return false;
  for (const auto& other : detail::bindings) {
    if (other->chain == entry->chain || other->proxy == entry->proxy || other->device == entry->device) {
      return detail::Reject("duplicate");
    }
  }
  constexpr auto from = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS;
  if (!detail::owner_lease && !GetModuleHandleExW(from, reinterpret_cast<LPCWSTR>(&Attach), &detail::owner_lease)) return detail::Reject("owner");
  if (!detail::host_lease && !GetModuleHandleExW(from, reinterpret_cast<LPCWSTR>(module), &detail::host_lease)) return detail::Reject("host");
  detail::Table current{};
  detail::DeviceTable device_current{};
  const auto owner = detail::SharedDeviceOwner(entry->device_base);
  void** observed = nullptr;
  if ((owner && (!entry->apphelp || owner->device_original != entry->device_original))
      || !detail::Copy(entry->device, &observed) || observed != entry->device_base
      || module != detail::host_lease || !detail::Copy(entry->base, &current) || current != entry->original
      || !detail::Copy(entry->device_base, &device_current) || device_current != (owner ? entry->device_replacement : entry->device_original)) {
    return detail::Reject("table_changed");
  }
  detail::bindings.push_back(entry);
  if (!detail::Exchange(entry->proxy, entry->base, entry->replacement.data())) {
    detail::bindings.pop_back();
    return detail::Reject("attach");
  }
  const bool device = entry->apphelp
      ? (owner || detail::ExchangeDisplaySlot(module, entry->device_base, entry->device_original[DEVICE_DISPLAY],
                                             entry->device_replacement[DEVICE_DISPLAY]))
      : detail::Exchange(entry->device, entry->device_base, entry->device_replacement.data());
  if (!device) {
    if (detail::Restore(entry->proxy, entry->base, entry->original, entry->replacement)) detail::bindings.pop_back();
    return detail::Reject("attach", "device");
  }
  entry->live = true;
  return true;
}

inline std::shared_ptr<Binding> AttachedEntry(Chain* chain) noexcept {
  std::shared_lock lock(registry);
  for (const auto& entry : bindings) {
    if (entry->chain == chain && entry->Attached()) return entry;
  }
  return {};
}

}  // namespace detail

inline bool Initialize(HMODULE module) noexcept {
  if (!official_dxgi::detail::Supported(module)) return false;
  std::unique_lock lock(detail::registry);
  if (detail::host_lease && detail::host_lease != module) return false;
  detail::host = module;
  return true;
}

inline void Mode(bool force) noexcept {
  auto value = detail::policy.load();
  while (static_cast<bool>(value & 1) != force && !detail::policy.compare_exchange_weak(value, value + 1)) {}
}

// ReShade emits create_swapchain before destroy_swapchain on Reset/ResetEx.
// Keep this request through retirement, consume it once in init_swapchain,
// and always replace a failed attempt on the next create callback.
inline void Create(const reshade::api::swapchain_desc& original, void* window, bool converted) noexcept {
  if (detail::pending.generation) detail::Reject("replaced_request");
  detail::pending = {};
  const auto generation = detail::policy.load();
  const double hz = original.fullscreen_refresh_rate;
  if (!detail::host.load() || !converted || !original.fullscreen_state) return;
  if (!(generation & 1) || !window || !(hz >= 0 && hz <= UINT_MAX) || std::trunc(hz) != hz) {
    detail::Reject("request");
    return;
  }
  detail::pending = {static_cast<HWND>(window), generation, original.back_buffer.texture.width,
                     original.back_buffer.texture.height, static_cast<UINT>(hz)};
}

inline bool Init(Chain* chain) noexcept {
  auto request = std::exchange(detail::pending, {});
  const auto module = detail::host.load();
  if (!module || !chain || !request.generation) return false;
  if (request.generation != detail::policy.load() || request.window != chain->get_hwnd()) return detail::Reject("target");
  auto* native = reinterpret_cast<detail::Proxy*>(static_cast<uintptr_t>(chain->get_native()));
  D3DPRESENT_PARAMETERS pp{};
  if (!native || native->GetPresentParameters(&pp) != D3D_OK || !pp.Windowed || pp.hDeviceWindow != request.window
      || !pp.BackBufferWidth || !pp.BackBufferHeight || (request.width && request.width != pp.BackBufferWidth)
      || (request.height && request.height != pp.BackBufferHeight)) return detail::Reject("parameters");
  request.width = pp.BackBufferWidth;
  request.height = pp.BackBufferHeight;
  try {
    auto entry = std::make_shared<detail::Binding>();
    entry->chain = chain;
    entry->request = request;
    if (!detail::Verify(module, *entry, native)) return false;
    return detail::Attach(module, entry);
  } catch (...) {
    return detail::Reject("exception");
  }
}

inline bool Attached(Chain* chain) noexcept { return detail::AttachedEntry(chain) != nullptr; }

inline std::optional<bool> VirtualExclusive(Chain* chain) noexcept {
  const auto entry = detail::AttachedEntry(chain);
  if (!entry) return std::nullopt;
  return entry->Current();
}

inline void Release(Chain* chain) noexcept {
  if (!chain || !detail::host.load()) return;
  std::unique_lock lock(detail::registry);
  const auto it = std::ranges::find(detail::bindings, chain, &detail::Binding::chain);
  if (it == detail::bindings.end() || !(*it)->live.exchange(false)) return;
  const auto& entry = *it;
  // Always retire both faces. Never overwrite a third party's current table
  // or unload a pass-through it may still reference.
  const bool device = detail::RestoreDevice(*entry);
  const bool swapchain = detail::Restore(entry->proxy, entry->base, entry->original, entry->replacement);
  entry->retired_slot_only = entry->apphelp && !device && swapchain;
  if (device && swapchain) detail::bindings.erase(it);
}

inline void Shutdown() noexcept {
  Mode(false);
  detail::pending = {};
  HMODULE self = nullptr, host = nullptr;
  {
    std::unique_lock lock(detail::registry);
    detail::host = nullptr;
    // A later owner may have returned the shared slot since Release.
    // Only inspect the retained image, never a retired device or chain.
    for (auto it = detail::bindings.begin(); it != detail::bindings.end();) {
      if ((*it)->retired_slot_only && detail::RestoreDevice(**it)) it = detail::bindings.erase(it);
      else ++it;
    }
    // The bridge retires all live chains before this call. Do not follow
    // stale pointers on early unload or unload code under an active query.
    for (auto& entry : detail::bindings) entry->live = false;
    if (detail::records.load()) return;
    self = std::exchange(detail::owner_lease, nullptr);
    host = std::exchange(detail::host_lease, nullptr);
  }
  if (host) FreeLibrary(host);
  if (self) FreeLibrary(self);
}

}  // namespace renodx::addons::dlss5::bridge::official_dx9
