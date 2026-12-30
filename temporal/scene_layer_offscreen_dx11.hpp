/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#if defined(NR_NEXUS_DEV_CONTROL)
#include <cstdio>
#endif
#include <span>

#include "scene_inputs_dx11.hpp"
#include "scene_layer_replay_dx11.hpp"
#include "scene_layer_rule.hpp"

namespace renodx::addons::dlss5::internal::scene_layers::dx11 {
namespace layers = ::scene_feed::layers;
namespace rules = scene_feed::layer_rule;
namespace database = scene_feed::database;

// live_d3d12.cpp ApartDraw / JoinedFrom. Only follow distinct images
// actually consumed by a multi-picture display pass. A recycled COM
// address must learn its own history, even when the dimensions match.
struct JoinedInput {
  uintptr_t id = 0, generation = 0;
  layers::Apart draws;
  LayerClear clear;
  uint32_t score = 0, next_score = 0;

  void Reset(DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN, const float* color = nullptr) {
    draws = {};
    clear = {};
    if (color && view != DXGI_FORMAT_UNKNOWN) {
      draws.cleared = true;
      clear.view = view;
      std::copy_n(color, clear.color.size(), clear.color.begin());
    }
  }
};

struct JoinedLayers {
  std::array<JoinedInput, 8> inputs{};
  uint32_t next = 0;
  bool changed = false;
  uint32_t shader = 0;
  database::Route route = database::Route::PROCESS;

  JoinedInput* Find(uintptr_t id) {
    for (auto& one : inputs) {
      if (one.id == id) return &one;
    }
    return nullptr;
  }

  JoinedInput* Select(std::span<const layers::Read> reads, UINT width, UINT height, rules::Choice hint = {}) {
    std::array<uintptr_t, 3> images{};
    size_t count = 0;
    for (const auto& image : reads) {
      if (!layers::LargePart(image.width, image.height, width, height)) continue;
      if (count == images.size()) return nullptr;
      images[count++] = image.id;
    }
    if (count < 2) return nullptr;
    JoinedInput* layer = nullptr;
    uint32_t found = 0;
    const auto preferred = (hint.index < reads.size() ? reads[hint.index].id : 0);
    const auto selected = std::find(images.begin(), images.begin() + count, preferred);
    if (selected != images.begin() + count) {
      std::iter_swap(images.begin(), selected);
    }
    for (const auto id : std::span(images).first(count)) {
      if (hint.direct && id != preferred) continue;
      const auto generation = scene_feed::dx11::internal::SurfaceId(reinterpret_cast<ID3D11Resource*>(id));
      if (!generation) continue;
      auto* one = Find(id);
      if (!one) {
        do {
          one = &inputs[next++ % inputs.size()];
        } while (one->id && std::find(images.begin(), images.end(), one->id) != images.end());
        changed = true;
      }
      if (one->generation != generation || one->id != id) {
        *one = {.id = id, .generation = generation};
      }
      // Several passes can read the same image. Count each turn only
      // once and freeze its evidence before any later use as scratch.
      if (hint.direct) return one->draws.cleared && !one->draws.filled ? one : nullptr;
      one->next_score = layers::Apartness(one->score, one->draws);
      if (one->next_score < layers::kSureApart) continue;
      ++found;
      layer = one;
    }
    return found == 1 && layer->draws.cleared && !layer->draws.filled ? layer : nullptr;
  }

  void ClearFrame() {
    for (auto& one : inputs) {
      one.score = one.next_score;
      one.Reset();
    }
  }
};

// live_d3d11.cpp PictureRead. Alternate views of the same allocation are
// one picture. Replace each slot through the view the shader actually uses.
struct Picture {
  uintptr_t source = 0;
  std::array<UINT, 4> slots = {};
  uint32_t count = 0;
  bool several = false;
  const JoinedInput* layer = nullptr;
  rules::Input binding;
};

#if defined(NR_NEXUS_DEV_CONTROL)
// A bounded snapshot at the actual output read. Identity alone never
// publishes an input to the production offscreen tracker.
struct PictureProbe {
  struct Input {
    layers::Read read;
    DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
    UINT slot = 0;
    bool accepted = false;
    layers::Offscreen tracked;
    JoinedInput joined;
  };
  uint32_t vertices = 0, instances = 0, crc = 0, count = 0;
  uintptr_t target = 0, pixel = 0, source = 0, layer = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool inspected = false, reflected = false, several = false;
  std::array<Input, 4> inputs{};
};
#endif

using TextureSlots = std::bitset<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>;

inline Picture PictureRead(ID3D11DeviceContext* context, UINT width, UINT height, const TextureSlots* declared,
                           JoinedLayers* joined = nullptr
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
  rules::Input binding;
  if (joined && database::Ready()) {
    binding.layout = database::Layout({joined->shader});
  }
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
    if (binding.layout) {
      binding.layout = database::Layout({binding.layout, i, static_cast<uint32_t>(desc.Format), static_cast<uint32_t>(srv.Format),
          desc.Width == width, desc.Height == height, layers::LargePart(desc.Width, desc.Height, width, height),
          layers::LargePart(desc.Width, desc.Height, width, height, 75)});
    }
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
  const auto route = (joined ? joined->route : database::Route::PROCESS);
  if (binding.layout && count) {
    binding.format = static_cast<uint32_t>(reads[0].format);
    binding.layout = database::Layout({binding.layout, count});
  }
  const auto hint = rules::Preferred(binding, count, database::Field::LAYERS, route);
  const auto from = (full ? layers::kSeveralPictures
      : hint.direct ? static_cast<int>(hint.index) : layers::Picture(reads.data(), count, width, height));
  Picture result{.several = from == layers::kSeveralPictures, .binding = binding};
  if (from >= 0) {
    result.source = reads[from].id;
    result.binding.index = static_cast<uint32_t>(from);
  } else if (result.several && joined && declared && !full) {
    // Without the shader's declared slots a stale binding is
    // indistinguishable from an input to the composition.
    result.layer = joined->Select(std::span(reads).first(count), width, height,
                                   rules::Preferred(binding, count, database::Field::UI, route));
    if (result.layer) {
      while (result.binding.index < count && reads[result.binding.index].id != result.layer->id) {
        ++result.binding.index;
      }
    }
  }
  if (!result.source && !result.layer) return result;
  const auto replaced = result.layer ? result.layer->id : result.source;
  for (UINT i = 0; i < limit; ++i) {
    if (ids[i] != replaced) continue;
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
  JoinedLayers joined;
  bool changed = false;
  bool clean = false;
  uint64_t program_layout = 0;  // Belongs to the single saved replay texture.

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
    changed = true;
    one = {.id = id};
    return false;
  }

  void ClearFrame() {
    for (auto& one : tracked) {
      one.Clear();
    }
    joined.ClearFrame();
    clean = false;
    program_layout = 0;
  }

  void InvalidateCopy() {
    program_layout = 0;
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
