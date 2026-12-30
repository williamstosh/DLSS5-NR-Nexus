/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include "../scene_feed.hpp"
#include "../submission_tracker.hpp"
#include "scene_depth_copy_dx12.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/census_policy.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/frame_snapshot.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::dx12 {

#if defined(NR_NEXUS_DEV_CONTROL)
namespace depth_diagnostics {
inline std::atomic_uint64_t armed{0}, closed{0}, registered{0}, reused{0};
inline std::atomic_uint64_t forwarded{0};
inline std::atomic_uint64_t rejected_pending{0}, rejected_content{0}, confirmed{0}, delivered{0};
}  // namespace depth_diagnostics
#endif

// Record needs the complete StateAfter mask. Neither COMMON nor COPY_SOURCE
// supplies a transition to COPY_SOURCE with two distinct, explicit states.
inline constexpr bool DepthReadState(D3D12_RESOURCE_STATES state) noexcept {
  constexpr UINT allowed = static_cast<UINT>(D3D12_RESOURCE_STATE_DEPTH_READ)
      | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  return state != D3D12_RESOURCE_STATE_COMMON && (static_cast<UINT>(state) & ~allowed) == 0;
}

// Small, distributed tiles of the private non-DSV snapshot. Partial
// CopyTextureRegion is not legal on the game's depth-stencil resource.
struct DepthSamples {
  static constexpr UINT EDGE = 8;
  static constexpr UINT GRID = 3;
  static_assert((EDGE * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0);

  UINT width = 0, height = 0, columns = 0, rows = 0;
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};

  // Like MFG Unlocker's D3D12 census, let the device describe plane zero.
  // D24 stores UNORM in the low 24 bits. D32S8 stores one float per texel
  // here, independent of the size of the combined depth/stencil format.
  bool Prepare(ID3D12Device* device, D3D12_RESOURCE_DESC target) {
    width = static_cast<UINT>(target.Width);
    height = target.Height;
    columns = std::min(GRID, width / EDGE);
    rows = std::min(GRID, height / EDGE);
    view = ::scene_feed::live_policy::DepthReadFormat(::scene_feed::live_policy::HandedDepthFormat(target.Format));
    target.Width = target.Height = EDGE;
    UINT64 row_bytes = 0;
    device->GetCopyableFootprints(&target, 0, 1, 0, &layout, nullptr, &row_bytes, nullptr);
    return view != DXGI_FORMAT_UNKNOWN && row_bytes == EDGE * TexelBytes() && layout.Footprint.RowPitch >= row_bytes;
  }

  UINT TexelBytes() const { return view == DXGI_FORMAT_R16_UNORM ? 2u : 4u; }
  UINT TileBytes() const { return layout.Footprint.RowPitch * EDGE; }
  UINT Size() const { return columns * rows * TileBytes(); }

  bool Record(ID3D12Device* device, native_guide_queue::GuideReadPacket& packet) const {
    if (!Size()) return false;
    const D3D12_HEAP_PROPERTIES readback{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = Size(), .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (!packet.depth_samples && FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &buffer,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&packet.depth_samples)))) return false;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {packet.depth.Get(), 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE};
    packet.reader->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = packet.depth.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = packet.depth_samples.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = layout;
    for (UINT row = 0; row < rows; ++row) {
      const UINT y = ((2 * row + 1) * height / rows - EDGE) / 2;
      for (UINT column = 0; column < columns; ++column) {
        const UINT x = ((2 * column + 1) * width / columns - EDGE) / 2;
        const D3D12_BOX box{x, y, 0, x + EDGE, y + EDGE, 1};
        dst.PlacedFootprint.Offset = (row * columns + column) * TileBytes();
        packet.reader->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
      }
    }
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    packet.reader->ResourceBarrier(1, &barrier);
    return true;
  }

  bool Varied(const uint8_t* samples, uint64_t token) const {
    if (!samples || !Size() || !token) return false;
    std::array<float, EDGE> previous{};
    UINT points = 0, varied = 0;
    for (UINT tile = 0; tile < columns * rows; ++tile) {
      const auto* block = samples + tile * TileBytes();
      for (UINT y = 0; y < EDGE; ++y) {
        const auto* line = block + y * layout.Footprint.RowPitch;
        float left = 0.f;
        for (UINT x = 0; x < EDGE; ++x) {
          float z;
          if (!::scene_feed::census_policy::DepthOf(view, line + x * TexelBytes(), z) || !(z >= 0.f && z <= 1.f)) return false;
          if (x) {
            ++points;
            varied += z != left;
          }
          if (y) {
            ++points;
            varied += z != previous[x];
          }
          previous[x] = left = z;
        }
      }
    }
    // Resolve each frame independently. A past scene never certifies a
    // freshly cleared buffer, even when the DSV and dimensions are unchanged.
    ::scene_feed::live_policy::DepthContents contents;
    contents.Start(token);
    contents.Add(token, points, varied);
    return contents.Settled(token);
  }
};

// One pool per frontend and DIRECT queue. The game DSV belongs to the
// recording, never the pool. The producer tracker and every consumer keep
// the packet alive through their own retirement, including failed Signals.
class DepthPool {
  using Packet = native_guide_queue::GuideReadPacket;
  struct Shape {
    UINT64 width;
    UINT height;
    DXGI_FORMAT format;
    D3D12_RESOURCE_FLAGS flags;
    D3D12_RESOURCE_STATES state;
    bool operator==(const Shape&) const = default;
  };
  struct Slot {
    Shape shape{};
    std::weak_ptr<Packet> lease;
    Microsoft::WRL::ComPtr<ID3D12Resource> depth, samples;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> reader;
    DepthSamples tiles;
  };

 public:
  // With three rotating DIRECT lists, the fourth Close can precede the
  // Present prune that retires the first list's reset recording.
  static constexpr size_t CAPACITY = 4;

  bool Record(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
              const std::shared_ptr<Packet>& packet, DepthSamples& tiles) {
    const std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) return false;
    if (!queue_) {
      queue_ = packet->present_queue;
      device_ = packet->device;
      frontend_ = packet->frontend_owner;
    } else if (queue_ != packet->present_queue || device_ != packet->device
               || frontend_.lock() != packet->frontend_owner.lock()) {
      return false;
    }

    const Shape shape{desc.Width, desc.Height, desc.Format, desc.Flags, state};
    Slot* available = nullptr;
    for (auto& slot : slots_) {
      if (!slot.lease.expired()) continue;
      if (slot.shape != shape) slot = {};
      if (!available || slot.depth) available = &slot;
    }
    if (!available) return false;
    // Remove the old entry before Reset. A failed Reset or Close leaves an
    // empty slot for the next frame, never a partially recorded reader.
    auto idle = std::exchange(*available, Slot{});
    if (idle.depth) {
      if (FAILED(idle.allocator->Reset()) || FAILED(idle.reader->Reset(idle.allocator.Get(), nullptr))) return false;
      tiles = idle.tiles;
      packet->depth = std::move(idle.depth);
      packet->depth_samples = std::move(idle.samples);
      packet->allocator = std::move(idle.allocator);
      packet->reader = std::move(idle.reader);
#if defined(NR_NEXUS_DEV_CONTROL)
      packet->reused_resources = true;
#endif
    } else {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC target{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = desc.Width, .Height = desc.Height, .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = DepthSnapshotFormat(desc.Format), .SampleDesc = {1, 0}};
      if (!tiles.Prepare(device, target)
          || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &target,
              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&packet->depth)))
          || FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&packet->allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, packet->allocator.Get(), nullptr,
                                             IID_PPV_ARGS(&packet->reader)))) return false;
    }
    // The current DSV can change even when every layout field is identical.
    ::scene_feed::snapshot::Record(packet->reader.Get(), packet->depth_clone.Get(), packet->depth.Get(), state);
    if (!tiles.Record(device, *packet) || FAILED(packet->reader->Close())) return false;
    *available = {shape, packet, packet->depth, packet->depth_samples, packet->allocator, packet->reader, tiles};
    return true;
  }

 private:
  std::mutex mutex_;
  std::weak_ptr<native_guide_queue::GuideFrontend> frontend_;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<IUnknown> device_;
  std::array<Slot, CAPACITY> slots_;
};

struct DepthRead {
  std::shared_ptr<native_guide_queue::GuideReadPacket> packet;
  std::shared_ptr<submission::RecordingStatus> recording;
  DepthSamples tiles;

  explicit operator bool() const noexcept { return packet && recording; }

  bool Current() const noexcept {
    return packet && packet->scene_depth && scene_feed::Enabled() && packet->scene_generation == scene_feed::Generation();
  }

  bool HasSceneContent() const {
    if (!Current() || !recording || !packet->depth_samples || !packet->depth
        || !packet->forwarded_with_receipt.load(std::memory_order_acquire)) return false;
    const auto receipt = submission::NativeRecordingReceipt(*recording, packet.get());
#if defined(NR_NEXUS_DEV_CONTROL)
    if (receipt.state == submission::SubmissionProofState::kInFlight) {
      depth_diagnostics::rejected_pending.fetch_add(1, std::memory_order_relaxed);
    }
#endif
    if (receipt.state != submission::SubmissionProofState::kComplete) return false;
    const D3D12_RANGE range{0, tiles.Size()}, written{0, 0};
    void* data = nullptr;
    if (FAILED(packet->depth_samples->Map(0, &range, &data))) return false;
    const bool varied = tiles.Varied(static_cast<const uint8_t*>(data), packet->capture_serial);
    packet->depth_samples->Unmap(0, &written);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!varied) depth_diagnostics::rejected_content.fetch_add(1, std::memory_order_relaxed);
#endif
    return varied;
  }

  // The current camera/output owner has already matched the frame, geometry
  // and depth convention. This receipt establishes only the ordered GPU copy.
  ID3D12Resource* Resolve(ID3D12CommandQueue* queue, ID3D12Resource* source, uint64_t configuration) const {
    if (!Current() || !recording || !packet->HasCurrentFrontend()
        || packet->configuration != configuration || packet->recording != std::pair{recording->list, recording->generation}
        || !packet->forwarded_with_receipt.load(std::memory_order_acquire)
        || packet->present_queue.Get() != queue || packet->producer_queue.Get() != queue
        || !renodx::utils::directx::SameNativeObject(source, packet->depth_clone.Get())) return nullptr;
    const auto proof = submission::NativeRecordingReceipt(*recording, packet.get());
    using State = submission::SubmissionProofState;
    if (proof.state != State::kInFlight && proof.state != State::kComplete) return nullptr;
    return packet->depth.Get();
  }
};

// Called once after a successful game Close and before publishing commands_closed.
// The owner proves an unmodified final state on this recording. The queue owner
// appends the reader only at the end of its first matching DIRECT batch.
inline DepthRead RegisterDepthRead(ID3D12GraphicsCommandList* producer, ID3D12CommandQueue* queue,
                                   const std::shared_ptr<native_guide_queue::GuideFrontend>& frontend,
                                   ID3D12Resource* source, D3D12_RESOURCE_STATES state,
                                   uint64_t serial, uint64_t configuration, DepthPool& pool,
                                   uint64_t scene_generation = scene_feed::Generation()) {
  using Microsoft::WRL::ComPtr;
  using renodx::utils::directx::NativeFromReShadeProxy;
  using renodx::utils::directx::NativeIdentity;
  using renodx::utils::directx::SameNativeObject;
  if (!scene_feed::Enabled() || scene_generation != scene_feed::Generation()
      || !producer || !queue || !source || !frontend || !frontend->frontend || !frontend->generation || !serial
      || !frontend->current.load(std::memory_order_acquire) || !DepthReadState(state)
      || producer->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
    return {};
  }
  NativeFromReShadeProxy(&source);
  const auto desc = source->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1 || desc.MipLevels != 1
      || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 || desc.Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN
      || DepthSnapshotFormat(desc.Format) == DXGI_FORMAT_UNKNOWN
      || !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
      || (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER))
      || ((desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) && state != D3D12_RESOURCE_STATE_DEPTH_READ)) return {};
  ComPtr<ID3D12Device> device, source_device, producer_device;
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || device->GetNodeCount() != 1
      || FAILED(source->GetDevice(IID_PPV_ARGS(&source_device))) || !SameNativeObject(device.Get(), source_device.Get())
      || FAILED(producer->GetDevice(IID_PPV_ARGS(&producer_device))) || !SameNativeObject(device.Get(), producer_device.Get())) return {};
  auto* native = device.Get();
  NativeFromReShadeProxy(&native);
  submission::SetRecordingOwner(producer, submission::RecordingOwner::kBorrowedGame, true);
  submission::RecordingOwner owner;
  auto recording = submission::ObserveRecording(producer, &owner, true);
  if (!recording || owner != submission::RecordingOwner::kBorrowedGame || recording->commands_closed.load()
      || recording->closed.load() || recording->submitted.load()) return {};

  auto packet = std::make_shared<native_guide_queue::GuideReadPacket>();
  packet->scene_depth = true;
  packet->scene_generation = scene_generation;
  packet->present_queue = queue;
  packet->device = NativeIdentity(native);
  packet->producer = producer;
  packet->recording = {recording->list, recording->generation};
  packet->frontend = frontend->frontend;
  packet->frontend_owner = frontend;
  packet->buffer_generation = frontend->generation;
  packet->capture_serial = serial;
  packet->configuration = configuration;
  packet->depth_clone = source;

  DepthSamples tiles;
  if (!pool.Record(native, desc, state, packet, tiles) || !submission::RegisterGuideRead(*recording, packet)) return {};
  // Registration gives the generation a strong reference before its raw use
  // key enters the tracker. Rejected candidates leave no orphaned use.
  submission::TrackUse(producer, packet.get(), submission::UseKind::kIndependentGuide);
  return {.packet = std::move(packet), .recording = std::move(recording), .tiles = tiles};
}

}  // namespace renodx::addons::dlss5::scene_feed::dx12
