// Copyright (C) 2026. SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <cstdint>
#include <type_traits>
#include <utility>

namespace renodx::addons::dlss5::bridge {

// Process-local contract between the x64 add-on and its own DXGI caller.
// Only the attachments that are fixed when a swapchain is created belong
// here. Models, quality, rate, brightness and toggle state stay with their
// existing owners. An attempted attachment is not a successful evaluation.
struct OutputRequest {
  uint32_t video = 0;  // 1/2 = video FIT/ENHANCE, 3 = Present SR
  uint32_t hdr = 0;
  uint32_t fg = 0;     // Zero or one plus the DXGI engine
  uint16_t model = 0;  // Streamline's startup provider
  uint16_t quality = 0;  // Creation-time Frayxel quality
  bool operator==(const OutputRequest&) const = default;

  bool RequiresNewChain(const OutputRequest& next) const noexcept {
    return (next.video && video != next.video) || (next.hdr && !hdr)
        || (next.fg && (fg != next.fg || model != next.model || quality != next.quality));
  }

  uint32_t Flags() const noexcept {
    return video | (hdr << 4) | (fg << 8) | (uint32_t{model} << 16) | (uint32_t{quality} << 24);
  }
};
static_assert(std::is_trivially_copyable_v<OutputRequest> && sizeof(OutputRequest) == 16);

// These identities are borrowed from the Carrier for the lifetime of its
// output. The application queue survives a provider's private display queue.
struct StreamlineOutput {
  HWND window = nullptr;
  IUnknown* queue = nullptr;
  ID3D12Device* device = nullptr;
  uint64_t generation = 0, epoch = 0;

  bool operator==(const StreamlineOutput&) const = default;

  bool Replaces(const StreamlineOutput& previous) const noexcept {
    return window && window == previous.window && queue && queue == previous.queue
        && device && device == previous.device && generation && generation == previous.generation
        && previous.epoch && epoch > previous.epoch;
  }
};

using QueryOutput = BOOL(WINAPI*)(uint32_t, uint32_t, uint32_t, OutputRequest*) noexcept;
using BeginOutput = BOOL(WINAPI*)(uint32_t, const OutputRequest*, IDXGISwapChain3*, ID3D12CommandQueue*) noexcept;
using EndOutput = BOOL(WINAPI*)(IDXGISwapChain3*) noexcept;
using QueryQueueLimit = UINT(WINAPI*)() noexcept;

// This controls the Carrier's waitable application chain. It must not change
// the game's device policy or force an FG provider to rebuild its output.
class OutputQueueLimit {
 public:
  template <class Chain>
  UINT Apply(Chain* chain, UINT limit, bool resized = false) noexcept {
    if (limit != 1 && limit != 2) return observed_;
    if (requested_ == limit && !resized) return observed_;
    if (retire_ && requested_ != limit) return observed_;
    requested_ = limit;
    // A provider can decline the change or expose a different limit. Report
    // only an actual getter result, and keep the existing pacing handle.
    const auto result = chain->SetMaximumFrameLatency(limit);
    UINT value = 0;
    if (chain->GetMaximumFrameLatency(&value) != S_OK || !value || value > 16) value = 0;
    // A live decrease can change the DXGI getter without taking back the
    // extra signal released on increase. Retire it once on this same chain.
    if (result == S_OK && observed_ == 2 && value == 1 && limit == 1) retire_ = true;
    observed_ = value;
    return observed_;
  }

  bool CanPresent(bool ready, uint64_t now) noexcept {
    if (!retire_) return ready;
    if (!resume_at_) {
      if (ready) resume_at_ = now + 50;
      return false;
    }
    // Reuse the existing message/fence wait. Implementations that already
    // reclaimed the signal must still be able to present with the held one.
    if (!ready && now < resume_at_) return false;
    retire_ = false;
    resume_at_ = 0;
    return true;
  }

  DWORD WaitTimeout(uint64_t now, DWORD normal) const noexcept {
    if (!resume_at_ || now + normal <= resume_at_) return normal;
    return now >= resume_at_ ? 0 : static_cast<DWORD>(resume_at_ - now);
  }

 private:
  UINT requested_ = 0;
  UINT observed_ = 0;
  bool retire_ = false;
  uint64_t resume_at_ = 0;
};

// The calls run on the same x64 publisher thread, with the add-on pinned.
// Only a successful Begin grants a reservation. A failed open must retire it.
class OutputTransfer {
 public:
  OutputTransfer(BeginOutput begin, EndOutput end, const OutputRequest& next, IDXGISwapChain3* previous,
                 ID3D12CommandQueue* queue) noexcept
      : end_(begin && end && begin(sizeof(next), &next, previous, queue) ? end : nullptr) {}
  OutputTransfer(const OutputTransfer&) = delete;
  OutputTransfer& operator=(const OutputTransfer&) = delete;
  ~OutputTransfer() { if (end_) end_(nullptr); }
  bool Complete(IDXGISwapChain3* created) noexcept {
    const auto end = std::exchange(end_, nullptr);
    return end && end(created) && created;
  }

 private:
  EndOutput end_;
};

// Coalesce a preset's related changes. Do not repeatedly try to attach a
// rejected provider while its requested configuration remains unchanged.
class OutputChanges {
 public:
  void Bound(OutputRequest request) noexcept {
    bound_ = pending_ = request;
    observed_ = declined_ = false;
  }

  void Completed(OutputRequest request, bool installed) noexcept {
    if (installed) {
      Bound(request);
      return;
    }
    // The former owner has already been torn down. A fallback DXGI chain
    // proves neither the old nor the requested attachments. Suppress only
    // this refusal, so switching back or toggling the request can retry.
    bound_ = {};
    pending_ = request;
    observed_ = false;
    declined_ = true;
  }

  bool Ready(OutputRequest request, uint64_t now) noexcept {
    if (declined_ && pending_ == request) return false;
    declined_ = false;
    if (!bound_.RequiresNewChain(request)) {
      observed_ = false;
      return false;
    }
    if (!observed_ || pending_ != request) {
      pending_ = request;
      observed_ = true;
      changed_at_ = now;
      return false;
    }
    return now - changed_at_ >= 120;
  }

 private:
  OutputRequest bound_, pending_;
  uint64_t changed_at_ = 0;
  bool observed_ = false, declined_ = false;
};
}  // namespace renodx::addons::dlss5::bridge
