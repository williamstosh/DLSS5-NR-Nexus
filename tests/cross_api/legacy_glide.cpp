/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "legacy_runtime.hpp"
#include "legacy_source.hpp"
#include "source_frame.hpp"

namespace {

using namespace nr::test::source;

// Win32 calling conventions and argument values from the 3Dfx Glide 2.4
// and 3.0 Reference Manuals (grSstWinOpen, grLfbWriteRegion, grBufferSwap).
// No SDK headers, import library or emulation code are linked into the test.
constexpr int WINDOWED = 0xff;
constexpr int REFRESH_60_HZ = 0;
constexpr int ARGB = 0;
constexpr int UPPER_LEFT = 0;
constexpr int BACK_BUFFER = 1;
constexpr int LFB_ARGB8888 = 5;
constexpr int NUM_BOARDS = 0x0f;

int Resolution(Size size, bool exclusive) {
  if (!exclusive) return WINDOWED;
  // In a full-screen request the API accepts an index, not a pixel size.
  constexpr Size MODES[] = {
      {320, 200}, {320, 240}, {400, 256}, {512, 384}, {640, 200}, {640, 350}, {640, 400}, {640, 480},
      {800, 600}, {960, 720}, {856, 480}, {512, 256}, {1024, 768}, {1280, 1024}, {1600, 1200}, {400, 300},
  };
  for (unsigned i = 0; i < std::size(MODES); ++i) {
    if (size.width == MODES[i].width && size.height == MODES[i].height) return static_cast<int>(i);
  }
  throw std::runtime_error("unsupported full-screen Glide resolution (try 640x480 or 800x600)");
}

struct Options : LegacyOptions {
  std::wstring_view api;
  std::wstring_view runtime = L"local";

  Options(int argc, wchar_t** argv) {
    size = {640, 480};
    for (int i = 1; i < argc; ++i) {
      const std::wstring_view arg = argv[i];
      const auto next = [&] {
        Check(++i < argc && *argv[i], "missing argument");
        return argv[i];
      };
      const auto number = [&](uint32_t minimum, uint32_t maximum) {
        const auto* text = next();
        Check(*text >= L'0' && *text <= L'9', "invalid numeric argument");
        wchar_t* end = nullptr;
        const auto n = std::wcstoul(text, &end, 10);
        Check(!*end && n >= minimum && n <= maximum, "numeric argument out of range");
        return static_cast<uint32_t>(n);
      };
      if (arg == L"--api") {
        api = next();
      } else if (arg == L"--runtime") {
        runtime = next();
      } else if (arg == L"--width") {
        size.width = number(320, 8192);
      } else if (arg == L"--height") {
        size.height = number(128, 8192);
      } else if (arg == L"--fps") {
        fps = number(0, 2000);
      } else if (arg == L"--seconds") {
        seconds = number(1, 86400);
      } else if (arg == L"--frames") {
        frames = number(1, 0xffffff);
      } else if (arg == L"--csv") {
        csv = next();
      } else if (arg == L"--static") {
        still = true;
      } else if (arg == L"--borderless") {
        borderless = true;
      } else if (arg == L"--exclusive" || arg == L"-exclusive") {
        modes.startup = true;
      } else if (arg == L"--mode-probe") {
        modes.probe = true;
      } else if (arg == L"--vsync") {
        const std::wstring_view value = next();
        Check(value == L"on" || value == L"off", "--vsync on|off");
        sync = (value == L"on" ? Vsync::ON : Vsync::OFF);
      } else {
        throw std::runtime_error("unknown Glide fixture option");
      }
    }
    Check(api == L"glide2" || api == L"glide3", "--api glide2|glide3");
    Check(runtime == L"local", "Glide requires --runtime local");
    Check(!modes.startup || frames || seconds <= 120, "exclusive trial exceeds two minutes");
  }
};

template <class Result, class... Args>
auto Entry(HMODULE module, const char* name) {
  // Each supported argument occupies one stack word in the x86 stdcall ABI.
  // Glide 3 adds a word to both grSstWinClose and grLfbWriteRegion.
  const auto decorated = "_" + std::string(name) + "@" + std::to_string(sizeof...(Args) * 4);
  auto address = GetProcAddress(module, decorated.c_str());
  if (!address) {
    address = GetProcAddress(module, name);
  }
  if (!address) throw std::runtime_error("missing Glide export " + decorated);
  return std::bit_cast<Result(WINAPI*)(Args...)>(address);
}

struct Session {
  void(WINAPI* shutdown)();
  void(WINAPI* close2)() = nullptr;
  int(WINAPI* close3)(uintptr_t) = nullptr;
  uintptr_t context = 0;

  bool Close() {
    bool ok = true;
    if (context) {
      if (close3) {
        ok = close3(context) != 0;
      } else {
        close2();
      }
      context = 0;
    }
    if (shutdown) {
      shutdown();
      shutdown = nullptr;
    }
    return ok;
  }

  ~Session() {
    if (!Close()) {
      std::fprintf(stderr, "Glide cleanup failed\n");
    }
  }
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--cpu-check") {
      constexpr Size SIZE{640, 480};
      Check(Resolution(SIZE, true) == 7 && Resolution({800, 600}, true) == 8
                && Resolution(SIZE, false) == WINDOWED, "Glide resolution mapping");
      constexpr uint32_t STAMP = 0xa5c361;
      std::vector<uint32_t> pixels(SIZE.width * SIZE.height);
      Pattern{}.Draw(pixels.data(), SIZE.width * 4, SIZE, STAMP, false);
      Check(pixels.front() == 0xffff0000 && pixels[SIZE.width - 1] == 0xff00ff00
                && pixels[pixels.size() - SIZE.width] == 0xff0000ff && pixels.back() == 0xffffff00,
            "ARGB8888 corner markers");
      for (uint32_t bit = 0; bit < 24; ++bit) {
        Check(pixels[16 * SIZE.width + 44 + 8 * bit] == ((STAMP >> bit) & 1 ? 0xffffffff : 0xff000000),
              "Glide source stamp");
      }
      std::printf("{\"event\":\"cpu_check\",\"bits\":%zu,\"large_address_aware\":%u,\"stamp\":%u}\n",
                  sizeof(void*) * 8, static_cast<unsigned>(LegacySource::LargeAddressAware()), STAMP);
      return 0;
    }

    const Options options(argc, argv);
    const bool glide3 = options.api == L"glide3";
    const auto size = options.size;
    const int resolution = Resolution(size, options.modes.startup);
    const auto* dll = (glide3 ? L"Glide3x.dll" : L"Glide2x.dll");
    const LegacyRuntime runtime(dll, options.runtime);
    const auto module = runtime.Module();
    const auto init = Entry<void>(module, "grGlideInit");
    const auto shutdown = Entry<void>(module, "grGlideShutdown");
    const auto select = Entry<void, int>(module, "grSstSelect");
    const auto swap = Entry<void, uint32_t>(module, "grBufferSwap");
    using Write2 = int(WINAPI*)(int, unsigned, unsigned, int, unsigned, unsigned, int, void*);
    using Write3 = int(WINAPI*)(int, unsigned, unsigned, int, unsigned, unsigned, int, int, void*);
    Write2 write2 = nullptr;
    Write3 write3 = nullptr;
    LegacySource source(options);
    const auto before = LegacySource::Now();
    init();
    Session session{.shutdown = shutdown};
    int boards = 0;
    if (glide3) {
      const auto get = Entry<uint32_t, uint32_t, uint32_t, int*>(module, "grGet");
      Check(get(NUM_BOARDS, sizeof(boards), &boards) == sizeof(boards) && boards > 0, "grGet(GR_NUM_BOARDS)");
      session.close3 = Entry<int, uintptr_t>(module, "grSstWinClose");
      write3 = Entry<int, int, unsigned, unsigned, int, unsigned, unsigned, int, int, void*>(module, "grLfbWriteRegion");
      const auto open = Entry<uintptr_t, HWND, int, int, int, int, int, int>(module, "grSstWinOpen");
      select(0);
      session.context = open(source.window, resolution, REFRESH_60_HZ, ARGB, UPPER_LEFT, 2, 0);
    } else {
      // Only the board count is consumed. Allow four board records with
      // a type, four device fields and up to three two-word TMU records.
      std::array<int, 1 + 4 * (1 + 4 + 3 * 2)> hardware{};
      const auto query = Entry<int, int*>(module, "grSstQueryHardware");
      Check(query(hardware.data()) && hardware.front() > 0, "grSstQueryHardware");
      boards = hardware.front();
      session.close2 = Entry<void>(module, "grSstWinClose");
      write2 = Entry<int, int, unsigned, unsigned, int, unsigned, unsigned, int, void*>(module, "grLfbWriteRegion");
      const auto open = Entry<int, HWND, int, int, int, int, int, int>(module, "grSstWinOpen");
      select(0);
      session.context = open(source.window, resolution, REFRESH_60_HZ, ARGB, UPPER_LEFT, 2, 0) != 0;
    }
    const auto after = LegacySource::Now();
    Check(session.context != 0, (options.modes.startup ? "grSstWinOpen(full-screen)" : "grSstWinOpen(windowed)"));
    const uint32_t interval = (options.sync == Vsync::ON ? 1U : 0U);
    const auto mode = [&] {
      std::printf(",\"glide_resolution\":%d,\"glide_swap_interval\":%u,\"glide_swap_returns_void\":true",
                  resolution, interval);
    };
    source.Started(options.api, runtime.Kind(), [&] {
      std::printf(",\"source\":\"sRGB BT.709 D65 ARGB8888\",\"glide_module\":\"%ls\",\"glide_boards\":%d", dll, boards);
      mode();
    });
    source.Mode("created", options.modes.startup, -1, mode, before, after);
    const Pattern pattern;
    std::vector<uint32_t> pixels(static_cast<size_t>(size.width) * size.height);
    const int pitch = static_cast<int>(size.width * 4);
    while (source.Next()) {
      pattern.Draw(pixels.data(), pitch, size, source.frame, options.still);
      int written = 0;
      if (glide3) {
        written = write3(BACK_BUFFER, 0, 0, LFB_ARGB8888, size.width, size.height, FALSE, pitch, pixels.data());
      } else {
        written = write2(BACK_BUFFER, 0, 0, LFB_ARGB8888, size.width, size.height, pitch, pixels.data());
      }
      Check(written != 0, "grLfbWriteRegion(ARGB8888)");
      source.BeforePresent();
      swap(interval);
      source.AfterPresent();
    }
    source.Mode("before_exit", options.modes.startup, -1, mode);
    Check(session.Close(), "grSstWinClose");
    source.Mode("released", false, -1);
    source.Finished([&] { std::printf(",\"lfb_writes\":%u,\"swap_calls\":%u", source.frame, source.frame); });
    return source.quit ? 2 : 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "Glide fixture: %s\n", error.what());
    return 1;
  }
}
