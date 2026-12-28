/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../third_party/mfg-unlocker/source/native/scene_feed/vulkan_observer_policy.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::temporal_backend::vulkan {

struct ClassicDepthAttachment {
  uint32_t index;
  VkFormat format;
  VkImageLayout final_layout;
  bool separate_stencil;
  VkAttachmentLoadOp load;
  VkSampleCountFlagBits samples;
  bool writable;
};
constexpr bool NativeDepthPassFormat(VkFormat format) noexcept {
  return format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT;
}

template <typename Info>
inline std::vector<ClassicDepthAttachment> ClassicDepthPass(const Info& source) {
  std::vector<ClassicDepthAttachment> stored;
  // No claimed proof for multiview or separate depth/stencil layouts.
  if (source.pNext || !source.pAttachments || !source.attachmentCount || source.attachmentCount > 32 || !source.pSubpasses)
    return {};
  uint32_t depth_index = VK_ATTACHMENT_UNUSED;
  bool single_depth = true;
  for (uint32_t sub = 0; sub < source.subpassCount; ++sub) {
    if constexpr (requires { source.pSubpasses[sub].viewMask; }) {
      if (source.pSubpasses[sub].viewMask || source.pSubpasses[sub].pNext) return {};
    }
    const auto* ref = source.pSubpasses[sub].pDepthStencilAttachment;
    if (!ref || ref->attachment == VK_ATTACHMENT_UNUSED || ref->attachment >= source.attachmentCount) continue;
    const auto& a = source.pAttachments[ref->attachment];
    single_depth &= depth_index == VK_ATTACHMENT_UNUSED || depth_index == ref->attachment;
    depth_index = ref->attachment;
    if (!NativeDepthPassFormat(a.format)) continue;
    const bool packed = a.format == VK_FORMAT_D24_UNORM_S8_UINT;
    if constexpr (requires { ref->aspectMask; }) {
      const VkImageAspectFlags aspects = (packed ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT);
      if (ref->pNext || (ref->aspectMask && ref->aspectMask != aspects)) continue;
    }
    if (a.storeOp != VK_ATTACHMENT_STORE_OP_STORE || (a.flags & VK_ATTACHMENT_DESCRIPTION_MAY_ALIAS_BIT)) {
      if (packed) return {};
      continue;
    }
    bool separate = false;
    if constexpr (requires { a.pNext; }) separate = a.pNext != nullptr;
    const bool writable = ref->layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
        || ref->layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL || ref->layout == VK_IMAGE_LAYOUT_GENERAL
        || ref->layout == VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    const auto previous = std::ranges::find(stored, ref->attachment, &ClassicDepthAttachment::index);
    if (previous == stored.end()) {
      stored.push_back({ref->attachment, a.format, a.finalLayout, separate, a.loadOp, a.samples, writable});
    } else {
      previous->writable |= writable;
    }
  }
  if (!single_depth) {
    // The existing SDK reader knows its D24S8 image. Discovery cannot pick
    // a depth role across a pass with more than one actual attachment.
    std::erase_if(stored, [](const auto& attachment) { return attachment.format != VK_FORMAT_D24_UNORM_S8_UINT; });
    if (stored.size() == 1) {
      stored.front().writable = false;
    }
  }
  return stored;
}

constexpr bool AttachmentDepthLayout(VkFormat format, VkImageLayout layout, VkImageAspectFlags aspects) noexcept {
  const auto depth = VK_IMAGE_ASPECT_DEPTH_BIT;
  const auto joint = depth | VK_IMAGE_ASPECT_STENCIL_BIT;
  if ((format == VK_FORMAT_D24_UNORM_S8_UINT && aspects != joint)
      || ((format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT) && aspects != depth)) return false;
  if (format != VK_FORMAT_D24_UNORM_S8_UINT && format != VK_FORMAT_D16_UNORM && format != VK_FORMAT_D32_SFLOAT) return false;
  switch (layout) {
    case VK_IMAGE_LAYOUT_GENERAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL: return true;
    case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL: return aspects == depth;
    default: return false;
  }
}

struct AttachmentDepthUse {
  uint64_t key = 0;
  VkExtent2D extent{};
  uint32_t draws = 0;
  std::optional<float> clear;
};

// Uses made visible to Advance must belong to successful submissions on the
// application's queue. The consumer separately owns the actual snapshot.
class AttachmentDepthCensus {
 public:
  static constexpr uint32_t kSdkSilence = 120;

  bool Ready() const noexcept { return enabled_ && sdk_silence_ == 0; }
#if defined(NR_NEXUS_DEV_CONTROL)
  VkExtent2D Output() const noexcept { return output_; }
  uint32_t SdkSilenceRemaining() const noexcept { return sdk_silence_; }
  size_t TrackedTargets() const noexcept { return targets_.size(); }
  bool HasSelection() const noexcept { return selected_ != 0; }
#endif

  bool Covers(VkExtent2D extent) const noexcept {
    return Ready() && ::scene_feed::live_policy::SceneSized(extent.width, extent.height, output_.width, output_.height);
  }

  struct Copy {
    bool wanted = false;
    std::optional<bool> reversed;
    uint32_t draws = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint32_t expected = 0, ordinal = 0, segment = 0;
#endif
  };

  static std::optional<bool> ReversedFromClear(float clear) noexcept {
    if (clear != 0.f && clear != 1.f) return std::nullopt;
    ::scene_feed::live_policy::DepthDirection direction;
    direction.Cleared(clear);
    return direction.reversed;
  }

  Copy End(const AttachmentDepthUse& use) {
    if (!use.key || (!use.draws && !use.clear) || !Covers(use.extent)) return {};
    auto* target = FindOrAdd(use.key);
    if (!target) return {};
    if (use.clear) {
      target->copy.Clear();
#if defined(NR_NEXUS_DEV_CONTROL)
      target->ordinal = 0;
      ++target->segment;
      target->cleared = true;
#endif
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (use.draws) ++target->ordinal;
#endif
    const bool due = target->copy.End(use.draws);
    if (!due || use.key != selected_) return {};
    return {.wanted = true, .reversed = use.clear ? ReversedFromClear(*use.clear) : target->reversed,
            .draws = target->copy.Draws(),
#if defined(NR_NEXUS_DEV_CONTROL)
            .expected = target->copy.Expected(), .ordinal = target->ordinal, .segment = target->segment,
#endif
    };
  }

  void Advance(VkExtent2D output, bool sdk_depth_fed, std::span<const AttachmentDepthUse> submitted = {}) {
    if (output_.width != output.width || output_.height != output.height) {
      *this = {};
      output_ = output;
    }
    enabled_ = output.width && output.height;
    if (sdk_depth_fed) {
      sdk_silence_ = kSdkSilence;
      picker_ = {};
      selected_ = 0;
      targets_.clear();
      return;
    }
    if (sdk_silence_) {
      --sdk_silence_;
      return;
    }
    ++present_;
    std::vector<::scene_feed::live_policy::DepthUse> uses;
    uses.reserve(targets_.size());
    for (const auto& use : submitted) {
      if (!use.key || (!use.draws && !use.clear) || !Covers(use.extent)) continue;
      auto* target = FindOrAdd(use.key);
      if (!target) continue;
      target->last_submitted = present_;
      if (use.clear) target->reversed = ReversedFromClear(*use.clear);
      if (!use.draws) continue;
      const auto previous = std::ranges::find(uses, use.key, &::scene_feed::live_policy::DepthUse::key);
      if (previous == uses.end()) {
        uses.push_back({use.key, use.draws, use.extent.width, use.extent.height});
      } else {
        previous->draws += use.draws;
      }
    }
    selected_ = picker_.Update(uses.data(), uses.size());
    for (auto& target : targets_) {
      target.copy.Present();
#if defined(NR_NEXUS_DEV_CONTROL)
      // CopyPlan starts a new run on Present if it received no clear.
      if (!target.cleared) {
        target.ordinal = 0;
        ++target.segment;
      }
      target.cleared = false;
#endif
    }
    std::erase_if(targets_, [&](const Target& target) {
      return target.key != selected_ && target.last_submitted + kSdkSilence < present_;
    });
  }

  void Forget(uint64_t key) {
    std::erase_if(targets_, [&](const Target& target) { return target.key == key; });
    picker_.Forget(key);
    if (selected_ == key) {
      selected_ = 0;
    }
  }

 private:
  struct Target {
    uint64_t key = 0;
    ::scene_feed::vulkan_observer::CopyPlan copy{};
    std::optional<bool> reversed;
    uint64_t last_submitted = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint32_t ordinal = 0, segment = 0;
    bool cleared = false;
#endif
  };

  Target* FindOrAdd(uint64_t key) {
    const auto existing = std::ranges::find(targets_, key, &Target::key);
    if (existing != targets_.end()) return &*existing;
    if (targets_.size() >= 64) return nullptr;
    return &targets_.emplace_back(Target{.key = key, .last_submitted = present_});
  }

  bool enabled_ = false;
  VkExtent2D output_{};
  uint32_t sdk_silence_ = 0;
  uint64_t selected_ = 0, present_ = 0;
  ::scene_feed::live_policy::DepthPicker picker_;
  std::vector<Target> targets_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
