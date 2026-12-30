/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <vector>

#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h"

namespace renodx::addons::dlss5::internal::scene_layers {

template <size_t Capacity, typename Copy>
inline std::shared_ptr<Copy> AcquireSnapshot(std::vector<std::shared_ptr<Copy>>& pool, ID3D12Device* device,
                                             D3D12_RESOURCE_DESC shape, D3D12_RESOURCE_FLAGS flags,
                                             bool (*supports)(ID3D12Device*, DXGI_FORMAT) = nullptr) {
  auto entry = std::ranges::find_if(pool, [](const auto& item) { return item.use_count() == 1 && item->Reusable(); });
  if (entry == pool.end()) {
    if (pool.size() >= Capacity) return {};
    pool.push_back(std::make_shared<Copy>());
    entry = pool.end() - 1;
  }
  auto& copy = **entry;
  if (copy.image) {
    const auto existing = copy.image->GetDesc();
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    if (existing.Width != shape.Width || existing.Height != shape.Height || existing.Format != shape.Format
        || FAILED(copy.image->GetDevice(IID_PPV_ARGS(&owner))) || device != owner.Get()) {
      copy.image.Reset();
      copy.heap.Reset();
    }
  }
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  if (!copy.image) {
    if (supports && !supports(device, shape.Format)) return {};
    D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    shape.Flags = flags;
    shape.Alignment = 0;
    shape.MipLevels = 1;
    shape.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
            read, nullptr, IID_PPV_ARGS(&copy.image)))) return {};
  }
  return *entry;
}

// Acquisition only appends or reuses a slot. Retire the prefix that existed
// at stream exit, never slots appended later by a surviving presenter.
template <typename Snapshot, size_t Capacity>
struct SnapshotRetirement {
  std::atomic_bool pending = false;
  size_t copies = 0, targets = 0;

  void Collect(std::mutex& mutex, std::vector<Snapshot>& snapshots, std::vector<Snapshot>& redrawn,
               bool closing = false) {
    if (!closing && !pending.load(std::memory_order_acquire)) return;
    // Release driver objects outside the pool lock. A final COM Release
    // can synchronously call back into resource and device destruction.
    std::array<Snapshot, 2 * Capacity> released;
    size_t count = 0;
    std::lock_guard lock(mutex);
    const auto collect = [&](auto& pool, size_t& remaining) {
      if (closing) {
        remaining = pool.size();
      }
      const auto end = pool.begin() + remaining;
      const auto kept = std::remove_if(pool.begin(), end, [&](const auto& item) {
        if (item.use_count() != 1 || !item->Reusable()) return false;
        released[count++] = item;
        return true;
      });
      remaining = static_cast<size_t>(kept - pool.begin());
      pool.erase(kept, end);
    };
    collect(snapshots, copies);
    collect(redrawn, targets);
    pending.store(copies || targets, std::memory_order_release);
  }
};

// live_d3d12.cpp PassPicture / JoinedFrom. Keep distinct, large color
// inputs, excluding guides, auxiliary mips and any bound output.
struct Pictures {
  using Read = ::scene_feed::layers::Read;
  std::array<Read, 16> images{};
  uint32_t count = 0;
  uint32_t width, height;

  // An input of the final shader need not be a display format.
  static DXGI_FORMAT InputFormat(DXGI_FORMAT view) noexcept {
    if (view == DXGI_FORMAT_R11G11B10_FLOAT || view == DXGI_FORMAT_R32G32B32A32_FLOAT) return view;
    return ::scene_feed::layers::Storage(view);
  }

  void Add(Read image) {
    if (!image.id || !::scene_feed::layers::LargePart(image.width, image.height, width, height)) return;
    image.format = InputFormat(image.format);
    if (image.format == DXGI_FORMAT_UNKNOWN) return;
    for (uint32_t i = 0; i < count; ++i) {
      if (images[i].id == image.id) return;
    }
    if (count < images.size()) {
      images[count++] = image;
    }
  }

  int Picture() const noexcept { return ::scene_feed::layers::Picture(images.data(), count, width, height); }

  template <typename Score>
  uintptr_t Joined(Score score) const {
    if (count < 2 || count > 3) return 0;
    uintptr_t layer = 0;
    uint32_t found = 0;
    for (uint32_t i = 0; i < count; ++i) {
      if (score(images[i]) < ::scene_feed::layers::kSureApart) continue;
      ++found;
      layer = images[i].id;
    }
    return found == 1 ? layer : 0;
  }
};

struct InterfaceDraws {
  ::scene_feed::layers::Apart draws;
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
  std::array<float, 4> clear{};

  void Add(const InterfaceDraws& other) {
    draws.laid += other.draws.laid;
    draws.solid += other.draws.solid;
    draws.filled += other.draws.filled;
    if (other.draws.cleared) {
      draws.cleared = true;
      view = other.view;
      clear = other.clear;
    }
  }
};

// Each replay owns its RTVs until its recording ends. Application RTV
// descriptors need only have been valid when the application bound them.
struct ReplayViews {
  D3D12_CPU_DESCRIPTOR_HANDLE drawn{}, output{}, layer{};

  bool Prepare(ID3D12Device* device, Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>& heap,
               ID3D12Resource* result, ID3D12Resource* target, DXGI_FORMAT view,
               ID3D12Resource* source, DXGI_FORMAT clear_view) {
    if (!heap) {
      const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3};
      if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)))) return false;
    }
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    drawn = heap->GetCPUDescriptorHandleForHeapStart();
    output.ptr = drawn.ptr + stride;
    layer.ptr = output.ptr + stride;
    D3D12_RENDER_TARGET_VIEW_DESC rtv{view, D3D12_RTV_DIMENSION_TEXTURE2D};
    device->CreateRenderTargetView(result, &rtv, drawn);
    device->CreateRenderTargetView(target, &rtv, output);
    if (clear_view != DXGI_FORMAT_UNKNOWN) {
      rtv.Format = clear_view;
      device->CreateRenderTargetView(source, &rtv, layer);
    }
    return true;
  }

  // DrawApart / RedrawLast. ReShade offers a pre-draw event. Draw privately
  // first, restoring the exact source bytes, read mask and OM target before
  // returning to the original draw. No allocation or callback into the
  // application is allowed once the first barrier has been recorded.
  template <typename DrawCall>
  void Record(ID3D12GraphicsCommandList* list, ID3D12Resource* source, D3D12_RESOURCE_STATES reading,
              ID3D12Resource* held, ID3D12Resource* result, const float* clear, ID3D12Resource* picture,
              DrawCall draw) const noexcept {
    constexpr auto rest = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto from = D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr auto to = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
    const auto move = [&](std::initializer_list<D3D12_RESOURCE_TRANSITION_BARRIER> changes) {
      D3D12_RESOURCE_BARRIER barriers[4]{};
      UINT count = 0;
      for (const auto& change : changes) {
        barriers[count++].Transition = change;
      }
      list->ResourceBarrier(count, barriers);
    };
    move({{source, 0, reading, from}, {held, 0, rest, to}, {result, 0, rest, target}});
    list->CopyResource(held, source);
    if (picture) {
      move({{source, 0, from, to}, {picture, 0, rest, from}});
      list->CopyResource(source, picture);
      move({{source, 0, to, reading}, {picture, 0, from, rest}});
    } else {
      move({{source, 0, from, target}});
      list->ClearRenderTargetView(layer, clear, 0, nullptr);
      move({{source, 0, target, reading}});
    }
    constexpr float empty[4]{};
    list->ClearRenderTargetView(drawn, empty, 0, nullptr);
    list->OMSetRenderTargets(1, &drawn, FALSE, nullptr);
    draw();
    move({{source, 0, reading, to}, {held, 0, to, from}, {result, 0, target, rest}});
    list->CopyResource(source, held);
    move({{source, 0, to, reading}, {held, 0, from, rest}});
    list->OMSetRenderTargets(1, &output, FALSE, nullptr);
  }
};
}  // namespace renodx::addons::dlss5::internal::scene_layers
