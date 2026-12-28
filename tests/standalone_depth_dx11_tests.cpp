/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11sdklayers.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

#include "d3d12_test_gpu.hpp"
#include "../temporal/standalone_depth_dx11.hpp"

namespace {
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;
using renodx::addons::dlss5::temporal_backend::StandaloneDepthDx11;

template <typename Fence>
void Wait(Fence* fence, uint64_t value) {
  const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Check(event != nullptr, "fence event");
  const auto registration = fence->SetEventOnCompletion(value, event);
  const auto wait = (SUCCEEDED(registration) ? WaitForSingleObject(event, 5000) : WAIT_FAILED);
  CloseHandle(event);
  Check(wait == WAIT_OBJECT_0 && fence->GetCompletedValue() != UINT64_MAX, "healthy fence completion");
}

struct OpenGate {
  ID3D12Fence* gate;
  ~OpenGate() { gate->Signal(1); }
};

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
  ComPtr<ID3D12CommandQueue> native;
  bool fail_wait = false, fail_signal = false;
  uint64_t signals = 0;
  ULONG references = 1;

  static ComPtr<QueueFault> Wrap(ID3D12CommandQueue* queue) {
    ComPtr<QueueFault> result;
    result.Attach(new QueueFault);
    result->native = queue;
    return result;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override { return native->QueryInterface(iid, out); }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) {
      delete this;
    }
    return remaining;
  }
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

// Shadow this fixture's native context vtable to fail only its producer Signal.
// d3d11_3.h ID3D11DeviceContext4Vtbl ends with Signal (147) and Wait (148).
struct ProducerSignalFault {
  using Signal = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext4*, ID3D11Fence*, UINT64);
  static constexpr size_t SIGNAL_INDEX = 147;
  inline static ProducerSignalFault* active = nullptr;

  void*** vtable;
  void** original;
  std::array<void*, 149> shadow;
  ComPtr<ID3D11Fence> missed_fence;
  uint64_t missed_value = 0;
  uint32_t attempts = 0;
  bool fail = true;

  explicit ProducerSignalFault(ID3D11DeviceContext4* context)
      : vtable(reinterpret_cast<void***>(context)), original(*vtable) {
    std::copy_n(original, shadow.size(), shadow.begin());
    shadow[SIGNAL_INDEX] = reinterpret_cast<void*>(&Call);
    active = this;
    *vtable = shadow.data();
  }
  ~ProducerSignalFault() {
    *vtable = original;
    active = nullptr;
  }

  static HRESULT STDMETHODCALLTYPE Call(ID3D11DeviceContext4* context, ID3D11Fence* fence, UINT64 value) {
    ++active->attempts;
    if (active->fail) {
      active->missed_fence = fence;
      active->missed_value = value;
      return E_FAIL;
    }
    return reinterpret_cast<Signal>(active->original[SIGNAL_INDEX])(context, fence, value);
  }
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

void FormatsAndState(std::span<const std::byte> shader, std::span<const std::byte> motion_shader) {
  Fixture fixture;
  StandaloneDepthDx11 depth_copy(shader, nullptr, motion_shader);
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
    const bool motion_expanded = motion12 != nullptr && input.motion == DXGI_FORMAT_R32G32_FLOAT
        && motion12->GetDesc().Format == DXGI_FORMAT_R32G32B32A32_FLOAT;
    if (input.motion == DXGI_FORMAT_R32G32_FLOAT) {
      Check(motion12 != nullptr, "native RG32 motion retains an actual DX12 twin");
    }
    if (motion12 != nullptr) {
      Check(motion12->GetDesc().Format == input.motion || motion_expanded, "shared motion preserves native format or float XY");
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
      if (motion_expanded) {
        std::vector<uint8_t> expanded(motion_bytes.size() * 2, 0);
        for (size_t i = 0; i < motion_bytes.size(); i += 8) {
          std::memcpy(expanded.data() + i * 2, motion_bytes.data() + i, 8);
        }
        Check(fixture.gpu.ReadTexture(motion_transfer) == expanded, "RGBA32 twin preserves the exact original float XY");
      } else {
        Check(fixture.gpu.ReadTexture(motion_transfer) == motion_bytes, "paired motion readback matches its exact source bytes");
      }
    }
    if (input.motion != DXGI_FORMAT_UNKNOWN) {
      std::cout << "WARP motion format " << input.motion << (motion_expanded ? " expanded exact XY\n" : motion12 != nullptr ? " copied\n" : " depth-only\n");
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
  const auto queue = QueueFault::Wrap(fixture.gpu.queue.Get());
  auto& faults = *queue.Get();
  StandaloneDepthDx11 depth_copy(shader, &renodx::utils::directx::SameNativeObject);
  const auto source = fixture.Texture(DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL);
  const auto dsv = fixture.Dsv(source.Get(), DXGI_FORMAT_D32_FLOAT, 0.75f);
  const auto motion = fixture.Texture(DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE);
  const auto motion_bytes = FillMotion(fixture.context11.Get(), motion.Get(), 11);
  const auto coverage = fixture.Texture(DXGI_FORMAT_R8_UINT, D3D11_BIND_SHADER_RESOURCE);
  std::vector<uint8_t> tags(13 * 9);
  for (size_t i = 0; i < tags.size(); ++i) tags[i] = static_cast<uint8_t>(i % 3);
  fixture.context11->UpdateSubresource(coverage.Get(), 0, nullptr, tags.data(), 13, 0);
  const auto array = fixture.Texture(DXGI_FORMAT_R32_TYPELESS, D3D11_BIND_DEPTH_STENCIL, 2);
  uint64_t sequence = 0;
  const auto capture = [&](bool with_motion = true, bool with_tags = true) {
    return depth_copy.Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(), &faults,
                              source.Get(), 1, ++sequence, (with_motion ? motion.Get() : nullptr), false,
                              (with_tags ? coverage.Get() : nullptr));
  };
  Check(!depth_copy.Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(), &faults,
                            array.Get(), 1, 1), "reject depth with ambiguous subresource");
  auto lease = capture();
  Check(static_cast<bool>(lease), "first lease");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  auto* const first = lease.Resource12();
  auto* const first_motion = lease.Motion12();
  auto* const first_coverage = lease.Coverage12();
  Check(first_motion && first_coverage && first_coverage->GetDesc().Format == DXGI_FORMAT_R8_UINT,
        "first paired motion and R8 coverage twins");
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
  const auto coverage_transfer = fixture.gpu.CreateTextureTransfer(first_coverage);
  Check(SUCCEEDED(faults.native->Wait(gate.Get(), 1)), "block reader queue");
  const OpenGate open{gate.Get()};
  faults.fail_signal = true;
  Check(FAILED(lease.SubmitRead([&](ID3D12Resource* resource) {
    fixture.gpu.RecordTextureReadback(resource, transfer);
    fixture.gpu.RecordTextureReadback(first_motion, motion_transfer);
    fixture.gpu.RecordTextureReadback(first_coverage, coverage_transfer);
    Check(SUCCEEDED(fixture.gpu.list->Close()), "close readback list");
    ID3D12CommandList* const lists[]{fixture.gpu.list.Get()};
    faults.ExecuteCommandLists(1, lists);
  })), "real queued read followed by injected Signal failure");
  fixture.context11->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0.125f, 0);
  FillMotion(fixture.context11.Get(), motion.Get(), 27);
  const std::array<uint8_t, 13 * 9> cleared{};
  fixture.context11->UpdateSubresource(coverage.Get(), 0, nullptr, cleared.data(), 13, 0);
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
  Check(fixture.gpu.ReadTexture(coverage_transfer) == tags, "R8 tags and UVs survive the same blocked reader");
  Check(lease.Resource12() == first && lease.Motion12() == first_motion && lease.Coverage12() == first_coverage,
        "all twins reused after recovered queue tail");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  lease = {};
  lease = capture(false);
  Check(lease.Resource12() == first && !lease.Motion12() && !lease.Coverage12(),
        "a cached mask cannot outlive the motion it describes");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  lease = {};
  lease = capture(true, false);
  Check(lease.Resource12() == first && lease.Motion12() == first_motion && !lease.Coverage12(),
        "SDK motion reuses the twin without inheriting scene coverage");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  Wait(second.ReadyFence(), second.ReadyValue());
  Wait(third.ReadyFence(), third.ReadyValue());
  fixture.CheckDebug();
}

void MotionOnly(std::span<const std::byte> shader) {
  Fixture fixture;
  const auto motion = fixture.Texture(DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE);
  StandaloneDepthDx11 motion_copy({});
  const auto motion_only_bytes = FillMotion(fixture.context11.Get(), motion.Get(), 23);
  auto motion_only = motion_copy.Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(),
                                         fixture.gpu.queue.Get(), nullptr, 1, 1, motion.Get());
  Check(motion_only && motion_only.Resource12() == nullptr && motion_only.Motion12() != nullptr,
        "motion-only capture exports the actual shared motion without creating native depth");
  auto* const shared_motion = motion_only.Motion12();
  const auto motion_only_transfer = fixture.gpu.CreateTextureTransfer(shared_motion);
  Check(SUCCEEDED(motion_only.SubmitRead([&](ID3D12Resource* depth) {
    Check(depth == nullptr, "motion-only ordered reader receives no native depth");
    fixture.gpu.RecordTextureReadback(shared_motion, motion_only_transfer);
    fixture.gpu.Submit();
  })), "motion-only shared write and read preserve both fence directions");
  Check(fixture.gpu.ReadTexture(motion_only_transfer) == motion_only_bytes, "motion-only read preserves the native input bytes");
  StandaloneDepthDx11 candidate(shader);
  const auto incompatible_depth = fixture.Texture(DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE);
  const auto capture_pair = [&](bool keep_motion) {
    return candidate.Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(),
                             fixture.gpu.queue.Get(), incompatible_depth.Get(), 1, 2, motion.Get(), keep_motion);
  };
  Check(!capture_pair(false), "legacy pair caller still rejects incompatible depth");
  const auto next_bytes = FillMotion(fixture.context11.Get(), motion.Get(), 83);
  auto next = capture_pair(true);
  Check(next && next.Epoch() == 1 && next.Sequence() == 2 && next.Resource12() == nullptr && next.Motion12() != nullptr,
        "incompatible depth leaves the current frame native motion independently available");
  auto* const next_motion = next.Motion12();
  const auto next_transfer = fixture.gpu.CreateTextureTransfer(next_motion);
  Check(SUCCEEDED(next.SubmitRead([&](ID3D12Resource* depth) {
    Check(depth == nullptr, "no substitute is labelled as native depth");
    fixture.gpu.RecordTextureReadback(next_motion, next_transfer);
    fixture.gpu.Submit();
  })), "the native M-only reader remains correctly ordered");
  Check(fixture.gpu.ReadTexture(next_transfer) == next_bytes, "the exact current native motion bytes survive");
  fixture.CheckDebug();

  // The D input's metadata is valid; fail only the private depth shader creation.
  const std::array invalid_shader{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
  StandaloneDepthDx11 failed_conversion(invalid_shader);
  const auto depth = fixture.Texture(DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE);
  const auto capture_after_shader_failure = [&](bool keep_motion) {
    return failed_conversion.Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(),
                                    fixture.gpu.queue.Get(), depth.Get(), 1, 3, motion.Get(), keep_motion);
  };
  Check(!capture_after_shader_failure(false), "legacy pair still rejects a depth conversion setup failure");
  const auto after_failure_bytes = FillMotion(fixture.context11.Get(), motion.Get(), 127);
  auto preserved = capture_after_shader_failure(true);
  Check(preserved && preserved.Resource12() == nullptr && preserved.Motion12() != nullptr
        && preserved.Sequence() == 3, "private depth setup failure does not drop current native M");
  // Clear the expected invalid shader validation errors before the actual GPU reader.
  fixture.info11->ClearStoredMessages();
  auto* const kept_motion = preserved.Motion12();
  const auto kept_transfer = fixture.gpu.CreateTextureTransfer(kept_motion);
  Check(SUCCEEDED(preserved.SubmitRead([&](ID3D12Resource* absent_depth) {
    Check(absent_depth == nullptr, "failed conversion publishes no native depth");
    fixture.gpu.RecordTextureReadback(kept_motion, kept_transfer);
    fixture.gpu.Submit();
  })), "the preserved motion twin retains normal ordering");
  Check(fixture.gpu.ReadTexture(kept_transfer) == after_failure_bytes, "real M bytes survive private D setup failure");
  fixture.CheckDebug();
}

void CloseWhileReading(std::span<const std::byte> shader, bool fail_signal) {
  Fixture fixture;
  const auto queue_ref = QueueFault::Wrap(fixture.gpu.queue.Get());
  auto& queue = *queue_ref.Get();
  queue.fail_signal = fail_signal;
  auto owner = std::make_unique<StandaloneDepthDx11>(shader);
  const auto depth = fixture.Texture(DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL);
  const auto dsv = fixture.Dsv(depth.Get(), DXGI_FORMAT_D32_FLOAT, 0.5f);
  const auto motion = fixture.Texture(DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE);
  const auto bytes = FillMotion(fixture.context11.Get(), motion.Get(), 13);
  auto lease = owner->Capture(fixture.device11.Get(), fixture.context11.Get(), fixture.gpu.device.Get(), &queue,
                              depth.Get(), 1, 1, motion.Get());
  Check(lease && lease.Motion12() != nullptr && queue.references == 2, "owner holds one counted queue reference");
  Wait(lease.ReadyFence(), lease.ReadyValue());
  const ComPtr<ID3D12Resource> depth12(lease.Resource12());
  const ComPtr<ID3D12Resource> motion12(lease.Motion12());
  const auto depth_copy = fixture.gpu.CreateTextureTransfer(depth12.Get());
  const auto motion_copy = fixture.gpu.CreateTextureTransfer(motion12.Get());
  ComPtr<ID3D12Fence> gate;
  Check(SUCCEEDED(fixture.gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))
        && SUCCEEDED(queue.native->Wait(gate.Get(), 1)), "hold the read past owner destruction");
  const OpenGate open{gate.Get()};
  const auto submit = lease.SubmitRead([&](ID3D12Resource* resource) {
    fixture.gpu.RecordTextureReadback(resource, depth_copy);
    fixture.gpu.RecordTextureReadback(motion12.Get(), motion_copy);
    Check(SUCCEEDED(fixture.gpu.list->Close()), "close the two readbacks");
    ID3D12CommandList* const lists[]{fixture.gpu.list.Get()};
    queue.ExecuteCommandLists(1, lists);
  });
  Check(fail_signal ? FAILED(submit) : SUCCEEDED(submit), "initial D12 Signal result");
  owner.reset();
  if (!fail_signal) {
    Sleep(125);  // The former destructor's 100 ms timeout would have detached the in-flight operands.
  }
  StandaloneDepthDx11::PollRetired();
  Check(queue.references == 2, "retired owner holds the actual queue reference while in flight");
  if (fail_signal) {
    const auto prior = queue.signals;
    queue.fail_signal = false;
    StandaloneDepthDx11::PollRetired();
    Check(queue.signals == prior + 1 && queue.references == 2, "repaired exact reader tail remains in flight");
  }
  Check(SUCCEEDED(queue.native->Signal(fixture.gpu.fence.Get(), 1)) && SUCCEEDED(gate->Signal(1)), "release the D12 gate");
  Wait(fixture.gpu.fence.Get(), 1);
  const auto references = [](ID3D12Resource* resource) {
    resource->AddRef();
    return resource->Release();
  };
  const auto depth_references = references(depth12.Get());
  const auto motion_references = references(motion12.Get());
  StandaloneDepthDx11::PollRetired();
  Check(queue.references == 1 && references(depth12.Get()) + 1 == depth_references
        && references(motion12.Get()) + 1 == motion_references,
        "complete retired slot releases its counted queue and texture references");
  CheckDepth(&fixture, depth_copy, 0.5f);
  Check(fixture.gpu.ReadTexture(motion_copy) == bytes, "motion survived closure for its pending reader");
  fixture.CheckDebug();
}

void CloseWithUnfencedWrite(std::span<const std::byte> shader) {
  Fixture fixture;
  const auto queue = QueueFault::Wrap(fixture.gpu.queue.Get());
  ComPtr<ID3D11DeviceContext4> context;
  ComPtr<ID3D11Device5> device;
  Check(SUCCEEDED(fixture.context11.As(&context)) && SUCCEEDED(fixture.device11.As(&device)), "D11 fence interfaces");
  const auto depth = fixture.Texture(DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL);
  const auto dsv = fixture.Dsv(depth.Get(), DXGI_FORMAT_D32_FLOAT, 0.5f);
  const auto motion = fixture.Texture(DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE);
  FillMotion(fixture.context11.Get(), motion.Get(), 13);
  ComPtr<ID3D12Fence> gate;
  HANDLE handle = nullptr;
  Check(SUCCEEDED(fixture.gpu.device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&gate)))
        && SUCCEEDED(fixture.gpu.device->CreateSharedHandle(gate.Get(), nullptr, GENERIC_ALL, nullptr, &handle)),
        "share the D11 GPU gate");
  ComPtr<ID3D11Fence> gate11;
  const auto opened = device->OpenSharedFence(handle, IID_PPV_ARGS(&gate11));
  CloseHandle(handle);
  Check(SUCCEEDED(opened) && SUCCEEDED(context->Wait(gate11.Get(), 1)), "hold the D11 write past owner destruction");
  const OpenGate open{gate.Get()};
  ProducerSignalFault fault(context.Get());
  auto owner = std::make_unique<StandaloneDepthDx11>(shader);
  Check(!owner->Capture(fixture.device11.Get(), context.Get(), fixture.gpu.device.Get(), queue.Get(),
                        depth.Get(), 1, 1, motion.Get()) && fault.attempts == 1 && fault.missed_fence != nullptr,
        "issued write with a failed producer Signal publishes no lease");
  owner->Retire(context.Get());
  Check(fault.attempts == 2, "locked close tries to seal the actual D11 write");
  owner.reset();
  StandaloneDepthDx11::PollRetired();
  Check(fault.attempts == 2 && queue->references == 2, "unlocked poll keeps unfenced writer without touching its context");
  fault.fail = false;
  StandaloneDepthDx11::PollRetired(context.Get());
  Check(fault.attempts == 3 && queue->references == 2, "locked poll seals the writer but retains it until the point arrives");
  Check(SUCCEEDED(gate->Signal(1)), "release the D11 gate");
  Wait(fault.missed_fence.Get(), fault.missed_value);
  StandaloneDepthDx11::PollRetired();
  Check(queue->references == 1, "complete D11 writer releases its counted slot reference");
  fixture.CheckDebug();
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 3, "usage: standalone_depth_dx11_tests.exe <depth-shader> <motion-shader>");
    ComPtr<ID3D12Debug> debug;
    Check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))), "D3D12 Debug Layer");
    debug->EnableDebugLayer();
    ComPtr<ID3DBlob> blob;
    Check(SUCCEEDED(D3DCompileFromFile(argv[1], nullptr, nullptr, "main", "cs_5_0", 0, 0, &blob, nullptr)),
          "compile existing bridge depth shader");
    const std::span<const std::byte> shader{static_cast<const std::byte*>(blob->GetBufferPointer()), blob->GetBufferSize()};
    ComPtr<ID3DBlob> motion_blob;
    Check(SUCCEEDED(D3DCompileFromFile(argv[2], nullptr, nullptr, "main", "cs_5_0", 0, 0, &motion_blob, nullptr)),
          "compile existing bridge motion shader");
    const std::span<const std::byte> motion_shader{
        static_cast<const std::byte*>(motion_blob->GetBufferPointer()), motion_blob->GetBufferSize()};
    FormatsAndState(shader, motion_shader);
    FailedReadAndReuse(shader);
    MotionOnly(shader);
    CloseWhileReading(shader, false);
    CloseWhileReading(shader, true);
    CloseWithUnfencedWrite(shader);
    std::cout << "PASS WARP: DX11 native depth and motion to DX12 (exact pixels, state, failed Wait/Signal, fixed ring reuse)\n";
    std::cout << "PASS WARP+MOCK: close with slow D12 completion or failed D12/D11 Signal; retired references released\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
