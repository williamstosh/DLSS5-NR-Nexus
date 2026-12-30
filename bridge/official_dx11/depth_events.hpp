/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#if __has_include(<include/reshade_api_device.hpp>)
#include <include/reshade_api_device.hpp>
#else
#include <reshade_api_device.hpp>
#endif

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "../official_dxgi/identity.hpp"

namespace renodx::addons::dlss5::bridge::official_dx11 {

using Queue = reshade::api::command_queue;
// A borrowed resource for a discard, or nullptr for an unknown context state.
using OnInvalidate = void (*)(Queue*, ID3D11Resource*, ID3D11View*) noexcept;

namespace detail {
using Microsoft::WRL::ComPtr;
using official_dxgi::detail::Copy;
using official_dxgi::detail::Image;
using official_dxgi::detail::UNWRAPPED;
using Context = ID3D11DeviceContext;

// ReShade 6.9.1 source/d3d11/d3d11_device{,_context}.hpp. The reverse
// mapping is the first DXGIDevice base, not the ID3D11Device interface.
inline constexpr GUID DEVICE{0x72299288, 0x2c68, 0x4ad8, {0x94, 0x5d, 0x2b, 0xfb, 0x5a, 0xa9, 0xc6, 0x09}};
inline constexpr GUID CONTEXT{0x27b0246b, 0x2152, 0x4d42, {0xad, 0x11, 0x32, 0x48, 0x94, 0x72, 0x23, 0x8f}};
using Table = std::array<void*, 149>;  // ID3D11DeviceContext4, including IUnknown.
enum Slot : size_t { RESOURCE = 117, VIEW = 118, SWAP = 131, VIEW1 = 133 };

inline bool Writable(IUnknown* face) noexcept {
  MEMORY_BASIC_INFORMATION page{};
  return face && !(reinterpret_cast<uintptr_t>(face) % alignof(void*))
      && VirtualQuery(face, &page, sizeof(page)) == sizeof(page) && page.State == MEM_COMMIT
      && page.Type == MEM_PRIVATE && page.Protect == PAGE_READWRITE;
}

template <size_t Count>
inline bool Inspect(HMODULE host, IUnknown* face, void*** table, std::array<void*, Count>* methods) noexcept {
  if (!Writable(face) || !Copy(face, table) || !Image(host, *table, PAGE_READONLY) || !Copy(*table, methods)) return false;
  for (const auto method : *methods) {
    if (!Image(host, method, PAGE_EXECUTE_READ)) return false;
  }
  void** current = nullptr;
  return Copy(face, &current) && current == *table;
}

inline bool Same(IUnknown* left, IUnknown* right) noexcept {
  ComPtr<IUnknown> a, b;
  return left && right && left->QueryInterface(IID_PPV_ARGS(&a)) == S_OK && a
      && right->QueryInterface(IID_PPV_ARGS(&b)) == S_OK && a.Get() == b.Get();
}

inline bool Identity(IUnknown* face, REFIID guid, IUnknown* identity, IUnknown* native) noexcept {
  ComPtr<IUnknown> self, controlling, original;
  return face->QueryInterface(guid, reinterpret_cast<void**>(self.GetAddressOf())) == S_OK && self.Get() == identity
      && face->QueryInterface(IID_PPV_ARGS(&controlling)) == S_OK && controlling.Get() == identity
      && face->QueryInterface(UNWRAPPED, reinterpret_cast<void**>(original.GetAddressOf())) == S_OK
      && Same(original.Get(), native);
}

inline IUnknown* Reverse(ID3D11Device* device) noexcept {
  IUnknown* owner = nullptr;
  UINT size = sizeof(owner);
  return device->GetPrivateData(DEVICE, &size, &owner) == S_OK && size == sizeof(owner) ? owner : nullptr;
}

struct Verified {
  ComPtr<Context> context;
  void** base = nullptr;
  Table methods{};
};

// Only from Present. The proxy's GetImmediateContext is not usable yet
// during init_command_queue. Do not request an upgrade to Context1 or later.
inline bool Verify(HMODULE host, Queue* queue, Verified* verified) noexcept {
  void** api = nullptr;
  if (!official_dxgi::detail::Supported(host) || !Copy(queue, &api) || !Image(host, api, PAGE_READONLY)) return false;
  auto* device = queue->get_device();
  if (!Copy(device, &api) || !Image(host, api, PAGE_READONLY) || device->get_api() != reshade::api::device_api::d3d11) {
    return false;
  }
  auto* native = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));
  auto* immediate = reinterpret_cast<Context*>(static_cast<uintptr_t>(queue->get_native()));
  if (!native || !immediate || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  ComPtr<ID3D11Device> physical;
  immediate->GetDevice(&physical);
  if (!Same(physical.Get(), native)) return false;

  auto* owner = Reverse(native);
  void** table = nullptr;
  std::array<void*, 20> dxgi{};  // IDXGIDevice4
  if (owner == native || !Inspect(host, owner, &table, &dxgi) || Reverse(native) != owner
      || !Identity(owner, DEVICE, owner, native)) return false;
  ComPtr<ID3D11Device> proxy;
  std::array<void*, 69> d3d{};  // ID3D11Device5
  // With VIDEO_SUPPORT the official proxy may return the native face here.
  if (owner->QueryInterface(IID_PPV_ARGS(&proxy)) != S_OK || proxy.Get() == native
      || !Inspect(host, proxy.Get(), &table, &d3d) || !Identity(proxy.Get(), DEVICE, owner, native)) return false;
  proxy->GetImmediateContext(&verified->context);
  auto* context = verified->context.Get();
  if (context == immediate || !Inspect(host, context, &verified->base, &verified->methods)
      || !Identity(context, CONTEXT, context, immediate) || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    return false;
  }
  ComPtr<ID3D11Device> parent;
  context->GetDevice(&parent);
  return parent.Get() == proxy.Get() && Same(parent.Get(), owner) && Reverse(native) == owner;
}

inline std::shared_mutex registry;
inline HMODULE host_lease = nullptr, owner_lease = nullptr;
inline std::atomic_uint32_t calls{0};
inline uint64_t epoch = 0;
// All verified instances have the same final ReShade Context4 class. Keep
// the common originals for a caller that fetched our slot just before Detach.
inline void** base = nullptr;
inline Table original{}, expected{};

struct Binding {
  Queue* queue = nullptr;
  Context* context = nullptr;
  std::atomic<OnInvalidate> notify{nullptr};
  Table table{};

  bool Attached(bool in_call = false) const noexcept {
    if (!notify.load()) return false;
    void** current = nullptr;
    // A call on this interface guarantees a live instance. A separate
    // Present check cannot make that assumption after another owner intervenes.
    if (in_call) std::memcpy(&current, context, sizeof(current));
    else if (!Copy(context, &current)) return false;
    return current == table.data()
        && table[RESOURCE] == expected[RESOURCE] && table[VIEW] == expected[VIEW]
        && table[SWAP] == expected[SWAP] && table[VIEW1] == expected[VIEW1];
  }
};
inline std::vector<std::shared_ptr<Binding>> bindings;

struct Call {
  void* method;
  std::shared_ptr<Binding> binding;
  explicit Call(Context* self, Slot slot) noexcept {
    std::shared_lock lock(registry);
    ++calls;
    method = original[slot];
    for (const auto& entry : bindings) {
      if (entry->context == self && entry->Attached(true)) {
        binding = entry;
        break;
      }
    }
  }
  ~Call() {
    binding.reset();
    --calls;
  }

  void Invalidate(ID3D11Resource* resource, ID3D11View* view = nullptr) const noexcept {
    if (!binding) return;
    // No registry locks across a game COM call or an observer callback.
    // The view identifies which slice can still be saved before discard.
    ComPtr<ID3D11Resource> held;
    if (view) {
      view->GetResource(&held);
      if (!binding->Attached(true)) return;  // A view can re-enter Detach.
    }
    if (const auto notify = binding->notify.load()) notify(binding->queue, view ? held.Get() : resource, view);
  }
};

inline void STDMETHODCALLTYPE DiscardResource(Context* self, ID3D11Resource* resource) noexcept {
  const Call call(self, RESOURCE);
  call.Invalidate(resource);
  std::bit_cast<decltype(&DiscardResource)>(call.method)(self, resource);
}
inline void STDMETHODCALLTYPE DiscardView(Context* self, ID3D11View* view) noexcept {
  const Call call(self, VIEW);
  call.Invalidate(nullptr, view);
  std::bit_cast<decltype(&DiscardView)>(call.method)(self, view);
}
inline void STDMETHODCALLTYPE DiscardView1(Context* self, ID3D11View* view, const D3D11_RECT* rects, UINT count) noexcept {
  const Call call(self, VIEW1);
  call.Invalidate(nullptr, view);
  std::bit_cast<decltype(&DiscardView1)>(call.method)(self, view, rects, count);
}
inline void STDMETHODCALLTYPE SwapState(Context* self, ID3DDeviceContextState* state, ID3DDeviceContextState** previous) noexcept {
  const Call call(self, SWAP);
  call.Invalidate(nullptr);
  std::bit_cast<decltype(&SwapState)>(call.method)(self, state, previous);
}

inline bool Exchange(Context* context, void** before, void** after) noexcept {
  return Writable(context)
      && InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(context), after, before) == before;
}

}  // namespace detail

inline bool Attached(Queue* queue) noexcept {
  std::shared_lock lock(detail::registry);
  for (const auto& entry : detail::bindings) {
    if (entry->queue == queue) return entry->Attached();
  }
  return false;
}

inline bool Attach(HMODULE host, Queue* queue, OnInvalidate notify) noexcept {
  if (!host || !queue || !notify) return false;
  uint64_t epoch;
  {
    std::shared_lock lock(detail::registry);
    if (detail::host_lease && host != detail::host_lease) return false;
    for (const auto& entry : detail::bindings) {
      if (entry->queue == queue) return entry->notify == notify && entry->Attached();
    }
    epoch = detail::epoch;
  }
  detail::Verified verified;
  if (!detail::Verify(host, queue, &verified)) return false;
  try {
    auto entry = std::make_shared<detail::Binding>();
    entry->queue = queue;
    entry->context = verified.context.Get();
    entry->notify = notify;
    std::unique_lock lock(detail::registry);
    if (epoch != detail::epoch || (detail::host_lease && host != detail::host_lease)) return false;
    for (const auto& other : detail::bindings) {
      if (other->queue == queue || other->context == entry->context) return false;
    }
    detail::Table latest{};
    if (!detail::Copy(verified.base, &latest) || latest != verified.methods
        || (detail::base && (verified.base != detail::base || verified.methods != detail::original))) return false;
    constexpr DWORD from = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS;
    if (!detail::owner_lease && !GetModuleHandleExW(from, reinterpret_cast<LPCWSTR>(&Attach), &detail::owner_lease)) return false;
    if (!detail::host_lease && !GetModuleHandleExW(from, reinterpret_cast<LPCWSTR>(host), &detail::host_lease)) return false;
    if (!detail::base) {
      detail::base = verified.base;
      detail::expected = detail::original = verified.methods;
      detail::expected[detail::RESOURCE] = std::bit_cast<void*>(&detail::DiscardResource);
      detail::expected[detail::VIEW] = std::bit_cast<void*>(&detail::DiscardView);
      detail::expected[detail::VIEW1] = std::bit_cast<void*>(&detail::DiscardView1);
      detail::expected[detail::SWAP] = std::bit_cast<void*>(&detail::SwapState);
    }
    entry->table = detail::expected;
    detail::bindings.push_back(std::move(entry));
    if (detail::Exchange(verified.context.Get(), detail::base, detail::bindings.back()->table.data())) return true;
    detail::bindings.pop_back();
  } catch (...) {
    return false;
  }
  return false;
}

// The official destroy_command_queue event still owns a live proxy. Keeping
// a COM reference beyond Attach would prevent its parent device from retiring.
inline void Detach(Queue* queue) noexcept {
  std::unique_lock lock(detail::registry);
  for (auto it = detail::bindings.begin(); it != detail::bindings.end(); ++it) {
    auto& entry = **it;
    if (entry.queue != queue || !entry.notify) continue;
    entry.notify = nullptr;
    void** current = nullptr;
    if (entry.table == detail::expected && detail::Copy(entry.context, &current)
        && (current == detail::base || (current == entry.table.data()
            && detail::Exchange(entry.context, current, detail::base)))) {
      detail::bindings.erase(it);
    }
    // If a later observer owns the table, keep its forwarding targets alive
    // without ever notifying or accessing that retired instance again.
    return;
  }
}

inline void Shutdown() noexcept {
  HMODULE self = nullptr, host = nullptr;
  {
    std::unique_lock lock(detail::registry);
    ++detail::epoch;
    for (auto& entry : detail::bindings) entry->notify = nullptr;
    if (!detail::bindings.empty() || detail::calls.load()) return;
    detail::base = nullptr;
    self = std::exchange(detail::owner_lease, nullptr);
    host = std::exchange(detail::host_lease, nullptr);
  }
  if (host) FreeLibrary(host);
  if (self) FreeLibrary(self);
}

}  // namespace renodx::addons::dlss5::bridge::official_dx11
