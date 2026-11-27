/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <cstdint>

using Enable = int32_t (*)(void*, uint32_t);

// Kept in a separate test DLL: the public SDK receives this actual module as
// its caller, not the module containing the observer or its forwarding code.
extern "C" __declspec(dllexport) __declspec(noinline) int32_t
InvokeSdkEnable(Enable function, void* context, uint32_t enabled) {
  const auto result = function(context, enabled);
  volatile int32_t exact = result;
  return exact;
}
