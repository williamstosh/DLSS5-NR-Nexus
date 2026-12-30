/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <utility>

#include "presentmon_writer.hpp"
#include "present_diagnostic_overlay.hpp"
#include "standalone_xefg_output_factory.hpp"

namespace renodx::addons::dlss5::temporal_backend::ffx_present_writer {

using Microsoft::WRL::ComPtr;

// FFX 1.1.4 composes one real or interpolated image on the presenter
// thread, waits for GPU completion and pacing, then calls DXGI on that
// same thread. A replacement-buffer Present is not that physical call.
struct Composition {
  uintptr_t destination = 0;
  DWORD thread = 0;
  uint64_t epoch = 0, sequence = 0;
  bool generated = false;

  bool Matches(uintptr_t buffer, DWORD presenter) const noexcept {
    return destination && destination == buffer && thread == presenter && epoch && sequence;
  }
};

class Pending {
 public:
  explicit Pending(DXGI_COLOR_SPACE_TYPE initial_space) : space(initial_space) {}
  const DXGI_COLOR_SPACE_TYPE space;
  void Record(Composition frame) noexcept {
    std::unique_lock lock(mutex_);
    // Multiple callbacks without a physical boundary are ambiguous.
    frame_ = available_.load(std::memory_order_relaxed) ? Composition{} : frame;
    available_.store(true, std::memory_order_release);
  }

  Composition Take() noexcept {
    if (!available_.load(std::memory_order_acquire)) return {};
    std::unique_lock lock(mutex_);
    available_.store(false, std::memory_order_relaxed);
    return std::exchange(frame_, {});
  }

 private:
  std::shared_mutex mutex_;
  Composition frame_;
  std::atomic_bool available_ = false;
};

// Only the private FFX presenter receives this interface. Keep the SDK's
// original factory, queue, buffers, private data and pacing untouched.
class Physical final : public IDXGISwapChain4 {
 public:
  static void Observe(IDXGISwapChain1** output, IUnknown* device_or_queue, const std::shared_ptr<void>& context) noexcept {
    ComPtr<IDXGISwapChain4> native;
    if (FAILED((*output)->QueryInterface(IID_PPV_ARGS(&native))) || !native) return;
    ComPtr<ID3D12CommandQueue> queue;
    if (device_or_queue) device_or_queue->QueryInterface(IID_PPV_ARGS(&queue));
    auto* chain = new (std::nothrow) Physical(std::move(native), std::static_pointer_cast<Pending>(context), queue.Get());
    if (!chain) return;
    (*output)->Release();
    *output = chain;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid != __uuidof(IUnknown) && iid != __uuidof(IDXGIObject) && iid != __uuidof(IDXGIDeviceSubObject)
        && iid != __uuidof(IDXGISwapChain) && iid != __uuidof(IDXGISwapChain1) && iid != __uuidof(IDXGISwapChain2)
        && iid != __uuidof(IDXGISwapChain3) && iid != __uuidof(IDXGISwapChain4)) return E_NOINTERFACE;
    *value = static_cast<IDXGISwapChain4*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references_;
    if (!remaining) delete this;
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
    DrawDiagnostic(flags);
    const auto frame = pending_->Take();
    if (!frame.destination || (flags & DXGI_PRESENT_TEST) || frame.thread != GetCurrentThreadId()) {
      return native_->Present(sync, flags);
    }
    // No backbuffer reference crosses Present or is kept by a callback.
    const auto incoming_error = GetLastError();
    ComPtr<ID3D12Resource> current;
    const bool matches = native_->GetBuffer(native_->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&current)) == S_OK
                         && frame.Matches(reinterpret_cast<uintptr_t>(current.Get()), GetCurrentThreadId());
    current.Reset();
    presentmon_writer::PresentReceipt receipt;
    if (matches) receipt.Begin();
    SetLastError(incoming_error);
    const HRESULT result = native_->Present(sync, flags);
    const auto outgoing_error = GetLastError();
    receipt.End();
    if (receipt && result == S_OK) {
      receipt.Publish(reinterpret_cast<uintptr_t>(native_.Get()), result,
                      frame.generated ? presentmon_writer::Role::GENERATED : presentmon_writer::Role::BASE,
                      frame.epoch, frame.sequence, frame.generated ? 1u : 0u, presentmon_writer::Backend::AMD_FFX);
    }
    SetLastError(outgoing_error);
    return result;
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    DrawDiagnostic(flags);
    pending_->Take();
    return native_->Present1(sync, flags, parameters);
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    pending_->Take();
    if (diagnostic_context_) diagnostic_.resize(diagnostic_context_);
    return native_->ResizeBuffers(count, width, height, format, flags);
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT* masks, IUnknown* const* queues) override {
    pending_->Take();
    if (diagnostic_context_) diagnostic_.resize(diagnostic_context_);
    return native_->ResizeBuffers1(count, width, height, format, flags, masks, queues);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
    return native_->SetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override {
    return native_->SetPrivateDataInterface(name, value);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
    return native_->GetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return native_->GetParent(iid, value); }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return native_->GetDevice(iid, value); }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override { return native_->GetBuffer(index, iid, value); }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override {
    return native_->SetFullscreenState(enabled, output);
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override {
    return native_->GetFullscreenState(enabled, output);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* value) override { return native_->GetDesc(value); }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* value) override { return native_->ResizeTarget(value); }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override { return native_->GetContainingOutput(value); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* value) override { return native_->GetFrameStatistics(value); }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return native_->GetLastPresentCount(value); }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* value) override { return native_->GetDesc1(value); }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) override { return native_->GetFullscreenDesc(value); }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* value) override { return native_->GetHwnd(value); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return native_->GetCoreWindow(iid, value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return native_->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** value) override { return native_->GetRestrictToOutput(value); }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* value) override { return native_->SetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* value) override { return native_->GetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION value) override { return native_->SetRotation(value); }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* value) override { return native_->GetRotation(value); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override { return native_->SetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return native_->GetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override { return native_->SetMaximumFrameLatency(value); }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override { return native_->GetMaximumFrameLatency(value); }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return native_->GetFrameLatencyWaitableObject(); }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* value) override { return native_->SetMatrixTransform(value); }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* value) override { return native_->GetMatrixTransform(value); }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return native_->GetCurrentBackBufferIndex(); }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override {
    return native_->CheckColorSpaceSupport(space, flags);
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override {
    const auto result = native_->SetColorSpace1(space);
    if (SUCCEEDED(result)) color_space_.store(space, std::memory_order_release);
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* value) override {
    return native_->SetHDRMetaData(type, size, value);
  }

 private:
  Physical(ComPtr<IDXGISwapChain4> native, std::shared_ptr<Pending> pending, ID3D12CommandQueue* queue) noexcept
      : native_(std::move(native)), pending_(std::move(pending)), color_space_(pending_->space) {
    if (const auto* observer = physical_diagnostic_observer.load(std::memory_order_acquire); observer && queue) {
      diagnostic_ = *observer;
      diagnostic_context_ = diagnostic_.create(native_.Get(), queue);
    }
  }
  ~Physical() {
    if (diagnostic_context_) diagnostic_.destroy(diagnostic_context_);
  }
  void DrawDiagnostic(UINT flags) noexcept {
    if (diagnostic_context_ && !(flags & DXGI_PRESENT_TEST)) {
      const auto error = GetLastError();
      diagnostic_.draw(diagnostic_context_, color_space_.load(std::memory_order_acquire));
      SetLastError(error);
    }
  }
  std::atomic_ulong references_{1};
  ComPtr<IDXGISwapChain4> native_;
  std::shared_ptr<Pending> pending_;
  std::atomic<DXGI_COLOR_SPACE_TYPE> color_space_;
  PhysicalDiagnosticObserverDx12 diagnostic_{};
  void* diagnostic_context_ = nullptr;
};

inline std::shared_ptr<Pending> Observe(HWND window, ComPtr<IDXGIFactory>& factory,
                                       DXGI_COLOR_SPACE_TYPE color_space) noexcept {
  ComPtr<IDXGIFactory2> original;
  if (FAILED(factory.As(&original)) || !original) return {};
  try {
    auto pending = std::make_shared<Pending>(color_space);
    auto* observing = new (std::nothrow) standalone_xefg_output::Factory(window, original.Get(), &Physical::Observe, pending);
    if (!observing) return {};
    factory.Attach(observing);
    return pending;
  } catch (const std::bad_alloc&) {
    return {};
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend::ffx_present_writer
