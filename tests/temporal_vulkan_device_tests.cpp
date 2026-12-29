/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <d3d12sdklayers.h>
#include <windows.h>
#include <vulkan/vulkan.h>
#include <nvsdk_ngx_vk.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "../scene_feed.hpp"
#include "../temporal/vk_device.hpp"
#include "../temporal/vk_present_wait.hpp"
#include "../temporal/vk_window_teardown.hpp"
#include "../temporal/vk_interop.hpp"
#include "../temporal/vk_native_depth_layout.hpp"
#include "../temporal/vk_native_render_pass_depth.hpp"
#include "../temporal/vk_attachment_depth.hpp"
#include "../temporal/vk_raster.hpp"
#include "../temporal/vk_estimator.hpp"

namespace {
using renodx::addons::dlss5::temporal_backend::vulkan::D24S8Transfer;
constexpr VkImageAspectFlags kDepth = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kJoint = kDepth | VK_IMAGE_ASPECT_STENCIL_BIT;
static_assert(D24S8Transfer(kJoint, kJoint, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) == kDepth);
static_assert(D24S8Transfer(kDepth, kJoint, VK_IMAGE_LAYOUT_GENERAL) == kDepth);
static_assert(D24S8Transfer(kJoint, kDepth, VK_IMAGE_LAYOUT_GENERAL) == 0);
static_assert(D24S8Transfer(VK_IMAGE_ASPECT_STENCIL_BIT, kJoint, VK_IMAGE_LAYOUT_GENERAL) == 0);
static_assert(D24S8Transfer(kJoint, kJoint, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL) == 0);
static_assert(D24S8Transfer(kJoint, kJoint, VK_IMAGE_LAYOUT_UNDEFINED) == 0);
using namespace renodx::addons::dlss5::temporal_backend::vulkan;
constexpr VkImageMemoryBarrier2 kMemoryOnly{.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
    .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .subresourceRange = {.aspectMask = kJoint}};
static_assert(NativeLayoutEvidenceIgnored(kMemoryOnly) && NativeLayoutProvenAspects(kMemoryOnly) == 0);
constexpr VkImageMemoryBarrier2 kLayoutChange{.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .subresourceRange = {.aspectMask = kJoint}};
static_assert(!NativeLayoutEvidenceIgnored(kLayoutChange) && NativeLayoutProvenAspects(kLayoutChange) == kJoint);
constexpr VkImageMemoryBarrier kLegacySame{.oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .subresourceRange = {.aspectMask = kJoint}};
static_assert(!NativeLayoutEvidenceIgnored(kLegacySame) && NativeLayoutProvenAspects(kLegacySame) == 0);
constexpr VkImageSubresourceRange kNativeD24Range{kJoint, 0, 1, 0, 1};
constexpr VkImageSubresourceRange kNativeDepthOnly{kDepth, 0, 1, 0, 1};
constexpr VkImageSubresourceRange kNativeWrongMip{kJoint, 1, 1, 0, 1};
constexpr auto kNativeD24 = VK_FORMAT_D24_UNORM_S8_UINT;
constexpr auto kNativeFinal = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
static_assert(NativeDepthAttachmentFinal(kNativeD24, kNativeD24, kNativeFinal, kNativeD24Range, false, true).layout == kNativeFinal);
constexpr auto kDepthOnlyViewEnd = NativeDepthAttachmentFinal(kNativeD24, kNativeD24, kNativeFinal, kNativeDepthOnly, false, true);
static_assert(kDepthOnlyViewEnd.layout == kNativeFinal && kDepthOnlyViewEnd.aspects == kJoint);
static_assert(AttachmentDepthLayout(kNativeD24, kDepthOnlyViewEnd.layout, kDepthOnlyViewEnd.aspects));
static_assert(!NativeDepthAttachmentFinal(kNativeD24, kNativeD24, kNativeFinal, kNativeDepthOnly, true, true));
static_assert(!NativeDepthAttachmentFinal(kNativeD24, kNativeD24, kNativeFinal, kNativeD24Range, true, true));
static_assert(!NativeDepthAttachmentFinal(kNativeD24, kNativeD24, kNativeFinal, kNativeD24Range, false, false));
static_assert(!NativeDepthAttachmentFinal(kNativeD24, kNativeD24, VK_IMAGE_LAYOUT_UNDEFINED, kNativeD24Range, false, true));
static_assert(!NativeDepthAttachmentFinal(kNativeD24, kNativeD24, kNativeFinal, kNativeWrongMip, false, true));
static_assert(!NativeDepthAttachmentFinal(kNativeD24, VK_FORMAT_D32_SFLOAT, kNativeFinal, kNativeD24Range, false, true));
static_assert(AttachmentDepthLayout(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_LAYOUT_GENERAL, kJoint));
static_assert(!AttachmentDepthLayout(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_LAYOUT_GENERAL, kDepth));
static_assert(AttachmentDepthLayout(VK_FORMAT_D16_UNORM, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, kDepth));
static_assert(AttachmentDepthLayout(VK_FORMAT_D32_SFLOAT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, kDepth));
static_assert(!AttachmentDepthLayout(VK_FORMAT_D32_SFLOAT, VK_IMAGE_LAYOUT_UNDEFINED, kDepth));

// Policy cases from RenoDX MFG Unlock 069406c5 vulkan_observer_tests.cpp.
// Copyright (c) 2026 ImDreamt and Michael Robles, MIT.
void CheckDxvkRaster() {
  using namespace ::scene_feed::vulkan_observer;
  const auto check = [](bool ok) {
    if (!ok) throw std::runtime_error("DXVK depth rotation or viewport jitter mismatch");
  };
  {
    using Use = ::scene_feed::live_policy::DepthUse;
    TargetsInTurn turns;
    // One target, and a second drawn into in every frame: no turns.
    for (int i = 0; i < 40; ++i) {
      const Use uses[] = {{1, 500}, {2, uint32_t(i % 2 ? 600 : 400)}};
      turns.Update(uses, 2, 1);
      check(!turns.Count());
    }
    // In turns, with a few draws into the one that rests and part of the next frame counted already.
    for (int i = 0; i < 40; ++i) {
      const Use uses[] = {{uint64_t(1 + i % 2), 1100}, {uint64_t(2 - i % 2), uint32_t(i % 3 ? 11 : 200)}};
      turns.Update(uses, 2, 1);
      if (i > 20) check(turns.Count() == 2 && turns.Has(1) && turns.Has(2) && !turns.Has(3) && !turns.Has(0) && turns.Name() == 1);
    }
    // One of them stays: over, within a few frames.
    for (int i = 0; i < 20; ++i) {
      const Use uses[] = {{2, 1100}};
      turns.Update(uses, 1, 2);
    }
    check(!turns.Count() && !turns.Name());
    // The scene moves once: no turns.
    for (int i = 0; i < 40; ++i) {
      const Use uses[] = {{uint64_t(i < 20 ? 2 : 3), 900}};
      turns.Update(uses, 1, 2);
      check(!turns.Count());
    }
  }
  {
    check(!JitterOf(0).x && !JitterOf(0).y);
    for (uint32_t step = 1; step <= kJitterSteps; ++step) {
      const auto offset = JitterOf(step);
      check((offset.x || offset.y) && std::fabs(offset.x) < 0.5f && std::fabs(offset.y) < 0.5f);
    }
    // The scene's draws: compared with the depth, by the pipeline or by what was set last.
    check(ComparesDepth(eDepthTest, false, true) && !ComparesDepth(0, true, false) && !ComparesDepth(eDepthTest | eAnyDepth, true, false));
    check(ComparesDepth(eDynamicTest, true, false) && !ComparesDepth(eDynamicTest | eDepthTest, false, false));
    check(!ComparesDepth(eDepthTest | eDynamicCompare, true, true) && ComparesDepth(eDepthTest | eDynamicCompare | eAnyDepth, true, false));
    // Y up as Vulkan writes it, DXVK's half a pixel, and what is not the whole target.
    check(CoversTarget(0, 0, 1280, 720, 1280, 720) && CoversTarget(0.5f, 720.5f, 1280, -720, 1280, 720));
    check(!CoversTarget(0, 0, 640, 720, 1280, 720) && !CoversTarget(640, 720, 1280, -720, 1280, 720) && !CoversTarget(0, 720, 1280, 720, 1280, 720));
    JitterUse use;
    use.Add(0, 3, 2);
    check(!use.Mixed() && !use.step);
    use.Add(100, 0, 2);
    check(!use.Mixed() && use.step == 2);
    use.Add(0, 60, 2);
    check(use.Mixed());
    use = {};
    use.Add(100, 0, 2);
    use.Add(1, 0, 3);
    check(use.Mixed());
    // One step a frame, by the pass into the window's image: a second run of the scene's depth keeps the offset.
    FrameStep step;
    check(step.Take() && !step.Take());
    for (int frame = 0; frame < 20; ++frame) {
      step.Back();
      step.Back();
      step.Present();
      check(step.Take() && !step.Take());
    }
    // Presents of frames recorded before do not start one in the middle; without such a pass they do.
    for (int present = 0; present < 3; ++present) step.Present();
    check(!step.Take());
    for (uint32_t present = 0; present <= FrameStep::kWithout; ++present) step.Present();
    check(step.Take() && !step.Take());
    step.Present();
    check(step.Take());
  }

  AttachmentDepthCensus census;
  constexpr VkExtent2D extent{1280, 720};
  census.Advance(extent, false);
  for (uint64_t i = 0; i < 20; ++i) {
    const AttachmentDepthUse active{.key = 1 + i % 2, .extent = extent, .draws = 520, .clear = 0.f, .format = VK_FORMAT_D32_SFLOAT};
    census.Advance(extent, false, std::span{&active, 1});
  }
  check(census.Selected(1) && census.Selected(2) && census.Identity(2) == census.Identity(1));
  check(!census.BeginRaster(2));
  census.PlanRaster(true, true, false);
  check(!census.BeginRaster(2));
  census.PlanRaster(true, false, false);
  const auto phase = census.BeginRaster(2);
  check(phase == 1 && census.BeginRaster(2) == phase);
  raster::Recording recording;
  struct Trace {
    uint32_t sets = 0;
    VkViewport main{}, inset{};
  } trace;
  const auto command = reinterpret_cast<VkCommandBuffer>(&trace);
  const auto set = +[](VkCommandBuffer cmd, uint32_t count, const VkViewport* values) {
    if (count != 2) throw std::runtime_error("viewport count changed");
    auto& result = *reinterpret_cast<Trace*>(cmd);
    ++result.sets;
    result.main = values[0];
    result.inset = values[1];
  };
  constexpr VkViewport values[] = {{.5f, 720.5f, 1280.f, -720.f, 0.f, 1.f}, {20.f, 400.f, 200.f, -200.f, 0.f, 1.f}};
  recording.Viewports(0, 2, values, nullptr, set);
  AttachmentDepthUse draw{.key = 2, .extent = extent, .draws = 480, .clear = 0.f, .format = VK_FORMAT_D32_SFLOAT};
  recording.Drawing(command, extent, phase, 400, draw.jitter);
  recording.Drawing(command, extent, phase, 80, draw.jitter);
  const auto jitter = JitterOf(phase);
  check(trace.sets == 1 && trace.main.x == values[0].x + jitter.x && trace.main.y == values[0].y + jitter.y
        && trace.inset.x == values[1].x && trace.inset.y == values[1].y);
  recording.pipeline = eDynamicTest | eDynamicCompare | eDynamicViewportCount;
  recording.any_depth = true;
  recording.Drawing(command, extent, phase, 40, draw.jitter);
  check(trace.sets == 2 && trace.main.x == values[0].x && trace.main.y == values[0].y);
  SubmittedRaster measured;
  check(!measured.Known());
  measured.Observe(draw);
  check(measured.Known() && measured.Uv() == std::array{jitter.x / extent.width, jitter.y / extent.height});
  measured.Observe({.key = 80, .extent = extent, .clear = 1.f});
  check(measured.Known());
  AttachmentDepthUse still{.key = 2, .extent = extent, .draws = 256};
  recording.pipeline = eDepthTest;  // No dynamic viewport. These scene draws were not shifted.
  recording.Drawing(command, extent, phase, still.draws, still.jitter);
  measured.Observe(still);
  check(measured.draws.Mixed() && !measured.Known());
  still.clear = 0.f;
  measured.Observe(still);
  check(measured.Known() && !measured.draws.Mixed() && measured.Uv() == std::array<float, 2>{});
  const auto copy = census.End(draw);
  check(copy.wanted && copy.jitter.step == phase && !copy.jitter.Mixed() && copy.jitter.moved == 480);
  census.Back();
  check(census.BeginRaster(1) == 2);
  census.PlanRaster(false, false, false);
  check(!census.BeginRaster(1));
  census.Forget(2);
  check(!census.Selected(2));
}

void CheckVulkanAttachmentRules() {
  struct Rule {
    vk_rules::Key key;
    vk_rules::Recipe recipe;
  };
  static std::array<Rule, 4> records;
  static unsigned reads = 0, located = 0, proven = 0, conflicts = 0;
  static vk_rules::State state = vk_rules::State::UNKNOWN;
  vk_rules::exchange.store(+[](uint32_t, const vk_rules::Key* key, vk_rules::Evidence evidence,
                              const vk_rules::Recipe* recipe, vk_rules::Reading* reading) noexcept {
    if (evidence == vk_rules::Evidence::LOOKUP) {
      ++reads;
      for (const auto& record : records) {
        if (record.key.layout == key->layout && record.key.field == key->field && record.key.format == key->format
            && std::strcmp(record.key.method, key->method) == 0) {
          reading->state = state;
          reading->recipe = record.recipe;
        }
      }
    } else if (evidence == vk_rules::Evidence::LOCATED) {
      if (located < records.size()) records[located] = {*key, *recipe};
      ++located;
    } else if (evidence == vk_rules::Evidence::PROVEN) {
      ++proven;
    } else if (evidence == vk_rules::Evidence::CONTRADICTION) {
      ++conflicts;
    }
  });
  constexpr VkExtent2D output{1920, 1080};
  AttachmentDepthUse scene{.key = 31, .extent = {1280, 720}, .draws = 180, .clear = 0.f,
      .format = VK_FORMAT_D32_SFLOAT, .site = {.index = 2, .count = 3, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
      .peer_format = VK_FORMAT_R16G16_SFLOAT, .peer_index = 1};
  AttachmentDepthCensus census;
  census.Advance(output, false, std::span{&scene, 1});
  census.Review({.sequence = 1, .accepted_depth = scene.key});
  census.Review({.sequence = 1, .accepted_depth = scene.key});
  if (reads != 4 || located != 4 || proven != 3 || records[0].key.api != vk_rules::Api::VULKAN
      || records[0].key.format != scene.format || !records[0].key.layout)
    throw std::runtime_error("submitted Vulkan attachment learning lost the binding or credited a comparison twice");

  state = vk_rules::State::CONFIRMED;
  census = {};
  scene.key = 72;
  scene.clear.reset();
  auto other = scene;
  other.key = 73;
  other.draws *= 2;
  other.peer_index = 0;
  other.extent = output;
  const std::array candidates{other, scene};
  for (unsigned frame = 0; frame < 300; ++frame) {
    census.Advance(output, false, candidates);
    if (!census.Selected(scene.key) || census.OtherDepth(other.key))
      throw std::runtime_error("a matching scene attachment should not periodically sample another pass");
  }
  if (reads != 12 || !census.End(scene).reversed.value_or(false))
    throw std::runtime_error("a stable Vulkan binding repeated lookup or lost its known clear direction");
  scene.clear = 1.f;
  if (census.End(scene).reversed != false) throw std::runtime_error("actual Vulkan clear must override a rule immediately");
  census.Advance(output, false, std::span{&scene, 1});
  census.Advance(output, false, std::span{&scene, 1});
  if (conflicts != 1) throw std::runtime_error("depth polarity conflict must retire only the stale field");
  census.Advance(output, true, candidates);
  if (census.Ready() || census.End(scene).wanted || reads != 12)
    throw std::runtime_error("scene bindings must not override an active Vulkan SDK depth");

  other = scene;
  other.key = 73;
  other.draws *= 2;
  census = {};  // Start in the existing discovery warm-up window.
  census.Advance(output, false, std::array{other, scene});
  if (!census.Selected(other.key) || !census.OtherDepth(scene.key))
    throw std::runtime_error("identical attachment layouts still require the original comparison");
  state = vk_rules::State::LEARNING;
  census = {};
  census.Advance(output, false, candidates);
  if (!census.Selected(other.key) || !census.OtherDepth(scene.key))
    throw std::runtime_error("an unconfirmed attachment must preserve discovery");
  vk_rules::exchange.store(nullptr);
}

void CheckAttachmentDepthCensus() {
  AttachmentDepthCensus census;
  constexpr VkExtent2D output{1920, 1080};
  const AttachmentDepthUse depth{.key = 1, .extent = {1280, 720}, .draws = 180, .clear = 0.f};
  const AttachmentDepthUse shadow{.key = 2, .extent = {1024, 1024}, .draws = 800, .clear = 1.f};
  census.Prepare(output);
  if (!census.Ready() || census.End(depth).wanted) {
    throw std::runtime_error("attachment discovery needs a presented recording before copying");
  }
  census.Advance(output, false);
  if (census.End(depth).wanted) {
    throw std::runtime_error("draws recorded but unsubmitted cannot train the picker");
  }
  const std::array submitted{depth, shadow};
  census.Advance(output, false, submitted);
  if (census.End(shadow).wanted || !census.End(depth).reversed.value_or(false)) {
    throw std::runtime_error("the selected scene depth must have the output's shape and preserve reversed depth");
  }
  auto ambiguous_clear = depth;
  ambiguous_clear.clear = .5f;
  if (const auto copy = census.End(ambiguous_clear); !copy.wanted || copy.reversed != true) {
    throw std::runtime_error("an intermediate clear preserves the direction of this submitted image");
  }
  census.Forget(depth.key);
  if (census.End(depth).wanted) {
    throw std::runtime_error("a reused image handle cannot inherit the prior scene attachment");
  }
  census.Advance(output, false, std::span{&ambiguous_clear, 1});
  if (const auto copy = census.End(ambiguous_clear); !copy.wanted || copy.reversed.has_value()) {
    throw std::runtime_error("a new image remains copyable without inheriting the old direction");
  }
  census.Advance(output, true, submitted);
  if (census.Ready() || census.End(depth).wanted) throw std::runtime_error("the SDK supplies depth");
  census.Advance(output, false);
  if (!census.Ready() || census.End(depth).wanted) {
    throw std::runtime_error("the first missing SDK depth reopens discovery without inheriting stale selection");
  }
  census.Advance(output, false, submitted);
  if (!census.End(depth).wanted) throw std::runtime_error("the first new submitted scene can supply depth");
  auto alternative = depth;
  ++alternative.key;
  const std::array candidates{depth, alternative};
  census.Advance(output, false, candidates);
  if (!census.End(depth).wanted || !census.OtherDepth(alternative.key) || !census.End(alternative).wanted)
    throw std::runtime_error("the same acquisition can carry the runner-up depth for comparison");
  census.Review({.accepted_depth = alternative.key});
  census.Advance(output, false, candidates);
  if (!census.Selected(alternative.key) || census.End(depth).wanted)
    throw std::runtime_error("verified alternate depth wins and suspends duplicate copies");
  census.Advance(output, true, submitted);
  if (census.Ready() || census.End(depth).wanted || census.End(alternative).wanted)
    throw std::runtime_error("a returning SDK depth stops redundant copies");
}

void CheckNativeDepthBarrierLifetime() {
  NativeDepthPassState state;
  const auto image = reinterpret_cast<VkImage>(uintptr_t{1});
  const auto original = NativeDepthAttachmentFinal(kNativeD24, kNativeD24, kNativeFinal, kNativeD24Range, false, true);
  for (const bool public_first : {false, true}) {
    state.Reset();
    if (public_first) state.ObservePublicBegin();
    state.Begin(image, original);
    if (!public_first) state.ObservePublicBegin();
    state.ObservePublicBegin();  // NextSubpass is another public begin.
    if (state.ended.image) throw std::runtime_error("Public begin published native depth");
    state.End();
    if (state.ended.image != image) throw std::runtime_error("Public begin erased an open native pass");
    state.ObservePublicBegin();
    state.End();
    if (state.ended.image) throw std::runtime_error("Public-only pass retained old native depth");
  }
  state.Begin(image, original);
  state.Reset();  // Command list re-recorded before matching End.
  state.End();
  if (state.ended.image) throw std::runtime_error("New recording published an old native pass");

  auto begin = [&] {
    state.Reset();
    state.Begin(image, original);
    if (state.ended.image) throw std::runtime_error("Native depth published before End");
    state.End();
    if (state.ended.image != image) throw std::runtime_error("Native End did not publish existing depth");
  };
  auto legacy = kLegacySame;
  legacy.image = image;
  auto sync2 = kMemoryOnly;
  sync2.image = image;
  begin();
  state.ObserveImageBarrier(legacy);
  state.ObserveImageBarrier(sync2);
  if (state.ended.image != image) throw std::runtime_error("No-op erased the native depth proof");
  legacy.dstQueueFamilyIndex = 0;
  state.ObserveImageBarrier(legacy);
  if (state.ended.image) throw std::runtime_error("Ownership transfer retained stale native depth");
  begin();
  sync2.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  state.ObserveImageBarrier(sync2);
  if (state.ended.image) throw std::runtime_error("Transition retained stale native depth");
}
void CheckDirectPresentWait() {
  namespace vk = renodx::addons::dlss5::temporal::vulkan;
  const auto check = [](bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
  };
  vk::PresentWaitLedger ledger;
  check(ledger.Record(14, 7) && !ledger.Complete(14), "accepted Present does not complete a display wait");
  ledger.Observe(6);
  check(!ledger.Complete(14), "older physical presentation cannot complete a newer ID");
  check(ledger.Record(15, 8) && ledger.Record(0, 9), "IDless Present preserves physical sequence");
  ledger.Observe(9);
  check(ledger.Complete(14) && ledger.Complete(15) && ledger.Completed().present == 9,
        "actual later physical presentation completes earlier replaced images");
  check(!ledger.Record(16, 9), "the same physical ID cannot represent another base frame");
  vk::PresentWaitLedger wrapped;
  check(wrapped.Record(1, UINT32_MAX) && wrapped.Record(2, 0), "DXGI count wrap");
  wrapped.Observe(UINT32_MAX - 1);
  check(!wrapped.Complete(1), "count preceding wrap is not a completion");
  wrapped.Observe(0);
  check(wrapped.Complete(2), "later count across wrap completes actual IDs");
  VkSwapchainCreateInfoKHR info{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
      .flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR | VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR
           | VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR};
  check(vk::DirectHdrWindowFlags(info), "direct HDR admits mutable ID2/wait2 with tracked physical waits");
  const VkSurfaceFullScreenExclusiveInfoEXT controlled{.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
      .fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT};
  info.pNext = &controlled;
  check(!vk::DirectHdrWindowFlags(info), "application-controlled fullscreen cannot be represented by direct windowed DXGI");
  info.pNext = nullptr;
  info.flags |= VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR;
  check(!vk::DirectHdrWindowFlags(info), "protected swapchains remain native");
  const uint64_t ids[] = {55, 66};
  VkPresentId2KHR tag{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, .swapchainCount = 1, .pPresentIds = ids};
  VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = &tag, .swapchainCount = 1};
  check(vk::DirectPresentId(present) == 55, "read exact matched presentation ID");
  present.swapchainCount = 2;
  check(vk::DirectPresentId(present) == 0, "unpartitioned swapchain group cannot borrow another ID");
  VkSurfaceCapabilitiesPresentId2KHR id_caps{.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR,
      .presentId2Supported = VK_TRUE};
  VkSurfaceCapabilitiesPresentWait2KHR wait_caps{.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR,
      .pNext = &id_caps, .presentWait2Supported = VK_TRUE};
  VkSurfaceCapabilities2KHR caps{.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, .pNext = &wait_caps};
  VkPhysicalDeviceSurfaceInfo2KHR query{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR};
  check(vk::NegotiateMfgPresentCapabilities(false, query, &caps) == 0 && id_caps.presentId2Supported
        && wait_caps.presentWait2Supported, "native and direct HDR capability queries must stay unchanged");
  query.pNext = &controlled;
  check(vk::NegotiateMfgPresentCapabilities(true, query, &caps) == 0 && id_caps.presentId2Supported
        && wait_caps.presentWait2Supported, "application-controlled fullscreen retains its native capability");
  query.pNext = nullptr;
  check(vk::NegotiateMfgPresentCapabilities(true, query, &caps) == 3 && !id_caps.presentId2Supported
        && !wait_caps.presentWait2Supported && caps.pNext == &wait_caps && wait_caps.pNext == &id_caps,
        "unmapped MFG surface negotiates both optional capabilities before app creation, without touching pNext identity");
  check(vk::NegotiateMfgPresentCapabilities(true, query, &caps) == 0, "already unsupported capabilities remain false");
  caps.pNext = &id_caps;
  id_caps.presentId2Supported = VK_TRUE;
  check(vk::NegotiateMfgPresentCapabilities(true, query, &caps) == 1 && !id_caps.presentId2Supported,
        "ID-only query is handled independently of the optional WAIT2 structure");
  std::cout << "PASS CPU direct Vulkan ID2 physical presentation ledger, admission and MFG surface negotiation\n";
}
void CheckMfgWindowTeardown() {
  namespace vk = renodx::addons::dlss5::temporal::vulkan;
  static BOOL native_result = FALSE;
  static uint32_t native_calls = 0;
  static HWND native_window = nullptr;
  const auto destroy = +[](HWND window) -> BOOL {
    ++native_calls;
    native_window = window;
    SetLastError(ERROR_ACCESS_DENIED);
    return native_result;
  };
  const auto check = [](bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
  };
  const HWND hwnd = reinterpret_cast<HWND>(uintptr_t{0x123});
  uint32_t snapshots = 0, retirements = 0;
  const auto snapshot = [&] {
    ++snapshots;
    return std::vector<int>{7};
  };
  const auto retire = [&](const auto& owners) {
    check(native_calls > 0 && owners == std::vector<int>{7}, "retire only native-approved snapshotted owners");
    ++retirements;
    SetLastError(ERROR_INVALID_HANDLE);
  };
  check(!vk::DestroyOwnedWindow(destroy, hwnd, true, snapshot, retire) && snapshots == 1 && retirements == 0
        && native_calls == 1 && GetLastError() == ERROR_ACCESS_DENIED, "failed DestroyWindow keeps its presenter");
  native_result = TRUE;
  check(vk::DestroyOwnedWindow(destroy, hwnd, false, snapshot, retire) && snapshots == 1 && retirements == 0
        && native_calls == 2 && native_window == hwnd, "unowned/foreign-thread HWND must forward unchanged");
  check(vk::DestroyOwnedWindow(destroy, hwnd, true, snapshot, retire) && snapshots == 2 && retirements == 1
        && native_calls == 3 && GetLastError() == ERROR_ACCESS_DENIED, "successful exact HWND destruction retires only its physical owner");
  check(vk::DestroyOwnedWindow(destroy, hwnd, true, [] { return std::vector<int>{}; }, retire)
        && native_calls == 4 && retirements == 1, "no live owner does not invoke retirement");
  std::cout << "PASS CPU Vulkan MFG native HWND destruction transaction\n";
}
constexpr D3D12_SUBRESOURCE_FOOTPRINT kD24Plane{DXGI_FORMAT_R32_TYPELESS, 7, 2, 1, 512};
constexpr NativeGuidePlane kD24Input{.format = DXGI_FORMAT_R24G8_TYPELESS, .extent = {7, 2}, .row_bytes = 512};
static_assert(NativeGuideTransferMatches(kD24Plane, DXGI_FORMAT_R24G8_TYPELESS, kD24Input));
static_assert(!NativeGuideTransferMatches(kD24Plane, DXGI_FORMAT_R32_TYPELESS, kD24Input));
constexpr NativeGuidePlane kWrongPitch{.format = DXGI_FORMAT_R24G8_TYPELESS, .extent = {7, 2}, .row_bytes = 256};
static_assert(!NativeGuideTransferMatches(kD24Plane, DXGI_FORMAT_R24G8_TYPELESS, kWrongPitch));
}  // namespace

namespace temporal = renodx::addons::dlss5::temporal::vulkan;

int wmain(int argument_count, wchar_t** arguments) {
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };
  try {
    CheckNativeDepthBarrierLifetime();
    CheckAttachmentDepthCensus();
    CheckVulkanAttachmentRules();
    CheckDxvkRaster();
    CheckDirectPresentWait();
    CheckMfgWindowTeardown();
    namespace scene = renodx::addons::dlss5::scene_feed;
    namespace guides = renodx::addons::dlss5::temporal_guides;
    guides::Frame source{.output = {.swapchain = 1, .device = 2, .generation = 3},
        .source = {.kind = guides::frame_policy::SourceKind::APPLICATION, .source = 1, .generation = 3, .sequence = 4},
        .region = {.width = 1280, .height = 720}};
    const NativeGuides pair{
        .motion = {.buffer = reinterpret_cast<VkBuffer>(uintptr_t{1})},
        .depth = {.buffer = reinterpret_cast<VkBuffer>(uintptr_t{2})},
        .motion_to_uv_x = -1.f / 1280.f, .motion_to_uv_y = 1.f / 720.f,
        .jitter_u = .25f / 1280.f, .jitter_known = true, .motion_jittered = true};
    const scene::Demand readers{.nr = true, .fg = true, .allow_estimation = true};
    auto selected = pair;
    const auto intermediate = selected.Select(source, readers, false);
    require(!intermediate.reliable_pair && selected.HasMotion() && selected.depth.buffer == pair.depth.buffer,
            "an associated intermediate does not prove direct delivery");
    selected = pair;
    selected.jitter_known = false;
    require(selected.Select(source, readers, true).estimate_motion && !selected.motion.buffer
            && selected.depth.buffer == pair.depth.buffer, "unresolved jitter excludes only motion");
    selected = pair;
    selected.motion_to_uv_y = 0.f;
    require(!selected.HasMotion(), "motion without a valid scale cannot be imported");
    selected = pair;
    const scene::Demand present{.sr = true, .allow_estimation = true, .sr_at_present = true};
    const auto dlaa = selected.Select(source, present, true);
    require(dlaa.native_motion && dlaa.native_depth && !dlaa.estimate_motion
            && selected.motion.buffer == pair.motion.buffer && selected.depth.buffer == pair.depth.buffer,
            "Present SR alone imports both game fields without a second motion estimate");
    selected = pair;
    selected.motion = {};
    const auto depth_only = selected.Select(source, present, true);
    require(!depth_only.native_motion && depth_only.native_depth && depth_only.estimate_motion
            && selected.depth.buffer == pair.depth.buffer, "Present SR estimates only missing motion");
    selected = pair;
    selected.depth = {};
    const auto motion_only = selected.Select(source, present, true);
    require(motion_only.native_motion && !motion_only.native_depth && !motion_only.estimate_motion
            && selected.motion.buffer == pair.motion.buffer, "a depth fallback keeps native SR motion");
    selected = pair;
    const auto native_only = selected.Select(source, {.sr = true, .sr_at_present = true}, true);
    require(native_only.native_motion && native_only.native_depth && !native_only.estimate_motion,
            "disabling estimation must not disable a complete game pair");
    selected = pair;
    const auto forced = selected.Select(source, {.nr = true, .fg = true,
        .allow_estimation = true, .prefer_estimated_motion = true}, true);
    require(forced.nr_usable && !forced.native_motion && forced.estimate_motion && forced.forced_flow
            && !selected.motion.buffer && selected.depth.buffer == pair.depth.buffer,
            "the motion override applies to NR and FG without discarding game depth");
    selected = pair;
    const auto shared = selected.Select(source, {.nr = true, .sr = true, .fg = true,
        .allow_estimation = true, .sr_at_present = true}, true);
    require(shared.nr_usable && shared.native_motion && !shared.estimate_motion && !shared.forced_flow
            && selected.HasMotion() && selected.depth.buffer == pair.depth.buffer,
            "NR, SR and FG share the primary native pair");
    selected = pair;
    const auto disabled = selected.Select(source, {.fg = true, .prefer_estimated_motion = true}, true);
    require(!disabled.nr_usable && !disabled.estimate_motion && selected.HasMotion()
            && selected.depth.buffer == pair.depth.buffer,
            "FG still receives the game fields with NR and estimation disabled");
    for (const auto content : {guides::Content::MEDIA, guides::Content::REPEATED, guides::Content::GENERATED}) {
      source.content = content;
      selected = pair;
      const auto plan = selected.Select(source, readers, true);
      require(!selected.motion.buffer && !selected.depth.buffer && !selected.jitter_known && selected.jitter_u == 0.f
              && !plan.reliable_pair && plan.estimate_motion == (content == guides::Content::MEDIA)
              && plan.nr_usable == (content == guides::Content::MEDIA),
              "media, repeated and generated frames cannot borrow game fields or jitter");
    }
    std::cout << "PASS CPU Vulkan scene guide selection, jitter, media isolation and shared reader precedence\n";
    if (argument_count == 2 && std::wstring_view(arguments[1]) == L"--cpu") return 0;
    HMODULE loader = LoadLibraryW(L"vulkan-1.dll");
    require(loader != nullptr, "Vulkan loader unavailable");
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    require(gipa != nullptr, "Vulkan GIPA unavailable");
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    const VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "temporal-vulkan-device-test", .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo instance_info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application};
    VkInstance instance = VK_NULL_HANDLE;
    require(create_instance(&instance_info, nullptr, &instance) == VK_SUCCESS, "Native Vulkan instance failed");
    const auto enumerate_physical = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto physical_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto enumerate_extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gipa(instance, "vkEnumerateDeviceExtensionProperties"));
    const auto queue_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    const auto create_device = reinterpret_cast<PFN_vkCreateDevice>(gipa(instance, "vkCreateDevice"));
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
    uint32_t count = 0;
    require(enumerate_physical(instance, &count, nullptr) == VK_SUCCESS && count != 0, "No native Vulkan physical device");
    std::vector<VkPhysicalDevice> physicals(count);
    require(enumerate_physical(instance, &count, physicals.data()) == VK_SUCCESS, "Physical-device enumeration failed");
    VkPhysicalDevice physical = physicals.front();
    for (const auto candidate : physicals) {
      VkPhysicalDeviceProperties properties{};
      physical_properties(candidate, &properties);
      if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { physical = candidate; break; }
    }
    VkPhysicalDeviceProperties properties{};
    physical_properties(physical, &properties);
    std::cout << "GPU=" << properties.deviceName << " api=" << VK_VERSION_MAJOR(properties.apiVersion)
              << '.' << VK_VERSION_MINOR(properties.apiVersion) << " driver=" << properties.driverVersion << '\n';
    require(enumerate_extensions(physical, nullptr, &count, nullptr) == VK_SUCCESS, "Extension count failed");
    std::vector<VkExtensionProperties> available(count);
    require(enumerate_extensions(physical, nullptr, &count, available.data()) == VK_SUCCESS, "Extension enumeration failed");
    queue_properties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    queue_properties(physical, &count, families.data());
    uint32_t graphics = UINT32_MAX;
    for (uint32_t index = 0; index < families.size(); ++index) {
      std::cout << "queue_family=" << index << " flags=" << families[index].queueFlags << " count=" << families[index].queueCount << '\n';
      if (graphics == UINT32_MAX && (families[index].queueFlags & 3u) == 3u) graphics = index;
    }
    require(graphics != UINT32_MAX, "No native graphics/compute queue family");
    const float priority = 1.f;
    const VkDeviceQueueCreateInfo queue_info{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = graphics, .queueCount = 1, .pQueuePriorities = &priority};
    const char* initial_extensions[]{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const VkDeviceCreateInfo original{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = initial_extensions};
    temporal::DeviceCreation prepared(original);
    std::vector<std::string> required{"VK_KHR_external_memory_win32", "VK_KHR_external_semaphore_win32"};
    HMODULE runtime = nullptr;
    if (argument_count > 1) {
      runtime = LoadLibraryExW(arguments[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
      require(runtime != nullptr, "Specified real NR runtime unavailable");
      const auto query = reinterpret_cast<decltype(&NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements)>(
          GetProcAddress(runtime, "NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements"));
      require(query != nullptr, "Real feature-18 requirement export missing");
      NVSDK_NGX_FeatureDiscoveryInfo discovery{};
      discovery.SDKVersion = NVSDK_NGX_Version_API;
      discovery.FeatureID = static_cast<NVSDK_NGX_Feature>(18);
      discovery.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Application_Id;
      discovery.Identifier.v.ApplicationId = 0x0;
      discovery.ApplicationDataPath = L".";
      VkExtensionProperties* requested = nullptr;
      uint32_t requested_count = 0;
      const auto result = query(instance, physical, &discovery, &requested_count, &requested);
      std::cout << "feature18_pre_device_query=" << std::hex << static_cast<uint32_t>(result) << std::dec << '\n';
      require(NVSDK_NGX_SUCCEED(result), "Real feature-18 pre-device query failed");
      require(requested_count == 0 || requested != nullptr, "Invalid NR requirements output");
      for (uint32_t index = 0; index < requested_count; ++index) {
        required.emplace_back(requested[index].extensionName);
        std::cout << "feature18_extension=" << required.back() << '\n';
      }
    }
    prepared.AddExtensions(required, available);
    require(prepared.unavailable.empty(), "Real feature-18 device extension unsupported");
    require(std::ranges::find(prepared.extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME) != prepared.extensions.end(), "Original game extension lost");
    prepared.ReservePresentationQueues(families);
    require(prepared.game_family != UINT32_MAX && prepared.present_index != UINT32_MAX, "No reserved SDK queue on native device");
    require(queue_info.queueCount == 1 && queue_info.pQueuePriorities[0] == 1.f, "Input queue descriptor was modified");
    VkDevice device = VK_NULL_HANDLE;
    require(create_device(physical, &prepared.info, nullptr, &device) == VK_SUCCESS, "Native augmented device creation failed");
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(device, "vkGetDeviceQueue"));
    VkQueue game_queue = VK_NULL_HANDLE, present_queue = VK_NULL_HANDLE, acquire_queue = VK_NULL_HANDLE;
    get_queue(device, graphics, 0, &game_queue);
    get_queue(device, prepared.game_family, prepared.present_index, &present_queue);
    get_queue(device, prepared.game_family, prepared.acquire_index, &acquire_queue);
    require(game_queue != VK_NULL_HANDLE && present_queue != VK_NULL_HANDLE && acquire_queue != VK_NULL_HANDLE
        && game_queue != present_queue && game_queue != acquire_queue && present_queue != acquire_queue,
        "SDK queues are not independent of the application queue");
    for (const char* name : {"vkCreateSwapchainKHR", "vkGetSwapchainImagesKHR", "vkAcquireNextImageKHR", "vkQueuePresentKHR", "vkDestroySwapchainKHR"}) {
      require(gdpa(device, name) != nullptr, "Native WSI command missing");
    }
    {
      Microsoft::WRL::ComPtr<ID3D12Debug> debug;
      if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
      namespace interop = renodx::addons::dlss5::temporal_backend::vulkan;
      const interop::Device descriptor{.instance = instance, .physical = physical, .device = device,
          .instance_proc = gipa, .device_proc = gdpa, .queue_family = graphics};
      interop::InteropDevice shared_device(descriptor);
      interop::SharedBuffer shared(&shared_device, 1024);
      interop::SharedFence shared_fence(&shared_device);
      const auto native = [&]<typename T>(const char* name) { return reinterpret_cast<T>(gdpa(device, name)); };
      const auto create_pool = native.template operator()<PFN_vkCreateCommandPool>("vkCreateCommandPool");
      const auto allocate_commands = native.template operator()<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers");
      const auto begin = native.template operator()<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer");
      const auto end = native.template operator()<PFN_vkEndCommandBuffer>("vkEndCommandBuffer");
      const auto barrier = native.template operator()<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
      const auto fill = native.template operator()<PFN_vkCmdFillBuffer>("vkCmdFillBuffer");
      const auto submit = native.template operator()<PFN_vkQueueSubmit>("vkQueueSubmit");
      const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = graphics};
      VkCommandPool pool = VK_NULL_HANDLE;
      require(create_pool(device, &pool_info, nullptr, &pool) == VK_SUCCESS, "Interop Vulkan command pool failed");
      const VkCommandBufferAllocateInfo commands_info{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
          .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
      VkCommandBuffer commands = VK_NULL_HANDLE;
      require(allocate_commands(device, &commands_info, &commands) == VK_SUCCESS, "Interop Vulkan commands failed");
      const VkCommandBufferBeginInfo begin_info{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
      require(begin(commands, &begin_info) == VK_SUCCESS, "Interop first begin failed");
      VkBufferMemoryBarrier ownership{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
          .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL, .dstQueueFamilyIndex = graphics,
          .buffer = shared.buffer, .offset = 0, .size = shared.bytes};
      barrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
          0, nullptr, 1, &ownership, 0, nullptr);
      fill(commands, shared.buffer, 0, shared.bytes, 0x12345678u);
      ownership.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; ownership.dstAccessMask = 0;
      ownership.srcQueueFamilyIndex = graphics; ownership.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
          0, nullptr, 1, &ownership, 0, nullptr);
      require(end(commands) == VK_SUCCESS, "Interop first end failed");
      uint64_t external_value = 1;
      const VkD3D12FenceSubmitInfoKHR signal_values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
          .signalSemaphoreValuesCount = 1, .pSignalSemaphoreValues = &external_value};
      const VkSubmitInfo vk_submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &signal_values,
          .commandBufferCount = 1, .pCommandBuffers = &commands,
          .signalSemaphoreCount = 1, .pSignalSemaphores = &shared_fence.semaphore};
      require(submit(game_queue, 1, &vk_submit, VK_NULL_HANDLE) == VK_SUCCESS, "Vulkan external-fence source submit failed");
      Microsoft::WRL::ComPtr<ID3D12CommandQueue> dx_queue;
      Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
      Microsoft::WRL::ComPtr<ID3D12Fence> completed;
      const D3D12_COMMAND_QUEUE_DESC queue_description{};
      require(SUCCEEDED(shared_device.dx12->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&dx_queue)))
          && SUCCEEDED(shared_device.dx12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
          && SUCCEEDED(shared_device.dx12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))
          && SUCCEEDED(shared_device.dx12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&completed))), "Interop D3D12 submission objects failed");
      const D3D12_HEAP_PROPERTIES read_heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC buffer_description{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
          .Width = shared.bytes, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
          .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      Microsoft::WRL::ComPtr<ID3D12Resource> readback;
      require(SUCCEEDED(shared_device.dx12->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE,
          &buffer_description, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))), "Interop D3D12 readback failed");
      shared.Transition(list.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
      list->CopyBufferRegion(readback.Get(), 0, shared.dx12.Get(), 0, shared.bytes);
      shared.Transition(list.Get(), D3D12_RESOURCE_STATE_COMMON);
      require(SUCCEEDED(list->Close()) && SUCCEEDED(dx_queue->Wait(shared_fence.dx12.Get(), 1)), "D3D12 wait for real Vulkan source failed");
      ID3D12CommandList* dx_commands[]{list.Get()};
      dx_queue->ExecuteCommandLists(1, dx_commands);
      require(SUCCEEDED(dx_queue->Signal(completed.Get(), 1)), "Interop D3D12 readback signal failed");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      require(event != nullptr && SUCCEEDED(completed->SetEventOnCompletion(1, event))
          && WaitForSingleObject(event, 10000) == WAIT_OBJECT_0, "Interop D3D12 source completion failed");
      uint32_t* mapped = nullptr;
      const D3D12_RANGE read_range{0, 1024};
      require(SUCCEEDED(readback->Map(0, &read_range, reinterpret_cast<void**>(&mapped))), "Interop source map failed");
      for (uint32_t index = 0; index < 256; ++index) require(mapped[index] == 0x12345678u, "Vulkan->D3D12 shared GPU bytes mismatch");
      readback->Unmap(0, nullptr);
      std::cout << "Vulkan_to_D3D12_shared_bytes=1024 matches=256 gpu_fence_value=1\n";
      const D3D12_HEAP_PROPERTIES upload_heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
      Microsoft::WRL::ComPtr<ID3D12Resource> upload;
      require(SUCCEEDED(shared_device.dx12->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE,
          &buffer_description, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload))), "Interop reverse upload failed");
      const D3D12_RANGE no_read{0, 0};
      require(SUCCEEDED(upload->Map(0, &no_read, reinterpret_cast<void**>(&mapped))), "Interop reverse upload map failed");
      for (uint32_t index = 0; index < 256; ++index) mapped[index] = 0xBAADF00Du;
      upload->Unmap(0, nullptr);
      require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Interop reverse D3D12 reset failed");
      shared.Transition(list.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
      list->CopyBufferRegion(shared.dx12.Get(), 0, upload.Get(), 0, shared.bytes);
      shared.Transition(list.Get(), D3D12_RESOURCE_STATE_COMMON);
      require(SUCCEEDED(list->Close()), "Interop reverse list close failed");
      dx_queue->ExecuteCommandLists(1, dx_commands);
      require(SUCCEEDED(dx_queue->Signal(shared_fence.dx12.Get(), 2)), "D3D12 external output signal failed");
      const auto create_buffer = native.template operator()<PFN_vkCreateBuffer>("vkCreateBuffer");
      const auto memory_requirements = native.template operator()<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements");
      const auto allocate_memory = native.template operator()<PFN_vkAllocateMemory>("vkAllocateMemory");
      const auto bind_memory = native.template operator()<PFN_vkBindBufferMemory>("vkBindBufferMemory");
      const VkBufferCreateInfo host_buffer_info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
          .size = 1024, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
      VkBuffer host_buffer = VK_NULL_HANDLE;
      VkDeviceMemory host_memory = VK_NULL_HANDLE;
      require(create_buffer(device, &host_buffer_info, nullptr, &host_buffer) == VK_SUCCESS, "Interop Vulkan readback buffer failed");
      VkMemoryRequirements memory_info{};
      memory_requirements(device, host_buffer, &memory_info);
      uint32_t host_type = UINT32_MAX;
      for (uint32_t index = 0; index < shared_device.memory_properties.memoryTypeCount; ++index) {
        if ((memory_info.memoryTypeBits & (1u << index)) != 0
            && (shared_device.memory_properties.memoryTypes[index].propertyFlags
                & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                    == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { host_type = index; break; }
      }
      require(host_type != UINT32_MAX, "Interop Vulkan coherent readback type unavailable");
      const VkMemoryAllocateInfo host_allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
          .allocationSize = memory_info.size, .memoryTypeIndex = host_type};
      require(allocate_memory(device, &host_allocation, nullptr, &host_memory) == VK_SUCCESS
          && bind_memory(device, host_buffer, host_memory, 0) == VK_SUCCESS, "Interop Vulkan readback allocation failed");
      require(native.template operator()<PFN_vkResetCommandPool>("vkResetCommandPool")(device, pool, 0) == VK_SUCCESS
          && begin(commands, &begin_info) == VK_SUCCESS, "Interop reverse Vulkan reset failed");
      ownership.srcAccessMask = 0; ownership.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      ownership.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL; ownership.dstQueueFamilyIndex = graphics;
      barrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
          0, nullptr, 1, &ownership, 0, nullptr);
      const VkBufferCopy copy{.srcOffset = 0, .dstOffset = 0, .size = 1024};
      native.template operator()<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer")(commands, shared.buffer, host_buffer, 1, &copy);
      ownership.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; ownership.dstAccessMask = 0;
      ownership.srcQueueFamilyIndex = graphics; ownership.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
          0, nullptr, 1, &ownership, 0, nullptr);
      const VkMemoryBarrier host_read{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
      barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
          1, &host_read, 0, nullptr, 0, nullptr);
      require(end(commands) == VK_SUCCESS, "Interop reverse end failed");
      external_value = 2;
      const VkD3D12FenceSubmitInfoKHR wait_values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
          .waitSemaphoreValuesCount = 1, .pWaitSemaphoreValues = &external_value};
      const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
      const VkSubmitInfo reverse_submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &wait_values,
          .waitSemaphoreCount = 1, .pWaitSemaphores = &shared_fence.semaphore, .pWaitDstStageMask = &wait_stage,
          .commandBufferCount = 1, .pCommandBuffers = &commands};
      VkFence vk_completed = VK_NULL_HANDLE;
      const VkFenceCreateInfo completed_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      require(native.template operator()<PFN_vkCreateFence>("vkCreateFence")(device, &completed_info, nullptr, &vk_completed) == VK_SUCCESS
          && submit(game_queue, 1, &reverse_submit, vk_completed) == VK_SUCCESS
          && native.template operator()<PFN_vkWaitForFences>("vkWaitForFences")(device, 1, &vk_completed, VK_TRUE, 10'000'000'000ull) == VK_SUCCESS,
          "Vulkan wait for real D3D12 output failed");
      void* vk_mapped = nullptr;
      require(native.template operator()<PFN_vkMapMemory>("vkMapMemory")(device, host_memory, 0, 1024, 0, &vk_mapped) == VK_SUCCESS, "Interop Vulkan readback map failed");
      for (uint32_t index = 0; index < 256; ++index) require(static_cast<const uint32_t*>(vk_mapped)[index] == 0xBAADF00Du,
          "D3D12->Vulkan shared GPU bytes mismatch");
      native.template operator()<PFN_vkUnmapMemory>("vkUnmapMemory")(device, host_memory);
      std::cout << "D3D12_to_Vulkan_shared_bytes=1024 matches=256 gpu_fence_value=2\n";
      Microsoft::WRL::ComPtr<ID3D12InfoQueue> info_queue;
      shared_device.dx12.As(&info_queue);
      uint64_t errors = 0;
      if (info_queue != nullptr) {
        for (uint64_t index = 0; index < info_queue->GetNumStoredMessages(); ++index) {
          SIZE_T size = 0;
          info_queue->GetMessage(index, nullptr, &size);
          std::vector<uint8_t> storage(size);
          auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
          info_queue->GetMessage(index, message, &size);
          if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) { ++errors; std::cerr << message->pDescription << '\n'; }
        }
      }
      require(errors == 0, "D3D12 interop validation errors");
      std::cout << "D3D12_debug_errors=" << errors << " debug=" << (debug != nullptr) << '\n';
      native.template operator()<PFN_vkDestroyFence>("vkDestroyFence")(device, vk_completed, nullptr);
      native.template operator()<PFN_vkDestroyBuffer>("vkDestroyBuffer")(device, host_buffer, nullptr);
      native.template operator()<PFN_vkFreeMemory>("vkFreeMemory")(device, host_memory, nullptr);
      native.template operator()<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device, pool, nullptr);
      CloseHandle(event);
    }
    temporal::DeviceCreation negative(original);
    const std::vector<std::string> absent{"VK_NEXUS_test_missing_extension"};
    negative.AddExtensions(absent, available);
    require(negative.unavailable == absent && negative.extensions.size() == 1, "Unsupported requirements altered valid game extensions");
    reinterpret_cast<PFN_vkDestroyDevice>(gdpa(device, "vkDestroyDevice"))(device, nullptr);
    if (runtime != nullptr) FreeLibrary(runtime);
    reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"))(instance, nullptr);
    FreeLibrary(loader);
    std::cout << "PASS NATIVE_GPU Vulkan pre-device requirements, distinct SDK queues, bidirectional GPU buffer/fence interop; NR execution/FG display not tested\n";
    return 0;
  } catch (const std::exception& exception) {
    std::cerr << "FAIL " << exception.what() << '\n';
    return 1;
  }
}
