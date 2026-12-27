/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>

namespace renodx::addons::dlss5::sr::provider_activity {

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
