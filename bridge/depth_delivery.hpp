/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <bit>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "identity.hpp"

namespace renodx::addons::dlss5::bridge {

// Private to the x64 Carrier and its add-on. Only the frame key may be
// retained between Record and Submitted. Never put this view in the mailbox.
struct DepthKey {
  uint64_t generation = 0, sequence = 0, display_epoch = 0;
  bool operator==(const DepthKey&) const = default;
};

struct DepthHistory {
  uint64_t resource_generation = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t reversed = 0;  // Original device Z. The delivered SRV is always near-one.
  uint32_t before_clear = 0;
  bool operator==(const DepthHistory&) const = default;
};

struct DepthDelivery {
  DepthKey key;
  IUnknown* application = nullptr;
  IUnknown* application_color = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Device* device = nullptr;
  ID3D12Resource* image = nullptr;
  DepthHistory history;
  uint32_t width = 0, height = 0;
  bool requested = false, reading = false;
  ID3D12Fence* completion = nullptr;
  uint64_t value = 0;

  // The caller can unwrap ReShade on both sides. A request without an
  // image is how the first eligible frame starts the optional producer.
  bool Request(const SourceIdentity& source, IUnknown* chain, IUnknown* color,
               ID3D12CommandQueue* commands, ID3D12Device* owner, uint32_t w, uint32_t h,
               const auto& same) noexcept {
    if (requested || source.publisher_thread != GetCurrentThreadId() || source.redraw || source.editing
        || !source.sequence || key != DepthKey{source.generation, source.sequence, source.display_epoch}
        || w != width || h != height || !same(application, chain) || !same(application_color, color)
        || !same(queue, commands) || !same(device, owner)) return false;
    requested = true;
    return true;
  }

  bool BeginRead() noexcept {
    if (!requested || !image || !history.resource_generation || reading || value) return false;
    reading = true;
    // Until the consumer resolves the list, the early color-copy signal
    // cannot prove that this shared image is safe to overwrite.
    value = UINT64_MAX;
    return true;
  }

  bool Resolve(ID3D12Fence* fence, uint64_t point, const auto& same) noexcept {
    if (!std::exchange(reading, false)) return false;
    if (!fence && !point) {
      value = 0;  // Explicitly discarded. No command referencing this SRV ran.
      return true;
    }
    if (!fence || !point || point == UINT64_MAX) return false;
    ID3D12Device* owner = nullptr;
    if (FAILED(fence->GetDevice(IID_PPV_ARGS(&owner)))) return false;
    const bool valid = same(device, owner);
    owner->Release();
    if (!valid) return false;
    fence->AddRef();  // Transferred to the import at the end of this Present.
    completion = fence;
    value = point;
    return true;
  }
};
static_assert(std::is_standard_layout_v<DepthDelivery> && std::is_trivially_copyable_v<DepthDelivery>);

using QueryDepthDelivery = DepthDelivery*(WINAPI*)(uint32_t, const DepthKey*) noexcept;

#if defined(NR_NEXUS_CARRIER_HOST)
class DepthScope {
 public:
  explicit DepthScope(DepthDelivery& view) noexcept : previous_(std::exchange(current_, &view)) {}
  ~DepthScope() { current_ = previous_; }
  DepthScope(const DepthScope&) = delete;
  DepthScope& operator=(const DepthScope&) = delete;

  static DepthDelivery* Find(const DepthKey& key) noexcept {
    return current_ && current_->key == key ? current_ : nullptr;
  }

 private:
  static inline thread_local DepthDelivery* current_ = nullptr;
  DepthDelivery* previous_;
};

extern "C" __declspec(dllexport) DepthDelivery* WINAPI NexusQueryCarrierDepthV1(
    uint32_t size, const DepthKey* key) noexcept {
  return size == sizeof(DepthDelivery) && key ? DepthScope::Find(*key) : nullptr;
}
static_assert(std::is_same_v<decltype(&NexusQueryCarrierDepthV1), QueryDepthDelivery>);
#endif

inline DepthDelivery* CurrentDepth(const DepthKey& key) noexcept {
  static const auto query = std::bit_cast<QueryDepthDelivery>(
      GetProcAddress(GetModuleHandleW(nullptr), "NexusQueryCarrierDepthV1"));
  return query ? query(sizeof(DepthDelivery), &key) : nullptr;
}

}  // namespace renodx::addons::dlss5::bridge
