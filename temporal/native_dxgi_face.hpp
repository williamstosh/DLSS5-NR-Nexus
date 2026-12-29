/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if __has_include(<utils/directx.hpp>)
#include <utils/directx.hpp>
#else
#include "../../../utils/directx.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend {

// Streamline documents this COM query specifically for third-party SDKs
// which receive its proxies (Programming Guide 搂5.3). It queries the actual
// object, not a guessed game/private interposer module. The returned base is
// borrowed here from the caller's still-live face.
inline IUnknown* NativeFace(IUnknown* object) noexcept {
  static constexpr GUID streamline_base = {
      0xADEC44E2, 0x61F0, 0x45C3, {0xAD, 0x9F, 0x1B, 0x37, 0x37, 0x92, 0x84, 0xFF}};
  if (!object) return nullptr;
  for (;;) {
    auto* original = object;
    renodx::utils::directx::NativeFromReShadeProxy(&object);
    IUnknown* base = nullptr;
    if (SUCCEEDED(object->QueryInterface(streamline_base, reinterpret_cast<void**>(&base))) && base) {
      object = base;
      base->Release();
    }
    if (object == original) return object;
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend
