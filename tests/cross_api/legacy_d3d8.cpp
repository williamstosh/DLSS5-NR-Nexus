/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <wrl/client.h>

// MinGW-w64's public D3D8 declarations use these two Windows ABI spellings.
using WINBOOL = BOOL;
#define __MSABI_LONG(value) value##L
#include <d3d8.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <string_view>

#include "legacy_runtime.hpp"
#include "legacy_source.hpp"

namespace {
using namespace nr::test::source;
using Microsoft::WRL::ComPtr;

static_assert(D3D_SDK_VERSION == 220);
constexpr UINT SDK_80 = 120;  // DirectX 8.0 callers predate the 8.1 SDK headers.
constexpr uint32_t NEVER = UINT32_MAX;

struct Options : LegacyOptions {
  std::wstring_view api = L"dx8", runtime = L"auto";
  Size resize{960, 540};
  uint32_t resize_at = NEVER;
  bool perspective = false, cpu = false;

  Options(int argc, wchar_t** argv) {
    for (int i = 1; i < argc; ++i) {
      const std::wstring_view option(argv[i]);
      const auto next = [&] {
        Check(++i < argc && *argv[i], "missing argument");
        return argv[i];
      };
      const auto number = [&](uint32_t minimum = 1, uint32_t maximum = 0xffffff) {
        const auto* start = next();
        wchar_t* end = nullptr;
        const auto value = std::wcstoul(start, &end, 10);
        Check(*start >= L'0' && *start <= L'9' && !*end && value >= minimum && value <= maximum, "numeric argument out of range");
        return static_cast<uint32_t>(value);
      };
      if (option == L"--api") api = next();
      else if (option == L"--runtime") runtime = next();
      else if (option == L"--vsync") {
        const std::wstring_view value(next());
        if (value == L"on") sync = Vsync::ON;
        else if (value == L"off") sync = Vsync::OFF;
        else Check(value == L"default", "--vsync on|off|default");
      } else if (option == L"--width") size.width = number(264, 8192);
      else if (option == L"--height") size.height = number(64, 8192);
      else if (option == L"--client-width") client.width = number(64, 8192);
      else if (option == L"--client-height") client.height = number(64, 8192);
      else if (option == L"--resize-width") resize.width = number(264, 8192);
      else if (option == L"--resize-height") resize.height = number(64, 8192);
      else if (option == L"--resize-at") resize_at = number();
      else if (option == L"--fps") fps = number(0, 2000);
      else if (option == L"--seconds") seconds = number(1, 86400);
      else if (option == L"--frames") frames = number();
      else if (option == L"--exclusive") modes.startup = true;
      else if (option == L"--exclusive-at") modes.enter = number();
      else if (option == L"--windowed-at") modes.leave = number();
      else if (option == L"--reposition-at") modes.reposition = number();
      else if (option == L"--mode-probe") modes.probe = true;
      else if (option == L"--borderless") borderless = true;
      else if (option == L"--hidden") hidden = true;
      else if (option == L"--static") still = true;
      else if (option == L"--perspective") perspective = true;
      else if (option == L"--cpu-check") cpu = true;
      else if (option == L"--csv") csv = next();
      else if (option == L"--signal") Check(std::wstring_view(next()) == L"sdr8", "D3D8 fixture supports SDR8");
      else throw std::runtime_error("unsupported D3D8 option");
    }
    Check(api == L"dx8" || api == L"dx8.1", "--api dx8|dx8.1");
    Check(runtime == L"auto" || runtime == L"local" || runtime == L"system", "--runtime local|system|auto");
    Check((client.width == 0) == (client.height == 0), "client dimensions must be paired");
    if (!client.width) client = size;
    modes.Validate(true, hidden, 0, NEVER, resize_at);
    Check(!modes.Exclusive() || frames || seconds <= 120, "exclusive duration exceeds two minutes");
    for (auto event : {modes.enter, modes.leave, resize_at}) {
      Check(event == NEVER || event != modes.reposition, "reposition cannot coincide with a reset");
    }
    Check(!frames || LastEvent() < frames, "scheduled event exceeds frame count");
  }

  UINT Sdk() const { return api == L"dx8" ? SDK_80 : D3D_SDK_VERSION; }
  uint32_t LastEvent() const {
    uint32_t last = 0;
    for (auto value : {modes.enter, modes.leave, modes.reposition, resize_at}) {
      if (value != NEVER) last = std::max(last, value);
    }
    return last;
  }
  UINT Interval(bool exclusive) const {
    // In Direct3D 8 this field only controls full-screen presentation.
    if (!exclusive || sync == Vsync::DEFAULT) return D3DPRESENT_INTERVAL_DEFAULT;
    return sync == Vsync::ON ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
  }
};

struct Vertex {
  float x, y, z, u, v;
};

struct Geometry {
  D3DMATRIX identity{}, projection{};
  std::array<Vertex, 4> plane;

  Geometry(Size size, Size texture) {
    for (int i = 0; i < 4; ++i) identity.m[i][i] = 1.0f;
    const float width = static_cast<float>(size.width), height = static_cast<float>(size.height);
    const float aspect = width / height;
    projection.m[0][0] = 1.0f / aspect;
    projection.m[1][1] = 1.0f;
    projection.m[2][2] = 10.0f / 9.0f;
    projection.m[2][3] = 1.0f;
    projection.m[3][2] = -10.0f / 9.0f;
    // D3D8's pixel center is integral. Project the four edges half a pixel
    // left and up so point sampling retains the pattern and the frame stamp.
    for (unsigned i = 0; i < 4; ++i) {
      const float u = static_cast<float>(i & 1U), v = static_cast<float>(i >> 1);
      plane[i] = {(2 * u - 1 - 1 / width) * 2 * aspect, (1 - 2 * v + 1 / height) * 2, 2,
                  u * width / static_cast<float>(texture.width), v * height / static_cast<float>(texture.height)};
    }
  }

  std::array<Vertex, 4> Inset(uint32_t frame) const {
    auto vertices = plane;
    const float tilt = 0.45f * std::sin(static_cast<float>(frame % 360U) * 0.01745329252f);
    for (unsigned i = 0; i < vertices.size(); ++i) {
      auto& vertex = vertices[i];
      vertex.x *= 0.28f;
      vertex.y *= 0.28f;
      vertex.z += i & 1 ? tilt : -tilt;
    }
    return vertices;
  }
};

Size TextureSize(Size size, const D3DCAPS8& caps) {
  if ((caps.TextureCaps & D3DPTEXTURECAPS_POW2) && !(caps.TextureCaps & D3DPTEXTURECAPS_NONPOW2CONDITIONAL)) {
    size = {std::bit_ceil(size.width), std::bit_ceil(size.height)};
  }
  if (caps.TextureCaps & D3DPTEXTURECAPS_SQUAREONLY) {
    size.width = size.height = std::max(size.width, size.height);
  }
  Check(size.width <= caps.MaxTextureWidth && size.height <= caps.MaxTextureHeight, "D3D8 texture exceeds device limits");
  return size;
}

bool Lost(HRESULT hr) {
  return hr == D3DERR_DEVICELOST || hr == D3DERR_DEVICENOTRESET;
}

class Source {
 public:
  Source(const Options& options, HWND window, HMONITOR monitor)
      : options_(options), window_(window), runtime_(L"d3d8.dll", options.runtime) {
    const auto entry = GetProcAddress(runtime_.Module(), "Direct3DCreate8");
    Check(entry != nullptr, "missing Direct3DCreate8");
    decltype(&Direct3DCreate8) create = nullptr;
    static_assert(sizeof(create) == sizeof(entry));
    std::memcpy(&create, &entry, sizeof(create));
    d3d_.Attach(create(options.Sdk()));
    Check(d3d_ != nullptr, "Direct3DCreate8");
    const auto count = d3d_->GetAdapterCount();
    while (adapter_ < count && d3d_->GetAdapterMonitor(adapter_) != monitor) ++adapter_;
    Check(adapter_ < count, "D3D8 adapter does not own the source window");
    CheckHr(d3d_->GetAdapterIdentifier(adapter_, D3DENUM_NO_WHQL_LEVEL, &identity_), "GetAdapterIdentifier");
    CheckHr(d3d_->GetDeviceCaps(adapter_, D3DDEVTYPE_HAL, &caps_), "GetDeviceCaps");
    hardware_ = (caps_.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) != 0;
  }

  HRESULT Configure(Size requested, bool exclusive) {
    D3DDISPLAYMODE desktop{};
    CheckHr(d3d_->GetAdapterDisplayMode(adapter_, &desktop), "GetAdapterDisplayMode");
    if (exclusive) {
      Check(d3d_->GetAdapterMonitor(adapter_) == MonitorFromWindow(window_, MONITOR_DEFAULTTONULL)
                && desktop.Width == requested.width && desktop.Height == requested.height && desktop.RefreshRate,
            "D3D8 exclusive request must match the active display");
      bool supported = false;
      for (UINT i = 0, n = d3d_->GetAdapterModeCount(adapter_); i < n; ++i) {
        D3DDISPLAYMODE candidate{};
        CheckHr(d3d_->EnumAdapterModes(adapter_, i, &candidate), "EnumAdapterModes");
        if (candidate.Width == desktop.Width && candidate.Height == desktop.Height
            && candidate.Format == desktop.Format && candidate.RefreshRate == desktop.RefreshRate) {
          supported = true;
          break;
        }
      }
      Check(supported, "D3D8 active display mode unavailable");
    }
    params_ = {};
    params_.hDeviceWindow = window_;
    params_.BackBufferWidth = requested.width;
    params_.BackBufferHeight = requested.height;
    params_.BackBufferCount = 1;
    params_.Windowed = !exclusive;
    params_.BackBufferFormat = D3DFMT_X8R8G8B8;
    params_.SwapEffect = D3DSWAPEFFECT_DISCARD;
    params_.FullScreen_RefreshRateInHz = exclusive ? desktop.RefreshRate : 0;
    params_.FullScreen_PresentationInterval = options_.Interval(exclusive);
    CheckHr(d3d_->CheckDeviceType(adapter_, D3DDEVTYPE_HAL, desktop.Format, params_.BackBufferFormat, params_.Windowed),
            "D3D8 backbuffer format");
    return Apply();
  }

  HRESULT Apply() {
    auto request = params_;
    HRESULT hr = S_OK;
    if (device_) {
      // Do not retain a bound texture or any backbuffer references across Reset.
      if (texture_) device_->SetTexture(0, nullptr);
      texture_.Reset();
      hr = device_->Reset(&request);
      if (SUCCEEDED(hr)) ++resets;
    } else {
      const auto vp = hardware_ ? D3DCREATE_HARDWARE_VERTEXPROCESSING : D3DCREATE_SOFTWARE_VERTEXPROCESSING;
      hr = d3d_->CreateDevice(adapter_, D3DDEVTYPE_HAL, window_, vp | D3DCREATE_FPU_PRESERVE, &request, &device_);
    }
    if (FAILED(hr)) return hr;
    D3DSURFACE_DESC desc{};
    {
      ComPtr<IDirect3DSurface8> backbuffer;
      CheckHr(device_->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &backbuffer), "GetBackBuffer");
      CheckHr(backbuffer->GetDesc(&desc), "backbuffer description");
    }
    Check(desc.Width == params_.BackBufferWidth && desc.Height == params_.BackBufferHeight, "D3D8 unexpected backbuffer size");
    size = {desc.Width, desc.Height};
    format_ = desc.Format;
    storage_ = TextureSize(size, caps_);
    CheckHr(device_->CreateTexture(storage_.width, storage_.height, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture_),
            "CreateTexture");
    geometry_ = Geometry(size, storage_);
    CheckHr(device_->SetTransform(D3DTS_WORLD, &geometry_.identity), "world transform");
    CheckHr(device_->SetTransform(D3DTS_VIEW, &geometry_.identity), "view transform");
    CheckHr(device_->SetTransform(D3DTS_PROJECTION, &geometry_.projection), "projection transform");
    CheckHr(device_->SetVertexShader(D3DFVF_XYZ | D3DFVF_TEX1), "FVF");
    CheckHr(device_->SetRenderState(D3DRS_LIGHTING, FALSE), "lighting");
    CheckHr(device_->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE), "culling");
    CheckHr(device_->SetRenderState(D3DRS_ZENABLE, FALSE), "depth");
    CheckHr(device_->SetTextureStageState(0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP), "address U");
    CheckHr(device_->SetTextureStageState(0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP), "address V");
    CheckHr(device_->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTEXF_POINT), "min filter");
    CheckHr(device_->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTEXF_POINT), "mag filter");
    CheckHr(device_->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1), "color operation");
    CheckHr(device_->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE), "color texture");
    CheckHr(device_->SetTexture(0, texture_.Get()), "SetTexture");
    return hr;
  }

  HRESULT Draw(uint32_t frame) {
    D3DLOCKED_RECT locked{};
    const RECT area{0, 0, static_cast<LONG>(size.width), static_cast<LONG>(size.height)};
    auto result = texture_->LockRect(0, &locked, &area, 0);
    if (FAILED(result)) return result;
    if (!locked.pBits || locked.Pitch < static_cast<int>(size.width * 4) || locked.Pitch % 4 != 0) {
      texture_->UnlockRect(0);
      return D3DERR_INVALIDCALL;
    }
    pattern_.Draw(locked.pBits, static_cast<UINT>(locked.Pitch), size, frame, options_.still);
    if (FAILED(result = texture_->UnlockRect(0)) || FAILED(result = device_->BeginScene())) return result;
    result = device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, geometry_.plane.data(), sizeof(Vertex));
    if (SUCCEEDED(result) && options_.perspective) {
      const auto inset = geometry_.Inset(options_.still ? 0 : frame);
      result = device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, inset.data(), sizeof(Vertex));
    }
    const auto end = device_->EndScene();
    return FAILED(result) ? result : end;
  }

  HRESULT Present() { return device_->Present(nullptr, nullptr, nullptr, nullptr); }
  HRESULT CooperativeLevel() { return device_->TestCooperativeLevel(); }
  bool NeedsReset() const { return texture_ == nullptr; }

  const char* Runtime() const { return runtime_.Kind(); }
  void PrintIdentity() const {
    std::printf(",\"d3d8_sdk_version\":%u,\"d3d8_device_type\":\"HAL\",\"d3d8_vp\":\"%s\","
                "\"vendor_id\":%lu,\"device_id\":%lu,\"adapter\":%u,\"d3d8_perspective_inset\":%u",
                options_.Sdk(), hardware_ ? "hardware" : "software",
                identity_.VendorId, identity_.DeviceId, adapter_, static_cast<unsigned>(options_.perspective));
  }

  void PrintMode() const {
    // D3D8 has no GetPresentParameters. Record what was passed separately
    // from the backbuffer and the display mode returned by the device.
    D3DDISPLAYMODE mode{};
    const auto read = device_->GetDisplayMode(&mode);
    std::printf(",\"d3d8_present_interval\":%u,\"d3d8_windowed_requested\":%d,\"d3d8_texture_extent\":[%u,%u],"
                "\"d3d8_backbuffer_format\":%u,\"d3d8_display_mode_hr\":%ld",
                params_.FullScreen_PresentationInterval, params_.Windowed, storage_.width, storage_.height,
                static_cast<UINT>(format_), read);
    if (SUCCEEDED(read)) {
      std::printf(",\"d3d8_display_mode\":[%u,%u,%u,%u]", mode.Width, mode.Height, mode.RefreshRate,
                  static_cast<UINT>(mode.Format));
    }
  }

  Size size{};
  unsigned resets = 0;

 private:
  const Options& options_;
  HWND window_;
  LegacyRuntime runtime_;
  ComPtr<IDirect3D8> d3d_;
  ComPtr<IDirect3DDevice8> device_;
  ComPtr<IDirect3DTexture8> texture_;
  D3DADAPTER_IDENTIFIER8 identity_{};
  D3DCAPS8 caps_{};
  Size storage_{};
  UINT adapter_ = 0;
  bool hardware_ = false;
  D3DPRESENT_PARAMETERS params_{};
  D3DFORMAT format_ = D3DFMT_UNKNOWN;
  Pattern pattern_;
  Geometry geometry_{{1, 1}, {1, 1}};
};

void CheckGeometry(const Options& options) {
  D3DCAPS8 caps{};
  caps.MaxTextureWidth = caps.MaxTextureHeight = 8192;
  caps.TextureCaps = D3DPTEXTURECAPS_POW2;
  const auto padded = TextureSize({1280, 720}, caps);
  Check(padded.width == 2048 && padded.height == 1024, "D3D8 power-of-two extent");
  caps.TextureCaps |= D3DPTEXTURECAPS_SQUAREONLY;
  Check(TextureSize({1280, 720}, caps).height == 2048, "D3D8 square extent");
  caps.TextureCaps = D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL;
  Check(TextureSize({1280, 720}, caps).width == 1280, "D3D8 conditional extent");
  const Geometry geometry({1280, 720}, padded);
  for (unsigned i = 0; i < 4; ++i) {
    const auto& v = geometry.plane[i];
    const auto x = (1 + v.x * geometry.projection.m[0][0] / v.z) * 640;
    const auto y = (1 - v.y * geometry.projection.m[1][1] / v.z) * 360;
    Check(std::abs(x - (i & 1 ? 1279.5f : -0.5f)) < 0.001f
              && std::abs(y - (i & 2 ? 719.5f : -0.5f)) < 0.001f
              && v.u == (i & 1 ? 1280.0f / 2048 : 0) && v.v == (i & 2 ? 720.0f / 1024 : 0),
          "D3D8 texel registration");
  }
  const auto tilted = geometry.Inset(90);
  Check(tilted[0].z < tilted[1].z, "D3D8 perspective inset");
  Check(options.Interval(false) == D3DPRESENT_INTERVAL_DEFAULT, "D3D8 windowed presentation interval");
  std::printf("{\"event\":\"cpu_check\",\"api\":\"%ls\",\"bits\":%zu,\"large_address_aware\":%u,"
              "\"d3d8_sdk_version\":%u,\"d3d8_exclusive_interval\":%u}\n",
              options.api.data(), sizeof(void*) * 8U, static_cast<unsigned>(LegacySource::LargeAddressAware()),
              options.Sdk(), options.Interval(true));
}

int Run(const Options& options) {
  LegacySource app(options);
  const auto monitor = MonitorFromWindow(app.window, MONITOR_DEFAULTTONULL);
  Check(monitor != nullptr, "no D3D8 source display");
  auto renderer = std::make_unique<Source>(options, app.window, monitor);
  auto windowed = options.size;
  bool exclusive = options.modes.startup;
  const auto requested = [&](bool full) {
    if (!full) return windowed;
    Check(DesktopMode::Read(app.window).Same(app.desktop), "D3D8 display changed before exclusive request");
    return app.desktop.Dimensions();
  };

  const auto startup = requested(exclusive);
  const auto create_begin = LegacySource::Now();
  const auto created = renderer->Configure(startup, exclusive);
  const auto create_end = LegacySource::Now();
  CheckHr(created, "D3D8 CreateDevice");
  app.size = renderer->size;
  const auto print_mode = [&] { renderer->PrintMode(); };
  app.Started(options.api, renderer->Runtime(), [&] {
    renderer->PrintIdentity();
    print_mode();
  });
  app.Mode("created", exclusive, -1, print_mode, create_begin, create_end, created);

  unsigned losses = 0;
  int64_t retry_until = 0;
  // Only an accepted Present advances the pattern. Bound all retries for
  // the same frame, including a device alternating between OK and LOST.
  const auto recover = [&](HRESULT failed, const char* operation) {
    const auto start = LegacySource::Now();
    if (!retry_until) retry_until = start + app.hz * 5;
    ++losses;
    std::printf("{\"event\":\"device_lost\",\"operation\":\"%s\",\"frame\":%u,\"qpc\":%lld,\"hr\":%ld}\n",
                operation, app.frame, start, failed);
    std::fflush(stdout);
    while (LegacySource::Now() < retry_until) {
      app.Pump(retry_until);
      Check(!app.quit, "D3D8 device recovery interrupted");
      const auto level = renderer->CooperativeLevel();
      HRESULT hr = level;
      if (level == D3DERR_DEVICENOTRESET || (SUCCEEDED(level) && renderer->NeedsReset())) {
        hr = renderer->Apply();
      }
      if (!Lost(hr)) {
        CheckHr(hr, "D3D8 device recovery");
        app.size = renderer->size;
        std::printf("{\"event\":\"device_recovered\",\"frame\":%u,\"qpc\":%lld,\"cooperative_hr\":%ld,"
                    "\"hr\":%ld,\"resets\":%u}\n", app.frame, LegacySource::Now(), level, hr, renderer->resets);
        return hr;
      }
      Sleep(10);
    }
    throw std::runtime_error("D3D8 device recovery timed out");
  };
  const auto reset = [&](bool full, const char* stage) {
    const auto size = requested(full);
    const auto begin = LegacySource::Now();
    const auto first = renderer->Configure(size, full);
    const auto hr = Lost(first) ? recover(first, "reset") : first;
    const auto end = LegacySource::Now();
    if (SUCCEEDED(hr)) {
      exclusive = full;
      app.size = renderer->size;
    }
    std::printf("{\"event\":\"reset\",\"stage\":\"%s\",\"frame\":%u,\"call_qpc\":%lld,\"return_qpc\":%lld,"
                "\"requested_exclusive\":%u,\"width\":%u,\"height\":%u,\"initial_hr\":%ld,\"hr\":%ld}\n",
                stage, app.frame, begin, end, static_cast<unsigned>(full), app.size.width, app.size.height, first, hr);
    std::fflush(stdout);
    CheckHr(hr, "D3D8 Reset");
    app.Mode(stage, full, -1, print_mode, begin, end, hr);
  };
  uint32_t dispatched = NEVER;
  while (app.Next()) {
    if (dispatched != app.frame) {
      dispatched = app.frame;
      if (app.frame == options.modes.enter) reset(true, "enter");
      if (app.frame == options.modes.leave) reset(false, "leave");
      if (app.frame == options.resize_at) {
        windowed = options.resize;
        reset(false, "resize");
      }
      if (app.frame == options.modes.reposition) app.Reposition();
    }
    const auto draw = renderer->Draw(app.frame);
    if (Lost(draw)) {
      recover(draw, "draw");
      continue;
    }
    CheckHr(draw, "D3D8 draw");
    app.BeforePresent();
    const auto result = renderer->Present();
    if (Lost(result)) {
      recover(result, "present");
      continue;
    }
    app.AfterPresent(result);
    retry_until = 0;
  }
  app.Mode("before_exit", exclusive, -1, print_mode);
  if (exclusive) reset(false, "auto_leave");
  const auto resets = renderer->resets;
  renderer.reset();
  app.Mode("released", false, -1);
  Check(app.quit || options.resize_at == NEVER || app.frame > options.resize_at, "scheduled resize was not reached");
  app.Finished([&] { std::printf(",\"resets\":%u,\"device_losses\":%u", resets, losses); });
  return app.quit ? 2 : 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    const Options options(argc, argv);
    if (options.cpu) {
      CheckGeometry(options);
      return 0;
    }
    return Run(options);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "D3D8 fixture: %s\n", error.what());
    return 1;
  }
}
