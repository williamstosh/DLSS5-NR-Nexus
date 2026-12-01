/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11sdklayers.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

#include "d3d12_test_gpu.hpp"
#include "../temporal/standalone_depth_dx11.hpp"

namespace {
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;
using renodx::addons::dlss5::temporal_backend::StandaloneDepthDx11;

void Wait(ID3D12Fence* fence, uint64_t value) {
  const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Check(event != nullptr, "fence event");
  const auto registration = fence->SetEventOnCompletion(value, event);
  const auto wait = (SUCCEEDED(registration) ? WaitForSingleObject(event, 5000) : WAIT_FAILED);
  CloseHandle(event);
  Check(wait == WAIT_OBJECT_0 && fence->GetCompletedValue() != UINT64_MAX, "healthy fence completion");
}

struct Fixture {
  d3d12_test::Gpu gpu;
  ComPtr<ID3D11Device> device11;
  ComPtr<ID3D11DeviceContext> context11;
  ComPtr<ID3D11InfoQueue> info11;
  ComPtr<ID3D12InfoQueue> info12;

  Fixture() {
    ComPtr<IDXGIAdapter> warp;
    Check(SUCCEEDED(gpu.factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))), "DX11 WARP adapter");
    Check(SUCCEEDED(D3D11CreateDevice(warp.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_DEBUG,
        nullptr, 0, D3D11_SDK_VERSION, &device11, nullptr, &context11)), "create debug DX11 on WARP adapter");
    Check(SUCCEEDED(device11.As(&info11)) && SUCCEEDED(gpu.device.As(&info12)), "both Debug InfoQueues");
  }

  ComPtr<ID3D11Texture2D> Texture(DXGI_FORMAT format, UINT bind, UINT array_size = 1) {
    const D3D11_TEXTURE2D_DESC desc{.Width = 13, .Height = 9, .MipLevels = 1, .ArraySize = array_size,
        .Format = format, .SampleDesc = {.Count = 1}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = bind};
    ComPtr<ID3D11Texture2D> result;
    Check(SUCCEEDED(device11->CreateTexture2D(&desc, nullptr, &result)), "DX11 texture");
    return result;
  }

  ComPtr<ID3D11DepthStencilView> Dsv(ID3D11Texture2D* texture, DXGI_FORMAT format, float value) {
    const D3D11_DEPTH_STENCIL_VIEW_DESC desc{.Format = format, .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
    ComPtr<ID3D11DepthStencilView> result;
    Check(SUCCEEDED(device11->CreateDepthStencilView(texture, &desc, &result)), "source DSV");
    context11->ClearDepthStencilView(result.Get(), D3D11_CLEAR_DEPTH, value, 0);
    context11->OMSetRenderTargets(0, nullptr, result.Get());
    return result;
  }

  void CheckDebug() {
    const auto check = [](auto* queue, auto message) {
      using Message = decltype(message);
      for (uint64_t i = 0; i < queue->GetNumStoredMessages(); ++i) {
        SIZE_T size = 0;
        Check(SUCCEEDED(queue->GetMessage(i, nullptr, &size)), "debug message size");
        std::vector<std::byte> bytes(size);
        auto* entry = reinterpret_cast<Message*>(bytes.data());
        Check(SUCCEEDED(queue->GetMessage(i, entry, &size)), "debug message");
        if (entry->Severity <= 1) {
          throw std::runtime_error(entry->pDescription);
        }
      }
    };
    check(info11.Get(), D3D11_MESSAGE{});
    check(info12.Get(), D3D12_MESSAGE{});
  }
};

// Forward native commands but inject Wait and Signal failures without removing the device.
struct QueueFault final : ID3D12CommandQueue {
  ID3D12CommandQueue* native = nullptr;
  bool fail_wait = false, fail_signal = false;
  uint64_t signals = 0;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override { return native->QueryInterface(iid, out); }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** out) override { return native->GetDevice(iid, out); }
  void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
      const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*,
      const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
      ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*,
      D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) override {
    native->ExecuteCommandLists(count, lists);
  }
  void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE EndEvent() override {}
  HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
    ++signals;
    return (fail_signal ? E_FAIL : native->Signal(fence, value));
  }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 value) override {
    return (fail_wait ? E_FAIL : native->Wait(fence, value));
  }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return native->GetDesc(); }
};

void CheckDepth(Fixture* fixture, const d3d12_test::TextureTransfer& transfer, float expected) {
  const auto texels = fixture->gpu.ReadTexture(transfer);
  Check(texels.size() == 13 * 9 * sizeof(float), "whole depth extent");
  for (size_t i = 0; i < texels.size(); i += sizeof(float)) {
    float actual;
    std::memcpy(&actual, &texels[i], sizeof(actual));
    Check(std::abs(actual - expected) <= 1.f / 65535.f, "native depth pixel value");
  }
}

std::vector<uint8_t> FillMotion(ID3D11DeviceContext* context, ID3D11Texture2D* texture, uint8_t seed) {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  const auto stride = (desc.Format == DXGI_FORMAT_R32G32_FLOAT ? 8u : 4u);
  std::vector<uint8_t> bytes(desc.Width * desc.Height * stride);
  for (size_t i = 0; i < bytes.size(); i += stride) {
    bytes[i] = seed + static_cast<uint8_t>(i % 23);
    bytes[i + stride / 2 - 1] = 0xbc;
    bytes[i + stride - 1] = 0x3c;
  }
  context->UpdateSubresource(texture, 0, nullptr, bytes.data(), desc.Width * stride, 0);
  return bytes;
}

void FormatsAndState(std::span<const std::byte> shader) {
  Fixture fixture;
  StandaloneDepthDx11 depth_copy(shader);
  auto* context = fixture.context11.Get();
  const auto app_srv_texture = fixture.Texture(DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE);
  const auto app_uav_texture = fixture.Texture(DXGI_FORMAT_R32_FLOAT, D3D11_BIND_UNORDERED_ACCESS);
  ComPtr<ID3D11ShaderResourceView> app_srv;
  ComPtr<ID3D11UnorderedAccessView> app_uav;
  ComPtr<ID3D11ComputeShader> app_shader;
  Check(SUCCEEDED(fixture.device11->CreateShaderResourceView(app_srv_texture.Get(), nullptr, &app_srv))
        && SUCCEEDED(fixture.device11->CreateUnorderedAccessView(app_uav_texture.Get(), nullptr, &app_uav))
        && SUCCEEDED(fixture.device11->CreateComputeShader(shader.data(), shader.size(), nullptr, &app_shader)), "app CS state");
  context->CSSetShader(app_shader.Get(), nullptr, 0);
  context->CSSetShaderResources(0, 1, app_srv.GetAddressOf());
  context->CSSetUnorderedAccessViews(0, 1, app_uav.GetAddressOf(), nullptr);
  const D3D11_VIEWPORT viewport{1, 2, 9, 6, 0.1f, 0.9f};
  context->RSSetViewports(1, &viewport);

  ComPtr<ID3D11Predicate> predicate;
  const D3D11_QUERY_DESC query{.Query = D3D11_QUERY_OCCLUSION_PREDICATE};
  Check(SUCCEEDED(fixture.device11->CreatePredicate(&query, &predicate)), "application predicate");
  context->Begin(predicate.Get());
  context->End(predicate.Get());

  struct FormatCase { DXGI_FORMAT texture, view, motion; float value; };
  constexpr FormatCase cases[]{
      {DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R16G16_FLOAT, 0.25f},
      {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R32G32_FLOAT, 0.625f},
      {DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R16G16_SNORM, 0.375f},
      {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R8G8B8A8_UNORM, 0.125f},
      {DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_UNKNOWN, 0.75f},
  };
  uint64_t sequence = 0;
  for (const auto& input : cases) {
    context->SetPredication(nullptr, TRUE);
    const auto source = fixture.Texture(input.texture, D3D11_BIND_DEPTH_STENCIL);
    const auto dsv = fixture.Dsv(source.Get(), input.view, input.value);
    ComPtr<ID3D11Texture2D> motion;
    std::vector<uint8_t> motion_bytes;
    if (input.motion != DXGI_FORMAT_UNKNOWN) {
      motion = fixture.Texture(input.motion, D3D11_BIND_SHADER_RESOURCE);
      motion_bytes = FillMotion(context, motion.Get(), 43);
    }
    context->SetPredication(predicate.Get(), FALSE);
    auto lease = depth_copy.Capture(fixture.device11.Get(), context, fixture.gpu.device.Get(), fixture.gpu.queue.Get(),
                                    source.Get(), 7, ++sequence, motion.Get());
    Check(lease && lease.Epoch() == 7 && lease.Sequence() == sequence && lease.ReadyFence() != nullptr
          && lease.ReadyValue() != 0, "capture current FrameID");
    const auto desc = lease.Resource12()->GetDesc();
    Check(desc.Format == DXGI_FORMAT_R32_FLOAT && desc.Width == 13 && desc.Height == 9, "shared R32_FLOAT texture");
    auto* const motion12 = lease.Motion12();
    if (input.motion == DXGI_FORMAT_R16G16_FLOAT) {
      Check(motion12 != nullptr, "WARP R16G16_FLOAT native motion sharing");
    }
    if (input.motion == DXGI_FORMAT_UNKNOWN || input.motion == DXGI_FORMAT_R8G8B8A8_UNORM) {
      Check(motion12 == nullptr, "depth-only for absent or unsupported motion format");
    }
    if (motion12 != nullptr) {
      Check(motion12->GetDesc().Format == input.motion, "shared motion preserves native DXGI format");
    }

    ComPtr<ID3D11ComputeShader> current_shader;
    ComPtr<ID3D11ShaderResourceView> current_srv;
    ComPtr<ID3D11UnorderedAccessView> current_uav;
    ComPtr<ID3D11DepthStencilView> current_dsv;
    ComPtr<ID3D11Predicate> current_predicate;
    D3D11_VIEWPORT current_viewport{};
    UINT viewport_count = 1;
    BOOL predicate_value = TRUE;
    context->CSGetShader(&current_shader, nullptr, nullptr);
    context->CSGetShaderResources(0, 1, &current_srv);
    context->CSGetUnorderedAccessViews(0, 1, &current_uav);
    context->OMGetRenderTargets(0, nullptr, &current_dsv);
    context->GetPredication(&current_predicate, &predicate_value);
    context->RSGetViewports(&viewport_count, &current_viewport);
    Check(current_shader.Get() == app_shader.Get() && current_srv.Get() == app_srv.Get()
          && current_uav.Get() == app_uav.Get() && current_dsv.Get() == dsv.Get()
          && current_predicate.Get() == predicate.Get() && predicate_value == FALSE
          && viewport_count == 1 && std::memcmp(&current_viewport, &viewport, sizeof(viewport)) == 0,
          "application state restored");

    const auto transfer = fixture.gpu.CreateTextureTransfer(lease.Resource12());
    d3d12_test::TextureTransfer motion_transfer;
    if (motion12 != nullptr) {
      motion_transfer = fixture.gpu.CreateTextureTransfer(motion12);
    }
    const auto read = lease.SubmitRead([&](ID3D12Resource* resource) {
      fixture.gpu.RecordTextureReadback(resource, transfer);
      if (motion12 != nullptr) {
        fixture.gpu.RecordTextureReadback(motion12, motion_transfer);
      }
      fixture.gpu.Submit();
    });
    Check(SUCCEEDED(read) && !lease, "one-shot read and completion signal");
    CheckDepth(&fixture, transfer, input.value);
    if (motion12 != nullptr) {
      Check(fixture.gpu.ReadTexture(motion_transfer) == motion_bytes, "paired motion readback matches its exact source bytes");
    }
    if (input.motion != DXGI_FORMAT_UNKNOWN) {
      std::cout << "WARP motion format " << input.motion << (motion12 != nullptr ? " copied\n" : " depth-only\n");
    }
    BOOL predicate_result = TRUE;
    Check(context->GetData(predicate.Get(), &predicate_result, sizeof(predicate_result), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
          && predicate_result == FALSE, "the restored predicate would suppress the conversion");
  }
  fixture.gpu.Submit();
  fixture.CheckDebug();
}

void FailedReadAndReuse(std::span<const std::byte> shader) {
  Fixture fixture;
  QueueFault faults;
  faults.native = fixture.gpu.queue.Get();
  StandaloneDepthDx11 depth_copy(shader, &renodx::utils::directx::SameNativeObject);
  const auto source = fixture.Texture(DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL);
  const auto dsv = fixture.Dsv(source.Get(), DXGI_FORMAT_D32_FLOAT, 0.75f);
  const auto motion = fixture.Texture(DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE);
  const auto motion_bytes = FillMotion(fixture.context11.Get(), motion.Get(), 11);
  const auto array = fixture.Texture(DXGI_FORMAT_R32_TYPELESS, D3D11_BIND_DEPTH_STENCIL, 2);
  uint64_t sequence = 0;
  const auto capture = [&](bool with_motion = true) {
    return depth_copy.Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(), &faults,
                              source.Get(), 1, ++sequence, (with_motion ? motion.Get() : nullptr));
  };
  Check(!depth_copy.Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(), &faults,
                            array.Get(), 1, 1), "reject depth with ambiguous subresource");
  auto lease = capture();
  Check(static_cast<bool>(lease), "first lease");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  auto* const first = lease.Resource12();
  auto* const first_motion = lease.Motion12();
  Check(first_motion != nullptr, "first motion twin");
  faults.fail_wait = true;
  bool invoked = false;
  Check(FAILED(lease.SubmitRead([&](ID3D12Resource*) { invoked = true; })) && !invoked && faults.signals == 0,
        "failed Wait prevents any reader callback");
  faults.fail_wait = false;
  lease = capture();
  Check(lease.Resource12() == first && lease.Motion12() == first_motion, "producer-only slot reused after completion");

  ComPtr<ID3D12Fence> gate;
  Check(SUCCEEDED(fixture.gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))), "reader gate fence");
  const auto transfer = fixture.gpu.CreateTextureTransfer(lease.Resource12());
  const auto motion_transfer = fixture.gpu.CreateTextureTransfer(first_motion);
  Check(SUCCEEDED(faults.native->Wait(gate.Get(), 1)), "block reader queue");
  struct OpenGate {
    ID3D12Fence* gate;
    ~OpenGate() { gate->Signal(1); }
  } open{gate.Get()};
  faults.fail_signal = true;
  Check(FAILED(lease.SubmitRead([&](ID3D12Resource* resource) {
    fixture.gpu.RecordTextureReadback(resource, transfer);
    fixture.gpu.RecordTextureReadback(first_motion, motion_transfer);
    Check(SUCCEEDED(fixture.gpu.list->Close()), "close readback list");
    ID3D12CommandList* const lists[]{fixture.gpu.list.Get()};
    faults.ExecuteCommandLists(1, lists);
  })), "real queued read followed by injected Signal failure");
  fixture.context11->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0.125f, 0);
  FillMotion(fixture.context11.Get(), motion.Get(), 27);
  auto second = capture();
  auto third = capture();
  Check(second && third && second.Resource12() != first && third.Resource12() != first
        && second.Resource12() != third.Resource12() && second.Motion12() != nullptr && third.Motion12() != nullptr
        && second.Motion12() != first_motion && third.Motion12() != first_motion,
        "failed reader keeps both resources in the first slot exclusive");
  Check(!capture(), "three busy slots decline without overwriting");
  faults.fail_signal = false;
  const auto attempts_before_recovery = faults.signals;
  Check(!capture() && faults.signals == attempts_before_recovery + 1, "retry fences the real queue tail; still busy");
  Check(SUCCEEDED(faults.native->Signal(fixture.gpu.fence.Get(), 1))
        && SUCCEEDED(gate->Signal(1)), "unblock D12 and prove recovery completion");
  Wait(fixture.gpu.fence.Get(), 1);
  CheckDepth(&fixture, transfer, 0.75f);
  Check(fixture.gpu.ReadTexture(motion_transfer) == motion_bytes, "blocked reader observes the original motion bytes");
  lease = capture();
  Check(lease.Resource12() == first && lease.Motion12() == first_motion, "both twins reused after recovered queue tail");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  lease = {};
  lease = capture(false);
  Check(lease.Resource12() == first && lease.Motion12() == nullptr, "cached motion is absent on a depth-only frame");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  lease = {};
  lease = capture();
  Check(lease.Resource12() == first && lease.Motion12() == first_motion, "depth-only frame preserves the reusable motion twin");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  Wait(second.ReadyFence(), second.ReadyValue());
  Wait(third.ReadyFence(), third.ReadyValue());
  fixture.CheckDebug();
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 2, "usage: standalone_depth_dx11_tests.exe <bridge_depth.cs_5_0.hlsl>");
    ComPtr<ID3D12Debug> debug;
    Check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))), "D3D12 Debug Layer");
    debug->EnableDebugLayer();
    ComPtr<ID3DBlob> blob;
    Check(SUCCEEDED(D3DCompileFromFile(argv[1], nullptr, nullptr, "main", "cs_5_0", 0, 0, &blob, nullptr)),
          "compile existing bridge depth shader");
    const std::span<const std::byte> shader{static_cast<const std::byte*>(blob->GetBufferPointer()), blob->GetBufferSize()};
    FormatsAndState(shader);
    FailedReadAndReuse(shader);
    std::cout << "PASS WARP: DX11 native depth and motion to DX12 (exact pixels, state, failed Wait/Signal, fixed ring reuse)\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
