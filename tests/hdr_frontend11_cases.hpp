// SPDX-License-Identifier: MIT

#pragma once

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <utility>

#include "../temporal/dx11_frontend.hpp"

namespace hdr_frontend11 {
namespace backend = renodx::addons::dlss5::temporal_backend;
using Microsoft::WRL::ComPtr;

struct Video final : backend::VideoOutputDx12 {
  ULONG references = 1;
  uint32_t recordings = 0;
  ID3D12Resource* filtered = nullptr;
  ULONG AddRef() noexcept override { return ++references; }
  ULONG Release() noexcept override { return --references; }
  backend::VideoExtent Destination(HWND, backend::VideoExtent input, bool) const noexcept override { return input; }
  HRESULT Record(const backend::VideoFrameDx12& frame) noexcept override {
    ++recordings;
    filtered = frame.output;
    backend::CopyVideoColor(frame.commands, frame.input, frame.output);
    return S_OK;
  }
  void Submitted(ID3D12Fence*, uint64_t) noexcept override {}
  void Presented(HRESULT) noexcept override {}
  void RetireBuffers() noexcept override {}
};

// The real DX11/12 bridge and DXGI ring surround two substitutes: a known
// constant in place of HDR inference, and a receiver that can retry Present.
struct Probe final : backend::HdrOutputDx12 {
  ULONG references = 1;
  bool paced = false, managed = false, retry = true, direct = false;
  HRESULT signal_error = S_OK;
  uint32_t recordings = 0, submissions = 0, prepares = 0, presents = 0, retirements = 0;
  backend::HdrTargetDx12 target;
  ComPtr<IDXGISwapChain4> physical;
  ComPtr<ID3D12DescriptorHeap> views;
  ComPtr<ID3D12Resource> readback;
  ComPtr<ID3D12Fence> reader;
  backend::VideoFrameDx12 last;
  backend::Dx11SourceFrame source;
  backend::WindowFrameDx12 delivered;
  ID3D12Fence* producer = nullptr;
  uint64_t value = 0;
  DXGI_COLOR_SPACE_TYPE resumed = DXGI_COLOR_SPACE_CUSTOM;
  bool unsupported = false;
  bool split = false;
  uint32_t separated = 0;
  backend::HdrHostGuiFrameDx12 layer_frame;

  ULONG AddRef() noexcept override { return ++references; }
  ULONG Release() noexcept override { return --references; }
  backend::HdrTargetDx12 Target() const noexcept override { return target; }
  void RetireBuffers() noexcept override { ++retirements; }
  void Submitted(ID3D12Fence* fence, uint64_t signal) noexcept override {
    ++submissions;
    producer = fence;
    value = signal;
  }
  void Presented(HRESULT) noexcept override { ++presents; }
  HRESULT Record(const backend::VideoFrameDx12& frame, backend::HdrEdit* edit) noexcept override {
    last = frame;
    if (++recordings == 1 && !split) return E_ABORT;
    if (!frame.input || !frame.output || frame.output->GetDesc().Format != target.format) return E_INVALIDARG;
    ComPtr<ID3D12Device> device;
    if (FAILED(frame.queue->GetDevice(IID_PPV_ARGS(&device)))) return E_FAIL;
    const auto rtv = views->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(frame.output, nullptr, rtv);
    const auto copy = [&](ID3D12Resource* resource, UINT64 offset) {
      const auto format = resource->GetDesc().Format;
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {resource, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE}};
      frame.commands->ResourceBarrier(1, &barrier);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = resource, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
          .SubresourceIndex = 0};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = {.Offset = offset, .Footprint = {format, 1, 1, 1, 256}}};
      const D3D12_BOX pixel{0, 0, 0, 1, 1, 1};
      frame.commands->CopyTextureRegion(&to, 0, 0, 0, &from, &pixel);
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
      frame.commands->ResourceBarrier(1, &barrier);
    };
    copy(frame.input, 0);
    D3D12_RESOURCE_BARRIER draw{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {frame.output, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET}};
    frame.commands->ResourceBarrier(1, &draw);
    constexpr float green[]{0.f, 1.f, 0.f, 1.f};
    frame.commands->ClearRenderTargetView(rtv, green, 0, nullptr);
    std::swap(draw.Transition.StateBefore, draw.Transition.StateAfter);
    frame.commands->ResourceBarrier(1, &draw);
    copy(frame.output, 512);
    *edit = {.peak_nits = 740.f, .reset = recordings == 2};
    return S_OK;
  }
};

inline void Run(backend::CreateFrontendDx11 create, backend::WindowFunctionsDx12 functions, const auto& require) {
  functions.create = +[](const backend::CreateWindowDx12* window, void** owner, IDXGISwapChain4** output) noexcept {
    auto& test = *static_cast<Probe*>(window->observer_context);
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGISwapChain1> swapchain;
    if (window->description->Format != test.target.format || window->color_space != test.target.color_space
        || FAILED(window->factory->QueryInterface(IID_PPV_ARGS(&factory)))
        || FAILED(factory->CreateSwapChainForHwnd(window->queue, window->window, window->description, nullptr, nullptr, &swapchain))
        || FAILED(swapchain.As(&test.physical))) return backend::WindowResult::FAILED;
    UINT support = 0;
    if (FAILED(test.physical->CheckColorSpaceSupport(test.target.color_space, &support))) return backend::WindowResult::FAILED;
    test.unsupported = !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
    if (test.managed) {
      const backend::XeFGHandoffDx12 handoff{.select_base = +[](void*) noexcept { return false; }};
      const backend::standalone_xefg_output::OutputChangeRouteDx12 route{
          .set_color_space = +[](void* context, DXGI_COLOR_SPACE_TYPE value) noexcept -> HRESULT {
            auto& test = *static_cast<Probe*>(context);
            if (value != test.target.color_space) return E_UNEXPECTED;
            if (FAILED(test.signal_error)) return test.signal_error;
            return test.physical->SetColorSpace1(value);
          }};
      if (FAILED(test.physical->SetPrivateData(backend::XEFG_SELECT_BASE_DXGI, sizeof(handoff), &handoff))
          || FAILED(test.physical->SetPrivateData(backend::standalone_xefg_output::OUTPUT_CHANGE_ROUTE_DXGI,
                                                  sizeof(route), &route))) return backend::WindowResult::FAILED;
    }
    if (test.split && FAILED(test.physical->SetPrivateData(backend::HOST_GUI_SEPARATE_FP16_DXGI,
            sizeof(backend::HOST_GUI_SEPARATE_FP16_DXGI_VERSION), &backend::HOST_GUI_SEPARATE_FP16_DXGI_VERSION))) {
      return backend::WindowResult::FAILED;
    }
    if (test.paced && FAILED(test.physical->SetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT,
            sizeof(backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION), &backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION))) {
      return backend::WindowResult::FAILED;
    }
    *owner = &test;
    test.physical.CopyTo(output);
    return backend::WindowResult::READY;
  };
  functions.prepare = +[](void* context, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
    auto& test = *static_cast<Probe*>(context);
    ++test.prepares;
    test.delivered = *frame;
    if (test.reader) {
      receipt->first_read_fence = test.reader.Get();
      receipt->first_read_value = 1;
    }
    receipt->result = backend::WindowResult::READY;
    return receipt->result;
  };
  functions.present = +[](void* context, UINT sync, UINT flags, backend::WindowReceiptDx12*) noexcept -> HRESULT {
    auto& test = *static_cast<Probe*>(context);
    if (test.direct) return test.physical->Present(sync, flags);
    if ((flags & DXGI_PRESENT_TEST) != 0) return S_OK;
    return (std::exchange(test.retry, false) ? DXGI_ERROR_WAS_STILL_DRAWING : S_OK);
  };
  functions.disable = +[](void*) noexcept {};
  functions.destroy = +[](void* context) noexcept { static_cast<Probe*>(context)->physical.Reset(); };
  functions.end_resize = +[](void* context, DXGI_COLOR_SPACE_TYPE space) noexcept {
    static_cast<Probe*>(context)->resumed = space;
    return backend::WindowResult::READY;
  };
  create.callbacks.prepare = +[](const backend::Dx11SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
    static_cast<Probe*>(context)->source = *source;
    // A source callback can supply guides, not a second SDR base or GUI.
    frame->enabled = true;
    frame->color_space = source->color_space;
    frame->producer_fence = source->producer_fence;
    frame->final_color = frame->ui = frame->motion = source->shared_color;
    frame->media.interpolation_ui = source->shared_color;
    frame->media.interpolation_ui_known = true;
    return true;
  };
  auto application = *create.window.description;
  create.window.description = &application;
  create.window.color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  create.abi_version = backend::HDR_FRONTEND_ABI_VERSION;
  enum class Owner { DIRECT, VFG, MANAGED, TRANSPORT };
  struct Case {
    Owner owner;
    DXGI_FORMAT format;
    UINT samples;
    bool linear;
    bool split = false;
  };
  constexpr Case cases[]{
      {Owner::DIRECT, DXGI_FORMAT_B8G8R8A8_UNORM, 1, false},
      {Owner::DIRECT, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 1, true},
      {Owner::DIRECT, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 4, false},
      {Owner::DIRECT, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 4, true},
      {Owner::VFG, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true},
      {Owner::MANAGED, DXGI_FORMAT_B8G8R8A8_UNORM, 1, false},
      {Owner::TRANSPORT, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, false},
      {Owner::DIRECT, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true, true}};
  for (const auto [owner_type, format, samples, linear, split] : cases) {
    const bool paced = owner_type == Owner::VFG;
    const bool srgb = format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    if (samples > 1) {
      UINT levels = 0;
      require(SUCCEEDED(create.application_device->CheckMultisampleQualityLevels(format, samples, &levels)), "DX11 MSAA support");
      if (!levels) {
        std::cout << "DX11_HDR_OUTPUT unsupported_source=" << format << " samples=" << samples << '\n';
        continue;
      }
    }
    Probe test;
    Video video;
    test.paced = paced;
    test.managed = owner_type == Owner::MANAGED;
    test.split = split;
    if (linear) {
      test.target = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709};
    }
    application.Format = format;
    application.SampleDesc = {samples, 0};
    application.SwapEffect = srgb ? DXGI_SWAP_EFFECT_DISCARD : DXGI_SWAP_EFFECT_FLIP_DISCARD;
    create.window.observer_context = create.callbacks.context = &test;
    create.hdr = &test;
    create.video = (paced ? &video : nullptr);
    create.abi_version = split ? backend::HDR_HOST_GUI_FRONTEND_ABI_VERSION : backend::HDR_FRONTEND_ABI_VERSION;
    create.transport_only = owner_type == Owner::TRANSPORT;
    if (create.transport_only) {
      create.abi_version = backend::HDR_TRANSPORT_FRONTEND_ABI_VERSION;
    }
    create.record_hdr_host_gui = split ? +[](backend::HdrOutputDx12* output, const backend::HdrHostGuiFrameDx12* layer,
                                           backend::HdrHostGuiResultDx12* result) noexcept -> HRESULT {
      auto& probe = *static_cast<Probe*>(output);
      ++probe.separated;
      probe.layer_frame = *layer;
      if (!layer->clean_input || !layer->source_gui || layer->full.input == layer->clean_input
          || !backend::IsLinearHdrHostGui(layer->linear_gui) || layer->gui_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
          || layer->source_gui->GetDesc().Format != DXGI_FORMAT_R16G16B16A16_FLOAT) return E_INVALIDARG;
      auto clean = layer->full;
      clean.input = layer->clean_input;
      const auto recorded = probe.Record(clean, &result->edit);
      if (FAILED(recorded)) return recorded;
      backend::CopyVideoColor(clean.commands, clean.output, layer->clean_hdr);
      backend::CopyVideoColor(clean.commands, layer->source_gui, layer->linear_gui);
      result->linear_gui_recorded = true;
      return S_OK;
    } : nullptr;
    const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC pixels{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 1024, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    require(SUCCEEDED(create.bridge_device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&test.views)))
            && SUCCEEDED(create.bridge_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &pixels,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&test.readback))), "DX11 HDR fixture resources");
    ComPtr<IDXGISwapChain4> frontend;
    void* owner = nullptr;
    backend::WindowResult result;
    if (test.managed) {
      for (const auto failure : {DXGI_ERROR_UNSUPPORTED, DXGI_ERROR_DEVICE_REMOVED}) {
        test.signal_error = failure;
        result = NexusTemporalCreateConfiguredFrontendDx11(&create, &functions, &owner, &frontend);
        const auto expected = (test.unsupported || failure == DXGI_ERROR_UNSUPPORTED
                                   ? backend::WindowResult::INVALID_INPUT : backend::WindowResult::FAILED);
        require(result == expected && !frontend && !owner && !test.physical, "DX11 HDR distinguishes unsupported signal and device loss");
      }
      test.signal_error = S_OK;
    }
    if (paced) {
      result = NexusTemporalCreateNvidiaVfgFrontendDx11(&create, &functions, nullptr, &owner, &frontend);
    } else {
      result = NexusTemporalCreateConfiguredFrontendDx11(&create, &functions, &owner, &frontend);
    }
    if (test.unsupported) {
      require(!frontend && result == backend::WindowResult::HDR_FORMAT_UNSUPPORTED, "DX11 reports actual unsupported HDR format");
      std::cout << "DX11_HDR_OUTPUT unsupported=" << test.target.format << '\n';
      continue;
    }
    require(result == backend::WindowResult::READY && frontend, "DX11 HDR frontend creation");
    if (create.transport_only) {
      constexpr auto PQ = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      constexpr auto LINEAR = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
      backend::HdrTargetDx12 target;
      UINT bytes = sizeof(target);
      const auto attached = [&] { return frontend->GetPrivateData(backend::HDR_OUTPUT_DXGI, &bytes, &target); };
      DXGI_SWAP_CHAIN_DESC1 logical{}, physical{};
      test.retry = false;
      require(frontend->GetDesc1(&logical) == S_OK && logical.Format == format && attached() == S_OK
              && frontend->Present(0, 0) == E_ABORT && frontend->Present(0, 0) == S_OK
              && test.source.color_space == LINEAR && test.delivered.color_space == PQ && test.recordings == 2,
              "DX11 FP16 starts with linear source and converted ten-bit delivery");
      require(frontend->SetColorSpace1(PQ) == S_OK
              && frontend->ResizeBuffers(0, 96, 64, DXGI_FORMAT_R10G10B10A2_UNORM, 0) == S_OK
              && attached() == DXGI_ERROR_NOT_FOUND && frontend->Present(0, 0) == S_OK
              && test.source.color_space == PQ && test.resumed == PQ && test.recordings == 2,
              "DX11 pre-signalled ten-bit PQ bypasses the transport");
      DXGI_HDR_METADATA_HDR10 metadata{.MaxMasteringLuminance = 740};
      require(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata) == S_OK
              && frontend->ResizeBuffers(0, 96, 64, format, 0) == S_OK && attached() == S_OK
              && frontend->Present(0, 0) == S_OK && test.source.color_space == LINEAR
              && test.resumed == PQ && test.recordings == 3 && test.retirements != 0,
              "DX11 returning to FP16 restores linear-to-PQ delivery");
      require(frontend->ResizeBuffers(0, 96, 64, DXGI_FORMAT_B8G8R8A8_UNORM, 0) == S_OK
              && attached() == DXGI_ERROR_NOT_FOUND && test.physical->GetDesc1(&physical) == S_OK
              && physical.Format == DXGI_FORMAT_R8G8B8A8_UNORM && frontend->Present(0, 0) == S_OK
              && test.source.color_space == create.window.color_space && test.resumed == create.window.color_space
              && test.recordings == 3, "DX11 restores the ordinary BGRA bridge and SDR signal");
      frontend.Reset();
      auto direct = create;
      direct.hdr = nullptr;
      direct.transport_only = false;
      direct.resolve_fsr_hudless = +[](IDXGISwapChain4*, const backend::WindowFrameDx12*, backend::FsrHudlessDx12*) noexcept {
        return false;
      };
      test.target = {format, LINEAR};
      require(test.references == 1 && NexusTemporalCreateConfiguredFrontendDx11(&direct, &functions, &owner, &frontend)
                  == backend::WindowResult::READY && attached() == DXGI_ERROR_NOT_FOUND
              && frontend->Present(0, 0) == S_OK && test.source.color_space == LINEAR && test.recordings == 3,
              "DX11 resolver-only ABI preserves native FP16");
      std::cout << "DX11_HDR_TRANSPORT fp16_pq=1 native_pq=1 restored_sdr=1 native_fp16=1\n";
      continue;
    }
    if (split) {
      ComPtr<ID3D11Texture2D> app, gui;
      ComPtr<ID3D11RenderTargetView> app_view, gui_view;
      require(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&app))), "DX11 actual app source");
      D3D11_TEXTURE2D_DESC layer{}; app->GetDesc(&layer);
      layer.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      layer.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      layer.MiscFlags = 0;
      require(SUCCEEDED(create.application_device->CreateTexture2D(&layer, nullptr, &gui))
              && SUCCEEDED(create.application_device->CreateRenderTargetView(app.Get(), nullptr, &app_view))
              && SUCCEEDED(create.application_device->CreateRenderTargetView(gui.Get(), nullptr, &gui_view)), "DX11 actual GUI inputs");
      constexpr float clean[]{.2f, .3f, .4f, 1.f}, transparent[]{0.f, 0.f, 0.f, 0.f}, full[]{.9f, .1f, .1f, 1.f};
      create.application_context->ClearRenderTargetView(app_view.Get(), clean);
      create.application_context->ClearRenderTargetView(gui_view.Get(), transparent);
      DXGI_COLOR_SPACE_TYPE domain = DXGI_COLOR_SPACE_CUSTOM;
      require(NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), &domain)
              && domain == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
              && NexusTemporalCaptureHostGuiFrontendDx11(frontend.Get(), app.Get(), gui.Get()), "DX11 capture source SDR independent of scRGB output");
      create.application_context->ClearRenderTargetView(app_view.Get(), full);
      const auto first_present = frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
      require(first_present == DXGI_ERROR_WAS_STILL_DRAWING, "DX11 split renderer enters Present retry");
      const auto second_present = frontend->Present(0, 0);
      std::cout << "DX11_HDR_SPLIT present=" << std::hex << static_cast<uint32_t>(second_present) << std::dec
                << " recordings=" << test.recordings << " separated=" << test.separated << " submissions=" << test.submissions << '\n';
      require(second_present == S_OK, "DX11 split renderer retries Present successfully");
      require(test.recordings == 1 && test.separated == 1 && test.submissions == 1,
              "DX11 split renderer submits one actual source across retry");
      require(test.delivered.final_color == test.layer_frame.clean_hdr && test.delivered.ui == test.layer_frame.linear_gui
              && test.delivered.complete_base == test.layer_frame.full.output && test.delivered.complete_base != test.delivered.final_color
              && test.delivered.producer_fence == test.producer && test.delivered.producer_value == test.value
              && test.delivered.color_space == test.target.color_space && test.delivered.premultiplied_ui,
              "DX11 actual split resources share the successful bridge receipt");
      require(frontend->Present(0, 0) == S_OK && test.recordings == 2 && test.separated == 1 && test.delivered.ui == nullptr,
              "DX11 missing new GUI capture uses ordinary B conversion");
      app_view.Reset(); app.Reset(); frontend.Reset();
      require(test.references == 1, "DX11 split owner released");
      continue;
    }
    DXGI_SWAP_CHAIN_DESC1 logical{};
    backend::HdrTargetDx12 target;
    UINT size = sizeof(target);
    UINT support = 0;
    require(frontend->GetDesc1(&logical) == S_OK && logical.Format == application.Format && logical.SampleDesc.Count == samples
            && frontend->GetPrivateData(backend::HDR_OUTPUT_DXGI, &size, &target) == S_OK
            && target.format == test.target.format && target.color_space == test.target.color_space
            && frontend->CheckColorSpaceSupport(DXGI_COLOR_SPACE_CUSTOM, &support) == S_OK && support == 0
            && frontend->SetColorSpace1(DXGI_COLOR_SPACE_CUSTOM) == DXGI_ERROR_UNSUPPORTED
            && frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, 0, nullptr) == E_INVALIDARG,
            "DX11 HDR keeps the application descriptor and validates color requests");
    for (const auto space : {create.window.color_space, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020}) {
      require(frontend->CheckColorSpaceSupport(space, &support) == S_OK && support == DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT,
              "DX11 HDR virtual source declarations");
    }
    require(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && test.recordings == 0
            && frontend->Present(0, 0) == E_ABORT && test.submissions == 0 && test.prepares == 0,
            "DX11 HDR skips TEST and discards failed recording");
    {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> view;
      require(frontend->GetBuffer(0, IID_PPV_ARGS(&texture)) == S_OK
              && SUCCEEDED(create.application_device->CreateRenderTargetView(texture.Get(), nullptr, &view)), "DX11 HDR application draw");
      if (srgb && samples == 1) {
        D3D11_RENDER_TARGET_VIEW_DESC actual{};
        view->GetDesc(&actual);
        require(actual.Format == application.Format, "DX11 native sRGB default RTV stays sRGB");
        actual.Format = (format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
            ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM);
        ComPtr<ID3D11RenderTargetView> linear, encoded;
        require(SUCCEEDED(create.application_device->CreateRenderTargetView(texture.Get(), &actual, &linear)),
                "DX11 native sRGB backbuffer supports ReShade linear RTV");
        actual.Format = format;
        require(SUCCEEDED(create.application_device->CreateRenderTargetView(texture.Get(), &actual, &encoded)),
                "DX11 native sRGB backbuffer supports ReShade sRGB RTV");
      }
      if (paced) {
        backend::ApplicationFrameIdentityDxgi identity;
        backend::VideoHostColorDxgi route;
        UINT bytes = sizeof(identity);
        require(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &bytes, &identity) == S_OK, "DX11 HDR attempt");
        bytes = sizeof(route);
        require(frontend->GetPrivateData(backend::VIDEO_HOST_COLOR_DXGI, &bytes, &route) == S_OK
                && route.run(frontend.Get(), identity, texture.Get()) == S_OK, "DX11 HDR early video pass");
      }
      const float red[]{srgb ? 0.5f : 1.f, 0.f, 0.f, 1.f};
      create.application_context->ClearRenderTargetView(view.Get(), red);
    }
    require(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
            && !NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get())
            && frontend->Present(0, 0) == S_OK && test.recordings == 2
            && test.prepares == 1 && test.submissions == 1 && test.presents == 2
            && (!paced || (video.recordings == 2 && test.last.input == video.filtered)), "DX11 HDR retry reuses the closed base");
    const auto& frame = test.delivered;
    require(frame.enabled && frame.discontinuity && !frame.ui && !frame.media.interpolation_ui && !frame.media.interpolation_ui_known
            && frame.motion == test.source.shared_color
            && frame.final_color == test.last.output && frame.complete_base == frame.final_color
            && frame.color_space == target.color_space && frame.maximum_luminance == 740.f
            && test.source.color_space == create.window.color_space && test.producer && test.value
            && frame.producer_fence == test.producer && frame.producer_value == test.value
            && test.source.producer_fence != test.producer, "DX11 HDR coherent FG color, guides and producer");
    const std::unique_ptr<void, decltype(&CloseHandle)> completed(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
    const auto wait_for_bridge = [&] {
      return completed && SUCCEEDED(test.producer->SetEventOnCompletion(test.value, completed.get()))
          && WaitForSingleObject(completed.get(), 4000) == WAIT_OBJECT_0;
    };
    require(wait_for_bridge(), "DX11 HDR bridge completion");
    uint8_t* bytes = nullptr;
    require(SUCCEEDED(test.readback->Map(0, nullptr, reinterpret_cast<void**>(&bytes))), "DX11 HDR readback");
    uint32_t red = 0;
    uint64_t green = 0;
    std::memcpy(&red, bytes, sizeof(red));
    std::memcpy(&green, bytes + 512, linear ? 8 : 4);
    test.readback->Unmap(0, nullptr);
    const auto input = test.last.input->GetDesc();
    const bool source_matches = srgb ? input.Format == DXGI_FORMAT_R8G8B8A8_UNORM && (red == 0xff0000bbu || red == 0xff0000bcu)
                                     : red == (paced ? 0xff0000ffu : 0xffff0000u);
    require(input.SampleDesc.Count == 1 && source_matches && green == (linear ? 0x3c0000003c000000ull : 0xc00ffc00u),
            "DX11 HDR reads post-FX pixels and writes the target format");
    if (test.managed) {
      require(SUCCEEDED(create.bridge_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&test.reader))),
              "DX11 HDR deferred FG reader fence");
      // Never throw while the receiver's first-read fence is held.
      const bool two = frontend->Present(0, 0) == S_OK && frontend->Present(0, 0) == S_OK && wait_for_bridge();
      const bool blocked = frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING;
      const auto released = test.reader->Signal(1);
      require(two && blocked && SUCCEEDED(released) && test.recordings == 4 && frontend->Present(0, 0) == S_OK,
              "DX11 HDR holds both scene outputs until the receiver finishes reading");
      test.signal_error = E_ABORT;
      require(frontend->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) == E_ABORT
              && frontend->Present(0, 0) == S_OK && test.last.color_space == create.window.color_space,
              "DX11 HDR rejected physical signal preserves the last accepted source");
      test.signal_error = S_OK;
    }
    if (samples == 1) {
      require(frontend->ResizeBuffers(0, 128, 96, DXGI_FORMAT_R10G10B10A2_UNORM, 0) == S_OK
              && frontend->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) == S_OK
              && frontend->Present(0, 0) == S_OK && test.last.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
              && test.last.output->GetDesc().Width == 128 && test.last.output->GetDesc().Format == target.format
              && test.retirements != 0 && test.resumed == target.color_space, "DX11 native PQ remains a source through resize");
      DXGI_HDR_METADATA_HDR10 metadata{.MaxMasteringLuminance = 740, .MaxContentLightLevel = 740};
      require(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata) == S_OK
              && frontend->ResizeBuffers(0, 96, 64, DXGI_FORMAT_R16G16B16A16_FLOAT, 0) == S_OK
              && frontend->Present(0, 0) == S_OK && test.last.color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
              && frontend->ResizeBuffers(0, 96, 64, application.Format, 0) == S_OK
              && frontend->Present(0, 0) == S_OK && test.last.color_space == create.window.color_space
              && test.resumed == target.color_space, "DX11 HDR handles native scRGB and restores SDR input");
    }
    if (!test.managed && !paced) {
      NexusTemporalClearFrontendDx11Callbacks(owner);
      test.direct = true;
      const auto prepared = test.prepares;
      const auto recorded = test.recordings;
      const auto present = frontend->Present(0, 0);
      require(SUCCEEDED(present) && test.prepares == prepared && test.recordings == recorded + 1 && wait_for_bridge(),
              "DX11 independent HDR reaches the hidden window without an FG callback");
      std::cout << "DX11_HDR_DIRECT physical=" << target.format << " present=" << present << '\n';
    }
    frontend.Reset();
    require(test.references == 1 && video.references == 1, "DX11 releases both transforms");
    std::cout << "DX11_HDR_OUTPUT physical=" << target.format << " signal=" << target.color_space
              << " source=" << format << " samples=" << samples << " paced=" << paced << " managed=" << test.managed
              << " readback=1 retry=1 resize=" << (samples == 1) << '\n';
  }
}
}  // namespace hdr_frontend11
