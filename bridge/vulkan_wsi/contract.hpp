/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstdint>
#include <type_traits>

namespace renodx::addons::dlss5::bridge::vulkan_wsi {

// One call within the source process. Never retain a caller address. VkSwapchainKHR
// is 64 bits even on Win32. No loader or add-on object crosses the module boundary.
struct Request {
  enum class Action : uint32_t { POLICY, INSPECT, METADATA };
  enum Flag : uint32_t { FSE = 1, INTENT = 2, APPLIED = 4, ACQUIRED = 8, BLOCKED = 16, PQ = 32, HDR = 64 };
  Action action = Action::INSPECT;
  uint32_t window = 0;
  uint64_t device = 0;
  uint64_t chain = 0;
  uint64_t generation = 0;
  uint32_t frontend = 0;
  uint32_t mode = 0;
  uint32_t flags = 0;
  uint32_t requested = 0;
  uint32_t effective = 0;
  int32_t result = 0;
  float metadata[12]{};  // VkHdrMetadataEXT from displayPrimaryRed through maxFrameAverageLightLevel
};
static_assert(sizeof(Request) == 104 && std::is_trivially_copyable_v<Request>);
using Query = BOOL(WINAPI*)(Request*, uint32_t);

// In-process only. The layer retains the buffer until both its recording
// and the source's consumer lease retire. No CRT objects cross the DLL ABI.
struct DepthRequest {
  enum class Action : uint32_t { SEAL, RELEASE };
  Action action = Action::SEAL;
  uint32_t needed = 0;
  uint64_t device = 0, chain = 0, queue = 0;
  uint32_t index = 0, width = 0, height = 0;
  uint32_t format = 0, row_bytes = 0, reversed = 0;
  uint64_t buffer = 0, generation = 0, lease = 0;
};
static_assert(sizeof(DepthRequest) == 80 && std::is_trivially_copyable_v<DepthRequest>);
using DepthQuery = BOOL(WINAPI*)(DepthRequest*, uint32_t);

}  // namespace renodx::addons::dlss5::bridge::vulkan_wsi
