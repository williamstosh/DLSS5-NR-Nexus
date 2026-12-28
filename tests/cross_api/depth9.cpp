/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include "../../bridge/dx9.hpp"
#include <bridge_depth_sm3_ps.h>
#include <DirectXPackedVector.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>

namespace {
using Microsoft::WRL::ComPtr;
using namespace renodx::addons::dlss5::bridge;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line=%d expr=%s\n", __LINE__, #x); std::exit(1); } } while (false)
#define HR(x) do { auto res = (x); if (FAILED(res)) { std::fprintf(stderr, "FAIL line=%d hr=%08lx %s\n", __LINE__, res, #x); std::exit(1); } } while (false)

constexpr UINT WIDTH = 64, HEIGHT = 32, FRAMES = 6;
constexpr uint64_t ROUTE = 1234;
struct Candidate {
  ComPtr<IDirect3DTexture9> texture;
  uint64_t generation = 0;
  bool reversed = false;
  float min_depth = 0, max_depth = 1;
  std::optional<SceneCamera> camera;
  explicit operator bool() const { return texture && generation; }
};

void Cpu() {
  D3DSURFACE_DESC desc{depth9::internal::INTZ_FORMAT, D3DRTYPE_SURFACE, D3DUSAGE_DEPTHSTENCIL,
                       D3DPOOL_DEFAULT, D3DMULTISAMPLE_NONE, 0, WIDTH, HEIGHT};
  CHECK(depth9::internal::Supported(desc, WIDTH, HEIGHT));
  CHECK(!depth9::internal::Supported(desc, WIDTH - 1, HEIGHT));
  const auto reject = [&](auto edit) {
    auto bad = desc;
    edit(bad);
    CHECK(!depth9::internal::Supported(bad, WIDTH, HEIGHT));
  };
  reject([](auto& d) { d.Format = D3DFMT_D24S8; });
  reject([](auto& d) { d.MultiSampleType = D3DMULTISAMPLE_4_SAMPLES; });
  reject([](auto& d) { d.MultiSampleQuality = 1; });
  reject([](auto& d) { d.Usage |= D3DUSAGE_RESTRICTED_CONTENT; });
  reject([](auto& d) { d.Pool = D3DPOOL_SYSTEMMEM; });
  depth9::Plane plane;
  CHECK(!plane.Owns({}));
  CHECK(!depth9::Converter().Convert(nullptr, nullptr, plane, Candidate{}, false, __bridge_depth_sm3_ps).texture);
  DWORD shader = 0, end = 0;
  CHECK(__bridge_depth_sm3_ps.size() > 8);
  std::memcpy(&shader, __bridge_depth_sm3_ps.data(), 4);
  std::memcpy(&end, __bridge_depth_sm3_ps.data() + __bridge_depth_sm3_ps.size() - 4, 4);
  CHECK(shader == D3DPS_VERSION(3, 0) && end == D3DPS_END());
  std::printf("PASS CPU bits=%zu ps_3_0=%zu INTZ-guards\n", 8 * sizeof(void*), __bridge_depth_sm3_ps.size());
}

DWORD Marker(UINT index) { return 0xff134400 | index; }
bool Reversed(UINT index) { return (index & 1) == 0; }
bool WithDepth(UINT index) { return index != 3 && index != 6; }
float Value(UINT index, bool near_plane) { return (near_plane ? .75f : .25f) + index / 64.f; }

struct Sink {
  UINT sequence = 0, posted = 0;
  std::array<int64_t, FRAMES + 1> qpc{};

  static void Verify(ID3D11DeviceContext* ctx, ID3D11Texture2D* image, UINT index, bool is_depth) {
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    CHECK(desc.Width == WIDTH && desc.Height == HEIGHT && desc.SampleDesc.Count == 1);
    const auto format = index < 4 ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R32_FLOAT;
    CHECK(desc.Format == (is_depth ? format : DXGI_FORMAT_B8G8R8A8_UNORM));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = desc.MiscFlags = 0;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Texture2D> cpu;
    ctx->GetDevice(&device);
    HR(device->CreateTexture2D(&desc, nullptr, &cpu));
    ctx->CopyResource(cpu.Get(), image);
    // Blocking readback is confined to this independent test sink.
    D3D11_MAPPED_SUBRESOURCE mapped{};
    HR(ctx->Map(cpu.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    for (UINT y = 0; y < HEIGHT; ++y) {
      const auto* row = static_cast<const BYTE*>(mapped.pData) + y * mapped.RowPitch;
      for (UINT x = 0; x < WIDTH; ++x) {
        if (!is_depth) {
          CHECK(reinterpret_cast<const DWORD*>(row)[x] == Marker(index));
        } else {
          const auto value = format == DXGI_FORMAT_R16_FLOAT
              ? DirectX::PackedVector::XMConvertHalfToFloat(reinterpret_cast<const DirectX::PackedVector::HALF*>(row)[x])
              : reinterpret_cast<const float*>(row)[x];
          CHECK(std::abs(value - Value(index, y < HEIGHT / 2)) <= (index < 4 ? .0006f : .000002f));
        }
      }
    }
    ctx->Unmap(cpu.Get(), 0);
  }

  bool Submit12(ID3D12CommandQueue*, ID3D12Resource*, D3D12_RESOURCE_STATES, int64_t) { return false; }
  bool Submit11(ID3D11DeviceContext* ctx, ID3D11Texture2D* color, int64_t stamp) {
    ++posted;
    CHECK(posted <= sequence && qpc[posted] == stamp && !WithDepth(posted));
    Verify(ctx, color, posted, false);
    std::printf("COLOR seq=%u now=%u\n", posted, sequence);
    return true;
  }
  bool Submit9(ID3D11DeviceContext* ctx, ID3D11Texture2D* color, int64_t stamp, const depth9::Ready& depth) {
    ++posted;
    CHECK(posted <= sequence && WithDepth(posted) && stamp == qpc[posted]);
    CHECK(depth.sequence == posted && depth.source_qpc == stamp && depth.route_generation == ROUTE);
    CHECK(depth.generation == 10 + posted && depth.reversed == Reversed(posted));
    CHECK(depth.format == (posted < 4 ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R32_FLOAT));
    Verify(ctx, color, posted, false);
    Verify(ctx, depth.texture, posted, true);
    std::printf("PAIRED seq=%u now=%u format=%u reversed=%d\n", posted, sequence, static_cast<UINT>(depth.format), depth.reversed);
    return true;
  }
};

void Native(UINT vendor) {
  ComPtr<IDirect3D9Ex> api;
  HR(Direct3DCreate9Ex(D3D_SDK_VERSION, &api));
  UINT ordinal = 0;
  for (; ordinal < api->GetAdapterCount(); ++ordinal) {
    D3DADAPTER_IDENTIFIER9 id{};
    HR(api->GetAdapterIdentifier(ordinal, 0, &id));
    if (id.VendorId == vendor) {
      std::printf("HAL name=%s ordinal=%u driver=%08lx:%08lx\n", id.Description, ordinal,
                  id.DriverVersion.HighPart, id.DriverVersion.LowPart);
      break;
    }
  }
  CHECK(ordinal < api->GetAdapterCount());
  const auto hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"INTZ paired export", WS_POPUP, 0, 0,
                                     WIDTH, HEIGHT, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  CHECK(hwnd);
  const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> hidden(hwnd, &DestroyWindow);
  D3DPRESENT_PARAMETERS pp{};
  pp.Windowed = TRUE;
  pp.BackBufferWidth = WIDTH;
  pp.BackBufferHeight = HEIGHT;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = hwnd;
  pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
  ComPtr<IDirect3DDevice9Ex> device;
  HR(api->CreateDeviceEx(ordinal, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, nullptr, &device));
  ComPtr<IDirect3DSurface9> back, aux, ds;
  ComPtr<IDirect3DTexture9> texture;
  ComPtr<IDirect3DQuery9> event;
  HR(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back));
  HR(device->CreateRenderTarget(WIDTH, HEIGHT, pp.BackBufferFormat, D3DMULTISAMPLE_NONE, 0, FALSE, &aux, nullptr));
  HR(device->CreateTexture(WIDTH, HEIGHT, 1, D3DUSAGE_DEPTHSTENCIL, depth9::internal::INTZ_FORMAT,
                           D3DPOOL_DEFAULT, &texture, nullptr));
  HR(texture->GetSurfaceLevel(0, &ds));
  HR(device->SetDepthStencilSurface(ds.Get()));
  HR(device->SetRenderTarget(1, aux.Get()));
  HR(device->CreateQuery(D3DQUERYTYPE_EVENT, &event));
  HR(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
  HR(device->SetRenderState(D3DRS_FILLMODE, D3DFILL_WIREFRAME));
  HR(device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR));
  HR(device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 1));
  const D3DVIEWPORT9 partial{1, 2, WIDTH - 3, HEIGHT - 4, .125f, .875f};
  const D3DVIEWPORT9 full{0, 0, WIDTH, HEIGHT, 0, 1};
  Sink sink;
  Dx9Source source;
  for (UINT frame = 1; frame <= FRAMES; ++frame) {
    HR(device->BeginScene());
    HR(device->SetViewport(&full));
    const auto z = [&](bool near_plane) { return Reversed(frame) ? Value(frame, near_plane) : 1.f - Value(frame, near_plane); };
    HR(device->Clear(0, nullptr, D3DCLEAR_ZBUFFER | D3DCLEAR_TARGET, Marker(frame), z(false), 0));
    const D3DRECT top{0, 0, WIDTH, HEIGHT / 2};
    HR(device->Clear(1, &top, D3DCLEAR_ZBUFFER, 0, z(true), 0));
    HR(device->SetViewport(&partial));
    const auto begin = [&](Dx9Source::Path path, int64_t qpc) {
      CHECK(path == Dx9Source::Path::SHARED && qpc > 0);
      sink.sequence = frame;
      sink.qpc[frame] = qpc;
    };
    const auto capture = [&](IDirect3DDevice9* d, ID3D11Device* relay, depth9::Plane& plane) {
      Candidate candidate{.texture = texture, .generation = 10 + frame, .reversed = Reversed(frame)};
      if (frame == 3) candidate.generation = 0;
      if (frame == 6) candidate.min_depth = .25f;
      auto depth = source.Depth().Convert(d, relay, plane, candidate, frame >= 4, __bridge_depth_sm3_ps);
      HR(source.Depth().Error());
      CHECK((depth.texture != nullptr) == WithDepth(frame));
      depth.route_generation = ROUTE;
      depth.sequence = frame;
      return depth;
    };
    source.Present(back.Get(), &sink, begin, capture);
    HR(source.GetStatus().error);
    ComPtr<IDirect3DSurface9> check_rt, check_ds;
    ComPtr<IDirect3DBaseTexture9> sampler;
    DWORD filter{}, fill{}, fvf{}, coordinates{};
    D3DVIEWPORT9 actual{};
    HR(device->GetDepthStencilSurface(&check_ds));
    HR(device->GetRenderTarget(1, &check_rt));
    HR(device->GetViewport(&actual));
    HR(device->GetSamplerState(0, D3DSAMP_MAGFILTER, &filter));
    HR(device->GetTexture(0, &sampler));
    HR(device->GetRenderState(D3DRS_FILLMODE, &fill));
    HR(device->GetFVF(&fvf));
    HR(device->GetTextureStageState(0, D3DTSS_TEXCOORDINDEX, &coordinates));
    CHECK(check_ds == ds && check_rt == aux && !sampler && filter == D3DTEXF_LINEAR && fill == D3DFILL_WIREFRAME);
    CHECK(coordinates == 1 && fvf == (D3DFVF_XYZRHW | D3DFVF_DIFFUSE) && !std::memcmp(&actual, &partial, sizeof(partial)));
    HR(device->EndScene());
    HR(event->Issue(D3DISSUE_END));
    const auto limit = GetTickCount64() + 2000;
    while (true) {
      const auto result = event->GetData(nullptr, 0, D3DGETDATA_FLUSH);
      HR(result);
      if (result == S_OK) break;
      CHECK(GetTickCount64() < limit);
      Sleep(1);
    }
    // Defer the first collection until the next Present. The sink must see
    // the first frame's pixels, sequence, direction and source QPC.
    if (frame != 1) source.FinishPresent(&sink);
    CHECK(sink.posted == (frame == 1 ? 0 : frame));
  }
  CHECK(source.GetStatus().depth_captured == 4 && source.GetStatus().delayed == 1);
  source.Reset();
  HR(device->SetDepthStencilSurface(nullptr));
  HR(device->SetRenderTarget(1, nullptr));
  back.Reset();
  aux.Reset();
  ds.Reset();
  texture.Reset();
  event.Reset();
  HR(device->ResetEx(&pp, nullptr));
  std::puts("PASS NATIVE_GPU DX9Ex R16F/R32F deferred=1 paired=4 color_only=2 state=ok reset=ok");
}
}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(argc == 2);
  Cpu();
  const std::string_view mode = argv[1];
  if (mode == "cpu") return 0;
  CHECK(mode == "nvidia" || mode == "amd");
  Native(mode == "nvidia" ? 0x10de : 0x1002);
}
