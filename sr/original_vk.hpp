/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <functional>

#include "frame_vk.hpp"
#include "../third_party/mfg-unlocker/source/native/game_inputs/game_inputs_vk.h"

namespace renodx::addons::dlss5::sr::provider_activity {

// Only the branch that calls the original SDK can reserve one of these.
// An empty reservation leaves the existing output-only observer in charge.
using FinishVk = std::function<void(bool)>;
struct OriginalVk {
  bool (*wanted)() noexcept;
  FinishVk (*prepare)(const FrameVk&, const game_inputs::CallVk&) noexcept;
};
inline std::atomic<const OriginalVk*> original_vk{nullptr};

inline const OriginalVk* OriginalReaderVk() noexcept {
  const auto* reader = original_vk.load(std::memory_order_acquire);
  return reader && reader->wanted() ? reader : nullptr;
}

}  // namespace renodx::addons::dlss5::sr::provider_activity
