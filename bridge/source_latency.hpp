/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <charconv>
#include <optional>
#include <string_view>
#include <utility>

namespace renodx::addons::dlss5::bridge {

// Device latency affects every non-waitable chain on the source device.
// The frontend serializes ownership changes with its swap-chain registry.
class SourceLatency {
 public:
  struct Observation {
    HRESULT result = S_FALSE;
    UINT original = 0;
    UINT observed = 0;
  };

  SourceLatency() = default;
  SourceLatency(const SourceLatency&) = delete;
  SourceLatency& operator=(const SourceLatency&) = delete;
  ~SourceLatency() { Restore(); }

  static UINT Parse(std::string_view text) noexcept {
    // ReShade includes the element terminator when reading its INI array.
    if (!text.empty() && text.back() == '\0') text.remove_suffix(1);
    if (text.empty()) return 0;
    UINT value = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end && value <= 16 ? value : 0;
  }

  void SharedDevice() noexcept {
    blocked_ = true;
    Restore();
  }

  void Restore() noexcept {
    if (!device_) return;
    UINT current = 0;
    if (device_->GetMaximumFrameLatency(&current) != S_OK || current != written_) {
      // The game or another component may have changed the policy since
      // our write. Never restore blindly or compete with the new owner.
      blocked_ = true;
    } else if (device_->SetMaximumFrameLatency(original_) != S_OK) {
      blocked_ = true;
    }
    device_.Reset();
  }

  template <class Swapchain>
  std::optional<Observation> Apply(Swapchain* chain, UINT limit) noexcept {
    if (!chain || !limit || limit > 16 || blocked_ || device_) return {};
    // Probe once for this chain, including unsupported DXGI 1.0 devices.
    // A read-back mismatch must not become a write on every Present.
    blocked_ = true;
    DXGI_SWAP_CHAIN_DESC desc{};
    HRESULT hr = chain->GetDesc(&desc);
    if (hr != S_OK) return Observation{hr};
    if (desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) return Observation{DXGI_ERROR_UNSUPPORTED};

    Microsoft::WRL::ComPtr<IDXGIDevice1> source;
    hr = chain->GetDevice(IID_PPV_ARGS(&source));
    if (hr != S_OK) return Observation{hr};
    UINT current = 0;
    hr = source->GetMaximumFrameLatency(&current);
    if (hr != S_OK) return Observation{hr};
    if (!current || current > 16) return Observation{E_UNEXPECTED, current};
    if (current <= limit) return Observation{S_FALSE, current, current};
    hr = source->SetMaximumFrameLatency(limit);
    if (hr != S_OK) return Observation{hr, current};
    device_ = std::move(source);
    original_ = current;
    written_ = limit;
    UINT actual = 0;
    hr = device_->GetMaximumFrameLatency(&actual);
    if (hr != S_OK) {
      Restore();
      return Observation{hr, current};
    }
    if (actual != limit) {
      device_.Reset();
      return Observation{S_FALSE, current, actual};
    }
    blocked_ = false;
    return Observation{S_OK, current, actual};
  }

 private:
  Microsoft::WRL::ComPtr<IDXGIDevice1> device_;
  UINT original_ = 0;
  UINT written_ = 0;
  bool blocked_ = false;
};

}  // namespace renodx::addons::dlss5::bridge
