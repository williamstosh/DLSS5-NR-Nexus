/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <type_traits>

#include "../temporal/dx11_frontend.hpp"
#include "d3d12_test_gpu.hpp"

namespace standalone_vfg_dx11_cases {
namespace backend = renodx::addons::dlss5::temporal_backend;
using Microsoft::WRL::ComPtr;
using d3d12_test::Check;

inline constexpr auto FORMAT = DXGI_FORMAT_R10G10B10A2_UNORM;
inline constexpr backend::VfgStatusDxgi STATUS{.availability = backend::VfgAvailability::READY,
                                               .multiplier = 3, .generation = 17};

struct Case {
  d3d12_test::Gpu* gpu = nullptr;
  ComPtr<IDXGISwapChain4> physical;
  HRESULT physical_creation = E_PENDING;
  backend::Dx11SourceFrame source;
  backend::WindowFrameDx12 prepared;
  uint64_t submitted_attempt = 0;
  HRESULT submitted_result = E_PENDING;
  ComPtr<ID3D12Fence> input_read, base_read;
  UINT present_sync = 0, present_flags = 0;
  uint32_t creations = 0, source_prepares = 0, owner_prepares = 0, submissions = 0, presents = 0, tests = 0;
};

inline void Run(d3d12_test::Gpu* gpu, bool metadata_prepare = false) {
  const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
      CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"NVIDIA VFG DX11 Bridge fixture", WS_POPUP,
                      0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
      &DestroyWindow);
  Check(window != nullptr && !IsWindowVisible(window.get()), "DX11 VFG original hidden HWND");

  ComPtr<IDXGIAdapter> adapter;
  Check(SUCCEEDED(gpu->factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))), "DX11 VFG WARP adapter");
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  const auto device_result = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                               nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
  if (FAILED(device_result)) {
    std::cerr << "DX11 VFG WARP D3D11CreateDevice HRESULT=0x" << std::hex << device_result << '\n';
  }
  Check(SUCCEEDED(device_result), "DX11 VFG D3D11 device on the D3D12 WARP adapter");
  Case test{.gpu = gpu};
  const backend::WindowFunctionsDx12 functions{
      .create = +[](const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
        auto& state = *static_cast<Case*>(info->observer_context);
        ++state.creations;
        if (info->queue != state.gpu->queue.Get()) return backend::WindowResult::INVALID_INPUT;
        ComPtr<IDXGISwapChain1> physical;
        state.physical_creation = state.gpu->factory->CreateSwapChainForHwnd(
            info->queue, info->window, info->description, info->fullscreen, nullptr, &physical);
        if (FAILED(state.physical_creation) || FAILED(physical.As(&state.physical))
            || FAILED(state.physical->SetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT,
                          sizeof(backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION), &backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION))
            || FAILED(state.physical->SetPrivateData(backend::NVIDIA_VFG_STATUS_DXGI, sizeof(STATUS), &STATUS))) {
          return backend::WindowResult::FAILED;
        }
        state.physical.CopyTo(output);
        *owner = &state;
        return backend::WindowResult::READY;
      },
      .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
        auto& state = *static_cast<Case*>(owner);
        ++state.owner_prepares;
        state.prepared = *frame;
        *receipt = {.result = backend::WindowResult::WARMING, .source_epoch = frame->source_epoch,
                    .source_sequence = frame->source_sequence, .color_version = frame->color_version};
        if (state.input_read != nullptr && FAILED(state.gpu->queue->Signal(state.input_read.Get(), 1))) {
          return receipt->result = backend::WindowResult::FAILED;
        }
        return receipt->result;
      },
      .disable = +[](void*) noexcept {},
      .observe_present = +[](void*, HRESULT) noexcept {},
      .begin_resize = +[](void*) noexcept {},
      .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return backend::WindowResult::READY; },
      .query = +[](void*, backend::WindowStatusDx12* status) noexcept { *status = {}; },
      .destroy = +[](void* owner) noexcept { static_cast<Case*>(owner)->physical.Reset(); },
      .present = +[](void* owner, UINT sync, UINT flags, backend::WindowReceiptDx12* receipt) noexcept -> HRESULT {
        auto& state = *static_cast<Case*>(owner);
        if ((flags & DXGI_PRESENT_TEST) != 0) {
          ++state.tests;
          return (receipt == nullptr ? S_OK : E_INVALIDARG);
        }
        ++state.presents;
        state.present_sync = sync;
        state.present_flags = flags;
        if (receipt == nullptr || receipt->source_sequence != state.prepared.source_sequence) return E_INVALIDARG;
        if (state.base_read != nullptr) {
          const auto result = state.gpu->queue->Signal(state.base_read.Get(), 1);
          if (FAILED(result)) return result;
        }
        return (state.presents == 1 ? DXGI_ERROR_WAS_STILL_DRAWING : S_OK);
      }};
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 8, .Height = 8, .Format = FORMAT, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
      .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE,
      .Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING};
  const backend::CreateFrontendDx11 create{
      .application_device = device.Get(), .application_context = context.Get(), .bridge_device = gpu->device.Get(),
      .window = {.queue = gpu->queue.Get(), .factory = gpu->factory.Get(), .window = window.get(),
                 .description = &description, .library_path = L"", .observer_context = &test},
      .callbacks = {.submitted = +[](const backend::Dx11SourceFrame* source, const backend::WindowReceiptDx12* receipt,
                                    HRESULT result, void* raw) noexcept {
         auto& state = *static_cast<Case*>(raw);
         ++state.submissions;
         state.submitted_attempt = (source->application_attempt == receipt->source_sequence ? receipt->source_sequence : 0);
         state.submitted_result = result;
       }, .context = &test}};
  const backend::PrepareDx11FrameWithReceipt prepare = +[](const backend::Dx11SourceFrame* source,
      backend::WindowFrameDx12* frame, backend::Dx11PrepareReceipt* receipt, void* raw) noexcept {
    auto& state = *static_cast<Case*>(raw);
    ++state.source_prepares;
    state.source = *source;
    frame->enabled = true;
    receipt->pre_effects_not_read = true;
    return true;
  };
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  const auto create_frontend = metadata_prepare ? &NexusTemporalCreateNvidiaVfgMetadataFrontendDx11
                                                : &NexusTemporalCreateNvidiaVfgFrontendDx11;
  const auto created = create_frontend(&create, &functions, prepare, &owner, &frontend);
  if (created != backend::WindowResult::READY) {
    std::cerr << "DX11 VFG WARP frontend result=" << static_cast<unsigned>(created)
              << " physical_factory_calls=" << test.creations
              << " HWND_create_hresult=0x" << std::hex << test.physical_creation << '\n';
  }
  Check(created == backend::WindowResult::READY && owner == frontend.Get(), "DX11 VFG Bridge frontend creation");

  HWND frontend_window = nullptr, physical_window = nullptr;
  uint32_t marker = 0;
  UINT size = sizeof(marker);
  Check(test.creations == 1 && frontend.Get() != test.physical.Get()
            && frontend->GetHwnd(&frontend_window) == S_OK && test.physical->GetHwnd(&physical_window) == S_OK
            && frontend_window == window.get() && physical_window == window.get()
            && frontend->GetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT, &size, &marker) == S_OK
            && size == sizeof(marker) && marker == backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION,
        "DX11 VFG binds one marked physical chain to the original HWND");
  backend::VfgStatusDxgi status;
  size = sizeof(status);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_STATUS_DXGI, &size, &status) == S_OK
            && size == sizeof(status) && status == STATUS,
        "DX11 frontend exposes its physical owner's VFG status");
  ComPtr<ID3D11Texture2D> application;
  ComPtr<ID3D11RenderTargetView> view;
  ComPtr<ID3D12Resource> physical_buffer;
  Check(frontend->GetBuffer(0, IID_PPV_ARGS(&application)) == S_OK
            && device->CreateRenderTargetView(application.Get(), nullptr, &view) == S_OK
            && test.physical->GetBuffer(0, IID_PPV_ARGS(&physical_buffer)) == S_OK,
        "DX11 drawable and separate physical D3D12 buffer");
  Check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && test.tests == 1 && test.source_prepares == 0
            && test.owner_prepares == 0 && test.submissions == 0,
        "DX11 VFG TEST reaches the owner without closing a source");
  constexpr std::array pre_effects{1.f, 0.f, 0.f, 1.f};
  constexpr std::array final_color{0.f, 1.f, 0.f, 1.f};
  constexpr std::array repaint{0.f, 0.f, 1.f, 1.f};
  context->ClearRenderTargetView(view.Get(), pre_effects.data());
  Check(NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get()), "DX11 VFG distinct pre-effects capture");
  context->ClearRenderTargetView(view.Get(), final_color.data());
  constexpr UINT nonblocking_flags = DXGI_PRESENT_ALLOW_TEARING | DXGI_PRESENT_DO_NOT_WAIT;
  Check(frontend->Present(1, nonblocking_flags) == DXGI_ERROR_INVALID_CALL && test.source_prepares == 0
            && test.owner_prepares == 0 && test.presents == 0 && test.submissions == 0,
        "DX11 VFG rejects tearing with synchronized Present without consuming the source");
  Check(frontend->Present(0, nonblocking_flags) == DXGI_ERROR_WAS_STILL_DRAWING
            && test.source_prepares == 1 && test.owner_prepares == 1 && test.presents == 1 && test.submissions == 1
            && test.present_sync == 0 && test.present_flags == nonblocking_flags
            && test.submitted_result == DXGI_ERROR_WAS_STILL_DRAWING,
        "DX11 VFG keeps B pending when physical owner returns busy");
  const auto initial_source = test.source;
  Check(initial_source.application == frontend.Get() && initial_source.application_color == application.Get()
            && initial_source.shared_color != nullptr && initial_source.shared_color != physical_buffer.Get()
            && initial_source.pre_effects_color != nullptr && initial_source.pre_effects_color != initial_source.shared_color
            && initial_source.producer_fence != nullptr && initial_source.pre_effects_fence == initial_source.producer_fence
            && initial_source.pre_effects_value != 0 && initial_source.producer_value > initial_source.pre_effects_value
            && initial_source.buffer_generation != 0 && initial_source.application_attempt == test.submitted_attempt
            && test.prepared.final_color == initial_source.shared_color && test.prepared.complete_base == initial_source.shared_color
            && test.prepared.color_state == D3D12_RESOURCE_STATE_COMMON
            && test.prepared.producer_fence == initial_source.producer_fence && test.prepared.producer_value == initial_source.producer_value,
        "DX11 VFG receives the final shared color and its exact producer point");
  const auto expect_closed_color = [&](uint32_t expected) {
    auto* image = test.prepared.complete_base;
    auto transfer = gpu->CreateTextureTransfer(image);
    // The Bridge has already queued its wait on this same queue.
    gpu->Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->RecordTextureReadback(image, transfer);
    gpu->Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu->Submit();
    const auto completed = test.source.producer_fence->GetCompletedValue();
    const auto pixels = gpu->ReadTexture(transfer);
    std::array<uint32_t, 64> packed{};
    Check(pixels.size() == sizeof(packed), "DX11 VFG R10 readback extent");
    std::memcpy(packed.data(), pixels.data(), pixels.size());
    Check(completed != UINT64_MAX && completed >= test.source.producer_value
              && std::ranges::all_of(packed, [expected](uint32_t pixel) { return pixel == expected; }),
          "DX11 VFG closed B pixels after the real shared producer fence");
  };
  constexpr uint32_t PACKED_GREEN = 0xc00ffc00u, PACKED_BLUE = 0xfff00000u;
  expect_closed_color(PACKED_GREEN);

  backend::ApplicationFrameIdentityDxgi identity;
  size = sizeof(identity);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_RETRY_DXGI, &size, &identity) == S_OK
            && size == sizeof(identity) && identity.buffer_generation == initial_source.buffer_generation
            && identity.application_attempt == initial_source.application_attempt,
        "DX11 VFG publishes the pending attempt identity");
  context->ClearRenderTargetView(view.Get(), repaint.data());
  context->Flush();
  Check(!NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get())
            && frontend->Present(1, 0) == S_OK && test.presents == 2 && test.present_sync == 1 && test.present_flags == 0
            && test.submissions == 2 && test.submitted_result == S_OK
            && test.source_prepares == 1 && test.owner_prepares == 1
            && test.submitted_attempt == initial_source.application_attempt,
        "DX11 VFG retry without tearing keeps the same B when switching to blocking sync");
  expect_closed_color(PACKED_GREEN);
  ComPtr<ID3D11Texture2D> current;
  size = sizeof(identity);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_RETRY_DXGI, &size, &identity) == DXGI_ERROR_NOT_FOUND
            && frontend->GetBuffer(0, IID_PPV_ARGS(&current)) == S_OK && current == application
            && frontend->GetCurrentBackBufferIndex() == 0,
        "DX11 VFG accepted B clears retry while the application buffer stays stable");

  Check(NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr)
            && frontend->Present(0, 0) == S_OK && test.source_prepares == 2 && test.owner_prepares == 2
            && test.source.application_attempt == initial_source.application_attempt + 1
            && test.source.producer_value > initial_source.producer_value
            && test.prepared.enabled && test.prepared.ui == nullptr
            && test.prepared.final_color == test.prepared.complete_base
            && test.prepared.producer_value == test.source.producer_value,
        "DX11 VFG missing GUI layer uses the next exact closed B as its final color");
  expect_closed_color(PACKED_BLUE);

  ComPtr<ID3D11Device5> fence_device;
  ComPtr<ID3D11DeviceContext4> fence_context;
  ComPtr<ID3D11Fence> gate11;
  Check(device.As(&fence_device) == S_OK && context.As(&fence_context) == S_OK
            && fence_device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&gate11)) == S_OK,
        "DX11 VFG creates a shared final-B gate");
  HANDLE fence_handle = nullptr;
  Check(gate11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence_handle) == S_OK,
        "DX11 VFG exports the test gate");
  const std::unique_ptr<void, decltype(&CloseHandle)> shared_handle(fence_handle, CloseHandle);
  ComPtr<ID3D12Fence> gate12;
  Check(gpu->device->OpenSharedHandle(shared_handle.get(), IID_PPV_ARGS(&gate12)) == S_OK
            && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&test.input_read)) == S_OK
            && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&test.base_read)) == S_OK,
        "DX11 VFG opens the final-B gate and observes both queue positions");
  const auto signal_gate = [](ID3D12Fence* fence) { fence->Signal(1); };
  const std::unique_ptr<ID3D12Fence, decltype(signal_gate)> release_gate(gate12.Get(), signal_gate);
  const D3D11_TEXTURE2D_DESC layer_desc{.Width = 8, .Height = 8, .MipLevels = 1, .ArraySize = 1,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
      .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET};
  ComPtr<ID3D11Texture2D> layer;
  Check(device->CreateTexture2D(&layer_desc, nullptr, &layer) == S_OK, "DX11 VFG prepares a separate GUI texture");
  context->ClearRenderTargetView(view.Get(), final_color.data());
  Check(NexusTemporalCaptureHostGuiFrontendDx11(frontend.Get(), application.Get(), layer.Get())
            && fence_context->Wait(gate11.Get(), 1) == S_OK,
        "DX11 VFG captures the complete clean color before the gated B");
  context->ClearRenderTargetView(view.Get(), repaint.data());
  Check(frontend->Present(0, nonblocking_flags) == S_OK && test.prepared.ui != nullptr
            && test.prepared.final_color != test.prepared.complete_base
            && test.prepared.complete_base == test.source.shared_color,
        "DX11 VFG passes separate input layers and the actual closed B");
  const std::unique_ptr<void, decltype(&CloseHandle)> input_ready(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
  const std::unique_ptr<void, decltype(&CloseHandle)> base_ready(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
  Check(input_ready != nullptr && base_ready != nullptr
            && test.input_read->SetEventOnCompletion(1, input_ready.get()) == S_OK
            && test.base_read->SetEventOnCompletion(1, base_ready.get()) == S_OK,
        "DX11 VFG registers both test events");
  if (metadata_prepare) {
    Check(test.prepared.producer_value < test.source.producer_value
              && WaitForSingleObject(input_ready.get(), 1000) == WAIT_OBJECT_0,
          "DX11 VFG early input reaches the owner while final B is outstanding");
  } else {
    Check(test.prepared.producer_value == test.source.producer_value
              && WaitForSingleObject(input_ready.get(), 25) == WAIT_TIMEOUT,
          "DX11 VFG original callback retains the queued closed-B dependency");
  }
  Check(test.source.producer_fence->GetCompletedValue() < test.source.producer_value
            && test.base_read->GetCompletedValue() == 0,
        "DX11 VFG physical B reader still waits for the real producer");
  Check(gate12->Signal(1) == S_OK && WaitForSingleObject(base_ready.get(), 1000) == WAIT_OBJECT_0
            && test.input_read->GetCompletedValue() == 1,
        "DX11 VFG finishes the real B after releasing its gate");
  expect_closed_color(PACKED_BLUE);

  UINT physical_presents = 0;
  Check(test.physical->GetLastPresentCount(&physical_presents) == S_OK && physical_presents == 0,
        "DX11 VFG fixture never flips the physical chain");
}
}  // namespace standalone_vfg_dx11_cases
