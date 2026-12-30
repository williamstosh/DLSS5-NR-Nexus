/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>

#include "../third_party/mfg-unlocker/source/native/game_inputs/game_inputs_policy.h"
#include "frame_dx12.hpp"
#include "provider_activity.hpp"

namespace renodx::addons::dlss5::sr::provider_activity {

using OriginalContext12 = OriginalContext;
using OriginalCall12 = OriginalCall;

struct OriginalReader12 {
  uint64_t (*requested)() noexcept;
  void (*observe)(const FrameDx12&, const OriginalCall12&) noexcept;
};
inline std::atomic<const OriginalReader12*> original_reader12{nullptr};

// Take the receipt before forwarding, including on a failed or replaced
// call. A later dispatch may not borrow the preceding successful inputs.
inline OriginalCall12 BeginOriginal12(const std::shared_ptr<OriginalContext12>& context) noexcept {
  if (!context) return {};
  const auto* reader = original_reader12.load(std::memory_order_acquire);
  const auto configuration = reader ? reader->requested() : 0;
  if (!configuration) return {};
  return {context, context->latest.fetch_add(1, std::memory_order_acq_rel) + 1, configuration};
}

// The copy restores the caller's declared state. The shader reads a private clone.
inline bool OriginalGuideCopyState12(D3D12_RESOURCE_STATES state) noexcept {
  return game_inputs::ComputeReadable(state) || state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
      || state == D3D12_RESOURCE_STATE_COPY_SOURCE;
}

inline void FilterOriginalMotion12(FrameDx12& frame) noexcept {
  if (!game_inputs::UsableScale(frame.mv_scale_x, frame.mv_scale_y)
      || (frame.motion_jittered && (!std::isfinite(frame.jitter_x) || !std::isfinite(frame.jitter_y)))) {
    frame.motion = {};
  }
}

inline bool ObserveOriginal12(const FrameDx12& frame, const OriginalCall12& call) noexcept {
  const auto* reader = original_reader12.load(std::memory_order_acquire);
  if (!reader || !call.configuration || reader->requested() != call.configuration || !call.Current()) return false;
  reader->observe(frame, call);
  return true;
}

}  // namespace renodx::addons::dlss5::sr::provider_activity
