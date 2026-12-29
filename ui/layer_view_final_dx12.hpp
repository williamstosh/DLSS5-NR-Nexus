/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_final_state.hpp"
#include "layer_view_capture_dx.hpp"
#include "../temporal/fg_ui_composition_dx12.hpp"
#include "../temporal/present_diagnostic_overlay.hpp"
#include <embed/layer_view_final.h>

namespace renodx::addons::dlss5::ui::layer_view {
namespace final_gpu = temporal_backend::fg_ui_composition;

// A display queue consumes the same private diagnostic preview as the GUI.
// It does not return color to any algorithm or request new motion/depth.
class FinalOutputDx12 {
  struct DrawSlot {
    final_gpu::Binding binding;
    std::shared_ptr<const Preview> preview;
  };

 public:
  FinalOutputDx12(HWND window, ID3D12Device* device) : window_(window) { AttachFinalWindow(window_, device); }
  ~FinalOutputDx12() { DetachFinalWindow(window_); }

  bool Record(ID3D12GraphicsCommandList* commands, ID3D12Resource* destination,
              ID3D12CommandQueue* queue, DXGI_COLOR_SPACE_TYPE color_space,
              std::shared_ptr<void>& slot_storage) {
    const auto request = GetRequest();
    auto slot = std::static_pointer_cast<DrawSlot>(slot_storage);
    // The physical copy owner has already retired this slot. Its recorded
    // bindings and preview lease share the very same completion fence.
    if (slot && slot->binding.recorded) {
      if (!slot->binding.RetireCompleted()) return false;
      slot->preview.reset();
    }
    if (request.mode == Mode::OFF) {
      slot_storage.reset();
      return false;
    }
    if (!commands || !destination || !queue) return false;
    ComPtr<ID3D12Device> device;
    if (FAILED(destination->GetDevice(IID_PPV_ARGS(&device)))) return false;
    auto preview = ReadPreview(request.consumer, reinterpret_cast<uintptr_t>(device.Get()), 0);
    if (!preview) preview = ReadPreview(request.consumer, 0, 0);
    if (!preview) {
      if (!FinalGuiInput(window_, request)) display.store(Display::WAITING, std::memory_order_relaxed);
      return false;
    }
    ComPtr<ID3D12Resource> image;
    D3D12_RESOURCE_STATES image_state = D3D12_RESOURCE_STATE_COMMON;
    if (preview->details.api == Api::DX12) {
      auto* source = reinterpret_cast<ID3D12Resource*>(preview->resource);
      ComPtr<ID3D12Device> source_device;
      ComPtr<IUnknown> source_identity, target_identity;
      if (source && SUCCEEDED(source->GetDevice(IID_PPV_ARGS(&source_device)))
          && SUCCEEDED(source_device.As(&source_identity)) && SUCCEEDED(device.As(&target_identity))
          && source_identity == target_identity) {
        image = source;
        image_state = preview->shared_handle ? D3D12_RESOURCE_STATE_COMMON : DIAGNOSTIC_READ;
      }
    }
    // The exact D3D11-first shared preview already created for the GUI can
    // be opened on another D3D12 device on the same adapter, without copying.
    if (!image && preview->shared_handle)
      device->OpenSharedHandle(reinterpret_cast<HANDLE>(preview->shared_handle), IID_PPV_ARGS(&image));
    if (!image) {
      display.store(Display::NO_VIEW, std::memory_order_relaxed);
      return false;
    }
    const auto desc = destination->GetDesc();
    const bool srgb = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                   || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    uint32_t encoding = srgb ? 3u : 0u;
    if (color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) encoding = 1u;
    else if (color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) encoding = 2u;
    auto& compositor = compositors_[desc.Format];
    if (!compositor) {
      auto next = std::make_unique<final_gpu::Compositor>();
      if (next->Initialize(device.Get(), desc.Format,
          {reinterpret_cast<const std::byte*>(__layer_view_final.data()), __layer_view_final.size()}).result
          != final_gpu::Result::READY) return false;
      compositor = std::move(next);
    }
    if (!slot) {
      slot = std::make_shared<DrawSlot>();
      slot_storage = slot;
    }
    if (compositor->PrepareOwnedFfxDescriptors(&slot->binding, image.Get()).result != final_gpu::Result::READY)
      return false;
    const final_gpu::PreviewMapping mapping{
        .opacity = request.mode == Mode::ALL ? request.opacity : 1.f,
        .encoding = encoding, .preserve = FinalPreservedArea(window_)};
    const final_gpu::Frame frame{
        .commands = commands, .destination = destination, .layer = image.Get(),
        .layer_state = image_state, .layer_view_format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .destination_rect = {0, 0, static_cast<uint32_t>(desc.Width), desc.Height},
        .domain = srgb ? final_gpu::BlendDomain::LINEAR_SRGB : final_gpu::BlendDomain::STORED_VALUES,
        .preview = &mapping};
    if (compositor->RecordGeneratedForOwnedFfx(frame, device.Get(), &slot->binding).result
        != final_gpu::Result::RECORDED) return false;
    slot->preview = std::move(preview);
    return true;
  }

  void Submitted(const std::shared_ptr<void>& slot_storage, ID3D12Fence* fence, uint64_t value) {
    if (auto slot = std::static_pointer_cast<DrawSlot>(slot_storage); slot && slot->preview
        && slot->binding.CommitSubmitted(fence, value)) PublishFinalDisplay(window_, *slot->preview);
  }

  static void RetireSlot(std::shared_ptr<void>& storage) noexcept {
    if (auto slot = std::static_pointer_cast<DrawSlot>(storage)) {
      if (slot->binding.recorded && !slot->binding.RetireCompleted()) return;
      slot->preview.reset();
      if (GetRequest().mode == Mode::OFF) storage.reset();
    }
  }
  static void DiscardSlot(std::shared_ptr<void>& storage) noexcept {
    if (auto slot = std::static_pointer_cast<DrawSlot>(storage)) {
      slot->binding.DiscardRecording();
      slot->preview.reset();
    }
  }
  static temporal_backend::PresentDiagnosticOverlay Create(IDXGISwapChain4* chain) noexcept {
    try {
      HWND window = nullptr;
      if (!chain || FAILED(chain->GetHwnd(&window)) || !window) return {};
      ComPtr<ID3D12Device> device;
      if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))) return {};
      auto owner = std::make_shared<FinalOutputDx12>(window, device.Get());
      return {.context = owner,
              .active = +[](void*) noexcept { return GetRequest().mode != Mode::OFF; },
              .idle = +[](void* context) noexcept { static_cast<FinalOutputDx12*>(context)->compositors_.clear(); },
              .record = +[](void* context, ID3D12GraphicsCommandList* commands, ID3D12Resource* dest,
                            ID3D12CommandQueue* queue, DXGI_COLOR_SPACE_TYPE space, std::shared_ptr<void>& slot) noexcept {
                try { return static_cast<FinalOutputDx12*>(context)->Record(commands, dest, queue, space, slot); }
                catch (...) { return false; }
              },
              .submitted = +[](void* context, const std::shared_ptr<void>& slot, ID3D12Fence* fence, uint64_t value) noexcept {
                try { static_cast<FinalOutputDx12*>(context)->Submitted(slot, fence, value); }
                catch (...) {}
              }, .retired = &RetireSlot, .discarded = &DiscardSlot};
    } catch (...) { return {}; }
  }

 private:
  HWND window_;
  std::unordered_map<DXGI_FORMAT, std::unique_ptr<final_gpu::Compositor>> compositors_;
};

}  // namespace renodx::addons::dlss5::ui::layer_view
