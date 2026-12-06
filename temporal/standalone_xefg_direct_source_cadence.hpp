/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct {

struct SourceHandoff {
  uint64_t generation = 0;
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  uint32_t sdk_present_id = 0;
  uint64_t sdk_native_frame = 0;
  uint32_t outputs = 0;
  int64_t handoff_ns = 0;
  uint64_t continuity = 0;
};

class SourceHandoffs {
 public:
  SourceHandoff Observe(SourceHandoff current) noexcept {
    if (current.generation == 0 || current.epoch == 0 || current.sequence == 0
        || current.sdk_present_id == 0 || current.outputs < 2 || current.handoff_ns <= 0) {
      Invalidate();
      return {};
    }
    // Establish continuity at every real first handoff, including batches
    // for which the SDK keeps its own pace while the previous gate retires.
    if (previous_.continuity == 0 || previous_.generation != current.generation
        || previous_.epoch != current.epoch || previous_.outputs != current.outputs
        || current.sequence <= previous_.sequence || current.sequence - previous_.sequence != 1
        || current.sdk_present_id <= previous_.sdk_present_id || current.sdk_present_id - previous_.sdk_present_id != 1
        || current.sdk_native_frame <= previous_.sdk_native_frame
        || current.sdk_native_frame - previous_.sdk_native_frame != 1
        || current.handoff_ns <= previous_.handoff_ns) {
      ++continuity_;
    }
    current.continuity = continuity_;
    previous_ = current;
    return current;
  }

  void Invalidate() noexcept { previous_ = {}; }

 private:
  SourceHandoff previous_{};
  uint64_t continuity_ = 0;
};

inline int64_t MeanSourcePeriodNs(const SourceHandoff& earlier, const SourceHandoff& later) noexcept {
  if (earlier.continuity == 0 || earlier.continuity != later.continuity
      || earlier.generation != later.generation || earlier.epoch != later.epoch || earlier.outputs != later.outputs
      || later.sequence <= earlier.sequence || later.sdk_present_id <= earlier.sdk_present_id
      || later.sdk_native_frame <= earlier.sdk_native_frame || later.handoff_ns <= earlier.handoff_ns) return 0;
  const auto sources = later.sequence - earlier.sequence;
  if (later.sdk_present_id - earlier.sdk_present_id != sources
      || later.sdk_native_frame - earlier.sdk_native_frame != sources) return 0;
  return static_cast<int64_t>(static_cast<uint64_t>(later.handoff_ns - earlier.handoff_ns) / sources);
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct
