/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 ImDreamt
 * Copyright (c) 2026 Michael Robles
 * Adapted from MFGAdaUnlock-RenoDx 069406c5, scene_feed/vendor/scene_feed/
 * {vulkan_observer_policy.h,vulkan_observer.cpp}. See THIRD_PARTY_NOTICES.md.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "../third_party/mfg-unlocker/source/native/scene_feed/vulkan_observer_policy.h"

namespace scene_feed::vulkan_observer {

// ---- the sub-pixel jitter (vulkan_observer.h SetJitter)
// The offsets of a frame, by a number: 0 is none, 1..kJitterSteps the sequence the DirectX feeds use at the screen's size.
constexpr uint32_t kJitterSteps = 8;
inline live_policy::JitterOffset JitterOf(uint32_t step) noexcept {
  return step ? live_policy::JitterAt(step - 1, kJitterSteps) : live_policy::JitterOffset{};
}

// What of a pipeline says whether its draws are the scene's: they are compared with the depth. The interface and
// full-screen passes are not, even with the scene's depth bound, and stay where the game put them.
enum PipelineBits : uint8_t { eDepthTest = 1,
                              eAnyDepth = 2,
                              eDynamicTest = 4,
                              eDynamicCompare = 8,
                              eDynamicViewport = 16,
                              eDynamicViewportCount = 32 };
constexpr bool AnyDepth(int32_t compare) noexcept { return compare == 0 || compare == 7; }  // VK_COMPARE_OP_NEVER, ALWAYS
constexpr bool ComparesDepth(uint8_t pipeline, bool test, bool any) noexcept {
  return (pipeline & eDynamicTest ? test : (pipeline & eDepthTest) != 0) && !(pipeline & eDynamicCompare ? any : (pipeline & eAnyDepth) != 0);
}
// A viewport over the whole target. Vulkan's height is negative where y runs up, and DXVK moves DirectX 9's by half a pixel.
inline bool CoversTarget(float x, float y, float width, float height, uint32_t targetWidth, uint32_t targetHeight) noexcept {
  if (height < 0.0f) {
    y += height;
    height = -height;
  }
  return std::fabs(x) <= 1.0f && std::fabs(y) <= 1.0f && std::fabs(width - float(targetWidth)) <= 1.0f
         && std::fabs(height - float(targetHeight)) <= 1.0f;
}

// How the scene's draws of one run were rasterised.
struct JitterUse {
  uint32_t moved = 0, still = 0, step = 0;
  bool steps = false;  // more than one offset
  void Add(uint32_t movedDraws, uint32_t stillDraws, uint32_t offset) noexcept {
    still += stillDraws;
    if (!movedDraws) return;
    steps = steps || (moved && step != offset);
    moved += movedDraws;
    step = offset;
  }
  // A few draws that could not be moved do not take the frame's offset away; many do.
  bool Mixed() const noexcept { return steps || (moved && uint64_t(still) * 4 > moved); }
};

// When a new frame begins where the game records, which can be frames ahead of its presents (DXVK): with the first pass
// of the scene after one into the window's image. A game that never draws into that image is told by its presents.
class FrameStep {
 public:
  void Back() noexcept {
    due_ = true;
    without_ = 0;
  }
  void Present() noexcept {
    if (without_ < kWithout)
      ++without_;
    else
      due_ = true;
  }
  bool Take() noexcept {
    const bool due = due_;
    due_ = false;
    return due;
  }
  static constexpr uint32_t kWithout = 8;

 private:
  bool due_ = true;
  uint32_t without_ = 0;
};

// A game that draws its scene into two or more targets in turns, a frame into the one and the next into the other (Tomb
// Raider, 2013). live_policy::DepthTurns foretells the next one; here a frame may be recorded before the one before it is
// presented, so the draws of a present are not exactly a frame's. All of them are copied instead, and each present takes
// the copy with the most draws behind it.
class TargetsInTurn {
 public:
  static constexpr uint32_t kHistory = 16, kMost = 4;
  // Once a present, `uses` of one size and format with their draws, and the picker's choice. True: the targets changed.
  bool Update(const live_policy::DepthUse* uses, size_t count, uint64_t main) noexcept {
    uint64_t best = 0;
    uint32_t draws = 0, second = 0;
    for (size_t i = 0; i < count; ++i)
      if (uses[i].draws > draws) {
        second = draws;
        draws = uses[i].draws;
        best = uses[i].key;
      } else
        second = (std::max)(second, uses[i].draws);
    for (uint32_t i = kHistory - 1; i; --i) history_[i] = history_[i - 1];
    history_[0] = draws >= live_policy::kMinSceneDraws ? Seen{best, uint64_t(second) * 2 < draws} : Seen{};
    uint32_t changes = 0, alone = 0;
    for (uint32_t i = 0; i < kHistory; ++i) {
      alone += history_[i].alone;
      changes += i && history_[i].key && history_[i - 1].key && history_[i].key != history_[i - 1].key;
    }
    // Two targets that are both drawn into in every frame are no turns, whichever is the busier.
    const bool turns = count_ ? changes >= 4 : changes >= kHistory / 2 && alone >= kHistory * 5 / 8;
    const uint32_t before = count_;
    if (!turns) {
      count_ = 0;
      name_ = 0;
      return before != 0;
    }
    for (uint32_t i = 0; i < kHistory; ++i) {
      uint32_t times = 0;
      for (const Seen& seen : history_) times += seen.key == history_[i].key;
      if (history_[i].key && times >= 3 && !Has(history_[i].key) && count_ < kMost) keys_[count_++] = history_[i].key;
    }
    if (count_ < 2) {
      count_ = 0;
      return before != 0;
    }
    if (!name_) name_ = Has(main) ? main : keys_[0];
    return count_ != before;
  }
  bool Has(uint64_t key) const noexcept {
    for (uint32_t i = 0; i < count_; ++i)
      if (keys_[i] == key) return key != 0;
    return false;
  }
  uint32_t Count() const noexcept { return count_; }
  uint64_t Name() const noexcept { return name_; }  // one key for all of them: to the feed they are one depth
  void Forget(uint64_t key) noexcept {
    if (Has(key)) *this = {};
  }

 private:
  struct Seen {
    uint64_t key = 0;
    bool alone = false;
  };
  Seen history_[kHistory]{};
  uint64_t keys_[kMost]{}, name_ = 0;
  uint32_t count_ = 0;
};

}  // namespace scene_feed::vulkan_observer
