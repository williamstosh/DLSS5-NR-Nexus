/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include <d3d12.h>
#include <dxgi1_6.h>
#include <memory>
#include <atomic>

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

// Optional companion ABI: opaque state and callbacks live in the add-on that
// owns the diagnostic previews. The SDK's physical writer supplies its real
// swapchain and presentation queue, not a virtual model input.
struct PhysicalDiagnosticObserverDx12 {
  void* (*create)(IDXGISwapChain4*, ID3D12CommandQueue*) noexcept;
  void (*draw)(void*, DXGI_COLOR_SPACE_TYPE) noexcept;
  void (*resize)(void*) noexcept;
  void (*destroy)(void*) noexcept;
};
using SetPhysicalDiagnosticObserverDx12 = void (*)(const PhysicalDiagnosticObserverDx12*) noexcept;
inline std::atomic<const PhysicalDiagnosticObserverDx12*> physical_diagnostic_observer{nullptr};

// Private SDK outputs that must retain their original COM identity. Registration
// lives for the actual writer's lifetime; the existing native DXGI hook draws it.
struct NativePhysicalDiagnosticObserverDx12 {
  std::shared_ptr<void> (*attach)(IDXGISwapChain4*, ID3D12CommandQueue*) noexcept;
  void (*color)(HWND, DXGI_COLOR_SPACE_TYPE) noexcept;
  void (*resize)(HWND) noexcept;
};
using SetNativePhysicalDiagnosticObserverDx12 = void (*)(const NativePhysicalDiagnosticObserverDx12*) noexcept;
inline std::atomic<const NativePhysicalDiagnosticObserverDx12*> native_physical_diagnostic_observer{nullptr};
using NativePhysicalDiagnosticInstall = bool (*)(IDXGISwapChain*) noexcept;
using NativePhysicalDiagnosticDraw = bool (*)(IDXGISwapChain*) noexcept;
inline std::atomic<NativePhysicalDiagnosticInstall> native_physical_diagnostic_install{nullptr};
inline std::atomic<NativePhysicalDiagnosticDraw> native_physical_diagnostic_draw{nullptr};

}  // namespace renodx::addons::dlss5::temporal_backend
