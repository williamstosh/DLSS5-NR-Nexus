/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_capture_dx.hpp"

namespace renodx::addons::dlss5::ui::layer_view {

// One capture on an existing owner-controlled list. The original producer
// marks the same list submitted or discarded and publishes only after the
// real SDK receipt. No new fence, submit, wait or game resource is required.
struct OwnedGuideCapture {
  struct Completion {
    ComPtr<ID3D12Fence> fence;
    std::atomic_uint64_t value{0};
    std::atomic_bool submitted{false}, abandoned{false}, accepted{false};
    bool Ordered(uintptr_t owner_fence) const noexcept {
      return fence && owner_fence == reinterpret_cast<uintptr_t>(fence.Get())
          && submitted.load(std::memory_order_acquire) && accepted.load(std::memory_order_acquire)
          && value.load(std::memory_order_acquire) != 0;
    }
  };
  Details details;
  std::shared_ptr<Completion> completion;
  std::shared_ptr<const Preview> preview;

  void Record(CaptureDx12& capture, ID3D12GraphicsCommandList* commands, Details inputs,
              Inputs view, NativeBindingsDx12 resources,
              const std::array<D3D12_RESOURCE_STATES, 3>& states, ID3D12Fence* fence,
              bool ordered_history_owner = false) noexcept {
    if (!ObserveWanted(inputs.consumer)) return;
    try {
      Abandon();
      details = inputs;
      StampDetails(details);
      if (!Wanted(inputs.consumer) || !commands || !fence) return;
      completion = std::make_shared<Completion>();
      completion->fence = fence;
      const auto signal = completion;
      Ready ready = [signal](uintptr_t) {
        const auto target = signal->value.load(std::memory_order_acquire);
        const auto done = signal->fence->GetCompletedValue();
        return signal->accepted.load(std::memory_order_acquire) && target && done != UINT64_MAX && done >= target;
      };
      Retired retired = [signal] {
        if (signal->abandoned.load(std::memory_order_acquire) && !signal->submitted.load(std::memory_order_acquire)) return true;
        const auto value = signal->value.load(std::memory_order_acquire);
        return value && signal->fence->GetCompletedValue() >= value;
      };
      Ready ordered_read;
      if (ordered_history_owner) ordered_read = [signal](uintptr_t owner_fence) { return signal->Ordered(owner_fence); };
      capture.Record(commands, details, view, resources, states, std::move(ready), std::move(retired), false, &preview,
                     ordered_history_owner ? fence : nullptr, std::move(ordered_read));
    } catch (...) {}
  }
  void Submitted() noexcept {
    if (completion) completion->submitted.store(true, std::memory_order_release);
  }
  void Signaled(uint64_t value) noexcept {
    if (completion) completion->value.store(value, std::memory_order_release);
  }
  void Accept(bool reset) noexcept {
    if (!details.frame_serial) return;
    try {
      details.reset = reset;
      PublishDetails(details);
      if (completion) completion->accepted.store(true, std::memory_order_release);
      if (preview) {
        // The accepted API may add its own genuine reset after preparation.
        auto accepted = std::make_shared<Preview>(*preview);
        accepted->details = details;
        PublishPreview(std::move(accepted));
      }
    } catch (...) {}
  }
  void Abandon() noexcept {
    if (completion) completion->abandoned.store(true, std::memory_order_release);
    preview.reset();
    completion.reset();
    details = {};
  }
  ~OwnedGuideCapture() { Abandon(); }
};

inline PlaneDetails Dx12Plane(ID3D12Resource* texture, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              Origin origin = Origin::UNKNOWN) {
  return {reinterpret_cast<uintptr_t>(texture), texture ? static_cast<uint32_t>(texture->GetDesc().Format) : 0u,
      {.x = x, .y = y, .width = w, .height = h}, origin};
}
inline NativePlaneDx12 Dx12Read(const PlaneDetails& plane, bool depth = false) {
  return {reinterpret_cast<ID3D12Resource*>(plane.resource), FloatView(static_cast<DXGI_FORMAT>(plane.format), depth)};
}
inline Encoding OutputEncoding(DXGI_COLOR_SPACE_TYPE space) noexcept {
  if (space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) return Encoding::HDR10;
  if (space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) return Encoding::SCRGB;
  return Encoding::SDR;
}
inline void PublishColorOnlyDx12(uintptr_t device, uintptr_t context, ID3D12Resource* base,
                                 uint64_t epoch, uint64_t sequence, bool reset,
                                 uint32_t width = 0, uint32_t height = 0) noexcept {
  if (!ObserveWanted(Reader::FG)) return;
  try {
    if (base && (!width || !height)) {
      const auto desc = base->GetDesc();
      width = static_cast<uint32_t>(desc.Width); height = desc.Height;
    }
    PublishDetails({.api = Api::DX12, .consumer = Reader::FG, .device = device, .context = context,
        .color = reinterpret_cast<uintptr_t>(base), .epoch = epoch, .sequence = sequence, .reset = reset,
        .render_width = width, .render_height = height, .output_width = width, .output_height = height, .color_only = true});
  } catch (...) {}
}
} // namespace renodx::addons::dlss5::ui::layer_view
