/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "standalone_xefg_owner_cases.hpp"

#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT
#include "../temporal_dxgi.hpp"
#undef NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT

namespace standalone_xefg_handoff_cases {
namespace cases = standalone_xefg_owner_cases;
namespace backend = cases::backend;
namespace adapter = cases::adapter;
namespace sdk = cases::sdk;
namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
using Microsoft::WRL::ComPtr;

enum class Output { BASE, OLD_INTERPOLATION, OLD_SDK_BASE, NEW_INTERPOLATION, NEW_SDK_BASE, UNEXPECTED };

enum class PresentStatus { NORMAL, MISSING, ZERO };
enum class OldCallbacks { BASE, INTERPOLATION_THEN_ASYNC_BASE, SYNCHRONOUS_FOUR };
enum class PendingInterpolation { PRODUCER_FENCE, PHYSICAL_BACKPRESSURE };

template <typename Predicate>
bool Await(Predicate test, std::chrono::milliseconds timeout = std::chrono::seconds(4)) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (!test()) {
    if (std::chrono::steady_clock::now() >= end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

struct MarkerCommands {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;

  HRESULT Begin(ID3D12Device* device) {
    if (list != nullptr) return list->Reset(allocator.Get(), nullptr);
    const auto result = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    if (FAILED(result)) return result;
    return device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
  }

  HRESULT Submit(ID3D12CommandQueue* queue) {
    const auto result = list->Close();
    if (FAILED(result)) return result;
    ID3D12CommandList* work[]{list.Get()};
    queue->ExecuteCommandLists(1, work);
    return S_OK;
  }

  void Paint(ID3D12Device* device, ID3D12Resource* image, D3D12_CPU_DESCRIPTOR_HANDLE rtv, UINT marker) {
    device->CreateRenderTargetView(image, nullptr, rtv);
    const float pixel[]{static_cast<float>(marker) / 255.f, 0.f, 0.f, 1.f};
    sdk::Transition(list.Get(), image, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ClearRenderTargetView(rtv, pixel, 0, nullptr);
    sdk::Transition(list.Get(), image, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
  }
};

struct Fixture : cases::Mock {
  static inline Fixture* active = nullptr;
  static constexpr UINT MARKER_STRIDE = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  static constexpr UINT INTERPOLATION_MARKER = 240;
  Com sdk_proxy{this};
  ComPtr<IDXGIFactory4> factory;
  ComPtr<ID3D12Device> graphics_device;
  ComPtr<ID3D12CommandQueue> application_queue, generation_queue, display_queue;
  ComPtr<IDXGISwapChain4> sdk_chain;
  ComPtr<ID3D12Fence> block_old, old_progress, application_progress, display_progress;
  ComPtr<ID3D12Resource> motion_texture, depth_texture;
  ComPtr<ID3D12Resource> readback_markers;
  ComPtr<ID3D12DescriptorHeap> marker_rtv;
  MarkerCommands app_marker, display_marker, sdk_base_copy;
  std::vector<ComPtr<ID3D12Resource>> backbuffers;
  std::mutex output_mutex;
  std::array<Output, 16> physical_outputs{};
  struct {
    UINT attempts = 0;
    UINT flags = 0;
  } blocked_interpolation;
  DXGI_SWAP_CHAIN_DESC1 physical_desc{};
  backend::XeFGHandoffDx12 route;
  std::atomic_bool inject_old_wait{true};
  std::atomic_bool old_wait_enqueued{false};
  std::atomic_uint32_t presented{0}, creations{0}, initializations{0}, requested{1};
  UINT app_sources = 0, app_submissions = 0, accepted_app_submissions = 0;
  bool simulate_interpolation = false;
  bool warmed_from_base = false;
  bool scheduled_interpolation = false;
  bool delayed_sdk_base = false;
  HRESULT interpolation_admission = E_PENDING;
  PresentStatus injected_status = PresentStatus::NORMAL;
  OldCallbacks old_callbacks = OldCallbacks::BASE;
  bool backpressure_old_base = false;
  bool backpressure_old_interpolation = false;
  bool fault_injected = false;
  bool producer_ready_before_status = false;
  bool observed_enabled_status = false;
  HRESULT old_proxy_result = E_PENDING;
  HRESULT async_base_result = E_PENDING;
  unsigned attempts_before_status = 0;
  UINT synchronous_callbacks = 0;
  std::atomic_uint32_t old_physical_attempts{0};
  std::atomic_bool teardown{false};
  void* owner = nullptr;

  static Fixture& Get(Com* object) { return *static_cast<Fixture*>(object->mock); }

  bool ReadSdkPixels() const {
    return injected_status != PresentStatus::NORMAL || backpressure_old_interpolation
        || old_callbacks == OldCallbacks::SYNCHRONOUS_FOUR;
  }

  ~Fixture() {
    if (display_marker.list == nullptr) return;
    constexpr uint64_t marker_retired = 32;
    if (SUCCEEDED(display_queue->Signal(display_progress.Get(), marker_retired))) {
      display_progress->SetEventOnCompletion(marker_retired, nullptr);
    }
  }

  HRESULT RecordPhysical(UINT flags, Output output) {
    if ((flags & DXGI_PRESENT_TEST) != 0) return S_OK;
    std::lock_guard lock(output_mutex);
    const bool old_callback = (output == Output::OLD_INTERPOLATION || output == Output::OLD_SDK_BASE);
    if (backpressure_old_interpolation && output == Output::OLD_INTERPOLATION && !teardown.load()) {
      ++blocked_interpolation.attempts;
      blocked_interpolation.flags = flags;
      return ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0 ? DXGI_ERROR_WAS_STILL_DRAWING : E_UNEXPECTED);
    }
    if (injected_status != PresentStatus::NORMAL && old_callback && !teardown.load()) {
      if (output == Output::OLD_INTERPOLATION || backpressure_old_base) {
        ++old_physical_attempts;
        return DXGI_ERROR_WAS_STILL_DRAWING;
      }
    }
    const auto index = presented.load();
    if (index >= physical_outputs.size()) return E_UNEXPECTED;
    if (simulate_interpolation && (output == Output::BASE || ReadSdkPixels())) {
      if (const auto result = display_marker.Begin(graphics_device.Get()); FAILED(result)) return result;
      auto* buffer = backbuffers[index % backbuffers.size()].Get();
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = buffer, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = readback_markers.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = {UINT64{index} * MARKER_STRIDE, {physical_desc.Format, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
      const D3D12_BOX pixel{0, 0, 0, 1, 1, 1};
      sdk::Transition(display_marker.list.Get(), buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
      display_marker.list->CopyTextureRegion(&destination, 0, 0, 0, &source, &pixel);
      sdk::Transition(display_marker.list.Get(), buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
      if (const auto result = display_marker.Submit(display_queue.Get()); FAILED(result)) return result;
    }
    physical_outputs[index] = output;
    ++presented;
    if (old_callback) {
      ++old_physical_attempts;
    }
    return S_OK;
  }

  HRESULT AdmitTagged(Output output, UINT interval, UINT flags) const {
    RECT tag{.left = static_cast<LONG>(output), .top = 0, .right = static_cast<LONG>(Output::UNEXPECTED), .bottom = 1};
    const DXGI_PRESENT_PARAMETERS parameters{.DirtyRectsCount = 1, .pDirtyRects = &tag};
    return sdk_chain->Present1(interval, flags, &parameters);
  }

  HRESULT AllocateBackbuffers() {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC texture{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = physical_desc.Width, .Height = physical_desc.Height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = physical_desc.Format, .SampleDesc = physical_desc.SampleDesc, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    for (auto& buffer : backbuffers) {
      const auto result = graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
          D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&buffer));
      if (FAILED(result)) return result;
    }
    return S_OK;
  }

  HRESULT InitializeFixture(const DXGI_SWAP_CHAIN_DESC1& description) {
    physical_desc = description;
    backbuffers.resize(description.BufferCount);
    runtime->fg_version = {1, 3, 1, 0};
    max_supported_interpolations = 3;
    ComPtr<IDXGIAdapter> warp;
    const D3D12_COMMAND_QUEUE_DESC queue_description{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    HRESULT result = S_OK;
    if (FAILED(result = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))
        || FAILED(result = factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
        || FAILED(result = D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&graphics_device)))
        || FAILED(result = graphics_device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&application_queue)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&block_old)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&old_progress)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&application_progress)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&display_progress)))
        || FAILED(result = AllocateBackbuffers())) return result;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC guide{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = description.Width / 2, .Height = description.Height / 2, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = DXGI_FORMAT_R16G16_FLOAT, .SampleDesc = description.SampleDesc};
    if (FAILED(result = graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &guide,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&motion_texture)))) return result;
    guide.Format = DXGI_FORMAT_R32_FLOAT;
    if (FAILED(result = graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &guide,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&depth_texture)))) return result;
    if (simulate_interpolation) {
      const D3D12_HEAP_PROPERTIES readback_heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC markers{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
          .Width = MARKER_STRIDE * physical_outputs.size(), .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
          .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
      if (FAILED(result = graphics_device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &markers,
              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_markers)))
          || FAILED(result = graphics_device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&marker_rtv)))) return result;
    }
    proxy.Set(3, +[](Com* object, REFGUID key, UINT size, const void* data) -> HRESULT {
      auto& fixture = Get(object);
      if (key == backend::XEFG_SELECT_BASE_DXGI && size == sizeof(fixture.route) && data != nullptr) {
        std::memcpy(&fixture.route, data, size);
      }
      return S_OK;
    });
    proxy.Set(5, +[](Com* object, REFGUID key, UINT* size, void* data) -> HRESULT {
      auto& fixture = Get(object);
      if (key != backend::XEFG_SELECT_BASE_DXGI || fixture.route.select_base == nullptr) return DXGI_ERROR_NOT_FOUND;
      if (size == nullptr || data == nullptr || *size < sizeof(fixture.route)) return E_INVALIDARG;
      *size = sizeof(fixture.route);
      std::memcpy(data, &fixture.route, *size);
      return S_OK;
    });
    proxy.Set(8, +[](Com* object, UINT, UINT flags) -> HRESULT {
      return Get(object).RecordPhysical(flags, Output::BASE);
    });
    proxy.Set(9, +[](Com* object, UINT index, REFIID iid, void** out) -> HRESULT {
      auto& buffers = Get(object).backbuffers;
      if (index >= buffers.size()) return DXGI_ERROR_INVALID_CALL;
      return buffers[index]->QueryInterface(iid, out);
    });
    proxy.Set(11, +[](Com*, BOOL* fullscreen, IDXGIOutput**) -> HRESULT {
      *fullscreen = FALSE;
      return S_OK;
    });
    proxy.Set(13, +[](Com* object, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) -> HRESULT {
      auto& fixture = Get(object);
      if (count != 0 && count != fixture.backbuffers.size()) return DXGI_ERROR_INVALID_CALL;
      fixture.physical_desc.Width = width;
      fixture.physical_desc.Height = height;
      if (format != DXGI_FORMAT_UNKNOWN) fixture.physical_desc.Format = format;
      fixture.physical_desc.Flags = flags;
      return fixture.AllocateBackbuffers();
    });
    proxy.Set(18, +[](Com* object, DXGI_SWAP_CHAIN_DESC1* desc) -> HRESULT {
      *desc = Get(object).physical_desc;
      return S_OK;
    });
    proxy.Set(22, +[](Com* object, UINT, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) -> HRESULT {
      Output output = Output::UNEXPECTED;
      if (parameters != nullptr && parameters->DirtyRectsCount == 1) {
        const auto tag = parameters->pDirtyRects->left;
        if (tag > static_cast<LONG>(Output::BASE) && tag < static_cast<LONG>(Output::UNEXPECTED)) {
          output = static_cast<Output>(tag);
        }
      }
      return Get(object).RecordPhysical(flags, output);
    });
    proxy.Set(36, +[](Com* object) -> UINT {
      const auto& fixture = Get(object);
      return fixture.presented.load() % static_cast<UINT>(fixture.backbuffers.size());
    });
    // Model the Intel proxy separately from the staging chain. One accepted
    // application call can admit I now and report B before admitting it later.
    for (const size_t slot : {3, 4, 5, 18, 37, 38}) {
      sdk_proxy.entries[slot] = proxy.entries[slot];
    }
    sdk_proxy.Set(8, +[](Com* object, UINT interval, UINT flags) -> HRESULT {
      auto& fixture = Get(object);
      if ((flags & DXGI_PRESENT_TEST) != 0 || !fixture.enabled || fixture.wants_reset) {
        return fixture.sdk_chain->Present(interval, flags);
      }
      const bool old_context = fixture.initializations == 1;
      if (old_context && fixture.old_callbacks == OldCallbacks::SYNCHRONOUS_FOUR) {
        for (const auto output : {Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION,
                                  Output::OLD_INTERPOLATION, Output::OLD_SDK_BASE}) {
          ComPtr<ID3D12Resource> target;
          if (const auto result = fixture.sdk_chain->GetBuffer(fixture.sdk_chain->GetCurrentBackBufferIndex(),
                                                               IID_PPV_ARGS(&target));
              FAILED(result)) return result;
          if (const auto result = fixture.sdk_base_copy.Begin(fixture.graphics_device.Get()); FAILED(result)) return result;
          const auto marker = (output == Output::OLD_SDK_BASE ? fixture.app_sources : INTERPOLATION_MARKER);
          fixture.sdk_base_copy.Paint(fixture.graphics_device.Get(), target.Get(),
                                      fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), marker);
          if (const auto result = fixture.sdk_base_copy.Submit(fixture.generation_queue.Get()); FAILED(result)) return result;
          if (const auto result = fixture.AdmitTagged(output, interval, flags); result != S_OK) return result;
          ++fixture.synchronous_callbacks;
        }
        fixture.old_proxy_result = S_OK;
        return S_OK;
      }
      const bool inject_status = (old_context && fixture.injected_status != PresentStatus::NORMAL && !fixture.fault_injected);
      if (inject_status && fixture.old_callbacks == OldCallbacks::BASE) {
        fixture.fault_injected = true;
        fixture.old_proxy_result = fixture.AdmitTagged(Output::OLD_SDK_BASE, interval, flags);
        return fixture.old_proxy_result;
      }
      if (fixture.ReadSdkPixels()) {
        // The prepared B occupies the first slot. Preserve its real marker in
        // the following slot so the mock can emit I then B on distinct slots.
        const auto current = fixture.sdk_chain->GetCurrentBackBufferIndex();
        const auto next = (current + 1) % static_cast<UINT>(fixture.backbuffers.size());
        ComPtr<ID3D12Resource> base, following;
        if (const auto result = fixture.sdk_chain->GetBuffer(current, IID_PPV_ARGS(&base)); FAILED(result)) return result;
        if (const auto result = fixture.sdk_chain->GetBuffer(next, IID_PPV_ARGS(&following)); FAILED(result)) return result;
        if (const auto result = fixture.sdk_base_copy.Begin(fixture.graphics_device.Get()); FAILED(result)) return result;
        auto* list = fixture.sdk_base_copy.list.Get();
        sdk::Transition(list, base.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        sdk::Transition(list, following.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(following.Get(), base.Get());
        sdk::Transition(list, following.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        sdk::Transition(list, base.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        fixture.sdk_base_copy.Paint(fixture.graphics_device.Get(), base.Get(),
                                    fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), INTERPOLATION_MARKER);
        if (const auto result = fixture.sdk_base_copy.Submit(fixture.generation_queue.Get()); FAILED(result)) return result;
      }
      if (old_context && !fixture.ReadSdkPixels()) {
        const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 1);
        if (FAILED(result)) return result;
        fixture.old_wait_enqueued.store(true);
      }
      fixture.interpolation_admission = fixture.AdmitTagged(
          old_context ? Output::OLD_INTERPOLATION : Output::NEW_INTERPOLATION, interval, flags);
      if (fixture.interpolation_admission != S_OK) return fixture.interpolation_admission;
      if (old_context) {
        fixture.delayed_sdk_base = true;
        if (inject_status) {
          fixture.fault_injected = true;
          fixture.old_proxy_result = S_OK;
        }
        return S_OK;
      }
      return fixture.AdmitTagged(Output::NEW_SDK_BASE, interval, flags);
    });
    sdk_proxy.Set(9, +[](Com* object, UINT index, REFIID iid, void** out) -> HRESULT {
      return Get(object).sdk_chain->GetBuffer(index, iid, out);
    });
    sdk_proxy.Set(36, +[](Com* object) -> UINT { return Get(object).sdk_chain->GetCurrentBackBufferIndex(); });
    runtime->xefgSwapChainD3D12CreateContext = +[](ID3D12Device*, xefg_swapchain_handle_t* out) {
      *out = reinterpret_cast<xefg_swapchain_handle_t>(static_cast<Mock*>(active));
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xellD3D12CreateContext = +[](ID3D12Device*, xell_context_handle_t* out) {
      *out = reinterpret_cast<xell_context_handle_t>(static_cast<Mock*>(active));
      return XELL_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
        +[](xefg_swapchain_handle_t, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* input_queue,
            IDXGIFactory2* factory, const xefg_swapchain_d3d12_init_params_t* init) {
          auto& fixture = *active;
          fixture.generation_queue = input_queue;
          fixture.initialization = *init;
          ++fixture.initializations;
          ComPtr<IDXGISwapChain1> chain;
          if (FAILED(factory->CreateSwapChainForHwnd(input_queue, hwnd, desc, fullscreen, nullptr, &chain))
              || FAILED(chain.As(&fixture.sdk_chain))) return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
          return XEFG_SWAPCHAIN_RESULT_SUCCESS;
        };
    runtime->xefgSwapChainD3D12GetSwapChainPtr = +[](xefg_swapchain_handle_t, REFIID iid, void** out) {
      const auto result = (active->simulate_interpolation ? active->sdk_proxy.Give(out)
                                                         : active->sdk_chain->QueryInterface(iid, out));
      return SUCCEEDED(result)
          ? XEFG_SWAPCHAIN_RESULT_SUCCESS : XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    };
    runtime->xefgSwapChainGetLastPresentStatus = +[](xefg_swapchain_handle_t, xefg_swapchain_present_status_t* out) {
      auto& fixture = *active;
      if (fixture.fault_injected && !fixture.observed_enabled_status) {
        fixture.observed_enabled_status = fixture.enabled;
        if (fixture.delayed_sdk_base) {
          std::jthread callback([&] { fixture.async_base_result = fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, 0); });
        }
        fixture.producer_ready_before_status = SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
            && Await([&] { return fixture.old_progress->GetCompletedValue() == 1; });
        // Give the worker a chance to call the mock receiver while the SDK
        // status is unresolved. A worker gated on status may stay idle here.
        Await([&] { return fixture.old_physical_attempts.load() != 0; }, std::chrono::milliseconds(150));
        fixture.attempts_before_status = fixture.old_physical_attempts.load();
        if (fixture.injected_status == PresentStatus::MISSING) {
          return XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS;
        }
        fixture.status = {.framesPresented = 0, .frameGenResult = XEFG_SWAPCHAIN_RESULT_SUCCESS,
                          .isFrameGenEnabled = fixture.enabled};
        *out = fixture.status;
        return XEFG_SWAPCHAIN_RESULT_SUCCESS;
      }
      if (!fixture.simulate_interpolation && fixture.inject_old_wait.exchange(false)) {
        const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 1);
        fixture.old_wait_enqueued.store(SUCCEEDED(result));
        if (FAILED(result)) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
      }
      const bool interpolate = fixture.simulate_interpolation && fixture.enabled && !fixture.wants_reset;
      const auto frames = (fixture.initializations == 1 && fixture.synchronous_callbacks != 0
                               ? fixture.synchronous_callbacks : (interpolate ? 2u : 1u));
      fixture.status = {.framesPresented = frames,
                        .frameGenResult = XEFG_SWAPCHAIN_RESULT_SUCCESS, .isFrameGenEnabled = fixture.enabled};
      *out = fixture.status;
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainDestroy = +[](xefg_swapchain_handle_t) {
      active->proxy_lifetime.Reset();
      active->sdk_chain.Reset();
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    return S_OK;
  }

  static HRESULT CreatePhysical(IDXGIFactory2*, IUnknown* queue, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                               const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1** out) noexcept {
    auto& fixture = *active;
    ++fixture.creations;
    if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&fixture.display_queue)))) return E_INVALIDARG;
    return fixture.proxy.Give(reinterpret_cast<void**>(out));
  }
  static bool Select(void* context) noexcept {
    return adapter::SelectBase(context, {.interpolations = active->requested.load()});
  }
  static backend::WindowResult Create(const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** chain) noexcept {
    const adapter::Options options{.maximum_interpolations = 1,
        .resolve = +[](const backend::WindowFrameDx12*, IDXGISwapChain4*, adapter::FrameInputs* inputs, void*) noexcept {
          inputs->camera.available = true;
          inputs->motion.state = D3D12_RESOURCE_STATE_COMMON;
          inputs->depth.state = D3D12_RESOURCE_STATE_COMMON;
        }, .create_paced_output = &CreatePhysical, .select_base = &Select};
    const auto result = adapter::Create(info, options, owner, chain, nullptr, nullptr, active->runtime);
    active->owner = *owner;
    return result;
  }
};

inline int RunCase(bool simulate_interpolation, PresentStatus present_status = PresentStatus::NORMAL,
                   OldCallbacks old_callbacks = OldCallbacks::BASE, bool backpressure_old_base = false,
                   PendingInterpolation pending = PendingInterpolation::PRODUCER_FENCE) {
  unsigned failures = 0;
  const auto check = [&](bool passed, const char* name) {
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    std::fflush(stdout);
    if (!passed) ++failures;
    return passed;
  };
  Fixture fixture;
  fixture.simulate_interpolation = simulate_interpolation;
  fixture.injected_status = present_status;
  fixture.old_callbacks = old_callbacks;
  fixture.backpressure_old_base = backpressure_old_base;
  fixture.backpressure_old_interpolation = (pending == PendingInterpolation::PHYSICAL_BACKPRESSURE);
  Fixture::active = &fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{.Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
      .BufferCount = (fixture.backpressure_old_interpolation ? 2u : 3u),
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  if (!check(SUCCEEDED(fixture.InitializeFixture(description)), "WARP queues and physical receiver initialize")) return 1;
  constexpr backend::WindowFunctionsDx12 functions{.create = &Fixture::Create,
      .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
        return adapter::Prepare(owner, frame, receipt);
      }, .disable = &adapter::Disable, .observe_present = &adapter::ObservePresent,
      .begin_resize = &adapter::BeginResize, .end_resize = &adapter::EndResize, .query = &adapter::Query,
      .destroy = &adapter::Destroy, .present = &adapter::Present};
  const dxgi::CreateFrontendDx12 info{
      .window = {.queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(),
                 .window = reinterpret_cast<HWND>(&fixture), .description = &description},
      .functions = functions,
      .callbacks = {.prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void*) noexcept {
        auto& state = *Fixture::active;
        frame->source_epoch = source->buffer_generation;
        frame->source_sequence = ++state.app_sources;
        frame->color_version = source->application_attempt;
        frame->motion = state.motion_texture.Get();
        frame->depth = state.depth_texture.Get();
        frame->enabled = true;
        frame->nr_edited = true;
        return SUCCEEDED(state.application_queue->Signal(state.application_progress.Get(), state.app_sources));
      }, .submitted = +[](const dxgi::Dx12SourceFrame*, const backend::WindowReceiptDx12* receipt, HRESULT result, void*) noexcept {
        auto& state = *Fixture::active;
        ++state.app_submissions;
        if (result == S_OK && receipt->source_sequence == state.app_sources) {
          ++state.accepted_app_submissions;
        }
        state.warmed_from_base = (result == S_OK && receipt->reset_to_scratch && !receipt->generation_scheduled);
        state.scheduled_interpolation = (result == S_OK && receipt->generation_scheduled);
      }}};
  ComPtr<IDXGISwapChain4> frontend;
  auto* create = new dxgi::FrontendDx12(info);
  frontend.Attach(create);
  // Release the injected queue gate even on a failing assertion.
  const auto release_gate = [&](int*) {
    fixture.teardown.store(true);
    fixture.block_old->Signal(1);
  };
  int gate_key = 0;
  std::unique_ptr<int, decltype(release_gate)> gate_scope(&gate_key, release_gate);
  const auto present = [&]() -> HRESULT {
    if (simulate_interpolation) {
      // A pixel survives the actual copies from the front end into the host
      // snapshot and back to the physical buffer, identifying the recovered B.
      ComPtr<ID3D12Resource> color;
      if (const auto result = frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color));
          FAILED(result)) return result;
      if (const auto result = fixture.app_marker.Begin(fixture.graphics_device.Get()); FAILED(result)) return result;
      fixture.app_marker.Paint(fixture.graphics_device.Get(), color.Get(),
                               fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), fixture.app_sources + 1);
      if (const auto result = fixture.app_marker.Submit(fixture.application_queue.Get()); FAILED(result)) return result;
    }
    return frontend->Present(0, 0);
  };
  if (!check(create->initialized && fixture.creations == 1
            && fixture.generation_queue.Get() != fixture.application_queue.Get(), "production staged frontend owns separate queues")) return 1;
  auto* owner = static_cast<adapter::Owner*>(fixture.owner);
  if (simulate_interpolation) {
    const auto drain_display = [&](uint64_t value) {
      return SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), value))
          && Await([&] { return fixture.display_progress->GetCompletedValue() == value; });
    };
    const bool confirmation_capacity = (old_callbacks == OldCallbacks::SYNCHRONOUS_FOUR);
    if (present_status != PresentStatus::NORMAL || confirmation_capacity) {
      if (confirmation_capacity) {
        std::printf("confirmation capacity: %u slots, entering one SDK Present with synchronous I -> I -> I -> B\n",
                    description.BufferCount);
      } else {
        std::printf("unresolved status: %s, old callbacks=%s, old B receiver=%s\n",
                    present_status == PresentStatus::MISSING ? "missing" : "zero",
                    old_callbacks == OldCallbacks::BASE ? "B" : "I -> async B",
                    backpressure_old_base ? "backpressure" : "accept");
      }
      if (!check(present() == S_OK && fixture.warmed_from_base
                && Await([&] { return fixture.presented.load() == 1; }) && drain_display(1),
            "host B recovery: old context warms with B1")) return 1;
      if (!confirmation_capacity) {
        owner->next_present_id = std::numeric_limits<uint32_t>::max();
      }
      const auto enter = std::chrono::steady_clock::now();
      const auto fault = present();
      if (confirmation_capacity) {
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - enter).count();
        std::printf("confirmation capacity receipt: proxy=0x%08lx app=0x%08lx callbacks=%u status_count=%u elapsed_ms=%lld\n",
                    static_cast<unsigned long>(fixture.old_proxy_result), static_cast<unsigned long>(fault),
                    fixture.synchronous_callbacks, fixture.status.framesPresented, static_cast<long long>(elapsed_ms));
        if (!check(fault == S_OK && fixture.old_proxy_result == S_OK && fixture.synchronous_callbacks == 4
                  && fixture.status.framesPresented == 4 && fixture.status.isFrameGenEnabled != 0 && elapsed_ms < 4000,
              "confirmation capacity: all four synchronous callbacks return and production Present completes within 4s")) {
          return 1;
        }
      } else {
        std::printf("unresolved status receipt: proxy=0x%08lx app=0x%08lx async_B=0x%08lx old_fence=%llu"
                    " attempts_before_status=%u physical_at_return=%u\n",
                    static_cast<unsigned long>(fixture.old_proxy_result), static_cast<unsigned long>(fault),
                    static_cast<unsigned long>(fixture.async_base_result),
                    static_cast<unsigned long long>(fixture.old_progress->GetCompletedValue()),
                    fixture.attempts_before_status, fixture.presented.load());
        if (!check(fault == S_OK && fixture.old_proxy_result == S_OK && fixture.observed_enabled_status
                  && fixture.producer_ready_before_status
                  && (old_callbacks == OldCallbacks::BASE
                      || (fixture.interpolation_admission == S_OK && fixture.async_base_result == S_OK)),
              "unresolved status: proxy S_OK, enabled FG and real staged callbacks precede the bad status")) return 1;
      }

      // Leave the application idle after S_OK so a subsequent application
      // source cannot accidentally make the lost B appear to be recovered.
      const bool delivered_b2 = Await([&] { return fixture.presented.load() >= 2; }, std::chrono::milliseconds(500));
      check(delivered_b2 && fixture.presented.load() == 2 && fixture.app_sources == 2 && drain_display(2),
            "host B recovery: B2 reaches the original receiver before any next application source");
      bool replacement_warmed = false;
      bool following_sources_accepted = true;
      for (UINT source = 3; source <= 8 && !replacement_warmed; ++source) {
        if (present() != S_OK) {
          following_sources_accepted = false;
          break;
        }
        replacement_warmed = (fixture.initializations == 2 && fixture.warmed_from_base);
        // Drain a fence behind the accepted application work. If a B was
        // lost, keep waiting for subsequent work and report the pixel gap.
        const auto minimum_outputs = (delivered_b2 ? source : source - 1);
        if (!Await([&] { return fixture.presented.load() >= minimum_outputs; }) || !drain_display(source)) {
          following_sources_accepted = false;
          break;
        }
      }
      const UINT warmup_source = fixture.app_sources;
      check(following_sources_accepted && replacement_warmed && fixture.initializations == 2 && fixture.creations == 1,
            "host B recovery: the replacement warms and accepts a new source on the same receiver");
      if (replacement_warmed) {
        const auto group = present();
        const bool new_base_reached_receiver = Await([&] {
          std::lock_guard lock(fixture.output_mutex);
          const auto count = fixture.presented.load();
          return count != 0 && fixture.physical_outputs[count - 1] == Output::NEW_SDK_BASE;
        });
        check(group == S_OK && fixture.scheduled_interpolation && fixture.interpolation_admission == S_OK
                  && new_base_reached_receiver && drain_display(10),
              "host B recovery: the new generation registers another source and emits I then B");
      }
      {
        std::lock_guard lock(fixture.output_mutex);
        void* mapped = nullptr;
        const UINT count = fixture.presented.load();
        const D3D12_RANGE read_range{0, count * Fixture::MARKER_STRIDE};
        if (!check(SUCCEEDED(fixture.readback_markers->Map(0, &read_range, &mapped)),
              "host B recovery: physical backbuffer markers are readable")) return 1;
        const auto* markers = static_cast<const uint8_t*>(mapped);
        UINT next_base = 1;
        UINT new_interpolations = 0;
        bool ordered = true;
        std::printf("host B recovery physical (output:pixel):");
        for (UINT index = 0; index < count; ++index) {
          const auto output = fixture.physical_outputs[index];
          const auto marker = markers[index * Fixture::MARKER_STRIDE];
          std::printf(" %u:%u", static_cast<unsigned>(output), static_cast<unsigned>(marker));
          if (output == Output::NEW_INTERPOLATION) {
            ++new_interpolations;
            ordered &= next_base == warmup_source + 1 && marker == Fixture::INTERPOLATION_MARKER;
          } else {
            ordered &= (output == Output::BASE || output == Output::OLD_SDK_BASE || output == Output::NEW_SDK_BASE)
                && marker == next_base++;
          }
        }
        std::printf("; accepted_app=%u\n", fixture.accepted_app_submissions);
        const D3D12_RANGE no_writes{0, 0};
        fixture.readback_markers->Unmap(0, &no_writes);
        if (confirmation_capacity) {
          ordered &= fixture.old_physical_attempts.load() == 0 && fixture.physical_outputs[1] == Output::BASE;
        }
        check(ordered && next_base == fixture.app_sources + 1 && new_interpolations == 1
                  && fixture.accepted_app_submissions == fixture.app_sources && fixture.creations == 1,
              "host B recovery: every physical B source appears exactly once in order, with only the new I");
      }
      return failures == 0 ? 0 : 1;
    }
    if (!check(present() == S_OK && fixture.warmed_from_base
              && Await([&] { return fixture.presented.load() == 1; }) && drain_display(1),
          "pending-I case: old context warms with one B")) return 1;
    // Fast-forward the counter and let production accept and advance its final ID.
    owner->next_present_id = std::numeric_limits<uint32_t>::max();
    if (!check(present() == S_OK && owner->next_present_id == 0 && fixture.scheduled_interpolation
              && (fixture.backpressure_old_interpolation || fixture.old_wait_enqueued.load())
              && fixture.interpolation_admission == S_OK && fixture.status.isFrameGenEnabled != 0
              && fixture.status.framesPresented == 2 && fixture.delayed_sdk_base && fixture.presented.load() == 1,
          "pending-I case: final old ID reports I and B before B is admitted and neither has reached DXGI")) return 1;
    if (fixture.backpressure_old_interpolation) {
      const bool retried_old_i = Await([&] {
        std::lock_guard lock(fixture.output_mutex);
        return fixture.blocked_interpolation.attempts >= 2
            && (fixture.blocked_interpolation.flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
      });
      if (!check(retried_old_i && drain_display(2),
            "physical backpressure: confirmed old I retries the same receiver with DO_NOT_WAIT")) return 1;
    }
    if (!check(fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, 0) == S_OK
              // In the physical case the GPU has already produced I and B.
              // Hold only subsequent retirement, leaving DXGI as the I blocker.
              && (!fixture.backpressure_old_interpolation
                  || SUCCEEDED(fixture.generation_queue->Wait(fixture.block_old.Get(), 1)))
              && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
              && drain_display(3) && fixture.presented.load() == 1 && fixture.old_progress->GetCompletedValue() == 0,
          "pending-I case: delayed old SDK B is admitted behind old I; neither is physically accepted")) return 1;
    const auto handoff_result = present();
    std::printf("pending-I handoff: Present=0x%08lx, app_sources=%u, app_accepted=%u, physical=%u, old_fence=%llu\n",
                static_cast<unsigned long>(handoff_result), fixture.app_sources, fixture.accepted_app_submissions,
                fixture.presented.load(), static_cast<unsigned long long>(fixture.old_progress->GetCompletedValue()));
    if (!check(handoff_result == S_OK && owner->handoff->base_active,
          "pending-I case: the next application Present switches to host B")) return 1;

    // Wrap the frontend's independent B slots while the old FG reader is held.
    constexpr UINT last_base = 7;
    for (UINT source = 3; source <= last_base; ++source) {
      if (source > 3 && !check(present() == S_OK, "pending-I case: host B Present succeeds")) return 1;
      const bool advanced = Await([&] { return fixture.presented.load() >= source
                                              && fixture.application_progress->GetCompletedValue() == source; });
      if (!check(advanced && fixture.presented.load() == source && fixture.app_sources == source
                && fixture.app_submissions == source && fixture.accepted_app_submissions == source && fixture.initializations == 1
                && fixture.old_progress->GetCompletedValue() == 0,
            "pending-I case: app callback, app fence and physical B advance with old FG held")) {
        std::printf("pending-I gated B: expected=%u, physical=%u, app_accepted=%u, app_fence=%llu, old_fence=%llu\n",
                    source, fixture.presented.load(), fixture.accepted_app_submissions,
                    static_cast<unsigned long long>(fixture.application_progress->GetCompletedValue()),
                    static_cast<unsigned long long>(fixture.old_progress->GetCompletedValue()));
        return 1;
      }
    }
    if (!check(drain_display(4) && fixture.old_progress->GetCompletedValue() == 0,
          "pending-I case: display queue completes host B copies with old FG held")) return 1;
    if (!check(SUCCEEDED(fixture.block_old->Signal(1)) && Await([&] { return owner->handoff->ready.load(); })
              && fixture.old_progress->GetCompletedValue() == 1 && fixture.presented.load() == last_base,
          "pending-I case: old SDK I and B never reach the receiver after their gate is released")) return 1;
    UINT old_i_attempts_at_retirement = 0;
    {
      std::lock_guard lock(fixture.output_mutex);
      old_i_attempts_at_retirement = fixture.blocked_interpolation.attempts;
    }
    UINT warmup_source = last_base;
    for (UINT step = 0; step < 4 && owner->handoff->base_active; ++step) {
      ++warmup_source;
      if (present() != S_OK || !Await([&] { return fixture.presented.load() == warmup_source; })) break;
    }
    if (!check(!owner->handoff->base_active && fixture.warmed_from_base && fixture.presented.load() == warmup_source
              && fixture.initializations == 2 && fixture.creations == 1,
          "pending-I case: replacement warms with one B on the original receiver")) return 1;
    if (!check(present() == S_OK && fixture.scheduled_interpolation && fixture.interpolation_admission == S_OK
              && Await([&] { return fixture.presented.load() == warmup_source + 2; }) && drain_display(5),
          "pending-I case: next legal source delivers tagged new I before its matching SDK B")) return 1;
    {
      std::lock_guard lock(fixture.output_mutex);
      void* mapped = nullptr;
      const D3D12_RANGE read_range{0, fixture.presented.load() * Fixture::MARKER_STRIDE};
      if (!check(SUCCEEDED(fixture.readback_markers->Map(0, &read_range, &mapped)),
            "pending-I case: physical B marker readback is available")) return 1;
      const auto* markers = static_cast<const uint8_t*>(mapped);
      bool ordered = fixture.presented.load() == warmup_source + 2;
      std::printf("pending-I physical B source markers:");
      for (UINT index = 0; index < warmup_source; ++index) {
        const auto marker = markers[index * Fixture::MARKER_STRIDE];
        std::printf(" %u", static_cast<unsigned>(marker));
        ordered &= fixture.physical_outputs[index] == Output::BASE && marker == index + 1;
      }
      std::printf("; followed by new SDK I -> B\n");
      if (fixture.backpressure_old_interpolation) {
        std::printf("physical backpressure: buffers=%u old_I_busy=%u last_flags=0x%x new_I_pixel=%u new_B_pixel=%u\n",
                    description.BufferCount, fixture.blocked_interpolation.attempts, fixture.blocked_interpolation.flags,
                    static_cast<unsigned>(markers[warmup_source * Fixture::MARKER_STRIDE]),
                    static_cast<unsigned>(markers[(warmup_source + 1) * Fixture::MARKER_STRIDE]));
        ordered &= fixture.blocked_interpolation.attempts == old_i_attempts_at_retirement
            && markers[warmup_source * Fixture::MARKER_STRIDE] == Fixture::INTERPOLATION_MARKER
            && markers[(warmup_source + 1) * Fixture::MARKER_STRIDE] == warmup_source + 1;
      }
      const D3D12_RANGE no_writes{0, 0};
      fixture.readback_markers->Unmap(0, &no_writes);
      check(ordered && fixture.physical_outputs[warmup_source] == Output::NEW_INTERPOLATION
                && fixture.physical_outputs[warmup_source + 1] == Output::NEW_SDK_BASE
                && fixture.accepted_app_submissions == warmup_source + 1 && fixture.creations == 1,
            fixture.backpressure_old_interpolation
                ? "physical backpressure: the original receiver sees each B once and only the new I"
                : "pending-I case: one physical receiver sees each B once, then only new I");
    }
    return failures == 0 ? 0 : 1;
  }
  if (!check(present() == S_OK && fixture.old_wait_enqueued.load()
            && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
            && fixture.tags.size() == 3 && fixture.warmed_from_base,
        "first B and its copied guides seed FG before the old completion point is held")) return 1;
  if (!check(Await([&] { return fixture.presented.load() == 1; })
            && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 1))
            && Await([&] { return fixture.display_progress->GetCompletedValue() == 1; }),
        "the original stage presents its accepted B before handoff")) return 1;
  auto* old_presenter = fixture.sdk_chain.Get();
  fixture.requested = 2;
  if (!check(present() == S_OK && owner->handoff->base_active,
             "the frontend's next Present switches the original chain to host B on the capacity request")) return 1;
  check(old_presenter->Present(0, 0) == DXGI_ERROR_INVALID_CALL, "the old writer cannot admit another output after handoff");
  check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && present() == S_OK && present() == S_OK
            && Await([&] { return fixture.application_progress->GetCompletedValue() == 4 && fixture.presented.load() == 4; })
            && fixture.old_progress->GetCompletedValue() == 0 && fixture.initializations == 1,
        "the app callback and three physical B submissions complete while old FG is blocked");

  gate_scope.reset();
  check(Await([&] { return owner->handoff->ready.load(); })
            && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 2))
            && Await([&] { return fixture.display_progress->GetCompletedValue() == 2; })
            && present() == S_OK && !owner->handoff->base_active && fixture.old_progress->GetCompletedValue() == 1
            && fixture.initializations == 2 && fixture.creations == 1,
        "the frontend reattaches the new FG context on its next source after old retirement");
  check(Await([&] { return fixture.presented.load() == 5; }) && fixture.app_sources == 5
            && fixture.tags.size() == 6 && fixture.warmed_from_base,
        "the new FG generation warms from a new B without replaying application history");
  check(frontend->ResizeBuffers(0, 40, 40, DXGI_FORMAT_UNKNOWN, description.Flags) == S_OK
            && owner->handoff->base_active && present() == S_OK
            && Await([&] { return fixture.presented.load() == 6 && owner->handoff->ready.load(); })
            && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 3))
            && Await([&] { return fixture.display_progress->GetCompletedValue() == 3; })
            && present() == S_OK && !owner->handoff->base_active && fixture.initializations == 3
            && fixture.creations == 1,
        "an actual ResizeBuffers updates the staged target and restores FG on the same physical object");

  const auto drain = [&](uint32_t outputs, uint64_t fence_value) {
    return Await([&] { return fixture.presented.load() == outputs; })
        && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), fence_value))
        && Await([&] { return fixture.display_progress->GetCompletedValue() == fence_value; });
  };
  fixture.requested = 3;
  if (!check(drain(7, 4) && present() == S_OK && drain(8, 5) && !owner->handoff->base_active
                && adapter::QueryDiagnostics(owner).settings.applied_interpolations == 3,
             "the active context reaches 4x before asking for a smaller fixed-capacity mode")) return 1;
  fixture.fixed_interpolation_capacity = true;
  fixture.requested = 2;
  if (!check(present() == S_OK && owner->handoff->base_active && drain(9, 6),
             "an in-range 3x setter refusal leaves the next B on the original physical chain")) return 1;
  if (!check(Await([&] { return owner->handoff->ready.load(); }) && present() == S_OK && drain(10, 7)
                && !owner->handoff->base_active && fixture.initializations == 4 && fixture.creations == 1
                && fixture.warmed_from_base && owner->handoff->setup.runtime == fixture.runtime
                && fixture.initialization.maxInterpolatedFrames == 2
                && adapter::QueryDiagnostics(owner).settings.applied_interpolations == 2,
             "the same loaded runtime and physical chain resume with a fresh B at exact 3x capacity")) return 1;

  fixture.requested = 3;
  if (!check(present() == S_OK && owner->handoff->base_active && drain(11, 8)
                && Await([&] { return owner->handoff->ready.load(); })
                && fixture.initialization.maxInterpolatedFrames == 3,
             "a 4x replacement is ready while the host still owns the physical writer")) return 1;
  fixture.requested = 2;
  if (!check(present() == S_OK && owner->handoff->base_active && drain(12, 9),
             "a superseded 4x replacement cannot take the writer after the request returns to 3x")) return 1;
  check(Await([&] { return owner->handoff->ready.load(); }) && present() == S_OK && drain(13, 10)
            && !owner->handoff->base_active && fixture.creations == 1 && fixture.warmed_from_base
            && adapter::QueryDiagnostics(owner).settings.applied_interpolations == 2,
        "the latest 3x request is rebound to the original physical chain");
  return failures == 0 ? 0 : 1;
}

inline int Run() {
  const int capacity = RunCase(false);
  const int pending_interpolation = RunCase(true);
  const int physical_backpressure =
      RunCase(true, PresentStatus::NORMAL, OldCallbacks::INTERPOLATION_THEN_ASYNC_BASE, false,
              PendingInterpolation::PHYSICAL_BACKPRESSURE);
  const int missing_base = RunCase(true, PresentStatus::MISSING, OldCallbacks::BASE);
  const int zero_base = RunCase(true, PresentStatus::ZERO, OldCallbacks::BASE, true);
  const int missing_pair = RunCase(true, PresentStatus::MISSING, OldCallbacks::INTERPOLATION_THEN_ASYNC_BASE);
  const int zero_pair = RunCase(true, PresentStatus::ZERO, OldCallbacks::INTERPOLATION_THEN_ASYNC_BASE);
  const int confirmation_capacity = RunCase(true, PresentStatus::NORMAL, OldCallbacks::SYNCHRONOUS_FOUR);
  const bool unresolved_status = (missing_base == 0 && zero_base == 0 && missing_pair == 0 && zero_pair == 0);
  if (unresolved_status) {
    std::puts("PASS staged DX12 unresolved status evidence=WARP+MOCK");
  }
  if (physical_backpressure == 0) {
    std::puts("PASS staged DX12 physical backpressure evidence=WARP+MOCK");
  }
  if (confirmation_capacity == 0) {
    std::puts("PASS staged DX12 confirmation capacity evidence=WARP+MOCK");
  }
  return (capacity == 0 && pending_interpolation == 0 && physical_backpressure == 0
          && unresolved_status && confirmation_capacity == 0 ? 0 : 1);
}
}  // namespace standalone_xefg_handoff_cases
