/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include "../module_guid.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/capture_order.h"

namespace renodx::addons::dlss5::scene_feed::placement_dx12 {

// Adapted from MFG Unlocker live_d3d12.cpp, NotePlaced and PlacementOf
// (Michael Robles, MIT). The resource owns the data and keeps its heap alive.
// No registry or reference survives the originating allocation.
inline const GUID kPlacement = ModuleScopedGuid(
    {0x01a2bc99, 0x9327, 0x7b14, {0x89, 0xbb, 0xdf, 0xa9, 0xf6, 0x61, 0x4b, 0x55}});

inline void NotePlaced(ID3D12Heap* heap, UINT64 offset, void** made) noexcept {
  if (!heap || !made || !*made) return;
  Microsoft::WRL::ComPtr<ID3D12Object> object;
  if (SUCCEEDED(static_cast<IUnknown*>(*made)->QueryInterface(IID_PPV_ARGS(&object))) && object) {
    const ::scene_feed::order::Placement place{heap, offset};
    object->SetPrivateData(kPlacement, sizeof(place), &place);
  }
}

inline ::scene_feed::order::Placement PlacementOf(ID3D12Resource* resource) noexcept {
  ::scene_feed::order::Placement place;
  UINT size = sizeof(place);
  if (!resource || FAILED(resource->GetPrivateData(kPlacement, &size, &place)) || size != sizeof(place) || !place.heap) return {};
  if (!place.bytes) {
    // Targets can predate the swap chain. Defer the driver query until an
    // alias actually concerns the recorded pass and cache it on the object.
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(resource->GetDevice(IID_PPV_ARGS(&device)))) return {};
    const auto desc = resource->GetDesc();
    place.bytes = device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    if (!place.bytes || place.bytes == UINT64_MAX) return {};
    resource->SetPrivateData(kPlacement, sizeof(place), &place);
  }
  return place;
}

}  // namespace renodx::addons::dlss5::scene_feed::placement_dx12
