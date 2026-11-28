/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11.h>
#include <d3d11_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <tuple>
#include <utility>
#include <vector>

#include "../temporal_media.hpp"
#include "media_bink.hpp"

namespace renodx::addons::dlss5::temporal_media::bink_d3d11 {

using Microsoft::WRL::ComPtr;

namespace internal {

struct PlaneView {
  Resource source;
  uint32_t width = 0;
  uint32_t height = 0;
};
using PlaneKeys = std::array<Resource, bink::PLANE_COUNT>;

inline constexpr UINT COLOR_SAMPLES = bink::TILE_COUNT * 3;
using Samples = std::array<float, COLOR_SAMPLES>;

struct Material {
  uintptr_t device = 0;
  PlaneKeys planes;
  ComPtr<ID3D11PixelShader> shader;
  bink::BodyMark body;
  int64_t presented_ns = 0;
  Samples decoded;
  Samples rendered;
};

struct Target {
  Resource resource;
  guides::Rect visible;
};

struct PublishedView {
  Target target;
  uint64_t source = 0;
  uintptr_t device = 0;
  bink::BodyMark body;
  int64_t presented_ns = 0;
  Samples decoded;
  Samples rendered;
};

struct ColorReadback {
  ComPtr<ID3D11Texture2D> texture;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct Pending {
  uintptr_t device = 0;
  PlaneKeys planes;
  ComPtr<ID3D11PixelShader> shader;
  ColorReadback color;
  std::vector<bink::BodyMark> marks;
  std::array<ComPtr<ID3D11Texture2D>, bink::PLANE_COUNT> staging;
  ComPtr<ID3D11Query> completion;
  std::array<Target, 4> targets;
  std::array<ComPtr<ID3D11Query>, 4> target_completion;
  std::array<ColorReadback, 4> latest_color;
  std::array<ColorReadback, 4> forward_from;
  std::array<ColorReadback, 4> forward_result;
  std::optional<PublishedView> forwarded;
  int64_t submitted_ns = 0;
  bool valid_inputs = false;
  std::optional<PublishedView> replacement;
};

struct Owner {
  bink::BodyMark body;
  uint64_t id = 0;
};

struct State {
  std::shared_mutex mutex;
  std::array<Pending, 4> pending;
  std::vector<Material> materials;
  std::vector<PublishedView> outputs;
  std::vector<Owner> sources;
  std::atomic_bool observed{false};
};

static State state;
static thread_local bool staging_copies = false;

// ReShade's D3D11 Present callbacks already hold this recursive section.
// Enter it before the Bink state lock whenever staging calls need both.
class ImmediateContextLock {
 public:
  explicit ImmediateContextLock(ID3D11DeviceContext* context) noexcept {
    context->QueryInterface(IID_PPV_ARGS(&section_));
    if (section_ != nullptr) {
      section_->Enter();
    }
  }

  ~ImmediateContextLock() noexcept {
    if (section_ != nullptr) {
      section_->Leave();
    }
  }

  ImmediateContextLock(const ImmediateContextLock&) = delete;
  ImmediateContextLock& operator=(const ImmediateContextLock&) = delete;

 private:
  ComPtr<ID3D11Multithread> section_;
};

// A last Release can enter the protected device. Forget/retire callbacks and
// foreign-device eviction must drop these references after our locks unwind.
class RetiredResources {
 public:
  RetiredResources() = default;
  ~RetiredResources() {
    for (size_t i = 0; i < count_; ++i) {
      objects_[i]->Release();
    }
  }
  RetiredResources(const RetiredResources&) = delete;
  RetiredResources& operator=(const RetiredResources&) = delete;

  void Adopt(IUnknown* object) noexcept {
    if (object == nullptr) return;
    assert(count_ < objects_.size());
    objects_[count_++] = object;
  }

  void ResetSlot(Pending* slot, uintptr_t device = 0) noexcept {
    Adopt(slot->shader.Detach());
    Adopt(slot->color.texture.Detach());
    for (auto& texture : slot->staging) {
      Adopt(texture.Detach());
    }
    Adopt(slot->completion.Detach());
    for (size_t i = 0; i < slot->targets.size(); ++i) {
      Adopt(slot->target_completion[i].Detach());
      Adopt(slot->latest_color[i].texture.Detach());
      Adopt(slot->forward_from[i].texture.Detach());
      Adopt(slot->forward_result[i].texture.Detach());
    }
    *slot = {.device = device};
  }

 private:
  // A media transaction can invalidate both the previous and newly queued probes.
  static constexpr size_t SLOT_COUNT = std::tuple_size_v<decltype(State::pending)>;
  static constexpr size_t TARGET_COUNT = std::tuple_size_v<decltype(Pending::targets)>;
  std::array<IUnknown*, 2 * SLOT_COUNT * (4 + bink::PLANE_COUNT + 4 * TARGET_COUNT)> objects_;
  size_t count_ = 0;
};

template <typename Predicate>
inline void RemoveMaterials(RetiredResources* retired, Predicate matches, uintptr_t locked_device = 0) {
  auto material = state.materials.begin();
  while (material != state.materials.end()) {
    if (!matches(*material)) {
      ++material;
      continue;
    }
    if (material->device != locked_device) {
      retired->Adopt(material->shader.Detach());
    }
    material = state.materials.erase(material);
  }
}

inline uint32_t ColorBytes(DXGI_FORMAT format) noexcept {
  switch (format) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      return 8;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      return 4;
    default:
      return 0;
  }
}

inline float ColorLuma(const uint8_t* pixel, DXGI_FORMAT format) {
  std::array<float, 3> rgb{};
  if (format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
    uint16_t encoded[4]{};
    std::memcpy(encoded, pixel, sizeof(encoded));
    for (size_t i = 0; i < rgb.size(); ++i) {
      const auto word = encoded[i];
      const int exponent = (word >> 10u) & 31u;
      const auto fraction = static_cast<float>(word & 1023u);
      if (exponent == 31) return 0.f;
      rgb[i] = std::ldexp((exponent == 0 ? fraction : fraction + 1024.f), (exponent == 0 ? -24 : exponent - 25));
      if ((word & 32768u) != 0) rgb[i] = -rgb[i];
    }
  } else if (format == DXGI_FORMAT_R10G10B10A2_UNORM) {
    uint32_t encoded = 0;
    std::memcpy(&encoded, pixel, sizeof(encoded));
    for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = static_cast<float>((encoded >> (i * 10)) & 1023u) / 1023.f;
  } else {
    const bool rgba = format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    rgb = {pixel[rgba ? 0 : 2] / 255.f, pixel[1] / 255.f, pixel[rgba ? 2 : 0] / 255.f};
  }
  const float luma = (std::max)(0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2], 0.f);
  return (format == DXGI_FORMAT_R16G16B16A16_FLOAT ? luma / (1.f + luma) : luma);
}

inline std::array<UINT, 2> ColorPoint(const bink::Tile& tile, UINT point) {
  return {tile.left + point * (tile.right - tile.left - 1) / 2,
          tile.top + point * (tile.bottom - tile.top - 1) / 2};
}

inline bool SimilarStructure(const Samples& source, const Samples& rendered) {
  float source_sum = 0.f, rendered_sum = 0.f;
  for (UINT i = 0; i < COLOR_SAMPLES; ++i) {
    source_sum += source[i];
    rendered_sum += rendered[i];
  }
  float relation = 0.f, source_energy = 0.f, color_energy = 0.f;
  for (UINT i = 0; i < COLOR_SAMPLES; ++i) {
    const float x = source[i] - source_sum / COLOR_SAMPLES;
    const float y = rendered[i] - rendered_sum / COLOR_SAMPLES;
    relation += x * y;
    source_energy += x * x;
    color_energy += y * y;
  }
  return source_energy > 0.f && color_energy > 0.f
         && relation > 0.75f * std::sqrt(source_energy * color_energy);
}

inline HRESULT ReadColor(ID3D11DeviceContext* context, const ColorReadback& readback, Samples* output) {
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const auto status = context->Map(readback.texture.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (FAILED(status)) return status;
  const auto* pixels = static_cast<const uint8_t*>(mapped.pData);
  for (UINT i = 0; i < COLOR_SAMPLES; ++i) {
    (*output)[i] = ColorLuma(pixels + i * ColorBytes(readback.format), readback.format);
  }
  context->Unmap(readback.texture.Get(), 0);
  return S_OK;
}

inline bool ReplacedBody(const Samples& decoded, const Samples& prior, const Samples& current) {
  unsigned changed_tiles = 0;
  for (UINT tile = 0; tile < bink::TILE_COUNT; ++tile) {
    unsigned changed = 0;
    for (UINT point = 0; point < 3; ++point) {
      const UINT i = tile * 3 + point;
      changed += std::abs(current[i] - prior[i]) > (2.f / 255.f);
    }
    changed_tiles += changed >= 2;
  }
  // A small overlay may cover one tile. It does not replace the video body.
  return changed_tiles >= 2 && !SimilarStructure(decoded, current);
}

inline void RememberOutput(const PublishedView& view) {
  const auto existing = std::ranges::find_if(state.outputs, [&](const PublishedView& old) {
    return old.target.resource == view.target.resource;
  });
  if (existing != state.outputs.end()) {
    *existing = view;
  } else {
    if (state.outputs.size() >= state.pending.size() * 4) {
      state.outputs.erase(state.outputs.begin());
    }
    state.outputs.push_back(view);
  }
}

inline void Publish(const Material& material, const Target& target) {
  if (!target.resource || !bink::IsCurrent(material.body)) return;
  const auto owner_key = reinterpret_cast<uintptr_t>(&state);
  const auto& body = material.body;
  const auto found = std::ranges::find_if(state.sources, [&](const Owner& owner) {
    return owner.body.source_id == body.source_id;
  });
  uint64_t id = 0;
  if (found != state.sources.end()) {
    id = found->id;
    if (found->body.generation != body.generation) {
      registry.Reset(owner_key, body.source_id);
      found->body = body;
    }
  } else {
    id = registry.Open(owner_key, 0, body.source_id);
    if (id == 0) return;
    state.sources.push_back({.body = body, .id = id});
  }
  const auto current = registry.Inspect(target.resource);
  if (current && (current->metadata.public_pts || (current->metadata.source == id && current->metadata.confirmed_body_token == body.completed_token))) return;
  if (registry.Decoded(id, target.resource,
                       {.time = {.ticks = material.presented_ns}, .aperture = target.visible, .confirmed_body_token = body.completed_token},
                       true)) {
    RememberOutput({.target = target, .source = id, .device = material.device, .body = body,
                    .presented_ns = material.presented_ns, .decoded = material.decoded,
                    .rendered = material.rendered});
  }
}

inline void DropTarget(Pending* pending, size_t index, RetiredResources* retired = nullptr) {
  if (retired != nullptr) {
    retired->Adopt(pending->target_completion[index].Detach());
    retired->Adopt(pending->latest_color[index].texture.Detach());
    retired->Adopt(pending->forward_from[index].texture.Detach());
    retired->Adopt(pending->forward_result[index].texture.Detach());
  }
  pending->targets[index] = {};
  pending->target_completion[index].Reset();
  pending->latest_color[index] = {};
  pending->forward_from[index] = {};
  pending->forward_result[index] = {};
}

struct Invalidation {
  Resource resource;
  bool whole_image;
  bool whole_picture;
};

inline void Invalidate(const Invalidation& event, RetiredResources* retired) {
  const auto& [resource, whole_image, whole_picture] = event;
  const auto matches = [&](Resource old) {
    return old == resource || (whole_image && old.handle == resource.handle);
  };
  internal::RemoveMaterials(retired, [&](const internal::Material& entry) {
    return std::ranges::any_of(entry.planes, matches);
  });
  if (whole_picture || whole_image) {
    std::erase_if(state.outputs, [&](const internal::PublishedView& view) { return matches(view.target.resource); });
  }
  if (whole_picture && !whole_image) {
    const auto binding = registry.Inspect(resource);
    if (binding && binding->metadata.confirmed_body_token != 0) {
      registry.Retire(resource);
    }
  }
  for (auto& read : state.pending) {
    if (read.completion == nullptr) continue;
    for (size_t i = 0; i < read.targets.size(); ++i) {
      if (matches(read.targets[i].resource)) {
        internal::DropTarget(&read, i, retired);
      }
    }
    if (std::ranges::any_of(read.planes, matches)) {
      read.valid_inputs = false;
    }
    if (read.replacement && matches(read.replacement->target.resource)) {
      read.replacement.reset();
    }
  }
}

// D3D11 can synchronously deliver resource destruction from GetData or
// other native calls. Defer only our same-thread write callback until the
// current observation can retire its affected evidence without recursion.
class StateWrite {
 public:
  explicit StateWrite(RetiredResources* retired) : retired_(retired), lock_(state.mutex) { active_ = this; }
  ~StateWrite() {
    ApplyInvalidations();
    active_ = nullptr;
  }

  StateWrite(const StateWrite&) = delete;
  StateWrite& operator=(const StateWrite&) = delete;

  static bool Defer(const Invalidation& event) {
    if (active_ == nullptr) return false;
    active_->invalidations_.push_back(event);
    return true;
  }

  void ApplyInvalidations() {
    for (const auto& event : invalidations_) {
      Invalidate(event, retired_);
    }
    invalidations_.clear();
  }

 private:
  static inline thread_local StateWrite* active_ = nullptr;
  RetiredResources* retired_;
  std::unique_lock<std::shared_mutex> lock_;
  std::vector<Invalidation> invalidations_;
};

inline bool Overlaps(const guides::Rect& lhs, const guides::Rect& rhs) {
  return lhs.x < rhs.x + rhs.width && rhs.x < lhs.x + lhs.width
         && lhs.y < rhs.y + rhs.height && rhs.y < lhs.y + lhs.height;
}

inline bool PublishTargets(ID3D11DeviceContext* context, Pending* pending, const Material& material,
                           RetiredResources* retired, StateWrite* write, std::optional<size_t> priority) {
  bool complete = true;
  for (size_t index = 0; index < pending->targets.size(); ++index) {
    if (priority && *priority != index) continue;
    write->ApplyInvalidations();
    const auto& target = pending->targets[index];
    if (!target.resource) continue;
    const auto& output_color = pending->latest_color[index];
    if (!output_color.texture) {
      Publish(material, target);
      DropTarget(pending, index, retired);
      continue;
    }

    Material visible = material;
    auto result = ReadColor(context, output_color, &visible.rendered);
    bool valid = false;
    const auto& source_color = pending->forward_from[index];
    if (SUCCEEDED(result)) {
      if (source_color.texture) {
        Samples source_pixels{};
        Samples composed_pixels = visible.rendered;
        const auto& composed_color = pending->forward_result[index];
        result = ReadColor(context, source_color, &source_pixels);
        if (SUCCEEDED(result) && composed_color.texture) {
          result = ReadColor(context, composed_color, &composed_pixels);
        }
        valid = SUCCEEDED(result) && SimilarStructure(material.rendered, source_pixels)
                && SimilarStructure(source_pixels, composed_pixels)
                && (!composed_color.texture || !ReplacedBody(material.decoded, composed_pixels, visible.rendered));
      } else {
        valid = !ReplacedBody(material.decoded, material.rendered, visible.rendered);
      }
    }
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
      complete = false;
      continue;
    }
    if (valid) {
      write->ApplyInvalidations();
      Publish(visible, target);
    }
    DropTarget(pending, index, retired);
  }
  return complete;
}

inline void Consume(ID3D11DeviceContext* context, uintptr_t device, RetiredResources* retired, StateWrite* write,
                    Resource priority_target = {}) {
  const auto owner_key = reinterpret_cast<uintptr_t>(&state);
  std::erase_if(state.sources, [&](const Owner& owner) {
    if (bink::IsCurrent(owner.body)) return false;
    registry.Close(owner_key, owner.body.source_id);
    return true;
  });
  RemoveMaterials(retired, [](const Material& sample) { return !bink::IsCurrent(sample.body); }, device);
  std::erase_if(state.outputs, [](const PublishedView& view) {
    const auto binding = registry.Inspect(view.target.resource);
    return !binding || binding->metadata.source != view.source || binding->metadata.confirmed_body_token != view.body.completed_token;
  });

  for (auto& pending : state.pending) {
    write->ApplyInvalidations();
    if (pending.completion == nullptr || pending.device != device) continue;
    BOOL finished = FALSE;
    const auto status = context->GetData(pending.completion.Get(), &finished, sizeof(finished), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    write->ApplyInvalidations();
    std::optional<size_t> priority;
    if (status == S_FALSE || (status == S_OK && !finished)) {
      if (!priority_target) continue;
      const auto target = std::ranges::find(pending.targets, priority_target, &Target::resource);
      if (target == pending.targets.end()) continue;
      const auto index = static_cast<size_t>(target - pending.targets.begin());
      auto* completion = pending.target_completion[index].Get();
      if (completion == nullptr || completion == pending.completion.Get()) continue;
      // The exact consumer's readback can finish before a later draw on a
      // different destination. Its event also covers the earlier body copies.
      const auto target_status = context->GetData(completion, &finished, sizeof(finished), D3D11_ASYNC_GETDATA_DONOTFLUSH);
      write->ApplyInvalidations();
      if (target_status != S_OK || !finished || target->resource != priority_target) continue;
      priority = index;
    }
    if (pending.forwarded) {
      const auto& existing = *pending.forwarded;
      if (SUCCEEDED(status) && bink::IsCurrent(existing.body)) {
        if (!PublishTargets(context, &pending, {.device = device, .body = existing.body,
                                              .presented_ns = existing.presented_ns,
                                              .decoded = existing.decoded, .rendered = existing.rendered},
                            retired, write, priority)) continue;
      }
      if (priority) continue;
      pending = {.device = device, .color = std::move(pending.color), .staging = std::move(pending.staging)};
      continue;
    }
    const bool binds_body = pending.valid_inputs || std::ranges::any_of(pending.targets, [](const Target& target) {
                              return bool{target.resource};
                            });
    if (FAILED(status) || (!binds_body && !pending.replacement)) {
      pending = {};
      continue;
    }
    std::array<bink::PlaneMark, bink::PLANE_COUNT> result{};
    Samples decoded{};
    HRESULT map_result = S_OK;
    for (size_t plane = 0; binds_body && plane < bink::PLANE_COUNT; ++plane) {
      D3D11_MAPPED_SUBRESOURCE map{};
      map_result = context->Map(pending.staging[plane].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
      if (FAILED(map_result)) break;
      const auto& expected = pending.marks.front().planes[plane];
      result[plane].width = expected.width;
      result[plane].height = expected.height;
      for (size_t tile = 0; tile < bink::TILE_COUNT; ++tile) {
        const auto region = bink::Region(expected.width, expected.height, tile);
        const auto* bytes = static_cast<const uint8_t*>(map.pData) + tile * bink::TILE_ROWS * map.RowPitch;
        result[plane].hashes[tile] = bink::Fingerprint(bytes, map.RowPitch, region.right - region.left,
                                                       region.bottom - region.top);
        if (plane == 0) {
          for (UINT point = 0; point < 3; ++point) {
            const auto xy = ColorPoint(region, point);
            decoded[tile * 3 + point] = static_cast<float>(bytes[(xy[1] - region.top) * map.RowPitch + (xy[0] - region.left)]);
          }
        }
      }
      context->Unmap(pending.staging[plane].Get(), 0);
    }
    Samples rendered{};
    if (SUCCEEDED(map_result)) {
      map_result = ReadColor(context, pending.color, &rendered);
    }
    write->ApplyInvalidations();
    if (map_result == DXGI_ERROR_WAS_STILL_DRAWING) continue;
    if (FAILED(map_result)) {
      pending = {};
      continue;
    }
    if (pending.replacement) {
      const auto& view = *pending.replacement;
      const auto binding = registry.Inspect(view.target.resource);
      if (ReplacedBody(view.decoded, view.rendered, rendered)
          && binding && binding->metadata.source == view.source
          && binding->metadata.confirmed_body_token == view.body.completed_token) {
        registry.Retire(view.target.resource);
      }
      pending = {.device = device, .color = std::move(pending.color), .staging = std::move(pending.staging)};
      continue;
    }
    // The planes being bound does not prove that the shader drew this body.
    const bool drew_body = SimilarStructure(decoded, rendered);
    std::optional<bink::BodyMark> matched;
    for (const auto& body : pending.marks) {
      if (!drew_body) break;
      if (result != body.planes
          && !(result[0] == body.planes[0] && result[1] == body.planes[2] && result[2] == body.planes[1])) continue;
      if (!bink::IsCurrent(body)) continue;
      if (matched && (matched->source_id != body.source_id || matched->generation != body.generation)) {
        matched.reset();
        break;
      }
      // Indistinguishable retained decoder bodies keep the earliest token.
      if (!matched) matched = body;
    }
    if (matched) {
      Material material{.device = device, .planes = pending.planes, .shader = pending.shader, .body = *matched, .presented_ns = pending.submitted_ns, .decoded = decoded, .rendered = rendered};
      if (const auto previous = std::ranges::find(state.materials, material.planes, &Material::planes);
          previous != state.materials.end() && previous->body.completed_token == matched->completed_token
          && previous->body.source_id == matched->source_id) {
        material.presented_ns = previous->presented_ns;
      }
      if (pending.valid_inputs) {
        RemoveMaterials(retired, [&](const Material& entry) { return entry.planes == material.planes; }, device);
        if (state.materials.size() >= state.pending.size()) {
          if (state.materials.front().device != device) {
            retired->Adopt(state.materials.front().shader.Detach());
          }
          state.materials.erase(state.materials.begin());
        }
        state.materials.push_back(material);
      }
      if (!PublishTargets(context, &pending, material, retired, write, priority)) continue;
    } else if (priority) {
      DropTarget(&pending, *priority, retired);
    }
    if (priority) continue;
    pending = {.device = device, .color = std::move(pending.color), .staging = std::move(pending.staging)};
  }
  state.observed.store(!state.materials.empty() || !state.sources.empty()
                           || std::ranges::any_of(state.pending, [](const Pending& pending) { return pending.completion != nullptr; }),
                       std::memory_order_release);
}

inline bool QueueColor(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Resource* resource,
                       UINT subresource, DXGI_FORMAT format, const Target& view,
                       UINT luma_width, UINT luma_height, ColorReadback* read) {
  // A typed view defines the pixel encoding. The staging copy stays in its
  // DXGI format group even when the source storage itself was typeless.
  if (read->format != format) {
    read->texture.Reset();
    read->format = format;
  }
  if (read->texture == nullptr) {
    const D3D11_TEXTURE2D_DESC samples_desc{
        .Width = COLOR_SAMPLES, .Height = 1, .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    if (FAILED(device->CreateTexture2D(&samples_desc, nullptr, &read->texture))) return false;
  }
  staging_copies = true;
  for (UINT sample = 0; sample < COLOR_SAMPLES; ++sample) {
    const auto roi = bink::Region(luma_width, luma_height, sample / 3);
    const auto pixel = ColorPoint(roi, sample % 3);
    const UINT x = view.visible.x + static_cast<UINT>((uint64_t{pixel[0]} * view.visible.width) / luma_width);
    const UINT y = view.visible.y + static_cast<UINT>((uint64_t{pixel[1]} * view.visible.height) / luma_height);
    const D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
    context->CopySubresourceRegion(read->texture.Get(), 0, sample, 0, 0, resource, subresource, &box);
  }
  staging_copies = false;
  return true;
}

inline void ObserveReplacement(ID3D11DeviceContext* context, ID3D11Device* device, ID3D11Resource* resource,
                               DXGI_FORMAT format, const Target& target, RetiredResources* retired, StateWrite* write, bool clipped = false) {
  constexpr D3D11_QUERY_DESC query{.Query = D3D11_QUERY_EVENT};
  const auto device_key = reinterpret_cast<uintptr_t>(device);
  bool refreshed = false;
  for (auto& read : state.pending) {
    if (read.completion == nullptr || read.device != device_key || (read.marks.empty() && !read.forwarded)) continue;
    for (size_t i = 0; i < read.targets.size(); ++i) {
      const auto& drawn = read.targets[i];
      if (drawn.resource != target.resource || !Overlaps(drawn.visible, target.visible)) continue;
      const auto& y = (read.forwarded ? read.forwarded->body.planes[0] : read.marks.front().planes[0]);
      ComPtr<ID3D11Query> completion;
      // A later draw may replace the target before the first probe can
      // publish. Keep its plane proof, validate this output after that draw.
      ColorReadback color;
      if (FAILED(device->CreateQuery(&query, &completion))
          || !QueueColor(device, context, resource, target.resource.subresource, format,
                                   drawn, y.width, y.height, &color)) {
        DropTarget(&read, i);
        continue;
      }
      context->End(completion.Get());
      if (read.forward_from[i].texture && !read.forward_result[i].texture) {
        read.forward_result[i] = std::move(read.latest_color[i]);
      }
      read.latest_color[i] = std::move(color);
      read.target_completion[i] = completion;
      read.completion = std::move(completion);
      refreshed = true;
    }
  }
  if (refreshed) return;
  const auto matches = [&](const PublishedView& view) {
    return view.device == device_key && view.target.resource == target.resource
           && Overlaps(view.target.visible, target.visible);
  };
  if (clipped && !std::ranges::any_of(state.outputs, matches)) return;
  Consume(context, device_key, retired, write);
  write->ApplyInvalidations();
  const auto known = std::ranges::find_if(state.outputs, matches);
  if (known == state.outputs.end()) return;
  auto free = std::ranges::find_if(state.pending, [&](const Pending& read) {
    return read.replacement && read.replacement->target.resource == target.resource;
  });
  if (free == state.pending.end()) {
    free = std::ranges::find_if(state.pending, [](const Pending& read) {
      return read.completion == nullptr;
    });
  }
  if (free == state.pending.end()) return;
  if (free->device != device_key) {
    retired->ResetSlot(&*free, device_key);
  }
  ComPtr<ID3D11Query> completion;
  if (FAILED(device->CreateQuery(&query, &completion))
      || !QueueColor(device, context, resource, target.resource.subresource, format,
                               known->target, known->body.planes[0].width,
                               known->body.planes[0].height, &free->color)) return;
  context->End(completion.Get());
  free->completion = std::move(completion);
  free->replacement = *known;
  state.observed.store(true, std::memory_order_release);
}

}  // namespace internal

inline void ForgetWrite(Resource resource, bool whole_image = false, bool whole_picture = false) {
  // Our staging writes are not application writes. A real resource destruction
  // can still arrive during them and must be recorded.
  if (!resource || (internal::staging_copies && !whole_image)) return;
  const internal::Invalidation event{.resource = resource, .whole_image = whole_image, .whole_picture = whole_picture};
  if (internal::StateWrite::Defer(event) || !internal::state.observed.load(std::memory_order_acquire)) return;
  internal::RetiredResources retired;
  std::unique_lock lock(internal::state.mutex);
  internal::Invalidate(event, &retired);
}

inline bool CopyLineage(Resource source, Resource destination, bool whole_image = false) {
  auto& state = internal::state;
  if (internal::staging_copies || !state.observed.load(std::memory_order_acquire) || !source) return false;
  const auto matches = [=](const internal::Target& target) {
    return (whole_image ? target.resource.handle == source.handle : target.resource == source);
  };
  if (!destination) {
    std::shared_lock lock(state.mutex);
    return std::ranges::any_of(state.pending, [&](const internal::Pending& read) {
      return read.completion != nullptr && std::ranges::any_of(read.targets, matches);
    });
  }
  std::unique_lock lock(state.mutex);
  bool tracked = false;
  bool source_pending = false;
  for (auto& read : state.pending) {
    if (read.completion == nullptr) continue;
    if (read.replacement && matches(read.replacement->target)) {
      source_pending = true;
    }
    const auto origin = std::ranges::find_if(read.targets, matches);
    if (origin == read.targets.end()) continue;
    source_pending = true;
    const auto empty = std::ranges::find_if(read.targets, [](const internal::Target& current) {
      return !current.resource;
    });
    if (empty != read.targets.end()) {
      *empty = {.resource = destination, .visible = origin->visible};
      const auto dest_index = static_cast<size_t>(empty - read.targets.begin());
      const auto source_index = static_cast<size_t>(origin - read.targets.begin());
      read.target_completion[dest_index] = read.target_completion[source_index];
      read.latest_color[dest_index] = read.latest_color[source_index];
      read.forward_from[dest_index] = read.forward_from[source_index];
      read.forward_result[dest_index] = read.forward_result[source_index];
      tracked = true;
    }
  }
  if (source_pending) return tracked;

  // A full copy of an already proven body preserves its rendered evidence.
  // The registry records the same sample only after the application copy.
  const auto copied = registry.Inspect(destination);
  if (!copied || copied->metadata.confirmed_body_token == 0) return tracked;
  const auto original = std::ranges::find_if(state.outputs, [&](const internal::PublishedView& view) {
    return view.target.resource == source && view.source == copied->metadata.source
           && view.body.completed_token == copied->metadata.confirmed_body_token;
  });
  if (original == state.outputs.end() || !bink::IsCurrent(original->body)) return tracked;
  auto alias = *original;
  alias.target = {.resource = destination, .visible = copied->visible};
  internal::RememberOutput(alias);
  return true;
}

inline void ObserveDraw(ID3D11DeviceContext* context, uint32_t vertices) {
  if (vertices < 3 || vertices > 6 || !bink::HasSources() || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  D3D11_PRIMITIVE_TOPOLOGY topology{};
  context->IAGetPrimitiveTopology(&topology);
  if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) return;
  D3D11_VIEWPORT viewport{};
  UINT viewports = 1;
  context->RSGetViewports(&viewports, &viewport);
  if (viewports != 1 || !std::isfinite(viewport.Width) || !std::isfinite(viewport.Height)
      || viewport.Width < 32.f || viewport.Height < 32.f) return;
  ComPtr<ID3D11RenderTargetView> target_view;
  context->OMGetRenderTargets(1, &target_view, nullptr);
  if (target_view == nullptr) return;
  std::optional<D3D11_RECT> clipped;
  ComPtr<ID3D11RasterizerState> raster;
  context->RSGetState(&raster);
  if (raster != nullptr) {
    D3D11_RASTERIZER_DESC desc{};
    raster->GetDesc(&desc);
    if (desc.ScissorEnable) {
      D3D11_RECT rectangle;
      UINT rectangles = 1;
      context->RSGetScissorRects(&rectangles, &rectangle);
      if (rectangles != 1) return;
      if (rectangle.left > viewport.TopLeftX || rectangle.top > viewport.TopLeftY
          || rectangle.right < viewport.TopLeftX + viewport.Width
          || rectangle.bottom < viewport.TopLeftY + viewport.Height) {
        if (!internal::state.observed.load(std::memory_order_acquire)) return;
        clipped = rectangle;
      }
    }
  }
  D3D11_RENDER_TARGET_VIEW_DESC target_shape{};
  target_view->GetDesc(&target_shape);
  if (target_shape.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D) return;
  ComPtr<ID3D11Resource> target_resource;
  ComPtr<ID3D11Texture2D> target_texture;
  target_view->GetResource(&target_resource);
  if (target_resource == nullptr || FAILED(target_resource.As(&target_texture))) return;
  D3D11_TEXTURE2D_DESC target_desc{};
  target_texture->GetDesc(&target_desc);
  const UINT mip = target_shape.Texture2D.MipSlice;
  if (mip >= target_desc.MipLevels || target_desc.SampleDesc.Count != 1
      || internal::ColorBytes(target_shape.Format) == 0) return;
  ComPtr<ID3D11PixelShader> shader;
  context->PSGetShader(&shader, nullptr, nullptr);
  if (shader == nullptr) return;
  const UINT width = (std::max)(target_desc.Width >> mip, 1u);
  const UINT height = (std::max)(target_desc.Height >> mip, 1u);
  if (!std::isfinite(viewport.TopLeftX) || !std::isfinite(viewport.TopLeftY) || viewport.TopLeftX < 0.f || viewport.TopLeftY < 0.f
      || viewport.TopLeftX + viewport.Width > static_cast<float>(width)
      || viewport.TopLeftY + viewport.Height > static_cast<float>(height)
      || viewport.Width * viewport.Height < 0.5 * width * height) return;
  const internal::Target target{
      .resource = {.handle = reinterpret_cast<uintptr_t>(target_resource.Get()), .subresource = mip},
      .visible = {.x = static_cast<uint32_t>(std::lround(viewport.TopLeftX)),
                  .y = static_cast<uint32_t>(std::lround(viewport.TopLeftY)),
                  .width = static_cast<uint32_t>(std::lround(viewport.Width)),
                  .height = static_cast<uint32_t>(std::lround(viewport.Height))}};
  if (clipped) {
    const auto& rect = target.visible;
    const auto left = (std::max)(clipped->left, static_cast<LONG>(rect.x));
    const auto top = (std::max)(clipped->top, static_cast<LONG>(rect.y));
    const auto right = (std::min)(clipped->right, static_cast<LONG>(rect.x + rect.width));
    const auto bottom = (std::min)(clipped->bottom, static_cast<LONG>(rect.y + rect.height));
    if (right <= left || bottom <= top) return;
    const internal::Target affected{
        .resource = target.resource,
        .visible = {.x = static_cast<uint32_t>(left), .y = static_cast<uint32_t>(top),
                    .width = static_cast<uint32_t>(right - left), .height = static_cast<uint32_t>(bottom - top)}};
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (device == nullptr) return;
    // A partial draw can replace an already known video body while remaining
    // ineligible to establish one itself.
    internal::RetiredResources retired;
    const internal::ImmediateContextLock context_lock(context);
    internal::StateWrite write(&retired);
    internal::ObserveReplacement(context, device.Get(), target_resource.Get(), target_shape.Format, affected, &retired, &write, true);
    return;
  }
  auto marks = bink::Snapshot();
  std::erase_if(marks, [&](const bink::BodyMark& body) {
    return std::abs(static_cast<double>(body.visible_width) / body.visible_height - viewport.Width / viewport.Height) > 0.02;
  });
  const bool may_forward = internal::state.observed.load(std::memory_order_acquire);
  if (marks.empty() && !may_forward) return;

  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
  context->PSGetShaderResources(0, static_cast<UINT>(views.size()), views.data());
  std::array<internal::PlaneView, bink::PLANE_COUNT> selected{};
  struct RgbView {
    internal::PlaneView plane;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };
  std::array<RgbView, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> rgb{};
  size_t rgb_count = 0;
  bool ambiguous = false;
  for (auto* borrowed : views) {
    ComPtr<ID3D11ShaderResourceView> view;
    view.Attach(borrowed);
    if (view == nullptr) continue;
    D3D11_SHADER_RESOURCE_VIEW_DESC projection{};
    view->GetDesc(&projection);
    if (projection.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) continue;
    const bool video_plane = projection.Format == DXGI_FORMAT_R8_UNORM;
    if ((!video_plane && (!may_forward || internal::ColorBytes(projection.Format) == 0))
        || (video_plane && ambiguous)) continue;
    ComPtr<ID3D11Resource> resource;
    ComPtr<ID3D11Texture2D> texture;
    view->GetResource(&resource);
    if (resource == nullptr || FAILED(resource.As(&texture))) continue;
    D3D11_TEXTURE2D_DESC storage{};
    texture->GetDesc(&storage);
    const UINT level = projection.Texture2D.MostDetailedMip;
    if (level >= storage.MipLevels || storage.SampleDesc.Count != 1) continue;
    const UINT columns = (std::max)(storage.Width >> level, 1u);
    const UINT rows = (std::max)(storage.Height >> level, 1u);
    const Resource key{.handle = reinterpret_cast<uintptr_t>(resource.Get()), .subresource = level};
    if (!video_plane) {
      if (key != target.resource) {
        rgb[rgb_count++] = {.plane = {.source = key, .width = columns, .height = rows}, .format = projection.Format};
      }
      continue;
    }
    if (storage.Format != DXGI_FORMAT_R8_TYPELESS && storage.Format != DXGI_FORMAT_R8_UNORM) continue;
    if (std::ranges::find(selected, key, &internal::PlaneView::source) != selected.end()) continue;
    auto slot = bink::PLANE_COUNT;
    if (std::ranges::any_of(marks, [&](const bink::BodyMark& body) {
          return body.planes[0].width == columns && body.planes[0].height == rows;
        })) {
      slot = 0;
    } else if (std::ranges::any_of(marks, [&](const bink::BodyMark& body) {
                 return body.planes[1].width == columns && body.planes[1].height == rows;
               })) {
      slot = (selected[1].source ? 2 : 1);
    }
    if (slot == bink::PLANE_COUNT) continue;
    if (selected[slot].source) {
      ambiguous = true;
    } else {
      selected[slot] = {.source = key, .width = columns, .height = rows};
    }
  }
  const bool complete = !ambiguous && std::ranges::all_of(selected, [](const internal::PlaneView& plane) {
    return bool{plane.source};
  });
  std::erase_if(marks, [&](const bink::BodyMark& body) {
    for (size_t i = 0; i < selected.size(); ++i) {
      if (body.planes[i].width != selected[i].width || body.planes[i].height != selected[i].height) return true;
    }
    return false;
  });
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (device == nullptr) return;
  const auto device_key = reinterpret_cast<uintptr_t>(device.Get());
  const internal::PlaneKeys keys{selected[0].source, selected[1].source, selected[2].source};
  auto& state = internal::state;
  internal::RetiredResources retired;
  const internal::ImmediateContextLock context_lock(context);
  internal::StateWrite state_write(&retired);
  constexpr D3D11_QUERY_DESC query{.Query = D3D11_QUERY_EVENT};
  if (!complete || marks.empty()) {
    // A video pass can render its YUV body to an RGB intermediate. The next
    // draw qualifies only when it binds that exact subresource and the GPU
    // samples on both sides match the already-established video structure.
    const RgbView* input = nullptr;
    internal::Target origin;
    internal::Pending* producing = nullptr;
    const internal::PublishedView* published = nullptr;
    bool different_sources = false;
    for (size_t i = 0; i < rgb_count; ++i) {
      const auto& candidate = rgb[i];
      internal::Pending* pending_source = nullptr;
      internal::Target source;
      for (auto& read : state.pending) {
        if (read.completion == nullptr || read.device != device_key || (read.marks.empty() && !read.forwarded)) continue;
        const auto found = std::ranges::find(read.targets, candidate.plane.source, &internal::Target::resource);
        if (found != read.targets.end()) {
          source = *found;
          pending_source = &read;
          break;
        }
      }
      const internal::PublishedView* known_source = nullptr;
      if (!pending_source) {
        const auto found = std::ranges::find_if(state.outputs, [&](const internal::PublishedView& view) {
          return view.device == device_key && view.target.resource == candidate.plane.source;
        });
        if (found == state.outputs.end() || !bink::IsCurrent(found->body)) continue;
        const auto current = registry.Inspect(found->target.resource);
        if (!current || current->metadata.source != found->source
            || current->metadata.confirmed_body_token != found->body.completed_token) continue;
        source = found->target;
        known_source = &*found;
      }
      if (input != nullptr && input->plane.source != candidate.plane.source) {
        different_sources = true;
        break;
      }
      input = &candidate;
      origin = source;
      producing = pending_source;
      published = known_source;
    }
    if (input != nullptr && !different_sources) {
      const auto& extent = input->plane;
      const auto& aperture = origin.visible;
      if (aperture.x <= extent.width && aperture.y <= extent.height
          && aperture.width <= extent.width - aperture.x && aperture.height <= extent.height - aperture.y) {
        const auto scaled = [](uint32_t coordinate, uint32_t output, uint32_t input_size) {
          return static_cast<uint32_t>(uint64_t{coordinate} * output / input_size);
        };
        const auto& rect = target.visible;
        const auto left = scaled(aperture.x, rect.width, extent.width);
        const auto top = scaled(aperture.y, rect.height, extent.height);
        const auto right = scaled(aperture.x + aperture.width, rect.width, extent.width);
        const auto bottom = scaled(aperture.y + aperture.height, rect.height, extent.height);
        const internal::Target destination{.resource = target.resource,
                                           .visible = {.x = rect.x + left, .y = rect.y + top,
                                                       .width = right - left, .height = bottom - top}};
        if (destination.visible.width != 0 && destination.visible.height != 0) {
          auto* write = producing;
          if (write == nullptr) {
            const auto free = std::ranges::find_if(state.pending, [](const internal::Pending& read) {
              return read.completion == nullptr;
            });
            if (free != state.pending.end()) {
              write = &*free;
            }
          }
          if (write != nullptr) {
            const auto target_slot = std::ranges::find_if(write->targets, [&](const internal::Target& old) {
              return !old.resource || old.resource == target.resource;
            });
            if (target_slot != write->targets.end()) {
              const auto index = static_cast<size_t>(target_slot - write->targets.begin());
              const auto& luma = (producing != nullptr && !producing->marks.empty()
                                      ? producing->marks.front().planes[0]
                                      : (producing != nullptr ? producing->forwarded->body.planes[0]
                                                            : published->body.planes[0]));
              internal::ColorReadback up, down;
              ComPtr<ID3D11Query> completion;
              if (SUCCEEDED(device->CreateQuery(&query, &completion))
                  && internal::QueueColor(device.Get(), context, reinterpret_cast<ID3D11Resource*>(extent.source.handle),
                                          extent.source.subresource, input->format, origin, luma.width, luma.height, &up)
                  && internal::QueueColor(device.Get(), context, target_resource.Get(), mip, target_shape.Format,
                                          destination, luma.width, luma.height, &down)) {
                context->End(completion.Get());
                for (auto& read : state.pending) {
                  if (read.replacement && read.replacement->target.resource == target.resource) read.replacement.reset();
                  for (size_t i = 0; i < read.targets.size(); ++i) {
                    if (read.targets[i].resource == target.resource) {
                      internal::DropTarget(&read, i, read.device == device_key ? nullptr : &retired);
                    }
                  }
                }
                const auto prior = registry.Inspect(target.resource);
                if (prior && prior->metadata.confirmed_body_token != 0) {
                  registry.Retire(target.resource);
                }
                if (published != nullptr) {
                  if (write->device != device_key) {
                    retired.ResetSlot(write, device_key);
                  }
                  write->forwarded = *published;
                }
                write->targets[index] = destination;
                write->forward_from[index] = std::move(up);
                write->latest_color[index] = std::move(down);
                write->target_completion[index] = completion;
                write->completion = std::move(completion);
                return;
              }
            }
          }
        }
      }
    }
    internal::ObserveReplacement(context, device.Get(), target_resource.Get(), target_shape.Format, target, &retired, &state_write);
    return;
  }
  internal::Consume(context, device_key, &retired, &state_write);
  state_write.ApplyInvalidations();
  for (auto& read : state.pending) {
    if (read.replacement && read.replacement->target.resource == target.resource) {
      read.replacement.reset();
    }
    if (!read.valid_inputs || read.planes != keys || read.shader.Get() != shader.Get()) {
      for (size_t i = 0; i < read.targets.size(); ++i) {
        if (read.targets[i].resource == target.resource) {
          internal::DropTarget(&read, i, read.device == device_key ? nullptr : &retired);
        }
      }
    }
  }
  state_write.ApplyInvalidations();
  if (const auto cached = std::ranges::find_if(state.materials, [&](const internal::Material& entry) {
        return entry.device == device_key && entry.planes == keys && entry.shader.Get() == shader.Get();
      });
      cached != state.materials.end()) {
    internal::Publish(*cached, target);
    return;
  }
  const auto existing = registry.Inspect(target.resource);
  if (existing && existing->metadata.confirmed_body_token != 0) {
    registry.Retire(target.resource);
  }
  if (const auto pending = std::ranges::find_if(state.pending, [&](const internal::Pending& read) {
        return read.completion != nullptr && read.targets[0].resource == target.resource && read.device == device_key
               && read.valid_inputs && read.planes == keys && read.shader.Get() == shader.Get();
      });
      pending != state.pending.end()) return;
  const auto available = std::ranges::find_if(state.pending, [](const internal::Pending& read) {
    return read.completion == nullptr;
  });
  if (available == state.pending.end()) return;
  if (available->device != device_key) {
    retired.ResetSlot(&*available, device_key);
  }
  const D3D11_TEXTURE2D_DESC readback{
      .Width = bink::TILE_COLUMNS, .Height = bink::TILE_ROWS * bink::TILE_COUNT, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R8_UNORM, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
  for (auto& texture : available->staging) {
    if (texture == nullptr && FAILED(device->CreateTexture2D(&readback, nullptr, &texture))) return;
  }
  ComPtr<ID3D11Query> completion;
  if (FAILED(device->CreateQuery(&query, &completion))
      || !internal::QueueColor(device.Get(), context, target_resource.Get(), mip, target_shape.Format, target,
                               selected[0].width, selected[0].height, &available->color)) return;
  internal::staging_copies = true;
  for (size_t i = 0; i < selected.size(); ++i) {
    for (size_t tile = 0; tile < bink::TILE_COUNT; ++tile) {
      const auto crop = bink::Region(selected[i].width, selected[i].height, tile);
      const D3D11_BOX box{crop.left, crop.top, 0, crop.right, crop.bottom, 1};
      context->CopySubresourceRegion(available->staging[i].Get(), 0, 0, static_cast<UINT>(tile) * bink::TILE_ROWS, 0,
                                     reinterpret_cast<ID3D11Resource*>(keys[i].handle), keys[i].subresource, &box);
    }
  }
  internal::staging_copies = false;
  context->End(completion.Get());
  available->target_completion[0] = completion;
  available->completion = std::move(completion);
  available->planes = keys;
  available->shader = std::move(shader);
  available->marks = std::move(marks);
  available->targets[0] = target;
  available->submitted_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
  available->valid_inputs = true;
  state.observed.store(true, std::memory_order_release);
}

inline void Poll(ID3D11Device* device, Resource priority_target = {}) {
  auto& state = internal::state;
  if (device == nullptr || !state.observed.load(std::memory_order_acquire)) return;
  ComPtr<ID3D11DeviceContext> context;
  device->GetImmediateContext(&context);
  if (context == nullptr) return;
  internal::RetiredResources retired;
  const internal::ImmediateContextLock context_lock(context.Get());
  internal::StateWrite write(&retired);
  internal::Consume(context.Get(), reinterpret_cast<uintptr_t>(device), &retired, &write, priority_target);
}

inline void Retire(ID3D11Device* device) {
  auto& state = internal::state;
  if (device != nullptr && !state.observed.load(std::memory_order_acquire)) return;
  internal::RetiredResources retired;
  std::unique_lock lock(state.mutex);
  const auto device_key = reinterpret_cast<uintptr_t>(device);
  internal::RemoveMaterials(&retired, [&](const internal::Material& entry) {
    return device == nullptr || entry.device == device_key;
  });
  for (auto& read : state.pending) {
    if (device == nullptr || read.device == device_key) {
      retired.ResetSlot(&read);
    }
  }
  std::erase_if(state.outputs, [&](const internal::PublishedView& view) {
    return device == nullptr || view.device == device_key;
  });
  if (device == nullptr) {
    const auto owner_key = reinterpret_cast<uintptr_t>(&state);
    for (const auto& source : state.sources) registry.Close(owner_key, source.body.source_id);
    state.sources.clear();
    state.observed.store(false, std::memory_order_release);
  }
}

}  // namespace renodx::addons::dlss5::temporal_media::bink_d3d11
