/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include "../../bridge/dx9.hpp"
#include <bridge_depth_sm3_ps.h>
#include <DirectXPackedVector.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace {
using Microsoft::WRL::ComPtr;
using namespace renodx::addons::dlss5::bridge;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line=%d expr=%s\n", __LINE__, #x); std::exit(1); } } while (false)
#define HR(x) do { auto res = (x); if (FAILED(res)) { std::fprintf(stderr, "FAIL line=%d hr=%08lx %s\n", __LINE__, res, #x); std::exit(1); } } while (false)

constexpr UINT WIDTH = 64, HEIGHT = 32;
constexpr UINT SNAPSHOT = 7, STALE = 11, DROPPED = 12, LIVE = 13, FRAMES = LIVE;
constexpr uint64_t ROUTE = 1234;
struct Candidate {
  ComPtr<IDirect3DTexture9> texture;
  uint64_t generation = 0;
  bool reversed = false;
  float min_depth = 0, max_depth = 1;
  std::optional<SceneCamera> camera;
  uint64_t snapshot_ticket = 0;
  explicit operator bool() const { return (texture || snapshot_ticket) && generation; }
};

void CheckChoice() {
  struct Texture {
    const void* id;
    const void* Get() const { return id; }
    explicit operator bool() const { return id != nullptr; }
  };
  struct Input {
    Texture texture;
    uint64_t snapshot_ticket = 0;
    explicit operator bool() const { return texture || snapshot_ticket; }
  };
  struct Result { bool texture = false; };
  int saved = 0, other = 0;
  const Input copy{{nullptr}, 8}, direct{{&saved}}, alternate{{&other}};
  const auto choose = [&](Input source, Input graph, bool linked, bool fail_first, uint64_t ticket = 8) {
    std::string order;
    const auto result = depth9::internal::Choose(source, graph, linked, ticket, reinterpret_cast<uintptr_t>(&saved),
        [&](const Input&, bool from_graph) {
          order += from_graph ? 'G' : 'S';
          return Result{!fail_first || order.size() > 1};
        });
    CHECK(result.texture);
    return order;
  };
  CHECK(choose(copy, alternate, true, true) == "GS");
  CHECK(choose(direct, alternate, false, true) == "SG");
  CHECK(choose(copy, direct, true, false) == "S");
  CHECK(choose(copy, direct, true, false, 9) == "G");
  CHECK(choose(direct, direct, true, false) == "S");
}

void Cpu() {
  CheckChoice();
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
bool WithDepth(UINT index) { return index != 3 && index != 6 && index != STALE && index != DROPPED; }
bool FullPrecision(UINT index) { return index >= 4 && (index < SNAPSHOT || index >= SNAPSHOT + 2); }
float Value(UINT index, bool near_plane) { return (near_plane ? .75f : .25f) + index / 64.f; }

struct Sink {
  UINT sequence = 0, posted = 0;
  std::array<int64_t, FRAMES + 1> qpc{};

  struct Ticket { uint64_t generation, sequence; };
  Ticket GetSceneTicket(int64_t stamp) const {
    CHECK(stamp == qpc[sequence]);
    return {ROUTE, sequence};
  }

  static void Verify(ID3D11DeviceContext* ctx, ID3D11Texture2D* image, UINT index, bool is_depth, bool swap_rows = false) {
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    CHECK(desc.Width == WIDTH && desc.Height == HEIGHT && desc.SampleDesc.Count == 1);
    const auto format = FullPrecision(index) ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16_FLOAT;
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
          CHECK(std::abs(value - Value(index, (y < HEIGHT / 2) != swap_rows)) <= (FullPrecision(index) ? .000002f : .0006f));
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
  bool Submit9(ID3D11DeviceContext* ctx, ID3D11Texture2D* color, int64_t stamp, const depth9::Ready& depth,
               const legacy::Relay11& fields) {
    ++posted;
    CHECK(posted <= sequence && WithDepth(posted) && stamp == qpc[posted]);
    CHECK(depth.sequence == posted && depth.source_qpc == stamp && depth.route_generation == ROUTE);
    CHECK(depth.generation == 10 + posted && depth.reversed == Reversed(posted));
    CHECK(depth.before_clear == (posted >= SNAPSHOT && posted != LIVE));
    if (posted == SNAPSHOT || posted == SNAPSHOT + 1) {
      CHECK(depth.camera && depth.camera->projection[0] == static_cast<float>(posted));
    }
    if (posted == SNAPSHOT) {
      CHECK(depth.graph_key == 300 && fields.fields.alternate_depth.key == 300 && !fields.alternate_depth);
      CHECK(fields.normalized_depth && fields.fields.depth.key == 301 && fields.fields.depth.reversed != depth.reversed);
      CHECK(fields.depth && fields.depth != depth.texture);
      Verify(ctx, fields.depth, posted, true, true);
    }
    if (posted == SNAPSHOT + 2) {
      CHECK(fields.sequence == posted && fields.generation == ROUTE && fields.fields.linked_depth);
      CHECK(fields.depth && fields.depth != depth.texture && fields.fields.depth.format == DXGI_FORMAT_R32_FLOAT);
    }
    CHECK(depth.format == (FullPrecision(posted) ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16_FLOAT));
    Verify(ctx, color, posted, false);
    Verify(ctx, depth.texture, posted, true);
    std::printf("PAIRED seq=%u now=%u format=%u reversed=%d\n", posted, sequence, static_cast<UINT>(depth.format), depth.reversed);
    return true;
  }
};

// PURE devices cannot expose arbitrary numeric state. A following game
// draw checks what the device actually uses after the converter's UP draw.
struct PureDraw {
  static constexpr DWORD SWATCH = 0xff438ec6;
  static constexpr DWORD FVF = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;
  static constexpr RECT CLIP{6, 4, 48, 21};
  struct Vertex { float x, y, z, rhw; DWORD diffuse; float u, v; };

  ComPtr<IDirect3DTexture9> texture;
  ComPtr<IDirect3DVertexBuffer9> vertices;
  ComPtr<IDirect3DSurface9> pixels;

  void Prepare(IDirect3DDevice9* device) {
    HR(device->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture, nullptr));
    ComPtr<IDirect3DSurface9> fill;
    HR(texture->GetSurfaceLevel(0, &fill));
    HR(device->ColorFill(fill.Get(), nullptr, SWATCH));
    HR(device->CreateOffscreenPlainSurface(WIDTH, HEIGHT, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &pixels, nullptr));
    const float right = WIDTH - .5f, bottom = HEIGHT - .5f;
    const Vertex strip[] = {{-.5f, -.5f, .5f, 1, 0xffffffff, 0, 0}, {right, -.5f, .5f, 1, 0xffffffff, 1, 0},
                            {-.5f, bottom, .5f, 1, 0xffffffff, 0, 1}, {right, bottom, .5f, 1, 0xffffffff, 1, 1}};
    HR(device->CreateVertexBuffer(sizeof(strip), D3DUSAGE_WRITEONLY, FVF, D3DPOOL_DEFAULT, &vertices, nullptr));
    void* data = nullptr;
    HR(vertices->Lock(0, sizeof(strip), &data, 0));
    std::memcpy(data, strip, sizeof(strip));
    HR(vertices->Unlock());
    HR(device->SetTexture(0, texture.Get()));
    HR(device->SetFVF(FVF));
    HR(device->SetStreamSource(0, vertices.Get(), 0, sizeof(Vertex)));
    HR(device->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID));
    HR(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    HR(device->SetRenderState(D3DRS_ZENABLE, FALSE));
    HR(device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE));
    HR(device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0));
    HR(device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    HR(device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE));
  }

  static UINT Frequency(UINT frame) { return frame <= 2 ? (D3DSTREAMSOURCE_INDEXEDDATA | 2u) : 1u; }

  void CheckAndDraw(IDirect3DDevice9* device, UINT frame) const {
    ComPtr<IDirect3DBaseTexture9> actual_texture;
    ComPtr<IDirect3DVertexBuffer9> stream;
    UINT offset = 0, stride = 0, frequency = 0;
    HR(device->GetTexture(0, &actual_texture));
    HR(device->GetStreamSource(0, &stream, &offset, &stride));
    HR(device->GetStreamSourceFreq(0, &frequency));
    CHECK(actual_texture.Get() == texture.Get() && stream == vertices);
    CHECK(offset == 0 && stride == sizeof(Vertex) && frequency == Frequency(frame));
    // First test non-default stream frequency and MRT restoration. The
    // subsequent frames use a fixed-function draw without instancing or MRT.
    if (frame > 2) HR(device->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2));
  }

  void Verify(IDirect3DDevice9* device, IDirect3DSurface9* back, UINT frame) const {
    HR(device->GetRenderTargetData(back, pixels.Get()));
    D3DLOCKED_RECT locked{};
    HR(pixels->LockRect(&locked, nullptr, D3DLOCK_READONLY));
    for (LONG y = 0; y < static_cast<LONG>(HEIGHT); ++y) {
      const auto* row = reinterpret_cast<const DWORD*>(static_cast<const BYTE*>(locked.pBits) + y * locked.Pitch);
      for (LONG x = 0; x < static_cast<LONG>(WIDTH); ++x) {
        const bool inside = x >= CLIP.left && x < CLIP.right && y >= CLIP.top && y < CLIP.bottom;
        CHECK(row[x] == (inside ? SWATCH : Marker(frame)));
      }
    }
    HR(pixels->UnlockRect());
  }
};

void Native(UINT vendor, bool pure) {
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
  const DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING | (pure ? D3DCREATE_PUREDEVICE | D3DCREATE_FPU_PRESERVE : 0);
  HR(api->CreateDeviceEx(ordinal, D3DDEVTYPE_HAL, hwnd, flags, &pp, nullptr, &device));
  D3DDEVICE_CREATION_PARAMETERS creation{};
  HR(device->GetCreationParameters(&creation));
  CHECK(((creation.BehaviorFlags & D3DCREATE_PUREDEVICE) != 0) == pure);
  std::printf("DX9Ex creation_flags=%08lx pure=%d\n", creation.BehaviorFlags, pure);
  ComPtr<IDirect3DSurface9> back, aux, ds;
  ComPtr<IDirect3DTexture9> texture, raw, second_intz;
  ComPtr<IDirect3DSurface9> other_ds;
  ComPtr<IDirect3DQuery9> event;
  HR(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back));
  HR(device->CreateRenderTarget(WIDTH, HEIGHT, pp.BackBufferFormat, D3DMULTISAMPLE_NONE, 0, FALSE, &aux, nullptr));
  HR(device->CreateTexture(WIDTH, HEIGHT, 1, D3DUSAGE_DEPTHSTENCIL, depth9::internal::INTZ_FORMAT,
                           D3DPOOL_DEFAULT, &texture, nullptr));
  HR(texture->GetSurfaceLevel(0, &ds));
  HR(device->CreateTexture(WIDTH, HEIGHT, 1, D3DUSAGE_DEPTHSTENCIL, depth9::internal::INTZ_FORMAT,
                           D3DPOOL_DEFAULT, &second_intz, nullptr));
  HR(second_intz->GetSurfaceLevel(0, &other_ds));
  HR(device->CreateTexture(WIDTH, HEIGHT, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &raw, nullptr));
  HR(device->SetDepthStencilSurface(ds.Get()));
  HR(device->SetRenderTarget(1, aux.Get()));
  HR(device->CreateQuery(D3DQUERYTYPE_EVENT, &event));
  HR(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
  HR(device->SetRenderState(D3DRS_FILLMODE, D3DFILL_WIREFRAME));
  HR(device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR));
  HR(device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 1));
  const D3DVIEWPORT9 partial{1, 2, WIDTH - 3, HEIGHT - 4, .125f, .875f};
  const D3DVIEWPORT9 full{0, 0, WIDTH, HEIGHT, 0, 1};
  PureDraw probe;
  if (pure) probe.Prepare(device.Get());
  Sink sink;
  Dx9Source source;
  for (UINT frame = 1; frame <= FRAMES; ++frame) {
    HR(device->BeginScene());
    if (pure) {
      if (frame == 3) HR(device->SetRenderTarget(1, nullptr));
      HR(device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE));
      HR(device->SetStreamSourceFreq(0, PureDraw::Frequency(frame)));
    }
    HR(device->SetViewport(&full));
    const auto z = [&](bool near_plane) { return Reversed(frame) ? Value(frame, near_plane) : 1.f - Value(frame, near_plane); };
    HR(device->Clear(0, nullptr, D3DCLEAR_ZBUFFER | D3DCLEAR_TARGET, Marker(frame), z(false), 0));
    const D3DRECT top{0, 0, WIDTH, HEIGHT / 2};
    if (frame != LIVE) HR(device->Clear(1, &top, D3DCLEAR_ZBUFFER, 0, z(true), 0));
    const uint64_t ticket = 1000 + frame;
    if (frame >= SNAPSHOT) {
      // Capture the old segment inside the application's open scene. The
      // actual depth bound at Present will have different contents.
      auto& converter = source.Depth();
      const bool saved = converter.Capture(device.Get(), texture.Get(), Reversed(frame), ticket,
                                           FullPrecision(frame), __bridge_depth_sm3_ps);
      HR(converter.Error());
      CHECK(saved);
      ComPtr<IDirect3DSurface9> current, current_depth;
      HR(device->GetDepthStencilSurface(&current_depth));
      HR(device->GetRenderTarget(0, &current));
      D3DVIEWPORT9 view{};
      HR(device->GetViewport(&view));
      CHECK(current == back && current_depth == ds && !std::memcmp(&view, &full, sizeof(full)));
      if (frame == LIVE) {
        HR(device->Clear(1, &top, D3DCLEAR_ZBUFFER, 0, z(true), 0));
      } else {
        HR(device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, Reversed(frame) ? 0.f : 1.f, 0));
        if (frame == DROPPED) converter.DropSnapshot();
      }
    }
    if (frame == SNAPSHOT) {
      // Opposite raw Z direction and opposite row values to expose swaps.
      HR(device->SetDepthStencilSurface(other_ds.Get()));
      HR(device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.f - z(true), 0));
      HR(device->Clear(1, &top, D3DCLEAR_ZBUFFER, 0, 1.f - z(false), 0));
      HR(device->SetDepthStencilSurface(ds.Get()));
    }
    HR(device->SetViewport(&partial));
    if (pure) {
      HR(device->SetScissorRect(&PureDraw::CLIP));
      HR(device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE));
    }
    const auto begin = [&](Dx9Source::Path path, int64_t qpc) {
      CHECK(path == Dx9Source::Path::SHARED && qpc > 0);
      sink.sequence = frame;
      sink.qpc[frame] = qpc;
    };
    const auto capture = [&](IDirect3DDevice9* d, ID3D11Device* relay, depth9::Plane& plane, depth9::Alternate& spare) {
      Candidate candidate{.texture = texture, .generation = 10 + frame, .reversed = Reversed(frame)};
      if (frame == 3) candidate.generation = 0;
      if (frame == 6) candidate.min_depth = .25f;
      if (frame >= SNAPSHOT) {
        candidate.snapshot_ticket = frame == STALE ? ticket - 1 : ticket;
        if (frame != LIVE) candidate.texture.Reset();
      }
      Candidate graph, other;
      if (frame == SNAPSHOT || frame == SNAPSHOT + 1) {
        candidate.camera.emplace().projection[0] = static_cast<float>(frame);
        if (frame == SNAPSHOT) {
          graph = {.texture = second_intz, .generation = 301, .reversed = !Reversed(frame)};
          other = {.texture = texture, .generation = 300, .reversed = Reversed(frame)};
        } else {
          // Force Normalize to refuse a distinct, non-INTZ graph candidate.
          graph = {.texture = raw, .generation = 300, .reversed = !Reversed(frame)};
        }
      } else if (frame == 2) {
        graph = std::exchange(candidate, {});
      }
      auto depth = source.Depth().Convert(d, relay, plane, candidate, FullPrecision(frame),
                                          __bridge_depth_sm3_ps, graph, true, other, &spare);
      if (frame >= SNAPSHOT) {
        candidate.texture.Reset();
        candidate.snapshot_ticket = ticket;
        CHECK(!source.Depth().Convert(d, relay, plane, candidate, FullPrecision(frame), __bridge_depth_sm3_ps).texture);
      }
      HR(source.Depth().Error());
      CHECK((depth.texture != nullptr) == WithDepth(frame));
      depth.route_generation = ROUTE;
      depth.sequence = frame;
      return depth;
    };
    legacy::Frame fields;
    if (frame == SNAPSHOT) {
      fields.depth = {.handle = reinterpret_cast<uintptr_t>(second_intz.Get()), .key = 301, .width = WIDTH, .height = HEIGHT,
                      .reversed = !Reversed(frame), .reversed_known = true};
      fields.alternate_depth = {.handle = reinterpret_cast<uintptr_t>(texture.Get()), .key = 300,
                                .width = WIDTH, .height = HEIGHT, .reversed = Reversed(frame), .reversed_known = true};
      fields.linked_depth = true;
    }
    if (frame == SNAPSHOT + 2) {
      fields.depth = {.handle = reinterpret_cast<uintptr_t>(raw.Get()), .key = 77, .width = WIDTH, .height = HEIGHT,
                      .format = DXGI_FORMAT_R32_FLOAT};
      fields.linked_depth = true;
    }
    if (frame == 2) HR(device->SetDepthStencilSurface(nullptr));
    source.Present(back.Get(), &sink, begin, capture, fields);
    if (frame == 2) {
      ComPtr<IDirect3DSurface9> bound;
      const auto current = device->GetDepthStencilSurface(&bound);
      CHECK((current == D3DERR_NOTFOUND || SUCCEEDED(current)) && !bound);
      HR(device->SetDepthStencilSurface(ds.Get()));
    }
    HR(source.GetStatus().error);
    if (pure) {
      ComPtr<IDirect3DSurface9> color, depth, second;
      D3DVIEWPORT9 viewport{};
      HR(device->GetDepthStencilSurface(&depth));
      HR(device->GetRenderTarget(0, &color));
      HR(device->GetViewport(&viewport));
      CHECK(color == back && depth == ds && !std::memcmp(&viewport, &partial, sizeof(partial)));
      if (frame <= 2) {
        HR(device->GetRenderTarget(1, &second));
        CHECK(second == aux);
      }
      probe.CheckAndDraw(device.Get(), frame);
    } else {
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
    }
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
    if (pure && frame > 2) probe.Verify(device.Get(), back.Get(), frame);
    // Defer the first collection until the next Present. The sink must see
    // the first frame's pixels, sequence, direction and source QPC.
    if (frame != 1) source.FinishPresent(&sink);
    CHECK(sink.posted == (frame == 1 ? 0 : frame));
  }
  CHECK(source.GetStatus().depth_captured == 9 && source.GetStatus().delayed == 1);
  source.Reset();
  if (pure) {
    HR(device->SetTexture(0, nullptr));
    HR(device->SetStreamSource(0, nullptr, 0, 0));
    probe = {};
  }
  HR(device->SetDepthStencilSurface(nullptr));
  HR(device->SetRenderTarget(1, nullptr));
  back.Reset();
  aux.Reset();
  ds.Reset();
  other_ds.Reset();
  second_intz.Reset();
  raw.Reset();
  texture.Reset();
  event.Reset();
  HR(device->ResetEx(&pp, nullptr));
  std::puts(pure ? "PASS NATIVE_GPU DX9Ex PURE R16F/R32F paired=9 stream=ok texture=ok scissor=ok draw=ok reset=ok"
                 : "PASS NATIVE_GPU DX9Ex R16F/R32F deferred=1 paired=9 color_only=4 state=ok reset=ok");
  std::puts("PASS NATIVE_GPU DX9Ex pre-clear paired=4 stale=ignored dropped=ignored live=preferred");
}
}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(argc == 2);
  Cpu();
  const std::string_view mode = argv[1];
  if (mode == "cpu") return 0;
  CHECK(mode == "nvidia" || mode == "amd");
  const UINT vendor = mode == "nvidia" ? 0x10de : 0x1002;
  Native(vendor, false);
  Native(vendor, true);
}
