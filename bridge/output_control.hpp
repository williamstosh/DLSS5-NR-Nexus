/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <dxgi1_6.h>
#include <wrl/client.h>

namespace renodx::addons::dlss5::bridge {

// Query only ReShade's immediate base (IID_UnwrappedObject). A Nexus or
// provider-owned chain below ReShade must still arbitrate its own output.
// Keep the returned reference until the end of the control transaction.
struct OutputControl {
  Microsoft::WRL::ComPtr<IDXGISwapChain4> chain;
  bool unwrapped = false;

  HRESULT Resolve(IDXGISwapChain3* outer) noexcept {
    constexpr GUID iid{0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
    Microsoft::WRL::ComPtr<IUnknown> base;
    const auto hr = outer->QueryInterface(iid, reinterpret_cast<void**>(base.GetAddressOf()));
    if (hr == E_NOINTERFACE) return outer->QueryInterface(IID_PPV_ARGS(&chain));
    if (hr != S_OK || !base || base.Get() == outer) return FAILED(hr) ? hr : E_UNEXPECTED;
    unwrapped = true;
    return base.As(&chain);
  }
};

}  // namespace renodx::addons::dlss5::bridge
