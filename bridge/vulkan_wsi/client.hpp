/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "contract.hpp"

#include <bit>

namespace renodx::addons::dlss5::bridge::vulkan_wsi {

inline bool official_host = false;
inline constexpr auto MODULE_NAME = (sizeof(void*) == 8 ? L"nexus-vulkan-wsi64.dll" : L"nexus-vulkan-wsi32.dll");

inline void UseOfficialHost(HMODULE host) noexcept {
  // The older bundled layer has its own HDR/FSE contract. Never publish a
  // second policy for it, even if this layer was also enabled by the loader.
  official_host = host && !GetProcAddress(host, "ReShadeNexusSetFullscreenPolicyV1");
}

// The Vulkan loader owns this DLL until after the live device and its
// swapchains are destroyed. Resolve only inside that interval. Do not load a
// DLL from disk or keep a process-wide function pointer past instance teardown.
inline HMODULE Module() noexcept {
  return official_host ? GetModuleHandleW(MODULE_NAME) : nullptr;
}

// An asynchronous snapshot can arrive outside a device callback. Borrow
// the already loaded layer only for this notification, including detach.
inline void BindSceneRules(HMODULE frontend, bool ready) noexcept {
  HMODULE module = nullptr;
  if (!official_host || !frontend || !GetModuleHandleExW(0, MODULE_NAME, &module)) return;
  using Bind = void(WINAPI*)(HMODULE, BOOL) noexcept;
  if (const auto bind = std::bit_cast<Bind>(GetProcAddress(module, "NRNexusVulkanBindSceneRulesV1"))) {
    bind(frontend, ready);
  }
  FreeLibrary(module);
}

inline Query Resolve() noexcept {
  const auto module = Module();
  return module ? std::bit_cast<Query>(GetProcAddress(module, "NRNexusVulkanWsiV1")) : nullptr;
}

template <typename Chain>
inline Request Inspect(Chain* chain) noexcept {
  Request request{};
  request.device = chain->get_device()->get_native();
  request.chain = chain->get_native();
  request.window = HandleToULong(static_cast<HWND>(chain->get_hwnd()));
  return request;
}

}  // namespace renodx::addons::dlss5::bridge::vulkan_wsi
