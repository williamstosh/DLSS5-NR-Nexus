/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstdint>

#include "../temporal/dlss_mfg_live_rate.hpp"
#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::bridge {

// A cold provider can return a base-only Present before its first expensive
// evaluation. Keep the source visible while the new chain progresses. Never
// wait for a generated frame, retain a copy, or gate the producer's credits.
class OutputReveal {
 public:
  static constexpr uint64_t FRESH_MS = 250;
  static constexpr uint64_t WARMUP_MS = 3000;

  template <typename Chain>
  bool Ready(Chain* chain, uint64_t started, uint64_t finished) noexcept {
    if (ready_) return true;
    using namespace temporal_backend::dlss_mfg;
    LiveRateStatus rate{};
    UINT size = sizeof(rate);
    if (chain->GetPrivateData(LIVE_RATE_DXGI, &size, &rate) != S_OK || size != sizeof(rate) || rate.refused) {
      ready_ = true;
      return true;
    }
    if (!started_) {
      first_ = finished;
      started_ = true;
    }
    // Streamline VFG can submit base frames for several seconds before its
    // first pair. Continue showing the game while these hidden Presents run.
    // Internal model generations can change without replacing this chain.
    if (!rate.delivered && finished - first_ < WARMUP_MS) {
      using temporal_backend::VfgAvailability;
      temporal_backend::VfgStatusDxgi model{};
      size = sizeof(model);
      const bool vfg = chain->GetPrivateData(temporal_backend::NVIDIA_VFG_STATUS_DXGI, &size, &model) == S_OK
          && size == sizeof(model);
      if (vfg && model.availability == VfgAvailability::WARMING) {
        frames_ = 0;
        return false;
      }
      // READY means the model was loaded. Its first group may still be
      // pending. Ordinary Streamline providers keep the same short window.
      if (!vfg || model.availability == VfgAvailability::READY) {
        if (!frames_) observing_ = finished;
        if (++frames_ < 8 && finished - observing_ < FRESH_MS) return false;
      }
    }
    ready_ = true;
    // If Present just stalled in the SDK, expose the next fresh source
    // instead of scanning a stale frame. Do this at most once per chain.
    return finished - started < FRESH_MS;
  }

 private:
  uint64_t first_ = 0;
  uint64_t observing_ = 0;
  unsigned frames_ = 0;
  bool started_ = false;
  bool ready_ = false;
};

// A game can stop issuing Presents during a scene load. Switching back to
// the unprocessed swap chain during that pause flashes the original SDR
// image. Keep only a previously shown, up-to-date image. Do not redraw it.
struct PresentedImage {
  static constexpr uint64_t IDLE_LIMIT_MS = 2000;
  uint64_t time = 0;
  uint64_t sequence = 0;
  uint64_t idle = 0;

  bool Fresh(uint64_t now) const noexcept {
    return time && now - time < OutputReveal::FRESH_MS;
  }

  bool Hold(uint64_t now, uint64_t source_sequence) noexcept {
    if (!time || !sequence || now - time >= IDLE_LIMIT_MS) return false;
    if (sequence == source_sequence) idle = now;
    // Allow the first frame after the pause its usual submission interval.
    // Continuous source progress without a successful Present cannot renew it.
    return idle && now - idle < OutputReveal::FRESH_MS;
  }
};

}  // namespace renodx::addons::dlss5::bridge
