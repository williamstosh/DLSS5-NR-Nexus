/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#include "frayxel_roi_owner.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::frayxel::roi {

// Exact-width rows are naturally aligned for both supported HDR encodings.
// Emit small, unmodified ROI planes through the existing opt-in ETW provider;
// no output path, file writer or per-frame staging buffer is introduced.
inline constexpr uint32_t WIDTH = 64, HEIGHT = 64;
inline constexpr uint32_t PHASES = 2;
inline constexpr uint64_t ARM_MS = 15000;
inline constexpr uint32_t RowBytes(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_R10G10B10A2_UNORM ? WIDTH * 4
       : format == DXGI_FORMAT_R16G16B16A16_FLOAT ? WIDTH * 8 : 0;
}
static_assert(RowBytes(DXGI_FORMAT_R10G10B10A2_UNORM) == D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
static_assert(RowBytes(DXGI_FORMAT_R16G16B16A16_FLOAT) * HEIGHT == 32768);
static_assert(RowBytes(DXGI_FORMAT_R8G8B8A8_UNORM) == 0);
inline constexpr bool Fits(uint64_t width, uint32_t height, uint32_t x, uint32_t y) noexcept {
  return width >= WIDTH && height >= HEIGHT && x <= width - WIDTH && y <= height - HEIGHT;
}
static_assert(Fits(3840, 2160, 3776, 2096));
static_assert(!Fits(3840, 2160, 3777, 2096));
static_assert(!Fits(63, 64, 0, 0));

struct Request {
  uint64_t id = 0, expires = 0;
  uintptr_t producer = 0;
  uint32_t x = 0, y = 0;
};
inline std::mutex request_mutex;
inline std::optional<Request> pending;
inline std::atomic_bool armed{false}, in_flight{false};

inline bool RegisterOwner(uintptr_t producer) noexcept {
  try {
    std::lock_guard lock(request_mutex);
    return owners.Register(producer);
  } catch (...) {
    return false;
  }
}
inline void UnregisterOwner(uintptr_t producer) noexcept {
  std::lock_guard lock(request_mutex);
  owners.Unregister(producer);
  if (pending && pending->producer == producer) {
    pending.reset();
    armed.store(false, std::memory_order_release);
  }
}

inline bool Arm(uint64_t id, uint32_t x, uint32_t y) noexcept {
  if (!id || !xefg_stage_timing::Enabled()) return false;
  std::unique_lock lock(request_mutex, std::try_to_lock);
  if (!lock.owns_lock() || in_flight.load()) return false;
  const auto producer = owners.Unique();
  if (!producer) return false;
  const auto now = GetTickCount64();
  if (pending && pending->expires > now) return false;
  pending = Request{id, now + ARM_MS, producer, x, y};
  armed.store(true, std::memory_order_release);
  return true;
}

inline std::optional<Request> Take(uintptr_t producer, uint64_t width, uint32_t height) noexcept {
  if (!armed.load(std::memory_order_acquire)) return {};
  std::unique_lock lock(request_mutex, std::try_to_lock);
  if (!lock.owns_lock() || !pending) return {};
  const auto r = *pending;
  if (GetTickCount64() >= r.expires || !xefg_stage_timing::Enabled()) {
    pending.reset();
    armed.store(false, std::memory_order_release);
    return {};
  }
  if (r.producer != producer || owners.Unique() != producer || !Fits(width, height, r.x, r.y)) return {};
  pending.reset();
  in_flight.store(true, std::memory_order_release);
  armed.store(false, std::memory_order_release);
  return r;
}

struct Capture {
  Microsoft::WRL::ComPtr<ID3D12Resource> readback;
  Request request{};
  uintptr_t producer = 0;
  uint64_t epoch = 0, sequence = 0, frame = 0, previous = 0, record_qpc = 0;
  uint32_t width = 0, height = 0, row_bytes = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_CUSTOM;
  bool accepted = false;

  void Clear() noexcept {
    if (!request.id) return;
    readback.Reset();
    request = {};
    accepted = false;
    in_flight.store(false, std::memory_order_release);
  }

  void Detach() noexcept { readback.Detach(); }

  bool Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* base,
              ID3D12Resource* first, ID3D12Resource* second,
              DXGI_FORMAT fmt, DXGI_COLOR_SPACE_TYPE color_space,
              uintptr_t identity, uint64_t e, uint64_t seq, uint64_t curr, uint64_t prev) noexcept {
    const auto pitch = RowBytes(fmt);
    if (!pitch || !base || !first || !second
        || (fmt == DXGI_FORMAT_R10G10B10A2_UNORM && color_space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
        || (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT && color_space != DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)) return false;
    const auto desc = base->GetDesc();
    // Reject typeless/incompatible actual resources instead of guessing a
    // footprint. The capture is optional; it never changes SDK eligibility.
    if (desc.Format != fmt || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
        || desc.Width > UINT32_MAX || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1) return false;
    for (auto* image : {first, second}) {
      const auto d = image->GetDesc();
      if (d.Format != fmt || d.Width != desc.Width || d.Height != desc.Height ||
          d.Dimension != desc.Dimension || d.DepthOrArraySize != 1 || d.MipLevels != 1 || d.SampleDesc.Count != 1) return false;
    }
    const auto r = Take(identity, desc.Width, desc.Height);
    if (!r) return false;
    request = *r;
    const uint64_t plane = uint64_t(pitch) * HEIGHT;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 3 * plane,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) {
      Clear();
      return false;
    }
    producer = identity; epoch = e; sequence = seq; frame = curr; previous = prev;
    width = static_cast<uint32_t>(desc.Width); height = desc.Height;
    format = fmt; space = color_space; row_bytes = pitch; record_qpc = xefg_stage_timing::Qpc();
    const std::array<ID3D12Resource*, 3> images{base, first, second};
    const D3D12_BOX box{request.x, request.y, 0, request.x + WIDTH, request.y + HEIGHT, 1};
    for (uint32_t role = 0; role < images.size(); ++role) {
      const auto state = role ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      D3D12_RESOURCE_BARRIER before{};
      before.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      before.Transition = {images[role], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, state, D3D12_RESOURCE_STATE_COPY_SOURCE};
      list->ResourceBarrier(1, &before);
      D3D12_TEXTURE_COPY_LOCATION src{};
      src.pResource = images[role]; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      D3D12_TEXTURE_COPY_LOCATION dst{};
      dst.pResource = readback.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      dst.PlacedFootprint = {role * plane, {fmt, WIDTH, HEIGHT, 1, pitch}};
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
      std::swap(before.Transition.StateBefore, before.Transition.StateAfter);
      list->ResourceBarrier(1, &before);
    }
    return true;
  }

  // Called only after the exact borrowed reader fence and retirement witness.
  // A full accepted group, not an SDK return code alone, is the admission.
  void Retire(uint64_t fence_value) noexcept {
    if (!request.id) return;
    if (accepted && readback && xefg_stage_timing::Enabled()) {
      const size_t plane = size_t(row_bytes) * HEIGHT;
      const D3D12_RANGE range{0, 3 * plane};
      void* data = nullptr;
      if (SUCCEEDED(readback->Map(0, &range, &data)) && data != nullptr) {
        for (uint32_t role = 0; role < 3; ++role) {
          TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelHdrRoiPlane", TraceLoggingLevel(5),
              TraceLoggingUInt64(request.id, "CaptureId"), TraceLoggingUInt64(producer, "Producer"),
              TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
              TraceLoggingUInt64(frame, "FrameId"), TraceLoggingUInt64(previous, "PreviousId"),
              TraceLoggingUInt64(record_qpc, "RecordQpc"), TraceLoggingUInt64(fence_value, "FenceValue"),
              TraceLoggingUInt32(PHASES, "RequestedPhases"), TraceLoggingUInt32(3, "ValidMask"),
              TraceLoggingUInt32(1, "Accepted"), TraceLoggingUInt32(role, "Ordinal"),
              TraceLoggingUInt32(width, "SourceWidth"), TraceLoggingUInt32(height, "SourceHeight"),
              TraceLoggingUInt32(request.x, "X"), TraceLoggingUInt32(request.y, "Y"),
              TraceLoggingUInt32(WIDTH, "Width"), TraceLoggingUInt32(HEIGHT, "Height"),
              TraceLoggingUInt32(row_bytes, "RowBytes"), TraceLoggingUInt32(static_cast<uint32_t>(format), "Format"),
              TraceLoggingUInt32(static_cast<uint32_t>(space), "ColorSpace"),
              TraceLoggingBinary(static_cast<const uint8_t*>(data) + role * plane, static_cast<ULONG>(plane), "Pixels"));
        }
        constexpr D3D12_RANGE no_writes{0, 0};
        readback->Unmap(0, &no_writes);
      }
    }
    Clear();
  }
};
}  // namespace renodx::addons::dlss5::temporal_backend::frayxel::roi
#endif
