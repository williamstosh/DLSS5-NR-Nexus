/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include <d3d12.h>
#include <dxgi1_6.h>
#include <memory>

namespace renodx::addons::dlss5::temporal_backend {

// Optional observer of the actual physical writer. A failed diagnostic never
// changes delivery, model input, timing ownership or the Present result.
// Each slot is released only after the real writer has retired that recording.
struct PresentDiagnosticOverlay {
  std::shared_ptr<void> context;
  bool (*active)(void*) noexcept = nullptr;
  void (*idle)(void*) noexcept = nullptr;
  bool (*record)(void*, ID3D12GraphicsCommandList*, ID3D12Resource*,
                 ID3D12CommandQueue*, DXGI_COLOR_SPACE_TYPE, std::shared_ptr<void>&) noexcept = nullptr;
  void (*submitted)(void*, const std::shared_ptr<void>&, ID3D12Fence*, uint64_t) noexcept = nullptr;
  void (*retired)(std::shared_ptr<void>&) noexcept = nullptr;
  void (*discarded)(std::shared_ptr<void>&) noexcept = nullptr;
};
using CreatePresentDiagnosticOverlay = PresentDiagnosticOverlay (*)(IDXGISwapChain4*) noexcept;

}  // namespace renodx::addons::dlss5::temporal_backend
