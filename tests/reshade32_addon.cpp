/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>

#include <cstdint>
#include <cstdio>

#include <reshade.hpp>

namespace {
bool OnCreateDevice(reshade::api::device_api api, uint32_t& version) {
  std::printf("create api=%x version=%x\n", static_cast<unsigned>(api), version);
  if (api != reshade::api::device_api::d3d9 || version != 0x9000
      || !GetEnvironmentVariableW(L"NR_TEST_REQUEST_9EX", nullptr, 0)) return false;
  version = 0x9001;
  return true;
}
}  // namespace

extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE host) {
  if (!reshade::register_addon(module, host)) return false;
  reshade::register_event<reshade::addon_event::create_device>(OnCreateDevice);
  std::printf("registered addon32 sdk=%d\n", RESHADE_API_VERSION);
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE host) {
  reshade::unregister_event<reshade::addon_event::create_device>(OnCreateDevice);
  reshade::unregister_addon(module, host);
  std::puts("unregistered addon32");
}
