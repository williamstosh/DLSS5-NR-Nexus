/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3d12.h>

#include <cstdint>

namespace renodx::addons::dlss5::bridge {

inline constexpr uint32_t SLOT_COUNT = 3;

// Local lease only. The owning device supplies NT handles for external-memory
// import. Neither this view nor the COM interfaces enter the wire format.
struct CaptureSlot {
  ID3D12Resource* texture = nullptr;
  ID3D12Fence* ready = nullptr;
  HANDLE texture_handle = nullptr;
  HANDLE ready_handle = nullptr;
  uint64_t value = 0;
  uint64_t generation = 0;
  uint32_t index = 0;
};

}  // namespace renodx::addons::dlss5::bridge
