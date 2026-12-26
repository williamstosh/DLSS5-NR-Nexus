// Copyright (C) 2026. SPDX-License-Identifier: MIT
#pragma once

#include <dxgi1_6.h>
#include <cstdint>

namespace renodx::addons::dlss5::bridge {

// The Carrier owns ordinary application admission. A native XeFG receiver
// owns its physical waitable and exposes a different SDK application waitable.
// During a prepared handoff neither old waitable may reserve the next frame.
inline constexpr uint64_t CARRIER_PHYSICAL_LATENCY = 0;
inline constexpr uint64_t CARRIER_LATENCY_HANDOFF = UINT64_MAX;
inline constexpr GUID CARRIER_LATENCY_OWNER_DXGI{0x40b3fc09, 0xe9a2, 0x4658, {0x92, 0xb3, 0xa8, 0x3a, 0xcf, 0xac, 0x19, 0x86}};
inline constexpr GUID XEFG_CARRIER_LATENCY_RESOLVER_DXGI{0xe0285c2e, 0x84a1, 0x418d, {0xb9, 0x27, 0x68, 0xd3, 0xc8, 0x72, 0xd9, 0x08}};
// A positive generation other than HANDOFF owns an SDK application chain.
// If requested, return an AddRef'ed interface valid for a single control call.
using ResolveCarrierLatency = uint64_t (*)(void*, IDXGISwapChain2**) noexcept;

template <class Chain>
uint64_t ReadCarrierLatencyOwner(Chain* chain) noexcept {
  uint64_t owner = CARRIER_PHYSICAL_LATENCY;
  UINT size = sizeof(owner);
  return chain && chain->GetPrivateData(CARRIER_LATENCY_OWNER_DXGI, &size, &owner) == S_OK && size == sizeof(owner)
      ? owner : CARRIER_PHYSICAL_LATENCY;
}

struct CarrierLatencyBinding {
  uint64_t owner = CARRIER_PHYSICAL_LATENCY;
  bool initialized = false;

  bool Rebind(uint64_t current, bool reset = false) noexcept {
    if (!reset && initialized && owner == current) return false;
    owner = current;
    initialized = true;
    return true;
  }
  bool UsesWaitable() const noexcept { return owner != CARRIER_LATENCY_HANDOFF; }
};

}  // namespace renodx::addons::dlss5::bridge
