/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#if __has_include(<include/reshade_api_format.hpp>)
#include <include/reshade_api_format.hpp>
#else
#include <reshade_api_format.hpp>
#endif

#include "../temporal_fg_api.hpp"
#include "output_control.hpp"
#include "protocol.hpp"

namespace renodx::addons::dlss5::bridge {

inline constexpr GUID kReShadeSwapchainColorSpace{
    0x018b57e4, 0x1493, 0x4953, {0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x05, 0xe5}};

inline DXGI_COLOR_SPACE_TYPE SourceColor(Api api, reshade::api::color_space reported) noexcept {
  using Color = reshade::api::color_space;
  switch (reported) {
    case Color::srgb: return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    case Color::scrgb: return DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    case Color::hdr10_pq: return DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    case Color::unknown:
      // These legacy paths have no DXGI declaration. ValidColor still rejects
      // an ambiguous floating-point surface instead of treating it as SDR.
      if (api == Api::D3D9 || api == Api::OPENGL) return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
      break;
    default: break;
  }
  return DXGI_COLOR_SPACE_CUSTOM;
}

template <class Swapchain>
inline DXGI_COLOR_SPACE_TYPE Dx10Color(Swapchain& chain, DXGI_FORMAT format, reshade::api::color_space reported) noexcept {
  // ReShade's D3D10 API reports unknown. Its DXGI wrapper records the exact
  // value on the native chain only after SetColorSpace1 succeeds.
  DXGI_COLOR_SPACE_TYPE color = DXGI_COLOR_SPACE_CUSTOM;
  UINT bytes = sizeof(color);
  const auto result = chain.GetPrivateData(kReShadeSwapchainColorSpace, &bytes, &color);
  if (result == DXGI_ERROR_NOT_FOUND) {
    if (reported == reshade::api::color_space::unknown) {
      // DXGI defaults FP16 swap chains to scRGB. R10 alone does not imply PQ.
      color = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                      : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    } else {
      color = SourceColor(Api::D3D10, reported);
    }
  } else if (result != S_OK || bytes != sizeof(color)) {
    return DXGI_COLOR_SPACE_CUSTOM;
  }
  return ValidColor(ShareFormat(format), color) ? color : DXGI_COLOR_SPACE_CUSTOM;
}

// Private-data contract with tools/reshade-package/apply-bridge-hdr.ps1.
// The role is confined to the participating swap chain; the unmodified
// ReShade handler would return S_OK without ever contacting the target.
inline constexpr GUID HDR_ROLE{0x36be0906, 0x3fa7, 0x4cc4, {0xb0, 0xac, 0xcc, 0xf1, 0x11, 0x7d, 0x57, 0xbc}};
inline constexpr GUID HDR_SNAPSHOT{0xf81f427c, 0x0ca2, 0x4011, {0xbc, 0xfb, 0xaa, 0x46, 0x88, 0x19, 0xd9, 0x4b}};
inline constexpr UINT HDR_SOURCE = 0x4e520101, HDR_FORWARD = 0x4e520102, HDR_ACCEPTED = 0x4e520103;

inline bool DxgiSource(Api api) noexcept {
  return api == Api::D3D10 || api == Api::D3D11 || api == Api::D3D12;
}

inline void SetSourceMetadataRole(Api api, uint64_t native, bool enabled) noexcept {
  if (!DxgiSource(api) || !native) return;
  // A D3D12-on-7 native object can be a downlevel command queue.
  auto* object = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(native));
  Microsoft::WRL::ComPtr<IDXGISwapChain> chain;
  if (FAILED(object->QueryInterface(IID_PPV_ARGS(&chain)))) return;
  if (enabled) chain->SetPrivateData(HDR_ROLE, sizeof(HDR_SOURCE), &HDR_SOURCE);
  else chain->SetPrivateData(HDR_ROLE, 0, nullptr);
}

template <class Swapchain>
inline HdrMetadata ReadSourceMetadata(Swapchain& chain) noexcept {
  HdrMetadata snapshot;
  UINT bytes = sizeof(snapshot);
  if (chain.GetPrivateData(HDR_SNAPSHOT, &bytes, &snapshot) != S_OK || bytes != sizeof(snapshot)) return {};
  if (snapshot.kind == HdrMetadataKind::CLEAR) return {.kind = HdrMetadataKind::CLEAR};
  return snapshot.kind == HdrMetadataKind::HDR10 ? snapshot : HdrMetadata{};
}

inline HdrMetadata SourceMetadata(Api api, DXGI_COLOR_SPACE_TYPE color, uint64_t native) noexcept {
  if (!DxgiSource(api) || color != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 || !native) return {};
  auto* object = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(native));
  Microsoft::WRL::ComPtr<IDXGISwapChain> chain;
  if (FAILED(object->QueryInterface(IID_PPV_ARGS(&chain)))) return {};
  return ReadSourceMetadata(*chain.Get());
}

class HdrDelivery {
 public:
  // Keep one instance per output chain. S_OK confirms the output API call,
  // never physical scanout, driver use of the metadata, or panel brightness.
  HRESULT Apply(IDXGISwapChain3* chain, const Route& route, const Frame& frame) noexcept {
    if (!ValidFrameMetadata(route, frame)) return E_INVALIDARG;
    if (frame.hdr.kind == HdrMetadataKind::UNKNOWN && !unconfirmed_ && last_.kind != HdrMetadataKind::HDR10) return S_FALSE;
    if (!chain) return E_POINTER;
    OutputControl control;
    if (const auto hr = control.Resolve(chain); FAILED(hr)) return hr;
    return ApplyTo(*control.chain.Get(), route, frame, control.unwrapped);
  }

  bool TemporalOwner() const noexcept { return temporal_; }

  template <class Swapchain>
  HRESULT ApplyTo(Swapchain& chain, const Route& route, const Frame& frame, bool unwrapped = false) noexcept {
    if (!ValidFrameMetadata(route, frame)) return E_INVALIDARG;
    auto desired = frame.hdr;
    if (desired.kind == HdrMetadataKind::UNKNOWN) {
      if (!unconfirmed_ && last_.kind != HdrMetadataKind::HDR10) return S_FALSE;
      desired.kind = HdrMetadataKind::CLEAR;  // Do not leak a stale HDR10 snapshot.
    }
    if (!MetadataRoute(route)) return DXGI_ERROR_UNSUPPORTED;
    const bool unchanged = !unconfirmed_ && route.generation == generation_ && std::memcmp(&last_, &desired, sizeof(desired)) == 0;
    if (unchanged && !temporal_) return S_FALSE;

    temporal_backend::ApplicationFrameIdentityDxgi identity;
    UINT bytes = sizeof(identity);
    const auto identified = chain.GetPrivateData(temporal_backend::APPLICATION_FRAME_IDENTITY_DXGI, &bytes, &identity);
    if (identified != DXGI_ERROR_NOT_FOUND && (identified != S_OK || bytes != sizeof(identity))) {
      return FAILED(identified) ? identified : E_UNEXPECTED;
    }
    const bool temporal = identified == S_OK;
    if (unchanged && temporal && identity.buffer_generation == owner_generation_) return S_FALSE;

    temporal_backend::HdrMetadataOutputDxgi before;
    if (temporal) {
      if (const auto hr = ReadOwner(chain, &before); FAILED(hr)) return hr;
      if (before.generation != identity.buffer_generation) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      DXGI_SWAP_CHAIN_DESC1 desc{};
      if (const auto hr = chain.GetDesc1(&desc); FAILED(hr)) return hr;
      DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_CUSTOM;
      bytes = sizeof(space);
      if (chain.GetPrivateData(kReShadeSwapchainColorSpace, &bytes, &space) != S_OK || bytes != sizeof(space)
          || space != route.color || desc.Format != route.format) return DXGI_ERROR_UNSUPPORTED;
    }
    // The stock proxy deliberately absorbs SetHDRMetaData. On hosts without
    // IID_UnwrappedObject require the older positive forwarding receipt.
    if (!unwrapped) {
      if (const auto hr = chain.SetPrivateData(HDR_ROLE, sizeof(HDR_FORWARD), &HDR_FORWARD); FAILED(hr)) return hr;
    }
    // The output may change even if retrieving the receipt fails. In that
    // case a return to the previously accepted value still requires a write.
    unconfirmed_ = true;
    const auto result = desired.kind == HdrMetadataKind::HDR10
        ? chain.SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(desired.value), &desired.value)
        : chain.SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr);
    if (!unwrapped) {
      UINT receipt = 0;
      bytes = sizeof(receipt);
      const auto observed = chain.GetPrivateData(HDR_ROLE, &bytes, &receipt);
      const auto reset = chain.SetPrivateData(HDR_ROLE, 0, nullptr);
      if (result != S_OK) return FAILED(result) ? result : E_UNEXPECTED;
      if (FAILED(reset)) return reset;
      if (observed != S_OK || bytes != sizeof(receipt) || receipt != HDR_ACCEPTED) return E_NOTIMPL;
    }
    if (result != S_OK) return FAILED(result) ? result : E_UNEXPECTED;
    if (temporal) {
      temporal_backend::HdrMetadataOutputDxgi after;
      if (const auto hr = ReadOwner(chain, &after); FAILED(hr)) return hr;
      if (after.generation != before.generation || after.accepted != before.accepted + 1) return E_UNEXPECTED;
    }
    last_ = desired;
    unconfirmed_ = false;
    temporal_ = temporal;
    generation_ = route.generation;
    owner_generation_ = before.generation;
    return S_OK;
  }

 private:
  template <class Swapchain>
  static HRESULT ReadOwner(Swapchain& chain, temporal_backend::HdrMetadataOutputDxgi* receipt) noexcept {
    UINT bytes = sizeof(*receipt);
    const auto result = chain.GetPrivateData(temporal_backend::HDR_METADATA_OUTPUT_DXGI, &bytes, receipt);
    if (result != S_OK || bytes != sizeof(*receipt)) return FAILED(result) ? result : E_UNEXPECTED;
    if (receipt->format != DXGI_FORMAT_R10G10B10A2_UNORM
        || receipt->color_space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) return DXGI_ERROR_UNSUPPORTED;
    return S_OK;
  }

  HdrMetadata last_;
  uint64_t generation_ = 0, owner_generation_ = 0;
  bool temporal_ = false, unconfirmed_ = false;
};

}  // namespace renodx::addons::dlss5::bridge
