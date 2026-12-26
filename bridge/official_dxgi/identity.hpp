/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>

namespace renodx::addons::dlss5::bridge::official_dxgi::detail {

using Microsoft::WRL::ComPtr;
using Proxy = IDXGISwapChain;
// ReShade 6.9.1 source/dxgi/dxgi_swapchain.{hpp,cpp} publishes this
// reverse mapping before init_swapchain and removes it after destroy.
inline constexpr GUID RESHADE_CHAIN{0x1f445f9f, 0x9887, 0x4c4c, {0x90, 0x55, 0x4e, 0x3b, 0xad, 0xaf, 0xcc, 0xa8}};
inline constexpr GUID UNWRAPPED{0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
using Table = std::array<void*, 41>;  // Public IDXGISwapChain4 slots only.

template <typename T>
inline bool Copy(const void* address, T* value) noexcept {
  SIZE_T bytes = 0;
  return address && ReadProcessMemory(GetCurrentProcess(), address, value, sizeof(T), &bytes) && bytes == sizeof(T);
}

inline bool Image(HMODULE host, const void* address, DWORD protection) noexcept {
  MEMORY_BASIC_INFORMATION page{};
  return host && address && VirtualQuery(address, &page, sizeof(page)) == sizeof(page)
      && page.AllocationBase == host && page.State == MEM_COMMIT && page.Type == MEM_IMAGE
      && !(page.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && (page.Protect & protection);
}

inline bool Instance(const Proxy* proxy) noexcept {
  MEMORY_BASIC_INFORMATION page{};
  return proxy && !(reinterpret_cast<uintptr_t>(proxy) % alignof(void*))
      && VirtualQuery(proxy, &page, sizeof(page)) == sizeof(page) && page.State == MEM_COMMIT
      && page.Type == MEM_PRIVATE && page.Protect == PAGE_READWRITE;
}

inline bool Supported(HMODULE host) noexcept {
  if (!host) return false;
  for (const char* name : {"ReShadeNexusVirtualFullscreenV1", "ReShadeNexusReadVirtualFullscreenV1",
                           "ReShadeNexusSetFullscreenPolicyV1", "ReShadeNexusSelectFullscreenV1",
                           "ReShadeNexusDelegateWglSwap"}) {
    if (GetProcAddress(host, name)) return false;
  }
  const auto address = reinterpret_cast<const void*>(GetProcAddress(host, "ReShadeVersion"));
  const char* text = nullptr;
  char version[sizeof("6.9.1 UNOFFICIAL")]{};
  return Image(host, address, PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY)
      && Copy(address, &text) && Image(host, text, PAGE_READONLY) && Copy(text, &version)
      && (!std::memcmp(version, "6.9.1", sizeof("6.9.1"))
          || !std::memcmp(version, "6.9.1 UNOFFICIAL", sizeof(version)));
}

struct Identity {
  Proxy* proxy = nullptr;
  void** base = nullptr;
  Table methods{};
};

// Only call from a live init_swapchain notification. Never use the private
// value as a COM object until its allocation and entire interface have been
// checked against the registering host. An existing replacement is left alone.
inline bool Verify(HMODULE host, Proxy* native, Identity* identity, const Identity* previous = nullptr) noexcept {
  Proxy* proxy = nullptr;
  UINT size = sizeof(proxy);
  if (!native || native->GetPrivateData(RESHADE_CHAIN, &size, &proxy) != S_OK || size != sizeof(proxy)
      || proxy == native || (previous && proxy != previous->proxy) || !Instance(proxy)) return false;
  Identity candidate{.proxy = proxy};
  if (!Copy(proxy, &candidate.base) || !Image(host, candidate.base, PAGE_READONLY)
      || !Copy(candidate.base, &candidate.methods)
      || (previous && (candidate.base != previous->base || candidate.methods != previous->methods))) return false;
  for (const auto address : candidate.methods) {
    if (!Image(host, address, PAGE_EXECUTE_READ)) return false;
  }
  Proxy* observed = nullptr;
  void** table = nullptr;
  size = sizeof(observed);
  if (native->GetPrivateData(RESHADE_CHAIN, &size, &observed) != S_OK || size != sizeof(observed)
      || observed != proxy || !Copy(proxy, &table) || table != candidate.base) return false;
  // No interface upgrade during the ReShade constructor. Get both controlling
  // IUnknowns, since newer DXGI interfaces may have different addresses.
  ComPtr<Proxy> face;
  ComPtr<IUnknown> own, raw, actual, expected;
  if (proxy->QueryInterface(RESHADE_CHAIN, reinterpret_cast<void**>(own.GetAddressOf())) != S_OK
      || own.Get() != proxy || proxy->QueryInterface(IID_PPV_ARGS(&face)) != S_OK || face.Get() != proxy
      || proxy->QueryInterface(UNWRAPPED, reinterpret_cast<void**>(raw.GetAddressOf())) != S_OK || !raw
      || raw->QueryInterface(IID_PPV_ARGS(&actual)) != S_OK || !actual
      || native->QueryInterface(IID_PPV_ARGS(&expected)) != S_OK || expected.Get() != actual.Get()) return false;
  *identity = candidate;
  return true;
}

}  // namespace renodx::addons::dlss5::bridge::official_dxgi::detail
