/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

#include "temporal_media.hpp"

namespace renodx::addons::dlss5::temporal_media {

class RecordedColorWrites {
  struct CopyWrite {
    Resource source;
    Resource destination;
    guides::Rect extent;
  };
  struct ClearWrite {
    Resource destination;
    std::vector<D3D12_RECT> rectangles;
  };
  using Write = std::variant<CopyWrite, ClearWrite>;

  std::shared_mutex mutex_;
  std::unordered_map<const ID3D12CommandList*, std::vector<Write>> writes_;
  std::atomic_bool has_writes_{false};

 public:
  // The native copy boundary has already recorded the operation. A later
  // actual queue submission, not the recording callback, transfers lineage.
  void Copy(const ID3D12CommandList* list, ID3D12Resource* source, ID3D12Resource* destination,
            uint32_t source_subresource, uint32_t destination_subresource, const D3D12_BOX* box) {
    if (source == nullptr || destination == nullptr || source == destination || !registry.HasBindings()) return;
    const auto from = source->GetDesc();
    const auto to = destination->GetDesc();
    if (from.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || to.Dimension != from.Dimension
        || from.MipLevels == 0 || to.MipLevels == 0 || from.Width > UINT32_MAX || to.Width > UINT32_MAX) return;
    const bool full_resource = source_subresource == UINT32_MAX && destination_subresource == UINT32_MAX;
    if (full_resource && (from.MipLevels != to.MipLevels || from.DepthOrArraySize != to.DepthOrArraySize)) return;
    const uint32_t copies = (full_resource ? from.MipLevels * from.DepthOrArraySize : 1u);
    std::unique_lock lock(mutex_);
    for (uint32_t index = 0; index < copies; ++index) {
      const uint32_t src_sub = (full_resource ? index : source_subresource);
      const uint32_t dst_sub = (full_resource ? index : destination_subresource);
      const uint32_t from_mip = src_sub % from.MipLevels;
      const uint32_t to_mip = dst_sub % to.MipLevels;
      const uint32_t width = std::max(1u, static_cast<uint32_t>(from.Width) >> from_mip);
      const uint32_t height = std::max(1u, from.Height >> from_mip);
      if (width != std::max(1u, static_cast<uint32_t>(to.Width) >> to_mip)
          || height != std::max(1u, to.Height >> to_mip)) continue;
      if (box != nullptr && (box->left != 0 || box->top != 0 || box->front != 0 || box->right != width || box->bottom != height || box->back != 1)) continue;
      auto& target = writes_[list];
      target.emplace_back(CopyWrite{.source = {reinterpret_cast<uintptr_t>(source), src_sub},
                                    .destination = {reinterpret_cast<uintptr_t>(destination), dst_sub},
                                    .extent = {.width = width, .height = height}});
      has_writes_.store(true, std::memory_order_release);
    }
  }

  // The caller has observed a native Clear actually being recorded on this
  // exact host RTV subresource. An empty rectangle list clears the whole view.
  void Clear(const ID3D12CommandList* list, Resource target, std::span<const D3D12_RECT> rectangles = {}) {
    if (list == nullptr || !target) return;
    std::unique_lock lock(mutex_);
    writes_[list].emplace_back(ClearWrite{
        .destination = target, .rectangles = {rectangles.begin(), rectangles.end()}});
    has_writes_.store(true, std::memory_order_release);
  }

  void Forget(const ID3D12CommandList* list) {
    if (!has_writes_.load(std::memory_order_acquire)) return;
    std::unique_lock lock(mutex_);
    writes_.erase(list);
    if (writes_.empty()) {
      has_writes_.store(false, std::memory_order_release);
    }
  }

  void Submit(uint32_t count, ID3D12CommandList* const* lists) {
    if (!registry.HasBindings()) return;
    std::shared_lock lock(mutex_);
    for (uint32_t index = 0; index < count; ++index) {
      const auto recording = writes_.find(lists[index]);
      if (recording == writes_.end()) continue;
      for (const auto& write : recording->second) {
        if (const auto* clear = std::get_if<ClearWrite>(&write)) {
          const auto target = registry.Inspect(clear->destination);
          if (!target) continue;
          const auto covers_body = [&] {
            if (clear->rectangles.empty()) return true;
            const auto& body = target->visible;
            const int64_t left = body.x;
            const int64_t right = left + body.width;
            const int64_t bottom = static_cast<int64_t>(body.y) + body.height;
            // Coverage changes only at a rectangle edge. Within each band,
            // overlapping X intervals must span the visible media body.
            for (int64_t top = body.y; top < bottom;) {
              auto next = bottom;
              for (const auto& rect : clear->rectangles) {
                if (rect.top > top) next = (std::min)(next, static_cast<int64_t>(rect.top));
                if (rect.bottom > top) next = (std::min)(next, static_cast<int64_t>(rect.bottom));
              }
              for (auto x = left; x < right;) {
                auto edge = x;
                for (const auto& rect : clear->rectangles) {
                  if (rect.top <= top && rect.bottom >= next && rect.left <= x) {
                    edge = (std::max)(edge, static_cast<int64_t>(rect.right));
                  }
                }
                if (edge == x) return false;
                x = edge;
              }
              top = next;
            }
            return true;
          };
          if (covers_body()) {
            registry.Retire(clear->destination);
          }
          continue;
        }
        const auto& copy = std::get<CopyWrite>(write);
        auto visible = copy.extent;
        if (const auto input = registry.Inspect(copy.source)) {
          visible = input->visible;
        }
        registry.Transfer(copy.source, copy.destination, visible, true);
      }
    }
  }
};

static RecordedColorWrites native_color_writes;

}  // namespace renodx::addons::dlss5::temporal_media
