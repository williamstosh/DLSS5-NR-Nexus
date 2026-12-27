/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <new>

namespace renodx::addons::dlss5::sr::provider_activity {

// The controller owns no SDK handle. Reinitializing or destroying a provider
// context ends its lifetime even if the application reuses the same address.
struct OriginalContext {
  static std::shared_ptr<OriginalContext> Create() noexcept {
    try {
      return std::make_shared<OriginalContext>();
    } catch (const std::bad_alloc&) {
      return {};
    }
  }
  std::atomic_uint64_t latest{0};
  uint64_t generation = 0;  // runtime_mutex
};

struct OriginalCall {
  std::weak_ptr<OriginalContext> owner;
  uint64_t sequence = 0;
  uint64_t configuration = 0;

  std::shared_ptr<OriginalContext> Current() const noexcept {
    auto value = owner.lock();
    if (!value || value->latest.load(std::memory_order_acquire) != sequence) return {};
    return value;
  }
};

// A successful original SDK call can veto duplicate processing. Only the
// context, commands and output are evidence. Guides may be absent, and the
// command owner still has to establish submission and presentation.
template <typename Frame>
inline std::atomic<void (*)(const Frame&) noexcept> fallback{nullptr};

template <typename Frame>
inline void Observe(const Frame& frame) noexcept {
  if (const auto notify = fallback<Frame>.load()) {
    notify(frame);
  }
}

}  // namespace renodx::addons::dlss5::sr::provider_activity
