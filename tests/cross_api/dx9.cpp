/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include "../../bridge/dx9.hpp"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using renodx::addons::dlss5::bridge::Dx9Source;
using Path = Dx9Source::Path;

#define CHECK(condition) do { if (!(condition)) { \
  std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
  std::exit(1); \
} } while (false)

void CheckHr(HRESULT hr, int line) {
  if (FAILED(hr)) {
    std::fprintf(stderr, "FAIL line %d: 0x%08lx\n", line, static_cast<unsigned long>(hr));
    std::exit(1);
  }
}
#define HR(call) CheckHr((call), __LINE__)

struct Pattern {
  int64_t start;
  uint64_t upper;
  uint64_t lower;
};

// Defer mapping beyond a full turn of the shared texture ring. A synchronous
// Map in Submit11 would hide an early reuse of a still-busy slot.
struct Pending {
  Pattern pattern{};
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D12Resource> buffer;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> done;
  UINT pitch = 0;
};

struct Sink {
  UINT width;
  UINT height;
  DXGI_FORMAT storage = DXGI_FORMAT_B8G8R8A8_UNORM;
  bool reject = false;
  int64_t last_qpc = 0;
  unsigned checked = 0;
  ComPtr<ID3D11Fence> ready;
  uint64_t signal = 0;
  uint64_t receipts = 0;
  std::vector<Pattern> inputs;
  std::deque<Pending> pending;

  Pending& Record(int64_t qpc) {
    CHECK(qpc > last_qpc);
    last_qpc = qpc;
    auto source = inputs.rbegin();
    while (source != inputs.rend() && source->start > qpc) {
      ++source;
    }
    CHECK(source != inputs.rend());
    auto& frame = pending.emplace_back();
    frame.pattern = *source;
    return frame;
  }

  bool Submit11(ID3D11DeviceContext* context, ID3D11Texture2D* color, int64_t qpc) {
    auto& frame = Record(qpc);
    frame.context = context;
    D3D11_TEXTURE2D_DESC desc{};
    color->GetDesc(&desc);
    CHECK(desc.Width == width && desc.Height == height && desc.Format == storage);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = desc.MiscFlags = 0;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!ready) {
      ComPtr<ID3D11Device5> modern;
      HR(device.As(&modern));
      HR(modern->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready)));
    }
    ComPtr<ID3D11DeviceContext4> immediate;
    HR(context->QueryInterface(IID_PPV_ARGS(&immediate)));
    HR(device->CreateTexture2D(&desc, nullptr, &frame.texture));
    context->CopyResource(frame.texture.Get(), color);
    HR(immediate->Signal(ready.Get(), ++signal));
    context->Flush();
    return !reject;
  }

  bool LastSignal11(ID3D11Fence** fence, uint64_t* value) {
    CHECK(!reject);
    if (signal % 4 == 0) return false;
    *value = signal;
    HR(ready.CopyTo(fence));
    ++receipts;
    return true;
  }

  bool Submit12(ID3D12CommandQueue* queue, ID3D12Resource* color, D3D12_RESOURCE_STATES state, int64_t qpc) {
    auto& frame = Record(qpc);
    const auto desc = color->GetDesc();
    CHECK(state == D3D12_RESOURCE_STATE_COMMON);
    CHECK(desc.Width == width && desc.Height == height && desc.Format == storage);
    ComPtr<ID3D12Device> device;
    HR(queue->GetDevice(IID_PPV_ARGS(&device)));
    HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)));
    HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frame.allocator.Get(), nullptr,
                                 IID_PPV_ARGS(&frame.list)));
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 size = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &size);
    frame.pitch = layout.Footprint.RowPitch;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC buffer{
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = size, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
        .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    };
    HR(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                       nullptr, IID_PPV_ARGS(&frame.buffer)));
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {color, 0, state, D3D12_RESOURCE_STATE_COPY_SOURCE};
    frame.list->ResourceBarrier(1, &barrier);
    const D3D12_TEXTURE_COPY_LOCATION src{
        .pResource = color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION dst{
        .pResource = frame.buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = layout};
    frame.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    barrier.Transition = {color, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, state};
    frame.list->ResourceBarrier(1, &barrier);
    HR(frame.list->Close());
    ID3D12CommandList* submitted = frame.list.Get();
    queue->ExecuteCommandLists(1, &submitted);
    HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&frame.done)));
    HR(queue->Signal(frame.done.Get(), 1));
    return !reject;
  }

  void Drain(size_t keep) {
    while (pending.size() > keep) {
      auto& frame = pending.front();
      void* data = nullptr;
      if (frame.texture) {
        D3D11_MAPPED_SUBRESOURCE mapping{};
        HR(frame.context->Map(frame.texture.Get(), 0, D3D11_MAP_READ, 0, &mapping));
        data = mapping.pData;
        frame.pitch = mapping.RowPitch;
      } else {
        const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        CHECK(event != nullptr);
        HR(frame.done->SetEventOnCompletion(1, event));
        CHECK(WaitForSingleObject(event, 5000) == WAIT_OBJECT_0 && frame.done->GetCompletedValue() == 1);
        CloseHandle(event);
        HR(frame.buffer->Map(0, nullptr, &data));
      }
      const bool fp16 = storage == DXGI_FORMAT_R16G16B16A16_FLOAT;
      CHECK(data != nullptr && frame.pitch >= width * (fp16 ? 8u : 4u));
      for (UINT y = 0; y < height; ++y) {
        const auto* row = static_cast<const uint8_t*>(data) + y * frame.pitch;
        const auto expected = (y < height / 3 ? frame.pattern.upper : frame.pattern.lower);
        for (UINT x = 0; x < width; ++x) {
          const uint64_t pixel = (fp16 ? reinterpret_cast<const uint64_t*>(row)[x]
                                       : reinterpret_cast<const uint32_t*>(row)[x]);
          if (pixel != expected) {
            std::fprintf(stderr, "frame=%u x=%u y=%u pixel=%016llx expected=%016llx\n", checked, x, y, pixel, expected);
            CHECK(false);
          }
        }
      }
      if (frame.texture) {
        frame.context->Unmap(frame.texture.Get(), 0);
      } else {
        frame.buffer->Unmap(0, nullptr);
      }
      pending.pop_front();
      ++checked;
    }
  }
};
}  // namespace

int main() {
  const auto hwnd = CreateWindowW(L"STATIC", L"DX9 native transport", WS_POPUP, 0, 0, 491, 283,
                                   nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  CHECK(hwnd != nullptr);
  std::printf("NATIVE_GPU DX9 source %s\n", (sizeof(void*) == 4 ? "x86" : "x64"));
  Dx9Source source;
  for (const auto route : {Path::READBACK, Path::SHARED, Path::ON12}) {
    ComPtr<IDirect3D9Ex> api_ex;
    ComPtr<IDirect3D9> api;
    if (route == Path::READBACK) {
      api.Attach(Direct3DCreate9(D3D_SDK_VERSION));
      CHECK(api != nullptr);
    } else {
      if (route == Path::ON12) {
        D3D9ON12_ARGS args{.Enable9On12 = TRUE};
        HR(Direct3DCreate9On12Ex(D3D_SDK_VERSION, &args, 1, &api_ex));
      } else {
        HR(Direct3DCreate9Ex(D3D_SDK_VERSION, &api_ex));
      }
      api = api_ex;
    }
    D3DADAPTER_IDENTIFIER9 adapter{};
    HR(api->GetAdapterIdentifier(0, 0, &adapter));
    ComPtr<IDirect3DDevice9Ex> device_ex;
    ComPtr<IDirect3DDevice9> device;
    for (const auto format : {D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_R5G6B5,
                              D3DFMT_A2B10G10R10, D3DFMT_A2R10G10B10, D3DFMT_A16B16G16R16F}) {
      // A high-precision render target tests bit layout and channel conversion
      // independently of the window's SDR swap chain and display signal.
      const bool fp16 = format == D3DFMT_A16B16G16R16F;
      const bool offscreen = fp16 || format == D3DFMT_A2B10G10R10 || format == D3DFMT_A2R10G10B10;
      D3DPRESENT_PARAMETERS pp{};
      pp.BackBufferWidth = (format == D3DFMT_X8R8G8B8 ? 377 : 491);
      pp.BackBufferHeight = (format == D3DFMT_X8R8G8B8 ? 259 : 283);
      pp.BackBufferFormat = (offscreen ? D3DFMT_A8R8G8B8 : format);
      pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
      pp.hDeviceWindow = hwnd;
      pp.Windowed = TRUE;
      pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
      if (format == D3DFMT_R5G6B5 && SUCCEEDED(api->CheckDeviceMultiSampleType(
            0, D3DDEVTYPE_HAL, format, TRUE, D3DMULTISAMPLE_2_SAMPLES, nullptr))) {
        pp.MultiSampleType = D3DMULTISAMPLE_2_SAMPLES;
      }
      if (device) {
        if (device_ex) {
          HR(device_ex->ResetEx(&pp, nullptr));
        } else {
          HR(device->Reset(&pp));
        }
      } else if (api_ex) {
        HR(api_ex->CreateDeviceEx(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, nullptr, &device_ex));
        device = device_ex;
      } else {
        HR(api->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device));
      }
      ComPtr<IDirect3DSurface9> swapchain_buffer;
      HR(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &swapchain_buffer));
      ComPtr<IDirect3DSurface9> back = swapchain_buffer;
      if (offscreen) {
        HR(device->CreateRenderTarget(313, 173, format, D3DMULTISAMPLE_NONE, 0, FALSE, &back, nullptr));
      }
      D3DSURFACE_DESC desc{};
      HR(back->GetDesc(&desc));
      CHECK(desc.Format == format);
      Sink sink{.width = desc.Width, .height = desc.Height};
      if (offscreen) {
        sink.storage = (fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R10G10B10A2_UNORM);
      }
      CHECK(!source.Present(nullptr, &sink));
      const bool limit = route == Path::SHARED && format == D3DFMT_A8R8G8B8;
      unsigned accepted = 0;
      unsigned rejected = 0;
      for (unsigned i = 0; i < 18; ++i) {
        const auto alpha = (format == D3DFMT_A8R8G8B8 ? 0x5a000000u : 0xff000000u);
        const auto rgb = (format == D3DFMT_R5G6B5 ? ((i & 1) ? 0x0000ff00u : 0x00ff0000u) : 0x00134a90u + i);
        const auto upper = (offscreen ? (i % 2 ? 0xffff0000u : 0xff0000ffu) : alpha | rgb);
        const auto lower = (offscreen ? upper ^ 0x00ff00ffu : alpha | (rgb ^ 0x00ffffffu));
        const D3DRECT stripe{0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height / 3)};
        if (offscreen) {
          HR(device->SetRenderTarget(0, back.Get()));
        }
        HR(device->BeginScene());
        HR(device->Clear(0, nullptr, D3DCLEAR_TARGET, lower, 1, 0));
        HR(device->Clear(1, &stripe, D3DCLEAR_TARGET, upper, 1, 0));
        LARGE_INTEGER begin{};
        QueryPerformanceCounter(&begin);
        if (offscreen) {
          const uint64_t red = (fp16 ? 0x3c00000000003c00ull : 0xc00003ffull);
          const uint64_t blue = (fp16 ? 0x3c003c0000000000ull : 0xfff00000ull);
          sink.inputs.push_back({begin.QuadPart, (i % 2 ? red : blue), (i % 2 ? blue : red)});
        } else {
          sink.inputs.push_back({begin.QuadPart, upper, lower});
        }
        sink.reject = (accepted >= (limit ? 5u : 2u) && rejected == 0);
        auto before = sink.pending.size();
        auto verify = [&](bool submitted) {
          HR(source.GetStatus().error);
          CHECK(source.GetStatus().path == route);
          CHECK(submitted == (sink.pending.size() > before && !sink.reject));
          if (submitted) {
            ++accepted;
          }
          if (sink.pending.size() > before && sink.reject) {
            ++rejected;
            sink.reject = false;
          }
          before = sink.pending.size();
        };
        verify(source.Present(back.Get(), &sink));
        HR(device->EndScene());
        if (offscreen) {
          HR(device->SetRenderTarget(0, swapchain_buffer.Get()));
        }
        if (i == 17 && format == D3DFMT_A8R8G8B8) {
          ComPtr<IDirect3DSurface9> original;
          HR(device->CreateOffscreenPlainSurface(desc.Width, desc.Height, format, D3DPOOL_SYSTEMMEM, &original, nullptr));
          HR(device->GetRenderTargetData(back.Get(), original.Get()));
          D3DLOCKED_RECT locked{};
          HR(original->LockRect(&locked, nullptr, D3DLOCK_READONLY));
          CHECK(*static_cast<const uint32_t*>(locked.pBits) == upper);
          const auto* last_row = static_cast<const uint8_t*>(locked.pBits) + locked.Pitch * (desc.Height - 1);
          CHECK(reinterpret_cast<const uint32_t*>(last_row)[desc.Width - 1] == lower);
          HR(original->UnlockRect());
        }
        HR(device->Present(nullptr, nullptr, nullptr, nullptr));
        // Enter and leave the pre-Present polling path while retaining the
        // real event queries, queue rejection and omitted callback coverage.
        if (limit && i < 10) Sleep(2);
        // A host can omit finish_present for a retry. The next Present must
        // still retire the previous capture with the original timestamp.
        if (i % 6 != 0) {
          verify(source.FinishPresent(&sink));
        }
        // There is no subsequent Present to retire a slow final query. Give
        // the test a bounded drain outside the simulated render callbacks.
        if (route == Path::SHARED && i == 17) {
          const auto& status = source.GetStatus();
          const auto deadline = GetTickCount64() + 250;
          while (accepted + rejected + status.superseded + status.no_free_slot < sink.inputs.size()) {
            CHECK(GetTickCount64() < deadline);
            Sleep(1);
            verify(source.FinishPresent(&sink));
          }
        }
        sink.Drain(3);
        if (route == Path::SHARED) {
          Sleep(4);
        }
      }
      sink.Drain(0);
      const auto& status = source.GetStatus();
      const uint64_t bytes = static_cast<uint64_t>(desc.Width) * desc.Height * (fp16 ? 8u : 4u) * sink.checked;
      CHECK(status.readback_bytes == (route == Path::READBACK ? bytes : 0));
      CHECK((status.readback_qpc > 0) == (route == Path::READBACK));
      CHECK(status.reused_signals == sink.receipts);
      CHECK((sink.receipts > 0) == (route == Path::SHARED));
      if (route == Path::SHARED) {
        CHECK(status.same_frame + status.delayed == accepted);
        CHECK(status.early_submitted <= status.early_attempts && status.early_submitted <= status.same_frame);
        if (limit) CHECK(status.early_attempts);
      }
      CHECK(rejected == 1 && accepted + rejected == sink.checked && accepted > 2);
      CHECK(sink.checked + status.superseded + status.no_free_slot == sink.inputs.size());
      std::printf("%s LUID=%08lx:%08lx route=%s surface=%s format=%d MS=%d %ux%u checked=%u accepted=%u rejected=%u "
                  "busy=%llu superseded=%llu reused=%llu same=%llu delayed=%llu early_attempts=%llu "
                  "early_submitted=%llu CPU_bytes=%llu\n",
                  adapter.Description, status.luid.HighPart,
                  status.luid.LowPart, (route == Path::READBACK ? "9" : (route == Path::SHARED ? "9Ex" : "9On12")),
                  (offscreen ? "offscreen" : "swapchain"), format, desc.MultiSampleType, desc.Width, desc.Height,
                  sink.checked, accepted, rejected,
                  status.no_free_slot, status.superseded, status.reused_signals, status.same_frame, status.delayed,
                  status.early_attempts, status.early_submitted, status.readback_bytes);
      source.Reset();
      CHECK(source.GetStatus().path == Path::NONE);
    }
  }
  CHECK(DestroyWindow(hwnd));
}
