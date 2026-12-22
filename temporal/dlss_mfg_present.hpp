/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::dlss_mfg::present {

// NV_ASYNC_FRAME_MARKER_PARAMS_V1, nvapi.h. Only the frame and marker
// identify the group; presentFrameID may be zero for every picture.
struct Marker {
  uint32_t version;
  uint64_t frame;
  uint32_t type;
  uint64_t present_id;
  std::array<uint8_t, 56> reserved;
};
static_assert(sizeof(Marker) == 88 && offsetof(Marker, frame) == 8 && offsetof(Marker, type) == 16);
inline constexpr uint32_t VERSION = (1u << 16) | sizeof(Marker);
inline constexpr uint32_t SET_ASYNC_FRAME_MARKER = 0x13C98F73u;
enum : uint32_t { START = 4, END = 5, RENDER_START = 9, RENDER_END = 10, PRESENT_START = 11, PRESENT_END = 12 };

// An application Present can return before the first out-of-band Present.
// Match by full ID and device across queues. Tickets retain only scalars.
// Eviction, contention or an ambiguous ID means no sample, never a wait.
struct Ticket {
  uint64_t frame = 0;
  uint64_t generation = 0;

  static Ticket Register(uint64_t frame, uintptr_t device) noexcept {
    auto& slot = Find(frame);
    std::unique_lock lock(slot.mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
      slot.contested.store(true);
      return {};
    }
    // Remember an unowned START too. Its delayed worker cannot be
    // distinguished from a second window reusing the same ID on this GPU.
    const bool overlap = slot.contested.exchange(false) || (slot.generation && slot.frame == frame);
    slot.frame = frame;
    slot.device = overlap ? 0 : device;
    ++slot.generation;
    slot.started = false;
    slot.count = 0;
    return slot.device ? Ticket{frame, slot.generation} : Ticket{};
  }

  static bool Pending(uint64_t frame) noexcept {
    auto& slot = Find(frame);
    std::unique_lock lock(slot.mutex, std::try_to_lock);
    return lock.owns_lock() && slot.frame == frame && slot.device && !slot.contested.load();
  }

  static Ticket Begin(uint64_t frame, uintptr_t device) noexcept {
    auto& slot = Find(frame);
    std::unique_lock lock(slot.mutex, std::try_to_lock);
    if (!lock.owns_lock() || slot.frame != frame || !device || device != slot.device || slot.contested.load()) return {};
    if (std::exchange(slot.started, true)) {
      slot.device = 0;
      return {};
    }
    return {frame, slot.generation};
  }

  void Complete(uint32_t count) const noexcept {
    auto& slot = Find(frame);
    std::unique_lock lock(slot.mutex, std::try_to_lock);
    if (lock.owns_lock() && Matches(slot)) slot.count = count;
  }

  uint32_t Read() const noexcept {
    if (!generation) return 0;
    auto& slot = Find(frame);
    std::unique_lock lock(slot.mutex, std::try_to_lock);
    return lock.owns_lock() && Matches(slot) ? slot.count : 0u;
  }

 private:
  struct Slot {
    std::mutex mutex;
    std::atomic_bool contested{false};
    uint64_t frame = 0;
    uint64_t generation = 0;
    uintptr_t device = 0;
    bool started = false;
    uint32_t count = 0;
  };
  static Slot& Find(uint64_t frame) noexcept {
    static std::array<Slot, 64> slots;
    return slots[frame % slots.size()];
  }
  bool Matches(const Slot& slot) const noexcept {
    return generation && slot.generation == generation && slot.frame == frame && slot.device && slot.started && !slot.contested.load();
  }
};

// The two application markers must belong to the very same proxy call.
// The worker can already be inside RENDER_START when END arrives.
struct Application {
  Ticket ticket;
  uintptr_t queue = 0;
  bool started = false;
  bool ended = false;

  void Observe(uintptr_t source, const Marker& event, uintptr_t device, bool ok) noexcept {
    if (event.type == START && !started && !ended) {
      started = true;
      queue = source;
      ticket = Ticket::Register(event.frame, ok && source ? device : 0u);
    } else if (event.type == END && started && !ended && ok && source == queue && event.frame == ticket.frame) {
      ended = true;
    } else {
      ticket = {};
      ended = true;
    }
  }

  Ticket Result() const noexcept { return ended ? ticket : Ticket{}; }
};

// One thread records the out-of-band marker sequence. Never infer a
// displayed picture, a model phase or a multiplier from an incomplete pair.
struct Worker {
  Ticket ticket;
  uintptr_t queue = 0;
  uint32_t pairs = 0;
  bool inside = false;

  void Observe(uintptr_t source, const Marker& event, uintptr_t device, bool ok) noexcept {
    if (event.type == RENDER_START) {
      *this = {};
      if (ok && source) {
        queue = source;
        ticket = Ticket::Begin(event.frame, device);
      }
      return;
    }
    if (!ticket.generation) return;
    if (!ok || source != queue || event.frame != ticket.frame) {
      *this = {};
    } else if (event.type == PRESENT_START && !inside && pairs < 6) {
      inside = true;
    } else if (event.type == PRESENT_END && inside) {
      inside = false;
      ++pairs;
    } else {
      if (event.type == RENDER_END && pairs && !inside) ticket.Complete(pairs);
      *this = {};
    }
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dlss_mfg::present
