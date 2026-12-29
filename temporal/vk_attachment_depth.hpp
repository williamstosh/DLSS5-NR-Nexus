/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../bridge/scene_feedback.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"
#include "scene_render_policy.hpp"
#include "scene_rule.hpp"
#include "vk_raster_policy.hpp"
#include "vk_velocity_format.hpp"
#include "scene_depth_direction.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>
#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::temporal_backend::vulkan {

namespace vk_rules = scene_feed::database;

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

// MFG Unlocker 1f02ce2 vulkan_observer.cpp, EditRendering. Copyright
// (c) 2026 Michael Robles, MIT. Only the requested, copyable depth changes
// store operation. All original attachment descriptors stay caller-owned.
inline void ForwardRendering(PFN_vkCmdBeginRendering original, VkCommandBuffer command, const VkRenderingInfo* info,
                             bool keep_depth) {
  if (!keep_depth || !info || !info->pDepthAttachment
      || info->pDepthAttachment->storeOp != VK_ATTACHMENT_STORE_OP_DONT_CARE) return original(command, info);
  auto edited = *info;
  auto depth = *info->pDepthAttachment;
  depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  edited.pDepthAttachment = &depth;
  original(command, &edited);
}

inline bool SeparateDepthLayouts(const VkDeviceCreateInfo& info) noexcept {
  for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node; node = node->pNext) {
    if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES) {
      return reinterpret_cast<const VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures*>(node)->separateDepthStencilLayouts;
    }
    if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
      return reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(node)->separateDepthStencilLayouts;
    }
  }
  return false;
}

// VkRenderingAttachmentInfo names the active aspect. Without separate
// layouts a D24S8 barrier must cover both even for a depth-only view.
constexpr VkImageAspectFlags DynamicDepthAspects(VkFormat format, VkImageLayout layout, bool separate) {
  constexpr auto depth = VK_IMAGE_ASPECT_DEPTH_BIT;
  if (format == VK_FORMAT_D24_UNORM_S8_UINT && separate) {
    if (layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL || layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
        || layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL
        || layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL) return depth;
    return AttachmentDepthLayout(format, layout, depth | VK_IMAGE_ASPECT_STENCIL_BIT) ? depth : 0u;
  }
  const VkImageAspectFlags aspects = format == VK_FORMAT_D24_UNORM_S8_UINT ? depth | VK_IMAGE_ASPECT_STENCIL_BIT : depth;
  return AttachmentDepthLayout(format, layout, aspects) ? aspects : 0u;
}

// Classic passes name framebuffer attachments. Dynamic rendering names
// color locations and has a dedicated (unnumbered) depth attachment.
struct AttachmentSite {
  uint32_t index = VK_ATTACHMENT_UNUSED, count = 0;
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
  bool dynamic = false;
  bool operator==(const AttachmentSite&) const = default;

  uint64_t Layout(VkFormat format, VkFormat depth = VK_FORMAT_UNDEFINED) const noexcept {
    if (layout == VK_IMAGE_LAYOUT_UNDEFINED) return 0;
    return scene_feed::database::Layout({dynamic, count, index, static_cast<uint32_t>(layout),
        static_cast<uint32_t>(samples), static_cast<uint32_t>(format), static_cast<uint32_t>(depth)});
  }
};

struct AttachmentDepthUse {
  uint64_t key = 0;
  VkExtent2D extent{};
  uint32_t draws = 0;
  std::optional<float> clear;
  VkFormat format = VK_FORMAT_UNDEFINED;
  ::scene_feed::vulkan_observer::JitterUse jitter;
  bool suspended = false, primary_saved = false;
  AttachmentSite site;
  VkFormat peer_format = VK_FORMAT_UNDEFINED;
  uint32_t peer_index = VK_ATTACHMENT_UNUSED;
};

// The viewport offset is known from submitted draws even when the
// attachment could not be copied. Accumulate in queue order, just as for
// the depth picker. A clear of another target does not erase the phase.
struct SubmittedRaster {
  ::scene_feed::vulkan_observer::JitterUse draws;
  uint64_t image = 0;
  VkExtent2D extent{};

  void Observe(const AttachmentDepthUse& use) noexcept {
    if (use.clear && image == use.key) draws = {};
    if (!use.jitter.moved && !use.jitter.still) return;
    if (draws.moved && use.jitter.moved && (extent.width != use.extent.width || extent.height != use.extent.height))
      draws.steps = true;
    draws.Add(use.jitter.moved, use.jitter.still, use.jitter.step);
    draws.steps |= use.jitter.steps;
    if (use.jitter.moved || !draws.moved) {
      image = use.key;
      extent = use.extent;
    }
  }

  bool Known() const noexcept { return (draws.step || draws.still) && !draws.Mixed(); }
  std::array<float, 2> Uv() const noexcept {
    if (!Known() || !draws.step) return {};
    const auto offset = ::scene_feed::vulkan_observer::JitterOf(draws.step);
    return {offset.x / extent.width, offset.y / extent.height};
  }
};

// Uses made visible to Advance must belong to successful submissions on the
// application's queue. The consumer separately owns the actual snapshot.
class AttachmentDepthCensus {
 public:
  bool Ready() const noexcept { return enabled_ && !sdk_depth_fed_; }
#if defined(NR_NEXUS_DEV_CONTROL)
  VkExtent2D Output() const noexcept { return output_; }
  bool SdkDepthFed() const noexcept { return sdk_depth_fed_; }
  size_t TrackedTargets() const noexcept { return targets_.size(); }
  bool HasSelection() const noexcept { return selected_ != 0; }
#endif

  bool Covers(VkExtent2D extent) const noexcept {
    return Ready() && ::scene_feed::live_policy::SceneSized(extent.width, extent.height, output_.width, output_.height);
  }

  // Keep real image keys for direction, destruction and submitted copies.
  // A rotating group shares only the logical scene and history generation.
  bool Selected(uint64_t key) const noexcept { return key && (key == selected_ || turns_.Has(key)); }
  uint64_t Identity(uint64_t key) const noexcept { return turns_.Has(key) ? turns_.Name() : key; }

  // Vulkan records attachment uses rather than a D3D pass graph. Supply
  // the same candidate keys to the upstream bounded alternative schedule.
  using Candidate = ::scene_feed::graph::Candidate;
  struct Pool {
    std::array<Candidate, ::scene_feed::graph::kFrontier> items;
    size_t count = 0;
    void Add(uint64_t key, uint32_t draws, bool motion) noexcept {
      if (!key || !draws) return;
      for (size_t i = 0; i < count; ++i) {
        if (items[i].key == key) return;
      }
      if (count == items.size()) return;
      // Resource is an opaque nonzero ID. Do not truncate a VkImage on Win32.
      items[count] = {count + 1, key, motion, draws};
      ++count;
    }
  };

  void Review(const bridge::MotionFeedback& result) noexcept {
    auto& feedback = discovery_.feedback;
    if (result.key) feedback.Observe(result.key, false, review_frame_);
    if (result.other_rejected) feedback.Observe(result.other_rejected, false, review_frame_);
    if (result.accepted_motion) feedback.Observe(result.accepted_motion, true, review_frame_);
    if (result.standing_motion) feedback.Stand(result.standing_motion, review_frame_);
    if (result.accepted_depth) {
      feedback.Depth(result.accepted_depth, review_frame_);
      // The comparison names an image, not a particular pass of a reused
      // image. Only an unambiguous lifetime can teach a binding from it.
      const auto known = std::ranges::find(targets_, result.accepted_depth, &Target::key);
      if (known != targets_.end() && known->binding.layout) {
        auto& binding = known->binding;
        const auto fresh = Binding::ALL & ~(binding.rebound | binding.proven);
        if (fresh) binding.Exchange(vk_rules::Evidence::PROVEN, fresh);
      }
    }
  }

  bool RejectedMotion(uint64_t key) const noexcept { return discovery_.feedback.Rejected(key, review_frame_); }
  uint64_t PreferredMotion() const noexcept { return discovery_.feedback.Standing(review_frame_); }
  uint64_t OtherMotion(const Pool& pool, uint64_t main) const noexcept {
    return discovery_.Alternative(pool.items.data(), pool.count, true, main, review_frame_);
  }
  bool OtherDepth(uint64_t key) const noexcept { return key && key == alternate_ && !Selected(key); }

  void PlanRaster(bool delivered, bool game_jitter, bool mixed) noexcept {
    raster_ = jitter_.Next({.delivered = delivered, .game_jitter = game_jitter}, mixed);
    if (!raster_) {
      frame_step_ = {};
      offset_ = 0;
    }
  }

  bool Moving() const noexcept { return raster_ && Ready(); }
  void Back() noexcept { frame_step_.Back(); }

  uint32_t BeginRaster(uint64_t key) noexcept {
    if (!Moving() || !Selected(key)) return 0;
    if (frame_step_.Take()) {
      offset_ = cycle_++ % ::scene_feed::vulkan_observer::kJitterSteps + 1;
      for (auto& target : targets_) target.jitter = {};
    }
    return offset_;
  }

  struct Copy {
    bool wanted = false;
    std::optional<bool> reversed;
    uint32_t draws = 0;
    ::scene_feed::vulkan_observer::JitterUse jitter;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint32_t expected = 0, ordinal = 0, segment = 0;
#endif
  };

  static std::optional<bool> ReversedFromClear(float clear) noexcept {
    return scene_depth::FromClear(clear);
  }

  Copy End(const AttachmentDepthUse& use) {
    if (!use.key || (!use.draws && !use.clear) || !Covers(use.extent)) return {};
    auto* target = FindOrAdd(use.key);
    if (!target) return {};
    if (use.clear) {
      target->copy.Clear();
      target->jitter = {};
#if defined(NR_NEXUS_DEV_CONTROL)
      target->ordinal = 0;
      ++target->segment;
      target->cleared = true;
#endif
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (use.draws) ++target->ordinal;
#endif
    target->jitter.Add(use.jitter.moved, use.jitter.still, use.jitter.step);
    target->jitter.steps |= use.jitter.steps;
    if (use.suspended) {
      target->copy.Add(use.draws);
      return {};
    }
    const bool due = target->copy.End(use.draws);
    if (!due || (!Selected(use.key) && !OtherDepth(use.key))) return {};
    auto direction = target->reversed;
    if (!direction && target->binding.site == use.site && target->binding.format == use.format) {
      direction = target->binding.direction;
    }
    return {.wanted = true, .reversed = (use.clear ? scene_depth::FromClear(*use.clear, direction) : direction),
            .draws = target->copy.Draws(), .jitter = target->jitter,
#if defined(NR_NEXUS_DEV_CONTROL)
            .expected = target->copy.Expected(), .ordinal = target->ordinal, .segment = target->segment,
#endif
    };
  }

  // Acquire can enable recording. Only accepted application submissions
  // advance the picker and the raster history.
  void Prepare(VkExtent2D output) noexcept {
    if (output_.width != output.width || output_.height != output.height) {
      *this = {};
      output_ = output;
    }
    enabled_ = output.width && output.height;
  }

  void Advance(VkExtent2D output, bool sdk_depth_fed, std::span<const AttachmentDepthUse> submitted = {}) {
    Prepare(output);
    ++review_frame_;
    alternate_ = 0;
    sdk_depth_fed_ = sdk_depth_fed;
    if (sdk_depth_fed) {
      picker_ = {};
      turns_ = {};
      jitter_.Reset();
      PlanRaster(false, false, false);
      selected_ = 0;
      targets_.clear();
      return;
    }
    ++present_;
    uint64_t direct = 0;
    unsigned strongest = 0;
    const bool connected = vk_rules::Ready();
    std::vector<::scene_feed::live_policy::DepthUse> uses;
    uses.reserve(targets_.size());
    for (const auto& use : submitted) {
      if (!use.key || (!use.draws && !use.clear) || !Covers(use.extent)) continue;
      auto* target = FindOrAdd(use.key);
      if (!target) continue;
      target->last_submitted = present_;
      target->extent = use.extent;
      if (use.format != VK_FORMAT_UNDEFINED) target->format = use.format;
      if (use.clear) target->reversed = scene_depth::FromClear(*use.clear, target->reversed);
      if (!use.draws) continue;
      const auto previous = std::ranges::find(uses, use.key, &::scene_feed::live_policy::DepthUse::key);
      if (previous == uses.end()) {
        uses.push_back({use.key, use.draws, use.extent.width, use.extent.height});
        // Anchor on the first submitted draw for this image. Subsequent
        // LOAD passes do not change the identity of the scene target.
        if (connected && use.site.layout != VK_IMAGE_LAYOUT_UNDEFINED && use.format != VK_FORMAT_UNDEFINED) {
          const auto relation = [](uint32_t render, uint32_t display) {
            return render == display ? 0u : (render < display ? 1u : 2u);
          };
          const auto grid = relation(use.extent.width, output.width) | (relation(use.extent.height, output.height) << 2);
          auto& binding = target->binding;
          unsigned changed = 0;
          if (binding.site != use.site || binding.format != use.format) {
            const bool reused = binding.layout != 0;
            binding = {.site = use.site, .format = use.format, .layout = use.site.Layout(use.format),
                       .rebound = (reused ? Binding::ALL : 0u)};
            changed = Binding::ALL;
          } else {
            if (binding.peer_format != use.peer_format || binding.peer_index != use.peer_index) changed |= Binding::PEER;
            if (binding.grid != grid) changed |= Binding::AREA;
            binding.rebound |= changed;
          }
          if (changed) {
            binding.peer_format = use.peer_format;
            binding.peer_index = use.peer_index;
            binding.grid = grid;
            binding.Exchange(vk_rules::Evidence::LOOKUP, changed);
          }
          // Grid and pass association disambiguate identical attachments.
          // Neither a size nor an unverified color candidate proves depth.
          if (!(binding.matches & Binding::ATTACHMENT)) continue;
          if (binding.matches > strongest) {
            strongest = binding.matches;
            direct = use.key;
          } else if (binding.matches == strongest) {
            direct = 0;
          }
        }
      } else {
        previous->draws += use.draws;
      }
    }
    const auto verified = discovery_.feedback.Verified(false, review_frame_);
    selected_ = picker_.Update(uses.data(), uses.size(), (verified ? verified : direct));
    if (!direct || selected_ != direct) {
      Pool pool;
      for (const auto& use : uses) {
        if (!Selected(use.key)) pool.Add(use.key, use.draws, false);
      }
      alternate_ = discovery_.Alternative(pool.items.data(), pool.count, false, selected_, review_frame_);
    }
    frame_step_.Present();
    // RenoDX follows alternating depth targets only within the picked
    // scene's dimensions and format. They keep separate copy plans.
    const auto main = std::ranges::find(targets_, selected_, &Target::key);
    if (connected && main != targets_.end() && main->last_submitted == present_ && main->binding.layout) {
      auto& binding = main->binding;
      const auto fresh = Binding::ALL & ~(binding.matches | binding.located | binding.proven);
      if (fresh) binding.Exchange(vk_rules::Evidence::LOCATED, fresh);
      if (main->reversed && main->reversed != binding.observed) {
        const auto key = binding.Key(vk_rules::Field::DEPTH, "vk.depth.clear");
        if (binding.direction && binding.direction != main->reversed) {
          vk_rules::Record(key, binding.Direction(*binding.direction), vk_rules::Evidence::CONTRADICTION);
          binding.direction.reset();
        }
        binding.observed = main->reversed;
        vk_rules::Record(key, binding.Direction(*main->reversed), vk_rules::Evidence::LOCATED);
      }
    }
    std::erase_if(uses, [&](const auto& use) {
      const auto own = std::ranges::find(targets_, use.key, &Target::key);
      return main == targets_.end() || own == targets_.end() || own->extent.width != main->extent.width
          || own->extent.height != main->extent.height || own->format != main->format;
    });
    turns_.Update(uses.data(), uses.size(), selected_);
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
      if (target.key == selected_ || target.last_submitted + kTargetLifetime >= present_) return false;
      turns_.Forget(target.key);
      return true;
    });
  }

  void Forget(uint64_t key) {
    std::erase_if(targets_, [&](const Target& target) { return target.key == key; });
    picker_.Forget(key);
    turns_.Forget(key);
    if (alternate_ == key) alternate_ = 0;
    if (selected_ == key) {
      selected_ = 0;
    }
  }

 private:
  struct Binding {
    static constexpr unsigned ATTACHMENT = 4, PEER = 2, AREA = 1, ALL = ATTACHMENT | PEER | AREA;
    AttachmentSite site;
    VkFormat format = VK_FORMAT_UNDEFINED, peer_format = VK_FORMAT_UNDEFINED;
    uint32_t peer_index = VK_ATTACHMENT_UNUSED, grid = 0;
    uint64_t layout = 0;
    std::optional<bool> direction, observed;
    unsigned matches = 0, located = 0, proven = 0, rebound = 0;

    vk_rules::Key Key(vk_rules::Field field, const char* method) const noexcept {
      return {.api = vk_rules::Api::VULKAN, .field = field, .format = static_cast<uint32_t>(format),
              .layout = layout, .method = method};
    }

    static vk_rules::Recipe Direction(bool reversed) noexcept {
      return {.value = "clear", .words = {reversed}, .count = 1};
    }

    void Exchange(vk_rules::Evidence evidence, unsigned fields) noexcept {
      const bool lookup = evidence == vk_rules::Evidence::LOOKUP;
      if (lookup) {
        matches &= ~fields;
        located &= ~fields;
        proven &= ~fields;
      }
      const auto field = [&](vk_rules::Field kind, const char* method, const vk_rules::Recipe& recipe, unsigned flag) {
        if (!(fields & flag)) return;
        const auto key = Key(kind, method);
        if (lookup) {
          const auto found = vk_rules::Lookup(key);
          if (found.Direct() && found.recipe.count == recipe.count
              && std::memcmp(found.recipe.value, recipe.value, std::strlen(recipe.value) + 1) == 0
              && std::equal(recipe.words.begin(), recipe.words.begin() + recipe.count, found.recipe.words.begin())) {
            matches |= flag;
          }
        } else {
          vk_rules::Record(key, recipe, evidence);
        }
      };
      field(vk_rules::Field::DEPTH, "vk.depth.attachment",
            {.value = "attachment", .words = {site.index, site.count, site.dynamic, static_cast<uint32_t>(site.samples)}, .count = 4}, ATTACHMENT);
      // A color peer is a pass association, never proof of its motion encoding.
      if (peer_format != VK_FORMAT_UNDEFINED) {
        field(vk_rules::Field::PASS, "vk.depth.peer",
              {.value = "color", .words = {peer_index, static_cast<uint32_t>(peer_format)}, .count = 2}, PEER);
      }
      field(vk_rules::Field::DIMENSIONS, "vk.depth.area", {.value = "render-area", .words = {grid}, .count = 1}, AREA);
      if (lookup && (fields & ATTACHMENT)) {
        const auto clear = vk_rules::Lookup(Key(vk_rules::Field::DEPTH, "vk.depth.clear"));
        if (clear.Direct() && clear.recipe.count == 1 && clear.recipe.words[0] <= 1
            && std::memcmp(clear.recipe.value, "clear", 6) == 0) {
          direction = clear.recipe.words[0] != 0;
        }
      } else if (evidence == vk_rules::Evidence::PROVEN) {
        proven |= fields;
      } else if (evidence == vk_rules::Evidence::LOCATED) {
        located |= fields;
      }
    }
  };

  struct Target {
    uint64_t key = 0;
    ::scene_feed::vulkan_observer::CopyPlan copy{};
    ::scene_feed::vulkan_observer::JitterUse jitter;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::optional<bool> reversed;
    uint64_t last_submitted = 0;
    Binding binding;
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
  static constexpr uint32_t kTargetLifetime = 120;
  bool sdk_depth_fed_ = false;
  uint64_t selected_ = 0, present_ = 0, alternate_ = 0, review_frame_ = 0;
  ::scene_feed::graph::Discovery discovery_;
  ::scene_feed::live_policy::DepthPicker picker_;
  ::scene_feed::vulkan_observer::TargetsInTurn turns_;
  ::scene_feed::vulkan_observer::FrameStep frame_step_;
  scene_feed::render::JitterPlanner jitter_;
  bool raster_ = false;
  uint32_t cycle_ = 0, offset_ = 0;
  std::vector<Target> targets_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
