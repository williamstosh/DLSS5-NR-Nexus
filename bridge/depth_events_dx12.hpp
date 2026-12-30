/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <bit>
#include <cstdint>
#include <mutex>
#include <tuple>
#include <unordered_set>

#include <utils/vtable.hpp>

#include "../temporal/standalone_camera_events.hpp"
#include "scene_fsr2_source_dx12.hpp"
#include "scene_layers_dx12.hpp"
#include "../present_renderer_slots.hpp"

namespace renodx::addons::dlss5::bridge::depth12::detail {

namespace source = temporal_backend::standalone_camera_source;
namespace events = source::internal;
namespace api = reshade::api;
namespace vtable = renodx::utils::vtable;
using List = ID3D12GraphicsCommandList;
using Queue = ID3D12CommandQueue;

// Serialize the original queue submission and its receipt. A Present lease
// can submit its own private color list on this thread while borrowing D.
inline std::recursive_mutex order;
inline std::atomic_bool watching{false};
inline std::atomic_bool capture_velocity{false};
inline bool recording = false;
inline source::DeviceQueue owner;
inline std::atomic_bool any_predication{false};
inline std::unordered_set<List*> predicated;
inline HMODULE lease = nullptr;
inline std::atomic_uint32_t calls{0};

struct Call {
  Call() { calls.fetch_add(1, std::memory_order_acq_rel); }
  ~Call() { calls.fetch_sub(1, std::memory_order_release); }
};

// No app-object shadow, layout cast or Detours transaction. Only the native
// implementation that serves the selected Direct queue is eligible. Preserve
// a forwarding target even when a later add-on chains our entry.
template <typename Fn>
struct Entry {
  Fn base = nullptr;
  std::atomic<Fn> next{nullptr};
  vtable::Slot<Fn> slot;

  Fn Original() const noexcept {
    if (auto method = next.load(std::memory_order_acquire)) return method;
    // Install publishes the vtable address before returning the original.
    const std::lock_guard guard(order);
    return next.load(std::memory_order_acquire);
  }

  bool Covered(void* object) const noexcept {
    if (!object || !slot.installed_address) return false;
    auto* address = *static_cast<void***>(object) + slot.index;
    return address == slot.installed_address && *address == std::bit_cast<void*>(slot.replacement);
  }

  bool Install(void* object, size_t index, Fn method) {
    if (slot.installed_address) return Covered(object);
    const auto prior = next.load(std::memory_order_acquire);
    if (prior && std::bit_cast<Fn>((*static_cast<void***>(object))[index]) != prior) return false;
    slot = {.object = object, .index = index, .original = &base, .replacement = method};
    vtable::Install(&slot);
    next.store(base, std::memory_order_release);
    return true;
  }

  bool Remove() noexcept {
    if (!slot.installed_address) return true;
    try {
      vtable::Uninstall(&slot);
      return true;
    } catch (...) {
      return false;
    }
  }
};

// Placed allocations may exist before Present or a Scene Feed toggle.
// Keep only the creation fact; allocation size is queried on an actual alias.
template <size_t Index, typename Interface, typename... Args>
struct PlacedMethod {
  using Fn = HRESULT(STDMETHODCALLTYPE*)(Interface*, Args...);
  inline static Entry<Fn> entry;

  static HRESULT STDMETHODCALLTYPE Forward(Interface* device, Args... args) noexcept {
    const Call call;
    const auto result = entry.Original()(device, args...);
    if (SUCCEEDED(result)) {
      const auto values = std::tie(args...);
      scene_feed::placement_dx12::NotePlaced(std::get<0>(values), std::get<1>(values),
                                             std::get<sizeof...(Args) - 1>(values));
    }
    return result;
  }

  static void Install(Interface* device) {
    if (device) entry.Install(device, Index, &Forward);
  }
};

using Placed = PlacedMethod<native_renderer_slots::DEVICE_PLACED, ID3D12Device, ID3D12Heap*, UINT64,
    const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**>;
using Placed1 = PlacedMethod<native_renderer_slots::DEVICE8_PLACED1, ID3D12Device8, ID3D12Heap*, UINT64,
    const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**>;
using Placed2 = PlacedMethod<native_renderer_slots::DEVICE10_PLACED2, ID3D12Device10, ID3D12Heap*, UINT64,
    const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32, const DXGI_FORMAT*, REFIID, void**>;

inline void InstallPlacement(api::device* host) noexcept {
  const std::lock_guard guard(order);
  auto* device = reinterpret_cast<ID3D12Device*>(static_cast<uintptr_t>(host->get_native()));
  if (!device) return;
  if (!lease && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                    std::bit_cast<LPCWSTR>(&InstallPlacement), &lease)) return;
  try {
    Placed::Install(device);
    Microsoft::WRL::ComPtr<ID3D12Device8> extended;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&extended)))) Placed1::Install(extended.Get());
    Microsoft::WRL::ComPtr<ID3D12Device10> layouts;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&layouts)))) Placed2::Install(layouts.Get());
  } catch (...) {
    // A missing placement is unknown, not evidence against another texture.
  }
}

inline bool RemovePlacement() noexcept {
  bool clean = Placed2::entry.Remove();
  clean &= Placed1::entry.Remove();
  clean &= Placed::entry.Remove();
  return clean;
}

inline void Predicate(List* list, bool enabled) noexcept {
  if (!enabled && !any_predication.load(std::memory_order_acquire)) return;
  const std::lock_guard guard(order);
  try {
    if (enabled) predicated.insert(list);
    else predicated.erase(list);
    any_predication.store(!predicated.empty(), std::memory_order_release);
  } catch (...) {
    source::observer.InvalidateNativeSubmission(owner);
  }
}

inline bool Unpredicated(List* list) noexcept {
  if (!any_predication.load(std::memory_order_acquire)) return true;
  const std::lock_guard guard(order);
  return !predicated.contains(list);
}

// As in present_source_hooks.hpp, only a forwarded draw/clear is a positive
// observation. ReShade's public barrier event loses flags and subresources.
template <size_t Index, typename... Args>
struct Command {
  using Fn = void(STDMETHODCALLTYPE*)(List*, Args...);
  inline static Entry<Fn> entry;

  static void STDMETHODCALLTYPE Forward(List* list, Args... args) noexcept {
    const Call call;
    const auto original = entry.Original();
    if (layers12::injecting) return original(list, args...);
    [[maybe_unused]] const auto values = std::tie(args...);
    if constexpr (Index == 12 || Index == 13) {
      if (layers12::Active() && Unpredicated(list)) {
        layers12::Draw12(layers12::Host(list), std::get<0>(values), std::get<1>(values),
                         [&](List* commands) { original(commands, args...); });
      }
    }
    original(list, args...);
    const bool velocity = capture_velocity.load(std::memory_order_acquire);
    if (!velocity && !source::observer.DepthArmed() && !embedded12::active.load(std::memory_order_acquire)) return;
    if constexpr (Index == 12 || Index == 13) {
      source::NativeDepthDraw(list, std::get<0>(values), std::get<1>(values), Unpredicated(list), velocity);
      if (std::get<0>(values) && std::get<1>(values) && Unpredicated(list)) events::Observe([&] { embedded12::Draw(list); });
    } else if constexpr (Index == 14) {
      if (Unpredicated(list)) events::Observe([&] { embedded12::Dispatch(list, args...); });
    } else if constexpr (Index == 16) {
      if (Unpredicated(list)) {
        const auto* dest = std::get<0>(values);
        const auto* src = std::get<4>(values);
        const auto* box = std::get<5>(values);
        if (dest && dest->pResource && dest->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
          bool whole = src && src->pResource && src->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
              && src->SubresourceIndex == 0 && dest->SubresourceIndex == 0 && !std::get<1>(values)
              && !std::get<2>(values) && !std::get<3>(values);
          if (whole) {
            const auto a = src->pResource->GetDesc(), b = dest->pResource->GetDesc();
            whole = a.Width == b.Width && a.Height == b.Height
                && (!box || (!box->left && !box->top && !box->front && box->right == a.Width
                              && box->bottom == a.Height && box->back == 1));
          }
          events::Observe([&] { embedded12::Apply(list, {.kind = whole ? embedded12::Operation::COPY : embedded12::Operation::WRITE,
              .resource = dest->pResource, .source = whole ? src->pResource : nullptr}); });
        }
      }
    } else if constexpr (Index == 17) {
      if (Unpredicated(list)) {
        events::Observe([&] { embedded12::Apply(list, {.kind = embedded12::Operation::COPY, .resource = std::get<0>(values),
                                 .source = std::get<1>(values)}); });
      }
    } else if constexpr (Index == 26) {
      for (const auto& barrier : std::span(std::get<1>(values), std::get<0>(values))) {
        if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION
            && (barrier.Transition.Subresource == 0 || barrier.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)) {
          const bool split = barrier.Flags == D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
          events::Observe([&] {
            embedded12::Apply(list, {.kind = split ? embedded12::Operation::UNKNOWN_STATE : embedded12::Operation::TRANSITION,
                .resource = barrier.Transition.pResource, .state = barrier.Transition.StateAfter});
          });
        } else if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
          if (layers12::Active()) {
            layers12::GuardHook([&] {
              layers12::Invalidate(layers12::Host(list), barrier.Aliasing.pResourceBefore, barrier.Aliasing.pResourceAfter);
            });
          }
          events::Observe([&] { embedded12::Alias(list, barrier.Aliasing.pResourceBefore, barrier.Aliasing.pResourceAfter); });
        }
      }
      source::NativeDepthBarriers(list, args..., velocity);
    } else if constexpr (Index == 47) {
      source::NativeDepthClear(list, std::get<0>(values), std::get<1>(values),
                               std::get<2>(values), std::get<4>(values));
      events::Observe([&] { embedded12::Clear(list, std::get<0>(values)); });
    } else if constexpr (Index == 48) {
      events::Observe([&] { embedded12::Clear(list, std::get<0>(values)); });
    } else if constexpr (Index == 51) {
      if (layers12::Active()) {
        layers12::GuardHook([&] { layers12::Invalidate(layers12::Host(list), std::get<0>(values), nullptr); });
      }
      source::NativeDepthOverwrite(list, std::get<0>(values), velocity);
      events::Observe([&] { embedded12::Apply(list, {.resource = std::get<0>(values)}); });
    } else if constexpr (Index == 55) {
      Predicate(list, std::get<0>(values) != nullptr);
    } else {
      const auto groups = std::span(std::get<1>(values), std::get<0>(values));
      for (const auto& group : groups) {
        if (group.Type != D3D12_BARRIER_TYPE_TEXTURE || !group.pTextureBarriers) continue;
        for (const auto& barrier : std::span(group.pTextureBarriers, group.NumBarriers)) {
          const auto layout = ::scene_feed::order::Layout::Read(barrier);
          if (!::scene_feed::order::IncludesBase(layout.range)) continue;
          if (layout.discard && layers12::Active()) {
            layers12::GuardHook([&] { layers12::Invalidate(layers12::Host(list), barrier.pResource, nullptr); });
          }
          // A field in an enhanced layout cannot be handed to the existing
          // legacy-state copy unless a later legacy transition re-establishes it.
          events::Observe([&] { embedded12::Apply(list, {.kind = layout.discard ? embedded12::Operation::WRITE
              : embedded12::Operation::UNKNOWN_STATE, .resource = barrier.pResource}); });
        }
      }
      source::NativeDepthLayouts(list, args..., velocity);
    }
  }

  static bool Install(List* list) { return entry.Install(list, Index, &Forward); }
};

using Draw = Command<12, UINT, UINT, UINT, UINT>;
using Indexed = Command<13, UINT, UINT, UINT, INT, UINT>;
using Dispatch = Command<14, UINT, UINT, UINT>;
using NativeCopyTexture = Command<16, const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT,
                             const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*>;
using CopyResource = Command<17, ID3D12Resource*, ID3D12Resource*>;
using Barriers = Command<26, UINT, const D3D12_RESOURCE_BARRIER*>;
using Clear = Command<47, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT, const D3D12_RECT*>;
using NativeClearColor = Command<48, D3D12_CPU_DESCRIPTOR_HANDLE, const FLOAT*, UINT, const D3D12_RECT*>;
using Discard = Command<51, ID3D12Resource*, const D3D12_DISCARD_REGION*>;
using Predication = Command<55, ID3D12Resource*, UINT64, D3D12_PREDICATION_OP>;
using Enhanced = Command<80, UINT, const D3D12_BARRIER_GROUP*>;
using Execute = void(STDMETHODCALLTYPE*)(Queue*, UINT, ID3D12CommandList* const*);
inline Entry<Execute> submit;
inline bool enhanced = false;

inline bool Covered(void* list) noexcept {
  return Draw::entry.Covered(list) && Indexed::entry.Covered(list) && Barriers::entry.Covered(list)
      && Clear::entry.Covered(list) && Discard::entry.Covered(list) && Predication::entry.Covered(list)
      && (!enhanced || Enhanced::entry.Covered(list));
}

inline void STDMETHODCALLTYPE Forward(Queue* queue, UINT count, ID3D12CommandList* const* lists) noexcept {
  const Call call;
  const auto original = submit.Original();
  if (!watching.load(std::memory_order_acquire) && !layers12::retirement.pending.load(std::memory_order_acquire)) {
    return original(queue, count, lists);
  }
  const std::lock_guard guard(order);
  // The stream may have detached while this submit waited for the Present lease.
  if (layers12::watching.load(std::memory_order_acquire) || layers12::retirement.pending.load(std::memory_order_acquire)) {
    layers12::Execute(queue, count, lists, recording && reinterpret_cast<uintptr_t>(queue) == owner.queue, original);
  } else {
    original(queue, count, lists);
  }
  if (!recording || !count || !lists) return;
  // The embedded observer only publishes a positively matched dispatch and
  // actual picture ancestry. An unobserved optional copy or unrelated
  // command list cannot veto a match that the submitted picture proves.
  embedded12::Submit(queue, count, lists);
  if (reinterpret_cast<uintptr_t>(queue) == owner.queue) {
    for (UINT i = 0; i < count; ++i) {
      if (!Covered(lists[i])) return source::observer.InvalidateNativeSubmission(owner);
    }
  }
  source::NativeSubmit(queue, count, lists);
}

inline bool Remove() noexcept {
  watching.store(false, std::memory_order_release);
  recording = false;
  bool clean = !layers12::retirement.pending.load(std::memory_order_acquire) && submit.Remove();
  clean &= Enhanced::entry.Remove();
  clean &= Predication::entry.Remove();
  clean &= Discard::entry.Remove();
  clean &= Clear::entry.Remove();
  clean &= Barriers::entry.Remove();
  clean &= NativeClearColor::entry.Remove();
  clean &= NativeCopyTexture::entry.Remove();
  clean &= CopyResource::entry.Remove();
  clean &= Dispatch::entry.Remove();
  clean &= Indexed::entry.Remove();
  clean &= Draw::entry.Remove();
  predicated.clear();
  any_predication.store(false, std::memory_order_release);
  return clean;
}

inline bool Install(Queue* queue, List* list) noexcept {
  if (!queue || !list || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
      || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return false;
  if (watching.load(std::memory_order_acquire)) return submit.Covered(queue) && Covered(list);
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> extended;
  enhanced = SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&extended)));
  if (enhanced && extended.Get() != list) return false;
  if (!lease && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                    std::bit_cast<LPCWSTR>(&Install), &lease)) return false;
  try {
    if (Draw::Install(list) && Indexed::Install(list) && Barriers::Install(list) && Clear::Install(list)
        && Discard::Install(list) && Predication::Install(list) && (!enhanced || Enhanced::Install(list))
        && submit.Install(queue, 10, &Forward)) {
      // Embedded FSR2 adds only a passive observer. A failed optional hook
      // must not affect the existing draw/velocity observer.
      const auto observe = [&]<typename Hook>() {
        try {
          Hook::Install(list);
        } catch (...) {
          Hook::entry.Remove();
        }
      };
      observe.operator()<Dispatch>();
      observe.operator()<CopyResource>();
      observe.operator()<NativeCopyTexture>();
      observe.operator()<NativeClearColor>();
      watching.store(true, std::memory_order_release);
      return true;
    }
  } catch (...) {
    // Roll back any partial install. The color producer remains independent.
  }
  Remove();
  return false;
}

}  // namespace renodx::addons::dlss5::bridge::depth12::detail
