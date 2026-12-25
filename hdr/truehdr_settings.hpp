/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <cstdint>

#include <nvsdk_ngx.h>

namespace renodx::addons::dlss5::hdr::truehdr {

struct Settings {
  uint32_t contrast = 100;
  uint32_t saturation = 100;
  uint32_t middle_gray = 43;
  uint32_t peak_nits = 1000;

  static constexpr Settings FromPaperWhite(uint32_t contrast, uint32_t saturation, uint32_t paper_white_nits,
                                           uint32_t peak_nits) noexcept {
    // At neutral contrast the SDK anchors its gray near SDR code 128.
    // Code 118 (18% linear) measures ~0.85 times that value in scRGB.
    const auto middle_gray = (static_cast<uint64_t>(paper_white_nits) * 21u + 50u) / 100u;
    return {.contrast = (std::min)(contrast, 200u),
            .saturation = (std::min)(saturation, 200u),
            .middle_gray = static_cast<uint32_t>(std::clamp<uint64_t>(middle_gray, 10, 100)),
            .peak_nits = std::clamp(peak_nits, 400u, 2000u)};
  }

  constexpr bool Valid() const noexcept {
    return contrast <= 200 && saturation <= 200 && middle_gray >= 10 && middle_gray <= 100
        && peak_nits >= 400 && peak_nits <= 2000;
  }

  // Feature 14 uses absolute, exclusive bottom-right coordinates rather
  // than the Rect.W/Rect.H keys that Feature 16 consumes.
  void Bind(NVSDK_NGX_Parameter* parameters, uint32_t width, uint32_t height) const {
    parameters->Set("TrueHDR.InLeft", 0u);
    parameters->Set("TrueHDR.InTop", 0u);
    parameters->Set("TrueHDR.InRight", width);
    parameters->Set("TrueHDR.InBottom", height);
    parameters->Set("TrueHDR.OutLeft", 0u);
    parameters->Set("TrueHDR.OutTop", 0u);
    parameters->Set("TrueHDR.OutRight", width);
    parameters->Set("TrueHDR.OutBottom", height);
    parameters->Set("TrueHDR.Contrast", contrast);
    parameters->Set("TrueHDR.Saturation", saturation);
    parameters->Set("TrueHDR.MiddleGray", middle_gray);
    parameters->Set("TrueHDR.MaxLuminance", peak_nits);
  }
};

}  // namespace renodx::addons::dlss5::hdr::truehdr
