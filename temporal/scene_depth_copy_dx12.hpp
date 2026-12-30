/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <d3d12.h>

#include "../temporal_backend_api.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"

namespace renodx::addons::dlss5::scene_feed::dx12 {

inline bool SceneDepthView(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_D32_FLOAT || format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT
         || format == DXGI_FORMAT_D24_UNORM_S8_UINT || format == DXGI_FORMAT_D16_UNORM;
}

inline DXGI_FORMAT DepthSnapshotFormat(DXGI_FORMAT format) noexcept {
  const auto family = ::scene_feed::live_policy::DepthCopyFormat(format);
  if (format != family && !SceneDepthView(format)) return DXGI_FORMAT_UNKNOWN;
  // The private copy has no DSV flag. Keep its D16 interpretation explicit
  // so a typeless 16-bit color texture never needs to imply depth.
  return family == DXGI_FORMAT_R16_TYPELESS ? DXGI_FORMAT_R16_UNORM : family;
}

// A borrowed DSV must already have a legal plane-zero SRV. Typed DSVs
// and resources denying shader access stay on the private copy path.
inline bool BorrowableDepth(const D3D12_RESOURCE_DESC& desc, uint32_t width, uint32_t height) {
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == width && desc.Height == height
      && desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && !desc.SampleDesc.Quality
      && desc.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN && (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
      && !(desc.Flags & (D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS
                         | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER))
      && DepthSnapshotFormat(desc.Format) != DXGI_FORMAT_UNKNOWN
      && temporal_backend::dx12::NativeDepthSrvFormat(desc) == ::scene_feed::live_policy::DepthReadFormat(desc.Format);
}

}  // namespace renodx::addons::dlss5::scene_feed::dx12

namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source {

using ColorAllocation = uint64_t (*)(ID3D12Resource*);

namespace internal {

// Borrow only the two live Copy arguments for descriptor and generation
// queries. The observer keeps opaque identities, never borrowed interfaces.
struct DepthCopyQuery {
  uint64_t native = 0, token = 0, recording = 0, device = 0;
  uint64_t origin = 0, destination = 0;
  uint32_t width = 0, height = 0;
  ColorAllocation allocation = nullptr;
};

inline bool WholeColorCopy(const D3D12_RESOURCE_DESC& from, const D3D12_RESOURCE_DESC& to,
                           uint32_t width, uint32_t height, const D3D12_BOX* box) noexcept {
  const auto whole = [width, height](const D3D12_RESOURCE_DESC& desc) {
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == width && desc.Height == height
           && desc.MipLevels == 1 && desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1
           && !(desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
                             | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS));
  };
  return width && height && whole(from) && whole(to) && from.Format != DXGI_FORMAT_UNKNOWN && from.Format == to.Format
         && from.SampleDesc.Quality == to.SampleDesc.Quality
         && (!box || (!box->left && !box->top && !box->front && box->right == width && box->bottom == height && box->back == 1));
}

inline bool BaseColorRegion(const D3D12_TEXTURE_COPY_LOCATION* from, const D3D12_TEXTURE_COPY_LOCATION* to,
                            UINT x, UINT y, UINT z) noexcept {
  return from && to && from->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
         && to->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
         && !from->SubresourceIndex && !to->SubresourceIndex && !x && !y && !z;
}

// MFG Unlocker's Trace follows the last writer backwards from the displayed
// buffer. Restrict inputs to one proven geometry group and its one full copy.
struct DepthColorPath {
  ::scene_feed::graph::Trace trace;
  uint64_t target_generation = 0, origin_generation = 0, displayed = 0, displayed_generation = 0;

  // Only native resource addresses enter the pointer-sized graph. Keep
  // allocation generations and frame identities at their original width.
  static constexpr uintptr_t Address(uint64_t id) noexcept {
    const auto address = static_cast<uintptr_t>(id);
    return address == id ? address : 0;
  }

  void Geometry(uint64_t depth, uint64_t color) noexcept {
    if (!Address(depth) || !Address(color)) return trace.Invalidate();
    ::scene_feed::graph::Step step;
    step.depth = Address(depth);
    step.preserves = true;
    step.Write(Address(color));
    step.Write(Address(depth));
    trace.Record(step);
  }

  void Transfer(uint64_t from, uint64_t to, uint64_t generation) noexcept {
    if (!Address(from) || !Address(to)) return trace.Invalidate();
    trace.Transfer(Address(to), Address(from));
    displayed = to;
    displayed_generation = generation;
  }

  bool Matches(uint64_t depth, uint64_t generation, uint64_t sequence) const noexcept {
    if (!Address(depth) || !Address(displayed) || !displayed_generation || !origin_generation || trace.Size() != 2) return false;
    const ::scene_feed::graph::Candidate candidate{.resource = Address(depth), .key = generation, .draws = 1};
    const auto result = trace.Resolve(Address(displayed), &candidate, 1, {}, sequence);
    return !result.incomplete && !result.partial && result.visited == 2 && result.leadingCount == 1
           && result.depth.Winner() == generation;
  }
};

}  // namespace internal
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source
