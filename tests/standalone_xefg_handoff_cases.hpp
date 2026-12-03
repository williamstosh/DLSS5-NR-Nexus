/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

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

struct Fixture : cases::Mock {
  static inline Fixture* active = nullptr;
  ComPtr<IDXGIFactory4> factory;
  ComPtr<ID3D12Device> graphics_device;
  ComPtr<ID3D12CommandQueue> application_queue, generation_queue, display_queue;
  ComPtr<IDXGISwapChain4> sdk_chain;
  ComPtr<ID3D12Fence> block_old, old_progress, application_progress, display_progress;
  ComPtr<ID3D12Resource> motion_texture, depth_texture;
  std::array<ComPtr<ID3D12Resource>, 3> backbuffers;
  DXGI_SWAP_CHAIN_DESC1 physical_desc{};
  backend::XeFGHandoffDx12 route;
  std::atomic_bool inject_old_wait{true};
  std::atomic_bool old_wait_enqueued{false};
  std::atomic_uint32_t presented{0}, creations{0}, initializations{0}, requested{1};
  UINT app_sources = 0;
  bool warmed_from_base = false;
  void* owner = nullptr;

  static Fixture& Get(Com* object) { return *static_cast<Fixture*>(object->mock); }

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
      if ((flags & DXGI_PRESENT_TEST) == 0) ++Get(object).presented;
      return S_OK;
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
    proxy.Set(36, +[](Com* object) -> UINT {
      const auto& fixture = Get(object);
      return fixture.presented.load() % static_cast<UINT>(fixture.backbuffers.size());
    });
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
      return SUCCEEDED(active->sdk_chain->QueryInterface(iid, out))
          ? XEFG_SWAPCHAIN_RESULT_SUCCESS : XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    };
    runtime->xefgSwapChainGetLastPresentStatus = +[](xefg_swapchain_handle_t, xefg_swapchain_present_status_t* out) {
      auto& fixture = *active;
      // The old output's producer signal was submitted inside Present. Hold
      // the subsequent FG completion point without delaying that output.
      if (fixture.inject_old_wait.exchange(false)) {
        const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 1);
        fixture.old_wait_enqueued.store(SUCCEEDED(result));
        if (FAILED(result)) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
      }
      *out = {.framesPresented = 1, .frameGenResult = XEFG_SWAPCHAIN_RESULT_SUCCESS, .isFrameGenEnabled = fixture.enabled};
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

template <typename Predicate>
bool Await(Predicate test) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (!test()) {
    if (std::chrono::steady_clock::now() >= end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}
inline int Run() {
  unsigned failures = 0;
  const auto check = [&](bool passed, const char* name) {
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    std::fflush(stdout);
    if (!passed) ++failures;
    return passed;
  };
  Fixture fixture;
  Fixture::active = &fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{.Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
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
        state.application_queue->Signal(state.application_progress.Get(), state.app_sources);
        return true;
      }, .submitted = +[](const dxgi::Dx12SourceFrame*, const backend::WindowReceiptDx12* receipt, HRESULT result, void*) noexcept {
        auto& state = *Fixture::active;
        state.warmed_from_base = (result == S_OK && receipt->reset_to_scratch && !receipt->generation_scheduled);
      }}};
  ComPtr<IDXGISwapChain4> frontend;
  auto* create = new dxgi::FrontendDx12(info);
  frontend.Attach(create);
  // Release the injected queue gate even on a failing assertion.
  const auto release_gate = [&](int*) { fixture.block_old->Signal(1); };
  int gate_key = 0;
  std::unique_ptr<int, decltype(release_gate)> gate_scope(&gate_key, release_gate);
  const auto present = [&] { return frontend->Present(0, 0); };
  if (!check(create->initialized && fixture.creations == 1
            && fixture.generation_queue.Get() != fixture.application_queue.Get(), "production staged frontend owns separate queues")) return 1;
  if (!check(present() == S_OK && fixture.old_wait_enqueued.load()
            && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
            && fixture.tags.size() == 3 && fixture.warmed_from_base,
        "first B and its copied guides seed FG before the old completion point is held")) return 1;
  if (!check(Await([&] { return fixture.presented.load() == 1; })
            && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 1))
            && Await([&] { return fixture.display_progress->GetCompletedValue() == 1; }),
        "the original stage presents its accepted B before handoff")) return 1;
  auto* old_presenter = fixture.sdk_chain.Get();
  auto* owner = static_cast<adapter::Owner*>(fixture.owner);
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
  return failures == 0 ? 0 : 1;
}
}  // namespace standalone_xefg_handoff_cases
