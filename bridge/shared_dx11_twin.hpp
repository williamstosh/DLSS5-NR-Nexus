/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

namespace renodx::addons::dlss5::bridge {

// D3D11-origin NT sharing works in both APIs. A D3D12-created shared
// resource is not necessarily openable by D3D11, even on the same adapter.
inline HRESULT CreateSharedDx11Twin(ID3D11Device* device11, ID3D12Device* device12,
                                    UINT width, UINT height, DXGI_FORMAT format, UINT bind,
                                    ID3D11Texture2D** twin11, ID3D12Resource** twin12,
                                    HANDLE* retained_handle = nullptr) {
  D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support{.InFormat = format};
  if (SUCCEEDED(device11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support)))
      && (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_SHAREABLE) == 0) return DXGI_ERROR_UNSUPPORTED;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = bind;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
  HRESULT hr = device11->CreateTexture2D(&desc, nullptr, twin11);
  if (FAILED(hr) || *twin11 == nullptr) return FAILED(hr) ? hr : E_FAIL;
  Microsoft::WRL::ComPtr<IDXGIResource1> dxgi;
  HANDLE shared = nullptr;
  hr = (*twin11)->QueryInterface(IID_PPV_ARGS(&dxgi));
  if (SUCCEEDED(hr)) {
    hr = dxgi->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &shared);
  }
  dxgi.Reset();
  if (SUCCEEDED(hr)) {
    hr = device12->OpenSharedHandle(shared, IID_PPV_ARGS(twin12));
  }
  if (SUCCEEDED(hr) && *twin12 != nullptr) {
    if (retained_handle) {
      *retained_handle = shared;
    } else if (shared) {
      CloseHandle(shared);
    }
    return S_OK;
  }
  if (shared) {
    CloseHandle(shared);
  }
  if (*twin11) {
    (*twin11)->Release();
    *twin11 = nullptr;
  }
  if (*twin12) {
    (*twin12)->Release();
    *twin12 = nullptr;
  }
  return FAILED(hr) ? hr : E_FAIL;
}
}  // namespace renodx::addons::dlss5::bridge
