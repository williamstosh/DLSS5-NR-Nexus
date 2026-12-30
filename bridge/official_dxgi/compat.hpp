/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../color.hpp"
#include "../source_presentation.hpp"
#include "identity.hpp"

namespace renodx::addons::dlss5::bridge::official_dxgi {

using Chain = reshade::api::swapchain;
using Type = reshade::api::device_api;

namespace detail {

// Entries are installed only on the verified ReShade face. Neither DXGI's
// native table nor the host's shared vtable is ever written.
enum Slot : size_t {
  PRESENT = 8, SET = 10, GET = 11, DESC = 12, RESIZE = 13, TARGET = 14,
  FULLSCREEN_DESC = 19, PRESENT1 = 22, COLOR_SPACE = 38, RESIZE1 = 39, METADATA = 40
};

struct ModeState {
  enum class Description { HOST, CREATION, SAVED };
  uint64_t generation = 0;
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC desc{};
  Description description = Description::HOST;
  // ReShade caches Windowed=false when an add-on consumes a real Set.
  // Ignore only our own cached answer after a switch back to Follow.
  bool override_set = false;
};

inline std::atomic_uint64_t policy{0};
inline std::atomic<HMODULE> host{nullptr};
inline std::shared_mutex registry;
inline std::atomic_uint32_t records{0};

struct Binding {
  Binding() noexcept { ++records; }
  ~Binding() { --records; }
  Chain* chain = nullptr;
  HWND window = nullptr;
  Identity identity;
  Table table{};
  std::atomic_bool live{false};
  std::atomic_uint64_t requests{0};
  std::shared_mutex mutex;
  ModeState mode;

  bool Attached() const noexcept {
    void** current = nullptr;
    return live.load() && Copy(identity.proxy, &current) && current == table.data();
  }

  ModeState Snapshot() noexcept {
    std::shared_lock lock(mutex);
    // A later overlay may still forward our slots through its own table.
    // Its queries must see the host's answer, including any cached Set.
    if (!Attached()) return {};
    auto snapshot = mode;
    if (snapshot.generation != policy.load()) {
      snapshot.generation = 0;
    }
    return snapshot;
  }

  void Commit(uint64_t generation, uint64_t serial, DXGI_SWAP_CHAIN_FULLSCREEN_DESC desc) noexcept {
    std::unique_lock lock(mutex);
    if (!live.load() || requests.load() != serial || !(generation & 1) || generation != policy.load()) return;
    if (mode.generation != generation) {
      mode.generation = generation;
      mode.description = ModeState::Description::HOST;
      mode.desc = desc;
      mode.desc.Windowed = FALSE;
    }
  }
};

inline std::vector<std::shared_ptr<Binding>> bindings;
inline HMODULE owner_lease = nullptr;
inline HMODULE host_lease = nullptr;
inline bool retained = false;

template <typename T>
inline std::shared_ptr<Binding> Find(T* key) noexcept {
  std::shared_lock lock(registry);
  for (const auto& entry : bindings) {
    if constexpr (std::is_same_v<T, Proxy>) {
      if (entry->identity.proxy == key) return entry;
    } else if (entry->chain == key && entry->live.load()) {
      return entry;
    }
  }
  return {};
}

struct Creation {
  Type api{};
  HWND window = nullptr;
  uint64_t generation = 0;
  uint32_t width = 0, height = 0;
  float refresh = 0;
};
inline thread_local Creation creation;

// Callback markers are scoped to the actual proxy call. The same event is
// also broadcast during construction, including after failed ResizeBuffers.
enum class Call { SET, PRESENT, REINITIALIZE };
struct Invocation {
  static inline thread_local Invocation* current = nullptr;
  Invocation* const parent = current;
  Binding* const entry;
  const Call kind;
  const uint64_t generation = policy.load();
  const uint64_t serial;
  bool selected = false;

  Invocation(Binding* binding, Call operation) noexcept
      : entry(binding), kind(operation),
        serial(operation == Call::PRESENT ? entry->requests.load() : ++entry->requests) {
    current = this;
  }
  ~Invocation() { current = parent; }

  bool Current() const noexcept {
    return generation == policy.load() && serial == entry->requests.load() && entry->Attached();
  }
};

inline ComPtr<Proxy> Native(Proxy* proxy) noexcept {
  ComPtr<Proxy> original;
  if (proxy->QueryInterface(UNWRAPPED, reinterpret_cast<void**>(original.GetAddressOf())) != S_OK) return {};
  return original;
}

template <typename Function>
inline Function Original(const Binding& entry, Slot slot) noexcept {
  return std::bit_cast<Function>(entry.identity.methods[slot]);
}

inline HRESULT STDMETHODCALLTYPE GetState(Proxy* proxy, BOOL* fullscreen, IDXGIOutput** target) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  const auto mode = entry->Snapshot();
  if (mode.generation) {
    if (target) {
      *target = nullptr;
      // A successful full-screen query owes the caller one output reference,
      // even when no BOOL was requested. Do not mask a disappearing output.
      ComPtr<IDXGIOutput> output;
      const HRESULT hr = proxy->GetContainingOutput(output.GetAddressOf());
      if (FAILED(hr)) return hr;
      if (!output) return DXGI_ERROR_NOT_FOUND;
      *target = output.Detach();
    }
    if (fullscreen) {
      *fullscreen = TRUE;
    }
    return S_OK;
  }
  if (entry->live && mode.override_set) {
    const auto native = Native(proxy);
    if (native) return native->GetFullscreenState(fullscreen, target);
  }
  return Original<decltype(&GetState)>(*entry, GET)(proxy, fullscreen, target);
}

inline HRESULT STDMETHODCALLTYPE GetDescription(Proxy* proxy, DXGI_SWAP_CHAIN_DESC* desc) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  const HRESULT hr = Original<decltype(&GetDescription)>(*entry, DESC)(proxy, desc);
  if (hr != S_OK || !desc || !entry->live) return hr;
  const auto mode = entry->Snapshot();
  if (mode.generation) {
    desc->Windowed = FALSE;
    if (mode.description == ModeState::Description::SAVED) {
      desc->BufferDesc.RefreshRate = mode.desc.RefreshRate;
      desc->BufferDesc.ScanlineOrdering = mode.desc.ScanlineOrdering;
      desc->BufferDesc.Scaling = mode.desc.Scaling;
    }
  } else if (mode.override_set) {
    const auto native = Native(proxy);
    BOOL exclusive = FALSE;
    if (native && native->GetFullscreenState(&exclusive, nullptr) == S_OK) {
      desc->Windowed = !exclusive;
    }
  }
  return hr;
}

inline HRESULT STDMETHODCALLTYPE GetMode(Proxy* proxy, DXGI_SWAP_CHAIN_FULLSCREEN_DESC* desc) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  const HRESULT hr = Original<decltype(&GetMode)>(*entry, FULLSCREEN_DESC)(proxy, desc);
  if (hr == S_OK && desc) {
    const auto mode = entry->Snapshot();
    if (mode.generation) {
      *desc = mode.desc;
      // The public event has only a float. Once construction has returned,
      // the host's GetDesc preserves the application's exact refresh ratio.
      DXGI_SWAP_CHAIN_DESC request{};
      if (mode.description != ModeState::Description::SAVED
          && Original<decltype(&GetDescription)>(*entry, DESC)(proxy, &request) == S_OK) {
        desc->RefreshRate = request.BufferDesc.RefreshRate;
        desc->ScanlineOrdering = request.BufferDesc.ScanlineOrdering;
        desc->Scaling = request.BufferDesc.Scaling;
      }
    }
  }
  return hr;
}

inline HRESULT STDMETHODCALLTYPE ResizeTarget(Proxy* proxy, const DXGI_MODE_DESC* target) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  {
    std::unique_lock lock(entry->mutex);
    auto& mode = entry->mode;
    if (mode.generation && mode.generation == policy.load() && entry->Attached()) {
      if (!target) return DXGI_ERROR_INVALID_CALL;
      mode.desc = {target->RefreshRate, target->ScanlineOrdering, target->Scaling, FALSE};
      mode.description = ModeState::Description::SAVED;
      ++entry->requests;
      return S_OK;
    }
  }
  return Original<decltype(&ResizeTarget)>(*entry, TARGET)(proxy, target);
}

inline HRESULT STDMETHODCALLTYPE SetState(Proxy* proxy, BOOL fullscreen, IDXGIOutput* output) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  Invocation scope(entry.get(), Call::SET);
  const HRESULT hr = Original<decltype(&SetState)>(*entry, SET)(proxy, fullscreen, output);
  if (!entry->live || scope.serial != entry->requests.load()) return hr;
  {
    std::unique_lock lock(entry->mutex);
    if (scope.serial != entry->requests.load()) return hr;
    entry->mode.override_set = scope.selected && hr == S_OK;
    if (hr == S_OK && !scope.selected) {
      entry->mode = {};
    }
  }
  if (!scope.selected || hr != S_OK || !scope.Current()) return hr;
  const auto native = Native(proxy);
  BOOL exclusive = TRUE;
  const HRESULT actual = native ? native->GetFullscreenState(&exclusive, nullptr) : E_NOINTERFACE;
  if (actual != S_OK || exclusive) {
    std::unique_lock lock(entry->mutex);
    if (scope.serial == entry->requests.load()) {
      entry->mode.generation = 0;
    }
    return actual == S_OK ? DXGI_ERROR_NOT_CURRENTLY_AVAILABLE : actual;
  }
  DXGI_SWAP_CHAIN_DESC desc{};
  if (native->GetDesc(&desc) == S_OK) {
    const auto& buffer = desc.BufferDesc;
    entry->Commit(scope.generation, scope.serial, {buffer.RefreshRate, buffer.ScanlineOrdering, buffer.Scaling, FALSE});
  }
  return hr;
}

template <Slot slot, class... Args>
inline HRESULT STDMETHODCALLTYPE Present(Proxy* proxy, UINT sync, UINT flags, Args... args) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  Invocation scope(entry.get(), Call::PRESENT);
  const auto call = Original<decltype(&Present<slot, Args...>)>(*entry, slot);
  const HRESULT hr = call(proxy, sync, flags, args...);
  if (!scope.selected || hr != S_OK || (flags & (DXGI_PRESENT_TEST | DXGI_PRESENT_DO_NOT_WAIT))
      || scope.parent || !scope.Current() || entry->Snapshot().generation) return hr;
  // Only a completed outer Present can leave a real exclusive blt chain.
  // Flip chains need application-owned ResizeBuffers and view retirement.
  const auto native = Native(proxy);
  DXGI_SWAP_CHAIN_DESC desc{};
  const auto window = entry->window;
  BOOL exclusive = FALSE;
  if (!native || native->GetDesc(&desc) != S_OK || desc.OutputWindow != window
      || (desc.SwapEffect != DXGI_SWAP_EFFECT_DISCARD && desc.SwapEffect != DXGI_SWAP_EFFECT_SEQUENTIAL)
      || native->GetFullscreenState(&exclusive, nullptr) != S_OK || !exclusive
      || !window || GetAncestor(window, GA_ROOTOWNER) != window || GetForegroundWindow() != window
      || GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId()
      || !IsWindowVisible(window) || IsIconic(window) || !scope.Current()) return hr;
  if (native->SetFullscreenState(FALSE, nullptr) == S_OK && scope.Current()
      && native->GetFullscreenState(&exclusive, nullptr) == S_OK && !exclusive) {
    const auto& buffer = desc.BufferDesc;
    entry->Commit(scope.generation, scope.serial, {buffer.RefreshRate, buffer.ScanlineOrdering, buffer.Scaling, FALSE});
  }
  return hr;
}

// The official proxy emits destroy/init(resize=true) for a color space
// change as well as ResizeBuffers, even if the underlying call fails.
template <Slot slot, class... Args>
inline HRESULT STDMETHODCALLTYPE Reinitialize(Proxy* proxy, Args... args) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  Invocation scope(entry.get(), Call::REINITIALIZE);
  if constexpr (slot == RESIZE || slot == RESIZE1) {
    // ReShade publishes the exact creation ratio only after init_swapchain.
    // A plain ResizeBuffers can drop that override and expose the physical
    // windowed 0/1. Preserve only an explicitly requested, verified ratio.
    if (const auto mode = entry->Snapshot(); mode.generation && mode.description == ModeState::Description::CREATION) {
      DXGI_SWAP_CHAIN_DESC desc{};
      const auto& buffer = desc.BufferDesc;
      if (Original<decltype(&GetDescription)>(*entry, DESC)(proxy, &desc) == S_OK
          && buffer.RefreshRate.Numerator && buffer.RefreshRate.Denominator) {
        std::unique_lock lock(entry->mutex);
        if (scope.Current() && entry->mode.generation == mode.generation) {
          entry->mode.desc = {buffer.RefreshRate, buffer.ScanlineOrdering, buffer.Scaling, FALSE};
          entry->mode.description = ModeState::Description::SAVED;
        }
      }
    }
  }
  const auto call = Original<decltype(&Reinitialize<slot, Args...>)>(*entry, slot);
  return call(proxy, args...);
}

inline HRESULT STDMETHODCALLTYPE Metadata(Proxy* proxy, DXGI_HDR_METADATA_TYPE type, UINT size, void* data) noexcept {
  const auto entry = Find(proxy);
  if (!entry) return DXGI_ERROR_INVALID_CALL;
  const auto hr = Original<decltype(&Metadata)>(*entry, METADATA)(proxy, type, size, data);
  if (hr != S_OK || !entry->Attached()) return hr;
  UINT role = 0, bytes = sizeof(role);
  if (proxy->GetPrivateData(HDR_ROLE, &bytes, &role) != S_OK || bytes != sizeof(role) || role != HDR_SOURCE) return hr;
  HdrMetadata snapshot{};
  if (type == DXGI_HDR_METADATA_TYPE_NONE && size == 0) {
    snapshot.kind = HdrMetadataKind::CLEAR;
  } else if (type == DXGI_HDR_METADATA_TYPE_HDR10 && size == sizeof(snapshot.value) && Copy(data, &snapshot.value)) {
    snapshot.kind = HdrMetadataKind::HDR10;
  }
  if (entry->Attached() && FAILED(proxy->SetPrivateData(HDR_SNAPSHOT, sizeof(snapshot), &snapshot))) {
    proxy->SetPrivateData(HDR_SNAPSHOT, 0, nullptr);
  }
  return hr;
}

inline Table Intercept(const Table& original) noexcept {
  auto methods = original;
  methods[PRESENT] = std::bit_cast<void*>(&Present<PRESENT>);
  methods[SET] = std::bit_cast<void*>(&SetState);
  methods[GET] = std::bit_cast<void*>(&GetState);
  methods[DESC] = std::bit_cast<void*>(&GetDescription);
  methods[RESIZE] = std::bit_cast<void*>(&Reinitialize<RESIZE, UINT, UINT, UINT, DXGI_FORMAT, UINT>);
  methods[TARGET] = std::bit_cast<void*>(&ResizeTarget);
  methods[FULLSCREEN_DESC] = std::bit_cast<void*>(&GetMode);
  methods[PRESENT1] = std::bit_cast<void*>(&Present<PRESENT1, const DXGI_PRESENT_PARAMETERS*>);
  methods[COLOR_SPACE] = std::bit_cast<void*>(&Reinitialize<COLOR_SPACE, DXGI_COLOR_SPACE_TYPE>);
  methods[RESIZE1] = std::bit_cast<void*>(&Reinitialize<RESIZE1, UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                                       const UINT*, IUnknown* const*>);
  methods[METADATA] = std::bit_cast<void*>(&Metadata);
  return methods;
}

// No global vtable writes. Compare the instance's public interface pointer
// and preserve any third-party replacement installed after us.
inline bool Exchange(Proxy* proxy, void** expected, void** replacement) noexcept {
  return Instance(proxy)
      && InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(proxy), replacement, expected) == expected;
}

inline void Retire(Chain* chain) noexcept {
  std::unique_lock lock(registry);
  const auto it = std::ranges::find(bindings, chain, &Binding::chain);
  if (it == bindings.end() || !(*it)->live.load()) return;
  const auto& entry = *it;
  entry->live = false;
  const auto& saved = entry->identity;
  void** observed = nullptr;
  if (entry->table != Intercept(saved.methods) || !Copy(saved.proxy, &observed)
      || (observed != saved.base && (observed != entry->table.data()
          || !Exchange(saved.proxy, entry->table.data(), saved.base)))) {
    // A foreign chain may still call our functions. Keep its immutable
    // originals and both module references, but decline all policy work.
    retained = true;
    return;
  }
  bindings.erase(it);
}

inline bool Attach(HMODULE module, Chain* chain, Proxy* native, HWND window, const Creation& request, bool resize) noexcept {
  // EOS reads the method addresses from its throwaway chain and uses them
  // after releasing the last device. The add-on can already be unloaded then.
  // Leave that probe on the host table. Real hidden outputs still need the
  // fullscreen and metadata methods before their first Present.
  wchar_t window_class[64]{};
  if (!resize && GetClassNameW(window, window_class, static_cast<int>(std::size(window_class)))
      && std::wstring_view(window_class) == L"EOSOVHDummyWindowClass") return false;

  const auto* scope = Invocation::current;
  if (resize && (!scope || scope->kind != Call::REINITIALIZE || scope->entry->chain != chain
                 || scope->entry->window != window || scope->entry->live.load())) return false;
  Identity identity{};
  if (!module || !chain || !native || !window
      || !Verify(module, native, &identity, resize ? &scope->entry->identity : nullptr)) return false;
  try {
    auto entry = std::make_shared<Binding>();
    entry->identity = identity;
    entry->chain = chain;
    entry->window = window;
    entry->table = Intercept(identity.methods);
    if (resize) {
      std::shared_lock lock(scope->entry->mutex);
      entry->mode = scope->entry->mode;
    } else if (request.generation && request.window == window && request.generation == policy.load()) {
      DXGI_SWAP_CHAIN_DESC actual{};
      BOOL exclusive = TRUE;
      if (native->GetDesc(&actual) == S_OK && actual.OutputWindow == window && actual.Windowed
          && (!request.width || request.width == actual.BufferDesc.Width)
          && (!request.height || request.height == actual.BufferDesc.Height)
          && native->GetFullscreenState(&exclusive, nullptr) == S_OK && !exclusive) {
        entry->mode.generation = request.generation;
        entry->mode.desc = {actual.BufferDesc.RefreshRate, actual.BufferDesc.ScanlineOrdering, actual.BufferDesc.Scaling, FALSE};
        if (request.refresh > 0 && request.refresh < 10000) {
          entry->mode.description = ModeState::Description::CREATION;
          entry->mode.desc.RefreshRate = {static_cast<UINT>(std::lround(request.refresh * 1000.f)), 1000};
        }
      }
    }
    std::unique_lock lock(registry);
    if (module != host.load()) return false;
    for (const auto& other : bindings) {
      if (other->identity.proxy == identity.proxy || other->chain == chain) return false;
    }
    constexpr auto from = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS;
    if (!owner_lease && !GetModuleHandleExW(from, reinterpret_cast<LPCWSTR>(&Metadata), &owner_lease)) return false;
    if (!host_lease && !GetModuleHandleExW(from, reinterpret_cast<LPCWSTR>(module), &host_lease)) return false;
    Table current{};
    if (host_lease != module || !Copy(identity.base, &current) || current != identity.methods) return false;
    bindings.push_back(entry);
    entry->live = true;
    if (!Exchange(identity.proxy, identity.base, entry->table.data())) {
      bindings.pop_back();
      return false;
    }
    return true;
  } catch (...) {
    return false;
  }
}

}  // namespace detail

inline bool Initialize(HMODULE module) noexcept {
  if (!detail::Supported(module)) return false;
  std::unique_lock lock(detail::registry);
  if (detail::host_lease && detail::host_lease != module) return false;
  detail::host.store(module);
  return true;
}

inline void Mode(bool force) noexcept {
  auto value = detail::policy.load();
  while (static_cast<bool>(value & 1) != force && !detail::policy.compare_exchange_weak(value, value + 1)) {}
}

inline void Create(Type api, const reshade::api::swapchain_desc& original, void* hwnd, bool converted) noexcept {
  detail::creation = {};
  const auto generation = detail::policy.load();
  if (!detail::host.load() || !converted || !(generation & 1) || !hwnd
      || !SourcePresentation::Dxgi(api) || !original.fullscreen_state) return;
  detail::creation = {.api = api, .window = static_cast<HWND>(hwnd), .generation = generation,
                      .width = original.back_buffer.texture.width, .height = original.back_buffer.texture.height,
                      .refresh = original.fullscreen_refresh_rate};
}

inline bool Init(Chain* chain, bool resize) noexcept {
  const auto request = std::exchange(detail::creation, {});
  const auto module = detail::host.load();
  if (!module || !chain || !chain->get_device()) return false;
  const auto api = chain->get_device()->get_api();
  const auto window = static_cast<HWND>(chain->get_hwnd());
  if (!SourcePresentation::Dxgi(api) || !SourcePresentation::SourceWindow(window, true)) return false;
  auto* object = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(chain->get_native()));
  detail::ComPtr<detail::Proxy> native;
  if (!object || object->QueryInterface(IID_PPV_ARGS(&native)) != S_OK) return false;
  return detail::Attach(module, chain, native.Get(), window, request.api == api ? request : detail::Creation{}, resize);
}

inline bool Set(Chain* chain, bool exclusive) noexcept {
  auto* scope = detail::Invocation::current;
  if (!exclusive || !scope || scope->kind != detail::Call::SET || !(scope->generation & 1)
      || scope->entry->chain != chain || !scope->Current()) return false;
  scope->selected = true;
  return true;
}

inline bool Select(Chain* chain, HWND window) noexcept {
  auto* scope = detail::Invocation::current;
  if (!scope || scope->parent || scope->kind != detail::Call::PRESENT || !(scope->generation & 1)
      || scope->entry->chain != chain || scope->entry->window != window || !scope->Current()) return false;
  scope->selected = true;
  return true;
}

inline bool Attached(Chain* chain) noexcept {
  const auto entry = detail::Find(chain);
  return entry && entry->Attached();
}

inline bool Read(Chain* chain) noexcept {
  const auto entry = detail::Find(chain);
  return entry && entry->Snapshot().generation;
}

inline bool Get(Chain* chain) noexcept {
  const auto entry = detail::Find(chain);
  BOOL fullscreen = FALSE;
  return entry && entry->Attached() && entry->identity.proxy->GetFullscreenState(&fullscreen, nullptr) == S_OK && fullscreen;
}

inline void Release(Chain* chain, bool) noexcept {
  if (chain && detail::host.load()) detail::Retire(chain);
}

inline void Shutdown() noexcept {
  Mode(false);
  detail::creation = {};
  HMODULE self = nullptr, host = nullptr;
  {
    std::unique_lock lock(detail::registry);
    detail::host = nullptr;
    // The last device normally retires every chain first. Never walk stale
    // COM objects here if an external loader unloads an add-on prematurely.
    for (auto& entry : detail::bindings) {
      entry->live = false;
    }
    // An original method may be synchronously releasing the final device.
    // Keep both modules resident if a retired entry still has a caller.
    if (detail::records.load() || detail::retained) return;
    self = std::exchange(detail::owner_lease, nullptr);
    host = std::exchange(detail::host_lease, nullptr);
  }
  if (host) FreeLibrary(host);
  if (self) FreeLibrary(self);
}

}  // namespace renodx::addons::dlss5::bridge::official_dxgi
