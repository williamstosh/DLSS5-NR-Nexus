/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_consumed.hpp"
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <unordered_map>

namespace renodx::addons::dlss5::ui::layer_view {

enum class Display : uint8_t { OFF, WAITING, SHOWN, NO_VIEW, NO_FENCE, STALE };
inline std::atomic<Display> display{Display::OFF};

struct FinalVkImage {
  std::shared_ptr<const Preview> preview;
  std::shared_ptr<void> lease, fence_lease;
  uintptr_t device = 0;
  uint64_t view = 0, fence = 0, completion = 0;
};

// A Vulkan producer's private, exported thumbnail may be read on the actual
// D3D12 output. The transfer owns both its producer and physical writer leases.
struct FinalDx12Image {
  std::shared_ptr<const Preview> preview;
  Microsoft::WRL::ComPtr<ID3D12Resource> image;
  std::shared_ptr<void> transport;
  bool (*record)(void*, ID3D12GraphicsCommandList*, ID3D12CommandQueue*) noexcept = nullptr;
  void (*submitted)(void*, ID3D12Fence*, uint64_t) noexcept = nullptr;
};

struct FinalWindow {
  unsigned writers = 0, vk_writers = 0;
  std::shared_ptr<const FinalVkImage> vk_image;
  std::shared_ptr<const FinalDx12Image> dx12_image;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  std::array<float, 4> preserve{};
  std::optional<Details> details;
  uint64_t generation = 0;
};

inline std::mutex final_window_mutex;
inline std::unordered_map<HWND, FinalWindow> final_windows;
inline std::atomic<HWND> final_gui_window{nullptr};

inline void AttachFinalWindow(HWND window, ID3D12Device* device) {
  std::lock_guard lock(final_window_mutex);
  auto& output = final_windows[window];
  ++output.writers;
  output.device = device;
}
inline void DetachFinalWindow(HWND window) {
  std::lock_guard lock(final_window_mutex);
  if (auto it = final_windows.find(window); it != final_windows.end() && --it->second.writers == 0) {
    final_windows.erase(it);
    auto selected = window;
    final_gui_window.compare_exchange_strong(selected, nullptr);
  }
}
inline void AttachFinalVkWindow(HWND window) {
  std::lock_guard lock(final_window_mutex);
  auto& output = final_windows[window];
  ++output.writers;
  ++output.vk_writers;
}
inline void DetachFinalVkWindow(HWND window) {
  std::shared_ptr<const FinalVkImage> retired;
  {
    std::lock_guard lock(final_window_mutex);
    if (auto it = final_windows.find(window); it != final_windows.end() && it->second.vk_writers) {
      if (--it->second.vk_writers == 0) retired = std::move(it->second.vk_image);
    }
  }
  DetachFinalWindow(window);
}
inline bool HasFinalVkWindow(HWND window) {
  std::lock_guard lock(final_window_mutex);
  const auto it = final_windows.find(window);
  return it != final_windows.end() && it->second.vk_writers != 0;
}
inline void PublishFinalVkImage(HWND window, std::shared_ptr<const FinalVkImage> image) {
  std::shared_ptr<const FinalVkImage> prior;
  {
    std::lock_guard lock(final_window_mutex);
    if (auto it = final_windows.find(window); it != final_windows.end() && it->second.vk_writers) {
      prior = std::exchange(it->second.vk_image, std::move(image));
    }
  }
}
inline std::shared_ptr<const FinalVkImage> ReadFinalVkImage(HWND window, const Request& request, uintptr_t device) {
  if (const auto input = ReadDetails(request.consumer); input && input->color_only) return {};
  std::lock_guard lock(final_window_mutex);
  const auto found = final_windows.find(window);
  if (found == final_windows.end()) return {};
  const auto& image = found->second.vk_image;
  if (!image || image->device != device || image->preview->request.generation != request.generation
      || image->preview->request.consumer != request.consumer) return {};
  return image;
}
inline void PublishFinalDx12Image(HWND window, std::shared_ptr<const FinalDx12Image> image) {
  std::shared_ptr<const FinalDx12Image> prior;
  {
    std::lock_guard lock(final_window_mutex);
    if (auto it = final_windows.find(window); it != final_windows.end() && it->second.device) {
      prior = std::exchange(it->second.dx12_image, std::move(image));
    }
  }
}
inline std::shared_ptr<const FinalDx12Image> ReadFinalDx12Image(HWND window, const Request& request) {
  if (const auto input = ReadDetails(request.consumer); input && input->color_only) return {};
  std::lock_guard lock(final_window_mutex);
  const auto found = final_windows.find(window);
  if (found == final_windows.end()) return {};
  const auto& image = found->second.dx12_image;
  if (!image || image->preview->request.generation != request.generation
      || image->preview->request.consumer != request.consumer) return {};
  return image;
}
inline bool HasFinalWindow(HWND window) {
  std::lock_guard lock(final_window_mutex);
  return final_windows.contains(window);
}
inline bool UpdateFinalWindow(HWND window, std::array<float, 4> preserve) {
  std::lock_guard lock(final_window_mutex);
  if (auto it = final_windows.find(window); it != final_windows.end()) {
    it->second.preserve = preserve;
    final_gui_window.store(window, std::memory_order_release);
    return true;
  }
  return false;
}
inline Microsoft::WRL::ComPtr<ID3D12Device> ReadFinalGuiDevice() {
  const auto window = final_gui_window.load(std::memory_order_acquire);
  if (!window) return {};
  std::lock_guard lock(final_window_mutex);
  if (const auto it = final_windows.find(window); it != final_windows.end()) return it->second.device;
  return {};
}
inline std::array<float, 4> FinalPreservedArea(HWND window) {
  std::lock_guard lock(final_window_mutex);
  if (auto it = final_windows.find(window); it != final_windows.end()) return it->second.preserve;
  return {};
}
inline std::optional<Details> FinalGuiInput(HWND window, const Request& request) {
  if (const auto input = ReadDetails(request.consumer); input && input->color_only) return {};
  std::lock_guard lock(final_window_mutex);
  if (const auto it = final_windows.find(window); it != final_windows.end()
      && it->second.generation == request.generation && it->second.details
      && it->second.details->consumer == request.consumer) return it->second.details;
  return {};
}
inline void PublishFinalDisplay(HWND window, const Preview& preview) {
  const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  std::lock_guard lock(final_window_mutex);
  if (const auto it = final_windows.find(window); it != final_windows.end()) {
    it->second.details = preview.details;
    it->second.generation = preview.request.generation;
    display.store(preview.details.observed_ns && now - preview.details.observed_ns > 250'000'000LL
        ? Display::STALE : Display::SHOWN, std::memory_order_relaxed);
  }
}

}  // namespace renodx::addons::dlss5::ui::layer_view
