/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace dx11_scene_test {

// The same fixture can use WARP (the default) or an explicitly selected
// NVIDIA hardware adapter. Report the adapter belonging to the created device.
inline bool CreateDevice(int argc, char** argv, UINT flags, ID3D11Device** device, ID3D11DeviceContext** context) {
  using Microsoft::WRL::ComPtr;
  bool hardware = false;
  bool single_threaded = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--hardware" && !hardware) {
      hardware = true;
    } else if (arg == "--single-threaded" && !single_threaded) {
      single_threaded = true;
      flags |= D3D11_CREATE_DEVICE_SINGLETHREADED;
    } else {
      throw std::runtime_error("Usage: fixture [--hardware] [--single-threaded]");
    }
  }

  ComPtr<IDXGIAdapter1> adapter;
  if (hardware) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) throw std::runtime_error("DXGI factory");
    for (UINT i = 0; ; ++i) {
      ComPtr<IDXGIAdapter1> candidate;
      const HRESULT result = factory->EnumAdapters1(i, &candidate);
      if (result == DXGI_ERROR_NOT_FOUND) break;
      if (FAILED(result)) throw std::runtime_error("DXGI adapter enumeration");
      DXGI_ADAPTER_DESC1 desc{};
      if (SUCCEEDED(candidate->GetDesc1(&desc)) && desc.VendorId == 0x10de
          && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
        adapter = candidate;
        break;
      }
    }
    if (!adapter) throw std::runtime_error("requested NVIDIA hardware adapter");
  }

  const auto type = (hardware ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_WARP);
  D3D_FEATURE_LEVEL feature_level{};
  if (FAILED(D3D11CreateDevice(adapter.Get(), type, nullptr, flags, nullptr, 0,
                              D3D11_SDK_VERSION, device, &feature_level, context))) {
    throw std::runtime_error("DX11 fixture device");
  }
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> actual_adapter;
  ComPtr<IDXGIAdapter1> actual;
  DXGI_ADAPTER_DESC1 desc{};
  if (FAILED((*device)->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&actual_adapter))
      || FAILED(actual_adapter.As(&actual)) || FAILED(actual->GetDesc1(&desc))) {
    throw std::runtime_error("DX11 fixture adapter identity");
  }
  const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
  if (software == hardware || (hardware && desc.VendorId != 0x10de)) {
    throw std::runtime_error("DX11 fixture adapter does not match requested mode");
  }
  std::printf("GPU fixture: %ls vendor=%04x device=%04x luid=%08lx:%08lx software=%u feature_level=%04x\n",
              desc.Description, desc.VendorId, desc.DeviceId, static_cast<unsigned long>(desc.AdapterLuid.HighPart),
              desc.AdapterLuid.LowPart, static_cast<unsigned>(software), static_cast<unsigned>(feature_level));
  return hardware;
}

}  // namespace dx11_scene_test\n