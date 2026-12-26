/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define DIRECTDRAW_VERSION 0x0700
#define DIRECT3D_VERSION 0x0700
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <wrl/client.h>

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "legacy_runtime.hpp"
#include "legacy_source.hpp"
#include "source_display.hpp"
#include "source_frame.hpp"

namespace {

using Microsoft::WRL::ComPtr;
using namespace nr::test::source;

enum class Format : uint32_t { P8 = 8, RGB565 = 16, XRGB8888 = 32 };

DDPIXELFORMAT PixelFormat(Format format) {
  DDPIXELFORMAT result{};
  result.dwSize = sizeof(result);
  result.dwFlags = DDPF_RGB;
  result.dwRGBBitCount = static_cast<DWORD>(format);
  if (format == Format::P8) {
    result.dwFlags |= DDPF_PALETTEINDEXED8;
  } else if (format == Format::RGB565) {
    result.dwRBitMask = 0xf800;
    result.dwGBitMask = 0x07e0;
    result.dwBBitMask = 0x001f;
  } else {
    result.dwRBitMask = 0xff0000;
    result.dwGBitMask = 0x00ff00;
    result.dwBBitMask = 0x0000ff;
  }
  return result;
}

std::array<PALETTEENTRY, 256> Palette332() {
  std::array<PALETTEENTRY, 256> entries{};
  for (unsigned i = 0; i < entries.size(); ++i) {
    entries[i] = {static_cast<BYTE>(((i >> 5) * 255 + 3) / 7),
                  static_cast<BYTE>((((i >> 2) & 7) * 255 + 3) / 7), static_cast<BYTE>((i & 3) * 85), 0};
  }
  return entries;
}

// Keep the same corners and 24-bit source stamp for every bit depth. Only the
// reduced formats need scratch storage, reused across frames on x86.
struct Pixels {
  Pattern pattern;
  std::vector<uint32_t> scratch;

  void Draw(void* pixels, LONG pitch, Size size, Format format, uint32_t frame, bool still) {
    const auto bytes = static_cast<uint32_t>(format) / 8;
    Check(pixels && pitch > 0 && static_cast<uint32_t>(pitch) >= size.width * bytes && pitch % bytes == 0,
          "invalid DirectDraw lock");
    if (format == Format::XRGB8888) {
      pattern.Draw(pixels, pitch, size, frame, still);
      return;
    }
    scratch.resize(static_cast<size_t>(size.width) * size.height);
    pattern.Draw(scratch.data(), size.width * 4, size, frame, still);
    for (uint32_t y = 0; y < size.height; ++y) {
      const auto* src = scratch.data() + y * size.width;
      auto* row = static_cast<uint8_t*>(pixels) + static_cast<size_t>(y) * pitch;
      if (format == Format::P8) {
        for (uint32_t x = 0; x < size.width; ++x) {
          const uint32_t c = src[x];
          row[x] = static_cast<uint8_t>(((c >> 16) & 0xe0) | ((c >> 11) & 0x1c) | ((c >> 6) & 3));
        }
      } else {
        auto* dst = reinterpret_cast<uint16_t*>(row);
        for (uint32_t x = 0; x < size.width; ++x) {
          const uint32_t c = src[x];
          dst[x] = static_cast<uint16_t>(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x1f));
        }
      }
    }
  }
};

void CheckPixels() {
  const auto entries = Palette332();
  Check(entries[224].peRed == 255 && !entries[224].peGreen && !entries[224].peBlue
            && entries[28].peGreen == 255 && entries[3].peBlue == 255, "RGB332 palette");
  Pixels pixels;
  constexpr Size SIZE{269, 77};
  constexpr uint32_t STAMP = 0xa5c361;
  const auto verify = [&]<typename T>(Format format, T red, T green, T blue, T yellow, T black, T white) {
    constexpr uint32_t STRIDE = SIZE.width + 7;
    std::vector<T> data(STRIDE * SIZE.height, static_cast<T>(0x42));
    pixels.Draw(data.data(), STRIDE * sizeof(T), SIZE, format, STAMP, false);
    Check(data.front() == red && data[SIZE.width - 1] == green && data[STRIDE * (SIZE.height - 1)] == blue
              && data[STRIDE * (SIZE.height - 1) + SIZE.width - 1] == yellow, "color corners");
    for (unsigned bit = 0; bit < 24; ++bit) {
      Check(data[STRIDE * 16 + 44 + bit * 8] == ((STAMP >> bit) & 1 ? white : black), "frame stamp");
    }
    for (uint32_t y = 0; y < SIZE.height; ++y) {
      Check(data[y * STRIDE + SIZE.width] == 0x42 && data[(y + 1) * STRIDE - 1] == 0x42, "pitch padding");
    }
  };
  verify.operator()<uint8_t>(Format::P8, 224, 28, 3, 252, 0, 255);
  verify.operator()<uint16_t>(Format::RGB565, 0xf800, 0x07e0, 0x001f, 0xffe0, 0, 0xffff);
  verify.operator()<uint32_t>(Format::XRGB8888, 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffff00, 0xff000000, 0xffffffff);
}

struct Options : LegacyOptions {
  std::wstring_view api;
  std::wstring_view runtime = L"auto";
  Format format = Format::XRGB8888;
  bool flip = false;

  explicit Options(int argc, wchar_t** argv) {
    for (int i = 1; i < argc; ++i) {
      const std::wstring_view arg = argv[i];
      const auto next = [&] {
        Check(++i < argc && *argv[i], "missing argument");
        return argv[i];
      };
      const auto number = [&](uint32_t minimum, uint32_t maximum) {
        const auto* value = next();
        Check(*value >= L'0' && *value <= L'9', "expected a positive integer or zero");
        wchar_t* end = nullptr;
        const auto result = std::wcstoul(value, &end, 10);
        Check(!*end && result >= minimum && result <= maximum, "invalid numeric argument");
        return static_cast<uint32_t>(result);
      };
      if (arg == L"--api") {
        api = next();
      } else if (arg == L"--runtime") {
        runtime = next();
      } else if (arg == L"--format") {
        const std::wstring_view name = next();
        Check(name == L"p8" || name == L"rgb565" || name == L"xrgb8888", "--format p8|rgb565|xrgb8888");
        format = (name == L"p8" ? Format::P8 : (name == L"rgb565" ? Format::RGB565 : Format::XRGB8888));
      } else if (arg == L"--present") {
        const std::wstring_view name = next();
        Check(name == L"blt" || name == L"flip", "--present blt|flip");
        flip = name == L"flip";
      } else if (arg == L"--width") {
        size.width = number(320, 8192);
      } else if (arg == L"--height") {
        size.height = number(128, 8192);
      } else if (arg == L"--frames") {
        frames = number(1, 0xffffff);
      } else if (arg == L"--seconds") {
        seconds = number(1, 86400);
      } else if (arg == L"--fps") {
        fps = number(0, 2000);
      } else if (arg == L"--csv") {
        csv = next();
      } else if (arg == L"--static") {
        still = true;
      } else if (arg == L"--borderless") {
        borderless = true;
      } else if (arg == L"--vsync") {
        const std::wstring_view name = next();
        Check(name == L"on" || name == L"off", "--vsync on|off");
        sync = (name == L"on" ? Vsync::ON : Vsync::OFF);
      } else if (arg == L"--exclusive" || arg == L"-exclusive") {
        modes.startup = true;
      } else if (arg == L"--mode-probe") {
        modes.probe = true;
      } else if (arg == L"--exclusive-at") {
        modes.enter = number(1, 0xffffff);
      } else if (arg == L"--windowed-at") {
        modes.leave = number(1, 0xffffff);
      } else if (arg == L"--reposition-at") {
        modes.reposition = number(1, 0xffffff);
      } else {
        throw std::runtime_error("unknown DirectDraw fixture option");
      }
    }
    Check(api == L"ddraw" || api == L"dx7", "--api ddraw|dx7");
    Check(runtime == L"auto" || runtime == L"system" || runtime == L"local", "--runtime auto|system|local");
    Check(api != L"dx7" || format != Format::P8, "D3D7 HAL requires an RGB render target");
    modes.Validate(true, false, 0, UINT32_MAX, UINT32_MAX);
    Check(!flip || modes.Exclusive(), "Flip requires --exclusive or --exclusive-at");
    Check(!modes.Exclusive() || frames || seconds <= 120, "exclusive trial exceeds two minutes");
    Check(modes.reposition == UINT32_MAX || (modes.reposition != modes.enter && modes.reposition != modes.leave),
          "reposition must be independent of a mode change");
    for (auto at : {modes.enter, modes.leave, modes.reposition}) {
      Check(!frames || at == UINT32_MAX || at < frames, "scheduled event exceeds --frames");
    }
  }
};

struct Display {
  HWND window;
  ComPtr<IDirectDraw7> draw;
  bool exclusive = false;
  bool changed = false;

  // Surfaces and the 3D device are retired by the caller before either
  // restore operation, including on a partially constructed mode change.
  HRESULT Restore() {
    if (changed) {
      const auto result = draw->RestoreDisplayMode();
      if (FAILED(result)) return result;
      changed = false;
    }
    if (exclusive) {
      const auto result = draw->SetCooperativeLevel(window, DDSCL_NORMAL);
      if (FAILED(result)) return result;
      exclusive = false;
    }
    return DD_OK;
  }

  ~Display() {
    const auto result = Restore();
    if (FAILED(result)) {
      std::fprintf(stderr, "DirectDraw display restoration failed 0x%08lX\n", static_cast<DWORD>(result));
    }
  }

  void Configure(const Options& options, bool enter) {
    CheckHr(Restore(), "restore previous DirectDraw mode");
    const DWORD flags = (enter ? DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN : DDSCL_NORMAL);
    CheckHr(draw->SetCooperativeLevel(window, flags), "SetCooperativeLevel");
    exclusive = enter;
    if (exclusive) {
      CheckHr(draw->SetDisplayMode(options.size.width, options.size.height, static_cast<DWORD>(options.format), 0, 0),
              "SetDisplayMode");
      changed = true;
    }
  }
};

struct Counters {
  uint32_t blts = 0;
  uint32_t flips = 0;
  uint32_t draws = 0;
  uint32_t uploads = 0;
  uint32_t restores = 0;
  LONG pitch = 0;
};

struct Surfaces {
  ComPtr<IDirectDrawSurface7> primary;
  ComPtr<IDirectDrawSurface7> input;
  ComPtr<IDirectDrawSurface7> target;
  ComPtr<IDirectDrawPalette> palette;
  ComPtr<IDirectDrawClipper> clipper;
  ComPtr<IDirect3D7> d3d;
  ComPtr<IDirect3DDevice7> device;
  DWORD primary_bits = 0;
  DWORD flip_flags = 0;

  Surfaces(const Display& display, const Options& options) {
    auto* draw = display.draw.Get();
    const bool flip = options.flip && display.exclusive;
    const bool dx7 = options.api == L"dx7";
    DDSURFACEDESC2 desc{};
    desc.dwSize = sizeof(desc);
    desc.dwFlags = DDSD_CAPS;
    desc.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    if (flip) {
      desc.dwFlags |= DDSD_BACKBUFFERCOUNT;
      desc.dwBackBufferCount = 1;
      desc.ddsCaps.dwCaps |= DDSCAPS_COMPLEX | DDSCAPS_FLIP;
      if (dx7) {
        desc.ddsCaps.dwCaps |= DDSCAPS_3DDEVICE;
      }
      flip_flags = DDFLIP_WAIT | (options.sync == Vsync::OFF ? DDFLIP_NOVSYNC : 0);
    }
    CheckHr(draw->CreateSurface(&desc, &primary, nullptr), "CreateSurface(primary)");
    DDPIXELFORMAT actual{};
    actual.dwSize = sizeof(actual);
    CheckHr(primary->GetPixelFormat(&actual), "GetPixelFormat(primary)");
    primary_bits = actual.dwRGBBitCount;
    if (display.exclusive) {
      Check(primary_bits == static_cast<DWORD>(options.format), "exclusive primary bit depth mismatch");
    } else {
      CheckHr(draw->CreateClipper(0, &clipper, nullptr), "CreateClipper");
      CheckHr(clipper->SetHWnd(0, display.window), "SetHWnd");
      CheckHr(primary->SetClipper(clipper.Get()), "SetClipper");
    }

    desc = {};
    desc.dwSize = sizeof(desc);
    desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    desc.dwWidth = options.size.width;
    desc.dwHeight = options.size.height;
    desc.ddpfPixelFormat = PixelFormat(options.format);
    desc.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
    CheckHr(draw->CreateSurface(&desc, &input, nullptr), "CreateSurface(CPU input)");
    CheckHr(input->GetPixelFormat(&actual), "GetPixelFormat(input)");
    const auto expected = PixelFormat(options.format);
    Check((actual.dwFlags & expected.dwFlags) == expected.dwFlags && actual.dwRGBBitCount == expected.dwRGBBitCount
              && actual.dwRBitMask == expected.dwRBitMask && actual.dwGBitMask == expected.dwGBitMask
              && actual.dwBBitMask == expected.dwBBitMask, "unexpected input format");
    if (options.format == Format::P8) {
      auto entries = Palette332();
      CheckHr(draw->CreatePalette(DDPCAPS_8BIT | DDPCAPS_ALLOW256, entries.data(), &palette, nullptr), "CreatePalette");
      CheckHr(input->SetPalette(palette.Get()), "SetPalette(input)");
      if (primary_bits == 8) {
        CheckHr(primary->SetPalette(palette.Get()), "SetPalette(primary)");
      }
    }
    if (flip) {
      DDSCAPS2 caps{};
      caps.dwCaps = DDSCAPS_BACKBUFFER;
      CheckHr(primary->GetAttachedSurface(&caps, &target), "GetAttachedSurface(back buffer)");
    } else if (dx7) {
      desc.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
      CheckHr(draw->CreateSurface(&desc, &target, nullptr), "CreateSurface(D3D7 render target)");
    }
    if (dx7) {
      CheckHr(draw->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(d3d.GetAddressOf())),
              "QueryInterface(IDirect3D7)");
      CheckHr(d3d->CreateDevice(IID_IDirect3DHALDevice, target.Get(), &device), "CreateDevice(D3D7 HAL)");
      D3DVIEWPORT7 viewport{0, 0, options.size.width, options.size.height, 0.0f, 1.0f};
      CheckHr(device->SetViewport(&viewport), "SetViewport");
      CheckHr(device->SetRenderState(D3DRENDERSTATE_LIGHTING, FALSE), "disable lighting");
      CheckHr(device->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE), "disable Z buffer");
      CheckHr(device->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE), "disable culling");
      CheckHr(device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1), "select vertex color");
      CheckHr(device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE), "use diffuse color");
    }
  }

  HRESULT Draw(const Options& options, Pixels* pixels, Counters* counters, uint32_t frame) {
    DDSURFACEDESC2 lock{};
    lock.dwSize = sizeof(lock);
    auto hr = input->Lock(nullptr, &lock, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr);
    if (FAILED(hr)) return hr;
    try {
      counters->pitch = lock.lPitch;
      pixels->Draw(lock.lpSurface, lock.lPitch, options.size, options.format, frame, options.still);
    } catch (...) {
      input->Unlock(nullptr);
      throw;
    }
    hr = input->Unlock(nullptr);
    if (FAILED(hr) || !target) return hr;
    hr = target->Blt(nullptr, input.Get(), nullptr, DDBLT_WAIT, nullptr);
    if (FAILED(hr)) return hr;
    ++counters->uploads;
    if (!device) return DD_OK;

    // Exercise the HAL on the surface that will actually be displayed. Keep
    // this triangle away from all four corner guides and the source stamp.
    struct Vertex {
      float x, y, z, rhw;
      DWORD diffuse;
    };
    const auto w = static_cast<float>(options.size.width);
    const auto h = static_cast<float>(options.size.height);
    Vertex vertices[]{{0.5f * w, 0.3f * h, 0.5f, 1.0f, 0xffff8844},
                      {0.4f * w, 0.6f * h, 0.5f, 1.0f, 0xff44dd88},
                      {0.6f * w, 0.6f * h, 0.5f, 1.0f, 0xff4488ff}};
    hr = device->BeginScene();
    if (FAILED(hr)) return hr;
    hr = device->DrawPrimitive(D3DPT_TRIANGLELIST, D3DFVF_XYZRHW | D3DFVF_DIFFUSE, vertices, 3, 0);
    const auto end = device->EndScene();
    if (FAILED(hr)) return hr;
    if (SUCCEEDED(end)) {
      ++counters->draws;
    }
    return end;
  }

  HRESULT Present(const Display& display, const Options& options, Counters* counters) {
    if (flip_flags) {
      const auto hr = primary->Flip(nullptr, flip_flags);
      if (SUCCEEDED(hr)) {
        ++counters->flips;
      }
      return hr;
    }
    RECT dest{};
    if (clipper) {
      POINT origin{};
      Check(GetClientRect(display.window, &dest) && ClientToScreen(display.window, &origin)
                && OffsetRect(&dest, origin.x, origin.y) && !IsRectEmpty(&dest), "DirectDraw client coordinates");
    }
    if (options.sync == Vsync::ON) {
      const auto wait = display.draw->WaitForVerticalBlank(DDWAITVB_BLOCKBEGIN, nullptr);
      if (FAILED(wait)) return wait;
    }
    const auto hr = primary->Blt((clipper ? &dest : nullptr), (target ? target.Get() : input.Get()),
                                 nullptr, DDBLT_WAIT, nullptr);
    if (SUCCEEDED(hr)) {
      ++counters->blts;
    }
    return hr;
  }

  void Print() const {
    std::printf(",\"primary_bits\":%lu,\"clipper\":%u,\"palette\":%u,\"device\":\"%s\","
                "\"present\":\"%s\",\"flip_flags\":%lu", primary_bits, static_cast<unsigned>(clipper != nullptr),
                static_cast<unsigned>(palette != nullptr), (device ? "d3d7_hal" : "ddraw"),
                (flip_flags ? "flip" : "blt"), flip_flags);
  }
};

void PrintModules(const LegacyRuntime& runtime) {
  const auto d3dimm = GetModuleHandleW(L"D3DImm.dll");
  const bool local = LegacyRuntime::IsLocal(runtime.Module(), L"ddraw.dll");
  const bool imm_local = LegacyRuntime::IsLocal(d3dimm, L"D3DImm.dll");
  std::printf(",\"ddraw_local\":%u,\"d3dimm_loaded\":%u,\"d3dimm_local\":%u",
              static_cast<unsigned>(local), static_cast<unsigned>(d3dimm != nullptr), static_cast<unsigned>(imm_local));
}

int Run(const Options& options) {
  const LegacyRuntime runtime(L"ddraw.dll", options.runtime);
  const auto entry = GetProcAddress(runtime.Module(), "DirectDrawCreateEx");
  const auto create = std::bit_cast<decltype(&DirectDrawCreateEx)>(entry);
  Check(create != nullptr, "missing DirectDrawCreateEx");
  LegacySource source(options);
  Display display{.window = source.window};
  const auto before = LegacySource::Now();
  CheckHr(create(nullptr, reinterpret_cast<void**>(display.draw.GetAddressOf()), IID_IDirectDraw7, nullptr),
          "DirectDrawCreateEx");
  display.Configure(options, options.modes.startup);
  auto surfaces = std::make_unique<Surfaces>(display, options);
  const auto after = LegacySource::Now();
  const auto* format = (options.format == Format::P8 ? "p8"
                                                     : (options.format == Format::RGB565 ? "rgb565" : "xrgb8888"));
  DDCAPS caps{};
  caps.dwSize = sizeof(caps);
  const bool got_caps = SUCCEEDED(display.draw->GetCaps(&caps, nullptr));
  const int no_sync = (got_caps ? static_cast<int>((caps.dwCaps2 & DDCAPS2_FLIPNOVSYNC) != 0) : -1);
  source.Started(options.api, runtime.Kind(), [&] {
    std::printf(",\"source\":\"sRGB BT.709 D65 %s\",\"format\":\"%s\",\"present_requested\":\"%s\"",
                format, format, (options.flip ? "flip" : "blt"));
    std::printf(",\"flip_novsync_supported\":%d", no_sync);
    PrintModules(runtime);
    surfaces->Print();
  });
  const auto print_mode = [&] { surfaces->Print(); };
  // SetCooperativeLevel can be virtualized. Its success does not tell us
  // whether the physical output is exclusive, so keep that field unknown.
  source.Mode("created", display.exclusive, -1, print_mode, before, after, DD_OK);
  Pixels pixels;
  Counters counters;
  while (source.Next()) {
    if (source.frame == options.modes.enter || source.frame == options.modes.leave) {
      const bool enter = source.frame == options.modes.enter;
      const auto start = LegacySource::Now();
      surfaces.reset();
      display.Configure(options, enter);
      surfaces = std::make_unique<Surfaces>(display, options);
      source.Mode((enter ? "enter" : "leave"), enter, -1, print_mode, start, LegacySource::Now(), DD_OK);
    }
    if (source.frame == options.modes.reposition) {
      source.Reposition();
    }
    HRESULT result = DD_OK;
    for (unsigned attempt = 0; attempt != 2; ++attempt) {
      result = surfaces->Draw(options, &pixels, &counters, source.frame);
      if (SUCCEEDED(result)) {
        source.BeforePresent();
        result = surfaces->Present(display, options, &counters);
      } else if (result != DDERR_SURFACELOST || attempt) {
        CheckHr(result, "DirectDraw CPU upload or D3D7 draw");
      }
      if (result != DDERR_SURFACELOST || attempt) break;
      CheckHr(display.draw->RestoreAllSurfaces(), "RestoreAllSurfaces");
      ++counters.restores;
    }
    source.AfterPresent(result);
  }
  source.Mode("before_exit", display.exclusive, -1, print_mode);
  surfaces.reset();
  if (display.exclusive) {
    const auto start = LegacySource::Now();
    const auto restore = display.Restore();
    source.Mode("auto_leave", false, -1, [] {}, start, LegacySource::Now(), restore, false);
    CheckHr(restore, "restore DirectDraw mode");
  }
  display.draw.Reset();
  source.Mode("released", false, -1);
  source.Finished([&] {
    std::printf(",\"blts\":%u,\"flips\":%u,\"draws\":%u,\"uploads\":%u,\"restores\":%u,\"input_pitch\":%ld",
                counters.blts, counters.flips, counters.draws, counters.uploads, counters.restores, counters.pitch);
  });
  return (source.quit ? 2 : 0);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--cpu-check") {
      CheckPixels();
      const bool laa = nr::test::source::LegacySource::LargeAddressAware();
      std::printf("{\"event\":\"cpu_check\",\"bits\":%zu,\"large_address_aware\":%u,\"formats\":3}\n",
                  sizeof(void*) * 8, static_cast<unsigned>(laa));
      return 0;
    }
    return Run(Options(argc, argv));
  } catch (const std::exception& error) {
    std::fprintf(stderr, "DirectDraw fixture: %s\n", error.what());
    return 1;
  }
}
