/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11_4.h>
#include <d3d11sdklayers.h>
#include <d3d12.h>
#include <d3dcompiler.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "../sr/scene_receipts_dx11.hpp"

namespace {
using Microsoft::WRL::ComPtr;
using renodx::addons::dlss5::sr::scene_dx11::Receipt;
using renodx::addons::dlss5::sr::scene_dx11::Receipts;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void Run() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context, deferred;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                                   nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "debug WARP");
  Check(SUCCEEDED(device->CreateDeferredContext(0, &deferred)), "deferred");
  ComPtr<ID3D11InfoQueue> debug;
  Check(SUCCEEDED(device.As(&debug)), "debug info");
  const char source[] = R"(
cbuffer Decision : register(b0) { uint4 first; uint4 second; };
RWByteAddressBuffer args : register(u0);
[numthreads(1,1,1)]
void main() {
  args.Store4(0, first);
  args.Store4(16, second);
}
)";
  ComPtr<ID3DBlob> code;
  Check(SUCCEEDED(D3DCompile(source, sizeof(source), nullptr, nullptr, nullptr, "main", "cs_5_0",
                             0, 0, &code, nullptr)), "compile decision");
  ComPtr<ID3D11ComputeShader> shader;
  Check(SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)),
        "create decision");
  ComPtr<ID3D11Buffer> args, decision;
  const D3D11_BUFFER_DESC desc{.ByteWidth = 32, .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
                               .MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS};
  const D3D11_BUFFER_DESC constants{.ByteWidth = 32, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  Check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &args))
        && SUCCEEDED(device->CreateBuffer(&constants, nullptr, &decision)), "buffers");
  const D3D11_UNORDERED_ACCESS_VIEW_DESC view{.Format = DXGI_FORMAT_R32_TYPELESS,
                                              .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
                                              .Buffer = {.NumElements = 8, .Flags = D3D11_BUFFER_UAV_FLAG_RAW}};
  ComPtr<ID3D11UnorderedAccessView> uav;
  Check(SUCCEEDED(device->CreateUnorderedAccessView(args.Get(), &view, &uav)), "args UAV");
  context->CSSetShader(shader.Get(), nullptr, 0);
  context->CSSetConstantBuffers(0, 1, decision.GetAddressOf());
  const auto write = [&](std::array<uint32_t, 8> words) {
    context->UpdateSubresource(decision.Get(), 0, nullptr, words.data(), 0, 0);
    context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
    context->Dispatch(1, 1, 1);
    ID3D11UnorderedAccessView* empty = nullptr;
    context->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
  };
  Receipts ring;
  const auto submission = [](uint64_t sequence, uint64_t epoch) {
    return Receipt{.sequence = sequence, .epoch = epoch,
                   .render_width = 1920, .render_height = 1080, .output_width = 3840, .output_height = 2160};
  };
  Check(!ring.Prepare(nullptr) && !ring.Prepare(deferred.Get()) && !ring.Poll(context.Get()), "immediate only");
  const auto consume = [&](uint64_t sequence, uint64_t epoch, bool valid, bool committed, bool rejected = false) {
    auto result = ring.Poll(context.Get());
    for (size_t retry = 0; retry < 1000 && !result; ++retry) {
      Sleep(1);
      result = ring.Poll(context.Get());
    }
    Check(result && result->sequence == sequence && result->epoch == epoch
          && result->render_width == 1920 && result->render_height == 1080
          && result->output_width == 3840 && result->output_height == 2160
          && result->valid == valid && result->committed == committed
          && result->display_rejected == rejected, "ordered immutable receipt");
  };
  constexpr uint32_t INPUT_SIZE = 1920u | (1080u << 16);
  const std::array<uint32_t, 8> commit{480, 270, 1, 0xffffffffu, 0, 0, 0, INPUT_SIZE};
  const std::array<uint32_t, 8> original{0, 0, 0, 1, 480, 270, 1, INPUT_SIZE};
  for (uint64_t epoch = 1; epoch <= 2; ++epoch) {
    for (uint64_t i = 1; i <= 8; ++i) {
      Check(ring.Prepare(context.Get()) && ring.Prepare(context.Get()), "idempotent prepare");
      write(i % 2 ? commit : original);
      ring.Submit(context.Get(), args.Get(), submission(i, epoch));
    }
    Check(!ring.Prepare(context.Get()) && !ring.Poll(deferred.Get()), "bounded queue and ownership");
    ring.RejectDisplay(3, 1);
    ring.RejectDisplay(6, 2);
    write({});  // Reuse of the private decision after Submit cannot rewrite a queued receipt.
    context->Flush();
    for (uint64_t i = 1; i <= 8; ++i) {
      consume(i, epoch, true, i % 2 != 0, (i == 3 && epoch == 1) || (i == 6 && epoch == 2));
    }
    Check(!ring.Poll(context.Get()), "no duplicate result");
  }
  // An externally closed software fence keeps the D3D11 completion query
  // pending even after Flush. Only the test can signal it from the CPU.
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<IDXGIAdapter1> software;
  DXGI_ADAPTER_DESC1 adapter_desc{};
  Check(SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter))
        && SUCCEEDED(adapter.As(&software)) && SUCCEEDED(software->GetDesc1(&adapter_desc))
        && (adapter_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE), "only use the WARP adapter");
  ComPtr<ID3D12Device> device12;
  ComPtr<ID3D12Fence> gate;
  Check(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device12)))
        && SUCCEEDED(device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&gate))), "gate");
  ComPtr<ID3D11Device5> device5;
  ComPtr<ID3D11DeviceContext4> immediate;
  Check(SUCCEEDED(device.As(&device5)) && SUCCEEDED(context.As(&immediate)), "shared D3D11 fence support");
  HANDLE shared = nullptr;
  Check(SUCCEEDED(device12->CreateSharedHandle(gate.Get(), nullptr, GENERIC_ALL, nullptr, &shared)), "shared gate");
  ComPtr<ID3D11Fence> fence;
  const auto opened = device5->OpenSharedFence(shared, IID_PPV_ARGS(&fence));
  CloseHandle(shared);
  Check(SUCCEEDED(opened) && ring.Prepare(context.Get()), "reserve before closing gate");
  write(commit);
  Check(SUCCEEDED(immediate->Wait(fence.Get(), 1)), "close GPU gate");
  ring.Submit(context.Get(), args.Get(), submission(9, 2));
  ring.RejectDisplay(9, 2);
  context->Flush();
  const auto early = ring.Poll(context.Get());
  const auto another_frame = ring.Poll(context.Get(), 10, 2);
  const auto another_epoch = ring.Poll(context.Get(), 9, 3);
  const auto displaced = ring.Poll(context.Get(), 9, 2);
  const auto completed = gate->GetCompletedValue();
  Check(SUCCEEDED(gate->Signal(1)), "open GPU gate");
  Check(!early && !another_frame && !another_epoch && !displaced && completed == 0,
        "other, displaced and observation-only choices never wait");
  consume(9, 2, true, true, true);

  // A competing edit of the same current output must see the GPU's choice,
  // including an original-game writer, without a global drain or CPU guess.
  for (uint64_t i = 1; i <= 2; ++i) {
    Check(ring.Prepare(context.Get()), "competing SR receipt");
    write(i == 1 ? commit : original);
    ring.Submit(context.Get(), args.Get(), submission(i, 4));
    const auto decided = ring.Poll(context.Get(), i, 4);
    Check(decided && decided->valid && !decided->display_rejected && decided->committed == (i == 1),
          "only an actual same-frame write suppresses competing SR");
    Check(!ring.Poll(context.Get()), "decision consumed once");
  }

  const std::array<std::array<uint32_t, 8>, 6> malformed{{
      {}, {480, 270, 1, 0, 480, 270, 1, INPUT_SIZE}, {480, 270, 0, 0, 0, 0, 0, INPUT_SIZE},
      {240, 135, 1, 0, 0, 0, 0, INPUT_SIZE}, {0, 0, 0, 0, 480, 270, 2, INPUT_SIZE},
      {480, 270, 1, 0, 0, 0, 0, INPUT_SIZE + 1}}};
  for (size_t i = 0; i < malformed.size(); ++i) {
    Check(ring.Prepare(context.Get()), "negative reserve");
    write(malformed[i]);
    ring.Submit(context.Get(), args.Get(), submission(i + 1, 3));
  }
  Check(ring.Prepare(context.Get()), "bad source reserve");
  ring.Submit(context.Get(), decision.Get(), submission(7, 3));
  Check(ring.Prepare(context.Get()), "bad context reserve");
  ring.Submit(deferred.Get(), args.Get(), submission(8, 3));
  context->Flush();
  for (size_t i = 1; i <= 8; ++i) {
    consume(i, 3, false, false);
  }
  // Accepting a ReShade alias must not allow a genuinely different device.
  ComPtr<ID3D11Device> other;
  ComPtr<ID3D11Buffer> foreign;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                    &other, nullptr, nullptr))
        && SUCCEEDED(other->CreateBuffer(&desc, nullptr, &foreign)) && ring.Prepare(context.Get()),
        "different device and private arguments");
  ring.Submit(context.Get(), foreign.Get(), submission(9, 3));
  consume(9, 3, false, false);
  Check(ring.Prepare(context.Get()), "recover after bad result");
  write(commit);
  ring.Submit(context.Get(), args.Get(), submission(10, 3));
  context->Flush();
  consume(10, 3, true, true);
  for (uint64_t i = 0; i < debug->GetNumStoredMessages(); ++i) {
    SIZE_T bytes = 0;
    debug->GetMessage(i, nullptr, &bytes);
    std::vector<uint8_t> storage(bytes);
    auto* entry = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
    Check(SUCCEEDED(debug->GetMessage(i, entry, &bytes)), "debug message");
    if (entry->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) throw std::runtime_error(entry->pDescription);
  }
}
}  // namespace

int main() {
  try {
    Run();
    std::cout << "DX11 conditional receipts WARP passed\n";
#if defined(NR_NEXUS_DEV_CONTROL)
    std::cout << "PASS scene-receipts-dx11 dev=1\n";
#else
    std::cout << "PASS scene-receipts-dx11 dev=0\n";
#endif
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
