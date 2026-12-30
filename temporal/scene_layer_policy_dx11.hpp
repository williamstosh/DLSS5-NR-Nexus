/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <utility>

#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h"
#include "dev_xefg_stage_timing.hpp"
#include "scene_layer_offscreen_dx11.hpp"
#include "scene_layer_replay_dx11.hpp"

namespace renodx::addons::dlss5::internal::scene_layers::dx11 {
namespace layers = ::scene_feed::layers;
using Microsoft::WRL::ComPtr;

struct Output {
  uint64_t buffer;
  D3D11_TEXTURE2D_DESC shape{};
  layers::Sequence overlay;
  ComPtr<ID3D11Texture2D> before;
  LayerReplay replay;
  OffscreenLayers offscreen;
  ComPtr<ID3D11Resource> redirected;
  bool layered = false;
  rules::Sample rule;
#if defined(NR_NEXUS_DEV_CONTROL)
  // A ReShade bind can name the application's buffer even when another
  // add-on has redirected the native draw. Keep both identities for one turn.
  struct Observation {
    bool enabled = false;
    uint32_t binds = 0, opaque = 0, alpha = 0, unknown = 0, partial = 0;
    uint32_t copies = 0, clears = 0, attempts = 0, saved = 0;
    uintptr_t proxy_input = 0;
    bool proxy_saved = false, proxy_rendered = false;
    uintptr_t first_target = 0, target = 0;
    DXGI_FORMAT first_format = DXGI_FORMAT_UNKNOWN, view_format = DXGI_FORMAT_UNKNOWN;
    D3D11_TEXTURE2D_DESC texture{};
    std::array<PictureProbe, 2> passes{};
  } observation;
#endif

  // OutputPresented: a complete picture was actually put there and no
  // later colour draw covered it. A missed/failed snapshot is not quiet.
  bool NothingOver() const noexcept {
    return overlay.scene && overlay.target == static_cast<uintptr_t>(buffer) && !overlay.draws && !layered;
  }

  // A whole new picture ends both sorts of pending offscreen transfer.
  void Replaced(bool unresolved_layers = false) {
    rule = {};
    offscreen.joined.shader = 0;
    redirected.Reset();
    offscreen.clean = false;
    layered = unresolved_layers;
  }

  bool FinishedPicture(uintptr_t id) {
    if (id == buffer) return false;
    const bool kept = offscreen.Finished(id);
    if (const auto* one = offscreen.Find(id)) {
      layered = !one->Whole();
    }
    return kept;
  }

  bool EnsureBefore(ID3D11DeviceContext* context) {
    if (before) return true;
    auto copy = shape;
    copy.Usage = D3D11_USAGE_DEFAULT;
    copy.BindFlags = D3D11_BIND_RENDER_TARGET;
    copy.MiscFlags = copy.CPUAccessFlags = 0;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    return SUCCEEDED(device->CreateTexture2D(&copy, nullptr, &before));
  }

  void Copied(ID3D11DeviceContext* context, ID3D11Resource* source, bool whole) {
    Replaced();
    overlay.Clear();
    if (!whole) return;
    overlay.Scene(static_cast<uintptr_t>(buffer));
    const auto& saved = replay.saved;
    if (!source || !FinishedPicture(reinterpret_cast<uintptr_t>(source)) || !saved.texture) return;
    const auto format = layers::Storage(shape.Format);
    if (format == DXGI_FORMAT_UNKNOWN || saved.shape.Width != shape.Width || saved.shape.Height != shape.Height
        || !(layers::Holds(saved.shape.Format, format) || layers::Storage(saved.shape.Format) == format)
        || shape.SampleDesc.Count != 1 || shape.MipLevels != 1 || shape.ArraySize != 1 || !EnsureBefore(context)) return;
    CopyWhole(context, before.Get(), saved.texture.Get());
    offscreen.clean = true;
    if (offscreen.program_layout) {
      rule = {.layout = offscreen.program_layout, .format = static_cast<uint32_t>(shape.Format),
              .method = rules::Method::PROGRAM};
    } else if (database::Ready()) {
      rule = {.layout = database::Layout({static_cast<uint32_t>(shape.Format), static_cast<uint32_t>(saved.shape.Format)}),
              .format = static_cast<uint32_t>(shape.Format), .method = rules::Method::COPY};
    }
  }

  template <class Draw>
  void LastDraw(ID3D11DeviceContext* context, const Picture& picture, const Draw& draw) {
    // A solid UI box reads no picture and does not replace the last
    // actual display image (live_d3d11.cpp OutputDraw).
    if (!picture.source && !picture.several) return;
    // A full-screen join may already include UI from a separate texture.
    Replaced(picture.several);
    rule.layout = picture.binding.layout;
    if (!picture.layer && (!picture.source || !FinishedPicture(picture.source))) return;
    const auto input = picture.layer ? picture.layer->id : picture.source;
    offscreen.clean = replay.Render(context, reinterpret_cast<ID3D11Resource*>(input), buffer, shape,
                                    before, std::span(picture.slots).first(picture.count), draw,
                                    picture.layer ? &picture.layer->clear : nullptr);
    if (offscreen.clean && !picture.layer && offscreen.program_layout) {
      rule = {.layout = offscreen.program_layout, .format = static_cast<uint32_t>(shape.Format),
              .method = rules::Method::PROGRAM};
    } else if (offscreen.clean && picture.binding.layout) {
      rule = {.layout = database::Layout({picture.binding.layout, static_cast<uint32_t>(shape.Format), picture.binding.index,
                                        static_cast<uint32_t>(picture.layer ? picture.layer->clear.view : DXGI_FORMAT_UNKNOWN)}),
              .format = static_cast<uint32_t>(shape.Format),
              .method = picture.layer ? rules::Method::APART : rules::Method::REDRAW};
      if (picture.layer) {
        rule.panel = picture.binding;
      } else {
        rule.picture = picture.binding;
      }
    }
  }

  // A swap-chain proxy can replace the application's RTV before an
  // overlay draw. At the post-producer callback its final pass samples
  // that same surface, with the current frame's display transform.
  bool Finish(ID3D11DeviceContext* context) {
    if (redirected) {
      ComPtr<ID3D11Resource> pending = std::move(redirected);
      if (overlay.scene && overlay.draws && !overlay.saved) {
        D3D11_VIEWPORT viewport{};
        UINT count = 1;
        context->RSGetViewports(&count, &viewport);
        ComPtr<ID3D11VertexShader> vertex;
        ComPtr<ID3D11PixelShader> pixel;
        context->VSGetShader(&vertex, nullptr, nullptr);
        context->PSGetShader(&pixel, nullptr, nullptr);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (observation.enabled) {
          ComPtr<ID3D11ShaderResourceView> input;
          context->PSGetShaderResources(0, 1, &input);
          if (input) {
            ComPtr<ID3D11Resource> source;
            input->GetResource(&source);
            observation.proxy_input = reinterpret_cast<uintptr_t>(source.Get());
          }
        }
#endif
        if (vertex && pixel && count == 1 && layers::Full(viewport, shape.Width, shape.Height)) {
          constexpr UINT SOURCE[] = {0};
          overlay.saved = replay.Render(context, pending.Get(), buffer, shape, before, SOURCE,
                                        [context] { context->Draw(3, 0); });
          if (overlay.saved) rule.method = rules::Method::PROXY;
#if defined(NR_NEXUS_DEV_CONTROL)
          if (observation.enabled) {
            observation.proxy_rendered = overlay.saved;
          }
#endif
        }
      }
    }
    const bool kept = offscreen.clean || overlay.Complete(static_cast<uintptr_t>(buffer));
    offscreen.ClearFrame();
    return kept;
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

inline void Observe(ID3D11DeviceContext* context, Output* output, uint32_t vertices, uint32_t instances,
                    const auto& on_picture) {
  bool colourless = false;
  const auto kind = Kind(context, &colourless);
  if (colourless) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  auto& observation = output->observation;
  if (observation.enabled) {
    const bool initial = !observation.opaque && !observation.alpha && !observation.unknown;
    auto* pass = kind == layers::Draw::Opaque && observation.opaque < observation.passes.size()
        ? &observation.passes[observation.opaque] : nullptr;
    if (pass) {
      pass->vertices = vertices;
      pass->instances = instances;
    }
    if (initial || pass) {
      ComPtr<ID3D11RenderTargetView> first;
      context->OMGetRenderTargets(1, &first, nullptr);
      if (first) {
        ComPtr<ID3D11Resource> image;
        first->GetResource(&image);
        D3D11_RENDER_TARGET_VIEW_DESC rtv{};
        first->GetDesc(&rtv);
        if (initial) {
          observation.first_target = reinterpret_cast<uintptr_t>(image.Get());
          observation.first_format = rtv.Format;
        }
        if (pass) {
          pass->target = reinterpret_cast<uintptr_t>(image.Get());
          pass->format = rtv.Format;
        }
      }
    }
    switch (kind) {
      case layers::Draw::Opaque: ++observation.opaque; break;
      case layers::Draw::Alpha: ++observation.alpha; break;
      default: ++observation.unknown; break;
    }
  }
#endif
  auto& desc = output->shape;
  if (kind == layers::Draw::Opaque) {
    UINT count = 1;
    D3D11_VIEWPORT viewport{};
    context->RSGetViewports(&count, &viewport);
    if (count != 1 || !layers::Full(viewport, desc.Width, desc.Height)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (observation.enabled) {
        ++observation.partial;
      }
#endif
      output->Replaced();
      output->overlay.Clear();
      return;
    }
  }
  const auto step = output->overlay.Observe(static_cast<uintptr_t>(output->buffer), kind, vertices, instances);
  if (step == layers::Step::Cancel && kind == layers::Draw::Opaque) {
    if (output->overlay.scene) {
      on_picture();
    } else {
      output->Replaced();
    }
  }
  if (step != layers::Step::Save) return;
  if (output->offscreen.clean) {
    output->overlay.saved = true;
    return;
  }
  if (database::Ready()) {
    output->rule = {.layout = database::Layout({static_cast<uint32_t>(desc.Format), output->rule.layout,
                                               static_cast<uint32_t>(kind)}),
                    .format = static_cast<uint32_t>(desc.Format), .method = rules::Method::DIRECT};
  }
  ComPtr<ID3D11RenderTargetView> view;
  ComPtr<ID3D11Resource> target;
  context->OMGetRenderTargets(1, &view, nullptr);
  if (view) view->GetResource(&target);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (observation.enabled) {
    ++observation.attempts;
    observation.target = reinterpret_cast<uintptr_t>(target.Get());
    D3D11_RENDER_TARGET_VIEW_DESC rtv{};
    if (view) {
      view->GetDesc(&rtv);
    }
    observation.view_format = rtv.Format;
    observation.texture = {};
    ComPtr<ID3D11Texture2D> texture;
    if (target && SUCCEEDED(target.As(&texture))) {
      texture->GetDesc(&observation.texture);
    }
  }
#endif
  output->redirected.Reset();
  if (!target) return;
  if (reinterpret_cast<uintptr_t>(target.Get()) != output->buffer) {
    if (output->replay.Save(context, target.Get())) {
      output->offscreen.InvalidateCopy();
      output->redirected = std::move(target);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (observation.enabled) {
        observation.proxy_saved = true;
      }
#endif
    }
    return;
  }
  if (!output->EnsureBefore(context)) return;
  CopyWhole(context, output->before.Get(), target.Get());
  output->overlay.saved = true;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (observation.enabled) {
    ++observation.saved;
  }
#endif
}

inline void Observe(ID3D11DeviceContext* context, Output* output, uint32_t vertices, uint32_t instances) {
  Observe(context, output, vertices, instances, [output] { output->Replaced(); });
}

}  // namespace renodx::addons::dlss5::internal::scene_layers::dx11
