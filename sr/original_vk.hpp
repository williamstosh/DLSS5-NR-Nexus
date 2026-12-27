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

// The upstream decoders read an FG pair. A game SDK invocation may still
// supply one valid plane. Use the independently mapped provider resources
// for that case, never a partly initialized result from a failed decoder.
inline game_inputs::CallVk IndependentInputsVk(const FrameVk& frame, game_inputs::Runtime runtime) noexcept {
  const auto field = [](const ResourceVk& plane) {
    return game_inputs::ViewVk{reinterpret_cast<uint64_t>(plane.view), reinterpret_cast<uint64_t>(plane.image),
        static_cast<int32_t>(plane.format), static_cast<int32_t>(plane.layout)};
  };
  return {.runtime = runtime, .command = frame.command_buffer, .depth = field(frame.depth), .motion = field(frame.motion),
      .renderWidth = frame.render_width, .renderHeight = frame.render_height,
      .motionWidth = frame.motion_low_res ? frame.render_width : frame.output_width,
      .motionHeight = frame.motion_low_res ? frame.render_height : frame.output_height,
      .outputWidth = frame.output_width, .outputHeight = frame.output_height,
      .jitterX = frame.jitter_x, .jitterY = frame.jitter_y,
      .motionScaleX = frame.mv_scale_x, .motionScaleY = frame.mv_scale_y,
      .displayMotion = !frame.motion_low_res, .reset = frame.reset, .flagsKnown = true,
      .inverted = frame.depth_inverted, .jitteredMotion = frame.motion_jittered};
}

inline const OriginalVk* OriginalReaderVk() noexcept {
  const auto* reader = original_vk.load(std::memory_order_acquire);
  return reader && reader->wanted() ? reader : nullptr;
}

}  // namespace renodx::addons::dlss5::sr::provider_activity
