/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <d3d9on12.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "source_depth_dx9.hpp"
#include "source_depth_dx10.hpp"
#include "source_depth_dx11.hpp"
#include "source_depth_dx12.hpp"
#include "source_display.hpp"
#include "source_frame.hpp"
#include "source_fsr2_dx12.hpp"
#include "source_scene_dx11.hpp"
#include "source_signal.hpp"

namespace nr::test::source {

using Microsoft::WRL::ComPtr;

// Always relinquish DXGI exclusivity before releasing the last swapchain
// reference, even if resource creation or a later draw throws.
struct DxgiMode {
  IDXGISwapChain* chain = nullptr;
  bool requested = false;
  HRESULT creation = E_PENDING;
  HRESULT resized = E_PENDING;

  ~DxgiMode() {
    if (chain && requested) {
      chain->SetFullscreenState(FALSE, nullptr);
    }
  }

  HRESULT Change(bool exclusive, HMONITOR monitor) {
    ComPtr<IDXGIOutput> output;
    if (exclusive) {
      CheckHr(chain->GetContainingOutput(&output), "GetContainingOutput");
      DXGI_OUTPUT_DESC desc{};
      CheckHr(output->GetDesc(&desc), "GetDesc(output)");
      Check(desc.Monitor == monitor && desc.AttachedToDesktop, "unexpected exclusive output");
    }
    const auto hr = chain->SetFullscreenState(exclusive, output.Get());
    if (hr == S_OK) {
      requested = exclusive;
    }
    return hr;
  }

  void Print(HMONITOR monitor) const {
    DXGI_SWAP_CHAIN_DESC desc{};
    BOOL state = FALSE;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGISwapChain1> modern;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC full{};
    const auto desc_hr = chain->GetDesc(&desc);
    const auto state_hr = chain->GetFullscreenState(&state, &output);
    const auto query = chain->QueryInterface(IID_PPV_ARGS(&modern));
    const auto full_hr = (SUCCEEDED(query) ? modern->GetFullscreenDesc(&full) : query);
    DXGI_OUTPUT_DESC target{};
    const auto target_hr = (output ? output->GetDesc(&target) : E_NOINTERFACE);
    std::printf(",\"desc_hr\":%ld,\"fullscreen_state_hr\":%ld,\"fullscreen_desc_hr\":%ld", desc_hr, state_hr, full_hr);
    if (desc_hr == S_OK) {
      std::printf(",\"desc_windowed\":%d,\"desc_width\":%u,\"desc_height\":%u,\"desc_format\":%u,"
                  "\"desc_hwnd\":%llu,\"desc_refresh\":[%u,%u],\"desc_scaling\":%u,\"desc_flags\":%u",
                  desc.Windowed, desc.BufferDesc.Width, desc.BufferDesc.Height, static_cast<unsigned>(desc.BufferDesc.Format),
                  static_cast<uint64_t>(reinterpret_cast<uintptr_t>(desc.OutputWindow)), desc.BufferDesc.RefreshRate.Numerator,
                  desc.BufferDesc.RefreshRate.Denominator, static_cast<unsigned>(desc.BufferDesc.Scaling), desc.Flags);
    }
    if (state_hr == S_OK) {
      std::printf(",\"fullscreen_state\":%d,\"fullscreen_target\":%u", state, static_cast<unsigned>(output != nullptr));
    }
    if (target_hr == S_OK) {
      std::printf(",\"fullscreen_target_matches\":%u", static_cast<unsigned>(target.Monitor == monitor));
    }
    if (full_hr == S_OK) {
      std::printf(",\"fullscreen_desc_windowed\":%d,\"fullscreen_desc_refresh\":[%u,%u],\"fullscreen_desc_scaling\":%u",
                  full.Windowed, full.RefreshRate.Numerator, full.RefreshRate.Denominator, static_cast<unsigned>(full.Scaling));
    }
    if (modern) {
      DXGI_SWAP_CHAIN_DESC1 one{};
      if (modern->GetDesc1(&one) == S_OK) {
        std::printf(",\"desc1_scaling\":%u", static_cast<unsigned>(one.Scaling));
      }
    }
  }
};

inline ComPtr<IDXGIAdapter> FindAdapter(IDXGIFactory* factory, uint32_t requested) {
  if (!requested) return {};
  for (UINT index = 0;; ++index) {
    ComPtr<IDXGIAdapter> candidate;
    const auto result = factory->EnumAdapters(index, &candidate);
    Check(result != DXGI_ERROR_NOT_FOUND, "requested DXGI vendor unavailable");
    CheckHr(result, "EnumAdapters");
    DXGI_ADAPTER_DESC desc{};
    CheckHr(candidate->GetDesc(&desc), "GetDesc(adapter)");
    if (desc.VendorId == requested) return candidate;
  }
}

inline void ReadAdapter(IDXGIAdapter* actual, Renderer* renderer) {
  DXGI_ADAPTER_DESC desc{};
  CheckHr(actual->GetDesc(&desc), "GetDesc(render adapter)");
  renderer->vendor_id = desc.VendorId;
  renderer->device_id = desc.DeviceId;
  renderer->luid = desc.AdapterLuid;
}

class Dx9 final : public Renderer {
 public:
  enum class Api { CLASSIC, EX, ON12 };

  Dx9(HWND window, Api api, Vsync sync, HMONITOR monitor = nullptr, DepthSchedule depth = {})
      : Renderer(sync), extended_(api != Api::CLASSIC), schedule_(depth) {
    parameters_.hDeviceWindow = window;
    parameters_.Windowed = TRUE;
    parameters_.SwapEffect = D3DSWAPEFFECT_DISCARD;
    parameters_.BackBufferFormat = D3DFMT_A8R8G8B8;
    parameters_.BackBufferCount = 1;
    if (extended_) {
      ComPtr<IDirect3D9Ex> ex;
      if (api == Api::ON12) {
        D3D9ON12_ARGS args{.Enable9On12 = TRUE};
        CheckHr(Direct3DCreate9On12Ex(D3D_SDK_VERSION, &args, 1, &ex), "Direct3DCreate9On12Ex");
      } else {
        CheckHr(Direct3DCreate9Ex(D3D_SDK_VERSION, &ex), "Direct3DCreate9Ex");
      }
      api_ = ex;
    } else {
      api_.Attach(Direct3DCreate9(D3D_SDK_VERSION));
      Check(api_ != nullptr, "Direct3DCreate9");
    }
    if (monitor) {
      const auto count = api_->GetAdapterCount();
      while (ordinal_ < count && api_->GetAdapterMonitor(ordinal_) != monitor) {
        ++ordinal_;
      }
      Check(ordinal_ < count, "D3D9 adapter does not own the current display");
    }
    if (extended_) {
      ComPtr<IDirect3D9Ex> ex;
      CheckHr(api_.As(&ex), "IDirect3D9Ex");
      D3DADAPTER_IDENTIFIER9 adapter{};
      CheckHr(ex->GetAdapterIdentifier(ordinal_, 0, &adapter), "GetAdapterIdentifier");
      CheckHr(ex->GetAdapterLUID(ordinal_, &luid), "GetAdapterLUID");
      vendor_id = adapter.VendorId;
      device_id = adapter.DeviceId;
    }
  }

  ~Dx9() override {
    if (device_ && schedule_.enabled) {
      device_->SetDepthStencilSurface(nullptr);
    }
  }

  template <class Mode>
  static bool Matches(const Mode& candidate, const D3DDISPLAYMODE& desktop, Size requested) {
    return candidate.Width == requested.width && candidate.Height == requested.height
        && candidate.RefreshRate == desktop.RefreshRate && candidate.Format == desktop.Format;
  }

  void SetDesktop(const DesktopMode* desktop, Size requested = {}) {
    if (!desktop) {
      parameters_.Windowed = TRUE;
      parameters_.FullScreen_RefreshRateInHz = 0;
      return;
    }
    Check(api_->GetAdapterMonitor(ordinal_) == desktop->monitor, "D3D9 output changed");
    D3DDISPLAYMODE current{};
    CheckHr(api_->GetAdapterDisplayMode(ordinal_, &current), "GetAdapterDisplayMode");
    const auto size = desktop->Dimensions();
    Check(current.Width == size.width && current.Height == size.height && current.RefreshRate,
          "D3D9 adapter mode does not match desktop");
    const bool custom = requested.width != 0;
    if (!custom) requested = size;
    bool supported = false;
    for (UINT i = 0, count = api_->GetAdapterModeCount(ordinal_, current.Format); i < count; ++i) {
      D3DDISPLAYMODE candidate{};
      CheckHr(api_->EnumAdapterModes(ordinal_, current.Format, i, &candidate), "EnumAdapterModes");
      if (Matches(candidate, current, requested)) {
        supported = true;
        break;
      }
    }
    Check(supported, "D3D9 requested fullscreen mode not enumerated at the desktop refresh");
    CheckHr(api_->CheckDeviceType(ordinal_, D3DDEVTYPE_HAL, current.Format, D3DFMT_A8R8G8B8, FALSE),
            "D3D9 fullscreen back buffer format");
    if (extended_) {
      ComPtr<IDirect3D9Ex> ex;
      CheckHr(api_.As(&ex), "IDirect3D9Ex");
      fullscreen_.Size = sizeof(fullscreen_);
      CheckHr(ex->GetAdapterDisplayModeEx(ordinal_, &fullscreen_, nullptr), "GetAdapterDisplayModeEx");
      Check(fullscreen_.Width == current.Width && fullscreen_.Height == current.Height
                && fullscreen_.RefreshRate == current.RefreshRate && fullscreen_.Format == current.Format,
            "D3D9Ex display changed while selecting mode");
      if (custom) {
        const D3DDISPLAYMODEFILTER filter{sizeof(filter), current.Format, fullscreen_.ScanLineOrdering};
        bool found = false;
        for (UINT i = 0, count = ex->GetAdapterModeCountEx(ordinal_, &filter); i < count; ++i) {
          D3DDISPLAYMODEEX candidate{.Size = sizeof(candidate)};
          CheckHr(ex->EnumAdapterModesEx(ordinal_, &filter, i, &candidate), "EnumAdapterModesEx");
          if (Matches(candidate, current, requested)) {
            fullscreen_ = candidate;
            found = true;
            break;
          }
        }
        Check(found, "D3D9Ex requested fullscreen mode not enumerated at the desktop refresh");
      }
    }
    if (custom) RequireBorderlessReset(*desktop);
    parameters_.Windowed = FALSE;
    parameters_.FullScreen_RefreshRateInHz = current.RefreshRate;
  }

  bool HasOn12Device() const {
    // A ReShade D3D9 proxy may withhold this interface for an unwrapped
    // D3D12 device. The bridge reports its own route on the native surface.
    ComPtr<IDirect3DDevice9On12> on12;
    if (FAILED(device_.As(&on12))) return false;
    ComPtr<ID3D12Device> native;
    CheckHr(on12->GetD3D12Device(IID_PPV_ARGS(&native)), "GetD3D12Device");
    const auto actual = native->GetAdapterLuid();
    Check(luid.LowPart == actual.LowPart && luid.HighPart == actual.HighPart, "9On12 LUID mismatch");
    return true;
  }

  void Resize(Size size) override {
    const auto trace = [&](const char* stage, HRESULT hr = E_PENDING) {
      if (!trace_reset || !device_) return;
      std::fprintf(stderr, "D3D9 %s stage=%s windowed=%d width=%u height=%u hr=%08lx\n",
                   extended_ ? "ResetEx" : "Reset", stage, parameters_.Windowed, size.width, size.height, hr);
      std::fflush(stderr);
    };
    trace("release_staging");
    staging_.Reset();
    if (device_ && schedule_.enabled) depth_.ReleaseView(device_.Get());
    parameters_.PresentationInterval = Interval() ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    parameters_.BackBufferWidth = size.width;
    parameters_.BackBufferHeight = size.height;
    // CreateDevice and Reset use in/out descriptors. Never use a proxy's
    // write-back as the next independent game request.
    auto request = parameters_;
    auto mode = fullscreen_;
    auto* fullscreen = (request.Windowed ? nullptr : &mode);
    if (device_) {
      trace("call");
      if (extended_) {
        result = device_ex_->ResetEx(&request, fullscreen);
      } else {
        result = device_->Reset(&request);
      }
      trace("returned", result);
    } else if (extended_) {
      ComPtr<IDirect3D9Ex> ex;
      CheckHr(api_.As(&ex), "IDirect3D9Ex");
      result = ex->CreateDeviceEx(ordinal_, D3DDEVTYPE_HAL, parameters_.hDeviceWindow,
                                  D3DCREATE_HARDWARE_VERTEXPROCESSING, &request, fullscreen, &device_ex_);
      device_ = device_ex_;
    } else {
      result = api_->CreateDevice(ordinal_, D3DDEVTYPE_HAL, parameters_.hDeviceWindow,
                                  D3DCREATE_HARDWARE_VERTEXPROCESSING, &request, &device_);
    }
    CheckHr(result, "D3D9 create/reset");
    ComPtr<IDirect3DSurface9> back;
    CheckHr(device_->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back), "GetBackBuffer(D3D9)");
    D3DSURFACE_DESC actual{};
    CheckHr(back->GetDesc(&actual), "GetDesc(D3D9)");
    Check(actual.Width == size.width && actual.Height == size.height && actual.Format == parameters_.BackBufferFormat,
          "unexpected D3D9 back buffer");
    CheckHr(device_->CreateOffscreenPlainSurface(size.width, size.height, parameters_.BackBufferFormat,
                                                D3DPOOL_SYSTEMMEM, &staging_, nullptr), "CreateOffscreenPlainSurface");
    if (schedule_.enabled) depth_.Resize(device_.Get(), size);
    size_ = size;
  }

  const DepthScene& Depth() const { return depth_; }

  HRESULT result = E_PENDING;
  bool trace_reset = false;

  void PrintMode() const {
    ComPtr<IDirect3DSwapChain9> chain;
    D3DPRESENT_PARAMETERS pp{};
    D3DDISPLAYMODE display{}, chain_mode{};
    const auto query = device_->GetSwapChain(0, &chain);
    const auto pp_hr = (SUCCEEDED(query) ? chain->GetPresentParameters(&pp) : query);
    const auto swap_hr = (SUCCEEDED(query) ? chain->GetDisplayMode(&chain_mode) : query);
    const auto display_hr = device_->GetDisplayMode(0, &display);
    std::printf(",\"pp_hr\":%ld,\"display_hr\":%ld,\"chain_display_hr\":%ld,"
                "\"requested_width\":%u,\"requested_height\":%u,\"requested_hz\":%u",
                pp_hr, display_hr, swap_hr, parameters_.BackBufferWidth, parameters_.BackBufferHeight,
                parameters_.FullScreen_RefreshRateInHz);
    if (pp_hr == S_OK) {
      std::printf(",\"pp_windowed\":%d,\"pp_width\":%u,\"pp_height\":%u,\"pp_format\":%u,"
                  "\"pp_hwnd\":%llu,\"pp_interval\":%u,\"pp_hz\":%u",
                  pp.Windowed, pp.BackBufferWidth, pp.BackBufferHeight, static_cast<unsigned>(pp.BackBufferFormat),
                  static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pp.hDeviceWindow)), pp.PresentationInterval,
                  pp.FullScreen_RefreshRateInHz);
    }
    if (display_hr == S_OK) {
      std::printf(",\"display_width\":%u,\"display_height\":%u,\"display_hz\":%u,\"display_format\":%u",
                  display.Width, display.Height, display.RefreshRate, static_cast<unsigned>(display.Format));
    }
    if (swap_hr == S_OK) {
      std::printf(",\"chain_display_width\":%u,\"chain_display_height\":%u,\"chain_display_hz\":%u,"
                  "\"chain_display_format\":%u", chain_mode.Width, chain_mode.Height, chain_mode.RefreshRate,
                  static_cast<unsigned>(chain_mode.Format));
    }
    if (extended_) {
      D3DDISPLAYMODEEX ex{.Size = sizeof(ex)};
      D3DDISPLAYROTATION rotation{};
      const auto hr = device_ex_->GetDisplayModeEx(0, &ex, &rotation);
      std::printf(",\"display_ex_hr\":%ld", hr);
      if (hr == S_OK) {
        std::printf(",\"display_ex_width\":%u,\"display_ex_height\":%u,\"display_ex_hz\":%u,"
                    "\"display_ex_format\":%u,\"rotation\":%u", ex.Width, ex.Height, ex.RefreshRate,
                    static_cast<unsigned>(ex.Format), static_cast<unsigned>(rotation));
      }
      // Query the device first: asking for the chain's Ex interface may
      // upgrade a proxy, masking a difference in the initial device route.
      ComPtr<IDirect3DSwapChain9Ex> swap_ex;
      const auto qi = (SUCCEEDED(query) ? chain.As(&swap_ex) : query);
      D3DDISPLAYMODEEX mode{.Size = sizeof(mode)};
      D3DDISPLAYROTATION orientation{};
      const auto swap_ex_hr = SUCCEEDED(qi) ? swap_ex->GetDisplayModeEx(&mode, &orientation) : qi;
      std::printf(",\"chain_ex_qi_hr\":%ld,\"chain_display_ex_hr\":%ld", qi, swap_ex_hr);
      if (swap_ex_hr == S_OK) {
        std::printf(",\"chain_display_ex_width\":%u,\"chain_display_ex_height\":%u,\"chain_display_ex_hz\":%u,"
                    "\"chain_display_ex_format\":%u,\"chain_rotation\":%u", mode.Width, mode.Height, mode.RefreshRate,
                    static_cast<unsigned>(mode.Format), static_cast<unsigned>(orientation));
      }
    }
  }

  void Draw(const Pattern& pattern, uint32_t frame, bool still) override {
    D3DLOCKED_RECT lock{};
    CheckHr(staging_->LockRect(&lock, nullptr, 0), "LockRect");
    pattern.Draw(lock.pBits, lock.Pitch, size_, frame, still);
    CheckHr(staging_->UnlockRect(), "UnlockRect");
    ComPtr<IDirect3DSurface9> target;
    CheckHr(device_->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &target), "GetBackBuffer");
    CheckHr(device_->UpdateSurface(staging_.Get(), nullptr, target.Get(), nullptr), "UpdateSurface");
    if (schedule_.enabled) {
      const auto box = DepthScene::Foreground(Signal::SDR8, size_, still ? 0 : frame);
      depth_.Draw(device_.Get(), target.Get(), size_, box, schedule_, frame);
    }
  }

  HRESULT Present() override {
    if (extended_) return device_ex_->PresentEx(nullptr, nullptr, nullptr, nullptr, 0);
    return device_->Present(nullptr, nullptr, nullptr, nullptr);
  }

  void PrintPresentMode() const override {
    ComPtr<IDirect3DSwapChain9> swapchain;
    D3DPRESENT_PARAMETERS actual{};
    std::printf(",\"d3d9_interval\":%u,\"d3d9_reported_interval\":", Interval());
    if (SUCCEEDED(device_->GetSwapChain(0, &swapchain)) && SUCCEEDED(swapchain->GetPresentParameters(&actual))) {
      if (actual.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE) {
        std::printf("0");
      } else if (actual.PresentationInterval == D3DPRESENT_INTERVAL_ONE) {
        std::printf("1");
      } else {
        std::printf("null");
      }
      std::printf(",\"d3d9_reported_raw\":%u", actual.PresentationInterval);
    } else {
      std::printf("null");
    }
  }

 private:
  void RequireBorderlessReset(const DesktopMode& desktop) const {
    // Never issue a different-size fullscreen request to an unverified
    // native device. The frontend marks its window after a real Present.
    const auto window = parameters_.hDeviceWindow;
    const auto view = WindowView::Read(window);
    Check(device_ && view.foreground && !IsIconic(window) && EqualRect(&view.client, &desktop.bounds)
              && GetPropW(window, L"NRNexus.SourceBorderless.78C358AF"), "no active borderless source window");
    wchar_t image[32768]{};
    const auto length = GetModuleFileNameW(nullptr, image, static_cast<DWORD>(std::size(image)));
    Check(length && length < std::size(image), "source image path");
    const auto last = std::wcsrchr(image, L'\\');
    Check(last != nullptr, "source image directory");
    const std::wstring directory(image, last + 1);
    const auto addon = sizeof(void*) == 8 ? L"renodx-dlss5-bridge.addon64" : L"renodx-dlss5-bridge.addon32";
    const auto ini = directory + L"ReShade.ini";
    Check(GetModuleHandleW((directory + L"d3d9.dll").c_str()) && GetModuleHandleW((directory + addon).c_str())
              && GetPrivateProfileIntW(L"NR-Nexus-Bridge", L"Enabled", 0, ini.c_str()) == 1
              && GetPrivateProfileIntW(L"RenoDX.DLSS5", L"NRFullscreenMode", 0, ini.c_str()) == 1,
          "source host, frontend or forced borderless configuration missing");
  }

  bool extended_;
  UINT ordinal_ = D3DADAPTER_DEFAULT;
  D3DDISPLAYMODEEX fullscreen_{};
  D3DPRESENT_PARAMETERS parameters_{};
  Size size_{};
  ComPtr<IDirect3D9> api_;
  ComPtr<IDirect3DDevice9> device_;
  ComPtr<IDirect3DDevice9Ex> device_ex_;
  ComPtr<IDirect3DSurface9> staging_;
  DepthSchedule schedule_;
  Dx9DepthScene depth_;
};

class DxgiSource final : public DxgiRenderer {
 public:
  enum class Api { DX10, DX10_1, DX11 };

  DxgiSource(HWND window, Api api, uint32_t requested, Vsync sync, Signal signal, const DesktopMode* initial = nullptr,
             DepthSchedule depth = {}, D3D10_FEATURE_LEVEL1 level = D3D10_FEATURE_LEVEL_10_1, bool follow_client = false,
             bool scene_fields = false)
      : DxgiRenderer(sync, signal), api_(api), window_(window), requested_(requested),
        refresh_(initial ? initial->refresh : DXGI_RATIONAL{}), requested_level_(level), schedule_(depth),
        follow_client_(follow_client) {
    scene10_ = scene_fields && api_ != Api::DX11;
    if (scene_fields && !scene10_) scene_.emplace();
    mode.requested = initial != nullptr;
  }

  void Resize(Size size) override {
    if (chain_) {
      if (schedule_.enabled) {
        if (device10_) depth10_.ReleaseView(device10_.Get());
        else depth_.ReleaseView(context11_.Get());
      }
      mode.resized = chain_->ResizeBuffers(0, size.width, size.height, DXGI_FORMAT_UNKNOWN, 0);
      CheckHr(mode.resized, "ResizeBuffers");
    } else {
      ComPtr<IDXGIFactory> factory;
      if (requested_) {
        if (api_ == Api::DX10) {
          CheckHr(CreateDXGIFactory(IID_PPV_ARGS(&factory)), "CreateDXGIFactory");
        } else {
          ComPtr<IDXGIFactory1> modern;
          CheckHr(CreateDXGIFactory1(IID_PPV_ARGS(&modern)), "CreateDXGIFactory1");
          factory = modern;
        }
      }
      const auto adapter = FindAdapter(factory.Get(), requested_);
      DXGI_SWAP_CHAIN_DESC desc{
          .BufferDesc = {.Width = size.width, .Height = size.height, .RefreshRate = refresh_,
                         .Format = BufferFormat(signal_, api_ == Api::DX10)},
          .SampleDesc = {.Count = 1},
          .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
          .BufferCount = 2,
          .OutputWindow = window_,
          .Windowed = !mode.requested,
          .SwapEffect = (api_ == Api::DX11 || signal_ != Signal::SDR8 ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_DISCARD)};
      switch (api_) {
        case Api::DX10:
          mode.creation = D3D10CreateDeviceAndSwapChain(adapter.Get(), D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                                        D3D10_SDK_VERSION, &desc, &chain_, &device10_);
          break;
        case Api::DX10_1: {
          ComPtr<ID3D10Device1> device;
          mode.creation = D3D10CreateDeviceAndSwapChain1(adapter.Get(), D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                                          requested_level_, D3D10_1_SDK_VERSION, &desc, &chain_, &device);
          if (SUCCEEDED(mode.creation)) {
            Check(device != nullptr, "DX10.1 device missing after successful creation");
            actual_level_ = device->GetFeatureLevel();
            if (actual_level_ != requested_level_) {
              std::fprintf(stderr, "DX10.1 feature level requested=0x%04x actual=0x%04x\n",
                           static_cast<unsigned>(requested_level_), static_cast<unsigned>(actual_level_));
              throw std::runtime_error("DX10.1 feature level changed");
            }
          }
          device10_ = device;
          break;
        }
        case Api::DX11:
          mode.creation = D3D11CreateDeviceAndSwapChain(adapter.Get(), (adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE),
                                                         nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                                         D3D11_SDK_VERSION, &desc, &chain_, &device11_, nullptr, &context11_);
          break;
      }
      CheckHr(mode.creation, "DXGI CreateDeviceAndSwapChain");
      mode.chain = chain_.Get();
      ComPtr<IDXGIDevice> device;
      if (device10_) {
        CheckHr(device10_.As(&device), "DXGI device (DX10)");
      } else {
        CheckHr(device11_.As(&device), "DXGI device (DX11)");
        if (schedule_.action != DepthAction::NONE) {
          depth_.PrepareAction(device11_.Get(), context11_.Get(), schedule_.action);
        }
      }
      ComPtr<IDXGIAdapter> actual;
      CheckHr(device->GetAdapter(&actual), "GetAdapter");
      ReadAdapter(actual.Get(), this);
    }
    const auto actual = Description(size);
    if (follow_client_) {
      // The color-only fixture uploads pixels directly. Keep raster state in
      // sync even when a depth gap skips the draw that normally supplies it.
      const auto apply = []<class Viewport>(auto* device, const Viewport& viewport) {
        device->RSSetViewports(1, &viewport);
        Viewport observed{};
        UINT count = 1;
        device->RSGetViewports(&count, &observed);
        Check(count == 1 && observed.Width == viewport.Width && observed.Height == viewport.Height,
              "unexpected viewport after DXGI client resize");
      };
      if (device10_) {
        apply(device10_.Get(), D3D10_VIEWPORT{0, 0, size.width, size.height, 0.f, 1.f});
      } else {
        apply(context11_.Get(), D3D11_VIEWPORT{0, 0, static_cast<float>(size.width), static_cast<float>(size.height),
                                               0.f, schedule_.viewport_max});
      }
    }
    if (signal_ != Signal::SDR8) {
      const auto check_buffer = [&]<class Texture, class Desc>() {
        ComPtr<Texture> target;
        CheckHr(chain_->GetBuffer(0, IID_PPV_ARGS(&target)), "GetBuffer(signal)");
        Desc desc{};
        target->GetDesc(&desc);
        Check(desc.Width == size.width && desc.Height == size.height && desc.Format == actual.BufferDesc.Format,
              "DXGI texture does not match signal");
      };
      if (device10_) check_buffer.template operator()<ID3D10Texture2D, D3D10_TEXTURE2D_DESC>();
      else check_buffer.template operator()<ID3D11Texture2D, D3D11_TEXTURE2D_DESC>();
    }
    size_ = size;
    if (scene_) scene_->Resize(device11_.Get(), size);
    if (device10_ && (schedule_.enabled || scene10_)) {
      depth10_.Resize(device10_.Get(), size, schedule_, actual_level_,
                      scene10_ ? actual.BufferDesc.Format : DXGI_FORMAT_UNKNOWN);
    } else if (schedule_.enabled) {
      depth_.Resize(device11_.Get(), size, schedule_);
    }
    image_.Resize(size.width);
    pixels_.resize(size.width * size.height * image_.Bytes() / sizeof(uint32_t));
  }

  void Draw(const Pattern& pattern, uint32_t frame, bool still) override {
    const auto pitch = size_.width * image_.Bytes();
    if (schedule_.camera) pattern.Draw(pixels_.data(), pitch, size_, frame, still, true);
    else image_.Draw(pattern, pixels_.data(), pitch, size_, frame, still);
    if (device10_) {
      ComPtr<ID3D10Texture2D> target;
      CheckHr(chain_->GetBuffer(0, IID_PPV_ARGS(&target)), "GetBuffer(DX10)");
      if (scene10_) {
        const auto pan = still ? 0u : frame;
        depth10_.Draw(device10_.Get(), size_, Pattern::Foreground(size_, pan, schedule_.camera), schedule_, frame,
                      target.Get(), pixels_.data(), pitch, pan);
        return;
      }
      device10_->UpdateSubresource(target.Get(), 0, nullptr, pixels_.data(), pitch, 0);
    } else {
      ComPtr<ID3D11Texture2D> target;
      CheckHr(chain_->GetBuffer(0, IID_PPV_ARGS(&target)), "GetBuffer(DX11)");
      if (scene_) {
        scene_->Draw(device11_.Get(), context11_.Get(), target.Get(), size_, pixels_.data(), pitch, still ? 0 : frame);
      } else {
        context11_->UpdateSubresource(target.Get(), 0, nullptr, pixels_.data(), pitch, 0);
      }
    }
    if (schedule_.enabled) {
      const auto box = schedule_.camera ? Pattern::Foreground(size_, still ? 0 : frame, true)
                                        : DepthScene::Foreground(signal_, size_, still ? 0 : frame);
      if (device10_) depth10_.Draw(device10_.Get(), size_, box, schedule_, frame);
      else depth_.Draw(context11_.Get(), size_, box, schedule_, frame);
    }
  }

  HRESULT Present() override { return chain_->Present(Interval(), 0); }
  void PrintFeatureLevel() const {
    std::printf(",\"dx10_feature_level_requested\":%u,\"dx10_feature_level\":%u",
                static_cast<unsigned>(requested_level_), static_cast<unsigned>(actual_level_));
    if (schedule_.enabled) std::printf(",\"depth_bind_flags\":%u", depth10_.bind_flags);
  }
  void CutScene() { scene_->Cut(); }
  SceneFieldCounts SceneCounts() const { return scene10_ ? depth10_.counts : scene_->Submitted(); }
  const DepthScene& Depth() const {
    if (device10_) return depth10_;
    return depth_;
  }

 private:
  IDXGISwapChain* Chain() const override { return chain_.Get(); }
  Api api_;
  HWND window_;
  uint32_t requested_;
  DXGI_RATIONAL refresh_{};
  D3D10_FEATURE_LEVEL1 requested_level_, actual_level_{};
  Size size_{};
  std::vector<uint32_t> pixels_;
  ComPtr<ID3D10Device> device10_;
  ComPtr<ID3D11Device> device11_;
  ComPtr<ID3D11DeviceContext> context11_;
  ComPtr<IDXGISwapChain> chain_;
  DepthSchedule schedule_;
  bool follow_client_;
  bool scene10_ = false;
  Dx10DepthScene depth10_;
  Dx11DepthScene depth_;
  std::optional<Dx11SceneFields> scene_;

 public:
  DxgiMode mode;
};

class Dx12 final : public DxgiRenderer {
 public:
  Dx12(HWND window, Size dimensions, uint32_t requested, Vsync sync, Signal signal,
       const DesktopMode* initial = nullptr, DepthSchedule depth = {}, bool scene_fields = false,
       EmbeddedFsr2::Mode fsr2 = {})
      : DxgiRenderer(sync, signal), schedule_(depth), scene_fields_(scene_fields), fsr2_mode_(fsr2) {
    ComPtr<IDXGIFactory4> factory;
    CheckHr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    const auto adapter = FindAdapter(factory.Get(), requested);
    CheckHr(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)), "D3D12CreateDevice");
    ComPtr<IDXGIAdapter> actual;
    CheckHr(factory->EnumAdapterByLuid(device_->GetAdapterLuid(), IID_PPV_ARGS(&actual)), "EnumAdapterByLuid");
    ReadAdapter(actual.Get(), this);
    const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    CheckHr(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
    const DXGI_SWAP_CHAIN_DESC1 desc{.Width = dimensions.width, .Height = dimensions.height,
        .Format = BufferFormat(signal_, fsr2_mode_.enabled), .SampleDesc = {.Count = 1},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = static_cast<UINT>(slots_.size()),
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};
    ComPtr<IDXGISwapChain1> created;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen{};
    if (initial) {
      fullscreen.RefreshRate = initial->refresh;
      fullscreen.Windowed = FALSE;
    }
    mode.creation = factory->CreateSwapChainForHwnd(queue_.Get(), window, &desc, (initial ? &fullscreen : nullptr),
                                                     nullptr, &created);
    CheckHr(mode.creation, "CreateSwapChainForHwnd");
    CheckHr(created.As(&chain_), "IDXGISwapChain3");
    mode.chain = chain_.Get();
    mode.requested = initial != nullptr;
    CheckHr(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
    for (auto& slot : slots_) {
      CheckHr(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)), "CreateCommandAllocator");
    }
    CheckHr(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slots_[0].allocator.Get(), nullptr,
                                       IID_PPV_ARGS(&list_)), "CreateCommandList");
    CheckHr(list_->Close(), "Close(empty list)");
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Check(event_ != nullptr, "CreateEvent");
  }

  ~Dx12() override {
    if (serial_ && fence_->GetCompletedValue() < serial_ && SUCCEEDED(fence_->SetEventOnCompletion(serial_, event_))) {
      WaitForSingleObject(event_, 5000);
    }
    CloseHandle(event_);
  }

  void Resize(Size size) override {
    if (size_.width != 0) {
      if (fsr2_) {
        FinishFsr2();
      } else {
        Wait(serial_);
      }
      mode.resized = chain_->ResizeBuffers(0, size.width, size.height, DXGI_FORMAT_UNKNOWN, 0);
      CheckHr(mode.resized, "ResizeBuffers(DX12)");
    }
    ComPtr<ID3D12Resource> back;
    CheckHr(chain_->GetBuffer(0, IID_PPV_ARGS(&back)), "GetBuffer(DX12)");
    const auto desc = back->GetDesc();
    Check(desc.Width == size.width && desc.Height == size.height
              && desc.Format == BufferFormat(signal_, fsr2_mode_.enabled),
          "unexpected DX12 back buffer");
    UINT64 bytes = 0;
    if (!fsr2_mode_.enabled) {
      device_->GetCopyableFootprints(&desc, 0, 1, 0, &layout_, nullptr, nullptr, &bytes);
    } else {
      fsr2_.emplace(device_.Get(), size, fsr2_mode_, desc.Format);
      bytes = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
    }
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {.Count = 1}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    for (auto& slot : slots_) {
      slot.upload.Reset();
      CheckHr(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&slot.upload)),
              "CreateCommittedResource(upload)");
    }
    if (schedule_.enabled || scene_fields_) {
      depth_.Resize(device_.Get(), size, signal_, schedule_, scene_fields_);
      consecutive_ = false;
    }
    size_ = size;
    image_.Resize(size.width);
  }

  void Draw(const Pattern& pattern, uint32_t frame, bool still) override {
    const auto index = chain_->GetCurrentBackBufferIndex();
    auto& slot = slots_.at(index);
    Wait(slot.value);
    if (fsr2_) {
      fsr2_->Read(index, &fsr2_counts_);
    } else {
      void* data = nullptr;
      const D3D12_RANGE no_read{0, 0};
      CheckHr(slot.upload->Map(0, &no_read, &data), "Map(upload)");
      image_.Draw(pattern, data, layout_.Footprint.RowPitch, size_, frame, still);
      slot.upload->Unmap(0, nullptr);
    }
    ComPtr<ID3D12Resource> target;
    CheckHr(chain_->GetBuffer(index, IID_PPV_ARGS(&target)), "GetBuffer(DX12)");
    CheckHr(slot.allocator->Reset(), "Reset(allocator)");
    CheckHr(list_->Reset(slot.allocator.Get(), nullptr), "Reset(list)");
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    const bool draw_depth = schedule_.DrawAt(frame);
    const bool render = draw_depth || scene_fields_;
    barrier.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_PRESENT,
                          render ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST};
    list_->ResourceBarrier(1, &barrier);
    if (fsr2_) {
      fsr2_->Draw(list_.Get(), target.Get(), slot.upload.Get(), index, frame);
    } else if (render) {
      const auto pan = still ? 0u : frame;
      depth_.Draw(device_.Get(), list_.Get(), target.Get(), slot.upload.Get(), layout_.Footprint.RowPitch, size_,
                  DepthScene::Foreground(signal_, size_, pan), schedule_, draw_depth, pan, consecutive_);
    } else {
      // Reset starts this list without a DSV, including in a depth gap.
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = slot.upload.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = layout_};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = target.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      list_->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    }
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list_->ResourceBarrier(1, &barrier);
    CheckHr(list_->Close(), "Close(upload)");
    ID3D12CommandList* commands[] = {list_.Get()};
    queue_->ExecuteCommandLists(1, commands);
    CheckHr(queue_->Signal(fence_.Get(), serial_ + 1), "Signal(upload)");
    slot.value = ++serial_;
    depth_.bound = draw_depth;
    if (scene_fields_) {
      ++fields_.frames;
      fields_.resets += !consecutive_;
      consecutive_ = true;
    }
  }

  void SetFsr2Segment(uint32_t segment) { fsr2_->SetSegment(segment); }
  void CutFsr2History(uint32_t source_frame) { fsr2_->CutHistory(source_frame); }

  EmbeddedFsr2::Counts FinishFsr2() {
    Wait(serial_);
    for (UINT i = 0; i < slots_.size(); ++i) {
      fsr2_->Read(i, &fsr2_counts_);
    }
    return fsr2_counts_;
  }

  SceneFieldCounts SceneCounts() const { return fields_; }
  const DepthScene& Depth() const { return depth_; }

  HRESULT Present() override { return chain_->Present(Interval(), 0); }

 private:
  IDXGISwapChain* Chain() const override { return chain_.Get(); }

  void Wait(uint64_t value) {
    const auto completed = fence_->GetCompletedValue();
    Check(completed != UINT64_MAX, "DX12 device removed");
    if (completed >= value) return;
    CheckHr(fence_->SetEventOnCompletion(value, event_), "SetEventOnCompletion(upload)");
    Check(WaitForSingleObject(event_, 5000) == WAIT_OBJECT_0, "DX12 upload timeout");
  }

  struct Slot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> upload;
    uint64_t value = 0;
  };

  Size size_{};
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<IDXGISwapChain3> chain_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  std::array<Slot, 2> slots_{};
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout_{};
  HANDLE event_ = nullptr;
  uint64_t serial_ = 0;
  DepthSchedule schedule_;
  bool scene_fields_ = false, consecutive_ = false;
  SceneFieldCounts fields_;
  Dx12DepthScene depth_;
  EmbeddedFsr2::Mode fsr2_mode_;
  std::optional<EmbeddedFsr2> fsr2_;
  EmbeddedFsr2::Counts fsr2_counts_;

 public:
  DxgiMode mode;
};

}  // namespace nr::test::source
