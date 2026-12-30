/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_1.h>

namespace renodx::addons::dlss5::dx11_context_state {

// D3D11.1 context-state threading flags must match the owning device.
// A single-threaded game's original immediate context is still valid here.
inline UINT Flags(ID3D11Device* device) noexcept {
  return (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)
      ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0;
}

}  // namespace renodx::addons::dlss5::dx11_context_state
