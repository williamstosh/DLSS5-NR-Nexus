/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <dwmapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <stdexcept>
#include <type_traits>

#include "../../hdr/display.hpp"
#include "source_frame.hpp"

namespace {
using Microsoft::WRL::ComPtr;
using nr::test::source::Check;
using nr::test::source::CheckHr;
namespace hdr = renodx::addons::dlss5::hdr;

// Private x64 ABI shared with tools/game-test/hdr_region.py. No filesystem,
// window activation, pointer compositing or writes to the target processes.
struct Identity {
  DWORD pid;
  uint64_t created;
  HWND window;
  const wchar_t* path;
};

struct Request {
  UINT bytes;
  Identity source;
  Identity carrier;
  RECT client;
  RECT region;
};
static_assert(sizeof(Identity) == 32 && sizeof(Request) == 104);

struct Process {
  Identity target;
  std::unique_ptr<void, decltype(&CloseHandle)> handle{nullptr, &CloseHandle};

  void Verify(const RECT& expected) const {
    DWORD pid = 0;
    FILETIME creation{}, exit_time{}, kernel{}, user{};
    wchar_t path[32768]{};
    DWORD length = ARRAYSIZE(path);
    const auto window = target.window;
    Check(handle && GetProcessId(handle.get()) == target.pid
              && WaitForSingleObject(handle.get(), 0) == WAIT_TIMEOUT
              && GetProcessTimes(handle.get(), &creation, &exit_time, &kernel, &user)
              && ((uint64_t{creation.dwHighDateTime} << 32) | creation.dwLowDateTime) == target.created
              && target.path && QueryFullProcessImageNameW(handle.get(), 0, path, &length)
              && _wcsicmp(path, target.path) == 0, "process identity changed");
    DWORD cloaked = 0;
    Check(window && GetWindowThreadProcessId(window, &pid) && pid == target.pid && GetAncestor(window, GA_ROOT) == window
              && IsWindowVisible(window) && !IsIconic(window)
              && SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && !cloaked,
          "window identity or visibility changed");
    RECT actual{};
    POINT origin{};
    Check(GetClientRect(window, &actual) && ClientToScreen(window, &origin)
              && OffsetRect(&actual, origin.x, origin.y) && EqualRect(&actual, &expected), "client bounds changed");
  }
};

bool Contains(const RECT& outer, const RECT& inner) {
  return inner.left < inner.right && inner.top < inner.bottom && outer.left <= inner.left && outer.top <= inner.top
      && outer.right >= inner.right && outer.bottom >= inner.bottom;
}

void CopyRegion(const D3D11_MAPPED_SUBRESOURCE& mapped, UINT width_bytes, UINT height, void* destination) {
  Check(mapped.pData && mapped.RowPitch >= width_bytes, "invalid region row pitch");
  for (size_t row = 0; row < height; ++row) {
    std::memcpy(static_cast<uint8_t*>(destination) + row * width_bytes,
                static_cast<const uint8_t*>(mapped.pData) + row * mapped.RowPitch, width_bytes);
  }
}
}  // namespace

extern "C" __declspec(dllexport) int HdrRegionCpuCheck() noexcept {
  const RECT area{-1920, -100, -640, 620};
  if (!Contains(area, area) || !Contains(area, {-1919, -99, -641, 619}) || Contains(area, {-640, -10, -639, 10})
      || Contains(area, {-1920, -101, -640, 620}) || Contains(area, {-700, 0, -700, 300})) return 1;
  for (const UINT bpp : {4U, 8U}) {
    std::array<uint8_t, 96> padded{};
    std::array<uint8_t, 48> packed{};
    padded[48] = 77;
    padded[48 + bpp * 3 - 1] = 128;
    padded[bpp * 3] = 254;
    CopyRegion({padded.data(), 48, 0}, bpp * 3, 2, packed.data());
    if (packed[bpp * 3] != 77 || packed[bpp * 6 - 1] != 128
        || std::ranges::find(packed, 254) != packed.end()) return 2;
  }
  return 0;
}

extern "C" __declspec(dllexport) int ReadHdrRegion(const Request* request, void* destination, size_t capacity,
                                                  char* receipt, size_t length) noexcept {
  if (!receipt || length < 2048) return 1;
  try {
    Check(request && request->bytes == sizeof(Request) && destination, "invalid capture ABI");
    const auto& area = request->region;
    const auto& client = request->client;
    Check(Contains(client, area), "capture region outside client");
    const int64_t width = static_cast<int64_t>(area.right) - area.left;
    const int64_t height = static_cast<int64_t>(area.bottom) - area.top;
    Check(width <= 8192 && height <= 8192 && width * height <= 33554432 && capacity == width * height * 8ULL,
          "invalid region allocation");
    const auto original = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Check(original != nullptr, "DPI context");
    struct DpiLease {
      DPI_AWARENESS_CONTEXT previous;
      ~DpiLease() { SetThreadDpiAwarenessContext(previous); }
    } dpi{original};
    Process source{request->source}, carrier{request->carrier};
    const bool bridged = carrier.target.pid != 0;
    Check(!bridged || (carrier.target.pid != source.target.pid && carrier.target.created >= source.target.created),
          "invalid output identity");
    for (auto* process : {&source, &carrier}) {
      if (!process->target.pid) continue;
      process->handle.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, process->target.pid));
    }
    const auto foreground = source.target.window;
    const auto visible = (bridged ? carrier.target.window : foreground);
    const auto monitor = MonitorFromRect(&area, MONITOR_DEFAULTTONULL);
    Check(monitor != nullptr, "no visible monitor");
    const auto guard = [&] {
      source.Verify(client);
      Check(GetForegroundWindow() == foreground && MonitorFromRect(&area, MONITOR_DEFAULTTONULL) == monitor,
            "foreground or monitor changed");
      SetLastError(ERROR_SUCCESS);
      const auto style = GetWindowLongPtrW(visible, GWL_EXSTYLE);
      Check(style || GetLastError() == ERROR_SUCCESS, "unknown output style");
      if (bridged) {
        carrier.Verify(client);
        wchar_t name[64]{};
        constexpr auto PASSIVE = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
        BYTE opacity = 0;
        DWORD flags = 0;
        Check(GetClassNameW(visible, name, ARRAYSIZE(name)) && !std::wcscmp(name, L"NRNexusCarrierOutput")
                  && (style & PASSIVE) == PASSIVE && GetLayeredWindowAttributes(visible, nullptr, &opacity, &flags)
                  && flags == LWA_ALPHA && opacity == 255, "unexpected or translucent carrier");
      } else {
        Check(!(style & (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP)),
              "unsupported transparent source");
      }
      RECT window_rect{};
      Check(GetWindowRect(visible, &window_rect) && Contains(window_rect, area), "uncovered client");
      std::unique_ptr<std::remove_pointer_t<HRGN>, decltype(&DeleteObject)> shape(CreateRectRgn(0, 0, 0, 0), &DeleteObject);
      Check(shape != nullptr, "window region query");
      if (GetWindowRgn(visible, shape.get()) != ERROR) {
        RECT opaque{};
        Check(GetRgnBox(shape.get(), &opaque) == SIMPLEREGION && OffsetRect(&opaque, window_rect.left, window_rect.top)
                  && Contains(opaque, area), "nonrectangular window");
      }
      // Ignore only an explicitly invisible or cloaked window. Never inspect
      // a foreign title, process image, text or any window's backing store.
      const auto clear = [&](HWND other) {
        if (!IsWindowVisible(other) || IsIconic(other)) return;
        RECT bounds{}, intersection{};
        Check(GetWindowRect(other, &bounds), "unknown occluder bounds");
        if (!IntersectRect(&intersection, &bounds, &area)) return;
        DWORD cloak = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(other, DWMWA_CLOAKED, &cloak, sizeof(cloak))) && cloak) return;
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(other, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && !alpha) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(other, &pid);
        char reason[160]{};
        std::snprintf(reason, sizeof(reason), "capture region obscured owner=%s overlap=%ld,%ld,%ld,%ld topmost=%u",
                      pid == source.target.pid ? "source" : bridged && pid == carrier.target.pid ? "carrier" : "other",
                      intersection.left - area.left, intersection.top - area.top,
                      intersection.right - area.left, intersection.bottom - area.top,
                      unsigned((GetWindowLongPtrW(other, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0));
        throw std::runtime_error(reason);
      };
      bool output_seen = false;
      HWND current = GetTopWindow(nullptr);
      for (UINT i = 0; current && i < 2048; ++i, current = GetWindow(current, GW_HWNDNEXT)) {
        if (current == visible) {
          output_seen = true;
        }
        if (current == foreground) break;
        if (!output_seen) {
          clear(current);
        }
      }
      Check(output_seen && current == foreground, "output z-order changed");
      current = GetTopWindow(visible);
      for (UINT i = 0; current && i < 2048; ++i, current = GetWindow(current, GW_HWNDNEXT)) {
        clear(current);
      }
      Check(!current && GetForegroundWindow() == foreground, "child or foreground changed");
    };
    guard();
    CheckHr(DwmFlush(), "compositor flush");
    guard();
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput6> output;
    DXGI_OUTPUT_DESC1 description{};
    CheckHr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
    for (UINT i = 0; !output; ++i) {
      CheckHr(factory->EnumAdapters1(i, &adapter), "missing display adapter");
      for (UINT j = 0; ; ++j) {
        ComPtr<IDXGIOutput> candidate;
        const auto hr = adapter->EnumOutputs(j, &candidate);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        CheckHr(hr, "enumerate display");
        const auto desc = hdr::DescribeDisplayOutput(candidate.Get());
        if (desc && desc->Monitor == monitor && desc->AttachedToDesktop) {
          CheckHr(candidate.As(&output), "output6");
          description = *desc;
          break;
        }
      }
    }
    const auto& bounds = description.DesktopCoordinates;
    Check(description.Rotation == DXGI_MODE_ROTATION_IDENTITY && Contains(bounds, area), "split or rotated region");
    const auto brightness = hdr::QueryDisplayBrightness(description);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CheckHr(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                              nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), "capture device");
    constexpr std::array FORMATS{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R10G10B10A2_UNORM,
                                 DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM};
    ComPtr<IDXGIOutputDuplication> duplication;
    guard();
    CheckHr(output->DuplicateOutput1(device.Get(), 0, static_cast<UINT>(FORMATS.size()), FORMATS.data(), &duplication),
            "desktop duplication");
    DXGI_OUTDUPL_DESC duplicate{};
    duplication->GetDesc(&duplicate);
    const auto format = duplicate.ModeDesc.Format;
    Check(std::ranges::find(FORMATS, format) != FORMATS.end()
              && duplicate.ModeDesc.Width == static_cast<UINT>(bounds.right - bounds.left)
              && duplicate.ModeDesc.Height == static_cast<UINT>(bounds.bottom - bounds.top), "desktop format changed");
    const D3D11_TEXTURE2D_DESC staging_desc{.Width = static_cast<UINT>(width), .Height = static_cast<UINT>(height),
        .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    ComPtr<ID3D11Texture2D> staging;
    CheckHr(device->CreateTexture2D(&staging_desc, nullptr, &staging), "region staging");
    const D3D11_BOX box{static_cast<UINT>(area.left - bounds.left), static_cast<UINT>(area.top - bounds.top), 0,
                        static_cast<UINT>(area.right - bounds.left), static_cast<UINT>(area.bottom - bounds.top), 1};
    LARGE_INTEGER frequency{};
    Check(QueryPerformanceFrequency(&frequency), "clock");
    const auto now = [] {
      LARGE_INTEGER counter{};
      QueryPerformanceCounter(&counter);
      return counter.QuadPart;
    };
    const auto begin = now();
    const auto deadline = begin + 2 * frequency.QuadPart;
    while (now() < deadline) {
      guard();
      DXGI_OUTDUPL_FRAME_INFO info{};
      ComPtr<IDXGIResource> resource;
      const auto hr = duplication->AcquireNextFrame(16, &info, &resource);
      if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
      CheckHr(hr, "acquire desktop");
      const auto acquired = now();
      struct FrameLease {
        IDXGIOutputDuplication* output;
        ~FrameLease() { output->ReleaseFrame(); }
      } frame_lease{duplication.Get()};
      guard();
      if (info.LastPresentTime.QuadPart <= begin || acquired > deadline) continue;
      Check(info.LastPresentTime.QuadPart <= acquired && info.AccumulatedFrames && !info.ProtectedContentMaskedOut,
            "masked or invalid desktop update");
      ComPtr<ID3D11Texture2D> texture;
      CheckHr(resource.As(&texture), "display texture");
      D3D11_TEXTURE2D_DESC frame{};
      texture->GetDesc(&frame);
      Check(frame.Width == duplicate.ModeDesc.Width && frame.Height == duplicate.ModeDesc.Height
                && frame.Format == format && frame.SampleDesc.Count == 1, "display changed");
      context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
      D3D11_MAPPED_SUBRESOURCE mapped{};
      CheckHr(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "map region");
      struct MapLease {
        ID3D11DeviceContext* context;
        ID3D11Resource* resource;
        ~MapLease() { context->Unmap(resource, 0); }
      } map_lease{context.Get(), staging.Get()};
      guard();
      const auto current = hdr::DescribeDisplayOutput(output.Get());
      Check(current && current->AttachedToDesktop && current->Monitor == monitor
                && current->ColorSpace == description.ColorSpace && current->Rotation == description.Rotation
                && EqualRect(&current->DesktopCoordinates, &bounds), "display geometry or color changed");
      const auto bpp = (format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8U : 4U);
      CopyRegion(mapped, staging_desc.Width * bpp, staging_desc.Height, destination);
      guard();
      const int count = std::snprintf(receipt, length,
          R"({"format":%u,"output_color":%u,"output_bits":%u,"sdr_white_nits":%.4f,"output_peak_nits":%u,)"
          R"("begin_qpc":%lld,"desktop_qpc":%lld,"acquired_qpc":%lld,"frequency":%lld,"accumulated":%u})",
          static_cast<unsigned>(format), static_cast<unsigned>(description.ColorSpace), description.BitsPerColor,
          brightness.sdr_white_nits, brightness.peak_nits, begin, info.LastPresentTime.QuadPart, acquired,
          frequency.QuadPart, info.AccumulatedFrames);
      Check(count > 0 && static_cast<size_t>(count) < length, "receipt truncated");
      return 0;
    }
    throw std::runtime_error("no fresh desktop update");
  } catch (const std::exception& error) {
    std::snprintf(receipt, length, "%s", error.what());
    return 1;
  }
}
