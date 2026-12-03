// SPDX-License-Identifier: MIT

#pragma once

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <memory>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

using CreatePhysical = HRESULT (*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept;
using WrapOutput = HRESULT (*)(IDXGISwapChain4*, IDXGIFactory2* virtual_parent, ID3D12CommandQueue* actual_queue,
                               void* context, IDXGISwapChain1**) noexcept;
using DeviceIdentity = const void* (*)(IUnknown*) noexcept;

class Factory final : public IDXGIFactory7 {
 public:
  // original_factory is the non-null native factory used by the physical callback.
  // Wrap returns S_OK with an owned virtual interface, or S_FALSE to use the
  // physical chain. The factory retains only the callback state, never the wrapper.
  Factory(HWND window, IDXGIFactory2* original_factory, IDXGIOutput* bound_output, ID3D12Device* expected_device,
          CreatePhysical create_physical, WrapOutput wrap_output, std::shared_ptr<void> wrap_context,
          DeviceIdentity identify = nullptr) noexcept
      : window_(window),
        original_(original_factory),
        bound_output_(bound_output),
        expected_device_(expected_device),
        create_physical_(create_physical),
        wrap_output_(wrap_output),
        wrap_context_(std::move(wrap_context)),
        identify_(identify) {
    original_.As(&factory3_);
    original_.As(&factory4_);
    original_.As(&factory5_);
    original_.As(&factory6_);
    original_.As(&factory7_);
  }

  [[nodiscard]] bool Attached() const noexcept {
    return creation_.load() == Creation::VIRTUAL_PUBLISHED;
  }
  void FinishInitialization() noexcept {
    auto available = Creation::AVAILABLE;
    creation_.compare_exchange_strong(available, Creation::CLOSED);
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIFactory)
        || iid == __uuidof(IDXGIFactory1) || iid == __uuidof(IDXGIFactory2)
        || (iid == __uuidof(IDXGIFactory3) && factory3_ != nullptr)
        || (iid == __uuidof(IDXGIFactory4) && factory4_ != nullptr)
        || (iid == __uuidof(IDXGIFactory5) && factory5_ != nullptr)
        || (iid == __uuidof(IDXGIFactory6) && factory6_ != nullptr)
        || (iid == __uuidof(IDXGIFactory7) && factory7_ != nullptr)) {
      *output = static_cast<IDXGIFactory7*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references_;
    if (remaining == 0) {
      delete this;
    }
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
    return original_->SetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* object) override {
    return original_->SetPrivateDataInterface(name, object);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
    return original_->GetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** parent) override { return original_->GetParent(iid, parent); }
  HRESULT STDMETHODCALLTYPE EnumAdapters(UINT index, IDXGIAdapter** adapter) override {
    return original_->EnumAdapters(index, adapter);
  }
  HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND window, UINT flags) override {
    return original_->MakeWindowAssociation(window, flags);
  }
  HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND* window) override { return original_->GetWindowAssociation(window); }
  HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain** output) override {
    return RejectCreation(output);
  }
  HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE module, IDXGIAdapter** adapter) override {
    return original_->CreateSoftwareAdapter(module, adapter);
  }
  HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT index, IDXGIAdapter1** adapter) override {
    return original_->EnumAdapters1(index, adapter);
  }
  BOOL STDMETHODCALLTYPE IsCurrent() override { return original_->IsCurrent(); }
  BOOL STDMETHODCALLTYPE IsWindowedStereoEnabled() override { return original_->IsWindowedStereoEnabled(); }

  HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown* device_or_queue, HWND window,
                                                   const DXGI_SWAP_CHAIN_DESC1* description,
                                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                                   IDXGIOutput* restrict_output, IDXGISwapChain1** output) override {
    if (output == nullptr) return DXGI_ERROR_INVALID_CALL;
    *output = nullptr;
    if (window == nullptr || window != window_ || device_or_queue == nullptr || description == nullptr
        || create_physical_ == nullptr) return DXGI_ERROR_INVALID_CALL;

    auto available = Creation::AVAILABLE;
    // Reserve before invoking either callback, which can reenter this factory or
    // dispatch to another thread. Only a failed physical create releases the claim.
    if (!creation_.compare_exchange_strong(available, Creation::CREATING)) return DXGI_ERROR_INVALID_CALL;

    auto* physical_output = (restrict_output != nullptr ? restrict_output : bound_output_.Get());
    Microsoft::WRL::ComPtr<IDXGISwapChain1> physical;
    const auto result = create_physical_(original_.Get(), device_or_queue, window, description, fullscreen,
                                         physical_output, physical.GetAddressOf());
    if (FAILED(result)) {
      physical.Reset();
      creation_.store(Creation::AVAILABLE);
      return result;
    }
    if (physical == nullptr) {
      creation_.store(Creation::PHYSICAL_CLAIMED);
      return E_UNEXPECTED;
    }

    Microsoft::WRL::ComPtr<IDXGISwapChain1> wrapped;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> actual_queue;
    Microsoft::WRL::ComPtr<ID3D12Device> actual_device;
    if (wrap_output_ != nullptr && expected_device_ != nullptr
        && SUCCEEDED(device_or_queue->QueryInterface(IID_PPV_ARGS(&actual_queue)))
        && actual_queue != nullptr && SUCCEEDED(actual_queue->GetDevice(IID_PPV_ARGS(&actual_device)))
        && actual_device != nullptr && SameObject(expected_device_.Get(), actual_device.Get(), identify_)
        && (bound_output_ == nullptr || SameObject(bound_output_.Get(), physical_output))) {
      const auto queue_description = actual_queue->GetDesc();
      if (queue_description.Type == D3D12_COMMAND_LIST_TYPE_DIRECT
          && queue_description.NodeMask <= 1 && actual_device->GetNodeCount() == 1) {
        Microsoft::WRL::ComPtr<IDXGISwapChain4> physical4;
        if (SUCCEEDED(physical.As(&physical4)) && physical4 != nullptr) {
          const auto wrap_result = wrap_output_(physical4.Get(), this, actual_queue.Get(), wrap_context_.get(),
                                                wrapped.GetAddressOf());
          if (wrap_result != S_FALSE) {
            if (wrap_result == S_OK && wrapped != nullptr && !SameObject(physical.Get(), wrapped.Get())) {
              *output = wrapped.Detach();
              creation_.store(Creation::VIRTUAL_PUBLISHED);
              return result;
            }
            creation_.store(Creation::PHYSICAL_CLAIMED);
            return (FAILED(wrap_result) ? wrap_result : E_UNEXPECTED);
          }
        }
      }
    }

    *output = physical.Detach();
    creation_.store(Creation::PHYSICAL_CLAIMED);
    return result;
  }

  HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow(IUnknown*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                                         IDXGIOutput*, IDXGISwapChain1** output) override {
    return RejectCreation(output);
  }
  HRESULT STDMETHODCALLTYPE GetSharedResourceAdapterLuid(HANDLE resource, LUID* luid) override {
    return original_->GetSharedResourceAdapterLuid(resource, luid);
  }
  HRESULT STDMETHODCALLTYPE RegisterStereoStatusWindow(HWND window, UINT message, DWORD* cookie) override {
    return original_->RegisterStereoStatusWindow(window, message, cookie);
  }
  HRESULT STDMETHODCALLTYPE RegisterStereoStatusEvent(HANDLE event, DWORD* cookie) override {
    return original_->RegisterStereoStatusEvent(event, cookie);
  }
  void STDMETHODCALLTYPE UnregisterStereoStatus(DWORD cookie) override { original_->UnregisterStereoStatus(cookie); }
  HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusWindow(HWND window, UINT message, DWORD* cookie) override {
    return original_->RegisterOcclusionStatusWindow(window, message, cookie);
  }
  HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusEvent(HANDLE event, DWORD* cookie) override {
    return original_->RegisterOcclusionStatusEvent(event, cookie);
  }
  void STDMETHODCALLTYPE UnregisterOcclusionStatus(DWORD cookie) override { original_->UnregisterOcclusionStatus(cookie); }
  HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition(IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*,
                                                          IDXGISwapChain1** output) override {
    return RejectCreation(output);
  }

  UINT STDMETHODCALLTYPE GetCreationFlags() override {
    return (factory3_ != nullptr ? factory3_->GetCreationFlags() : 0);
  }
  HRESULT STDMETHODCALLTYPE EnumAdapterByLuid(LUID luid, REFIID iid, void** adapter) override {
    if (factory4_ == nullptr) return E_NOINTERFACE;
    return factory4_->EnumAdapterByLuid(luid, iid, adapter);
  }
  HRESULT STDMETHODCALLTYPE EnumWarpAdapter(REFIID iid, void** adapter) override {
    if (factory4_ == nullptr) return E_NOINTERFACE;
    return factory4_->EnumWarpAdapter(iid, adapter);
  }
  HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE feature, void* data, UINT size) override {
    if (factory5_ == nullptr) return E_NOINTERFACE;
    return factory5_->CheckFeatureSupport(feature, data, size);
  }
  HRESULT STDMETHODCALLTYPE EnumAdapterByGpuPreference(UINT index, DXGI_GPU_PREFERENCE preference,
                                                        REFIID iid, void** adapter) override {
    if (factory6_ == nullptr) return E_NOINTERFACE;
    return factory6_->EnumAdapterByGpuPreference(index, preference, iid, adapter);
  }
  HRESULT STDMETHODCALLTYPE RegisterAdaptersChangedEvent(HANDLE event, DWORD* cookie) override {
    if (factory7_ == nullptr) return E_NOINTERFACE;
    return factory7_->RegisterAdaptersChangedEvent(event, cookie);
  }
  HRESULT STDMETHODCALLTYPE UnregisterAdaptersChangedEvent(DWORD cookie) override {
    if (factory7_ == nullptr) return E_NOINTERFACE;
    return factory7_->UnregisterAdaptersChangedEvent(cookie);
  }

 private:
  enum class Creation { AVAILABLE, CREATING, PHYSICAL_CLAIMED, VIRTUAL_PUBLISHED, CLOSED };

  ~Factory() = default;

  template <typename SwapChain>
  static HRESULT RejectCreation(SwapChain** output) noexcept {
    // This factory is private to the SDK's one HWND creation path.
    if (output != nullptr) {
      *output = nullptr;
    }
    return DXGI_ERROR_INVALID_CALL;
  }

  static bool SameObject(IUnknown* first, IUnknown* second, DeviceIdentity identify = nullptr) noexcept {
    if (first == second) return first != nullptr;
    if (first == nullptr || second == nullptr) return false;
    if (identify != nullptr) {
      const auto* first_identity = identify(first);
      return first_identity != nullptr && first_identity == identify(second);
    }
    Microsoft::WRL::ComPtr<IUnknown> first_identity;
    Microsoft::WRL::ComPtr<IUnknown> second_identity;
    return SUCCEEDED(first->QueryInterface(IID_PPV_ARGS(&first_identity))) && first_identity != nullptr
           && SUCCEEDED(second->QueryInterface(IID_PPV_ARGS(&second_identity))) && first_identity == second_identity;
  }

  std::atomic_ulong references_{1};
  std::atomic<Creation> creation_{Creation::AVAILABLE};
  const HWND window_;
  const Microsoft::WRL::ComPtr<IDXGIFactory2> original_;
  Microsoft::WRL::ComPtr<IDXGIFactory3> factory3_;
  Microsoft::WRL::ComPtr<IDXGIFactory4> factory4_;
  Microsoft::WRL::ComPtr<IDXGIFactory5> factory5_;
  Microsoft::WRL::ComPtr<IDXGIFactory6> factory6_;
  Microsoft::WRL::ComPtr<IDXGIFactory7> factory7_;
  const Microsoft::WRL::ComPtr<IDXGIOutput> bound_output_;
  const Microsoft::WRL::ComPtr<ID3D12Device> expected_device_;
  const CreatePhysical create_physical_;
  const WrapOutput wrap_output_;
  const std::shared_ptr<void> wrap_context_;
  const DeviceIdentity identify_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
