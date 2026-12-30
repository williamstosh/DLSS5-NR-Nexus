/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <new>
#include <numeric>
#include <optional>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../temporal/dx11_frontend.hpp"
#include "../temporal/fg_dx12.hpp"
#include "../temporal/standalone_xefg_output_factory.hpp"
#include "d3d12_test_gpu.hpp"
#include "hdr_frontend11_cases.hpp"

using Microsoft::WRL::ComPtr;
namespace backend = renodx::addons::dlss5::temporal_backend;

namespace renodx::addons::dlss5::temporal_backend::dx11_frontend {
struct AcceptedOutputContentionTest {
  static bool Check(Frontend* frontend, HWND window) {
    const auto generation = frontend->generation;
    if (!frontend->AcceptedOutput(window, generation, true, nullptr)) return false;
    double fps = -1.;
    for (int i = 0; i < 50 && !frontend->AcceptedOutput(window, generation, false, &fps); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::promise<void> held, release;
    auto ready = held.get_future();
    std::jthread contender([&] {
      std::unique_lock lock(frontend->frame_mutex);
      held.set_value();
      release.get_future().wait();
    });
    ready.wait();
    const bool stayed = fps == 0. && frontend->AcceptedOutput(window, generation, false, &fps) && fps == 0.;
    const bool exact = !frontend->AcceptedOutput(nullptr, generation + 1, false, &fps)
        && !frontend->AcceptedOutput(reinterpret_cast<HWND>(reinterpret_cast<uintptr_t>(window) ^ 1u),
                                     generation, false, &fps);
    release.set_value();
    contender.join();
    frontend->ClearAcceptedOutput();
    return stayed && exact && !frontend->AcceptedOutput(window, generation, false, &fps);
  }
};
}  // namespace renodx::addons::dlss5::temporal_backend::dx11_frontend

struct FsrSignalQueue final : ID3D12CommandQueue {
  ID3D12CommandQueue* real = nullptr;
  uint32_t failures = 0, executions = 0;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override { return real->QueryInterface(iid, out); }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** out) override { return real->GetDevice(iid, out); }
  void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
      const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*,
      const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
      ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) override {
    ++executions;
    real->ExecuteCommandLists(count, lists);
  }
  void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE EndEvent() override {}
  HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
    if (!failures) return real->Signal(fence, value);
    --failures;
    return E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 value) override {
    return real->Wait(fence, value);
  }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return real->GetDesc(); }
};

struct Observed {
  ComPtr<ID3D12Resource> pixels;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  backend::WindowObservationDx12 frame;
};
struct Observations {
  std::shared_mutex mutex;
  std::vector<Observed> frames;
  std::atomic_uint32_t count{0};
  ComPtr<IDXGISwapChain4> driver;
  std::map<uintptr_t, uint32_t> latest_write;
  std::set<uint32_t> consumed_writes;
  std::map<uint32_t, uint32_t> presented;
};

struct Dx11FrontendFaults {
  HRESULT next_get_buffer = S_OK, next_present = S_OK;
  uint32_t get_buffer_calls = 0, failed_get_buffers = 0, present_calls = 0, test_calls = 0;
};
static Dx11FrontendFaults dx11_frontend_faults;

struct DisplayEvents {
  std::atomic_bool stopping{false};
  std::thread worker;
  std::vector<DXGI_FRAME_STATISTICS> displayed;

  explicit DisplayEvents(IDXGISwapChain4* driver) {
    worker = std::thread([this, chain = ComPtr<IDXGISwapChain4>(driver)] {
      uint32_t previous = 0;
      while (!stopping.load()) {
        DXGI_FRAME_STATISTICS statistics{};
        if (SUCCEEDED(chain->GetFrameStatistics(&statistics)) && statistics.PresentCount != previous) {
          displayed.push_back(statistics);
          previous = statistics.PresentCount;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    });
  }

  ~DisplayEvents() {
    stopping.store(true);
    if (worker.joinable()) worker.join();
  }
};

class DriverSwapchain : public IDXGISwapChain4 {
  std::atomic_ulong references{1};
  ComPtr<IDXGISwapChain4> original;
  Observations* observations;
  Dx11FrontendFaults* frontend_faults;

 public:
  DriverSwapchain(IDXGISwapChain4* chain, Observations* data, Dx11FrontendFaults* faults = nullptr)
      : original(chain), observations(data), frontend_faults(faults) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIDeviceSubObject) || iid == __uuidof(IDXGISwapChain) || iid == __uuidof(IDXGISwapChain1) || iid == __uuidof(IDXGISwapChain2) || iid == __uuidof(IDXGISwapChain3) || iid == __uuidof(IDXGISwapChain4)) {
      *value = static_cast<IDXGISwapChain4*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) delete this;
    return remaining;
  }
  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
    if (observations == nullptr || (flags & DXGI_PRESENT_TEST) != 0) return original->Present(sync, flags);
    ComPtr<ID3D12Resource> buffer;
    original->GetBuffer(original->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer));
    uint32_t capture = UINT32_MAX;
    {
      std::unique_lock lock(observations->mutex);
      if (const auto found = observations->latest_write.find(reinterpret_cast<uintptr_t>(buffer.Get()));
          found != observations->latest_write.end() && !observations->consumed_writes.contains(found->second)) {
        capture = found->second;
        observations->consumed_writes.insert(capture);
      }
    }
    const auto result = original->Present(sync, flags);
    if (result == S_OK && (flags & DXGI_PRESENT_TEST) == 0 && capture != UINT32_MAX) {
      uint32_t count = 0;
      original->GetLastPresentCount(&count);
      std::unique_lock lock(observations->mutex);
      observations->presented[count] = capture;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    return original->Present1(sync, flags, parameters);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return original->SetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override { return original->SetPrivateDataInterface(name, value); }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override { return original->GetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return original->GetParent(iid, value); }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return original->GetDevice(iid, value); }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    if (frontend_faults != nullptr) {
      ++frontend_faults->get_buffer_calls;
      const auto result = std::exchange(frontend_faults->next_get_buffer, S_OK);
      if (FAILED(result)) {
        ++frontend_faults->failed_get_buffers;
        return result;
      }
    }
    return original->GetBuffer(index, iid, value);
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override { return original->SetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override { return original->GetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* value) override { return original->GetDesc(value); }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override { return original->ResizeBuffers(count, width, height, format, flags); }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* value) override { return original->ResizeTarget(value); }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override { return original->GetContainingOutput(value); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* value) override { return original->GetFrameStatistics(value); }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return original->GetLastPresentCount(value); }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* value) override { return original->GetDesc1(value); }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) override { return original->GetFullscreenDesc(value); }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* value) override { return original->GetHwnd(value); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return original->GetCoreWindow(iid, value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return original->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** value) override { return original->GetRestrictToOutput(value); }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* value) override { return original->SetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* value) override { return original->GetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION value) override { return original->SetRotation(value); }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* value) override { return original->GetRotation(value); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override { return original->SetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return original->GetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override { return original->SetMaximumFrameLatency(value); }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override { return original->GetMaximumFrameLatency(value); }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return original->GetFrameLatencyWaitableObject(); }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* value) override { return original->SetMatrixTransform(value); }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* value) override { return original->GetMatrixTransform(value); }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return original->GetCurrentBackBufferIndex(); }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override { return original->CheckColorSpaceSupport(space, flags); }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override { return original->SetColorSpace1(space); }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags, const UINT* nodes, IUnknown* const* queues) override { return original->ResizeBuffers1(count, width, height, format, flags, nodes, queues); }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* value) override { return original->SetHDRMetaData(type, size, value); }
};

class DriverFactory final : public IDXGIFactory5 {
  std::atomic_ulong references{1};
  ComPtr<IDXGIFactory5> original;
  Observations* observations;

 public:
  DriverFactory(IDXGIFactory5* factory, Observations* data) : original(factory), observations(data) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIFactory) || iid == __uuidof(IDXGIFactory1) || iid == __uuidof(IDXGIFactory2) || iid == __uuidof(IDXGIFactory3) || iid == __uuidof(IDXGIFactory4) || iid == __uuidof(IDXGIFactory5)) {
      *value = static_cast<IDXGIFactory5*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) delete this;
    return remaining;
  }
  HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown* device, HWND window, const DXGI_SWAP_CHAIN_DESC1* desc,
                                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* restrict_output, IDXGISwapChain1** output) override {
    ComPtr<IDXGISwapChain1> created;
    const auto result = original->CreateSwapChainForHwnd(device, window, desc, fullscreen, restrict_output, &created);
    if (FAILED(result)) return result;
    ComPtr<IDXGISwapChain4> driver;
    if (FAILED(created.As(&driver))) return E_NOINTERFACE;
    observations->driver = driver;
    *output = new DriverSwapchain(driver.Get(), observations);
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return original->SetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override { return original->SetPrivateDataInterface(name, value); }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override { return original->GetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return original->GetParent(iid, value); }
  HRESULT STDMETHODCALLTYPE EnumAdapters(UINT index, IDXGIAdapter** value) override { return original->EnumAdapters(index, value); }
  HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND window, UINT flags) override { return original->MakeWindowAssociation(window, flags); }
  HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND* window) override { return original->GetWindowAssociation(window); }
  HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** value) override { return original->CreateSwapChain(device, desc, value); }
  HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE module, IDXGIAdapter** value) override { return original->CreateSoftwareAdapter(module, value); }
  HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT index, IDXGIAdapter1** value) override { return original->EnumAdapters1(index, value); }
  BOOL STDMETHODCALLTYPE IsCurrent() override { return original->IsCurrent(); }
  BOOL STDMETHODCALLTYPE IsWindowedStereoEnabled() override { return original->IsWindowedStereoEnabled(); }
  HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow(IUnknown* device, IUnknown* window, const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* restrict_output, IDXGISwapChain1** value) override { return original->CreateSwapChainForCoreWindow(device, window, desc, restrict_output, value); }
  HRESULT STDMETHODCALLTYPE GetSharedResourceAdapterLuid(HANDLE resource, LUID* value) override { return original->GetSharedResourceAdapterLuid(resource, value); }
  HRESULT STDMETHODCALLTYPE RegisterStereoStatusWindow(HWND window, UINT message, DWORD* cookie) override { return original->RegisterStereoStatusWindow(window, message, cookie); }
  HRESULT STDMETHODCALLTYPE RegisterStereoStatusEvent(HANDLE event, DWORD* cookie) override { return original->RegisterStereoStatusEvent(event, cookie); }
  void STDMETHODCALLTYPE UnregisterStereoStatus(DWORD cookie) override { original->UnregisterStereoStatus(cookie); }
  HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusWindow(HWND window, UINT message, DWORD* cookie) override { return original->RegisterOcclusionStatusWindow(window, message, cookie); }
  HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusEvent(HANDLE event, DWORD* cookie) override { return original->RegisterOcclusionStatusEvent(event, cookie); }
  void STDMETHODCALLTYPE UnregisterOcclusionStatus(DWORD cookie) override { original->UnregisterOcclusionStatus(cookie); }
  HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition(IUnknown* device, const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* restrict_output, IDXGISwapChain1** value) override { return original->CreateSwapChainForComposition(device, desc, restrict_output, value); }
  UINT STDMETHODCALLTYPE GetCreationFlags() override { return original->GetCreationFlags(); }
  HRESULT STDMETHODCALLTYPE EnumAdapterByLuid(LUID luid, REFIID iid, void** value) override { return original->EnumAdapterByLuid(luid, iid, value); }
  HRESULT STDMETHODCALLTYPE EnumWarpAdapter(REFIID iid, void** value) override { return original->EnumWarpAdapter(iid, value); }
  HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE feature, void* value, UINT size) override { return original->CheckFeatureSupport(feature, value, size); }
};

static void Observe(const backend::WindowObservationDx12* frame, void* context) noexcept {
  auto* observations = static_cast<Observations*>(context);
  const auto index = observations->count.fetch_add(1);
  if (index >= observations->frames.size()) return;
  auto& capture = observations->frames[index];
  capture.frame = *frame;
  {
    std::unique_lock lock(observations->mutex);
    observations->latest_write[reinterpret_cast<uintptr_t>(frame->color)] = index;
  }
  const D3D12_RESOURCE_BARRIER to_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                       .Transition = {.pResource = frame->color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = frame->color_state, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
  frame->commands->ResourceBarrier(1, &to_copy);
  const D3D12_TEXTURE_COPY_LOCATION source{.pResource = frame->color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = capture.pixels.Get(),
                                                .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                                .PlacedFootprint = capture.footprint};
  const D3D12_BOX row{0, 80, 0, capture.footprint.Footprint.Width, 81, 1};
  frame->commands->CopyTextureRegion(&destination, 0, 0, 0, &source, &row);
  auto restored = to_copy;
  std::swap(restored.Transition.StateBefore, restored.Transition.StateAfter);
  frame->commands->ResourceBarrier(1, &restored);
}

static std::atomic_bool fail_dx11_end_resize{false};

static backend::WindowResult CreateDx11Window(const backend::CreateWindowDx12* info, void** owner,
                                              IDXGISwapChain4** physical) noexcept {
  ComPtr<IDXGISwapChain4> sdk_proxy;
  const auto result = NexusTemporalCreateWindowDx12(info, owner, &sdk_proxy);
  if (result != backend::WindowResult::READY) return result;
  // The factory's observer wraps DXGI below FFX. Fault the GetBuffer
  // actually called by the frontend, above FFX's replacement buffers.
  *physical = new (std::nothrow) DriverSwapchain(sdk_proxy.Get(), nullptr, &dx11_frontend_faults);
  if (*physical != nullptr) return result;
  sdk_proxy.Reset();
  NexusTemporalDestroyWindowDx12(*owner);
  *owner = nullptr;
  return backend::WindowResult::FAILED;
}

static HRESULT PresentDx11Window(void* owner, UINT sync, UINT flags, backend::WindowReceiptDx12* receipt) noexcept {
  if ((flags & DXGI_PRESENT_TEST) != 0) {
    ++dx11_frontend_faults.test_calls;
  } else {
    ++dx11_frontend_faults.present_calls;
    const auto result = std::exchange(dx11_frontend_faults.next_present, S_OK);
    if (result != S_OK) return result;
  }
  return NexusTemporalPresentWindowDx12(owner, sync, flags, receipt);
}

static backend::WindowResult EndDx11Resize(void* owner, DXGI_COLOR_SPACE_TYPE color_space) noexcept {
  if (fail_dx11_end_resize.exchange(false)) return backend::WindowResult::FAILED;
  return NexusTemporalEndWindowResizeDx12(owner, color_space);
}

class Dx11CapacityChain final : public DriverSwapchain {
 public:
  Dx11CapacityChain(IDXGISwapChain4* chain, Dx11FrontendFaults* faults = nullptr)
      : DriverSwapchain(chain, nullptr, faults) {}

  // A real swapchain backs resource access and Resize. This semaphore makes
  // delivery of its capacity notifications independent of desktop scheduling.
  std::unique_ptr<void, decltype(&CloseHandle)> capacity{CreateSemaphoreW(nullptr, 0, 16, nullptr), &CloseHandle};
  std::optional<UINT> virtual_limit;
  UINT pending = 0;
  UINT waitable_calls = 0;
  UINT fullscreen_sets = 0;
  bool fail_fullscreen_query = false;

  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override {
    ++fullscreen_sets;
    return DriverSwapchain::SetFullscreenState(enabled, output);
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override {
    if (fail_fullscreen_query) return E_FAIL;
    return DriverSwapchain::GetFullscreenState(enabled, output);
  }

  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* limit) override {
    if (!virtual_limit) return DriverSwapchain::GetMaximumFrameLatency(limit);
    if (limit == nullptr) return E_INVALIDARG;
    *limit = *virtual_limit;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT limit) override {
    if (!virtual_limit) return DriverSwapchain::SetMaximumFrameLatency(limit);
    if (limit == 0) return DXGI_ERROR_INVALID_CALL;
    virtual_limit = limit;
    return S_OK;
  }

  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    ++waitable_calls;
    HANDLE duplicate = nullptr;
    DuplicateHandle(GetCurrentProcess(), capacity.get(), GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS);
    return duplicate;
  }

  HRESULT STDMETHODCALLTYPE Present(UINT, UINT flags) override {
    if ((flags & DXGI_PRESENT_TEST) != 0) return S_OK;
    ++pending;
    return S_OK;
  }

  bool Retire() {
    if (pending == 0) return false;
    --pending;
    return ReleaseSemaphore(capacity.get(), 1, nullptr) != FALSE;
  }
};

struct ManagedDx11Peer {
  ComPtr<Dx11CapacityChain> physical, receiver;
  Dx11FrontendFaults receiver_access;
  bool request_host_base = false, host_base = false;
  bool read_gui_in_prepare = false, gui_reader_on_bridge = false;
  UINT selects = 0, legacy_selects = 0, selected_flags = 0;
  UINT resize_begins = 0, resizes = 0, legacy_resize_begins = 0;
  UINT checked_window_begins = 0, explicit_resize_begins = 0;
  UINT test_physical_buffer_count = 0, native_resize_count = 0;
  UINT prepared = 0, presents = 0, host_presents = 0, test_calls = 0, disables = 0;
  HRESULT next_resize = S_OK;
  HRESULT next_window_change = S_OK;
  HRESULT next_present = S_OK;
  bool accept_base_then_busy = false;
  bool app_ack_pending = false;
  bool enable_checked_window_change = false;
  UINT app_acks = 0;
  backend::WindowFrameDx12 input{};
  ID3D12CommandQueue* callback_queue = nullptr;
  ComPtr<ID3D12Fence> callback_progress;
  ID3D12CommandQueue* read_queue = nullptr;
  ID3D12GraphicsCommandList* read_commands = nullptr;
  ID3D12Fence* read_completed = nullptr;
  ID3D12Fence* producer_observed = nullptr;
  ID3D12Fence* read_gate = nullptr;
  Observations* samples = nullptr;
  UINT read_attempt = 0;

  HRESULT SubmitFirstRead(ID3D12Resource* image, D3D12_RESOURCE_STATES state,
                          backend::WindowReceiptDx12* receipt) noexcept {
    if (image == nullptr || input.producer_fence == nullptr || input.producer_value == 0
        || FAILED(read_queue->Wait(input.producer_fence, input.producer_value))
        || FAILED(read_queue->Signal(producer_observed, 1)) || FAILED(read_queue->Wait(read_gate, 1))) return E_FAIL;
    const backend::WindowObservationDx12 observation{.commands = read_commands, .color = image, .color_state = state};
    Observe(&observation, samples);
    if (FAILED(read_commands->Close())) return E_FAIL;
    ID3D12CommandList* reads[]{read_commands};
    read_queue->ExecuteCommandLists(1, reads);
    if (FAILED(read_queue->Signal(read_completed, 1))) return E_FAIL;
    receipt->first_color_read_submitted = true;
    receipt->first_read_fence = read_completed;
    receipt->first_read_value = 1;
    return S_OK;
  }
};

int wmain(int count, wchar_t** arguments) {
  const bool native_output_limit = (count == 3 || count == 4) && std::wstring_view(arguments[2]) == L"--native-output-limit";
  if (count != 2 && !native_output_limit) return 2;
  uint32_t native_target_fps = 40;
  if (native_output_limit && count == 4) {
    wchar_t* end = nullptr;
    const auto target = std::wcstoull(arguments[3], &end, 10);
    if (*end != L'\0' || arguments[3][0] < L'0' || arguments[3][0] > L'9' || target == 0 || target > UINT32_MAX) {
      std::wcerr << L"Provide a positive integer output cap after --native-output-limit\n";
      return 2;
    }
    native_target_fps = static_cast<uint32_t>(target);
  }
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  std::cout << std::unitbuf;
  std::cerr << std::unitbuf;
  std::wcout << std::unitbuf;
  const auto require = [](bool condition, const char* message) { if (!condition) throw std::runtime_error(message); };
  HWND hwnd = nullptr;
  void* window = nullptr;
  ComPtr<IDXGISwapChain4> swapchain;
  Observations observations, dx11_observations;
  try {
    if (std::wstring_view(arguments[1]) == L"--output-limit-contract") {
      struct LimitSwapchain final : DriverSwapchain {
        LimitSwapchain() : DriverSwapchain(nullptr, nullptr) {}

        backend::OutputLimitRequestDxgi request{.buffer_generation = 1, .target_fps = 20};
        backend::OutputLimitStatusDxgi status;
        backend::fg_dx12::Window* owner = nullptr;
        uint64_t ready_i = 0;
        UINT native_presents = 0, base_calls = 0, tests = 0;
        UINT live_fps = 20, cap_reads = 0, withdraw_on_read = 0;
        bool owns_limit = true, native_interpolation = true;
        HRESULT next_result = S_OK;

        HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
          if (name != backend::INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI) return DXGI_ERROR_NOT_FOUND;
          if (*size < sizeof(request)) return DXGI_ERROR_MORE_DATA;
          *size = sizeof(request);
          *static_cast<backend::OutputLimitRequestDxgi*>(data) = request;
          return S_OK;
        }

        HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
          if (name != backend::INDEPENDENT_FG_OUTPUT_LIMIT_STATUS_DXGI || size != sizeof(status)) return E_INVALIDARG;
          status = *static_cast<const backend::OutputLimitStatusDxgi*>(data);
          return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Present(UINT, UINT flags) override {
          if ((flags & DXGI_PRESENT_TEST) != 0) {
            ++tests;
            return S_OK;
          }
          ++base_calls;
          const auto result = std::exchange(next_result, S_OK);
          if (result == S_OK) {
            ++native_presents;
            if (std::exchange(ready_i, 0) != 0) {
              ++owner->status.generated_callbacks;
              native_presents += native_interpolation;
            }
          }
          return result;
        }

        HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* count) override {
          *count = native_presents;
          return S_OK;
        }

        UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return 0; }
      } chain;

      using namespace std::chrono_literals;
      backend::fg_dx12::Window owner;
      owner.swapchain = &chain;
      owner.primary_owned = false;
      owner.output_limit_source_active = true;
      chain.owner = &owner;
      chain.request.read_current = +[](uintptr_t frontend) noexcept -> uint32_t {
        auto& limit = *reinterpret_cast<LimitSwapchain*>(frontend);
        if (++limit.cap_reads == limit.withdraw_on_read) limit.live_fps = 0;
        return limit.owns_limit ? limit.live_fps : 0u;
      };
      chain.request.frontend = reinterpret_cast<uintptr_t>(&chain);
      backend::WindowReceiptDx12 receipt{.backend_sequence = 1, .generation_scheduled = true};
      const auto present = [&](UINT flags = 0) { return NexusTemporalPresentWindowDx12(&owner, 0, flags, &receipt); };
      require(present(DXGI_PRESENT_TEST) == S_OK && chain.tests == 1 && chain.base_calls == 0
                  && chain.status.limit.owner == backend::PacingOwner::UNCONFIRMED,
              "DXGI TEST leaves an unbound FFX cap untouched");
      chain.ready_i = 1;
      require(present() == S_OK && chain.native_presents == 2 && chain.status.limit.target_fps == 20
                  && chain.status.limit.owner == backend::PacingOwner::NEXUS,
              "FFX source budget binds on accepted B and real SDK interpolation evidence");
      receipt.backend_sequence = 2;
      chain.ready_i = 2;
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING && chain.base_calls == 1
                  && receipt.backend_sequence == 2 && chain.status.limit.software_waits == 0,
              "busy source budget leaves the same IP input and SDK untouched");
      const auto paced_start = backend::fg_limit::Clock::now();
      require(present() == S_OK && chain.native_presents == 4 && chain.status.limit.software_waits == 1
                  && backend::fg_limit::Clock::now() - paced_start >= 75ms,
              "two submitted pictures share one 100ms source turn");
      receipt.backend_sequence = 3;
      require(present() == S_OK && chain.native_presents == 5 && chain.status.limit.software_waits == 2
                  && owner.output_limit_budget.NextBaseFrames(true) == 1,
              "a scheduled pair without an SDK I receipt charges the one real B");
      const auto before_busy = owner.output_limit_clock.Deadline(20, 1);
      std::this_thread::sleep_until(before_busy);
      chain.next_result = DXGI_ERROR_WAS_STILL_DRAWING;
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
                  && owner.output_limit_clock.Deadline(20, 1) == before_busy,
              "SDK busy does not advance the source clock");
      chain.request.buffer_generation = 2;
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && chain.status.buffer_generation == 2
                  && chain.status.limit.software_waits == 0,
              "new physical generation starts with zero old budget debt");
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING, "the same retained B has cap debt");
      chain.live_fps = 0;
      const auto cap_reads = chain.cap_reads;
      require(present(DXGI_PRESENT_TEST) == S_OK && chain.cap_reads == cap_reads
                  && chain.status.limit.target_fps == 20,
              "DXGI TEST does not refresh or mutate the held budget");
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && chain.request.target_fps == 20
                  && chain.status.limit.target_fps == 0 && chain.status.limit.owner == backend::PacingOwner::UNCONFIRMED,
              "the same B sees zero without a new Prepare or private request");
      chain.live_fps = 20;
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && chain.status.limit.target_fps == 20
                  && present(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING,
              "same bound frontend can re-enable the cap and acquire new debt");
      chain.owns_limit = false;
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && chain.status.limit.target_fps == 0
                  && chain.status.limit.owner == backend::PacingOwner::UNCONFIRMED,
              "foreign takeover withdraws the cap before retrying the same B");
      chain.owns_limit = true;
      chain.live_fps = 2;
      require(present() == S_OK && chain.status.limit.target_fps == 2, "blocking cap begins with an accepted B");
      chain.withdraw_on_read = chain.cap_reads + 2;
      require(present() == S_OK && chain.cap_reads == chain.withdraw_on_read && chain.status.limit.target_fps == 0
                  && chain.status.limit.software_waits == 0,
              "blocking Present re-reads zero while waiting and discards the former turn");
      chain.live_fps = 20;
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK, "re-enabled owned output starts a new source turn");
      receipt.generation_scheduled = false;
      NexusTemporalDisableWindowDx12(&owner);
      const auto before_fallback = chain.native_presents;
      require(!owner.output_limit_source_active
                  && present(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
                  && chain.native_presents == before_fallback && chain.status.limit.target_fps == 20,
              "frontend generation disable on a missing guide retains the owned B's budget");
      require(present() == S_OK && chain.native_presents == before_fallback + 1
                  && chain.status.limit.software_waits == 1 && owner.output_limit_budget.NextBaseFrames(true) == 1,
              "the retained physical B pays for one frame");
      chain.owns_limit = false;
      NexusTemporalDisableWindowDx12(&owner);
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && chain.status.limit.target_fps == 0
                  && chain.status.limit.owner == backend::PacingOwner::UNCONFIRMED,
              "revoked ownership ignores a stale nonzero request");
      owner.output_limit_source_active = true;
      chain.owns_limit = true;
      chain.live_fps = 0;
      require(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && chain.status.limit.software_waits == 0,
              "zero cap passes the original call");

      chain.live_fps = 5;
      const auto begin_media = [&](uint64_t sequence) {
        owner.media_present = {.source = {.timing = {.identified = true}, .epoch = 3, .sequence = sequence},
                               .missed_interpolation = true};
        receipt = {.source_epoch = 3, .source_sequence = sequence};
        owner.PresentMediaInterpolation(0, 0, chain.native_presents, receipt);
      };
      const auto native_before_media = chain.native_presents;
      begin_media(1);
      const auto due_b = owner.output_limit_clock.Deadline(5, 1);
      const auto two_more_turns = owner.output_limit_clock.Deadline(5, 2);
      require(chain.status.limit.owner == backend::PacingOwner::NEXUS && owner.status.media_generated_presents == 1
                  && chain.native_presents == native_before_media + 1 && receipt.generation_scheduled,
              "real manual I starts its own cap turn before B attempts to present");
      chain.next_result = DXGI_ERROR_WAS_STILL_DRAWING;
      const auto busy_b = present();
      NexusTemporalObserveWindowPresentDx12(&owner, busy_b);
      require(busy_b == DXGI_ERROR_WAS_STILL_DRAWING && owner.output_limit_clock.Deadline(5, 1) == due_b
                  && owner.status.media_generated_presents == 1 && owner.status.accepted_app_presents == 0,
              "busy B leaves accepted I charged and leaves B pending");
      const auto accepted_b = present();
      const auto returned_b = backend::fg_limit::Clock::now();
      NexusTemporalObserveWindowPresentDx12(&owner, accepted_b);
      require(accepted_b == S_OK && returned_b >= due_b && returned_b < two_more_turns
                  && chain.native_presents == native_before_media + 2 && owner.status.media_generated_presents == 1
                  && owner.status.accepted_app_presents == 1 && chain.status.limit.software_waits == 1,
              "retried B spends only one turn without sending or charging I again");

      begin_media(2);
      const auto due_after_second_i = owner.output_limit_clock.Deadline(5, 1);
      chain.next_result = DXGI_ERROR_DEVICE_REMOVED;
      const auto failed_b = present();
      NexusTemporalObserveWindowPresentDx12(&owner, failed_b);
      require(failed_b == DXGI_ERROR_DEVICE_REMOVED && owner.output_limit_clock.Deadline(5, 1) == due_after_second_i
                  && chain.native_presents == native_before_media + 3 && owner.status.media_generated_presents == 2
                  && owner.status.accepted_app_presents == 1 && !owner.media_present.source.timing.identified,
              "terminal B clears the pending source while preserving its already accepted manual I");

      chain.live_fps = 200;
      chain.native_interpolation = false;
      const auto before_composed = owner.status.generated_callbacks;
      const auto before_physical = chain.native_presents;
      for (uint32_t sequence = 1; sequence <= 9; ++sequence) {
        const bool composited = (sequence % 2 != 0);
        receipt = {.backend_sequence = sequence, .generation_scheduled = composited};
        if (composited) chain.ready_i = sequence;
        else NexusTemporalDisableWindowDx12(&owner);
        require(present() == S_OK, "physical baseline with SDK-composed I");
      }
      require(owner.status.generated_callbacks == before_composed + 5 && chain.native_presents == before_physical + 9
                  && owner.output_limit_budget.NextBaseFrames(true) == 1,
              "interleaved generation disable and unpresented compositions each cost one physical B");
      ++chain.native_presents;  // A delayed real I from an earlier pair.
      receipt = {.backend_sequence = 10};
      const auto late_i_due = owner.output_limit_clock.Deadline(200, 2);
      require(present() == S_OK && backend::fg_limit::Clock::now() >= late_i_due
                  && chain.native_presents == before_physical + 11 && owner.output_limit_budget.NextBaseFrames(true) == 1,
              "a preceding late I uses one extra turn and does not change later group size");

      backend::ffx_pacing::SourceOutputBudget asynchronous;
      asynchronous.Observe(100);
      require(asynchronous.AcceptBase(101, true) == 1 && asynchronous.AcceptBase(std::nullopt, true) == 1,
              "B remains accounted when the driver sample is unavailable");
      asynchronous.Observe(103);
      require(asynchronous.NextBaseFrames(true) == 2 && asynchronous.AcceptBase(103, true) == 2
                  && asynchronous.AcceptBase(105, true) == 1,
              "a proved late I stays paid when a queued B subsequently catches up");
      asynchronous.AcceptManualInterpolation(105, 106);
      require(asynchronous.AcceptBase(107, false) == 1 && asynchronous.NextBaseFrames(true) == 1,
              "the aggregate counter cannot charge a manual I already paid separately");

      backend::ffx_pacing::PhysicalOutputLimit physical;
      physical.Configure(20);
      require(!physical.Read().executing, "request alone does not identify the Vulkan physical executor");
      {
        const auto turn = physical.BeforePresent();
        require(!physical.Read().executing && !turn.waited, "first physical attempt has no prior debt or acceptance");
        physical.Accepted(turn, backend::fg_limit::Clock::now());
        require(physical.Read().executing, "first accepted physical picture starts tracking the active cap");
      }
      {
        const auto turn = physical.BeforePresent();
        require(turn.waited, "second actual picture on this output waits for the shared physical cap");
        physical.Accepted(turn, backend::fg_limit::Clock::now());
      }
      require(physical.Read().software_waits == 1, "physical gate counts only an accepted wait");
      physical.Configure(0);
      const auto bypass = physical.BeforePresent();
      require(!bypass.writer.owns_lock() && !physical.Read().executing && physical.Read().software_waits == 0,
              "zero physical cap withdraws the owner and wait state");
      std::cout << "FFX_OUTPUT_LIMIT_CONTRACT DXGI=source Vulkan=physical 2x=2 B-only=1\n";
      return 0;
    }
    if (std::wstring_view(arguments[1]) == L"--media-scheduling-contract") {
      struct TestSwapchain final : DriverSwapchain {
        TestSwapchain() : DriverSwapchain(nullptr, nullptr) {}

        UINT count = 0, sync = 0, flags = 0;
        HRESULT result = S_OK;

        HRESULT STDMETHODCALLTYPE Present(UINT sync_interval, UINT present_flags) override {
          ++count;
          sync = sync_interval;
          flags = present_flags;
          return result;
        }

        HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return DXGI_ERROR_NOT_FOUND; }
        UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return 0; }
      } chain;

      unsigned configurations = 0;
      backend::fg_dx12::Window owner;
      owner.swapchain = &chain;
      owner.primary_owned = false;
      owner.generation_context = &configurations;
      owner.configure = +[](ffxContext* context, const ffxConfigureDescHeader* descriptor) -> ffxReturnCode_t {
        const auto* configuration = reinterpret_cast<const ffxConfigureDescFrameGeneration*>(descriptor);
        if (descriptor->type != FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION || configuration->frameGenerationEnabled) {
          return FFX_API_RETURN_ERROR_PARAMETER;
        }
        ++*static_cast<unsigned*>(*context);
        return FFX_API_RETURN_OK;
      };
      owner.destroy = +[](ffxContext*, const ffxAllocationCallbacks*) -> ffxReturnCode_t { return FFX_API_RETURN_OK; };
      owner.provider_configured = true;
      owner.history_valid = true;
      owner.status.backend_sequence = 7;
      LARGE_INTEGER frequency{};
      require(QueryPerformanceFrequency(&frequency) != FALSE, "QPC frequency");
      owner.media_qpc_frequency = frequency.QuadPart;
      const auto now = backend::fg_dx12::PresentCounter();

      // Unused resource address. None of the cases has a valid I display slot,
      // so none can enter the SDK recording path or touch this COM address.
      auto* untouched = reinterpret_cast<ID3D12Resource*>(&configurations);
      backend::WindowFrameDx12 input{
          .final_color = untouched, .motion = untouched, .depth = untouched, .source_epoch = 2, .source_sequence = 1,
          .color_version = 101, .frame_time_ms = 1'000.f, .motion_scale_x = 32.f, .motion_scale_y = 32.f,
          .media = {.identified = true, .observed_timing = true, .base_due_qpc = now + frequency.QuadPart / 4}};
      backend::WindowReceiptDx12 receipt;
      const auto prepare_base = [&](backend::WindowResult result) {
        require(NexusTemporalPrepareWindowDx12(&owner, &input, &receipt) == result, "base fallback result");
        require(receipt.source_epoch == input.source_epoch && receipt.source_sequence == input.source_sequence
                    && receipt.color_version == input.color_version,
                "accepted base color identity");
        require(!receipt.first_color_read_submitted && !receipt.generation_scheduled && !receipt.reset_to_scratch,
                "no SDK/history receipt without an actual dispatch");
      };
      const auto present_base = [&](UINT sync_interval, UINT present_flags) {
        const auto count_before = chain.count;
        const auto hr = NexusTemporalPresentWindowDx12(&owner, sync_interval, present_flags, &receipt);
        require(hr == chain.result && chain.count == count_before + 1 && chain.sync == sync_interval && chain.flags == present_flags,
                "one original base Present with unchanged flags and result");
        NexusTemporalObserveWindowPresentDx12(&owner, hr);
      };
      prepare_base(backend::WindowResult::MEDIA_BASE_ONLY);
      require(owner.media_present.base_due == 0 && owner.media_present.interpolation_due == 0, "no inferred output deadline");
      present_base(1, 0);
      require(owner.media_timer == nullptr && configurations == 1, "one mode switch and no inferred deadline wait");

      ++input.color_version;
      prepare_base(backend::WindowResult::REPEATED);
      present_base(1, 0);
      require(owner.status.media_generation_misses == 0, "a new subtitle alone is not a media pair");

      ++input.source_sequence;
      ++input.color_version;
      input.media.base_due_qpc = now - frequency.QuadPart / 4;
      prepare_base(backend::WindowResult::MEDIA_BASE_ONLY);
      chain.result = DXGI_ERROR_WAS_STILL_DRAWING;
      present_base(0, DXGI_PRESENT_DO_NOT_WAIT);
      require(owner.accepted_media.sequence == 1 && owner.status.media_generation_misses == 0,
              "nonblocking retry does not accept or count a missed pair");
      chain.result = S_OK;
      present_base(0, DXGI_PRESENT_DO_NOT_WAIT);
      require(owner.accepted_media.sequence == 2 && owner.status.media_generation_misses == 1
                  && owner.status.prepared_sources == 0 && owner.status.backend_sequence == 7 && configurations == 1,
              "missed observed pair advances actual B only, without reconfiguring or inventing FI history");

      ++input.source_sequence;
      ++input.color_version;
      input.enabled = false;
      input.motion = nullptr;
      input.depth = nullptr;
      require(NexusTemporalPrepareWindowDx12(&owner, &input, &receipt) == backend::WindowResult::MEDIA_BASE_ONLY
                  && receipt.source_sequence == input.source_sequence && receipt.color_version == input.color_version,
              "closed observed base is admitted without generation guides");
      present_base(1, 0);
      require(owner.accepted_media.sequence == 3 && owner.status.media_generation_misses == 1
                  && owner.status.prepared_sources == 0 && !owner.status.enabled && !receipt.generation_scheduled
                  && !receipt.first_color_read_submitted,
              "no guide-free base is counted as a requested or prepared interpolation");
      input.enabled = true;
      input.motion = untouched;
      input.depth = untouched;

      ++input.source_epoch;
      input.source_sequence = 1;
      ++input.color_version;
      input.discontinuity = true;
      prepare_base(backend::WindowResult::MEDIA_BASE_ONLY);
      present_base(2, DXGI_PRESENT_RESTART);
      require(owner.status.media_generation_misses == 1, "a seek is not a missed interpolation");

      // Genuine relative PTS carries clock=0 too. Its existing midpoint is
      // retained; the stale pair here deliberately stays base-only.
      input.discontinuity = false;
      input.media.observed_timing = false;
      input.media.base_due_qpc = now - frequency.QuadPart;
      ++input.color_version;
      prepare_base(backend::WindowResult::MEDIA_BASE_ONLY);
      present_base(1, 0);
      ++input.source_sequence;
      ++input.color_version;
      input.media.base_due_qpc += frequency.QuadPart / 4;
      prepare_base(backend::WindowResult::MEDIA_BASE_ONLY);
      require(owner.media_present.interpolation_due == std::midpoint(now - frequency.QuadPart, input.media.base_due_qpc),
              "unclocked public PTS retains its timeline instead of being classified as observed");
      present_base(1, 0);
      input.enabled = false;
      input.media = {};
      require(NexusTemporalPrepareWindowDx12(&owner, &input, &receipt) == backend::WindowResult::DISABLED,
              "unidentified ordinary input keeps its disabled result");
      std::cout << "MEDIA_SCHEDULING_CONTRACT accepted=" << owner.status.accepted_app_presents
                << " native_calls=" << chain.count << " mode_configurations=" << configurations
                << " actual_dispatches=" << owner.status.prepared_sources << " missed_pairs=" << owner.status.media_generation_misses << '\n';
      return 0;
    }
    const auto gui_mode = std::wstring_view(arguments[1]);
    const bool managed_latency = gui_mode == L"--dx11-managed-latency";
    const bool managed_first_read = gui_mode == L"--dx11-managed-first-read";
    const bool managed_gui_reader = gui_mode == L"--dx11-managed-gui-reader";
    const bool managed_resize_retry = gui_mode == L"--dx11-managed-resize-retry";
    const bool managed_fullscreen_repeat = gui_mode == L"--dx11-managed-fullscreen-repeat";
    const bool managed_resize_buffer_count = gui_mode == L"--dx11-managed-resize-buffer-count";
    const bool managed_dx11 = managed_latency || managed_first_read || managed_gui_reader || managed_resize_retry
                              || managed_fullscreen_repeat || managed_resize_buffer_count;
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    if (gui_mode == L"--fsr-hudless") {
      d3d12_test::Gpu gpu;
      ComPtr<ID3D12InfoQueue> errors;
      gpu.device.As(&errors);
      static ffxConfigureDescFrameGeneration configuration;
      static ffxDispatchDescFrameGeneration dispatch;
      static backend::FsrHudlessDx12 layer;
      const auto resolve = +[](IDXGISwapChain4* application, const backend::WindowFrameDx12* frame,
                               backend::FsrHudlessDx12* result) noexcept {
        if (!application || frame->source_epoch != 1 || !layer.texture) return false;
        *result = layer;
        return true;
      };
      const auto pixels = [&](ID3D12Resource* image, D3D12_RESOURCE_STATES state) {
        const auto transfer = gpu.CreateTextureTransfer(image);
        gpu.Transition(image, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(image, transfer);
        gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
        gpu.Submit();
        return gpu.ReadTexture(transfer);
      };
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
      for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}) {
        ComPtr<IDXGISwapChain4> chain;
        require(SUCCEEDED(gpu.Swapchain(format).As(&chain)), "FSR offscreen swapchain");
        FsrSignalQueue fault;
        fault.real = gpu.queue.Get();
        backend::fg_dx12::Window owner;
        owner.swapchain = chain.Get();
        owner.primary_owned = false;
        owner.device = gpu.device;
        owner.queue = gpu.queue;
        require(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&owner.fence))), "FSR fence");
        owner.create = +[](ffxContext* context, ffxCreateContextDescHeader*, const ffxAllocationCallbacks*) -> ffxReturnCode_t {
          *context = &configuration;
          return FFX_API_RETURN_OK;
        };
        owner.configure = +[](ffxContext*, const ffxConfigureDescHeader* header) -> ffxReturnCode_t {
          if (header->type == FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION) {
            configuration = *reinterpret_cast<const ffxConfigureDescFrameGeneration*>(header);
          }
          return FFX_API_RETURN_OK;
        };
        owner.dispatch = +[](ffxContext*, const ffxDispatchDescHeader* header) -> ffxReturnCode_t {
          if (header->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION) {
            dispatch = *reinterpret_cast<const ffxDispatchDescFrameGeneration*>(header);
          }
          return FFX_API_RETURN_OK;
        };
        owner.query = +[](ffxContext*, ffxQueryDescHeader*) -> ffxReturnCode_t { return FFX_API_RETURN_ERROR_PARAMETER; };
        owner.destroy = +[](ffxContext*, const ffxAllocationCallbacks*) -> ffxReturnCode_t { return FFX_API_RETURN_OK; };
        const bool pq = format == DXGI_FORMAT_R10G10B10A2_UNORM;
        const bool linear = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        owner.color_space = (pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                               : linear ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        const uint32_t transfer = (pq ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_PQ
                                 : linear ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB);
        require(owner.CreateFeature(), "FSR storage");
        const auto baseline = owner.status.gpu_memory_bytes;
        const auto color = gpu.Texture(8, 8, format);
        const auto scene = gpu.Texture(8, 8, format);
        const auto game = gpu.Texture(8, 8, format);
        const auto gui = gpu.Texture(8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT);
        const auto motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, read);
        const auto depth = gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT, read);
        gpu.Write(color.Get(), 0x21);
        gpu.Write(scene.Get(), 0x33);
        gpu.Write(game.Get(), 0x42);
        gpu.Write(gui.Get(), 0);
        gpu.Transition(scene.Get(), common, read);
        gpu.Submit();
        ComPtr<ID3D12Resource> base;
        require(SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&base))), "FSR physical B");
        backend::WindowFrameDx12 frame{.final_color = color.Get(), .motion = motion.Get(), .depth = depth.Get(),
            .source_epoch = 1, .frame_time_ms = 16.f, .motion_scale_x = 8.f, .motion_scale_y = 8.f,
            .minimum_luminance = .05f, .maximum_luminance = 1200.f, .color_space = owner.color_space};
        const auto prepare = [&](bool separate_gui = false) {
          backend::WindowReceiptDx12 receipt;
          ++frame.source_sequence;
          ++frame.color_version;
          const auto result = PrepareWindowWithHostGuiDx12(&owner, &frame, &receipt, separate_gui ? game.Get() : nullptr,
              separate_gui ? gui.Get() : nullptr, resolve, chain.Get());
          require((result == backend::WindowResult::WARMING || result == backend::WindowResult::READY)
                  && receipt.first_color_read_submitted && receipt.first_read_value, "FSR prepare accepted with read fence");
          gpu.Submit();
          require(receipt.first_read_fence->GetCompletedValue() >= receipt.first_read_value, "FSR release covers HUD-less read");
          return receipt;
        };
        layer = {.texture = scene.Get(), .state = read, .producer_fence = gpu.fence.Get(), .producer_value = gpu.serial};
        require(prepare().reset_to_scratch && configuration.HUDLessColor.resource == owner.slots[0].color.Get()
                    && dispatch.presentColor.resource == base.Get() && dispatch.backbufferTransferFunction == transfer
                    && dispatch.minMaxLuminance[1] == 1200.f && owner.status.gpu_memory_bytes == baseline,
                "FSR scratch distinguishes current B from the slot-owned HUD-less guide");
        require(pixels(owner.slots[0].color.Get(), read) == pixels(scene.Get(), read)
                && pixels(base.Get(), common) == pixels(color.Get(), common), "FSR preserved both input colors");
        for (int i = 0; i < 6; ++i) {
          require(!prepare().reset_to_scratch, "FSR steady guide history");
        }
        ffxDispatchDescFrameGeneration callback{
            .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION},
            .presentColor = backend::fg_dx12::Resource(base.Get(), FFX_API_RESOURCE_STATE_PRESENT),
            .minMaxLuminance = {.01f, 850.f}, .frameID = configuration.frameID};
        require(configuration.frameGenerationEnabled
                    && configuration.frameGenerationCallback(&callback, configuration.frameGenerationCallbackUserContext) == FFX_API_RETURN_OK
                    && dispatch.presentColor.resource == base.Get() && dispatch.backbufferTransferFunction == transfer
                    && dispatch.minMaxLuminance[1] == 850.f, "FSR real callback uses B and retains output metadata");
        require(prepare(true).reset_to_scratch && configuration.HUDLessColor.resource == owner.slots[0].hudless.Get()
                    && dispatch.presentColor.resource == owner.slots[0].color.Get()
                    && pixels(owner.slots[0].color.Get(), read) == pixels(game.Get(), common)
                    && pixels(owner.slots[0].hudless.Get(), read) == pixels(scene.Get(), read)
                    && pixels(base.Get(), common) == pixels(color.Get(), common), "FSR keeps host GUI separate from game HUD");
        const auto mismatch = gpu.Texture(4, 4, format);
        const auto gui_desc = gui->GetDesc();
        const auto gui_bytes = gpu.device->GetResourceAllocationInfo(0, 1, &gui_desc).SizeInBytes;
        layer = {.texture = mismatch.Get()};
        require(prepare().reset_to_scratch && !configuration.HUDLessColor.resource && !owner.slots[0].hudless
                    && owner.status.gpu_memory_bytes == baseline + gui_bytes,
                "FSR ignores partial guides and retires the auxiliary snapshot");
        if (linear) {
          const auto white = gpu.Texture(8, 8, DXGI_FORMAT_R10G10B10A2_UNORM);
          gpu.Write(white.Get(), 0xff);
          gpu.Submit();
          layer = {.texture = white.Get(), .color_transform = {.mode = 5, .output = 2}, .transform_color = true};
          require(prepare().reset_to_scratch && configuration.HUDLessColor.resource, "FSR HDR conversion");
          const auto values = pixels(owner.slots[0].hudless.Get(), read);
          std::array<uint16_t, 4> sample{};
          std::memcpy(sample.data(), values.data(), sizeof(sample));
          require(sample[0] == 0x57d0 && sample[1] == 0x57d0 && sample[2] == 0x57d0 && sample[3] == 0x3c00,
                  "FSR converted PQ white to linear 125.0 with alpha intact");
          layer.color_transform.mode = 3;
          require(prepare().reset_to_scratch && !configuration.HUDLessColor.resource
                      && pixels(base.Get(), common) == pixels(color.Get(), common), "FSR drops an unsupported H without losing B");
        }
        if (!linear && !pq) {
          owner.queue = &fault;
          layer = {.texture = scene.Get(), .state = read};
          const auto failed_read = [&](uint32_t failures) {
            fault.failures = failures;
            ++frame.source_sequence;
            ++frame.color_version;
            backend::WindowReceiptDx12 failed;
            require(PrepareWindowWithHostGuiDx12(&owner, &frame, &failed, game.Get(), gui.Get(), resolve, chain.Get())
                        == backend::WindowResult::FAILED && failed.result == backend::WindowResult::FAILED
                        && !failed.generation_scheduled && failed.source_epoch == frame.source_epoch
                        && failed.source_sequence == frame.source_sequence && failed.color_version == frame.color_version,
                    "Failed FSR Signal preserves the source identity without claiming generation");
            return failed;
          };
          const auto repaired = failed_read(1);
          require(repaired.first_read_fence == owner.fence.Get() && repaired.first_read_value == owner.submitted
                      && owner.signaled == owner.submitted && fault.executions == 1 && SUCCEEDED(owner.Wait()),
                  "FSR reseals the executed read without replaying it");
          auto late = failed_read(2);
          require(!late.first_read_fence && !late.first_read_value && owner.unsealed.hudless.Get() == scene.Get(),
                  "FSR does not hand an unqueued wait to the frontend");
          const auto present = NexusTemporalPresentWindowDx12(&owner, 0, DXGI_PRESENT_DO_NOT_WAIT, &late);
          require((SUCCEEDED(present) || present == DXGI_ERROR_WAS_STILL_DRAWING) && late.result == backend::WindowResult::FAILED
                      && late.first_read_fence == owner.fence.Get() && late.first_read_value == owner.submitted
                      && owner.signaled == owner.submitted && fault.executions == 2,
                  "FSR Present can publish a later sealed read for the same failed frame");
          require(SUCCEEDED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&base))), "FSR current B");
          const auto missing = failed_read(3);
          const auto tail = owner.submitted;
          require(!missing.first_read_fence && !missing.first_read_value && fault.executions == 3
                      && owner.signaled < tail && owner.unsealed.hudless.Get() == scene.Get()
                      && owner.unsealed.base.Get() == color.Get() && owner.unsealed.scene.Get() == game.Get()
                      && owner.unsealed.gui.Get() == gui.Get(), "FSR retains borrowed inputs without advertising an unqueued value");
          NexusTemporalBeginWindowResizeDx12(&owner);
          require(FAILED(static_cast<HRESULT>(owner.status.sdk_return_code)) && owner.signaled < tail
                      && owner.generation_context && !owner.slots.empty() && owner.unsealed.destination.Get() == base.Get(),
                  "FSR resize declines an unsealed tail on a live device");
          NexusTemporalBeginWindowResizeDx12(&owner);
          require(SUCCEEDED(static_cast<HRESULT>(owner.status.sdk_return_code)) && owner.signaled == tail
                      && owner.fence->GetCompletedValue() >= tail && !owner.unsealed.hudless && !owner.generation_context
                      && owner.slots.empty() && fault.executions == 3, "FSR resize releases operands only after recovery");
        }
        layer = {};
      }
      if (errors) {
        for (uint64_t i = 0; i < errors->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
          size_t size = 0;
          errors->GetMessage(i, nullptr, &size);
          std::vector<uint8_t> storage(size);
          auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
          errors->GetMessage(i, message, &size);
          require(message->Severity > D3D12_MESSAGE_SEVERITY_ERROR, message->pDescription);
        }
      }
      std::cout << "PASS FSR HUD-less and host GUI SDR/PQ/scRGB WARP+MOCK\n";
      return 0;
    }
    ComPtr<IDXGIFactory6> factory;
    require(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))), "DXGI unavailable");
    ComPtr<IDXGIAdapter1> adapter;
#if defined(NR_NEXUS_TEST_WARP_ONLY)
    constexpr bool use_warp = true;
#else
    const bool use_warp = managed_dx11;
#endif
    if (use_warp) {
      require(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))), "WARP adapter missing");
    } else {
      require(SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))), "Native adapter missing");
    }
    DXGI_ADAPTER_DESC1 adapter_description{};
    adapter->GetDesc1(&adapter_description);
    require(!use_warp || (adapter_description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0,
            "Software fixture requires a software adapter");
    require(!native_output_limit || (adapter_description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0,
            "Native output-limit fixture requires a hardware adapter");
    std::wcout << L"Adapter=" << adapter_description.Description << L'\n';
    ComPtr<ID3D12Device> device;
    require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))), "Device creation failed");
    ComPtr<ID3D12InfoQueue> errors;
    device.As(&errors);
    ComPtr<ID3D12CommandQueue> queue;
    const D3D12_COMMAND_QUEUE_DESC queue_description{};
    require(SUCCEEDED(device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&queue))), "Queue creation failed");
    const auto instance = GetModuleHandleW(nullptr);
    const WNDCLASSW window_class{.lpfnWndProc = DefWindowProcW, .hInstance = instance, .lpszClassName = L"NexusTemporalNativeWindow"};
    RegisterClassW(&window_class);
    if (managed_dx11) {
      constexpr UINT width = 64, height = 96;
      constexpr auto waitable_flag = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
      const backend::WindowFunctionsDx12 functions{
          .create = +[](const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
            auto& peer = *static_cast<ManagedDx11Peer*>(info->observer_context);
            ComPtr<IDXGIFactory2> factory;
            ComPtr<IDXGISwapChain1> chain;
            ComPtr<IDXGISwapChain4> native;
            auto native_description = *info->description;
            if (peer.test_physical_buffer_count != 0) native_description.BufferCount = peer.test_physical_buffer_count;
            if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory)))
                || FAILED(factory->CreateSwapChainForHwnd(info->queue, info->window, &native_description, nullptr, nullptr, &chain))
                || FAILED(chain.As(&native))) return backend::WindowResult::FAILED;
            peer.physical.Attach(new (std::nothrow) Dx11CapacityChain(native.Get()));
            peer.receiver.Attach(new (std::nothrow) Dx11CapacityChain(native.Get(), &peer.receiver_access));
            if (peer.physical == nullptr || peer.receiver == nullptr
                || peer.physical->capacity == nullptr || peer.receiver->capacity == nullptr) return backend::WindowResult::FAILED;
            peer.receiver->virtual_limit = info->description->BufferCount;
            IDXGISwapChain2* latency_chain = peer.physical.Get();
            const backend::XeFGHandoffDx12 handoff{
                .select_base = +[](void* owner) noexcept {
                  auto& peer = *static_cast<ManagedDx11Peer*>(owner);
                  ++peer.legacy_selects;
                  return peer.host_base;
                },
                .output_control = +[](void* owner) noexcept -> IDXGISwapChain4* {
                  return static_cast<ManagedDx11Peer*>(owner)->physical.Get();
                }};
            const backend::XeFGSelectBaseWithFlagsDx12 select = +[](void* owner, UINT flags) noexcept {
              auto& peer = *static_cast<ManagedDx11Peer*>(owner);
              ++peer.selects;
              peer.selected_flags = flags;
              peer.host_base = peer.request_host_base;
              return peer.host_base;
            };
            const backend::standalone_xefg_output::ResizeBuffersRouteDx12 resize{
                .begin = +[](void* owner) noexcept {
                  auto& peer = *static_cast<ManagedDx11Peer*>(owner);
                  ++peer.resize_begins;
                  return peer.app_ack_pending ? backend::standalone_xefg_output::RESIZE_PRESERVES_RETRY : S_OK;
                },
                .resize = +[](void* owner, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) noexcept {
                  auto& peer = *static_cast<ManagedDx11Peer*>(owner);
                  ++peer.resizes;
                  const auto result = std::exchange(peer.next_resize, S_OK);
                  if (result != S_OK) return result;
                  peer.native_resize_count = count;
                  const auto resized = peer.physical->ResizeBuffers(count, width, height, format, flags);
                  if (SUCCEEDED(resized)) peer.app_ack_pending = false;
                  return resized;
                }};
            if (FAILED(peer.receiver->SetPrivateData(backend::XEFG_APPLICATION_LATENCY_CHAIN_DXGI,
                                                      sizeof(latency_chain), &latency_chain))
                || FAILED(peer.receiver->SetPrivateData(backend::XEFG_SELECT_BASE_DXGI, sizeof(handoff), &handoff))
                || FAILED(peer.receiver->SetPrivateData(backend::XEFG_SELECT_BASE_WITH_FLAGS_DXGI, sizeof(select), &select))
                || FAILED(peer.receiver->SetPrivateData(backend::standalone_xefg_output::RESIZE_BUFFERS_ROUTE_DXGI,
                                                       sizeof(resize), &resize))) return backend::WindowResult::FAILED;
            if (peer.enable_checked_window_change) {
              const backend::standalone_xefg_output::BeginWindowChangeDx11 begin = +[](void* context) noexcept {
                auto& peer = *static_cast<ManagedDx11Peer*>(context);
                ++peer.checked_window_begins;
                return std::exchange(peer.next_window_change, S_OK);
              };
              const backend::standalone_xefg_output::BeginWindowChangeDx11 begin_explicit_resize = +[](void* context) noexcept {
                auto& peer = *static_cast<ManagedDx11Peer*>(context);
                ++peer.explicit_resize_begins;
                return peer.app_ack_pending ? backend::standalone_xefg_output::RESIZE_PRESERVES_RETRY : S_OK;
              };
              if (FAILED(peer.receiver->SetPrivateData(backend::standalone_xefg_output::BEGIN_WINDOW_CHANGE_DX11_DXGI,
                                                      sizeof(begin), &begin))
                  || FAILED(peer.receiver->SetPrivateData(backend::standalone_xefg_output::BEGIN_EXPLICIT_RESIZE_DX11_DXGI,
                                                         sizeof(begin_explicit_resize), &begin_explicit_resize))) {
                return backend::WindowResult::FAILED;
              }
            }
            if (peer.read_gui_in_prepare && FAILED(peer.receiver->SetPrivateData(backend::HOST_GUI_COMPLETE_BASE_DXGI,
                    sizeof(backend::HOST_GUI_COMPLETE_BASE_DXGI_VERSION), &backend::HOST_GUI_COMPLETE_BASE_DXGI_VERSION))) {
              return backend::WindowResult::FAILED;
            }
            if (peer.gui_reader_on_bridge && FAILED(peer.receiver->SetPrivateData(backend::HOST_GUI_READS_END_IN_PREPARE_DXGI,
                    sizeof(backend::HOST_GUI_READS_END_IN_PREPARE_DXGI_VERSION), &backend::HOST_GUI_READS_END_IN_PREPARE_DXGI_VERSION))) {
              return backend::WindowResult::FAILED;
            }
            *owner = &peer;
            *output = peer.receiver.Get();
            (*output)->AddRef();
            return backend::WindowResult::READY;
          },
          .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
            auto& peer = *static_cast<ManagedDx11Peer*>(owner);
            ++peer.prepared;
            peer.app_ack_pending = false;
            peer.input = *frame;
            *receipt = {.result = backend::WindowResult::READY, .source_epoch = frame->source_epoch,
                        .source_sequence = frame->source_sequence, .color_version = frame->color_version};
            if (peer.read_gui_in_prepare && frame->source_sequence == peer.read_attempt
                && (!frame->enabled || frame->final_color != frame->complete_base
                    || FAILED(peer.SubmitFirstRead(frame->ui, D3D12_RESOURCE_STATE_COMMON, receipt)))) {
              receipt->result = backend::WindowResult::FAILED;
            }
            return receipt->result;
          },
          .disable = +[](void* owner) noexcept { ++static_cast<ManagedDx11Peer*>(owner)->disables; },
          .observe_present = +[](void*, HRESULT) noexcept {},
          .begin_resize = +[](void* owner) noexcept { ++static_cast<ManagedDx11Peer*>(owner)->legacy_resize_begins; },
          .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return backend::WindowResult::READY; },
          .query = +[](void*, backend::WindowStatusDx12* status) noexcept { *status = {}; },
          .destroy = +[](void*) noexcept {},
          .present = +[](void* owner, UINT sync, UINT flags, backend::WindowReceiptDx12* receipt) noexcept {
            auto& peer = *static_cast<ManagedDx11Peer*>(owner);
            if ((flags & DXGI_PRESENT_TEST) != 0) {
              ++peer.test_calls;
              return S_OK;
            }
            ++peer.presents;
            if (std::exchange(peer.app_ack_pending, false)) {
              ++peer.app_acks;
              return S_OK;
            }
            if (std::exchange(peer.accept_base_then_busy, false)) {
              const auto physical = peer.physical->Present(sync, flags);
              peer.app_ack_pending = physical == S_OK;
              return peer.app_ack_pending ? DXGI_ERROR_WAS_STILL_DRAWING : physical;
            }
            const auto result = std::exchange(peer.next_present, S_OK);
            if (result != S_OK) return result;
            if (peer.host_base) ++peer.host_presents;
            if (!peer.read_gui_in_prepare && peer.read_queue != nullptr && peer.input.source_sequence == peer.read_attempt) {
              const auto& frame = peer.input;
              if (const auto read = peer.SubmitFirstRead(frame.complete_base, frame.color_state, receipt); FAILED(read)) return read;
            }
            return peer.physical->Present(sync, flags);
          }};

      ComPtr<ID3D11Device> device11;
      ComPtr<ID3D11DeviceContext> context11;
      require(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                          nullptr, 0, D3D11_SDK_VERSION, &device11, nullptr, &context11)), "WARP D3D11 device");
      const auto run = [&](UINT flags, bool gui_reader_on_bridge = false) {
        ManagedDx11Peer peer;
        peer.read_gui_in_prepare = managed_gui_reader;
        peer.gui_reader_on_bridge = gui_reader_on_bridge;
        peer.enable_checked_window_change = managed_fullscreen_repeat || managed_resize_buffer_count;
        if (managed_resize_buffer_count) peer.test_physical_buffer_count = 3;
        const auto destroy_window = [](HWND window) { DestroyWindow(window); };
        const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(destroy_window)> hidden(
            CreateWindowExW(WS_EX_NOACTIVATE, window_class.lpszClassName, L"DX11 managed frontend fixture",
                            WS_POPUP, 0, 0, width, height, nullptr, nullptr, instance, nullptr), destroy_window);
        require(hidden != nullptr, "Managed DX11 hidden test window");
        const DXGI_SWAP_CHAIN_DESC1 description{.Width = width, .Height = height,
            .Format = (managed_fullscreen_repeat || managed_resize_buffer_count ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM),
            .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
            .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
            .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = flags};
        const backend::CreateFrontendDx11 create{
            .application_device = device11.Get(), .application_context = context11.Get(), .bridge_device = device.Get(),
            .window = {.queue = queue.Get(), .factory = factory.Get(), .window = hidden.get(), .description = &description,
                       .library_path = L"", .observer_context = &peer},
            .callbacks = {.prepare = +[](const backend::Dx11SourceFrame*, backend::WindowFrameDx12* frame, void* context) noexcept {
              auto& configured = *static_cast<ManagedDx11Peer*>(context);
              if (configured.callback_progress != nullptr
                  && FAILED(configured.callback_queue->Signal(configured.callback_progress.Get(), frame->source_sequence))) return false;
              frame->enabled = true;
              return true;
            }, .context = &peer}};
        ComPtr<IDXGISwapChain4> frontend;
        void* owner = nullptr;
        require(NexusTemporalCreateConfiguredFrontendDx11(&create, &functions, &owner, &frontend)
                    == backend::WindowResult::READY, "Managed DX11 frontend creation");
        const auto render = [&](const std::array<float, 4>& color) {
          ComPtr<ID3D11Texture2D> buffer;
          ComPtr<ID3D11RenderTargetView> view;
          require(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&buffer)))
                      && SUCCEEDED(device11->CreateRenderTargetView(buffer.Get(), nullptr, &view)), "Managed DX11 application buffer");
          context11->ClearRenderTargetView(view.Get(), color.data());
        };

        if (managed_resize_buffer_count) {
          DXGI_SWAP_CHAIN_DESC1 application{}, native{};
          require(frontend->GetDesc1(&application) == S_OK && peer.physical->GetDesc1(&native) == S_OK
                      && application.BufferCount == 2 && native.BufferCount == 3 && native.Format == description.Format,
                  "Cold application descriptor reports two buffers while actual DXGI has three");
          // The older SDK proxy advertised two fixed buffers on this chain.
          // Read the marker through exactly the receiver the frontend holds.
          constexpr UINT fixed = 2;
          UINT observed_fixed = 0;
          UINT observed_size = sizeof(observed_fixed);
          require(peer.physical->SetPrivateData(backend::FIXED_BUFFER_COUNT_DXGI, sizeof(fixed), &fixed) == S_OK
                      && peer.receiver->GetPrivateData(backend::FIXED_BUFFER_COUNT_DXGI, &observed_size, &observed_fixed) == S_OK
                      && observed_size == sizeof(observed_fixed) && observed_fixed == fixed,
                  "The frontend's receiver sees the retired SDK fixed-count marker");

          const auto resize_and_read = [&](UINT requested, UINT expected_logical, UINT expected_physical, UINT extent,
                                           HRESULT expected_result, bool forwarded, bool marker) {
            const auto calls = peer.resizes;
            const auto begin_calls = peer.explicit_resize_begins;
            peer.native_resize_count = 0;
            const auto result = frontend->ResizeBuffers(requested, extent, height, DXGI_FORMAT_UNKNOWN, flags);
            const auto app_result = frontend->GetDesc1(&application);
            const auto native_result = peer.physical->GetDesc1(&native);
            std::cout << "DX11_RESIZE_FIXED_COUNT marker=" << marker << " requested=" << requested
                      << " begins=" << peer.explicit_resize_begins - begin_calls << " physical_calls=" << peer.resizes - calls
                      << " forwarded=" << peer.native_resize_count << " native=" << native.BufferCount
                      << " logical=" << application.BufferCount << " hr=" << std::hex << result << std::dec
                      << " width=" << native.Width << '\n';
            return result == expected_result && peer.explicit_resize_begins == begin_calls + (forwarded ? 1u : 0u)
                && peer.resizes == calls + (forwarded ? 1u : 0u) && peer.native_resize_count == (forwarded ? expected_physical : 0)
                && app_result == S_OK && application.BufferCount == expected_logical && application.Width == extent
                && native_result == S_OK && native.BufferCount == expected_physical && native.Width == extent
                && native.Format == description.Format;
          };
          const bool same_count = resize_and_read(2, 2, 3, width, S_OK, true, true);
          const bool zero_count = resize_and_read(0, 2, 3, width, S_OK, true, true);
          const bool protected_change = resize_and_read(4, 2, 3, width, DXGI_ERROR_INVALID_CALL, false, true);
          observed_size = sizeof(observed_fixed);
          require(peer.physical->SetPrivateData(backend::FIXED_BUFFER_COUNT_DXGI, 0, nullptr) == S_OK
                      && peer.receiver->GetPrivateData(backend::FIXED_BUFFER_COUNT_DXGI, &observed_size, &observed_fixed)
                             == DXGI_ERROR_NOT_FOUND,
                  "Clear the stale marker without replacing the original native DXGI chain");
          const bool explicit_change = resize_and_read(4, 4, 4, width + 8, S_OK, true, false);
          require(same_count && zero_count, "Repeat and zero use the checked writer and keep the real three-buffer ring");
          require(protected_change, "An explicit changed count still obeys the SDK fixed-count guard before any native call");
          require(explicit_change, "After removing the marker the checked writer can change the actual count to four");
          return;
        }


        if (managed_fullscreen_repeat) {
          BOOL fullscreen = TRUE;
          require(frontend->GetFullscreenState(&fullscreen, nullptr) == S_OK && fullscreen == FALSE,
                  "The real software DXGI HWND starts windowed");
          constexpr UINT retry_flags = DXGI_PRESENT_DO_NOT_WAIT;
          const auto resource = [&] {
            ComPtr<ID3D11Texture2D> buffer;
            require(frontend->GetBuffer(0, IID_PPV_ARGS(&buffer)) == S_OK, "Read current application buffer");
            return reinterpret_cast<uintptr_t>(buffer.Get());
          };
          const auto identity = [&] {
            backend::ApplicationFrameIdentityDxgi id{};
            UINT size = sizeof(id);
            require(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &id) == S_OK,
                    "Read application frame identity");
            return id;
          };
          render({1.f, 0.f, 0.f, 1.f});
          peer.accept_base_then_busy = true;
          require(frontend->Present(0, retry_flags) == DXGI_ERROR_WAS_STILL_DRAWING && peer.app_ack_pending,
                  "Hold an accepted physical B with the application reply still pending");
          const auto texture = resource();
          const auto attempt = identity();
          const HRESULT first_windowed = frontend->SetFullscreenState(FALSE, nullptr);
          std::cout << "DX11_ALREADY_WINDOWED legacy_begins=" << peer.legacy_resize_begins
                    << " old_generation=" << attempt.buffer_generation
                    << " new_generation=" << identity().buffer_generation
                    << " hr=" << std::hex << first_windowed << std::dec << '\n';
          require(first_windowed == S_OK && peer.legacy_resize_begins == 0
                      && identity() == attempt && peer.app_ack_pending && resource() == texture,
                  "Repeated windowed request keeps the current HDR buffer and outstanding B");
          peer.next_resize = DXGI_ERROR_WAS_STILL_DRAWING;
          require(frontend->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, flags) == DXGI_ERROR_WAS_STILL_DRAWING
                      && peer.explicit_resize_begins == 1 && peer.resize_begins == 0 && peer.resizes == 1
                      && resource() == texture && identity() == attempt,
                  "An actual HDR Resize returning busy preserves the current application buffer and ticket");
          require(frontend->SetFullscreenState(FALSE, nullptr) == S_OK && identity() == attempt && peer.legacy_resize_begins == 0,
                  "Repeating the windowed request after a failed Resize still preserves the outstanding B");
          peer.physical->fail_fullscreen_query = true;
          peer.next_window_change = DXGI_ERROR_WAS_STILL_DRAWING;
          const auto windowed_calls = peer.receiver->fullscreen_sets;
          const auto busy_window_change = frontend->SetFullscreenState(FALSE, nullptr);
          std::cout << "DX11_WINDOW_CHANGE_BUSY status=" << std::hex << busy_window_change << std::dec
                    << " checked=" << peer.checked_window_begins << " legacy=" << peer.legacy_resize_begins
                    << " native_calls=" << peer.receiver->fullscreen_sets - windowed_calls << '\n';
          require(busy_window_change == DXGI_ERROR_WAS_STILL_DRAWING && peer.checked_window_begins == 1
                      && peer.legacy_resize_begins == 0 && peer.receiver->fullscreen_sets == windowed_calls
                      && identity() == attempt && peer.app_ack_pending,
                  "A busy full window change leaves the native state and pending request intact");
          const auto retry = frontend->Present(0, retry_flags);
          require(retry == S_OK && peer.app_acks == 1 && peer.prepared == 1 && peer.physical->pending == 1,
                  "Acknowledgement after a failed resize does not duplicate the physical B");
          std::cout << "DX11_WINDOWED_RESIZE_BUSY buffer_same=1 ticket_same=1 physical=" << peer.physical->pending
                    << " acks=" << peer.app_acks << '\n';
          const auto prior_generation = identity().buffer_generation;
          require(frontend->SetFullscreenState(FALSE, nullptr) == S_OK && peer.checked_window_begins == 2
                      && peer.legacy_resize_begins == 0 && peer.receiver->fullscreen_sets == windowed_calls + 1
                      && identity().buffer_generation != prior_generation,
                  "An unconfirmed window mode follows the normal output change route");
          return;
        }
        if (managed_resize_retry) {
          constexpr UINT retry_flags = DXGI_PRESENT_DO_NOT_WAIT;
          render({1.f, 0.f, 0.f, 1.f});
          peer.accept_base_then_busy = true;
          require(frontend->Present(0, retry_flags) == DXGI_ERROR_WAS_STILL_DRAWING
                      && peer.app_ack_pending && peer.prepared == 1 && peer.physical->pending == 1,
                  "The inner B is physically accepted while the tracked application source is pending");
          const auto source = peer.input;
          const auto read_identity = [&] {
            backend::ApplicationFrameIdentityDxgi identity{};
            UINT size = sizeof(identity);
            require(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &identity) == S_OK,
                    "Read the tracked frontend application attempt");
            return identity;
          };
          const auto current = read_identity();
          peer.next_resize = DXGI_ERROR_INVALID_CALL;
          require(frontend->ResizeBuffers(0, width + 8, height + 8, DXGI_FORMAT_UNKNOWN, flags) == DXGI_ERROR_INVALID_CALL
                      && peer.resize_begins == 1 && peer.resizes == 1 && peer.app_ack_pending,
                  "The actual managed resize route fails after its begin preserved the app acknowledgement");
          const auto retried = frontend->Present(0, retry_flags);
          std::cout << "DX11_RESIZE_RETRY physical=" << peer.physical->pending << " prepares=" << peer.prepared
                    << " acks=" << peer.app_acks << " source=" << peer.input.source_sequence << '\n';
          require(retried == S_OK && peer.prepared == 1 && peer.physical->pending == 1 && peer.app_acks == 1
                      && peer.input.source_epoch == source.source_epoch && peer.input.source_sequence == source.source_sequence
                      && read_identity() == backend::ApplicationFrameIdentityDxgi{current.buffer_generation, current.application_attempt + 1},
                  "A failed resize must acknowledge the same frontend ticket and rotate only once");

          render({0.f, 1.f, 0.f, 1.f});
          peer.accept_base_then_busy = true;
          require(frontend->Present(0, retry_flags) == DXGI_ERROR_WAS_STILL_DRAWING && peer.app_ack_pending
                      && peer.physical->pending == 2, "Second physical B accepted while its application result is pending");
          require(frontend->ResizeBuffers(0, width + 8, height + 8, DXGI_FORMAT_UNKNOWN, flags) == S_OK
                      && peer.resize_begins == 2 && peer.resizes == 2 && !peer.app_ack_pending && peer.app_acks == 1,
                  "Successful Resize retires the old ticket without requiring the application to retry");
          const auto before_new = peer.prepared;
          render({0.f, 0.f, 1.f, 1.f});
          require(frontend->Present(0, 0) == S_OK && peer.prepared == before_new + 1 && peer.app_acks == 1
                      && peer.input.source_epoch != source.source_epoch && peer.input.source_sequence == 1,
                  "The next application source belongs to the resized generation");
          std::cout << "DX11_RESIZE_SUCCESS next_epoch=" << peer.input.source_epoch
                    << " next_source=" << peer.input.source_sequence << '\n';
          return;
        }

        if (managed_latency) {
          if (flags == 0) {
            UINT limit = 0;
            require(frontend->GetFrameLatencyWaitableObject() == nullptr
                        && frontend->GetMaximumFrameLatency(&limit) == DXGI_ERROR_INVALID_CALL
                        && frontend->SetMaximumFrameLatency(2) == DXGI_ERROR_INVALID_CALL
                        && peer.physical->waitable_calls == 0 && peer.receiver->waitable_calls == 0,
                    "Application without the waitable flag must not consume or change latency");
            return;
          }
          UINT limit = 0;
          require(frontend->SetMaximumFrameLatency(2) == S_OK && frontend->GetMaximumFrameLatency(&limit) == S_OK && limit == 2,
                  "Application latency limit must be set and read on the physical chain");
          require(frontend->SetMaximumFrameLatency(0) == DXGI_ERROR_INVALID_CALL
                      && frontend->GetMaximumFrameLatency(&limit) == S_OK && limit == 2,
                  "Rejected application latency setting must preserve the last physical limit");
          UINT virtual_limit = 0;
          require(peer.receiver->SetMaximumFrameLatency(1) == S_OK
                      && peer.receiver->GetMaximumFrameLatency(&virtual_limit) == S_OK && virtual_limit == 1
                      && frontend->GetMaximumFrameLatency(&limit) == S_OK && limit == 2,
                  "An SDK receiver may change its virtual limit without changing the application's physical limit");
          // The controlled semaphore below tests retirements. Independently
          // verify the lifetime assumption on the actual DXGI swap chain.
          const std::unique_ptr<void, decltype(&CloseHandle)> native_waitable(
              peer.physical->DriverSwapchain::GetFrameLatencyWaitableObject(), &CloseHandle);
          require(native_waitable != nullptr, "The retained DXGI chain must expose its own waitable object");
          const std::unique_ptr<void, decltype(&CloseHandle)> cached(frontend->GetFrameLatencyWaitableObject(), &CloseHandle);
          require(cached != nullptr && peer.physical->waitable_calls == 1 && peer.receiver->waitable_calls == 0,
                  "Game must cache the original physical waitable object");
          require(ReleaseSemaphore(peer.physical->capacity.get(), 2, nullptr) != FALSE, "Initial physical capacity");
          for (UINT frame = 0; frame < 2; ++frame) {
            require(WaitForSingleObject(cached.get(), 0) == WAIT_OBJECT_0, "Consume the initial physical capacity");
            render({1.f, 0.f, 0.f, 1.f});
            require(frontend->Present(0, 0) == S_OK, "Initial managed B accepted");
          }
          require(peer.physical->pending == 2 && WaitForSingleObject(cached.get(), 0) == WAIT_TIMEOUT,
                  "No application quota remains while the physical queue is full");
          require(ReleaseSemaphore(peer.receiver->capacity.get(), 1, nullptr) != FALSE
                      && WaitForSingleObject(cached.get(), 0) == WAIT_TIMEOUT
                      && WaitForSingleObject(peer.receiver->capacity.get(), 0) == WAIT_OBJECT_0,
                  "Old virtual slot retirement must neither wake nor consume the original application object");
          const auto retire_one = [&] {
            require(peer.physical->Retire() && WaitForSingleObject(cached.get(), 200) == WAIT_OBJECT_0
                        && WaitForSingleObject(cached.get(), 0) == WAIT_TIMEOUT,
                    "One physically retired frame must wake the original handle exactly once");
          };
          peer.request_host_base = true;
          require(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && peer.test_calls == 1 && peer.selects == 2,
                  "TEST must not consume a managed source or change writer selection");
          retire_one();
          render({0.f, 1.f, 0.f, 1.f});
          require(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == S_OK && !peer.input.enabled
                      && peer.selected_flags == DXGI_PRESENT_DO_NOT_WAIT && peer.legacy_selects == 0,
                  "The flags-aware selector must deliver a host B without generation");
          retire_one();
          peer.request_host_base = false;
          render({0.f, 0.f, 1.f, 1.f});
          require(frontend->Present(0, 0) == S_OK && peer.input.enabled, "A replacement FG writer accepts B on the same physical chain");
          retire_one();
          retire_one();
          peer.next_resize = DXGI_ERROR_INVALID_CALL;
          require(frontend->ResizeBuffers(0, width + 8, height + 8, DXGI_FORMAT_UNKNOWN, flags) == DXGI_ERROR_INVALID_CALL,
                  "Failed managed Resize must report the physical result");
          require(WaitForSingleObject(cached.get(), 0) == WAIT_TIMEOUT
                      && frontend->GetMaximumFrameLatency(&limit) == S_OK && limit == 2,
                  "Failed Resize must neither replace the latency owner nor create capacity");
          require(frontend->ResizeBuffers(0, width + 8, height + 8, DXGI_FORMAT_UNKNOWN, flags) == S_OK
                      && peer.resize_begins == 2 && peer.resizes == 2 && peer.legacy_resize_begins == 0,
                  "Actual Resize must use the managed routing on the same physical chain");
          DXGI_SWAP_CHAIN_DESC1 resized{};
          require(peer.physical->GetDesc1(&resized) == S_OK && resized.Width == width + 8 && resized.Height == height + 8,
                  "The retained DXGI swapchain must have resized");
          const auto resized_native = peer.physical->DriverSwapchain::GetFrameLatencyWaitableObject();
          const std::unique_ptr<void, decltype(&CloseHandle)> resized_native_duplicate(
              resized_native == native_waitable.get() ? nullptr : resized_native, &CloseHandle);
          const auto compare_objects = reinterpret_cast<decltype(&CompareObjectHandles)>(
              GetProcAddress(GetModuleHandleW(L"KernelBase.dll"), "CompareObjectHandles"));
          require(resized_native != nullptr && (resized_native == native_waitable.get()
                      || (compare_objects != nullptr && compare_objects(native_waitable.get(), resized_native))),
                  "Real Resize must preserve the retained DXGI chain's waitable object");
          require(frontend->GetMaximumFrameLatency(&limit) == S_OK && limit == 2, "Resize must preserve physical latency limit");
          require(ReleaseSemaphore(peer.physical->capacity.get(), 1, nullptr) != FALSE
                      && WaitForSingleObject(cached.get(), 200) == WAIT_OBJECT_0,
                  "The initial application handle must still take physical capacity after Resize");
          render({0.f, 1.f, 1.f, 1.f});
          require(frontend->Present(0, 0) == S_OK && peer.physical->pending == 1, "B after actual Resize must be accepted");
          retire_one();
          require(peer.physical->waitable_calls == 1 && peer.receiver->waitable_calls == 0,
                  "Neither the frontend nor the game may fetch another waitable during handoff or Resize");
          std::cout << "DX11_MANAGED_LATENCY cached=1 native_resize_identity=1 virtual_release=1 physical_retirements=5 resized_present=1 resize_rejected=1\n";
          return;
        }

        ComPtr<ID3D12CommandQueue> reader;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> commands;
        ComPtr<ID3D12Fence> reader_gate, read_done, bridge_done, producer_hold, producer_observed;
        require(SUCCEEDED(device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&reader)))
                    && SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
                    && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                                           IID_PPV_ARGS(&commands)))
                    && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&reader_gate)))
                    && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&read_done)))
                    && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&bridge_done)))
                    && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer_observed)))
                    && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&producer_hold))),
                "Independent DIRECT reader and controlled first-read fence");
        HANDLE shared_producer = nullptr;
        require(SUCCEEDED(device->CreateSharedHandle(producer_hold.Get(), nullptr, GENERIC_ALL, nullptr, &shared_producer)),
                "D3D11 producer hold must be shared with D3D12");
        const std::unique_ptr<void, decltype(&CloseHandle)> shared_producer_handle(shared_producer, &CloseHandle);
        ComPtr<ID3D11Device5> fence_device11;
        ComPtr<ID3D11DeviceContext4> fence_context11;
        ComPtr<ID3D11Fence> producer_hold11;
        require(SUCCEEDED(device11.As(&fence_device11)) && SUCCEEDED(context11.As(&fence_context11))
                    && SUCCEEDED(fence_device11->OpenSharedFence(shared_producer_handle.get(), IID_PPV_ARGS(&producer_hold11))),
                "The actual D3D11 producer queue must accept a test hold");
        const std::unique_ptr<void, decltype(&CloseHandle)> read_event(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
        const std::unique_ptr<void, decltype(&CloseHandle)> bridge_event(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
        const std::unique_ptr<void, decltype(&CloseHandle)> producer_event(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
        require(read_event != nullptr && bridge_event != nullptr && producer_event != nullptr, "Managed DX11 queue events");
        Observations samples;
        samples.frames.resize(managed_gui_reader ? 2 : 1);
        constexpr UINT pitch = (width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
        const D3D12_RESOURCE_DESC bytes{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = pitch, .Height = 1,
            .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        for (auto& sample : samples.frames) {
          sample.footprint = {.Footprint = {.Format = description.Format, .Width = width, .Height = 1, .Depth = 1, .RowPitch = pitch}};
          require(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bytes,
                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&sample.pixels))), "Managed DX11 first-read readback");
        }
        const auto read_pixel = [&](size_t index) {
          const D3D12_RANGE read_range{0, 4}, written{};
          const auto& sample = samples.frames[index];
          void* pixel = nullptr;
          require(sample.pixels->Map(0, &read_range, &pixel) == S_OK, "Managed DX11 first-read map");
          const auto value = *static_cast<const std::array<uint8_t, 4>*>(pixel);
          sample.pixels->Unmap(0, &written);
          return value;
        };
        peer.read_queue = (gui_reader_on_bridge ? queue.Get() : reader.Get());
        peer.read_commands = commands.Get();
        peer.read_completed = read_done.Get();
        peer.producer_observed = producer_observed.Get();
        peer.read_gate = reader_gate.Get();
        peer.samples = &samples;
        peer.read_attempt = 1;
        uint64_t final_read = 1;
        const auto release_reader = [&](ID3D12Fence* gate) {
          if (!managed_gui_reader) producer_hold->Signal(1);
          gate->Signal(1);
          if (samples.count > 0 && SUCCEEDED(read_done->SetEventOnCompletion(final_read, read_event.get()))) {
            WaitForSingleObject(read_event.get(), 4000);
          }
          frontend.Reset();
        };
        const std::unique_ptr<ID3D12Fence, decltype(release_reader)> unblock(reader_gate.Get(), release_reader);

        if (managed_gui_reader) {
          const D3D11_TEXTURE2D_DESC layer_description{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
              .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
          ComPtr<ID3D11Texture2D> layer;
          ComPtr<ID3D11RenderTargetView> layer_view;
          require(SUCCEEDED(device11->CreateTexture2D(&layer_description, nullptr, &layer))
                      && SUCCEEDED(device11->CreateRenderTargetView(layer.Get(), nullptr, &layer_view)),
                  "Managed DX11 FP16 GUI layer");
          const auto capture_layer = [&] {
            ComPtr<ID3D11Texture2D> scene;
            require(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&scene)))
                        && NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr),
                    "Managed DX11 must observe the GUI attempt");
            return NexusTemporalCaptureHostGuiFrontendDx11(frontend.Get(), scene.Get(), layer.Get());
          };
          constexpr float red[]{1.f, 0.f, 0.f, 1.f}, green[]{0.f, 1.f, 0.f, 1.f};
          context11->ClearRenderTargetView(layer_view.Get(), red);
          require(capture_layer() && frontend->Present(0, 0) == S_OK && peer.prepared == 1
                      && peer.input.source_sequence == 1 && peer.input.ui != nullptr && samples.count == 1,
                  "First GUI source must submit a real layer read in Prepare");
          auto* const first_layer = peer.input.ui;
          require(SUCCEEDED(producer_observed->SetEventOnCompletion(1, producer_event.get()))
                      && WaitForSingleObject(producer_event.get(), 4000) == WAIT_OBJECT_0 && read_done->GetCompletedValue() == 0,
                  "The first GUI layer is ready while its reader is held");

          context11->ClearRenderTargetView(layer_view.Get(), green);
          const bool captured = capture_layer();
          if (gui_reader_on_bridge) {
            require(captured, "Second GUI capture must queue behind the bridge reader without a CPU fence rejection");
            require(SUCCEEDED(fence_context11->Signal(producer_hold11.Get(), 1)), "Mark the second GUI write on D3D11");
            context11->Flush();
            require(SUCCEEDED(producer_hold->SetEventOnCompletion(1, producer_event.get()))
                        && WaitForSingleObject(producer_event.get(), 75) == WAIT_TIMEOUT && read_done->GetCompletedValue() == 0,
                    "The second GUI write must stay behind the held reader");
          } else {
            require(!captured, "An undeclared cross-queue GUI reader must still reject reuse while held");
          }
          require(SUCCEEDED(reader_gate->Signal(1)) && SUCCEEDED(read_done->SetEventOnCompletion(1, read_event.get()))
                      && WaitForSingleObject(read_event.get(), 4000) == WAIT_OBJECT_0, "The held GUI reader must retire");
          if (gui_reader_on_bridge) {
            require(WaitForSingleObject(producer_event.get(), 4000) == WAIT_OBJECT_0,
                    "The queued second GUI write must complete after reader retirement");
          } else {
            require(capture_layer(), "Cross-queue capture must recover after its reader retires");
          }
          require(frontend->Present(0, 0) == S_OK && peer.prepared == 2 && peer.input.source_sequence == 2
                      && peer.input.ui == first_layer && peer.physical->pending == 2,
                  "The second GUI source must reuse the same packed layer and present once");
          require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(commands->Reset(allocator.Get(), nullptr))
                      && SUCCEEDED(queue->Wait(peer.input.producer_fence, peer.input.producer_value)),
                  "Read the second GUI layer after its producer");
          const backend::WindowObservationDx12 second_ui{.commands = commands.Get(), .color = first_layer,
              .color_state = D3D12_RESOURCE_STATE_COMMON};
          Observe(&second_ui, &samples);
          require(SUCCEEDED(commands->Close()), "Close the second GUI layer read");
          ID3D12CommandList* lists[]{commands.Get()};
          queue->ExecuteCommandLists(1, lists);
          require(SUCCEEDED(queue->Signal(read_done.Get(), 2)), "Signal the second GUI layer read");
          final_read = 2;
          require(SUCCEEDED(read_done->SetEventOnCompletion(final_read, read_event.get()))
                      && WaitForSingleObject(read_event.get(), 4000) == WAIT_OBJECT_0 && samples.count == 2,
                  "Both GUI layer readbacks must complete");
          require(read_pixel(0) == std::array<uint8_t, 4>{255, 0, 0, 255}
                      && read_pixel(1) == std::array<uint8_t, 4>{0, 255, 0, 255},
                  "The old GPU read must see red before the same packed layer is overwritten with green");
          std::cout << "DX11_MANAGED_GUI_READER bridge_reader=" << gui_reader_on_bridge
                    << " second_capture_while_held=" << captured << " red_then_green=1 accepted=2\n";
          return;
        }

        peer.callback_queue = queue.Get();
        require(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&peer.callback_progress))),
                "Managed Prepare callback queue progress");
        const std::unique_ptr<void, decltype(&CloseHandle)> callback_event(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
        require(callback_event != nullptr, "Managed Prepare callback event");
        peer.next_present = DXGI_ERROR_WAS_STILL_DRAWING;
        require(SUCCEEDED(fence_context11->Wait(producer_hold11.Get(), 1)), "Hold the actual D3D11 write before first source");
        render({1.f, 0.f, 0.f, 1.f});
        require(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
                    && peer.prepared == 1 && peer.selects == 1 && peer.receiver_access.get_buffer_calls == 0,
                "FG route must prepare the closed source without fetching a host backbuffer");
        const auto first_image = peer.input.complete_base;
        require(first_image != nullptr && peer.input.final_color == first_image
                    && peer.input.color_state == D3D12_RESOURCE_STATE_COMMON
                    && peer.input.producer_fence != nullptr && peer.input.producer_value != 0,
                "Closed source must carry its producer dependency to the other queue");
        require(SUCCEEDED(peer.callback_progress->SetEventOnCompletion(1, callback_event.get()))
                    && WaitForSingleObject(callback_event.get(), 75) == WAIT_TIMEOUT,
                "A configured Prepare callback on the bridge cannot pass the held D3D11 producer");
        peer.request_host_base = true;
        require(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == S_OK && peer.prepared == 1
                    && peer.selects == 2 && peer.selected_flags == DXGI_PRESENT_DO_NOT_WAIT && peer.legacy_selects == 0
                    && peer.host_presents == 1 && peer.physical->pending == 1 && peer.receiver_access.get_buffer_calls == 0
                    && peer.input.source_sequence == 1 && peer.input.complete_base == first_image
                    && samples.count == 1 && read_done->GetCompletedValue() == 0,
                "A matching retry must select the new writer and present the original B without preparing another source");
        require(SUCCEEDED(producer_observed->SetEventOnCompletion(1, producer_event.get()))
                    && WaitForSingleObject(producer_event.get(), 75) == WAIT_TIMEOUT
                    && peer.input.producer_fence->GetCompletedValue() < peer.input.producer_value,
                "The other queue cannot reach the first read while the actual D3D11 producer is held");
        require(SUCCEEDED(producer_hold->Signal(1)) && WaitForSingleObject(producer_event.get(), 4000) == WAIT_OBJECT_0
                    && read_done->GetCompletedValue() == 0,
                "Releasing the producer must allow the independent reader to reach its own hold");
        require(WaitForSingleObject(callback_event.get(), 4000) == WAIT_OBJECT_0,
                "The configured callback can proceed once the producer completes");

        peer.request_host_base = false;
        render({0.f, 1.f, 0.f, 1.f});
        require(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == S_OK && peer.input.complete_base != first_image,
                "The next source may use a different slot while the previous first read is held");
        require(SUCCEEDED(queue->Signal(bridge_done.Get(), 1))
                    && SUCCEEDED(bridge_done->SetEventOnCompletion(1, bridge_event.get()))
                    && WaitForSingleObject(bridge_event.get(), 4000) == WAIT_OBJECT_0,
                "Unrelated bridge progress must not depend on the old first read");

        render({0.f, 0.f, 1.f, 1.f});
        const auto third = frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
        require(third == S_OK || third == DXGI_ERROR_WAS_STILL_DRAWING, "A borrowed slot must be queued safely or return busy");
        if (third == S_OK) {
          require(peer.input.complete_base == first_image && peer.input.producer_fence != nullptr
                      && peer.input.producer_value != 0 && peer.input.producer_fence->GetCompletedValue() < peer.input.producer_value,
                  "Reuse of the first slot must remain behind its last reader");
        }
        require(SUCCEEDED(reader_gate->Signal(1)) && SUCCEEDED(read_done->SetEventOnCompletion(1, read_event.get()))
                    && WaitForSingleObject(read_event.get(), 4000) == WAIT_OBJECT_0, "Deferred first read must retire after release");
        require(read_pixel(0) == std::array<uint8_t, 4>{255, 0, 0, 255}, "Late reader must see the original red B");
        if (third == DXGI_ERROR_WAS_STILL_DRAWING) {
          require(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == S_OK,
                  "Held slot must become reusable when the actual first read retires");
        }
        require(peer.read_completed->GetCompletedValue() == 1 && peer.physical->pending == 3 && peer.input.source_sequence == 3,
                "All three source frames must be admitted once and in sequence");
        std::cout << "DX11_MANAGED_FIRST_READ callback_ordered=1 retry_writer_changed=1 held_producer=1 held_cross_queue_read=1 original_pixel=ff0000ff accepted=3\n";
      };
      if (managed_resize_retry) {
        run(0);
        return 0;
      }
      if (managed_latency) {
        run(waitable_flag);
        run(0);
        std::cout << "DX11_MANAGED_LATENCY_NO_FLAG PASS\n";
        return 0;
      }
      run(0);
      if (managed_gui_reader) run(0, true);
      return 0;
    }
    const bool complete_base_with_ui = gui_mode == L"--dx11-hdr-gui-base-ui" || gui_mode == L"--dx11-bgra-gui-base-ui";
    const bool baked_gui = gui_mode == L"--dx11-hdr-gui-baked";
    if (baked_gui || complete_base_with_ui || gui_mode == L"--dx11-hdr-gui-pack" || gui_mode == L"--dx11-bgra-gui-pack") {
      constexpr UINT width = 64, height = 96;
      const bool bgra = gui_mode == L"--dx11-bgra-gui-pack" || gui_mode == L"--dx11-bgra-gui-base-ui";
      const auto format = (bgra ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R10G10B10A2_UNORM);
      const auto app_format = (bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : format);
      const auto domain = (bgra ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
      struct GuiProbe {
        Observations samples;
        ComPtr<IDXGISwapChain4> physical;
        ComPtr<ID3D12Resource> ui, clean;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        DXGI_COLOR_SPACE_TYPE domain = DXGI_COLOR_SPACE_CUSTOM;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> commands;
        ID3D12CommandQueue* queue = nullptr;
        bool complete_base_with_ui = false;
        bool baked_gui = false;
        uint32_t prepared = 0;
        backend::WindowResult presented = backend::WindowResult::FAILED;
      } probe;
      probe.queue = queue.Get();
      probe.format = format;
      probe.domain = domain;
      probe.complete_base_with_ui = complete_base_with_ui;
      probe.baked_gui = baked_gui;
      probe.samples.frames.resize(3);
      const D3D12_HEAP_PROPERTIES read_heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC row{
          .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = width * 4, .Height = 1,
          .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      for (auto& sample : probe.samples.frames) {
        sample.footprint = {.Footprint = {.Format = format, .Width = width, .Height = 1,
                                         .Depth = 1, .RowPitch = width * 4}};
        require(SUCCEEDED(device->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE, &row,
                                                           D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                           IID_PPV_ARGS(&sample.pixels))),
                "HDR GUI readback allocation");
      }
      require(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&probe.allocator)))
                  && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, probe.allocator.Get(), nullptr,
                                                         IID_PPV_ARGS(&probe.commands)))
                  && SUCCEEDED(probe.commands->Close()), "HDR GUI mock reader commands");
      const backend::WindowFunctionsDx12 functions{
          .create = +[](const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** physical) noexcept {
            auto* probe = static_cast<GuiProbe*>(info->observer_context);
            ComPtr<IDXGIFactory2> factory;
            ComPtr<IDXGISwapChain1> chain;
            if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory)))
                || FAILED(factory->CreateSwapChainForHwnd(info->queue, info->window, info->description, nullptr, nullptr, &chain))
                || FAILED(chain.As(&probe->physical))) return backend::WindowResult::FAILED;
            if (probe->complete_base_with_ui && FAILED(probe->physical->SetPrivateData(
                    backend::HOST_GUI_COMPLETE_BASE_DXGI, sizeof(backend::HOST_GUI_COMPLETE_BASE_DXGI_VERSION),
                    &backend::HOST_GUI_COMPLETE_BASE_DXGI_VERSION))) return backend::WindowResult::FAILED;
            if (probe->baked_gui && FAILED(probe->physical->SetPrivateData(
                    backend::HOST_GUI_BAKED_COLOR_DXGI, sizeof(backend::HOST_GUI_BAKED_COLOR_DXGI_VERSION),
                    &backend::HOST_GUI_BAKED_COLOR_DXGI_VERSION))) return backend::WindowResult::FAILED;
            *owner = probe;
            return SUCCEEDED(probe->physical.CopyTo(physical)) ? backend::WindowResult::READY : backend::WindowResult::FAILED;
          },
          .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
            auto* probe = static_cast<GuiProbe*>(owner);
            ++probe->prepared;
            if (!frame->enabled || frame->complete_base == nullptr || frame->final_color == nullptr
                || (frame->final_color == frame->complete_base) != (probe->complete_base_with_ui || probe->baked_gui)
                || (frame->ui == nullptr) != probe->baked_gui || frame->complete_base->GetDesc().Format != probe->format
                || (frame->ui && frame->ui->GetDesc().Format != frame->complete_base->GetDesc().Format)
                || (probe->baked_gui && frame->color_state != D3D12_RESOURCE_STATE_PRESENT)
                || frame->producer_fence == nullptr || frame->producer_value == 0
                || frame->color_space != probe->domain || frame->final_color->GetDesc().Format != probe->format) {
              return backend::WindowResult::FAILED;
            }
            probe->ui = frame->ui;
            if (!probe->complete_base_with_ui && !probe->baked_gui) probe->clean = frame->final_color;
            receipt->result = backend::WindowResult::READY;
            return receipt->result;
          },
          .disable = +[](void* owner) noexcept {
            auto* probe = static_cast<GuiProbe*>(owner);
            probe->ui.Reset();
            probe->clean.Reset();
          },
          .observe_present = +[](void*, HRESULT) noexcept {},
          .begin_resize = +[](void*) noexcept {},
          .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return backend::WindowResult::READY; },
          .query = +[](void*, backend::WindowStatusDx12* status) noexcept { *status = {}; },
          .destroy = +[](void* owner) noexcept { static_cast<GuiProbe*>(owner)->physical.Reset(); },
          .present = +[](void* owner, UINT, UINT flags, backend::WindowReceiptDx12* receipt) noexcept {
            if ((flags & DXGI_PRESENT_TEST) != 0) return S_OK;
            auto* probe = static_cast<GuiProbe*>(owner);
            ComPtr<ID3D12Resource> base;
            if (FAILED(probe->physical->GetBuffer(probe->physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&base)))
                || FAILED(probe->allocator->Reset()) || FAILED(probe->commands->Reset(probe->allocator.Get(), nullptr))) return E_FAIL;
            const backend::WindowObservationDx12 base_read{
                .commands = probe->commands.Get(), .color = base.Get(), .color_state = D3D12_RESOURCE_STATE_PRESENT};
            Observe(&base_read, &probe->samples);
            if (probe->ui != nullptr) {
              const backend::WindowObservationDx12 ui_read{.commands = probe->commands.Get(), .color = probe->ui.Get()};
              Observe(&ui_read, &probe->samples);
            }
            if (probe->clean != nullptr) {
              const backend::WindowObservationDx12 clean_read{.commands = probe->commands.Get(), .color = probe->clean.Get()};
              Observe(&clean_read, &probe->samples);
            }
            if (FAILED(probe->commands->Close())) return E_FAIL;
            ID3D12CommandList* reads[]{probe->commands.Get()};
            probe->queue->ExecuteCommandLists(1, reads);
            probe->ui.Reset();
            probe->clean.Reset();
            probe->presented = receipt->result;
            return S_OK;
          }};

      ComPtr<ID3D11Device> device11;
      ComPtr<ID3D11DeviceContext> context11;
      require(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                          D3D11_SDK_VERSION, &device11, nullptr, &context11)), "HDR GUI D11 device");
      hwnd = CreateWindowExW(0, window_class.lpszClassName, L"DX11 HDR GUI pack fixture", WS_POPUP,
                             0, 0, width, height, nullptr, nullptr, instance, nullptr);
      require(hwnd != nullptr, "HDR GUI hidden test window");
      const DXGI_SWAP_CHAIN_DESC1 description{.Width = width, .Height = height, .Format = app_format, .SampleDesc = {1, 0},
                                              .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
                                              .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
                                              .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
      const backend::CreateFrontendDx11 create{
          .application_device = device11.Get(), .application_context = context11.Get(), .bridge_device = device.Get(),
          .window = {.queue = queue.Get(), .factory = factory.Get(), .window = hwnd, .description = &description,
                     .library_path = L"", .color_space = domain, .observer_context = &probe},
          .callbacks = {.prepare = +[](const backend::Dx11SourceFrame*, backend::WindowFrameDx12* frame, void*) noexcept {
            frame->enabled = true;
            return true;
          }}};
      if (baked_gui) {
        hdr_frontend11::Run(create, functions, require);
      }
      ComPtr<IDXGISwapChain4> frontend;
      void* frontend_owner = nullptr;
      require(NexusTemporalCreateConfiguredFrontendDx11(&create, &functions, &frontend_owner, &frontend)
                  == backend::WindowResult::READY, "HDR GUI frontend creation");
      ComPtr<ID3D11Texture2D> scene;
      ComPtr<ID3D11RenderTargetView> destination;
      require(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&scene)))
                  && SUCCEEDED(device11->CreateRenderTargetView(scene.Get(), nullptr, &destination)), "HDR GUI app buffer");

      constexpr char composite_shader[] =
          "float4 VS(uint id:SV_VertexID):SV_Position{float2 uv=float2((id<<1)&2,id&2);"
          "return float4(uv*float2(2,-2)+float2(-1,1),0,1);}"
          "Texture2D<float4> layer:register(t0);"
          "float4 PS(float4 pixel:SV_Position):SV_Target{return layer.Load(int3(uint2(pixel.xy),0));}";
      ComPtr<ID3DBlob> vertex_code, pixel_code;
      ComPtr<ID3D11VertexShader> vertex;
      ComPtr<ID3D11PixelShader> pixel;
      require(SUCCEEDED(D3DCompile(composite_shader, sizeof(composite_shader) - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0",
                                    0, 0, &vertex_code, nullptr))
                  && SUCCEEDED(D3DCompile(composite_shader, sizeof(composite_shader) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0",
                                           0, 0, &pixel_code, nullptr))
                  && SUCCEEDED(device11->CreateVertexShader(vertex_code->GetBufferPointer(), vertex_code->GetBufferSize(), nullptr, &vertex))
                  && SUCCEEDED(device11->CreatePixelShader(pixel_code->GetBufferPointer(), pixel_code->GetBufferSize(), nullptr, &pixel)),
              "HDR GUI FP16 host compositor");
      const D3D11_BLEND_DESC blend_description{.RenderTarget = {{
          .BlendEnable = TRUE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
          .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
          .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL}}};
      ComPtr<ID3D11BlendState> blend;
      const D3D11_RASTERIZER_DESC raster_description{.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
      ComPtr<ID3D11RasterizerState> raster;
      const D3D11_QUERY_DESC predicate_description{.Query = D3D11_QUERY_OCCLUSION_PREDICATE};
      ComPtr<ID3D11Predicate> suppress_draw;
      require(SUCCEEDED(device11->CreateBlendState(&blend_description, &blend))
                  && SUCCEEDED(device11->CreateRasterizerState(&raster_description, &raster))
                  && SUCCEEDED(device11->CreatePredicate(&predicate_description, &suppress_draw)), "HDR GUI host draw state");
      context11->Begin(suppress_draw.Get());
      context11->End(suppress_draw.Get());
      const D3D11_TEXTURE2D_DESC fp16_description{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
                                                 .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
                                                 .Usage = D3D11_USAGE_DEFAULT,
                                                 .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
      ComPtr<ID3D12Fence> read_completed;
      require(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&read_completed))), "HDR GUI readback fence");
      const std::unique_ptr<void, decltype(&CloseHandle)> completed(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
      require(completed != nullptr, "HDR GUI readback event");
      const auto pack = [bgra](uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
        return (bgra ? r | (g << 8) | (b << 16) | (a << 24)
                     : r | (g << 10) | (b << 20) | (a << 30));
      };
      const uint32_t max_rgb = (bgra ? 255 : 1023), max_alpha = (bgra ? 255 : 3);
      const uint32_t r = (bgra ? 192 : 768), g = (bgra ? 160 : 640), b = (bgra ? 128 : 512);
      const auto check_row = [&](uint32_t index, uint32_t wanted, const char* message) {
        auto& sample = probe.samples.frames[index];
        const D3D12_RANGE range{0, width * 4};
        void* bytes = nullptr;
        require(SUCCEEDED(sample.pixels->Map(0, &range, &bytes)), "HDR GUI R10 readback map");
        const auto* pixels = static_cast<const uint32_t*>(bytes);
        const bool matches = std::all_of(pixels, pixels + width, [wanted](uint32_t pixel) { return pixel == wanted; });
        sample.pixels->Unmap(0, nullptr);
        require(matches, message);
      };
      const std::vector<uint32_t> background(width * height, bgra ? pack(b, g, r, max_alpha) : pack(r, g, b, max_alpha));
      const D3D11_VIEWPORT viewport{0.f, 0.f, float(width), float(height), 0.f, 1.f};
      for (uint32_t attempt = 0; attempt < 3; ++attempt) {
        const bool captured = !baked_gui && attempt != 1;
        const float layer_color[]{0.125f, 0.0625f, 0.03125f, attempt == 0 ? 0.25f : 0.625f};
        ComPtr<ID3D11Texture2D> fp16_layer;
        ComPtr<ID3D11RenderTargetView> layer_target;
        ComPtr<ID3D11ShaderResourceView> layer_view;
        require(SUCCEEDED(device11->CreateTexture2D(&fp16_description, nullptr, &fp16_layer))
                    && SUCCEEDED(device11->CreateRenderTargetView(fp16_layer.Get(), nullptr, &layer_target))
                    && SUCCEEDED(device11->CreateShaderResourceView(fp16_layer.Get(), nullptr, &layer_view)), "HDR GUI FP16 input layer");
        context11->UpdateSubresource(scene.Get(), 0, nullptr, background.data(), width * 4, 0);
        context11->ClearRenderTargetView(layer_target.Get(), layer_color);
        DXGI_COLOR_SPACE_TYPE observed_domain{};
        const bool separate = NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), &observed_domain);
        require(separate && observed_domain == domain,
                "preserve host HDR GUI composition even when the model only reads baked color");
        context11->OMSetBlendState(blend.Get(), nullptr, ~0u);
        context11->SetPredication(suppress_draw.Get(), FALSE);
        require(NexusTemporalCaptureHostGuiFrontendDx11(frontend.Get(), scene.Get(),
                    (captured || baked_gui) ? fp16_layer.Get() : nullptr) == captured, "HDR GUI capture or missing-layer fallback");
        ComPtr<ID3D11Predicate> restored;
        BOOL predicate_value = TRUE;
        context11->GetPredication(&restored, &predicate_value);
        ComPtr<ID3D11BlendState> restored_blend;
        context11->OMGetBlendState(&restored_blend, nullptr, nullptr);
        require(restored == suppress_draw && !predicate_value && restored_blend == blend,
                "HDR GUI pack restored application predication and blending");
        context11->SetPredication(nullptr, FALSE);
        context11->RSSetState(raster.Get());
        context11->RSSetViewports(1, &viewport);
        context11->OMSetRenderTargets(1, destination.GetAddressOf(), nullptr);
        context11->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context11->VSSetShader(vertex.Get(), nullptr, 0);
        context11->PSSetShader(pixel.Get(), nullptr, 0);
        context11->PSSetShaderResources(0, 1, layer_view.GetAddressOf());
        context11->Draw(3, 0);
        ID3D11ShaderResourceView* no_view = nullptr;
        context11->PSSetShaderResources(0, 1, &no_view);
        context11->OMSetRenderTargets(0, nullptr, nullptr);

        probe.samples.count = 0;
        const auto before_prepare = probe.prepared;
        require(frontend->Present(0, 0) == S_OK && probe.prepared == before_prepare + uint32_t(captured || baked_gui)
                    && probe.presented == ((captured || baked_gui) ? backend::WindowResult::READY : backend::WindowResult::HOST_GUI_FAILED),
                "HDR GUI SDK-facing submission or base-only fallback");
        const uint64_t read_value = attempt + 1;
        const uint32_t read_count = 1u + uint32_t(captured) + uint32_t(captured && !complete_base_with_ui);
        require(SUCCEEDED(queue->Signal(read_completed.Get(), read_value))
                    && SUCCEEDED(read_completed->SetEventOnCompletion(read_value, completed.get()))
                    && WaitForSingleObject(completed.get(), 10000) == WAIT_OBJECT_0
                    && probe.samples.count == read_count, "HDR GUI consumer readback completion");
        const float keep = 1.f - layer_color[3];
        check_row(0, pack(std::lround(layer_color[0] * max_rgb + r * keep),
                          std::lround(layer_color[1] * max_rgb + g * keep),
                          std::lround(layer_color[2] * max_rgb + b * keep), max_alpha),
                  "complete B lost the original FP16 host blend");
        if (captured) {
          check_row(1, pack(std::lround(layer_color[0] * max_rgb), std::lround(layer_color[1] * max_rgb),
                            std::lround(layer_color[2] * max_rgb), std::lround(layer_color[3] * max_alpha)),
                    "SDK UI pixels are not the expected premultiplied layer");
          if (!complete_base_with_ui) {
            check_row(2, pack(r, g, b, max_alpha), "SDK clean color swizzled RGB or included the host UI");
          }
        }
      }
      frontend.Reset();
      DestroyWindow(hwnd);
      hwnd = nullptr;
      if (baked_gui) {
        std::cout << "DX11_GUI_BAKED exact_r10_b=3 producer_ready=3 separate_ui=0\n";
      } else if (complete_base_with_ui) {
        std::cout << "DX11_GUI_BASE_UI format=" << (bgra ? "BGRA" : "HDR10")
                  << " exact_b=3 packed_ui=2 base_only_fallback=1 recovered=1\n";
      } else if (bgra) {
        std::cout << "DX11_BGRA_GUI_PACK exact_rgba_b=3 clean_rgb=2 packed_ui=2 base_only_fallback=1 recovered=1\n";
      } else {
        std::cout << "DX11_HDR_GUI_PACK exact_r10_b=3 packed_ui=2 base_only_fallback=1 recovered=1\n";
      }
      return 0;
    }
    constexpr uint32_t width = 512, height = 288;
    hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST, window_class.lpszClassName, L"Temporal FG native test",
                           WS_POPUP, 32, 32, width, height, nullptr, nullptr, instance, nullptr);
    require(hwnd != nullptr, "Own test window creation failed");
    const DXGI_SWAP_CHAIN_DESC1 description{.Width = width, .Height = height, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
    const auto create_readbacks = [&](Observations* result) {
      result->frames.resize(256);
      const D3D12_HEAP_PROPERTIES read_heap{.Type = D3D12_HEAP_TYPE_READBACK};
      for (auto& observed : result->frames) {
        observed.footprint = {.Footprint = {.Format = description.Format, .Width = width, .Height = 1, .Depth = 1, .RowPitch = width * 4}};
        const D3D12_RESOURCE_DESC row{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = width * 4, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        require(SUCCEEDED(device->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE, &row,
                                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&observed.pixels))),
                "Observer storage failed");
      }
    };
    create_readbacks(&observations);
    ComPtr<DriverFactory> observed_factory;
    observed_factory.Attach(new DriverFactory(factory.Get(), &observations));
    const backend::CreateWindowDx12 information{.queue = queue.Get(), .factory = observed_factory.Get(), .window = hwnd, .description = &description, .library_path = arguments[1], .observer = Observe, .observer_context = &observations};
    const auto created = NexusTemporalCreateWindowDx12(&information, &window, &swapchain);
    require(created == backend::WindowResult::READY, "Real SDK window creation failed");
    constexpr uint64_t BUFFER_GENERATION = 1;
    uint32_t live_output_fps = 0;
    struct LimitSample {
      backend::fg_limit::Clock::time_point at;
      uint64_t source;
      uint32_t physical;
      backend::OutputLimitStatusDxgi status;
    };
    // Endpoints are accepted source ordinals, after each setting settles.
    constexpr std::array sample_at{8u, 24u, 36u, 52u, 64u, 80u};
    std::array<LimitSample, sample_at.size()> limit_samples{};
    size_t sample = 0;
    if (native_output_limit) {
      const backend::OutputLimitRequestDxgi cap_request{.buffer_generation = BUFFER_GENERATION,
          .read_current = +[](uintptr_t context) noexcept { return *reinterpret_cast<const uint32_t*>(context); },
          .frontend = reinterpret_cast<uintptr_t>(&live_output_fps)};
      require(SUCCEEDED(swapchain->SetPrivateData(backend::INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI,
                                                 sizeof(cap_request), &cap_request)), "Output limit request handoff failed");
    }
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    DXGI_FRAME_STATISTICS initial_statistics{};
    swapchain->GetFrameStatistics(&initial_statistics);
    DisplayEvents display(observations.driver.Get());
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    require(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
                && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&commands))),
            "Source list failed");
    commands->Close();
    ComPtr<ID3D12Fence> producer;
    require(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer))), "Source fence failed");
    const auto completed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t producer_value = 0;
    const D3D12_HEAP_PROPERTIES upload_heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
    const D3D12_HEAP_PROPERTIES default_heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    std::array<ComPtr<ID3D12Resource>, 3> textures;
    std::array<ComPtr<ID3D12Resource>, 3> uploads;
    std::array<void*, 3> mapped{};
    const std::array<DXGI_FORMAT, 3> formats{description.Format, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32_FLOAT};
    const std::array<uint32_t, 3> bytes_per_pixel{4, 8, 4};
    for (uint32_t index = 0; index < 3; ++index) {
      const D3D12_RESOURCE_DESC texture{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = formats[index], .SampleDesc = {1, 0}};
      require(SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&textures[index]))),
              "Guide texture failed");
      const D3D12_RESOURCE_DESC upload{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                       .Width = uint64_t{width} * height * bytes_per_pixel[index],
                                       .Height = 1,
                                       .DepthOrArraySize = 1,
                                       .MipLevels = 1,
                                       .SampleDesc = {1, 0},
                                       .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      require(SUCCEEDED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &upload,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploads[index]))),
              "Source upload failed");
      const D3D12_RANGE no_read{};
      require(SUCCEEDED(uploads[index]->Map(0, &no_read, &mapped[index])), "Source mapping failed");
    }
    uint64_t epoch = 1;
    uint64_t sequence = 0;
    uint32_t scheduled = 0;
    for (uint32_t frame = 0; frame < 80; ++frame) {
      const auto started = std::chrono::steady_clock::now();
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      const uint32_t object_x = 48 + (native_output_limit ? frame * 4 : (frame % 40) * 8);
      if (!native_output_limit && frame != 0 && frame % 40 == 0) {
        ++epoch;
        sequence = 0;
      }
      ++sequence;
      auto* color = static_cast<uint8_t*>(mapped[0]);
      auto* motion = static_cast<float*>(mapped[1]);
      auto* depth = static_cast<float*>(mapped[2]);
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const auto pixel = y * width + x;
          const bool object = x >= object_x && x < object_x + 64 && y >= 48 && y < 144;
          color[pixel * 4] = (object ? 230 : 10);
          color[pixel * 4 + 1] = (object ? 20 : 35);
          color[pixel * 4 + 2] = (object ? (!native_output_limit && frame >= 20 && frame < 40 ? 180 : 40) : 80);
          color[pixel * 4 + 3] = 255;
          motion[pixel * 2] = (object ? (native_output_limit ? -4.f : -8.f) / width : 0.f);
          motion[pixel * 2 + 1] = 0.f;
          depth[pixel] = (object ? 0.8f : 0.1f);
        }
      }
      require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(commands->Reset(allocator.Get(), nullptr)), "Source reset failed");
      for (uint32_t index = 0; index < 3; ++index) {
        if (frame != 0) {
          const D3D12_RESOURCE_BARRIER to_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                               .Transition = {.pResource = textures[index].Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
          commands->ResourceBarrier(1, &to_copy);
        }
        const D3D12_TEXTURE_COPY_LOCATION source{.pResource = uploads[index].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Footprint = {.Format = formats[index], .Width = width, .Height = height, .Depth = 1, .RowPitch = width * bytes_per_pixel[index]}}};
        const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = textures[index].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        const D3D12_RESOURCE_BARRIER to_read{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                             .Transition = {.pResource = textures[index].Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
        commands->ResourceBarrier(1, &to_read);
      }
      ComPtr<ID3D12Resource> backbuffer;
      require(SUCCEEDED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer))), "Application buffer unavailable");
      const D3D12_RESOURCE_BARRIER back_to_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                                .Transition = {.pResource = backbuffer.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_PRESENT, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
      commands->ResourceBarrier(1, &back_to_copy);
      const D3D12_RESOURCE_BARRIER color_to_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                                 .Transition = {.pResource = textures[0].Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      commands->ResourceBarrier(1, &color_to_copy);
      commands->CopyResource(backbuffer.Get(), textures[0].Get());
      auto color_to_read = color_to_copy;
      std::swap(color_to_read.Transition.StateBefore, color_to_read.Transition.StateAfter);
      auto back_to_present = back_to_copy;
      std::swap(back_to_present.Transition.StateBefore, back_to_present.Transition.StateAfter);
      commands->ResourceBarrier(1, &color_to_read);
      commands->ResourceBarrier(1, &back_to_present);
      require(SUCCEEDED(commands->Close()), "Source close failed");
      ID3D12CommandList* lists[]{commands.Get()};
      queue->ExecuteCommandLists(1, lists);
      require(SUCCEEDED(queue->Signal(producer.Get(), ++producer_value)), "Source signal failed");
      backend::WindowReceiptDx12 receipt;
      const backend::WindowFrameDx12 input{.final_color = backbuffer.Get(), .motion = textures[1].Get(), .depth = textures[2].Get(), .producer_fence = producer.Get(), .producer_value = producer_value, .source_epoch = epoch, .source_sequence = sequence, .color_version = frame + 1, .source_time_ns = int64_t{frame} * 33'333'333, .frame_time_ms = 1000.f / 30.f, .motion_scale_x = width, .motion_scale_y = height, .enabled = native_output_limit || !(frame >= 60 && frame < 68), .nr_edited = !native_output_limit && frame >= 20 && frame < 40};
      if (frame % 20 == 0) std::cout << "source=" << frame << " prepare\n";
      const auto prepared = NexusTemporalPrepareWindowDx12(window, &input, &receipt);
      require(prepared == backend::WindowResult::READY || prepared == backend::WindowResult::WARMING || prepared == backend::WindowResult::DISABLED,
              "Real window FG preparation failed");
      scheduled += receipt.generation_scheduled;
      if (native_output_limit && frame == 24) live_output_fps = native_target_fps;
      if (native_output_limit && frame == 52) live_output_fps = 0;
      const auto presented = native_output_limit ? NexusTemporalPresentWindowDx12(window, 0, 0, &receipt)
                                                 : swapchain->Present(0, 0);
      NexusTemporalObserveWindowPresentDx12(window, presented);
      require(SUCCEEDED(presented), "Real window Present failed");
      if (native_output_limit && sample < sample_at.size() && frame + 1 == sample_at[sample]) {
        auto& point = limit_samples[sample++];
        point.at = backend::fg_limit::Clock::now();
        backend::WindowStatusDx12 owner_status;
        NexusTemporalQueryWindowDx12(window, &owner_status);
        point.source = owner_status.accepted_app_presents;
        require(SUCCEEDED(observations.driver->GetLastPresentCount(&point.physical)), "Physical Present count unavailable");
        UINT size = sizeof(point.status);
        require(SUCCEEDED(swapchain->GetPrivateData(backend::INDEPENDENT_FG_OUTPUT_LIMIT_STATUS_DXGI, &size, &point.status))
                    && size == sizeof(point.status) && point.status.buffer_generation == BUFFER_GENERATION,
                "Output limit receipt does not match the request generation");
      }
      // The synthetic source upload is CPU-owned and reused, independently of
      // the production provider's asynchronous frame/physical-present lifetime.
      require(SUCCEEDED(producer->SetEventOnCompletion(producer_value, completed))
                  && WaitForSingleObject(completed, 30000) == WAIT_OBJECT_0,
              "Synthetic source upload still busy");
      std::this_thread::sleep_until(started + std::chrono::microseconds(33333));
    }
    std::cout << "sources done; drain\n";
    NexusTemporalDisableWindowDx12(window);
    static_cast<backend::fg_dx12::Window*>(window)->Wait();
    backend::WindowStatusDx12 status;
    NexusTemporalQueryWindowDx12(window, &status);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    display.stopping.store(true);
    display.worker.join();
    std::set<uint32_t> seen_presentations;
    for (const auto& event : display.displayed) seen_presentations.insert(event.PresentCount);
    uint32_t physical_count = 0;
    swapchain->GetLastPresentCount(&physical_count);
    if (native_output_limit) {
      uint32_t drained_physical = 0;
      require(sample == sample_at.size() && SUCCEEDED(observations.driver->GetLastPresentCount(&drained_physical))
                  && physical_count == drained_physical, "Drained SDK and physical Present counts disagree");
      std::array<double, 3> source_fps{}, physical_fps{}, sample_seconds{};
      for (size_t phase = 0; phase < source_fps.size(); ++phase) {
        const auto& start = limit_samples[2 * phase];
        const auto& end = limit_samples[2 * phase + 1];
        const auto sources = end.source - start.source;
        const auto pictures = end.physical - start.physical;
        const auto seconds = std::chrono::duration<double>(end.at - start.at).count();
        sample_seconds[phase] = seconds;
        source_fps[phase] = sources / seconds;
        physical_fps[phase] = pictures / seconds;
        uint32_t matched_base = 0, matched_interpolated = 0;
        for (const auto& [ordinal, capture] : observations.presented) {
          if (ordinal <= start.physical || ordinal > end.physical || capture >= observations.frames.size()) continue;
          if (observations.frames[capture].frame.generated) ++matched_interpolated;
          else ++matched_base;
        }
        const bool capped = phase == 1;
        std::cout << "FFX_NATIVE_CAP phase=" << phase << " generation=" << end.status.buffer_generation
                  << " target=" << end.status.limit.target_fps << " owner=" << static_cast<uint32_t>(end.status.limit.owner)
                  << " waits=" << end.status.limit.software_waits << " seconds=" << seconds
                  << " source_count=" << sources << " physical_count=" << pictures
                  << " matched_b=" << matched_base << " matched_i=" << matched_interpolated
                  << " source_fps=" << source_fps[phase] << " physical_fps=" << physical_fps[phase] << '\n';
        const auto expected_owner = capped ? backend::PacingOwner::NEXUS : backend::PacingOwner::UNCONFIRMED;
        require(start.status.limit.target_fps == (capped ? native_target_fps : 0)
                    && end.status.limit.target_fps == start.status.limit.target_fps
                    && end.status.limit.owner == expected_owner && (end.status.limit.software_waits > 0) == capped,
                "Live cap receipt does not match actual execution in this phase");
        require(sources == 16 && pictures >= 28 && matched_base >= 8 && matched_interpolated >= 8,
                "Insufficient native one-B/one-I traffic for a cap comparison");
      }
      const double target_source = native_target_fps / 2.;
      const double source_sample_step = 1. / sample_seconds[1];
      require((std::min)(physical_fps[0], physical_fps[2]) > native_target_fps
                  && (std::min)(source_fps[0], source_fps[2]) > target_source,
              "Uncapped traffic did not exceed the test cap; choose a lower cap for this machine");
      // The accepted-source endpoints can straddle one asynchronously
      // presented group. Allow one source or two pictures over this window.
      require(std::abs(source_fps[1] - target_source) <= source_sample_step
                  && std::abs(physical_fps[1] - native_target_fps) <= 2. * source_sample_step
                  && source_fps[1] < (std::min)(source_fps[0], source_fps[2])
                  && physical_fps[1] < (std::min)(physical_fps[0], physical_fps[2]),
              "Measured capped source and physical rates did not move to the requested 2x budget");
      swapchain.Reset();
      NexusTemporalDestroyWindowDx12(window);
      window = nullptr;
      DestroyWindow(hwnd);
      hwnd = nullptr;
      for (size_t index = 0; index < uploads.size(); ++index) uploads[index]->Unmap(0, nullptr);
      CloseHandle(completed);
      UnregisterClassW(window_class.lpszClassName, instance);
      std::cout << "PASS FFX native output cap evidence=NATIVE_GPU target=" << native_target_fps << " multiplier=2\n";
      return 0;
    }
    uint32_t pixel_generated = 0, distinct_generated = 0, displayed_generated = 0, color_errors = 0;
    for (uint32_t index = 0; index < std::min<uint32_t>(observations.count.load(), static_cast<uint32_t>(observations.frames.size())); ++index) {
      const auto& observed = observations.frames[index];
      if (!observed.frame.generated) continue;
      ++pixel_generated;
      const uint8_t* pixels = nullptr;
      const D3D12_RANGE range{0, width * 4};
      if (SUCCEEDED(observed.pixels->Map(0, &range, reinterpret_cast<void**>(const_cast<uint8_t**>(&pixels))))) {
        double sum = 0, blue_sum = 0;
        uint32_t total = 0;
        for (uint32_t x = 0; x < width; ++x) {
          if (pixels[x * 4] > 150 && pixels[x * 4 + 1] < 80) {
            sum += x;
            blue_sum += pixels[x * 4 + 2];
            ++total;
          }
        }
        if (total > 40 && total < 90) {
          const bool edited = observed.frame.color_version >= 21 && observed.frame.color_version <= 40;
          if ((blue_sum / total > 120.0) != edited) ++color_errors;
          const double left = sum / total - 31.5;
          const double remainder = std::fmod(left, 8.0);
          if (remainder > 1.5 && remainder < 6.5) {
            ++distinct_generated;
            for (const auto& [ordinal, capture] : observations.presented) {
              if (capture == index && seen_presentations.contains(ordinal)) ++displayed_generated;
            }
          }
        }
        observed.pixels->Unmap(0, nullptr);
      }
    }
    std::cout << "FG_NATIVE scheduled=" << scheduled << " dispatches=" << status.generated_dispatches
              << " base_callbacks=" << status.base_callbacks << " generated_callbacks=" << status.generated_callbacks
              << " generated_pixels=" << pixel_generated << " distinct_midpoints=" << distinct_generated
              << " actual_last_present=" << physical_count << " stats_valid=" << status.display_statistics_valid
              << " actual_displayed=" << status.display_statistics.PresentCount
              << " independent_display_events=" << display.displayed.size()
              << " pixel_paired_displayed_intermediates=" << displayed_generated
              << " final_color_version_errors=" << color_errors << '\n';
    require(scheduled > 20 && status.generated_dispatches > 20 && pixel_generated > 20 && distinct_generated > 10,
            "Real generated outputs are missing or duplicate whole base positions");
    require(color_errors == 0, "FG read a color version from before or after the actual controlled edit");
    require(physical_count > 100, "Physical chain did not submit additional presentations");
    require(status.display_statistics_valid && status.display_statistics.PresentCount > 100,
            "Actual DXGI display statistics did not confirm the physical presentations");
    require(displayed_generated > 10,
            "Independent real-driver display events did not confirm the pixel-paired generated presentations");

    NexusTemporalBeginWindowResizeDx12(window);
    require(SUCCEEDED(swapchain->ResizeBuffers(3, 640, 360, description.Format, description.Flags)), "Actual SDK resize failed");
    require(NexusTemporalEndWindowResizeDx12(window, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == backend::WindowResult::READY,
            "FG context did not recover at the actual new size");
    ComPtr<ID3D12DescriptorHeap> targets;
    const D3D12_DESCRIPTOR_HEAP_DESC target_heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    require(SUCCEEDED(device->CreateDescriptorHeap(&target_heap, IID_PPV_ARGS(&targets))), "Resize RTV heap failed");
    std::array<ComPtr<ID3D12Resource>, 2> resized_guides;
    std::array<ComPtr<ID3D12Resource>, 2> resized_uploads;
    std::array<void*, 2> resized_mapping{};
    constexpr uint32_t guide_width = 320, guide_height = 180;
    for (uint32_t index = 0; index < 2; ++index) {
      const auto bytes = (index == 0 ? 8u : 4u);
      const auto format = (index == 0 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32_FLOAT);
      const D3D12_RESOURCE_DESC texture{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = guide_width, .Height = guide_height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0}};
      require(SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&resized_guides[index]))),
              "Resized guide creation failed");
      const D3D12_RESOURCE_DESC upload{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = uint64_t{guide_width} * guide_height * bytes, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      require(SUCCEEDED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &upload,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&resized_uploads[index]))),
              "Resized guide upload failed");
      const D3D12_RANGE no_read{};
      require(SUCCEEDED(resized_uploads[index]->Map(0, &no_read, &resized_mapping[index])), "Resize upload mapping failed");
      std::fill_n(static_cast<float*>(resized_mapping[index]), guide_width * guide_height * (index == 0 ? 2 : 1), index == 0 ? 0.f : 0.8f);
    }
    auto* resized_window = static_cast<backend::fg_dx12::Window*>(window);
    for (uint32_t frame = 0; frame < 8; ++frame) {
      require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(commands->Reset(allocator.Get(), nullptr)), "Resize list reset failed");
      if (frame == 0) {
        for (uint32_t index = 0; index < 2; ++index) {
          const D3D12_TEXTURE_COPY_LOCATION source{.pResource = resized_uploads[index].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Footprint = {.Format = (index == 0 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32_FLOAT), .Width = guide_width, .Height = guide_height, .Depth = 1, .RowPitch = guide_width * (index == 0 ? 8u : 4u)}}};
          const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = resized_guides[index].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
          commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
          const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                               .Transition = {.pResource = resized_guides[index].Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
          commands->ResourceBarrier(1, &barrier);
        }
      }
      ComPtr<ID3D12Resource> image;
      require(SUCCEEDED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&image))), "Resized buffer missing");
      require(image->GetDesc().Width == 640 && image->GetDesc().Height == 360, "Old-sized SDK buffer survived resize");
      const auto target = targets->GetCPUDescriptorHandleForHeapStart();
      device->CreateRenderTargetView(image.Get(), nullptr, target);
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                     .Transition = {.pResource = image.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_PRESENT, .StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET}};
      commands->ResourceBarrier(1, &barrier);
      const float color[]{0.1f, 0.2f, 0.4f, 1.f};
      commands->ClearRenderTargetView(target, color, 0, nullptr);
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
      commands->ResourceBarrier(1, &barrier);
      require(SUCCEEDED(commands->Close()), "Resize source close failed");
      ID3D12CommandList* lists[]{commands.Get()};
      queue->ExecuteCommandLists(1, lists);
      require(SUCCEEDED(queue->Signal(producer.Get(), ++producer_value)), "Resize source signal failed");
      const bool missing_depth = frame == 6;
      const auto slot_index = swapchain->GetCurrentBackBufferIndex();
      const backend::WindowFrameDx12 input{.final_color = image.Get(), .motion = resized_guides[0].Get(),
          .depth = (missing_depth ? nullptr : resized_guides[1].Get()), .producer_fence = producer.Get(), .producer_value = producer_value,
          .source_epoch = 3, .source_sequence = frame + 1, .color_version = 100 + frame, .frame_time_ms = 1000.f / 30.f,
          .motion_scale_x = guide_width, .motion_scale_y = guide_height};
      backend::WindowReceiptDx12 receipt;
      const auto result = NexusTemporalPrepareWindowDx12(window, &input, &receipt);
      require(result == (frame < 6 ? backend::WindowResult::WARMING : backend::WindowResult::READY), "Resize reset/recovery history is wrong");
      const auto& prepared_slot = resized_window->slots[slot_index];
      auto* expected_depth = (missing_depth ? resized_window->fallback_depth.texture.Get() : resized_guides[1].Get());
      require(expected_depth != nullptr && prepared_slot.depth.Get() == expected_depth
                  && prepared_slot.motion.Get() == resized_guides[0].Get()
                  && backend::fsr_prepare::MatchesRaster(expected_depth, guide_width, guide_height),
              "FFX Prepare depth-only fallback changed motion, missed its raster, or failed to restore depth");
      require(SUCCEEDED(swapchain->Present(0, 0)), "New-sized SDK Present failed");
      producer->SetEventOnCompletion(producer_value, completed);
      WaitForSingleObject(completed, 30000);
    }
    for (uint32_t index = 0; index < 2; ++index) resized_uploads[index]->Unmap(0, nullptr);
    NexusTemporalDisableWindowDx12(window);
    resized_window->Wait();
    auto* plane = resized_window->fallback_depth.texture.Get();
    const auto plane_desc = plane->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT plane_layout{};
    uint64_t plane_bytes = 0;
    device->GetCopyableFootprints(&plane_desc, 0, 1, 0, &plane_layout, nullptr, nullptr, &plane_bytes);
    const D3D12_HEAP_PROPERTIES plane_heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC plane_buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = plane_bytes,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    ComPtr<ID3D12Resource> plane_pixels;
    require(SUCCEEDED(device->CreateCommittedResource(&plane_heap, D3D12_HEAP_FLAG_NONE, &plane_buffer,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&plane_pixels)))
                && SUCCEEDED(allocator->Reset()) && SUCCEEDED(commands->Reset(allocator.Get(), nullptr)), "Read plane setup failed");
    D3D12_RESOURCE_BARRIER plane_barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = plane, .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    commands->ResourceBarrier(1, &plane_barrier);
    const D3D12_TEXTURE_COPY_LOCATION plane_to{.pResource = plane_pixels.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = plane_layout};
    const D3D12_TEXTURE_COPY_LOCATION plane_from{.pResource = plane, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    commands->CopyTextureRegion(&plane_to, 0, 0, 0, &plane_from, nullptr);
    std::swap(plane_barrier.Transition.StateBefore, plane_barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &plane_barrier);
    require(SUCCEEDED(commands->Close()), "Read plane close failed");
    ID3D12CommandList* read_plane[]{commands.Get()};
    queue->ExecuteCommandLists(1, read_plane);
    require(SUCCEEDED(queue->Signal(producer.Get(), ++producer_value))
                && SUCCEEDED(producer->SetEventOnCompletion(producer_value, completed))
                && WaitForSingleObject(completed, 30000) == WAIT_OBJECT_0, "Read plane did not retire");
    void* mapped_plane = nullptr;
    require(SUCCEEDED(plane_pixels->Map(0, nullptr, &mapped_plane)), "Read plane map failed");
    bool all_plane = true;
    for (uint32_t y = 0; y < guide_height; ++y) {
      const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mapped_plane)
          + plane_layout.Offset + uint64_t{plane_layout.Footprint.RowPitch} * y);
      all_plane &= std::all_of(row, row + guide_width, [](uint16_t value) { return value == 0x3800; });
    }
    const D3D12_RANGE no_plane_write{};
    plane_pixels->Unmap(0, &no_plane_write);
    require(all_plane, "Prepared FSR plane contains undefined or non-plane depth in its raster");
    std::cout << "RESIZE_NATIVE 512x288->640x360 guide_grid=320x180 source_frames=8 reset_scratch=1 resumed_generated=2"
                 " depth_only_fallback=1 depth_restored=1 plane_pixels=57600\n";
    std::cout << "release DX12 primary chain, then provider\n";
    swapchain.Reset();
    NexusTemporalDestroyWindowDx12(window);
    window = nullptr;
    DestroyWindow(hwnd);
    hwnd = nullptr;
    observations.driver.Reset();

    hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST, window_class.lpszClassName, L"Temporal D3D11 FG native test",
                           WS_POPUP, 32, 32, width, height, nullptr, nullptr, instance, nullptr);
    require(hwnd != nullptr, "Own D3D11 test window creation failed");
    ComPtr<ID3D11Device> device11;
    ComPtr<ID3D11DeviceContext> context11;
    auto created11 = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                                       nullptr, 0, D3D11_SDK_VERSION, &device11, nullptr, &context11);
    if (created11 == DXGI_ERROR_SDK_COMPONENT_MISSING) {
      created11 = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                    nullptr, 0, D3D11_SDK_VERSION, &device11, nullptr, &context11);
    }
    require(SUCCEEDED(created11), "Native D3D11 device or immediate context failed");
    ComPtr<ID3D11InfoQueue> errors11;
    device11.As(&errors11);
    create_readbacks(&dx11_observations);
    ComPtr<DriverFactory> factory11;
    factory11.Attach(new DriverFactory(factory.Get(), &dx11_observations));
    auto description11 = description;
    description11.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description11.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;

    struct SourceCallbackState {
      ID3D12Resource* guides[2]{};
      ID3D11Texture2D* application_color = nullptr;
      uint32_t width = 0, height = 0;
      uint32_t prepared = 0, accepted = 0, scheduled = 0, errors = 0;
      uint64_t epoch = 0;
      void* owner = nullptr;
    } state11{.guides = {textures[1].Get(), textures[2].Get()}, .width = width, .height = height};
    const backend::Dx11Callbacks callbacks11{
        .prepare = +[](const backend::Dx11SourceFrame* source, backend::WindowFrameDx12* input, void* context) noexcept -> bool {
          auto* state = static_cast<SourceCallbackState*>(context);
          if (source->application != state->owner || source->application_color != state->application_color
              || source->application->GetCurrentBackBufferIndex() != 0 || source->shared_color == nullptr
              || source->producer_fence == nullptr || source->producer_value == 0
              || source->shared_color->GetDesc().Format != DXGI_FORMAT_R8G8B8A8_UNORM) {
            ++state->errors;
            return false;
          }
          ++state->prepared;
          state->epoch = source->buffer_generation;
          input->motion = state->guides[0];
          input->depth = state->guides[1];
          input->source_time_ns = static_cast<int64_t>(source->application_attempt) * 33'333'333;
          input->frame_time_ms = 1000.f / 30.f;
          input->motion_scale_x = static_cast<float>(state->width);
          input->motion_scale_y = static_cast<float>(state->height);
          input->nr_edited = source->buffer_generation == 1 && source->application_attempt >= 21 && source->application_attempt <= 40;
          input->enabled = true;
          return true;
        },
        .submitted = +[](const backend::Dx11SourceFrame* source, const backend::WindowReceiptDx12* receipt, HRESULT result, void* context) noexcept {
          auto* state = static_cast<SourceCallbackState*>(context);
          if (result != S_OK || !receipt->first_color_read_submitted || receipt->source_epoch != source->buffer_generation
              || receipt->source_sequence != source->application_attempt || receipt->color_version != source->application_attempt) {
            ++state->errors;
          }
          state->accepted += result == S_OK;
          state->scheduled += receipt->generation_scheduled; },
        .context = &state11};
    const backend::CreateFrontendDx11 create11{
        .application_device = device11.Get(), .application_context = context11.Get(), .bridge_device = device.Get(), .window = {.queue = queue.Get(), .factory = factory11.Get(), .window = hwnd, .description = &description11, .library_path = arguments[1], .observer = Observe, .observer_context = &dx11_observations}, .callbacks = callbacks11};
    const backend::WindowFunctionsDx12 functions11{
        .create = &CreateDx11Window,
        .prepare = &NexusTemporalPrepareWindowDx12,
        .disable = &NexusTemporalDisableWindowDx12,
        .observe_present = &NexusTemporalObserveWindowPresentDx12,
        .begin_resize = &NexusTemporalBeginWindowResizeDx12,
        .end_resize = &EndDx11Resize,
        .query = &NexusTemporalQueryWindowDx12,
        .destroy = &NexusTemporalDestroyWindowDx12,
        .present = &PresentDx11Window};
    require(NexusTemporalCreateConfiguredFrontendDx11(&create11, &functions11, &state11.owner, &swapchain)
                == backend::WindowResult::READY,
            "D3D11 application frontend or unique physical SDK chain failed");
    require(NexusTemporalOwnsFrontendDx11(swapchain.Get()) && NexusTemporalActiveFrontendsDx11() == 1
                && !NexusTemporalOwnsFrontendDx11(dx11_observations.driver.Get()),
            "D3D11 frontend's actual COM identity not tracked");
    require(backend::dx11_frontend::AcceptedOutputContentionTest::Check(
                static_cast<backend::dx11_frontend::Frontend*>(swapchain.Get()), hwnd),
            "fresh zero accepted FPS survives frame mutex contention and cannot cross a window, generation or revocation");
    ComPtr<ID3D11Device> retained_device;
    require(SUCCEEDED(swapchain->GetDevice(IID_PPV_ARGS(&retained_device))) && retained_device.Get() == device11.Get(),
            "D3D11 frontend did not preserve the application device");
    ComPtr<ID3D11Texture2D> retained_texture;
    require(SUCCEEDED(swapchain->GetBuffer(0, IID_PPV_ARGS(&retained_texture))), "Application-side D3D11 texture missing");
    state11.application_color = retained_texture.Get();
    ComPtr<ID3D11RenderTargetView> retained_target;
    require(SUCCEEDED(device11->CreateRenderTargetView(retained_texture.Get(), nullptr, &retained_target)),
            "Application-side D3D11 RTV cannot be retained");
    D3D11_RENDER_TARGET_VIEW_DESC srgb_view{.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
    ComPtr<ID3D11RenderTargetView> retained_srgb;
    require(SUCCEEDED(device11->CreateRenderTargetView(retained_texture.Get(), &srgb_view, &retained_srgb)),
            "Application-side native sRGB RTV is missing");
    require(swapchain->GetFrameLatencyWaitableObject() == nullptr, "Frontend exposed an unrequested physical waitable handle");
    DXGI_SWAP_CHAIN_DESC1 application_description{};
    require(SUCCEEDED(swapchain->GetDesc1(&application_description)) && application_description.Format == description11.Format,
            "Application format not preserved");
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    DisplayEvents display11(dx11_observations.driver.Get());
    require(SUCCEEDED(swapchain->Present(0, DXGI_PRESENT_TEST)) && state11.prepared == 0 && state11.accepted == 0,
            "D3D11 TEST created a source transaction");
    std::vector<std::array<uint8_t, 4>> application_pixels(width * height);
    auto* motion = static_cast<float*>(mapped[1]);
    auto* depth = static_cast<float*>(mapped[2]);
    uint32_t last_object_x = 0;
    for (uint32_t frame = 0; frame < 48; ++frame) {
      const auto started = std::chrono::steady_clock::now();
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      const uint32_t object_x = 48 + frame * 8;
      last_object_x = object_x;
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const auto pixel = y * width + x;
          const bool object = x >= object_x && x < object_x + 64 && y >= 48 && y < 144;
          const uint8_t blue = (object ? (frame >= 20 && frame < 40 ? 180 : 40) : 80);
          application_pixels[pixel] = {blue, static_cast<uint8_t>(object ? 20 : 35), static_cast<uint8_t>(object ? 230 : 10), 255};
          motion[pixel * 2] = (object ? -8.f / width : 0.f);
          motion[pixel * 2 + 1] = 0.f;
          depth[pixel] = (object ? 0.8f : 0.1f);
        }
      }
      require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(commands->Reset(allocator.Get(), nullptr)), "D3D11 guide list reset failed");
      for (uint32_t index = 1; index < 3; ++index) {
        D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                       .Transition = {.pResource = textures[index].Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
        commands->ResourceBarrier(1, &barrier);
        const D3D12_TEXTURE_COPY_LOCATION source{.pResource = uploads[index].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Footprint = {.Format = formats[index], .Width = width, .Height = height, .Depth = 1, .RowPitch = width * bytes_per_pixel[index]}}};
        const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = textures[index].Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        commands->ResourceBarrier(1, &barrier);
      }
      require(SUCCEEDED(commands->Close()), "D3D11 guide list close failed");
      ID3D12CommandList* lists[]{commands.Get()};
      queue->ExecuteCommandLists(1, lists);
      require(SUCCEEDED(queue->Signal(producer.Get(), ++producer_value)), "D3D11 guide signal failed");
      context11->UpdateSubresource(retained_texture.Get(), 0, nullptr, application_pixels.data(), width * 4, 0);
      ID3D11RenderTargetView* target = retained_target.Get();
      context11->OMSetRenderTargets(1, &target, nullptr);
      require(swapchain->Present(0, 0) == S_OK, "D3D11 application Present failed");
      ComPtr<ID3D11Texture2D> queried;
      ComPtr<ID3D11RenderTargetView> after;
      context11->OMGetRenderTargets(1, &after, nullptr);
      require(SUCCEEDED(swapchain->GetBuffer(0, IID_PPV_ARGS(&queried))) && queried.Get() == retained_texture.Get()
                  && after == nullptr,
              "Flip changed retained D3D11 texture identity or failed to unbind its RTV");
      require(SUCCEEDED(producer->SetEventOnCompletion(producer_value, completed))
                  && WaitForSingleObject(completed, 30000) == WAIT_OBJECT_0,
              "D3D11 guide upload still busy");
      std::this_thread::sleep_until(started + std::chrono::microseconds(33333));
    }
    require(state11.prepared == 48 && state11.accepted == 48 && state11.errors == 0 && state11.scheduled > 20,
            "D3D11 frontend did not commit each accepted source once");

    // The dirty rectangle overlays part of the scroll destination. Its
    // untouched red edge distinguishes the previous base from the last I.
    RECT dirty{412, 64, 416, 96};
    RECT scroll{400, 68, 480, 94};
    POINT offset{-16, 0};
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const bool changed = x >= static_cast<uint32_t>(dirty.left) && x < static_cast<uint32_t>(dirty.right)
                             && y >= static_cast<uint32_t>(dirty.top) && y < static_cast<uint32_t>(dirty.bottom);
        application_pixels[y * width + x] = (changed ? std::array<uint8_t, 4>{9, 218, 33, 255}
                                                     : std::array<uint8_t, 4>{240, 70, 25, 255});
      }
    }
    context11->UpdateSubresource(retained_texture.Get(), 0, nullptr, application_pixels.data(), width * 4, 0);
    const D3D11_QUERY_DESC query{.Query = D3D11_QUERY_OCCLUSION_PREDICATE};
    ComPtr<ID3D11Predicate> skip_copies;
    require(SUCCEEDED(device11->CreatePredicate(&query, &skip_copies)), "D3D11 occlusion predicate creation failed");
    context11->Begin(skip_copies.Get());
    context11->End(skip_copies.Get());
    context11->SetPredication(skip_copies.Get(), FALSE);
    const DXGI_PRESENT_PARAMETERS regions{.DirtyRectsCount = 1, .pDirtyRects = &dirty, .pScrollRect = &scroll, .pScrollOffset = &offset};
    NexusTemporalClearAllFrontendsDx11(&regions);
    require(swapchain->Present1(0, 0, &regions) == S_OK && state11.accepted == 49, "D3D11 partial Present1 failed");
    ComPtr<ID3D11Predicate> restored_predicate;
    BOOL restored_value = TRUE;
    context11->GetPredication(&restored_predicate, &restored_value);
    require(restored_predicate == skip_copies && !restored_value, "D3D11 partial copy changed application predication");
    context11->SetPredication(nullptr, FALSE);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    UINT before_clear = 0;
    require(SUCCEEDED(swapchain->GetLastPresentCount(&before_clear)), "D3D11 physical present count unavailable");
    NexusTemporalClearAllFrontendsDx11(&state11);
    for (uint32_t frame = 0; frame < 4; ++frame) {
      context11->UpdateSubresource(retained_texture.Get(), 0, nullptr, application_pixels.data(), width * 4, 0);
      require(swapchain->Present(0, 0) == S_OK, "D3D11 base-only present after callback clear failed");
      std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    UINT after_clear = 0;
    require(SUCCEEDED(swapchain->GetLastPresentCount(&after_clear)) && after_clear == before_clear + 4
                && state11.prepared == 49 && state11.accepted == 49 && state11.errors == 0,
            "Callback removal did not leave exactly one native base present per submission");
    display11.stopping.store(true);
    display11.worker.join();
    std::set<uint32_t> dx11_displayed;
    for (const auto& event : display11.displayed) dx11_displayed.insert(event.PresentCount);
    uint32_t dx11_midpoints = 0, dx11_paired = 0, dx11_color_errors = 0, dirty_checked = 0;
    for (const auto& [ordinal, capture] : dx11_observations.presented) {
      if (!dx11_displayed.contains(ordinal)) continue;
      const auto& observed = dx11_observations.frames[capture];
      const auto& frame = observed.frame;
      const std::array<uint8_t, 4>* pixels = nullptr;
      const D3D12_RANGE range{0, width * 4};
      require(SUCCEEDED(observed.pixels->Map(0, &range, reinterpret_cast<void**>(const_cast<std::array<uint8_t, 4>**>(&pixels)))),
              "D3D11 physical output row read failed");
      if (frame.generated && frame.color_version <= 48) {
        double x_sum = 0, blue_sum = 0;
        uint32_t red = 0;
        for (uint32_t x = 0; x < width; ++x) {
          if (pixels[x][0] > 150 && pixels[x][1] < 80) {
            x_sum += x;
            blue_sum += pixels[x][2];
            ++red;
          }
        }
        if (red > 40 && red < 90) {
          const bool edited = frame.color_version >= 21 && frame.color_version <= 40;
          if ((blue_sum / red > 120.0) != edited) ++dx11_color_errors;
          const auto remainder = std::fmod(x_sum / red - 31.5, 8.0);
          if (remainder > 1.5 && remainder < 6.5) ++dx11_midpoints;
        }
        ++dx11_paired;
      } else if (!frame.generated && frame.color_version == 49) {
        for (uint32_t x = 0; x < width; ++x) {
          const auto source_x = (x >= static_cast<uint32_t>(scroll.left) && x < static_cast<uint32_t>(scroll.right) ? x + 16 : x);
          const bool object = source_x >= last_object_x && source_x < last_object_x + 64;
          auto expected = (object ? std::array<uint8_t, 4>{230, 20, 40, 255} : std::array<uint8_t, 4>{10, 35, 80, 255});
          if (x >= static_cast<uint32_t>(dirty.left) && x < static_cast<uint32_t>(dirty.right)) {
            expected = {33, 218, 9, 255};
          }
          require(pixels[x] == expected, "D3D11 scroll did not come from the last accepted application base");
          ++dirty_checked;
        }
      }
      observed.pixels->Unmap(0, nullptr);
    }
    std::cout << "DX11_FG_NATIVE application_sources=" << state11.accepted << " scheduled=" << state11.scheduled
              << " actual_presented=" << after_clear << " independent_display_events=" << display11.displayed.size()
              << " pixel_paired=" << dx11_paired << " distinct_midpoints=" << dx11_midpoints
              << " final_color_version_errors=" << dx11_color_errors << " scroll_base_pixels=" << dirty_checked
              << " base_after_clear=" << after_clear - before_clear << '\n';
    require(dx11_paired > 20 && dx11_midpoints > 15 && dx11_color_errors == 0 && dirty_checked == width,
            "D3D11 physical display, same-base color or dirty/scroll result missing");

    retained_target.Reset();
    retained_texture.Reset();
    require(swapchain->ResizeBuffers(3, 640, 360, description11.Format, description11.Flags) == DXGI_ERROR_INVALID_CALL,
            "D3D11 resize allowed an outstanding sRGB RTV");
    ComPtr<ID3D11Resource> original;
    retained_srgb->GetResource(&original);
    require(SUCCEEDED(swapchain->GetBuffer(0, IID_PPV_ARGS(&retained_texture))) && original.Get() == retained_texture.Get(),
            "D3D11 failed resize replaced the held logical backbuffer");
    original.Reset();
    retained_srgb.Reset();
    retained_texture.Reset();
    fail_dx11_end_resize = true;
    require(swapchain->ResizeBuffers(3, 640, 360, description11.Format, description11.Flags) == E_FAIL
                && !fail_dx11_end_resize.load(),
            "D3D11 resize hid the injected EndResize failure");
    require(SUCCEEDED(swapchain->GetBuffer(0, IID_PPV_ARGS(&retained_texture))), "New D3D11 application buffer unavailable");
    D3D11_TEXTURE2D_DESC resized11{};
    retained_texture->GetDesc(&resized11);
    require(resized11.Width == 640 && resized11.Height == 360 && resized11.Format == description11.Format,
            "D3D11 new buffer does not match application size/format");
    require(SUCCEEDED(device11->CreateRenderTargetView(retained_texture.Get(), &srgb_view, &retained_srgb)),
            "D3D11 resize lost the sRGB RTV contract");
    retained_srgb.Reset();
    state11.application_color = retained_texture.Get();
    state11.guides[0] = resized_guides[0].Get();
    state11.guides[1] = resized_guides[1].Get();
    state11.width = guide_width;
    state11.height = guide_height;
    const auto before_recovery = state11.scheduled;
    NexusTemporalConfigureFrontendDx11(state11.owner, &callbacks11);
    application_pixels.assign(size_t{640} * 360, {52, 79, 34, 255});
    for (uint32_t frame = 0; frame < 8; ++frame) {
      context11->UpdateSubresource(retained_texture.Get(), 0, nullptr, application_pixels.data(), 640 * 4, 0);
      require(swapchain->Present(0, 0) == S_OK, "D3D11 resized app present failed");
      std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    require(state11.epoch == 2 && state11.scheduled == before_recovery + 2 && state11.errors == 0,
            "D3D11 resize did not establish a new source epoch with actual FG recovery");
    NexusTemporalClearAllFrontendsDx11(&state11);
    const auto application_identity = [&] {
      backend::ApplicationFrameIdentityDxgi identity;
      UINT size = sizeof(identity);
      require(swapchain->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &identity) == S_OK
                  && size == sizeof(identity),
              "D3D11 application identity is unavailable");
      return identity;
    };
    const auto before_failures = application_identity();
    UINT identity_size = sizeof(uint32_t);
    uint32_t too_short = 0;
    require(swapchain->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &identity_size, &too_short) == DXGI_ERROR_MORE_DATA
                && identity_size == sizeof(backend::ApplicationFrameIdentityDxgi),
            "D3D11 identity did not return its required size");
    const auto before_get_buffer_present = dx11_frontend_faults.present_calls;
    dx11_frontend_faults.next_get_buffer = E_ACCESSDENIED;
    const auto get_buffer_failure = swapchain->Present(0, 0);
    require(dx11_frontend_faults.failed_get_buffers == 1 && dx11_frontend_faults.next_get_buffer == S_OK,
            "D3D11 fault did not reach the frontend's SDK proxy GetBuffer");
    require(get_buffer_failure == E_ACCESSDENIED && dx11_frontend_faults.present_calls == before_get_buffer_present,
            "D3D11 GetBuffer HRESULT was lost or its failed B reached the owner");
    require(application_identity().application_attempt == before_failures.application_attempt + 1,
            "D3D11 terminal attempt reused its application identity");
    // Reuse the same copy slot after enough formal attempts. A list left open
    // by GetBuffer failure would fail its next Reset.
    for (uint32_t attempt = 0; attempt < 8; ++attempt) {
      require(swapchain->Present(0, 0) == S_OK, "D3D11 copy slot failed to recover after GetBuffer failure");
    }
    const auto drain_frontend_queue = [&] {
      require(SUCCEEDED(queue->Signal(producer.Get(), ++producer_value))
                  && SUCCEEDED(producer->SetEventOnCompletion(producer_value, completed))
                  && WaitForSingleObject(completed, 30000) == WAIT_OBJECT_0,
              "D3D11 setup left the frontend copy queue busy");
    };
    drain_frontend_queue();
    const auto before_retry = application_identity();
    const auto before_retry_calls = dx11_frontend_faults.present_calls;
    dx11_frontend_faults.next_present = DXGI_ERROR_WAS_STILL_DRAWING;
    require(swapchain->Present1(0, DXGI_PRESENT_DO_NOT_WAIT, &regions) == DXGI_ERROR_WAS_STILL_DRAWING
                && dx11_frontend_faults.next_present == S_OK
                && dx11_frontend_faults.present_calls == before_retry_calls + 1,
            "D3D11 nonblocking injection did not reach the owner");
    const auto pending_copy_count = dx11_frontend_faults.get_buffer_calls;
    const auto before_pending_test = dx11_frontend_faults.test_calls;
    require(swapchain->Present(0, DXGI_PRESENT_TEST) == S_OK
                && dx11_frontend_faults.test_calls == before_pending_test + 1
                && application_identity().application_attempt == before_retry.application_attempt,
            "D3D11 TEST changed the pending attempt");
    dx11_frontend_faults.next_present = DXGI_STATUS_OCCLUDED;
    require(swapchain->Present1(0, DXGI_PRESENT_DO_NOT_WAIT, &regions) == DXGI_STATUS_OCCLUDED
                && dx11_frontend_faults.get_buffer_calls == pending_copy_count
                && application_identity().application_attempt == before_retry.application_attempt + 1,
            "D3D11 same-argument retry did not finish the original attempt");
    drain_frontend_queue();
    const auto before_replacement = application_identity();
    dx11_frontend_faults.next_present = DXGI_ERROR_WAS_STILL_DRAWING;
    require(swapchain->Present1(0, DXGI_PRESENT_DO_NOT_WAIT, &regions) == DXGI_ERROR_WAS_STILL_DRAWING
                && dx11_frontend_faults.next_present == S_OK,
            "D3D11 dirty replacement setup failed");
    const auto before_replacement_copy = dx11_frontend_faults.get_buffer_calls;
    ++dirty.left;
    dx11_frontend_faults.next_present = DXGI_STATUS_OCCLUDED;
    require(swapchain->Present1(0, DXGI_PRESENT_DO_NOT_WAIT, &regions) == DXGI_STATUS_OCCLUDED
                && dx11_frontend_faults.get_buffer_calls == before_replacement_copy + 1
                && application_identity().application_attempt == before_replacement.application_attempt + 2,
            "D3D11 changed dirty rectangle reused the pending B");
    UINT node_masks[]{1, 1, 1};
    IUnknown* other_queues[]{queue.Get(), queue.Get(), queue.Get()};
    require(swapchain->ResizeBuffers1(3, 640, 360, description11.Format, description11.Flags, node_masks, other_queues)
                    == DXGI_ERROR_UNSUPPORTED
                && application_identity().buffer_generation == before_retry.buffer_generation,
            "D3D11 queue resize changed the window generation");
    const auto* dx11_identity = swapchain.Get();
    swapchain.Reset();
    retained_texture.Reset();
    require(NexusTemporalActiveFrontendsDx11() == 0 && !NexusTemporalOwnsFrontendDx11(dx11_identity),
            "D3D11 frontend did not retire its lifetime record");
    DestroyWindow(hwnd);
    hwnd = nullptr;
    dx11_observations.driver.Reset();
    UINT msaa_quality = 0;
    if (SUCCEEDED(device11->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 4, &msaa_quality))
        && msaa_quality != 0) {
      hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST, window_class.lpszClassName, L"D3D11 sRGB MSAA resolve",
                             WS_POPUP, 32, 32, width, height, nullptr, nullptr, instance, nullptr);
      require(hwnd != nullptr, "D3D11 MSAA window creation failed");
      Observations resolved;
      resolved.frames.push_back(std::move(dx11_observations.frames[0]));
      resolved.frames.push_back(std::move(dx11_observations.frames[1]));
      ComPtr<DriverFactory> msaa_factory;
      msaa_factory.Attach(new DriverFactory(factory.Get(), &resolved));
      struct ResolveCapture {
        Observations* output;
        ID3D12CommandQueue* queue;
        ID3D12CommandAllocator* allocator;
        ID3D12GraphicsCommandList* commands;
        bool recorded = false;
      } capture{&resolved, queue.Get(), allocator.Get(), commands.Get()};
      auto msaa_description = description11;
      msaa_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
      msaa_description.SampleDesc = {4, 0};
      msaa_description.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
      auto create_msaa = create11;
      create_msaa.window.window = hwnd;
      create_msaa.window.factory = msaa_factory.Get();
      create_msaa.window.description = &msaa_description;
      create_msaa.window.observer = nullptr;
      create_msaa.window.observer_context = nullptr;
      create_msaa.callbacks = {.prepare = +[](const backend::Dx11SourceFrame* source, backend::WindowFrameDx12* frame,
                                             void* context) noexcept {
        auto* capture = static_cast<ResolveCapture*>(context);
        if (source->pre_effects_color == nullptr || frame->complete_base == nullptr
            || FAILED(capture->allocator->Reset()) || FAILED(capture->commands->Reset(capture->allocator, nullptr))) {
          return false;
        }
        const backend::WindowObservationDx12 scene{
            .commands = capture->commands, .color = source->pre_effects_color, .color_state = source->pre_effects_state};
        const backend::WindowObservationDx12 base{
            .commands = capture->commands, .color = frame->complete_base, .color_state = frame->color_state};
        Observe(&scene, capture->output);
        Observe(&base, capture->output);
        if (FAILED(capture->commands->Close())) return false;
        ID3D12CommandList* reads[]{capture->commands};
        capture->queue->ExecuteCommandLists(1, reads);
        capture->recorded = true;
        return false;
      }, .context = &capture};
      void* msaa_owner = nullptr;
      require(NexusTemporalCreateFrontendDx11(&create_msaa, &msaa_owner, &swapchain) == backend::WindowResult::READY,
              "D3D11 typed sRGB MSAA frontend creation failed");
      ShowWindow(hwnd, SW_SHOWNOACTIVATE);
      require(SUCCEEDED(swapchain->GetBuffer(0, IID_PPV_ARGS(&retained_texture)))
                  && SUCCEEDED(device11->CreateRenderTargetView(retained_texture.Get(), nullptr, &retained_target)),
              "D3D11 typed sRGB MSAA application target failed");
      const float red[]{1.f, 0.f, 0.f, 1.f};
      context11->ClearRenderTargetView(retained_target.Get(), red);
      context11->SetPredication(skip_copies.Get(), FALSE);
      require(NexusTemporalCapturePreEffectsFrontendDx11(swapchain.Get()), "D3D11 typed sRGB early Resolve was not captured");
      require(swapchain->Present(0, 0) == S_OK && capture.recorded, "D3D11 typed sRGB MSAA base did not submit");
      restored_predicate.Reset();
      context11->GetPredication(&restored_predicate, &restored_value);
      require(restored_predicate == skip_copies && !restored_value, "D3D11 MSAA resolve changed application predication");
      context11->SetPredication(nullptr, FALSE);
      require(SUCCEEDED(queue->Signal(producer.Get(), ++producer_value))
                  && SUCCEEDED(producer->SetEventOnCompletion(producer_value, completed))
                  && WaitForSingleObject(completed, 30000) == WAIT_OBJECT_0,
              "D3D11 typed sRGB MSAA resolve readback timed out");
      for (const auto& row : resolved.frames) {
        const D3D12_RANGE samples{0, width * 4};
        void* pixels = nullptr;
        require(SUCCEEDED(row.pixels->Map(0, &samples, &pixels)), "D3D11 typed sRGB MSAA resolve row unavailable");
        const auto* values = static_cast<const uint32_t*>(pixels);
        const bool red_row = std::all_of(values, values + width, [](uint32_t pixel) { return pixel == 0xff0000ffu; });
        row.pixels->Unmap(0, nullptr);
        require(red_row, "D3D11 typed sRGB MSAA Resolve lost early scene or final base pixels");
      }
      retained_target.Reset();
      retained_texture.Reset();
      swapchain.Reset();
      DestroyWindow(hwnd);
      hwnd = nullptr;
      std::cout << "DX11_SRGB_MSAA early_and_base_rows=2 samples=4 predicate_restored=1\n";
    } else {
      std::cout << "DX11_SRGB_MSAA skipped=unsupported_format_sample_count\n";
    }
    if (errors11 != nullptr) {
      uint64_t invalid = 0;
      for (uint64_t index = 0; index < errors11->GetNumStoredMessagesAllowedByRetrievalFilter(); ++index) {
        size_t length = 0;
        errors11->GetMessage(index, nullptr, &length);
        std::vector<uint8_t> storage(length);
        auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
        errors11->GetMessage(index, message, &length);
        if (message->Severity <= D3D11_MESSAGE_SEVERITY_ERROR) {
          std::cerr << message->pDescription << '\n';
          ++invalid;
        }
      }
      require(invalid == 0, "D3D11 debug layer reported invalid resource or queue behavior");
    }
    std::cout << "DX11_RESIZE_NATIVE 512x288->640x360 guide_grid=320x180 resumed_generated=2 debug11="
              << (errors11 != nullptr ? "clean" : "unavailable") << '\n';
    // The Vulkan interop caller owns both scheduling and any generated-image
    // presentation. Test its compute-side ABI with distinct caller states.
    {
      constexpr uint32_t image_width = 640, image_height = 360, row_pitch = image_width * 4;
      const backend::CreateGeneratorDx12 compute_creation{
          .device = device.Get(), .width = image_width, .height = image_height, .format = description.Format, .library_path = arguments[1]};
      void* pure_context = nullptr;
      require(NexusTemporalCreateGeneratorDx12(&compute_creation, &pure_context) == backend::WindowResult::READY,
              "FI-only context setup failed");
      std::unique_ptr<void, decltype(&NexusTemporalDestroyGeneratorDx12)> compute(pure_context, NexusTemporalDestroyGeneratorDx12);
      auto texture_description = D3D12_RESOURCE_DESC{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                                     .Width = image_width,
                                                     .Height = image_height,
                                                     .DepthOrArraySize = 1,
                                                     .MipLevels = 1,
                                                     .Format = description.Format,
                                                     .SampleDesc = {1, 0}};
      ComPtr<ID3D12Resource> native_input, native_output, upload, read;
      require(SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_description,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&native_input))),
              "FI-only input failed");
      texture_description.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      require(SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_description,
                                                        D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr, IID_PPV_ARGS(&native_output))),
              "FI-only output failed");
      D3D12_RESOURCE_DESC payload{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = uint64_t{row_pitch} * image_height, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      require(SUCCEEDED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &payload,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload))),
              "FI-only source upload failed");
      payload.Width = row_pitch;
      const D3D12_HEAP_PROPERTIES read_heap{.Type = D3D12_HEAP_TYPE_READBACK};
      require(SUCCEEDED(device->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE, &payload,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&read))),
              "FI-only output readback failed");
      uint32_t ready = 0;
      for (uint32_t frame = 0; frame < 16; ++frame) {
        const bool edited = frame >= 8;
        const auto encoded = (edited ? std::array<uint8_t, 4>{95, 135, 230, 255}
                                     : std::array<uint8_t, 4>{190, 78, 51, 255});
        void* pixels = nullptr;
        const D3D12_RANGE no_read{};
        require(SUCCEEDED(upload->Map(0, &no_read, &pixels)), "FI-only input map failed");
        std::fill_n(static_cast<std::array<uint8_t, 4>*>(pixels), image_width * image_height, encoded);
        upload->Unmap(0, nullptr);
        require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(commands->Reset(allocator.Get(), nullptr)), "FI-only list reset failed");
        const D3D12_TEXTURE_COPY_LOCATION texture_input{.pResource = native_input.Get(),
                                                        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        const D3D12_TEXTURE_COPY_LOCATION staged_input{.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Footprint = {.Format = description.Format, .Width = image_width, .Height = image_height, .Depth = 1, .RowPitch = row_pitch}}};
        commands->CopyTextureRegion(&texture_input, 0, 0, 0, &staged_input, nullptr);
        const backend::WindowFrameDx12 input{.final_color = native_input.Get(), .color_state = D3D12_RESOURCE_STATE_COPY_DEST, .motion = resized_guides[0].Get(), .depth = resized_guides[1].Get(), .source_epoch = 1, .source_sequence = frame + 1, .color_version = frame + 1, .frame_time_ms = 1000.f / 30.f, .motion_scale_x = guide_width, .motion_scale_y = guide_height, .nr_edited = edited};
        const backend::GeneratorFrameDx12 compute_frame{.commands = commands.Get(), .input = &input, .output = native_output.Get(), .output_state = D3D12_RESOURCE_STATE_COPY_SOURCE, .backend_sequence = frame + 1};
        const auto result = NexusTemporalRecordGeneratorDx12(compute.get(), &compute_frame);
        require(result == ((frame % 8) < 6 ? backend::WindowResult::WARMING : backend::WindowResult::READY),
                "FI-only matched guide grid, continuous ID or edited-color reset failed");
        if (result == backend::WindowResult::READY) {
          const D3D12_TEXTURE_COPY_LOCATION output{.pResource = native_output.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
          const D3D12_TEXTURE_COPY_LOCATION output_row{.pResource = read.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Footprint = {.Format = description.Format, .Width = image_width, .Height = 1, .Depth = 1, .RowPitch = row_pitch}}};
          const D3D12_BOX row{0, 80, 0, image_width, 81, 1};
          commands->CopyTextureRegion(&output_row, 0, 0, 0, &output, &row);
        }
        require(SUCCEEDED(commands->Close()), "FI-only list close failed");
        ID3D12CommandList* compute_lists[]{commands.Get()};
        queue->ExecuteCommandLists(1, compute_lists);
        require(SUCCEEDED(queue->Signal(producer.Get(), ++producer_value))
                    && SUCCEEDED(producer->SetEventOnCompletion(producer_value, completed))
                    && WaitForSingleObject(completed, 30000) == WAIT_OBJECT_0,
                "FI-only output not completed");
        if (result == backend::WindowResult::READY) {
          const D3D12_RANGE read_range{0, row_pitch};
          const std::array<uint8_t, 4>* samples = nullptr;
          require(SUCCEEDED(read->Map(0, &read_range, reinterpret_cast<void**>(const_cast<std::array<uint8_t, 4>**>(&samples)))),
                  "FI-only native output not readable");
          const auto sample = samples[image_width / 2];
          read->Unmap(0, nullptr);
          require((sample[2] > sample[0]) == edited && sample[0] > 50,
                  "FI-only used the wrong closed base color domain");
          ++ready;
        }
      }
      require(ready == 4, "FI-only expected four generated results across two histories");
      std::cout << "DX12_FI_COMPUTE grid=320x180 display=640x360 prepared=16 ready=4 color_domains=2 original_copy_states_restored=1\n";
    }

    if (errors != nullptr) {
      uint64_t invalid = 0;
      for (uint64_t index = 0; index < errors->GetNumStoredMessagesAllowedByRetrievalFilter(); ++index) {
        size_t length = 0;
        errors->GetMessage(index, nullptr, &length);
        std::vector<uint8_t> storage(length);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        errors->GetMessage(index, message, &length);
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
          std::cerr << message->pDescription << '\n';
          ++invalid;
        }
      }
      require(invalid == 0, "D3D12 debug layer reported invalid resource or queue behavior");
    }
    for (uint32_t index = 0; index < 3; ++index) uploads[index]->Unmap(0, nullptr);
    CloseHandle(completed);
    UnregisterClassW(window_class.lpszClassName, instance);
    std::cout << "PASS real SDK FG pixels, real-driver Presents and independent display events paired to each output resource/version; human visual acceptance remains separate\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    swapchain.Reset();
    if (window != nullptr) NexusTemporalDestroyWindowDx12(window);
    if (hwnd != nullptr) DestroyWindow(hwnd);
    return 1;
  }
}
