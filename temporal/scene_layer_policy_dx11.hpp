/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h"

namespace renodx::addons::dlss5::internal::scene_layers::dx11 {
namespace layers = ::scene_feed::layers;
using Microsoft::WRL::ComPtr;

struct Output {
  uint64_t buffer;
  D3D11_TEXTURE2D_DESC shape{};
  layers::Sequence overlay;
  ComPtr<ID3D11Texture2D> before;

  // OutputPresented: a complete picture was actually put there and no
  // later colour draw covered it. A missed/failed snapshot is not quiet.
  bool NothingOver() const noexcept {
    return overlay.scene && overlay.target == static_cast<uintptr_t>(buffer) && !overlay.draws;
  }
};

// live_d3d11.cpp DrawKind: a stencil-only mask does not touch RGB.
inline layers::Draw Kind(ID3D11DeviceContext* context, bool* colourless) {
  ComPtr<ID3D11BlendState> blend;
  UINT mask = 0;
  context->OMGetBlendState(&blend, nullptr, &mask);
  if (!(mask & 1u)) return layers::Draw::Unknown;
  if (!blend) return layers::Draw::Opaque;
  D3D11_BLEND_DESC desc{};
  blend->GetDesc(&desc);
  const auto& first = desc.RenderTarget[0];
  *colourless = !(first.RenderTargetWriteMask & 7u);
  if (desc.AlphaToCoverageEnable || (first.RenderTargetWriteMask & 7u) != 7u) return layers::Draw::Unknown;
  if (!first.BlendEnable) return layers::Draw::Opaque;
  return first.BlendOp == D3D11_BLEND_OP_ADD && first.DestBlend == D3D11_BLEND_INV_SRC_ALPHA
      && (first.SrcBlend == D3D11_BLEND_SRC_ALPHA || first.SrcBlend == D3D11_BLEND_ONE)
      ? layers::Draw::Alpha : layers::Draw::Unknown;
}

inline void Observe(ID3D11DeviceContext* context, Output* output, uint32_t vertices, uint32_t instances) {
  bool colourless = false;
  const auto kind = Kind(context, &colourless);
  if (colourless) return;
  auto& desc = output->shape;
  if (kind == layers::Draw::Opaque) {
    UINT count = 1;
    D3D11_VIEWPORT viewport{};
    context->RSGetViewports(&count, &viewport);
    if (count != 1 || !layers::Full(viewport, desc.Width, desc.Height)) {
      output->overlay.Clear();
      return;
    }
  }
  if (output->overlay.Observe(static_cast<uintptr_t>(output->buffer), kind, vertices, instances)
      != layers::Step::Save) return;
  ComPtr<ID3D11RenderTargetView> view;
  ComPtr<ID3D11Resource> target;
  context->OMGetRenderTargets(1, &view, nullptr);
  if (view) view->GetResource(&target);
  if (!target || reinterpret_cast<uintptr_t>(target.Get()) != output->buffer) return;
  if (!output->before) {
    auto copy = desc;
    copy.Usage = D3D11_USAGE_DEFAULT;
    copy.BindFlags = copy.MiscFlags = copy.CPUAccessFlags = 0;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (FAILED(device->CreateTexture2D(&copy, nullptr, &output->before))) return;
  }
  ComPtr<ID3D11Predicate> predicate;
  BOOL value = FALSE;
  context->GetPredication(&predicate, &value);
  if (predicate) context->SetPredication(nullptr, FALSE);
  context->CopyResource(output->before.Get(), target.Get());
  if (predicate) context->SetPredication(predicate.Get(), value);
  output->overlay.saved = true;
}

}  // namespace renodx::addons::dlss5::internal::scene_layers::dx11
