/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "depth_source_dx9.hpp"
#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

// A ReShade D3D9 resource is the standalone surface or its texture container.
// The view may carry an sRGB bit and is not a resource pointer.
inline Microsoft::WRL::ComPtr<IDirect3DSurface9> Surface9(const Image& image) noexcept {
  if (!image) return {};
  auto* resource = reinterpret_cast<IDirect3DResource9*>(static_cast<uintptr_t>(image.handle));
  Microsoft::WRL::ComPtr<IDirect3DSurface9> surface;
  switch (resource->GetType()) {
    case D3DRTYPE_SURFACE:
      surface = static_cast<IDirect3DSurface9*>(resource);
      break;
    case D3DRTYPE_TEXTURE:
      if (FAILED(static_cast<IDirect3DTexture9*>(resource)->GetSurfaceLevel(image.subresource, &surface))) return {};
      break;
    default:
      break;
  }
  return surface;
}

inline constexpr DXGI_FORMAT MotionFormat9(D3DFORMAT format) noexcept {
  switch (format) {
    case D3DFMT_G16R16F: return DXGI_FORMAT_R16G16_FLOAT;
    case D3DFMT_G32R32F: return DXGI_FORMAT_R32G32_FLOAT;
    case D3DFMT_V16U16: return DXGI_FORMAT_R16G16_SNORM;
    case D3DFMT_Q16W16V16U16: return DXGI_FORMAT_R16G16B16A16_SNORM;
    case D3DFMT_G16R16: return DXGI_FORMAT_R16G16_UNORM;
    case D3DFMT_A16B16G16R16: return DXGI_FORMAT_R16G16B16A16_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

class Slot9 {
  enum class Field { MOTION, DEPTH, BEFORE_UI };
  depth9::Plane motion_, depth_, before_ui_;

  static ID3D11Texture2D* Copy(IDirect3DDevice9* device, ID3D11Device* relay, depth9::Plane& plane,
                             Image& image, Field field, D3DFORMAT format9 = D3DFMT_UNKNOWN,
                             DXGI_FORMAT format11 = DXGI_FORMAT_UNKNOWN) noexcept {
    const auto source = Surface9(image);
    if (!source) return nullptr;
    D3DSURFACE_DESC desc{};
    if (FAILED(source->GetDesc(&desc)) || image.x >= desc.Width || image.y >= desc.Height) return nullptr;
    const UINT width = image.width ? image.width : desc.Width - image.x;
    const UINT height = image.height ? image.height : desc.Height - image.y;
    if (width > desc.Width - image.x || height > desc.Height - image.y) return nullptr;

    // Only the pre-UI color follows the back-buffer format conversion.
    // Both motion channels and the depth convention stay in game space.
    if (field != Field::BEFORE_UI) {
      format9 = desc.Format;
      if (field == Field::DEPTH) {
        if (desc.Format == D3DFMT_R16F) format11 = DXGI_FORMAT_R16_FLOAT;
        if (desc.Format == D3DFMT_R32F) format11 = DXGI_FORMAT_R32_FLOAT;
      } else {
        format11 = MotionFormat9(desc.Format);
      }
    }
    if (format11 == DXGI_FORMAT_UNKNOWN) return nullptr;
    const RECT area{static_cast<LONG>(image.x), static_cast<LONG>(image.y),
                    static_cast<LONG>(image.x + width), static_cast<LONG>(image.y + height)};
    const RECT target{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    const bool full = width == desc.Width && height == desc.Height;
    auto* texture = plane.Copy(device, relay, source.Get(), desc.Width, desc.Height, format9, format11,
                               full ? nullptr : &area, full ? nullptr : &target);
    if (texture) {
      image = {.key = image.key, .width = width, .height = height, .format = format11,
               .reversed = image.reversed, .reversed_known = image.reversed_known};
    }
    return texture;
  }

 public:
  Relay11 ready;

  void Capture(IDirect3DDevice9* device, ID3D11Device* relay, const Frame& fields, uint64_t generation,
               uint64_t sequence, D3DFORMAT format9, DXGI_FORMAT format11) noexcept {
    auto captured = fields;
    auto* motion = Copy(device, relay, motion_, captured.motion, Field::MOTION);
    if (!motion) captured.motion = {};
    auto* before_ui = Copy(device, relay, before_ui_, captured.before_ui, Field::BEFORE_UI, format9, format11);
    if (!before_ui) captured.before_ui = {};
    // A graph-selected R16F/R32F surface can coexist with the INTZ slot.
    // Copy keeps native INTZ in the converter and never draws it twice.
    auto* depth = Copy(device, relay, depth_, captured.depth, Field::DEPTH);
    if (!depth) captured.depth = {};
    if (motion || before_ui || depth || captured.camera || captured.jitter_known || captured.raster_shifted) {
      ready = {.fields = captured, .motion = motion, .before_ui = before_ui, .depth = depth,
               .generation = generation, .sequence = sequence};
    }
  }

  // The color slot has retired both its EVENT and the relay's consumption fence.
  void Retire() noexcept {
    ready = {};
    motion_.ReleaseIfIdle();
    depth_.ReleaseIfIdle();
    before_ui_.ReleaseIfIdle();
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy
