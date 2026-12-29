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

struct FinalWindow {
  unsigned writers = 0;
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
