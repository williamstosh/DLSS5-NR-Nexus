/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <dwmapi.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <format>
#include <string_view>

#include "../../hdr/display.hpp"
#include "source_frame.hpp"

namespace {
using Microsoft::WRL::ComPtr;
using namespace nr::test::source;
namespace fs = std::filesystem;
namespace hdr = renodx::addons::dlss5::hdr;

// No full-frame readback. The default avoids the driver HUD in the upper
// right and checks a frame-specific witness at the bottom centre instead.
constexpr UINT MARK = 8, BITS = 24, BAND = BITS * 8, TEXTURE = 4 * MARK + BAND, STRIP = TEXTURE + BAND;
constexpr std::array FORMATS{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM};

using MarkerBoxes = std::array<D3D11_BOX, 5>;

UINT Destination(UINT i, bool four) {
  return i == 1 && !four ? TEXTURE : i * MARK;
}

MarkerBoxes Regions(UINT x, UINT y, Size size, bool four) {
  MarkerBoxes regions{};
  for (UINT i = 0; i < 4; ++i) {
    const UINT left = x + ((i & 1) ? size.width - 20 : 12);
    const UINT top = y + ((i & 2) ? size.height - 20 : 12);
    regions[i] = {left, top, 0, left + MARK, top + MARK, 1};
  }
  if (!four) {
    const auto left = x + (size.width - BAND) / 2;
    const auto top = y + size.height - 20;
    regions[1] = {left, top, 0, left + BAND, top + MARK, 1};
  }
  regions[4] = {x + 40, y + 12, 0, x + 40 + BAND, y + 12 + MARK, 1};
  return regions;
}

// Test the exact staging copies, including the full width of the frame-code
// band. Desktop coordinates can be negative on secondary monitors.
bool CoversMarker(const RECT& bounds, const RECT& area, const MarkerBoxes& boxes) {
  for (const auto& box : boxes) {
    const auto x = static_cast<int64_t>(area.left);
    const auto y = static_cast<int64_t>(area.top);
    if (bounds.left < x + box.right && bounds.right > x + box.left &&
        bounds.top < y + box.bottom && bounds.bottom > y + box.top) return true;
  }
  return false;
}

using RGB = std::array<float, 3>;
using TextureMeans = std::array<RGB, BITS>;

float Linear(float value) {
  return value <= .04045f ? value / 12.92f : std::pow((value + .055f) / 1.055f, 2.4f);
}

// The lower band is outside the moving rectangle and the corner overrides.
// Render a compact copy of the fixture's 512-pixel periodic tile once. The
// horizontal phase comes only from the decoded stamp, never from a search.
class Reference {
 public:
  explicit Reference(Size size) : x_((size.width - BAND) / 2), height_(128 + (size.height - 128) % PERIOD) {
    pixels_.resize(WIDTH * height_);
    Pattern().Draw(pixels_.data(), WIDTH * 4, {WIDTH, height_}, 0, true);
    for (UINT i = 0; i < linear_.size(); ++i) linear_[i] = Linear(i / 255.f);
  }

  const char* Compare(const TextureMeans& actual, uint32_t stamp, bool fp16) const {
    const auto matches = [&](bool linear, int dx, int dy) {
      float total = 0;
      const auto left = 32 + ((x_ - 32 + stamp + dx) % PERIOD);
      const auto top = height_ - 20 + dy;
      for (UINT cell = 0; cell < BITS; ++cell) {
        RGB mean{};
        for (UINT row = 0; row < MARK; ++row) {
          for (UINT col = 0; col < MARK; ++col) {
            const auto value = pixels_[(top + row) * WIDTH + left + cell * MARK + col];
            for (UINT c = 0; c < 3; ++c) {
              const auto code = (value >> (16 - c * 8)) & 255;
              mean[c] += (linear ? linear_[code] : code / 255.f) / (MARK * MARK);
            }
          }
        }
        for (UINT c = 0; c < 3; ++c) {
          const auto error = std::abs(mean[c] - actual[cell][c]);
          if (error > .045f) return false;
          total += error;
        }
      }
      return total <= .012f * BITS * 3;
    };
    if (matches(fp16, 0, 0)) return "matched";
    // Counterfactuals classify a failure. They never validate a frame.
    if (matches(!fp16, 0, 0)) return "transfer_mismatch";
    for (const int offset : {-1, 1, -2, 2, -4, 4}) {
      if (matches(fp16, offset, 0)) return "x_or_frame_offset";
      if (matches(fp16, 0, offset)) return "y_offset";
    }
    const auto dark = std::count_if(actual.begin(), actual.end(), [](const RGB& rgb) {
      return *std::max_element(rgb.begin(), rgb.end()) < .005f;
    });
    if (dark == BITS) return "dark";
    return dark ? "partially_dark" : "pattern_mismatch";
  }

 private:
  static constexpr UINT PERIOD = 512, WIDTH = 768;
  UINT x_, height_;
  std::array<float, 256> linear_{};
  std::vector<uint32_t> pixels_;
};

struct Result {
  const char* status = "ok";
  uint32_t frame = 0;
  UINT missing = 0, wrong = 0;
  const char* code = "mixed";
  const char* texture = "not_sampled";
};

Result Decode(const D3D11_MAPPED_SUBRESOURCE& surface, DXGI_FORMAT format, float scale, const Reference* reference) {
  const bool fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const UINT bytes = (fp16 ? 8u : 4u);
  Check(surface.pData && surface.RowPitch >= STRIP * bytes && scale > 0 && std::isfinite(scale)
            && std::find(FORMATS.begin(), FORMATS.end(), format) != FORMATS.end(), "invalid probe surface");
  const auto mean = [&](UINT x, UINT width) {
    std::array<float, 3> channels{};
    for (UINT y = 0; y < MARK; ++y) {
      const auto* row = static_cast<const uint8_t*>(surface.pData) + static_cast<size_t>(y) * surface.RowPitch;
      for (UINT col = x; col < x + width; ++col) {
        for (UINT c = 0; c < 3; ++c) {
          float value = 0;
          if (fp16) {
            DirectX::PackedVector::HALF bits{};
            std::memcpy(&bits, row + col * bytes + c * 2, sizeof(bits));
            value = DirectX::PackedVector::XMConvertHalfToFloat(bits) / scale;
          } else {
            value = row[col * bytes + (format == DXGI_FORMAT_B8G8R8A8_UNORM ? 2 - c : c)] / 255.f;
          }
          Check(std::isfinite(value), "non-finite marker");
          channels[c] += value / (width * MARK);
        }
      }
    }
    return channels;
  };
  Result result;
  constexpr std::array expected{4u, 2u, 1u, 6u};
  std::array<UINT, 4> masks{};
  for (UINT i = 0; i < masks.size(); ++i) {
    if (reference && i == 1) continue;
    const auto channels = mean(i * MARK, MARK);
    const float peak = *std::max_element(channels.begin(), channels.end());
    if (peak < .25f) {
      result.missing |= 1U << i;
      continue;
    }
    for (UINT c = 0; c < 3; ++c) {
      if (channels[c] > .5f * peak) masks[i] |= 4U >> c;
    }
    if (masks[i] != expected[i]) result.wrong |= 1U << i;
  }
  const auto orientation = [&](std::array<UINT, 4> test) {
    if (reference) test[1] = 0;
    return masks == test;
  };
  if (result.missing) result.status = "missing_corner";
  else if (orientation({1u, 6u, 4u, 2u})) result.status = "vertical_flip";
  else if (orientation({2u, 4u, 6u, 1u})) result.status = "horizontal_flip";
  else if (orientation({6u, 1u, 2u, 4u})) result.status = "rotated_180";
  else if (orientation({1u, 2u, 4u, 3u})) result.status = "red_blue_swapped";
  else if (result.wrong) result.status = "wrong_corners";

  bool ambiguous = false;
  for (UINT bit = 0; bit < BITS; ++bit) {
    // Only the four interior columns contribute to each bit decision.
    const auto channels = mean(4 * MARK + bit * 8 + 2, 4);
    const bool white = *std::min_element(channels.begin(), channels.end()) >= .55f;
    if (!white && *std::max_element(channels.begin(), channels.end()) > .18f) ambiguous = true;
    if (white) result.frame |= 1u << bit;
  }
  if (ambiguous) result.code = "ambiguous";
  else if (!result.frame) result.code = "all_zero";
  else if (result.frame == 0xffffff) result.code = "all_one";
  if (reference) {
    TextureMeans cells{};
    for (UINT i = 0; i < BITS; ++i) cells[i] = mean(TEXTURE + i * MARK, MARK);
    result.texture = reference->Compare(cells, result.frame, fp16);
  }
  if (!result.missing && !result.wrong) {
    if (ambiguous) result.status = "ambiguous_frame_code";
    else if (reference && std::string_view(result.texture) != "matched") result.status = "texture_mismatch";
  }
  return result;
}

struct Target {
  DWORD pid;
  uint64_t created;
  HWND window;
  const wchar_t* class_name;
  fs::path path;
  std::unique_ptr<void, decltype(&CloseHandle)> process{nullptr, &CloseHandle};

  bool Bound() const {
    DWORD actual_pid = 0;
    FILETIME creation{}, exit_time{}, kernel{}, user{};
    wchar_t image[32768]{}, name[64]{};
    DWORD length = ARRAYSIZE(image);
    return process && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT && GetProcessId(process.get()) == pid
        && GetProcessTimes(process.get(), &creation, &exit_time, &kernel, &user)
        && ((uint64_t{creation.dwHighDateTime} << 32) | creation.dwLowDateTime) == created
        && QueryFullProcessImageNameW(process.get(), 0, image, &length) && _wcsicmp(image, path.c_str()) == 0
        && GetWindowThreadProcessId(window, &actual_pid) && actual_pid == pid
        && GetClassNameW(window, name, ARRAYSIZE(name)) && std::wcscmp(name, class_name) == 0
        && GetAncestor(window, GA_ROOT) == window;
  }

  bool Current() const {
    DWORD cloaked = 0;
    return Bound() && IsWindowVisible(window) && !IsIconic(window)
        && SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && !cloaked;
  }
};

RECT Client(HWND window) {
  POINT origin{};
  RECT bounds{};
  Check(GetClientRect(window, &bounds) && ClientToScreen(window, &origin)
            && OffsetRect(&bounds, origin.x, origin.y), "client position");
  return bounds;
}

// Query only the geometry/visibility needed to reject a covered sample.
// Never inspect a foreign window's title, owner or contents.
bool Covered(const Target& source, const Target& carrier, const RECT& area, const MarkerBoxes& boxes) {
  Check(source.Current(), "source identity changed");
  Check(carrier.Current(), "carrier identity changed");
  Check(GetForegroundWindow() == source.window, "source foreground lost");
  const auto source_rect = Client(source.window);
  const auto output_rect = Client(carrier.window);
  Check(EqualRect(&area, &source_rect) && EqualRect(&area, &output_rect), "capture geometry changed");
  DWORD cloaked = 0, flags = 0;
  BYTE opacity = 0;
  constexpr auto passive = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
  Check(GetLayeredWindowAttributes(carrier.window, nullptr, &opacity, &flags) && flags == LWA_ALPHA && opacity == 255
            && (GetWindowLongPtrW(carrier.window, GWL_EXSTYLE) & passive) == passive, "carrier hidden or interactive");
  bool output_seen = false;
  bool covered = false;
  HWND window = GetTopWindow(nullptr);
  for (UINT index = 0; window && index < 2048; ++index, window = GetWindow(window, GW_HWNDNEXT)) {
    if (window == source.window) break;
    if (window == carrier.window) {
      output_seen = true;
      continue;
    }
    if (covered || output_seen || !IsWindowVisible(window) || IsIconic(window)) continue;
    RECT bounds{};
    Check(GetWindowRect(window, &bounds), "unknown window bounds");
    if (IsRectEmpty(&bounds) || !CoversMarker(bounds, area, boxes)) continue;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
    if (GetLayeredWindowAttributes(window, nullptr, &opacity, &flags) && (flags & LWA_ALPHA) && !opacity) continue;
    covered = true;
  }
  Check(output_seen && window == source.window, "carrier is not above fixture");
  return covered;
}

bool Topmost(HWND window) {
  SetLastError(ERROR_SUCCESS);
  const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
  Check(style || GetLastError() == ERROR_SUCCESS, "unknown fixture z-order");
  return (style & WS_EX_TOPMOST) != 0;
}

// The carrier follows its source in Display::Update. Only raise the verified
// source, and only before duplication starts. The parent can remove the same
// lease after a timeout, even if the foreground changed or the window hid.
constexpr wchar_t PIN_OWNER[] = L"NRNexusFixture.MarkerProbe.Owner";
constexpr UINT PIN_FLAGS = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;

void Restore(const Target& source, const Target& carrier, HANDLE owner) {
  Check(source.Bound(), "restore source identity changed");
  if (GetPropW(source.window, PIN_OWNER) != owner) return;
  if (Topmost(source.window)) {
    Check(source.Bound() && SetWindowPos(source.window, HWND_NOTOPMOST, 0, 0, 0, 0, PIN_FLAGS), "release source pin");
  }
  const auto deadline = GetTickCount64() + 750;
  while (carrier.Bound() && Topmost(carrier.window) && GetTickCount64() < deadline) Sleep(5);
  if (carrier.Bound() && Topmost(carrier.window)) {
    Check(carrier.Bound() && SetWindowPos(carrier.window, HWND_NOTOPMOST, 0, 0, 0, 0, PIN_FLAGS), "release carrier pin");
  }
  Check(source.Bound() && !Topmost(source.window) && (!carrier.Bound() || !Topmost(carrier.window))
            && RemovePropW(source.window, PIN_OWNER) == owner, "pin release not confirmed");
}

struct PinLease {
  const Target& source;
  const Target& carrier;
  HANDLE owner = nullptr;

  ~PinLease() {
    if (!owner) return;
    try {
      Restore(source, carrier, owner);
    } catch (...) {
      std::fputs("Source pin recovery required.\n", stderr);
    }
  }
};

int64_t Counter() {
  LARGE_INTEGER value{};
  QueryPerformanceCounter(&value);
  return value.QuadPart;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--cpu-check") {
      constexpr float WHITE = 203.f / 80.f;
      const Pattern pattern;
      for (const Size size : {Size{320, 128}, Size{640, 360}, Size{1280, 720}, Size{1921, 1081}}) {
        const Reference reference(size);
        std::vector<uint32_t> pixels(size.width * size.height);
        for (const bool four : {true, false}) {
          const auto boxes = Regions(0, 0, size, four);
          for (const RECT area : {RECT{0, 0, 640, 360}, RECT{-1920, -480, -1280, -120}}) {
            const auto hits = [&](LONG x, LONG y, LONG width, LONG height) {
              return CoversMarker({area.left + x, area.top + y, area.left + x + width, area.top + y + height}, area, boxes);
            };
            Check(!hits(0, 20, size.width, size.height - 40) && !hits(20, 12, 20, 8)
                      && !hits(232, 12, size.width - 252, 8), "non-sampled overlap rejected");
            Check(hits(size.width - 32, 0, 32, 32) == four && hits(size.width / 2, size.height - 16, 1, 1) != four,
                  "wrong HUD footprint");
            Check(hits(0, 0, size.width, size.height) && hits(-100, -100, 113, 113) && hits(231, 19, 1, 1),
                  "sample overlap missed");
            for (const auto& box : boxes) {
              Check(hits(box.left, box.top, 1, 1) && hits(box.right - 1, box.bottom - 1, 1, 1)
                        && !hits(box.right, box.bottom - 1, 1, 1) && !hits(box.left, box.bottom, 1, 1),
                    "sample boundary mismatch");
            }
          }
          for (const uint32_t code : {0u, 1u, 0x5ac406u, 0xffffffu}) {
            pattern.Draw(pixels.data(), size.width * 4, size, code, false);
            for (const auto format : FORMATS) {
              const bool fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
              const UINT bytes = fp16 ? 8u : 4u;
              const UINT pitch = STRIP * bytes + 32;
              std::vector<uint8_t> strip(pitch * MARK);
              const auto write = [&](UINT i, bool linear, int offset) {
                const auto& box = boxes[i];
                for (UINT y = 0; y < MARK; ++y) {
                  for (UINT x = 0; x < box.right - box.left; ++x) {
                    const auto color = pixels[(box.top + y) * size.width + box.left + x + offset];
                    for (UINT c = 0; c < 3; ++c) {
                      const auto value = static_cast<uint8_t>(color >> (16 - c * 8));
                      auto* pixel = strip.data() + y * pitch + (Destination(i, four) + x) * bytes;
                      if (fp16) {
                        const auto input = value / 255.f;
                        const auto packed = DirectX::PackedVector::XMConvertFloatToHalf((linear ? Linear(input) : input) * WHITE);
                        std::memcpy(pixel + c * 2, &packed, sizeof(packed));
                      } else {
                        pixel[format == DXGI_FORMAT_B8G8R8A8_UNORM ? 2 - c : c] = value;
                      }
                    }
                  }
                }
              };
              for (UINT i = 0; i < boxes.size(); ++i) write(i, fp16, 0);
              const auto decode = [&](DXGI_FORMAT fmt) {
                return Decode({strip.data(), pitch, 0}, fmt, WHITE, four ? nullptr : &reference);
              };
              const auto result = decode(format);
              Check(std::string_view(result.status) == "ok" && result.frame == code, "synthesized frame mismatch");
              if (!four && fp16) {
                write(1, false, 0);
                Check(std::string_view(decode(format).texture) == "transfer_mismatch", "transfer mismatch not detected");
                write(1, true, 4);
                Check(std::string_view(decode(format).status) == "texture_mismatch", "wrong frame texture accepted");
              }
              if (format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                Check(std::string_view(decode(DXGI_FORMAT_R8G8B8A8_UNORM).status) == "red_blue_swapped", "channel swap not detected");
                for (UINT y = 0; y < MARK; ++y) std::memset(strip.data() + y * pitch, 0, MARK * bytes);
                Check(decode(format).missing == 1u, "missing TL not localized");
                write(0, false, 0);
                for (UINT y = 0; y < MARK; ++y) {
                  auto* row = strip.data() + y * pitch;
                  std::swap_ranges(row, row + MARK * 8, row + MARK * 8);
                  if (!four) std::memset(row + 3 * MARK * bytes, 0, MARK * bytes);
                  if (!four) {
                    for (UINT k = 0; k < MARK; ++k) row[(3 * MARK + k) * bytes + 1] = 255;
                  }
                }
                Check(std::string_view(decode(format).status) == "vertical_flip", "vertical flip not detected");
                std::fill(strip.begin(), strip.end(), uint8_t{0});
                const auto black = decode(format);
                Check(black.missing == (four ? 15u : 13u) && std::string_view(black.code) == "all_zero",
                      "black frame not localized");
              }
            }
          }
        }
      }
      std::puts("CPU: signed ROI, HUD exclusion, legacy four corners, stamp, lower RGB, transfer, alignment and orientation passed");
      return 0;
    }
    const bool recover = argc == 15 && std::wstring_view(argv[13]) == L"--recover";
    Check(argc == 13 || recover, "expected run name, source+helper PID/creation/HWND, size, samples, deadline, scope");
    const bool four = std::wstring_view(argv[12]) == L"four_corners";
    Check(four || std::wstring_view(argv[12]) == L"lower_pattern", "invalid sample scope");
    const auto* scope = four ? "four_corners" : "lower_pattern";
    const auto number = [&](int index, uint64_t lower, uint64_t upper) {
      uint64_t value = 0;
      for (const auto c : std::wstring_view(argv[index])) {
        Check(c >= L'0' && c <= L'9' && value <= (UINT64_MAX - (c - L'0')) / 10, "invalid decimal argument");
        value = value * 10 + (c - L'0');
      }
      Check(value >= lower && value <= upper, "argument out of range");
      return value;
    };
    const std::wstring_view name(argv[1]);
    Check(!name.empty() && name.size() <= 128
              && name.find_first_not_of(L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-." ) == name.npos
              && name.front() != L'.' && name.back() != L'.', "invalid fixture run name");
    wchar_t path[32768]{};
    const auto length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    Check(length && length < ARRAYSIZE(path), "missing probe identity");
    const auto harness = fs::path(path).parent_path().parent_path();
    const auto root = harness.parent_path().parent_path().parent_path();
    Check(harness == root / "tmp/cross-api/display" && fs::is_regular_file(root / "tests/cross_api/visible_probe.cpp"),
          "probe outside project");
    const auto run = root / "tmp/cross-api/pipeline" / name;
    Target source{static_cast<DWORD>(number(2, 1, MAXDWORD)), number(3, 1, INT64_MAX),
                  reinterpret_cast<HWND>(number(4, 1, UINTPTR_MAX)), L"NexusSourceFixture", run / "source_app.exe"};
    Target carrier{static_cast<DWORD>(number(5, 1, MAXDWORD)), number(6, source.created, INT64_MAX),
                   reinterpret_cast<HWND>(number(7, 1, UINTPTR_MAX)), L"NRNexusCarrierOutput",
                   run / "NR-Nexus-Carrier/nexus-carrier.exe"};
    Check(source.pid != carrier.pid, "not a cross-process session");
    for (auto* target : {&source, &carrier}) {
      target->path.make_preferred();
      for (auto entry = target->path; entry != entry.root_path(); entry = entry.parent_path()) {
        const auto attributes = GetFileAttributesW(entry.c_str());
        Check(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT), "unsafe fixture path");
      }
      target->process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, target->pid));
    }
    const Size size{static_cast<UINT>(number(8, 320, 8192)), static_cast<UINT>(number(9, 128, 8192))};
    const auto samples = number(10, 2, 240);
    const auto timeout = static_cast<int64_t>(number(11, 100, 10000));
    Check(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr, "DPI setup");
    if (recover) {
      Restore(source, carrier, reinterpret_cast<HANDLE>(number(14, 1, MAXDWORD)));
      return 0;
    }
    Check(source.Current() && carrier.Current(), "unbound fixture windows");
    const auto area = Client(source.window);
    Check(area.right - area.left == static_cast<LONG>(size.width) && area.bottom - area.top == static_cast<LONG>(size.height),
          "non-native fixture size");
    const auto local_boxes = Regions(0, 0, size, four);
    const Reference reference(size);
    const auto guard = [&] {
      Check(!Covered(source, carrier, area, local_boxes), "carrier markers obscured");
    };
    const bool pinned = Covered(source, carrier, area, local_boxes);
    PinLease lease{source, carrier};
    if (pinned) {
      Check(!Topmost(source.window) && !Topmost(carrier.window) && !GetPropW(source.window, PIN_OWNER)
                && source.Current() && carrier.Current() && GetForegroundWindow() == source.window,
            "cannot raise occupied fixture");
      lease.owner = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentProcessId()));
      Check(SetPropW(source.window, PIN_OWNER, lease.owner), "register source pin");
      Check(source.Current() && GetForegroundWindow() == source.window
                && SetWindowPos(source.window, HWND_TOPMOST, 0, 0, 0, 0, PIN_FLAGS), "raise source");
      const auto until = GetTickCount64() + 750;
      while (carrier.Current() && !Topmost(carrier.window) && GetTickCount64() < until) Sleep(5);
      Check(source.Current() && carrier.Current() && Topmost(source.window) && Topmost(carrier.window),
            "carrier did not follow source pin");
      guard();
    }
    CheckHr(DwmFlush(), "compositor did not settle");
    guard();
    const auto monitor = MonitorFromRect(&area, MONITOR_DEFAULTTONULL);
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput6> output;
    DXGI_OUTPUT_DESC1 description{};
    CheckHr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
    for (UINT i = 0; !output; ++i) {
      CheckHr(factory->EnumAdapters1(i, &adapter), "no matching adapter");
      for (UINT j = 0; ; ++j) {
        ComPtr<IDXGIOutput> candidate;
        const auto hr = adapter->EnumOutputs(j, &candidate);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        CheckHr(hr, "enumerate output");
        const auto desc = hdr::DescribeDisplayOutput(candidate.Get());
        if (desc && desc->Monitor == monitor && desc->AttachedToDesktop) {
          CheckHr(candidate.As(&output), "output6");
          description = *desc;
          break;
        }
      }
    }
    const auto& bounds = description.DesktopCoordinates;
    Check(description.Rotation == DXGI_MODE_ROTATION_IDENTITY && area.left >= bounds.left && area.top >= bounds.top
              && area.right <= bounds.right && area.bottom <= bounds.bottom, "rotated or split output");
    const auto brightness = hdr::QueryDisplayBrightness(description);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CheckHr(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                              nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), "capture device");
    ComPtr<IDXGIOutputDuplication> duplication;
    guard();
    CheckHr(output->DuplicateOutput1(device.Get(), 0, static_cast<UINT>(FORMATS.size()), FORMATS.data(), &duplication),
            "desktop duplication");
    DXGI_OUTDUPL_DESC duplicate{};
    duplication->GetDesc(&duplicate);
    const auto format = duplicate.ModeDesc.Format;
    Check(std::find(FORMATS.begin(), FORMATS.end(), format) != FORMATS.end()
              && duplicate.ModeDesc.Width == static_cast<UINT>(bounds.right - bounds.left)
              && duplicate.ModeDesc.Height == static_cast<UINT>(bounds.bottom - bounds.top), "invalid desktop format");
    const float white = (brightness.hdr_active && format == DXGI_FORMAT_R16G16B16A16_FLOAT
                         ? brightness.sdr_white_nits / 80.f : 1.f);
    Check(white > 0, "unknown desktop white");
    const auto boxes = Regions(area.left - bounds.left, area.top - bounds.top, size, four);
    const D3D11_TEXTURE2D_DESC staging_desc{.Width = STRIP, .Height = MARK, .MipLevels = 1, .ArraySize = 1,
        .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    ComPtr<ID3D11Texture2D> strip;
    CheckHr(device->CreateTexture2D(&staging_desc, nullptr, &strip), "marker staging");
    LARGE_INTEGER frequency{};
    Check(QueryPerformanceFrequency(&frequency), "clock");
    const auto start = Counter();
    const auto deadline = start + timeout * frequency.QuadPart / 1000;
    int64_t last_present = start;
    uint32_t last_code = 0, accepted = 0, repeats = 0;
    const char* failure = nullptr;
    UINT observations = 0;
    std::string rows;
    while (accepted < samples && Counter() < deadline) {
      guard();
      DXGI_OUTDUPL_FRAME_INFO info{};
      ComPtr<IDXGIResource> resource;
      const auto hr = duplication->AcquireNextFrame(20, &info, &resource);
      if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
      CheckHr(hr, "acquire desktop");
      const auto acquired = Counter();
      struct FrameLease {
        IDXGIOutputDuplication* owner;
        ~FrameLease() { owner->ReleaseFrame(); }
      } frame_lease{duplication.Get()};
      guard();
      if (info.LastPresentTime.QuadPart <= last_present || acquired > deadline) continue;
      Check(!info.ProtectedContentMaskedOut && info.LastPresentTime.QuadPart <= acquired, "masked or invalid frame");
      last_present = info.LastPresentTime.QuadPart;
      ComPtr<ID3D11Texture2D> texture;
      CheckHr(resource.As(&texture), "display texture");
      D3D11_TEXTURE2D_DESC frame{};
      texture->GetDesc(&frame);
      Check(frame.Format == format && frame.Width == duplicate.ModeDesc.Width && frame.Height == duplicate.ModeDesc.Height,
            "display changed");
      for (UINT i = 0; i < boxes.size(); ++i) {
        context->CopySubresourceRegion(strip.Get(), 0, Destination(i, four), 0, 0, texture.Get(), 0, &boxes[i]);
      }
      D3D11_MAPPED_SUBRESOURCE mapped{};
      CheckHr(context->Map(strip.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read marker strip");
      Result result;
      try {
        guard();
        result = Decode(mapped, format, white, four ? nullptr : &reference);
      } catch (...) {
        context->Unmap(strip.Get(), 0);
        throw;
      }
      context->Unmap(strip.Get(), 0);
      guard();
      if (failure || std::string_view(result.status) != "ok") {
        // Report only categorical outcomes, never pixel values, geometry of
        // other windows or an unverified frame number. Subsequent observations
        // distinguish transients from persistent failures, never rescue a run.
        if (!failure) failure = result.status;
        std::fprintf(stderr, "marker scope=%s index=%u status=%s missing=%u wrong=%u code=%s texture=%s "
                             "format=%u output_color=%u hdr=%u pinned=%u accumulated=%u\n",
                     scope, observations, result.status, result.missing, result.wrong, result.code, result.texture,
                     static_cast<UINT>(format), static_cast<UINT>(description.ColorSpace),
                     static_cast<UINT>(brightness.hdr_active), static_cast<UINT>(pinned),
                     static_cast<UINT>(info.AccumulatedFrames > 1));
        if (++observations == 4) break;
        continue;
      }
      if (accepted && result.frame == last_code) {
        ++repeats;
        continue;
      }
      Check(!accepted || ((result.frame - last_code) & 0xffffffu) < 0x800000u, "frame code reversed");
      last_code = result.frame;
      if (accepted++) rows += ',';
      rows += std::format(R"({{"frame":{},"desktop_qpc":{},"acquired_qpc":{},"accumulated":{},"texture":"{}"}})",
                          result.frame, last_present, acquired, info.AccumulatedFrames, result.texture);
    }
    guard();
    if (failure) throw std::runtime_error(failure);
    Check(accepted == samples, "not enough distinct visible frame codes");
    duplication.Reset();
    if (pinned) {
      Check(source.Bound() && GetPropW(source.window, PIN_OWNER) == lease.owner, "source pin ownership lost");
      Restore(source, carrier, lease.owner);
      lease.owner = nullptr;
    }
    std::puts(std::format(R"({{"schema":1,"evidence":"desktop_duplication","source_pid":{},"processor_pid":{},)"
                          R"("source_window":{},"output_window":{},"source_created":{},"processor_created":{},)"
                          R"("width":{},"height":{},"format":{},"hdr_active":{},"sdr_white_nits":{},"frequency":{},)"
                          R"("orientation":"upright","scope":"{}","corner_mask":{},"temporary_topmost":{},)"
                          R"("distinct":{},"repeats":{},"samples":[{}]}})",
                          source.pid, carrier.pid, reinterpret_cast<uintptr_t>(source.window),
                          reinterpret_cast<uintptr_t>(carrier.window), source.created, carrier.created,
                          size.width, size.height, static_cast<UINT>(format), brightness.hdr_active, brightness.sdr_white_nits,
                          frequency.QuadPart, scope, four ? 15u : 13u, pinned, accepted, repeats, rows).c_str());
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "Visible probe failed: %s\n", error.what());
    return 1;
  }
}
