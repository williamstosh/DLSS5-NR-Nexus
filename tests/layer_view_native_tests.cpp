/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include "../ui/layer_view_native.hpp"
#include "../bridge/shared_dx11_twin.hpp"
#include <dxgi1_6.h>

#include <cassert>
#include <cstdio>
#include <cstring>

namespace lv = renodx::addons::dlss5::ui::layer_view;

// An explicitly requested hardware case exercises the production shared twin
// and the same D3D11 Resource/SRV import used by the real GUI. Default CI is CPU.
int CheckSharedOutput() {
  using namespace renodx::addons::dlss5;
  Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
  assert(SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))));
  DXGI_ADAPTER_DESC1 descriptor{};
  assert(SUCCEEDED(adapter->GetDesc1(&descriptor)) && !(descriptor.Flags & DXGI_ADAPTER_FLAG_SOFTWARE));
  std::printf("Shared-output GPU %ls LUID=%ld:%lu\n", descriptor.Description,
      descriptor.AdapterLuid.HighPart, descriptor.AdapterLuid.LowPart);
  Microsoft::WRL::ComPtr<ID3D11Device> dx11;
  Microsoft::WRL::ComPtr<ID3D11Device1> dx11_1;
  Microsoft::WRL::ComPtr<ID3D12Device> dx12;
  assert(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dx11, nullptr, nullptr)));
  assert(SUCCEEDED(dx11.As(&dx11_1)));
  assert(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dx12))));
  Microsoft::WRL::ComPtr<ID3D11Texture2D> shared11;
  Microsoft::WRL::ComPtr<ID3D12Resource> shared12;
  HANDLE handle = nullptr;
  const auto result = bridge::CreateSharedDx11Twin(dx11.Get(), dx12.Get(), 768, 432,
      DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
      shared11.GetAddressOf(), shared12.GetAddressOf(), &handle);
  std::printf("Production shared twin HRESULT=0x%08lx\n", static_cast<unsigned long>(result));
  assert(SUCCEEDED(result) && handle && shared11 && shared12);
  Microsoft::WRL::ComPtr<ID3D11Resource> opened;
  const auto opened_result = dx11_1->OpenSharedResource1(handle, IID_PPV_ARGS(&opened));
  CloseHandle(handle);
  std::printf("GUI shared resource HRESULT=0x%08lx\n", static_cast<unsigned long>(opened_result));
  assert(SUCCEEDED(opened_result) && opened);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  const D3D11_SHADER_RESOURCE_VIEW_DESC view{.Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {0, 1}};
  const auto viewed = dx11->CreateShaderResourceView(opened.Get(), &view, &srv);
  std::printf("GUI typed SRV HRESULT=0x%08lx\n", static_cast<unsigned long>(viewed));
  assert(SUCCEEDED(viewed) && srv && (shared12->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  std::puts("PASS layer-view DX11-origin shared output evidence=NATIVE_GPU");
  return 0;
}

int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--dx11-shared-output") == 0) return CheckSharedOutput();
  lv::RendererDx11 dx11;
  lv::RendererDx12 dx12;
  assert(!dx11.Record(nullptr, {}, {}));
  assert(!dx12.Record(nullptr, {}, {}, 0));
  lv::Inputs metadata{.mode = lv::Mode::ALL, .depth = {{}, 8, 9, 32, 24},
        .motion = {{}, 3, 4, 16, 12}, .motion_to_uv_x = .25f, .motion_to_uv_y = -.125f,
        .depth_direction_known = true};
  // Native handles here are presence tokens only. Neither native resource
  // nor ReShade device methods are called by the pure metadata conversion.
  const lv::NativeBindingsDx11 eleven{.depth = reinterpret_cast<ID3D11ShaderResourceView*>(1),
                                     .motion = reinterpret_cast<ID3D11ShaderResourceView*>(2)};
  const lv::NativeBindingsDx12 twelve{.depth = {.resource = reinterpret_cast<ID3D12Resource*>(1)},
                                     .motion = {.resource = reinterpret_cast<ID3D12Resource*>(2)}};
  const auto a = lv::NativeConstants(metadata, eleven);
  const auto b = lv::NativeConstants(metadata, twelve);
  assert(a.flags == (lv::HAS_DEPTH | lv::REVERSED_KNOWN | lv::REVERSED | lv::HAS_MOTION));
  assert(a.flags == b.flags && a.depth_rect == b.depth_rect && a.motion_rect == b.motion_rect
         && a.motion_to_uv_y == b.motion_to_uv_y);
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int dev = 1;
#else
  constexpr int dev = 0;
#endif
  std::printf("PASS layer-view-native evidence=CPU dev=%d\n", dev);
}
