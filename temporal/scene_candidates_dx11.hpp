/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live_d3d11.cpp, CloseStats, EndVelocitySegment,
// CopyVelocity and Capture. Copyright (c) 2026 Michael Robles (MIT).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

#include "scene_unity_dx11.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"

namespace renodx::addons::dlss5::scene_feed::dx11::discovery {

namespace graph = ::scene_feed::graph;

// Luma and vectors stay on the source device. Read the game's SRV-capable
// allocation in place when it is still live. A private copy is needed at
// a destructive boundary, for an array slice, or without an SRV binding.
inline LiveField ReadPlane(ID3D11DeviceContext* context, Surface surface, ID3D11Texture2D* texture,
                           SceneCopy& scratch, bool save = false) noexcept {
  if (!texture || !context || surface.samples != 1) return {};
  LiveField result{.key = surface.id, .surface = surface, .active = {surface.width, surface.height}};
  if (!save) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if ((desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) && desc.ArraySize == 1) {
      D3D11_SHADER_RESOURCE_VIEW_DESC srv{.Format = surface.format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
      srv.Texture2D = {surface.mip, 1};
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      if (SUCCEEDED(device->CreateShaderResourceView(texture, &srv, &result.view))) {
        result.image = texture;
        return result;
      }
    }
  }
  if (!scratch.Save(context, surface, texture)) return {};
  result.surface.mip = result.surface.subresource = 0;
  result.image = scratch.image;
  result.view = scratch.view;
  return result;
}

class MotionCandidates {
  struct Target {
    Surface surface;
    ComPtr<ID3D11Texture2D> texture;
    depth_policy::SceneRegion region;
    uint64_t key = 0;
    bool live = false;
  };
  struct Channel {
    uint64_t key = 0;
    depth_policy::SegmentCapture segment{1};
    SceneCopy scratch;
    LiveField saved;

    void Begin(uint64_t next) noexcept {
      if (key != next) segment.Reset();
      else segment.EndFrame();
      key = next;
      saved = {};
    }
  };
  std::array<Target, graph::kFrontier> targets_{};
  size_t count_ = 0;
  depth_policy::DepthPicker picker_;
  Channel main_, probe_;

  Target* Find(uint64_t id, bool by_key = false) noexcept {
    for (size_t i = 0; i < count_; ++i) {
      auto& target = targets_[i];
      if ((by_key ? target.key : target.surface.id) == id) return &target;
    }
    return nullptr;
  }

  static LiveField Read(ID3D11DeviceContext* context, Target& target, Channel& slot, bool save) noexcept {
    const auto& image = target.surface;
    auto field = ReadPlane(context, image, target.texture.Get(), slot.scratch, save);
    if (field) field.key = target.key;
    if (target.region.width) field.active = target.region;
    return field;
  }

 public:
  bool enabled = false;
  uint64_t main = 0, other = 0;
  SceneCopy color;
  bridge::CameraHistory camera;
  std::shared_ptr<MotionAudit> audit;

  void Begin(bool request) noexcept {
    if (!request && enabled) {
      *this = {};
      return;
    }
    enabled = request;
    for (size_t i = 0; i < count_; ++i) targets_[i] = {};
    count_ = 0;
    main_.Begin(main);
    probe_.Begin(other);
  }

  void Bind(const Surface& target, const ComPtr<ID3D11Texture2D>& texture, uint64_t sampled_key = 0) noexcept {
    if (!enabled || !texture || !target.id || target.samples != 1
        || (!sampled_key && !depth_policy::VelocityRank(target.format))) return;
    auto* found = Find(target.id);
    if (!found) {
      if (count_ == targets_.size()) return;
      found = &targets_[count_++];
    }
    // Dunia rotates the resource each frame. Track the pair for scoring,
    // but retain the actual image ID for sampling and destructive writes.
    const auto key = sampled_key ? sampled_key : target.id;
    const bool start = !found->live || found->key != key;
    found->key = key;
    found->surface = target;
    found->texture = texture;
    if (sampled_key && start) {
      // A known SRV can come from a compute writer or a four-channel
      // texture that is intentionally absent from generic RTV voting.
      found->live = true;
      found->region = {target.width, target.height};
      if (auto* channel = (main_.key == key ? &main_ : probe_.key == key ? &probe_ : nullptr)) {
        channel->segment.Draw(1);
      }
    }
  }

  void Draw(const Surface& target, uint32_t draws, const D3D11_VIEWPORT& viewport) noexcept {
    if (!enabled) return;
    auto* current = Find(target.id);
    if (!current) return;
    current->live = true;
    current->region = depth_policy::RegionOf(viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height,
                                             target.width, target.height, true);
    if (auto* channel = main_.key == current->key ? &main_ : probe_.key == current->key ? &probe_ : nullptr) {
      channel->segment.Draw(draws);
    }
  }

  template <class Apply>
  void AtResource(ID3D11Resource* resource, Apply apply) const noexcept {
    for (size_t i = 0; i < count_; ++i) {
      const auto& target = targets_[i];
      if (target.texture.Get() == resource && target.live) apply(target.surface.subresource);
    }
  }

  void Overwrite(ID3D11DeviceContext* context, uint64_t id, ID3D11Texture2D* saved = nullptr) noexcept {
    if (!enabled) return;
    auto* target = Find(id);
    if (!target || !target->live) return;
    target->live = false;
    auto* channel = main_.key == target->key ? &main_ : probe_.key == target->key ? &probe_ : nullptr;
    if (!channel || !channel->segment.EndSegment(!channel->segment.Captured())) return;
    if (saved) {
      // Recorded in the list before its own clear, visible only after
      // ExecuteCommandList. Do not copy whatever was bound before it.
      auto captured = target->surface;
      captured.mip = captured.subresource = 0;
      channel->saved = ReadPlane(context, captured, saved, channel->scratch);
      if (channel->saved) channel->saved.key = target->key;
      if (target->region.width) channel->saved.active = target->region;
    } else {
      channel->saved = Read(context, *target, *channel, true);
    }
  }

  LiveField Field(ID3D11DeviceContext* context, uint64_t key) noexcept {
    if (!enabled || !key) return {};
    auto* target = Find(key, true);
    Channel* channel = key == main_.key ? &main_ : key == probe_.key ? &probe_ : nullptr;
    if (channel && channel->saved && (!target || !target->live
        || channel->segment.CapturedDraws() >= channel->segment.Pending())) return channel->saved;
    if (!target || !target->live) return {};
    // A new pick can be used immediately, before the next frame's segment
    // recorder starts following it. Keep it separate from any saved plane.
    Channel current;
    return Read(context, *target, channel ? *channel : current, false);
  }

  void Finish(const graph::Discovery& scene, const graph::Candidate* pool, size_t count, uint64_t number,
              uint64_t bound = 0, bool direct = false, uint64_t suggested = 0) noexcept {
    if (!enabled) return;
    // Learning narrows the picker only when the graph independently
    // prefers the same resource. Keep its comparison candidate until proven.
    if (bound && !scene.feedback.Rejected(bound, number) && (direct || scene.Preferred(true, number) == bound)) {
      main = bound;
      other = (direct ? 0 : scene.Alternative(pool, count, true, main, number));
      return;
    }
    std::array<depth_policy::DepthUse, graph::kFrontier> votes;
    size_t used = 0;
    uint64_t best = 0;
    uint32_t score = 0;
    if (scene.feedback.Rejected(picker_.Main(), number)) picker_.Forget(picker_.Main());
    for (size_t i = 0; i < count; ++i) {
      const auto& candidate = pool[i];
      if (!candidate.motion || !candidate.draws || scene.feedback.Rejected(candidate.key, number)
          || (scene.last.HasLinks(true) && !scene.last.Linked(candidate.key))) continue;
      const auto value = (candidate.rank << 24) | (std::min)(candidate.draws, 0x00ffffffu);
      votes[used++] = {candidate.key, value};
      if (value > score) {
        best = candidate.key;
        score = value;
      }
    }
    const auto preferred = suggested && !scene.feedback.Standing(number) && !scene.feedback.Rejected(suggested, number)
        ? suggested : scene.Preferred(true, number);
    main = picker_.Update(votes.data(), used, preferred);
    if (std::none_of(votes.begin(), votes.begin() + used, [&](const auto& use) { return use.key == main; })) main = best;
    other = scene.Alternative(pool, count, true, main, number);
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::discovery
