/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <d3d10_1.h>
#include <wrl/client.h>

#include <bit>
#include <cstdio>
#include <filesystem>
#include <string_view>

using Microsoft::WRL::ComPtr;

// Keep both D3D DLLs out of the import table. The order of the game's first
// factory and device calls is what distinguishes the failing case.
int main(int argc, char** argv) {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc != 2) return 1;
  const std::string_view mode(argv[1]);
  std::printf("mode=%s bits=%u\n", argv[1], unsigned(8 * sizeof(void*)));
  const auto dxgi = mode == "native" ? LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
                                     : LoadLibraryW(L"dxgi.dll");
  wchar_t path[MAX_PATH]{};
  if (!dxgi || !GetModuleFileNameW(dxgi, path, MAX_PATH)) return 2;
  std::printf("dxgi=%ls\n", path);
  if (mode != "native" && !std::filesystem::equivalent(path, L"dxgi.dll")) return 3;
  const auto create = std::bit_cast<decltype(&CreateDXGIFactory1)>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
  if (!create) return 4;
  ComPtr<IDXGIFactory> factory;
  auto hr = create(IID_PPV_ARGS(&factory));
  std::printf("CreateDXGIFactory1=%08lx\n", hr);
  if (FAILED(hr)) return 5;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC desc{};
  if (FAILED(factory->EnumAdapters(0, &adapter)) || FAILED(adapter->GetDesc(&desc))) return 6;
  std::printf("adapter=%ls vendor=%04x device=%04x\n", desc.Description, desc.VendorId, desc.DeviceId);
  if (mode == "d3d10_first" && !LoadLibraryExW(L"d3d10.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) return 7;
  const bool primed = GetModuleHandleW(L"d3d10.dll") != nullptr;
  std::printf("before_10_1 d3d10_loaded=%d\n", int(primed));
  if (mode.starts_with("proxy")) {
    const auto proxy = GetModuleHandleW(L"nexus-dx10.dll");
    if (!primed || !proxy) return 8;
    for (const auto name : {"CreateDXGIFactory", "CreateDXGIFactory1", "CreateDXGIFactory2",
                            "DXGIGetDebugInterface1", "DXGIDeclareAdapterRemovalSupport", "DXGIDisableVBlankVirtualization",
                            "DXGIDumpJournal", "DXGIReportAdapterConfiguration", "DXGID3D10CreateDevice",
                            "DXGID3D10CreateLayeredDevice", "DXGID3D10ETWRundown", "DXGID3D10GetLayeredDeviceSize",
                            "DXGID3D10RegisterLayers", "CompatValue", "CompatString"}) {
      if (!GetProcAddress(proxy, name)) {
        std::printf("missing=%s\n", name);
        return 8;
      }
    }
  }
  const auto runtime = LoadLibraryW(L"d3d10_1.dll");
  if (!runtime) return 9;
  const auto create_device = std::bit_cast<decltype(&D3D10CreateDevice1)>(GetProcAddress(runtime, "D3D10CreateDevice1"));
  if (!create_device) return 10;
  ComPtr<ID3D10Device1> device;
  hr = create_device(adapter.Get(), D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0, D3D10_FEATURE_LEVEL_10_1,
                     D3D10_1_SDK_VERSION, &device);
  std::printf("D3D10CreateDevice1=%08lx\n", hr);
  if (FAILED(hr)) return 11;
  const auto compile = std::bit_cast<decltype(&D3D10CompileShader)>(GetProcAddress(runtime, "D3D10CompileShader"));
  if (!compile) return 12;
  constexpr char source[] = "float4 main(float4 p : SV_Position) : SV_Target {return float4(p.xy*0.01,0.25,1.0);}";
  ComPtr<ID3D10Blob> shader, errors;
  std::puts("compiling=ps_4_0");
  hr = compile(source, sizeof(source) - 1, "positive.hlsl", nullptr, nullptr, "main", "ps_4_0", 0, &shader, &errors);
  std::printf("D3D10CompileShader=%08lx bytes=%zu\n", hr, shader ? shader->GetBufferSize() : 0);
  if (errors) std::printf("message=%s\n", static_cast<const char*>(errors->GetBufferPointer()));
  if (FAILED(hr) || !shader || !shader->GetBufferSize()) return 13;
  ComPtr<ID3D10PixelShader> pixel;
  hr = device->CreatePixelShader(shader->GetBufferPointer(), shader->GetBufferSize(), &pixel);
  std::printf("CreatePixelShader=%08lx\n", hr);
  if (FAILED(hr) || !pixel) return 14;
  return 0;
}
