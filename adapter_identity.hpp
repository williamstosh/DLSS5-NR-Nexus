/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>

// Kernel-reported PCI ids for one exact DXGI/WDDM adapter LUID. DXGI adapter
// descriptions and ReShade device properties can be rewritten by other mods
// (for example OptiScaler's DxgiSpoofing reports an NVIDIA adapter on every
// vendor). D3DKMT_QUERY_DEVICE_IDS comes from the kernel adapter object and is
// not part of that spoof. The gdi32 thunks are resolved dynamically so callers
// add no link dependency and no loader work under the loader lock.
namespace renodx::addons::dlss5::adapter_identity {

struct DeviceIds {
  uint32_t vendor = 0;
  uint32_t device = 0;
  uint32_t sub_vendor = 0;
  uint32_t sub_system = 0;
  uint32_t revision = 0;
  uint32_t bus_type = 0;
  bool valid = false;
};

namespace detail {

using Handle = UINT;
struct OpenFromLuid {
  LUID adapter_luid;
  Handle adapter;
};
struct CloseAdapter {
  Handle adapter;
};
struct QueryAdapterInfo {
  Handle adapter;
  UINT type;
  void* data;
  UINT size;
};
// Layouts match the Windows SDK 10.0.26100 d3dkmthk.h definitions.
struct DeviceIdsRaw {
  UINT vendor;
  UINT device;
  UINT sub_vendor;
  UINT sub_system;
  UINT revision;
  UINT bus_type;
};
struct QueryDeviceIds {
  UINT physical_adapter_index;
  DeviceIdsRaw ids;
};
static_assert(sizeof(OpenFromLuid) == 12 && offsetof(OpenFromLuid, adapter) == 8);
static_assert(sizeof(CloseAdapter) == 4);
static_assert(sizeof(QueryAdapterInfo) == 24 && offsetof(QueryAdapterInfo, data) == 8
              && offsetof(QueryAdapterInfo, size) == 16);
static_assert(sizeof(QueryDeviceIds) == 28);
constexpr UINT kPhysicalAdapterDeviceIds = 31;  // KMTQAITYPE_PHYSICALADAPTERDEVICEIDS
using OpenFn = LONG(APIENTRY*)(OpenFromLuid*);
using CloseFn = LONG(APIENTRY*)(const CloseAdapter*);
using QueryFn = LONG(APIENTRY*)(const QueryAdapterInfo*);

}  // namespace detail

inline DeviceIds QueryDeviceIdsUncached(const LUID& luid) noexcept {
  DeviceIds result{};
  if (luid.LowPart == 0 && luid.HighPart == 0) return result;
  HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
  if (gdi == nullptr) gdi = LoadLibraryExW(L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (gdi == nullptr) return result;
  const auto open = reinterpret_cast<detail::OpenFn>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
  const auto close = reinterpret_cast<detail::CloseFn>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
  const auto query = reinterpret_cast<detail::QueryFn>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
  if (open == nullptr || close == nullptr || query == nullptr) return result;
  detail::OpenFromLuid opened{luid, 0};
  if (open(&opened) < 0 || opened.adapter == 0) return result;
  detail::QueryDeviceIds raw{};
  raw.physical_adapter_index = 0;
  const detail::QueryAdapterInfo info{opened.adapter, detail::kPhysicalAdapterDeviceIds, &raw, sizeof(raw)};
  const LONG status = query(&info);
  const detail::CloseAdapter closing{opened.adapter};
  close(&closing);
  if (status < 0 || raw.ids.vendor == 0) return result;
  result.vendor = raw.ids.vendor;
  result.device = raw.ids.device;
  result.sub_vendor = raw.ids.sub_vendor;
  result.sub_system = raw.ids.sub_system;
  result.revision = raw.ids.revision;
  result.bus_type = raw.ids.bus_type;
  result.valid = true;
  return result;
}

// Per-thread single-entry cache. Successful queries are cached; failures are
// retried next call. gdi32 is a process-lifetime system module and is not freed.
inline DeviceIds QueryDeviceIds(const LUID& luid) noexcept {
  if (luid.LowPart == 0 && luid.HighPart == 0) return {};
  thread_local LUID cached_luid{};
  thread_local DeviceIds cached_ids{};
  thread_local bool cached = false;
  if (cached && cached_luid.LowPart == luid.LowPart && cached_luid.HighPart == luid.HighPart) {
    return cached_ids;
  }
  const auto ids = QueryDeviceIdsUncached(luid);
  if (ids.valid) {
    cached_luid = luid;
    cached_ids = ids;
    cached = true;
  }
  return ids;
}

inline uint32_t EffectiveVendor(bool kernel_valid, uint32_t kernel_vendor, uint32_t fallback_vendor) noexcept {
  return kernel_valid && kernel_vendor != 0 ? kernel_vendor : fallback_vendor;
}

inline uint32_t VerifiedVendor(const LUID& luid, uint32_t fallback_vendor) noexcept {
  const auto ids = QueryDeviceIds(luid);
  return EffectiveVendor(ids.valid, ids.vendor, fallback_vendor);
}

}  // namespace renodx::addons::dlss5::adapter_identity
