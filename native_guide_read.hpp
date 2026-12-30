/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <utility>

namespace renodx::addons::dlss5::native_guide_queue {

// A second game recording can transition the SR output for postprocessing.
// Compare only non-overlapping native calls, or positions within one batch.
inline std::atomic_uint64_t next_operation{1};
inline uint64_t NextOperation() noexcept {
  return next_operation.fetch_add(1, std::memory_order_relaxed);
}

struct SubmissionOrder {
  ID3D12CommandQueue* queue = nullptr;  // Identity only.
  uint64_t begin = 0, end = 0;
  size_t position = 0;
  bool Precedes(const SubmissionOrder& next) const noexcept {
    return queue && queue == next.queue && begin != 0 && end != 0
        && (end < next.begin || (begin == next.begin && position < next.position));
  }
};

// Owned by one live frontend/buffer generation regardless of FG backend.
// An Execute must not consult the Intel-specific global frontend.
struct GuideFrontend {
  GuideFrontend(uintptr_t value, uint64_t buffer_generation, bool ordinary = false, bool independent = false)
      : frontend(value), generation(buffer_generation), ordinary_nr(ordinary), independent_fg(independent) {
    if (ordinary_nr) ordinary_readers.fetch_add(1, std::memory_order_release);
    if (independent_fg) independent_readers.fetch_add(1, std::memory_order_release);
  }
  ~GuideFrontend() {
    if (ordinary_nr) ordinary_readers.fetch_sub(1, std::memory_order_release);
    if (independent_fg) independent_readers.fetch_sub(1, std::memory_order_release);
  }
  const uintptr_t frontend;
  const uint64_t generation;
  const bool ordinary_nr;
  const bool independent_fg;
  std::atomic_bool current{true};

  // A fast hook filter only. An individual read still requires its own
  // live output, recording, queue handoff and application turn.
  static bool HasIndependentReaders() noexcept {
    return independent_readers.load(std::memory_order_acquire) != 0;
  }
  static bool HasOrdinaryReaders() noexcept {
    return ordinary_readers.load(std::memory_order_acquire) != 0;
  }

 private:
  static inline std::atomic_uint32_t ordinary_readers{0};
  static inline std::atomic_uint32_t independent_readers{0};
};

// The producer recording holds this packet until the post-forward tail proves
// that all its commands, including an already-forwarded reader, can retire.
struct GuideReadPacket {
  std::shared_mutex handoff_mutex;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> present_queue;
  Microsoft::WRL::ComPtr<IUnknown> device;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> reader;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion_clone, depth_clone;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion, depth;
  ID3D12CommandList* producer = nullptr;
  std::pair<uint64_t, uint64_t> recording;
  uintptr_t frontend = 0;
  uintptr_t application_buffer = 0;
  uint64_t buffer_generation = 0;
  uintptr_t sr_output = 0;
  uint64_t sr_output_generation = 0;
  std::optional<uint32_t> recording_viewport;  // Reject conflicting views, never assign a frame.
  uint64_t capture_serial = 0;
  uint64_t configuration = 0;
  // Optional scene-depth reads have stricter ordering than SR-owned clones.
  bool scene_depth = false;
  uint64_t scene_generation = 0;
  Microsoft::WRL::ComPtr<ID3D12Resource> depth_samples;
  // Read the queue only after observing the receipt. Its batch completion
  // covers the reader as well as the producer.
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> producer_queue;
#if defined(NR_NEXUS_DEV_CONTROL)
  int64_t submitted_ns = 0;
  bool reused_resources = false;
#endif
  std::atomic_bool forwarded_with_receipt{false};
  std::weak_ptr<GuideFrontend> frontend_owner;
  // A game may composite the SR result on one DIRECT queue and copy the
  // finished scene on another. Only an observed, successful app Signal/Wait
  // can extend this batch's ordering to that other queue.
  struct SignalPoint {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
    uint64_t begin = 0;
  };
  std::array<SignalPoint, 4> signals;
  uint32_t next_signal = 0;
  std::atomic_bool game_waited{false};
  std::atomic_uint64_t matched_signal_begin{0};
  // Set on the actual consumer queue, under the Present runtime lock.
  bool private_ordered = false;

  bool HasCurrentFrontend() const noexcept {
    const auto owner = frontend_owner.lock();
    return owner != nullptr && owner->current.load(std::memory_order_acquire)
        && frontend == owner->frontend && buffer_generation == owner->generation;
  }
};

// One candidate for an intermediate scene. The recording and the frontend
// own the reader. A second source displaces this observation, never its GPU
// objects. Direct/same-recording copies need no such association.
inline std::atomic<std::weak_ptr<GuideReadPacket>> intermediate;

}  // namespace renodx::addons::dlss5::native_guide_queue
