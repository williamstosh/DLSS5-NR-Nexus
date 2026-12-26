/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d10_1.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <vector>

#include "../../bridge/dx10.hpp"
#include "../../bridge/memory.hpp"
#include "source_frame.hpp"

namespace {
using Microsoft::WRL::ComPtr;
using nr::test::source::Check;
using nr::test::source::CheckHr;
using nr::test::source::Pattern;
using nr::test::source::Size;
using renodx::addons::dlss5::bridge::Dx10Source;
using renodx::addons::dlss5::bridge::CurrentAddressSpace;
using renodx::addons::dlss5::bridge::SampleGpuMemory;
using renodx::addons::dlss5::bridge::SampleProcessMemory;

int64_t Clock() {
  LARGE_INTEGER counter{};
  QueryPerformanceCounter(&counter);
  return counter.QuadPart;
}

// This is the downstream contract exercised by the bridge: enqueue a copy,
// signal a shared fence, then release the source. Read back on another device
// and outside Present, including when the sink rejects after queuing a copy.
struct Sink {
  ID3D12Device* device12;
  ComPtr<ID3D11Texture2D> color;
  ComPtr<ID3D11Fence> ready;
  ComPtr<ID3D12Resource> shared;
  ComPtr<ID3D12Fence> imported;
  int64_t qpc = 0;
  uint64_t sequence = 0;
  bool reject = false;

  bool LastSignal11(ID3D11Fence** fence, uint64_t* value) {
    *value = sequence;
    return SUCCEEDED(ready.CopyTo(fence));
  }

  bool Submit11(ID3D11DeviceContext* immediate, ID3D11Texture2D* source, int64_t source_qpc) {
    Check(source_qpc > qpc, "stale source timestamp");
    qpc = source_qpc;
    ComPtr<ID3D11DeviceContext4> context;
    CheckHr(immediate->QueryInterface(IID_PPV_ARGS(&context)), "context4");
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    if (!color) {
      ComPtr<ID3D11Device> device;
      immediate->GetDevice(&device);
      ComPtr<ID3D11Device5> device5;
      CheckHr(device.As(&device5), "device5");
      D3D11_TEXTURE2D_DESC destination{
          .Width = desc.Width, .Height = desc.Height, .MipLevels = 1, .ArraySize = 1,
          .Format = desc.Format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
          .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
      CheckHr(device->CreateTexture2D(&destination, nullptr, &color), "NT texture");
      ComPtr<IDXGIResource1> resource;
      CheckHr(color.As(&resource), "IDXGIResource1");
      HANDLE handle = nullptr;
      CheckHr(resource->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle), "share texture");
      auto result = device12->OpenSharedHandle(handle, IID_PPV_ARGS(&shared));
      CloseHandle(handle);
      CheckHr(result, "import texture");
      CheckHr(device5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready)), "11 fence");
      CheckHr(ready->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle), "share fence");
      result = device12->OpenSharedHandle(handle, IID_PPV_ARGS(&imported));
      CloseHandle(handle);
      CheckHr(result, "import fence");
    }
    if (desc.SampleDesc.Count == 1) {
      immediate->CopyResource(color.Get(), source);
    } else {
      immediate->ResolveSubresource(color.Get(), 0, source, 0, desc.Format);
    }
    CheckHr(context->Signal(ready.Get(), ++sequence), "signal 11");
    immediate->Flush();
    return !reject;
  }
};

void Wait(ID3D12Fence* fence, uint64_t value) {
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Check(event != nullptr, "create event");
  const auto hr = fence->SetEventOnCompletion(value, event);
  const auto result = (SUCCEEDED(hr) ? WaitForSingleObject(event, 3000) : WAIT_FAILED);
  CloseHandle(event);
  Check(result == WAIT_OBJECT_0 && fence->GetCompletedValue() == value, "fence completion");
}

void Exercise(HWND window, bool modern, bool ten_one, Dx10Source::Policy policy, bool measure) {
  ComPtr<IDXGIFactory> factory;
  if (modern) {
    ComPtr<IDXGIFactory1> factory1;
    CheckHr(CreateDXGIFactory1(IID_PPV_ARGS(&factory1)), "DXGI 1.1");
    factory = factory1;
  } else {
    CheckHr(CreateDXGIFactory(IID_PPV_ARGS(&factory)), "DXGI 1.0");
  }
  ComPtr<IDXGIAdapter> adapter;
  CheckHr(factory->EnumAdapters(0, &adapter), "adapter");
  DXGI_ADAPTER_DESC gpu{};
  CheckHr(adapter->GetDesc(&gpu), "GPU");
  ComPtr<ID3D10Device> device;
  const UINT flags = (ten_one ? D3D10_CREATE_DEVICE_BGRA_SUPPORT : D3D10_CREATE_DEVICE_SINGLETHREADED);
  if (ten_one) {
    ComPtr<ID3D10Device1> device1;
    CheckHr(D3D10CreateDevice1(adapter.Get(), D3D10_DRIVER_TYPE_HARDWARE, nullptr, flags,
                              D3D10_FEATURE_LEVEL_10_1, D3D10_1_SDK_VERSION, &device1), "10.1");
    device = device1;
  } else {
    CheckHr(D3D10CreateDevice(adapter.Get(), D3D10_DRIVER_TYPE_HARDWARE, nullptr, flags,
                             D3D10_SDK_VERSION, &device), "10.0");
  }
  ComPtr<ID3D12Device> consumer;
  CheckHr(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&consumer)), "consumer");
  ComPtr<ID3D12CommandQueue> queue;
  constexpr D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  CheckHr(consumer->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "consumer queue");
  ComPtr<ID3D12CommandAllocator> allocator;
  CheckHr(consumer->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)), "allocator");
  ComPtr<ID3D12GraphicsCommandList> list;
  CheckHr(consumer->CreateCommandList(0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
  CheckHr(list->Close(), "initialize list");
  ComPtr<ID3D12Fence> done;
  CheckHr(consumer->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "consumer fence");
  uint64_t copies = 0;
  LARGE_INTEGER frequency{};
  QueryPerformanceFrequency(&frequency);
  Dx10Source source(policy);
  const auto route = (policy == Dx10Source::Policy::AUTOMATIC ? Dx10Source::Route::CONTEXT
                     : modern ? Dx10Source::Route::KEYED_MUTEX : Dx10Source::Route::EVENT_QUERY);
  std::printf("NATIVE_GPU bits=%zu GPU=%ls LUID=%lx:%lx factory=1.%d d3d=10.%d route=%s\n",
              sizeof(void*) * 8, gpu.Description, gpu.AdapterLuid.HighPart, gpu.AdapterLuid.LowPart, modern,
              ten_one, (route == Dx10Source::Route::CONTEXT ? "context" : modern ? "keyed" : "query"));
  auto sample = [&](const char* phase) {
    ComPtr<IDXGIAdapter3> adapter3;
    adapter.As(&adapter3);
    const auto video = SampleGpuMemory(adapter3.Get());
    const auto process = SampleProcessMemory(GetCurrentProcess(), CurrentAddressSpace());
    std::printf(" 4K_%s process_valid=%u gpu_valid=%u", phase, process.valid, video.valid);
    if ((process.valid & process.COUNTERS) != 0) {
      std::printf(" private_commit_B=%llu", process.private_commit_bytes);
    }
    if ((process.valid & process.ADDRESS_SPACE) != 0) {
      std::printf(" va_free_B=%llu largest_B=%llu", process.free_bytes, process.largest_free_bytes);
    }
    if ((video.valid & video.LOCAL) != 0) {
      std::printf(" gpu_local_B=%llu", video.local_usage);
    }
    std::puts("");
  };

  struct Case {
    Size size;
    DXGI_FORMAT format;
    UINT samples;
  };
  const Case cases[]{
      {{337, 143}, DXGI_FORMAT_R8G8B8A8_UNORM, 1},
      {{467, 251}, (ten_one ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB), 1},
      {{313, 175}, DXGI_FORMAT_R10G10B10A2_UNORM, 1},
      {{341, 137}, DXGI_FORMAT_R16G16B16A16_FLOAT, 1},
      {{457, 181}, DXGI_FORMAT_R8G8B8A8_UNORM, 4},
      {{3840, 2160}, DXGI_FORMAT_R8G8B8A8_UNORM, 1}};
  for (const auto& [size, format, samples] : cases) {
    const bool benchmark = (size.width == 3840);
    if (benchmark && !measure) continue;
    const Pattern pattern(format != DXGI_FORMAT_B8G8R8A8_UNORM);
    DXGI_SWAP_CHAIN_DESC chain_desc{
        .BufferDesc = {.Width = size.width, .Height = size.height, .Format = format},
        .SampleDesc = {samples, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 1,
        .OutputWindow = window, .Windowed = TRUE, .SwapEffect = DXGI_SWAP_EFFECT_DISCARD};
    ComPtr<IDXGISwapChain> chain;
    CheckHr(factory->CreateSwapChain(device.Get(), &chain_desc, &chain), "create swap chain");
    ComPtr<ID3D10Texture2D> back_buffer;
    CheckHr(chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer)), "back buffer");
    ComPtr<ID3D10RenderTargetView> rtv;
    CheckHr(device->CreateRenderTargetView(back_buffer.Get(), nullptr, &rtv), "game RTV");
    device->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    ComPtr<ID3D10Predicate> predicate;
    ComPtr<ID3D10Query> drain;
    if (route == Dx10Source::Route::EVENT_QUERY && !benchmark) {
      constexpr D3D10_QUERY_DESC drain_desc{.Query = D3D10_QUERY_EVENT};
      CheckHr(device->CreateQuery(&drain_desc, &drain), "drain query");
    }
    constexpr D3D10_QUERY_DESC pred_desc{.Query = D3D10_QUERY_OCCLUSION_PREDICATE};
    CheckHr(device->CreatePredicate(&pred_desc, &predicate), "predicate");
    predicate->Begin();
    predicate->End();
    Sink sink{.device12 = consumer.Get()};
    ComPtr<ID3D12Resource> readback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    const uint32_t row_pitch = size.width * (format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4);
    std::vector<uint32_t> pixels((row_pitch / 4) * size.height);
    const auto draw = [&](uint32_t frame) {
      if (samples > 1 || benchmark) {
        std::fill(pixels.begin(), pixels.end(), 0xff0000ffu | (frame << 8));
      } else {
        pattern.Draw(pixels.data(), row_pitch, {row_pitch / 4, size.height}, frame, false);
        if (format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
          for (auto& pixel : pixels) {
            pixel &= 0x3bff3bffu;
          }
        }
      }
    };
    std::vector<int64_t> frame_times;
    std::vector<double> costs;
    uint32_t observed = 0;
    uint32_t accepted = 0;
    uint32_t delayed = 0;
    const uint32_t count = (benchmark ? 100 : 16);
    frame_times.reserve(count);
    if (benchmark) {
      source.Reset();
      costs.reserve(count);
      sample("before_capture");
    }
    for (uint32_t frame = 1; frame <= count; ++frame) {
      if (samples > 1 || benchmark) {
        const float color[] = {1.f, frame / 255.f, 0.f, 1.f};
        device->ClearRenderTargetView(rtv.Get(), color);
      } else {
        draw(frame);
        device->UpdateSubresource(back_buffer.Get(), 0, nullptr, pixels.data(), row_pitch, 0);
      }
      device->SetPredication(predicate.Get(), TRUE);
      sink.reject = (!benchmark && frame == 5);
      const uint64_t before = sink.sequence;
      frame_times.push_back(Clock());
      const bool sent = source.Present(back_buffer.Get(), &sink);
      const int64_t end = Clock();
      if (benchmark && frame > 10) {
        costs.push_back((end - frame_times.back()) * 1000000.0 / frequency.QuadPart);
      }
      const auto stats = source.Stats();
      CheckHr(stats.last_result, "bridge");
      Check(stats.route == route && stats.adapter_luid.LowPart == gpu.AdapterLuid.LowPart
                && stats.adapter_luid.HighPart == gpu.AdapterLuid.HighPart, "route or LUID");
      ComPtr<ID3D10RenderTargetView> actual;
      device->OMGetRenderTargets(1, &actual, nullptr);
      ComPtr<ID3D10Predicate> restored;
      BOOL predicate_value = FALSE;
      device->GetPredication(&restored, &predicate_value);
      Check(actual.Get() == rtv.Get() && restored.Get() == predicate.Get() && predicate_value, "game state");
      device->SetPredication(nullptr, FALSE);
      Check(sent == (sink.sequence != before && !sink.reject), "sink rejection");
      if (sent) {
        ++accepted;
        Check(stats.source_qpc == sink.qpc, "published timestamp");
      }
      if (sink.sequence != before) {
        const auto origin = std::upper_bound(frame_times.begin(), frame_times.end(), sink.qpc);
        const auto serial = static_cast<uint32_t>(origin - frame_times.begin());
        Check(sink.qpc <= end && serial > observed && serial <= frame, "source order");
        if (sent) {
          Check(stats.frames_late == frame - serial, "frame age");
        }
        if (serial != frame) {
          ++delayed;
        }
        observed = serial;
      }
      if (!benchmark && samples == 1 && frame == count) {
        ComPtr<ID3D10Texture2D> game_readback;
        const D3D10_TEXTURE2D_DESC cpu{.Width = size.width, .Height = size.height, .MipLevels = 1, .ArraySize = 1,
                                       .Format = format, .SampleDesc = {1, 0}, .Usage = D3D10_USAGE_STAGING,
                                       .CPUAccessFlags = D3D10_CPU_ACCESS_READ};
        CheckHr(device->CreateTexture2D(&cpu, nullptr, &game_readback), "game readback");
        device->CopyResource(game_readback.Get(), back_buffer.Get());
        D3D10_MAPPED_TEXTURE2D mapped{};
        CheckHr(game_readback->Map(0, D3D10_MAP_READ, 0, &mapped), "map game");
        for (UINT y = 0; y < size.height; ++y) {
          const auto* row = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
          Check(std::memcmp(row, pixels.data() + y * (row_pitch / 4), row_pitch) == 0, "modified game image");
        }
        game_readback->Unmap(0);
      }
      CheckHr(chain->Present(0, 0), "game Present");
      if (drain) {
        // Keep the non-timing regression deterministic. Drain the writer
        // only after the application has presented, outside source.Present.
        drain->End();
        device->Flush();
        const auto start = Clock();
        for (;;) {
          const auto result = drain->GetData(nullptr, 0, 0);
          if (result == S_OK) break;
          Check(result == S_FALSE && Clock() - start < 3 * frequency.QuadPart, "writer drain");
          Sleep(1);
        }
      }
      if (benchmark) {
        Sleep(8);
        if (frame != count) continue;
      } else if (sink.sequence == before) {
        continue;
      }
      Check(sink.sequence != 0, "no GPU work");
      Wait(sink.imported.Get(), sink.sequence);
      if (benchmark) {
        sample("captured_before_readback");
      }
      if (!readback) {
        const auto desc = sink.shared->GetDesc();
        Check(desc.Width == size.width && desc.Height == size.height && desc.Format == format, "imported format");
        uint64_t bytes = 0;
        consumer->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
        constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
        const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes,
                                         .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
                                         .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        CheckHr(consumer->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&readback)), "readback");
      }
      CheckHr(allocator->Reset(), "allocator reset");
      CheckHr(list->Reset(allocator.Get(), nullptr), "list reset");
      const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                            .PlacedFootprint = layout};
      const D3D12_TEXTURE_COPY_LOCATION src{.pResource = sink.shared.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                            .SubresourceIndex = 0};
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
      CheckHr(list->Close(), "copy list");
      ID3D12CommandList* lists[] = {list.Get()};
      queue->ExecuteCommandLists(1, lists);
      CheckHr(queue->Signal(done.Get(), ++copies), "consumer signal");
      Wait(done.Get(), copies);
      draw(observed);
      void* mapped = nullptr;
      CheckHr(readback->Map(0, nullptr, &mapped), "map");
      for (UINT y = 0; y < size.height; ++y) {
        const auto* row = static_cast<const uint8_t*>(mapped) + y * layout.Footprint.RowPitch;
        Check(std::memcmp(row, pixels.data() + y * (row_pitch / 4), row_pitch) == 0, "source/readback mismatch");
      }
      constexpr D3D12_RANGE written{0, 0};
      readback->Unmap(0, &written);
    }
    Check(accepted > 0 && source.Stats().submitted == accepted, "no accepted frame");
    if (!benchmark) {
      // A checked GPU readback separates submissions. With no rendering
      // pressure, allow one pending capture and one deliberate rejection.
      Check(accepted + (route == Dx10Source::Route::EVENT_QUERY ? 2u : 1u) >= count, "unexpected capture gaps");
    }
    std::printf(" %ux%u format=%u samples=%u sent=%u/%u delayed=%u busy=%llu dropped=%llu", size.width, size.height,
                format, samples, accepted, count, delayed, source.Stats().busy, source.Stats().superseded);
    if (benchmark) {
      std::sort(costs.begin(), costs.end());
      std::printf(" hot_issue_us_p50=%.1f hot_issue_us_p95=%.1f samples=%zu",
                  costs[costs.size() / 2], costs[costs.size() * 95 / 100], costs.size());
    }
    std::puts("");
    device->OMSetRenderTargets(0, nullptr, nullptr);
    rtv.Reset();
    back_buffer.Reset();
    CheckHr(chain->ResizeBuffers(1, 640, 360, format, 0), "retained game back buffer");
  }
  source.Reset();
  Check(source.Stats().route == Dx10Source::Route::NONE && !source.Stats().submitted, "source reset");
}
}  // namespace

int main(int argc, char** argv) {
  const auto window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 0, 0, 640, 360,
                                      nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!window) return 2;
  try {
    const bool measure = (argc == 2 && std::strcmp(argv[1], "--measure") == 0);
    for (bool modern : {false, true}) {
      for (bool ten_one : {false, true}) {
        for (auto policy : {Dx10Source::Policy::AUTOMATIC, Dx10Source::Policy::RELAY}) {
          Exercise(window, modern, ten_one, policy, measure);
        }
      }
    }
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    DestroyWindow(window);
    return 1;
  }
  DestroyWindow(window);
  std::puts("PASS NATIVE_GPU D3D10 -> D3D11 -> D3D12");
}
