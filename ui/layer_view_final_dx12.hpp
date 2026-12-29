/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_final_state.hpp"
#include "layer_view_capture_dx.hpp"
#include "../temporal/fg_ui_composition_dx12.hpp"
#include "../temporal/present_diagnostic_overlay.hpp"
#include "../temporal/native_dxgi_face.hpp"
#include <embed/layer_view_final.h>
#include <algorithm>
#include <array>
#include <mutex>
#include <vector>

namespace renodx::addons::dlss5::ui::layer_view {
namespace final_gpu = temporal_backend::fg_ui_composition;

// A display queue consumes the same private diagnostic preview as the GUI.
// It does not return color to any algorithm or request new motion/depth.
class FinalOutputDx12 {
  struct DrawSlot {
    final_gpu::Binding binding;
    std::shared_ptr<const Preview> preview;
    std::shared_ptr<const FinalDx12Image> exported;
  };

 public:
  FinalOutputDx12(HWND window, ID3D12Device* device, bool physical_native)
      : window_(window), physical_device_(physical_native ? device : nullptr) {
    AttachFinalWindow(window_, device);
  }
  ~FinalOutputDx12() { DetachFinalWindow(window_); }

  bool Record(ID3D12GraphicsCommandList* commands, ID3D12Resource* destination,
              ID3D12CommandQueue* queue, DXGI_COLOR_SPACE_TYPE color_space,
              std::shared_ptr<void>& slot_storage) {
    const auto request = GetRequest();
    auto slot = std::static_pointer_cast<DrawSlot>(slot_storage);
    // The physical copy owner has already retired this slot. Its recorded
    // bindings and preview lease share the very same completion fence.
    if (slot) {
      if (slot->binding.recorded && !slot->binding.RetireCompleted()) return false;
      slot->preview.reset();
      slot->exported.reset();
    }
    if (request.mode == Mode::OFF) {
      slot_storage.reset();
      return false;
    }
    if (!commands || !destination || !queue) return false;
    // The private physical writer creates its command list and every
    // descriptor on the physical queue's native device. SDK swapchain
    // GetDevice can expose a different COM face of that same device.
    ComPtr<ID3D12Device> device = physical_device_;
    if (!device && FAILED(destination->GetDevice(IID_PPV_ARGS(&device)))) return false;
    const auto recording_image = [&](ID3D12Resource* resource) {
      return physical_device_ ? static_cast<ID3D12Resource*>(temporal_backend::NativeFace(resource)) : resource;
    };
    const auto same_recording_device = [&](ID3D12Device* source) {
      if (physical_device_) {
        source = static_cast<ID3D12Device*>(temporal_backend::NativeFace(source));
      }
      ComPtr<IUnknown> source_identity, target_identity;
      return SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(&source_identity)))
          && SUCCEEDED(device.As(&target_identity)) && source_identity == target_identity;
    };
    auto preview = ReadPreview(request.consumer, reinterpret_cast<uintptr_t>(device.Get()), 0);
    if (!preview) preview = ReadPreview(request.consumer, 0, 0);
    auto exported = ReadFinalDx12Image(window_, request);
    if (exported && (!preview || preview->details.api == Api::VULKAN
        || exported->preview->details.frame_serial >= preview->details.frame_serial)) preview = exported->preview;
    if (!preview) {
      if (!FinalGuiInput(window_, request)) display.store(Display::WAITING, std::memory_order_relaxed);
      return false;
    }
    ComPtr<ID3D12Resource> image;
    D3D12_RESOURCE_STATES image_state = D3D12_RESOURCE_STATE_COMMON;
    if (preview->details.api == Api::DX12) {
      auto* source = recording_image(reinterpret_cast<ID3D12Resource*>(preview->resource));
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
    if (!image && exported && exported->preview == preview) {
      ComPtr<ID3D12Device> source_device;
      ComPtr<IUnknown> source_identity, target_identity;
      auto* source = recording_image(exported->image.Get());
      if (SUCCEEDED(source->GetDevice(IID_PPV_ARGS(&source_device)))
          && SUCCEEDED(source_device.As(&source_identity)) && SUCCEEDED(device.As(&target_identity))
          && source_identity == target_identity) {
        image = source;
        image_state = DIAGNOSTIC_READ;
      }
    }
    if (!image || !exported || image.Get() != recording_image(exported->image.Get())) exported.reset();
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
    // Keep the source transfer even if a later diagnostic-only draw refuses
    // the target: a shared physical writer may still execute the copy list.
    slot->exported = exported;
    if (exported && !exported->record(exported->transport.get(), commands, queue)) return false;
    if (compositor->RecordGeneratedForOwnedFfx(frame, device.Get(), &slot->binding).result
        != final_gpu::Result::RECORDED) return false;
    slot->preview = std::move(preview);
    return true;
  }

  void Submitted(const std::shared_ptr<void>& slot_storage, ID3D12Fence* fence, uint64_t value) {
    if (auto slot = std::static_pointer_cast<DrawSlot>(slot_storage); slot && slot->preview
        && slot->binding.CommitSubmitted(fence, value)) {
      if (slot->exported) slot->exported->submitted(slot->exported->transport.get(), fence, value);
      PublishFinalDisplay(window_, *slot->preview);
    }
  }

  static void RetireSlot(std::shared_ptr<void>& storage) noexcept {
    if (auto slot = std::static_pointer_cast<DrawSlot>(storage)) {
      if (slot->binding.recorded && !slot->binding.RetireCompleted()) return;
      slot->preview.reset();
      slot->exported.reset();
      if (GetRequest().mode == Mode::OFF) storage.reset();
    }
  }
  static void DiscardSlot(std::shared_ptr<void>& storage) noexcept {
    if (auto slot = std::static_pointer_cast<DrawSlot>(storage)) {
      slot->binding.DiscardRecording();
      slot->preview.reset();
      slot->exported.reset();
    }
  }
  static temporal_backend::PresentDiagnosticOverlay CreateForDevice(IDXGISwapChain4* chain,
                                                                    ID3D12Device* physical_device) noexcept {
    try {
      HWND window = nullptr;
      if (!chain || FAILED(chain->GetHwnd(&window)) || !window) return {};
      ComPtr<ID3D12Device> device = physical_device;
      if (!device && FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))) return {};
      auto owner = std::make_shared<FinalOutputDx12>(window, device.Get(), physical_device != nullptr);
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

  static temporal_backend::PresentDiagnosticOverlay Create(IDXGISwapChain4* chain) noexcept {
    return CreateForDevice(chain, nullptr);
  }

 private:
  HWND window_;
  ComPtr<ID3D12Device> physical_device_;
  std::unordered_map<DXGI_FORMAT, std::unique_ptr<final_gpu::Compositor>> compositors_;
};

// FFX owns the physical copy, UI composition and pacing inside its SDK.
// Its existing private DXGI writer calls this after that work, before native
// Present, on the real presentation queue. Do not touch the complete B frame.
class PhysicalFinalOutputDx12 {
  struct Slot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    std::shared_ptr<void> preview;
    uint64_t retire = 0;
  };

 public:
  PhysicalFinalOutputDx12(IDXGISwapChain4* chain, ID3D12CommandQueue* queue)
      : chain_(chain),
        queue_(static_cast<ID3D12CommandQueue*>(temporal_backend::NativeFace(queue))) {
    ComPtr<ID3D12Device> queue_device;
    if (SUCCEEDED(queue_->GetDevice(IID_PPV_ARGS(&queue_device)))) {
      device_ = static_cast<ID3D12Device*>(temporal_backend::NativeFace(queue_device.Get()));
      overlay_ = FinalOutputDx12::CreateForDevice(chain_.Get(), device_.Get());
    }
  }

  bool Valid() const noexcept { return device_ != nullptr && overlay_.context != nullptr; }

  void Draw(DXGI_COLOR_SPACE_TYPE space) {
    const bool active = overlay_.active(overlay_.context.get());
    if (!active && !outstanding_.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(mutex_);
    if (!device_) return;
    if (FAILED(signal_error_)) {
      signal_error_ = queue_->Signal(fence_.Get(), submitted_);
      if (FAILED(signal_error_)) return;
      auto& pending = slots_[unsealed_];
      overlay_.submitted(overlay_.context.get(), pending.preview, fence_.Get(), pending.retire);
    }
    const auto done = fence_ ? fence_->GetCompletedValue() : 0;
    if (done == UINT64_MAX) return;
    bool outstanding = false;
    for (auto& slot : slots_) {
      if (slot.preview && slot.retire <= done) overlay_.retired(slot.preview);
      if (!active && slot.retire <= done) slot = {};
      outstanding |= slot.allocator != nullptr || slot.preview != nullptr;
    }
    outstanding_.store(outstanding, std::memory_order_relaxed);
    if (!active) {
      if (!outstanding) overlay_.idle(overlay_.context.get());
      return;
    }
    const auto available = std::find_if(slots_.begin(), slots_.end(),
                                       [&](const auto& slot) { return slot.retire <= done; });
    if (available == slots_.end()) return;
    auto& slot = *available;
    if (!fence_ && FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return;
    if (!slot.allocator) {
      if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                              IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close())) {
        slot = {};
        return;
      }
    }
    outstanding_.store(true, std::memory_order_relaxed);
    ComPtr<ID3D12Resource> destination;
    if (FAILED(chain_->GetBuffer(chain_->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&destination)))
        || FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return;
    auto* native_destination = static_cast<ID3D12Resource*>(temporal_backend::NativeFace(destination.Get()));
    const bool recorded = overlay_.record(overlay_.context.get(), slot.commands.Get(), native_destination,
                                          queue_.Get(), space, slot.preview);
    const auto closed = slot.commands->Close();
    if (FAILED(closed) || !recorded) {
      overlay_.discarded(slot.preview);
      if (FAILED(closed)) slot = {};
      return;
    }
    ID3D12CommandList* lists[] = {slot.commands.Get()};
    queue_->ExecuteCommandLists(1, lists);
    slot.retire = ++submitted_;
    outstanding_.store(true, std::memory_order_relaxed);
    signal_error_ = queue_->Signal(fence_.Get(), slot.retire);
    if (SUCCEEDED(signal_error_)) {
      overlay_.submitted(overlay_.context.get(), slot.preview, fence_.Get(), slot.retire);
    } else {
      unsealed_ = static_cast<size_t>(available - slots_.begin());
    }
  }

  void Drain() noexcept {
    std::lock_guard lock(mutex_);
    // Match the actual display queue's existing retirement policy: wait only
    // on teardown/resize for this diagnostic's previously submitted work.
    while (submitted_ && fence_->GetCompletedValue() < submitted_
           && SUCCEEDED(device_->GetDeviceRemovedReason())) {
      if (FAILED(signal_error_)) {
        signal_error_ = queue_->Signal(fence_.Get(), submitted_);
        if (SUCCEEDED(signal_error_)) {
          auto& pending = slots_[unsealed_];
          overlay_.submitted(overlay_.context.get(), pending.preview, fence_.Get(), pending.retire);
        }
      }
      if (SUCCEEDED(signal_error_) && SUCCEEDED(fence_->SetEventOnCompletion(submitted_, nullptr))) break;
      Sleep(1);
    }
    for (auto& slot : slots_) slot = {};
    overlay_.idle(overlay_.context.get());
    outstanding_.store(false, std::memory_order_relaxed);
    submitted_ = 0;
    signal_error_ = S_OK;
    fence_.Reset();
  }

 private:
  ComPtr<IDXGISwapChain4> chain_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Device> device_;
  temporal_backend::PresentDiagnosticOverlay overlay_;
  std::mutex mutex_;
  std::array<Slot, 4> slots_;
  ComPtr<ID3D12Fence> fence_;
  std::atomic_bool outstanding_{false};
  uint64_t submitted_ = 0;
  size_t unsealed_ = 0;
  HRESULT signal_error_ = S_OK;
};

inline constexpr temporal_backend::PhysicalDiagnosticObserverDx12 PHYSICAL_DX12_OBSERVER{
    .create = +[](IDXGISwapChain4* chain, ID3D12CommandQueue* queue) noexcept -> void* {
      try {
        auto output = std::make_unique<PhysicalFinalOutputDx12>(chain, queue);
        return output->Valid() ? output.release() : nullptr;
      } catch (...) { return nullptr; }
    },
    .draw = +[](void* context, DXGI_COLOR_SPACE_TYPE space) noexcept {
      try { static_cast<PhysicalFinalOutputDx12*>(context)->Draw(space); }
      catch (...) {}
    },
    .resize = +[](void* context) noexcept { static_cast<PhysicalFinalOutputDx12*>(context)->Drain(); },
    .destroy = +[](void* context) noexcept {
      auto* output = static_cast<PhysicalFinalOutputDx12*>(context);
      output->Drain();
      delete output;
    }};

// Keep the actual native chain, not an SDK proxy. The SDK owner holds the
// registration and releases it before switching to another physical writer.
struct NativePhysicalOutputDx12 {
  HWND window;
  IDXGISwapChain* identity;
  std::atomic<DXGI_COLOR_SPACE_TYPE> space;
  PhysicalFinalOutputDx12 output;

  NativePhysicalOutputDx12(HWND window, IDXGISwapChain* identity, IDXGISwapChain4* chain,
                           ID3D12CommandQueue* queue, DXGI_COLOR_SPACE_TYPE color)
      : window(window), identity(identity), space(color), output(chain, queue) {}
  ~NativePhysicalOutputDx12() { if (output.Valid()) output.Drain(); }
};

inline std::mutex native_final_mutex;
inline std::unordered_map<IDXGISwapChain*, std::weak_ptr<NativePhysicalOutputDx12>> native_final_outputs;
inline bool DrawNativePhysical(IDXGISwapChain* chain) noexcept {
  try {
    std::shared_ptr<NativePhysicalOutputDx12> writer;
    {
      std::lock_guard lock(native_final_mutex);
      if (const auto it = native_final_outputs.find(chain); it != native_final_outputs.end()) {
        writer = it->second.lock();
        if (!writer) native_final_outputs.erase(it);
      }
    }
    if (!writer) return false;
    writer->output.Draw(writer->space.load(std::memory_order_relaxed));
    return true;
  } catch (...) { return false; }
}

inline constexpr temporal_backend::NativePhysicalDiagnosticObserverDx12 NATIVE_PHYSICAL_DX12_OBSERVER{
    .attach = +[](IDXGISwapChain4* chain, ID3D12CommandQueue* queue) noexcept -> std::shared_ptr<void> {
      try {
        HWND window = nullptr;
        ComPtr<IDXGISwapChain> identity;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        if (!chain || !queue || FAILED(chain->GetHwnd(&window)) || !window
            || FAILED(chain->QueryInterface(IID_PPV_ARGS(&identity))) || FAILED(chain->GetDesc1(&desc))) return {};
        const auto install = temporal_backend::native_physical_diagnostic_install.load(std::memory_order_acquire);
        if (!install || !install(identity.Get())) return {};
        // The default DXGI interpretation is scRGB for FP16; R10 alone is
        // not PQ. The real frontend updates the color on successful changes.
        const auto color = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
            ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        auto writer = std::make_shared<NativePhysicalOutputDx12>(window, identity.Get(), chain, queue, color);
        if (!writer->output.Valid()) return {};
        std::lock_guard lock(native_final_mutex);
        native_final_outputs[identity.Get()] = writer;
        return writer;
      } catch (...) { return {}; }
    },
    .color = +[](HWND window, DXGI_COLOR_SPACE_TYPE space) noexcept {
      std::lock_guard lock(native_final_mutex);
      for (auto it = native_final_outputs.begin(); it != native_final_outputs.end();) {
        if (const auto writer = it->second.lock()) {
          if (writer->window == window) writer->space.store(space, std::memory_order_relaxed);
          ++it;
        } else {
          it = native_final_outputs.erase(it);
        }
      }
    },
    .resize = +[](HWND window) noexcept {
      try {
        std::vector<std::shared_ptr<NativePhysicalOutputDx12>> writers;
        {
          std::lock_guard lock(native_final_mutex);
          for (auto it = native_final_outputs.begin(); it != native_final_outputs.end();) {
            if (auto writer = it->second.lock()) {
              if (writer->window == window) writers.push_back(std::move(writer));
              ++it;
            } else {
              it = native_final_outputs.erase(it);
            }
          }
        }
        for (auto& writer : writers) writer->output.Drain();
      } catch (...) {}
    }};

}  // namespace renodx::addons::dlss5::ui::layer_view
