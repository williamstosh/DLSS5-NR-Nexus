/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#if defined(NR_NEXUS_DEV_CONTROL)
#include <cstdio>
#endif
#include <span>

#include "scene_layer_replay_dx11.hpp"

namespace renodx::addons::dlss5::internal::scene_layers::dx11 {
namespace layers = ::scene_feed::layers;

// live_d3d11.cpp PictureRead. Alternate views of the same allocation are
// one picture. Replace each slot through the view the shader actually uses.
struct Picture {
  uintptr_t source = 0;
  std::array<UINT, 4> slots = {};
  uint32_t count = 0;
  bool several = false;
};

#if defined(NR_NEXUS_DEV_CONTROL)
// A bounded snapshot at the actual output read. Identity alone never
// publishes an input to the production offscreen tracker.
struct PictureProbe {
  struct Writes {
    uintptr_t id = 0;
    uint32_t clears = 0, binds = 0, draws = 0, copies = 0;
    uint32_t alpha = 0, opaque = 0, other = 0, depth = 0, redirected = 0;
    bool transparent = false, black = false;
  };
  struct Input {
    layers::Read read;
    DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
    UINT slot = 0;
    bool accepted = false;
    layers::Offscreen tracked;
    Writes writes;
  };
  uint32_t vertices = 0, instances = 0, crc = 0, count = 0;
  uintptr_t target = 0, pixel = 0, source = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool inspected = false, reflected = false, several = false;
  std::array<Input, 4> inputs{};
};
#endif

using TextureSlots = std::bitset<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>;

inline Picture PictureRead(ID3D11DeviceContext* context, UINT width, UINT height, const TextureSlots* declared
#if defined(NR_NEXUS_DEV_CONTROL)
                           , PictureProbe* probe = nullptr
#endif
) {
  std::array<layers::Read, 16> reads{};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
  std::array<uintptr_t, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> ids{};
  auto limit = static_cast<UINT>(views.size());
  if (declared) {
    while (limit && !declared->test(limit - 1)) {
      --limit;
    }
  }
  if (!limit) return {};
  context->PSGetShaderResources(0, limit, views.data());
  uint32_t count = 0;
  bool full = false;
  for (UINT i = 0; i < limit; ++i) {
    if (!views[i]) continue;
    ComPtr<ID3D11ShaderResourceView> view;
    view.Attach(views[i]);
    if (declared && !declared->test(i)) continue;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    view->GetDesc(&srv);
    if (srv.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || srv.Texture2D.MostDetailedMip) continue;
    ComPtr<ID3D11Resource> resource;
    ComPtr<ID3D11Texture2D> texture;
    view->GetResource(&resource);
    if (!resource || FAILED(resource.As(&texture))) continue;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
    PictureProbe::Input* candidate = nullptr;
    if (probe && layers::LargePart(desc.Width, desc.Height, width, height)) {
      if (probe->count < probe->inputs.size()) {
        candidate = &probe->inputs[probe->count];
        candidate->read = {reinterpret_cast<uintptr_t>(resource.Get()), desc.Width, desc.Height, desc.Format};
        candidate->view = srv.Format;
        candidate->slot = i;
      }
      ++probe->count;
    }
#endif
    if (layers::Storage(desc.Format) == DXGI_FORMAT_UNKNOWN && desc.Format != DXGI_FORMAT_R11G11B10_FLOAT
        && desc.Format != DXGI_FORMAT_R32G32B32A32_FLOAT && desc.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS
        && desc.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS && desc.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS
        && desc.Format != DXGI_FORMAT_R10G10B10A2_TYPELESS) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (candidate) candidate->accepted = true;
#endif
    ids[i] = reinterpret_cast<uintptr_t>(resource.Get());
    bool listed = false;
    for (uint32_t n = 0; n < count; ++n) {
      listed |= reads[n].id == ids[i];
    }
    if (listed) continue;
    if (count == reads.size()) {
      full = true;
      continue;
    }
    reads[count++] = {ids[i], desc.Width, desc.Height, desc.Format};
  }
  const auto from = full ? layers::kSeveralPictures : layers::Picture(reads.data(), count, width, height);
  if (from < 0) return {.several = from == layers::kSeveralPictures};
  Picture result{.source = reads[from].id};
  for (UINT i = 0; i < limit; ++i) {
    if (ids[i] != result.source) continue;
    if (result.count == result.slots.size()) return {.several = true};
    result.slots[result.count++] = i;
  }
  return result;
}

// Follow only textures read by an actual output pass, as in
// OutputFinished. Each swap buffer owns its turn and a single saved image.
struct OffscreenLayers {
  std::array<layers::Offscreen, 4> tracked{};
  uint32_t next = 0;
  uintptr_t learned = 0, retired = 0;
  bool clean = false;

  layers::Offscreen* Find(uintptr_t id) {
    for (auto& one : tracked) {
      if (one.id == id) return &one;
    }
    return nullptr;
  }

  bool Finished(uintptr_t id) {
    if (!id) return false;
    if (const auto* one = Find(id)) return one->Kept();
    auto& one = tracked[next++ % tracked.size()];
    retired = one.id;
    learned = id;
    one = {.id = id};
    return false;
  }

  void ClearFrame() {
    for (auto& one : tracked) {
      one.Clear();
    }
    clean = false;
  }

  void InvalidateCopy() {
    for (auto& one : tracked) {
      one.saved = false;
    }
  }

  void Draw(ID3D11DeviceContext* context, layers::Offscreen& one, bool picture,
            ID3D11Resource* target, LayerReplay& replay) {
    if (one.Draw(picture) != layers::Step::Save || !replay.Save(context, target)) return;
    InvalidateCopy();
    one.saved = true;
  }
};

}  // namespace renodx::addons::dlss5::internal::scene_layers::dx11
