/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include "../temporal_backend_api.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::bridge {

struct DepthRead12 {
  DXGI_FORMAT srv = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT copy = DXGI_FORMAT_UNKNOWN;
  explicit operator bool() const noexcept { return srv != DXGI_FORMAT_UNKNOWN; }
};

// Discovery and export must agree on the actual read operation. Prefer an
// in-place SRV, including the depth plane of a multisampled allocation.
inline DepthRead12 ReadDepth12(const D3D12_RESOURCE_DESC& desc, DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN) noexcept {
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1) return {};
  auto sample = desc;
  sample.SampleDesc.Count = 1;
  if (desc.Format == DXGI_FORMAT_R16_TYPELESS && (view == DXGI_FORMAT_R16_FLOAT || view == DXGI_FORMAT_R16_UNORM))
    sample.Format = view;
  const auto direct = temporal_backend::dx12::NativeDepthSrvFormat(sample);
  if (direct != DXGI_FORMAT_UNKNOWN) return {.srv = direct};

  namespace policy = ::scene_feed::live_policy;
  if (sample.Format == DXGI_FORMAT_R16_FLOAT) return {sample.Format, sample.Format};
  const auto storage = policy::DepthCopyFormat(policy::HandedDepthFormat(sample.Format));
  return {policy::DepthReadFormat(storage), storage};
}

}  // namespace renodx::addons::dlss5::bridge
