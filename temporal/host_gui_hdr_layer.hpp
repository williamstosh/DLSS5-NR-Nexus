/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend {
// Set only when allocating a dedicated, premultiplied, linear BT.709 HUD
// texture. Ordinary FP16 host captures still hold source-domain blend values.
inline constexpr GUID HOST_GUI_LINEAR_SCRGB_DXGI =
    {0x943a7031, 0x93f2, 0x4c5f, {0xab, 0xf8, 0x60, 0x19, 0x21, 0xe6, 0x3b, 0xba}};
inline constexpr uint32_t HOST_GUI_LINEAR_SCRGB_VERSION = 1;

inline bool MarkLinearHdrHostGui(ID3D12Resource* layer) {
  return layer && SUCCEEDED(layer->SetPrivateData(HOST_GUI_LINEAR_SCRGB_DXGI,
      sizeof(HOST_GUI_LINEAR_SCRGB_VERSION), &HOST_GUI_LINEAR_SCRGB_VERSION));
}

inline bool IsLinearHdrHostGui(ID3D12Resource* layer) {
  uint32_t version = 0;
  UINT size = sizeof(version);
  return layer && SUCCEEDED(layer->GetPrivateData(HOST_GUI_LINEAR_SCRGB_DXGI, &size, &version))
      && size == sizeof(version) && version == HOST_GUI_LINEAR_SCRGB_VERSION;
}
}  // namespace renodx::addons::dlss5::temporal_backend
