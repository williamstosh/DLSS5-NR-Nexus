/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include "../bridge/dx9.hpp"
#include "../bridge/scene_legacy_layers.hpp"

#pragma comment(lib, "opengl32.lib")
#pragma warning(push)
#pragma warning(disable : 4100)
#include "vulkan_test_api_stubs.hpp"
#pragma warning(pop)

#include <DirectXPackedVector.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

namespace {
using Microsoft::WRL::ComPtr;
using namespace renodx::addons::dlss5::bridge;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line=%d expr=%s\n", __LINE__, #x); std::exit(1); } } while (false)
#define HR(x) do { auto hr_ = (x); if (FAILED(hr_)) { std::fprintf(stderr, "FAIL line=%d hr=%08lx %s\n", __LINE__, hr_, #x); std::exit(1); } } while (false)

constexpr UINT WIDTH = 64, HEIGHT = 32;
constexpr UINT FRAMES = 6, OFF = 5;
constexpr uint64_t ROUTE = 41;
constexpr DWORD Color(UINT frame) { return 0xff22ae00 | frame; }
constexpr DWORD Layer(UINT frame) { return 0xff33bf00 | frame; }

legacy::Image Image(IDirect3DResource9* source, UINT key) {
  return {.handle = reinterpret_cast<uintptr_t>(source), .key = key, .width = WIDTH, .height = HEIGHT};
}

template <typename Pixel>
void CheckPixels(ID3D11DeviceContext* context, ID3D11Texture2D* image, DXGI_FORMAT format,
                 UINT width, UINT height, Pixel pixel) {
  CHECK(image);
  D3D11_TEXTURE2D_DESC desc{};
  image->GetDesc(&desc);
  CHECK(desc.Format == format && desc.Width >= width && desc.Height >= height && desc.SampleDesc.Count == 1);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.BindFlags = desc.MiscFlags = 0;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11Texture2D> cpu;
  context->GetDevice(&device);
  HR(device->CreateTexture2D(&desc, nullptr, &cpu));
  context->CopyResource(cpu.Get(), image);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  HR(context->Map(cpu.Get(), 0, D3D11_MAP_READ, 0, &mapped));
  for (UINT y = 0; y < height; ++y) {
    const auto* row = static_cast<const BYTE*>(mapped.pData) + y * mapped.RowPitch;
    for (UINT x = 0; x < width; ++x) {
      const auto expected = pixel(x, y);
      CHECK(!std::memcmp(row + x * sizeof(expected), &expected, sizeof(expected)));
    }
  }
  context->Unmap(cpu.Get(), 0);
}

template <typename Pixel>
void Upload(IDirect3DDevice9* device, IDirect3DSurface9* image, D3DFORMAT format, Pixel pixel) {
  ComPtr<IDirect3DSurface9> cpu;
  HR(device->CreateOffscreenPlainSurface(WIDTH, HEIGHT, format, D3DPOOL_SYSTEMMEM, &cpu, nullptr));
  D3DLOCKED_RECT locked{};
  HR(cpu->LockRect(&locked, nullptr, 0));
  for (UINT y = 0; y < HEIGHT; ++y) {
    auto* row = static_cast<BYTE*>(locked.pBits) + y * locked.Pitch;
    for (UINT x = 0; x < WIDTH; ++x) {
      const auto value = pixel(x, y);
      std::memcpy(row + x * sizeof(value), &value, sizeof(value));
    }
  }
  HR(cpu->UnlockRect());
  HR(device->UpdateSurface(cpu.Get(), nullptr, image, nullptr));
}

auto HalfMotion(UINT x, UINT y) {
  using DirectX::PackedVector::XMConvertFloatToHalf;
  return std::array{XMConvertFloatToHalf((x + 1.f) / 64.f), XMConvertFloatToHalf(-(y + 1.f) / 32.f)};
}
auto FloatMotion(UINT x, UINT y) { return std::array{(x + .125f) / 64.f, -(y + .375f) / 32.f}; }
float Depth(UINT x, UINT y) { return (x + y * .25f) / 128.f; }

struct Sink {
  UINT current = 0, posted = 0;
  std::array<int64_t, FRAMES + 1> qpc{};

  struct Ticket { uint64_t generation = 0, sequence = 0; };
  Ticket GetSceneTicket(int64_t stamp) const {
    CHECK(stamp == qpc[current]);
    return current == OFF ? Ticket{} : Ticket{ROUTE, current};
  }

  bool Submit12(ID3D12CommandQueue*, ID3D12Resource*, D3D12_RESOURCE_STATES, int64_t) { return false; }

  bool Submit11(ID3D11DeviceContext* ctx, ID3D11Texture2D* color, int64_t stamp) {
    ++posted;
    CHECK(posted == OFF && qpc[posted] == stamp);
    CheckPixels(ctx, color, DXGI_FORMAT_B8G8R8A8_UNORM, WIDTH, HEIGHT, [&](UINT, UINT) { return Color(posted); });
    return true;
  }

  bool Submit9(ID3D11DeviceContext* ctx, ID3D11Texture2D* color, int64_t stamp,
               const depth9::Ready& converted, const legacy::Relay11& planes) {
    ++posted;
    CHECK(posted != OFF && posted <= current && qpc[posted] == stamp);
    CHECK(planes.sequence == posted && planes.generation == ROUTE && !converted.texture);
    const auto& fields = planes.fields;
    CHECK(fields.reference == posted - 1 && fields.jitter_known && fields.jitter[1] == -.125f * posted);
    CHECK(fields.camera.world_to_clip[15] == posted && !fields.motion.handle && !fields.before_ui.handle);
    CheckPixels(ctx, color, DXGI_FORMAT_B8G8R8A8_UNORM, WIDTH, HEIGHT, [&](UINT, UINT) { return Color(posted); });
    CHECK(fields.jitter_declared == (posted == 1) && fields.jitter_mixed == (posted == 3) && fields.reset == (posted == 6));
    if (posted == 1 || posted == 3) {
      CHECK(fields.alternate_motion.key == 401 && !fields.alternate_motion.handle);
      CheckPixels(ctx, planes.alternate_motion, DXGI_FORMAT_R32G32_FLOAT, WIDTH, HEIGHT, FloatMotion);
    } else {
      CHECK(!planes.alternate_motion);
    }
    if (posted == 2) {
      CHECK(fields.alternate_depth.key == 402 && fields.alternate_depth.reversed_known
            && fields.alternate_depth.reversed && !planes.alternate_normalized_depth);
      CheckPixels(ctx, planes.alternate_depth, DXGI_FORMAT_R32_FLOAT, WIDTH, HEIGHT,
                  [](UINT x, UINT y) { return 1.f - Depth(x, y); });
    } else {
      CHECK(!planes.alternate_depth);
    }
    if (posted == 1 || posted == 6) {
      CHECK(fields.motion.key == 100 + posted && !fields.motion.x && !fields.motion.y);
      CHECK(fields.motion.width == 24 && fields.motion.height == 12 && fields.motion.format == DXGI_FORMAT_R16G16_FLOAT);
      CheckPixels(ctx, planes.motion, fields.motion.format, 24, 12, [](UINT x, UINT y) { return HalfMotion(x + 3, y + 2); });
    } else if (posted == 2) {
      CheckPixels(ctx, planes.motion, DXGI_FORMAT_R32G32_FLOAT, WIDTH, HEIGHT, FloatMotion);
    } else {
      CHECK(!planes.motion);
    }
    if (posted == 2 || posted == 3) {
      CHECK(fields.depth.reversed_known && !fields.depth.reversed && !planes.normalized_depth);
      CheckPixels(ctx, planes.depth, DXGI_FORMAT_R32_FLOAT, WIDTH, HEIGHT, Depth);
    } else {
      CHECK(!planes.depth);
    }
    if (posted == 1 || posted == 3) {
      CheckPixels(ctx, planes.before_ui, DXGI_FORMAT_B8G8R8A8_UNORM, WIDTH, HEIGHT, [&](UINT, UINT) { return Layer(posted); });
    } else {
      CHECK(!planes.before_ui);
    }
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
  const auto hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"DX9Ex scene relay", WS_POPUP, 0, 0,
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
  {
    Dx9Source source;
    Sink sink;
    ComPtr<IDirect3DSurface9> back, layer, rg16, rg32, depth, inverted;
    ComPtr<IDirect3DTexture9> texture;
    ComPtr<IDirect3DQuery9> event;
    HR(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back));
    HR(device->CreateQuery(D3DQUERYTYPE_EVENT, &event));
    HR(device->CreateTexture(WIDTH, HEIGHT, 1, D3DUSAGE_RENDERTARGET, D3DFMT_G16R16F, D3DPOOL_DEFAULT, &texture, nullptr));
    HR(texture->GetSurfaceLevel(0, &rg16));
    const auto target = [&](D3DFORMAT format, IDirect3DSurface9** surface) {
      HR(device->CreateRenderTarget(WIDTH, HEIGHT, format, D3DMULTISAMPLE_NONE, 0, FALSE, surface, nullptr));
    };
    ComPtr<IDirect3DTexture9> picture;
    HR(device->CreateTexture(WIDTH, HEIGHT, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                             D3DPOOL_DEFAULT, &picture, nullptr));
    HR(picture->GetSurfaceLevel(0, &layer));
    struct Adapter final : nr::test::vk::DeviceApiStubs {
      IDirect3DDevice9* d = nullptr;
      uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(d); }
      reshade::api::device_api get_api() const override { return reshade::api::device_api::d3d9; }
    } adapter;
    adapter.d = device.Get();
    struct Commands final : nr::test::vk::CommandListApiStubs {
      IDirect3DDevice9* d = nullptr;
      UINT replays = 0;
      void draw(uint32_t count, uint32_t instances, uint32_t first, uint32_t start) override {
        CHECK(count == 4 && instances == 1 && first == 1 && !start);
        ++replays;
        HR(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, first, count - 2));
      }
    } list;
    list.d = device.Get();
    const legacy::Surface offscreen{.resource = {reinterpret_cast<uintptr_t>(picture.Get())}, .id = 300,
                                    .format = reshade::api::format::b8g8r8a8_unorm, .width = WIDTH, .height = HEIGHT};
    ComPtr<IDirect3DSurface9> small_layer;
    HR(device->CreateRenderTarget(WIDTH / 2, HEIGHT / 2, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE,
                                  0, FALSE, &small_layer, nullptr));
    const legacy::Surface half_size{.resource = {reinterpret_cast<uintptr_t>(small_layer.Get())}, .id = 302,
                                .format = offscreen.format, .width = WIDTH / 2, .height = HEIGHT / 2};
    auto display = offscreen;
    display.resource.handle = reinterpret_cast<uintptr_t>(back.Get());
    display.id = 301;
    legacy::Layers layers;
    layers.Open(&adapter, display.resource, WIDTH, HEIGHT, true);
    layers.Transfer(display, half_size, true);
    layers.Transfer(display, offscreen, true);
    layers.Take(display.resource);
    struct Vertex { float x, y, z, w, u, v; };
    const Vertex vertices[]{{}, {-.5f, -.5f, 0, 1, 0, 0}, {WIDTH - .5f, -.5f, 0, 1, 1, 0},
                            {-.5f, HEIGHT - .5f, 0, 1, 0, 1}, {WIDTH - .5f, HEIGHT - .5f, 0, 1, 1, 1}};
    ComPtr<IDirect3DVertexBuffer9> positions;
    constexpr DWORD FVF = D3DFVF_XYZRHW | D3DFVF_TEX1;
    HR(device->CreateVertexBuffer(sizeof(vertices), D3DUSAGE_WRITEONLY, FVF, D3DPOOL_DEFAULT, &positions, nullptr));
    void* data = nullptr;
    HR(positions->Lock(0, sizeof(vertices), &data, 0));
    std::memcpy(data, vertices, sizeof(vertices));
    HR(positions->Unlock());
    target(D3DFMT_G32R32F, &rg32);
    target(D3DFMT_R32F, &depth);
    target(D3DFMT_R32F, &inverted);
    Upload(device.Get(), inverted.Get(), D3DFMT_R32F, [](UINT x, UINT y) { return 1.f - Depth(x, y); });
    Upload(device.Get(), rg32.Get(), D3DFMT_G32R32F, FloatMotion);
    Upload(device.Get(), depth.Get(), D3DFMT_R32F, Depth);
    for (UINT frame = 1; frame <= FRAMES; ++frame) {
      legacy::Frame fields{};
      fields.width = WIDTH;
      fields.height = HEIGHT;
      fields.reference = frame - 1;
      fields.jitter_known = true;
      fields.jitter[1] = -.125f * frame;
      fields.camera.world_to_clip[15] = frame;
      if (frame == 1 || frame == 6 || frame == OFF) {
        Upload(device.Get(), rg16.Get(), D3DFMT_G16R16F, HalfMotion);
        fields.motion = frame == 1 ? Image(texture.Get(), 101) : Image(rg16.Get(), 100 + frame);
        fields.motion.x = 3;
        fields.motion.y = 2;
        fields.motion.width = 24;
        fields.motion.height = 12;
      }
      if (frame == 2 || frame == 3) {
        fields.motion = Image(frame == 2 ? rg32.Get() : layer.Get(), 100 + frame);
        fields.depth = Image(depth.Get(), 200);
        fields.depth.reversed_known = true;
      }
      if (frame == 1 || frame == 3) {
        fields.alternate_motion = Image(rg32.Get(), 401);
      }
      if (frame == 2) {
        fields.alternate_motion = fields.motion;
        fields.alternate_depth = Image(inverted.Get(), 402);
        fields.alternate_depth.reversed = fields.alternate_depth.reversed_known = true;
      }
      if (frame == 3) fields.alternate_depth = fields.depth;
      fields.jitter_declared = frame == 1;
      fields.jitter_mixed = frame == 3;
      fields.reset = frame == 6;
      HR(device->ColorFill(layer.Get(), nullptr, Layer(frame)));
      HR(device->ColorFill(back.Get(), nullptr, Color(frame)));
      HR(device->BeginScene());
      if (frame == 1 || frame == 3) {
        layers.Open(&adapter, display.resource, WIDTH, HEIGHT, true);
        const auto& scene = (frame == 1 ? half_size : offscreen);
        auto* target_surface = (frame == 1 ? small_layer.Get() : layer.Get());
        if (frame == 1) HR(device->ColorFill(target_surface, nullptr, Layer(frame)));
        layers.Transfer(scene, {}, true);
        HR(device->SetRenderTarget(0, target_surface));
        legacy::Draw draw{.list = &list, .vertices = 6, .instances = 1, .blend = true,
                          .viewport = {0, 0, float(scene.width), float(scene.height)}, .colors = {&scene, 1},
                          .blend_known = true, .dst = reshade::api::blend_factor::one_minus_source_alpha,
                          .factors_known = true, .mask_known = true};
        layers.OnDraw(draw);
        HR(device->ColorFill(target_surface, nullptr, Color(frame)));
        HR(device->SetRenderTarget(0, back.Get()));
        if (frame == 1) {
          layers.Transfer(display, scene, true, reshade::api::filter_mode::min_mag_mip_linear);
          HR(device->StretchRect(target_surface, nullptr, back.Get(), nullptr, D3DTEXF_LINEAR));
        } else {
          HR(device->SetFVF(FVF));
          HR(device->SetStreamSource(0, positions.Get(), 0, sizeof(Vertex)));
          HR(device->SetTexture(0, picture.Get()));
          HR(device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
          HR(device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE));
          HR(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
          draw.first = 1;
          draw.vertices = 4;
          draw.blend = false;
          draw.colors = {&display, 1};
          draw.reads = {&offscreen, 1};
          const RECT scissor{1, 1, WIDTH - 1, HEIGHT - 1};
          HR(device->SetScissorRect(&scissor));
          layers.OnDraw(draw);
          CHECK(list.replays == 1);
          RECT restored{};
          HR(device->GetScissorRect(&restored));
          CHECK(EqualRect(&scissor, &restored));
          HR(device->DrawPrimitive(D3DPT_TRIANGLESTRIP, 1, 2));
          HR(device->SetTexture(0, nullptr));
          HR(device->SetStreamSource(0, nullptr, 0, 0));
        }
        fields.before_ui = layers.Take(display.resource, &fields.nothing_over);
        CHECK(fields.before_ui && !fields.nothing_over);
      }
      source.Present(back.Get(), &sink, [&](Dx9Source::Path path, int64_t stamp) {
        CHECK(path == Dx9Source::Path::SHARED);
        sink.current = frame;
        sink.qpc[frame] = stamp;
      }, nullptr, fields);
      HR(device->EndScene());
      HR(source.GetStatus().error);
      // Reuse game textures before collecting the delayed first capture.
      if (frame == 1) Upload(device.Get(), rg16.Get(), D3DFMT_G16R16F, [](UINT, UINT) { return 0u; });
      HR(event->Issue(D3DISSUE_END));
      const auto limit = GetTickCount64() + 2000;
      while (true) {
        const auto result = event->GetData(nullptr, 0, D3DGETDATA_FLUSH);
        HR(result);
        if (result == S_OK) break;
        CHECK(GetTickCount64() < limit);
        Sleep(1);
      }
      if (frame != 1) source.FinishPresent(&sink);
      CHECK(sink.posted == (frame == 1 ? 0 : frame));
    }
    CHECK(source.GetStatus().delayed == 1);
  }
  HR(device->ResetEx(&pp, nullptr));
  std::puts("PASS NATIVE_GPU DX9Ex motion=RG16F,RG32F crop=ok deferred=1 depth=R32F hudless=ok camera=ok off=ok reset=ok");
}
}  // namespace

int main(int argc, char** argv) {
  CHECK(argc == 2);
  const std::string_view mode = argv[1];
  CHECK(mode == "nvidia" || mode == "amd");
  Native(mode == "nvidia" ? 0x10de : 0x1002);
}
