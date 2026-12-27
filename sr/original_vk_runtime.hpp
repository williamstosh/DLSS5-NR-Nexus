/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "original_vk.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/vulkan_game_inputs.cpp"

// The upstream decoder runs synchronously. Its only host is the known original
// SDK invocation; no other thread, nested SDK or NGX evaluation owns this sink.
namespace scene_feed::vulkan_front {
struct OriginalCall {
  VkCommandBuffer command;
  uint32_t runtime;
  xess_vulkan::DlssInputs inputs{};
  bool received = false;
};
inline thread_local OriginalCall* active_call = nullptr;

inline bool TakesInputs() noexcept { return active_call != nullptr; }
inline bool RecordInputs(VkCommandBuffer command, const xess_vulkan::DlssInputs& inputs, uint32_t runtime) noexcept {
  if (!active_call || active_call->received || command != active_call->command || runtime != active_call->runtime) return false;
  active_call->inputs = inputs;
  active_call->received = true;
  return true;
}
}  // namespace scene_feed::vulkan_front

namespace scene_feed::live {
inline bool GameInputsWanted() noexcept { return vulkan_front::TakesInputs(); }
}  // namespace scene_feed::live

namespace renodx::addons::dlss5::sr::vk_runtime {

inline bool WantsOriginalGuides() noexcept {
  return nexus::hooks_enabled.load(std::memory_order_acquire) && !nexus::shutting_down.load(std::memory_order_acquire)
      && !InsideDirectCall() && !SourceScope::current && nexus::enabled.load(std::memory_order_relaxed)
      && nexus::hook_point.load(std::memory_order_relaxed) == nexus::kHookPresent
      && nexus::temporal_vulkan_present_ready.load(std::memory_order_relaxed);
}

// A successful provider call gives a color identity, not a license to invent
// an image layout. Use only a single owned, transferable subresource that this
// command buffer was actually seen to put in the declared layout.
inline bool OriginalPlane(reshade::api::device* api, const owner::ComputeShadow& shadow, const ResourceVk& sdk, VkImage image,
                          VkImageView view, VkFormat format, VkImageLayout layout, Input kind,
                          uint32_t width, uint32_t height, NVSDK_NGX_ImageViewInfo_VK& plane) {
  using namespace reshade::api;
  if (!image || !width || !height || !Accepts(kind, format) || sdk.image != image || sdk.view != view
      || sdk.layout != layout || (sdk.format != VK_FORMAT_UNDEFINED && sdk.format != format)
      || sdk.x || sdk.y || sdk.range.baseMipLevel || sdk.range.baseArrayLayer
      || sdk.range.levelCount != 1 || sdk.range.layerCount != 1) return false;
  const resource handle{reinterpret_cast<uint64_t>(image)};
  const auto desc = api->get_resource_desc(handle);
  if (desc.type != resource_type::texture_2d || desc.texture.samples != 1 || desc.texture.depth_or_layers != 1
      || desc.texture.levels != 1 || (desc.usage & resource_usage::copy_source) == 0
      || sdk.width != desc.texture.width || sdk.height != desc.texture.height || NativeFormat(desc.texture.format) != format
      || width > desc.texture.width || height > desc.texture.height) return false;
  if (view) {
    const resource_view id{reinterpret_cast<uint64_t>(view)};
    if (api->get_resource_from_view(id).handle != handle.handle) return false;
    const auto actual = api->get_resource_view_desc(id);
    if (actual.type != resource_view_type::texture_2d || actual.texture.first_level || actual.texture.first_layer
        || NativeFormat(actual.format) != format) return false;
  }
  const auto state = shadow.image_states.find(handle.handle);
  const auto aspects = (format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT
                        || format == VK_FORMAT_D24_UNORM_S8_UINT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
  if (sdk.range.aspectMask != aspects || state == shadow.image_states.end() || state->second.ownership_transfer || state->second.layout != layout
      || !(state->second.aspects & aspects) || (layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                              && layout != VK_IMAGE_LAYOUT_GENERAL)) return false;
  plane.Image = image;
  plane.ImageView = view;
  plane.Format = format;
  plane.Width = desc.texture.width;
  plane.Height = desc.texture.height;
  plane.SubresourceRange = {static_cast<VkImageAspectFlags>(aspects), 0, 1, 0, 1};
  return true;
}

inline provider_activity::FinishVk PrepareOriginalGuides(const FrameVk& frame, const game_inputs::CallVk& call) noexcept try {
  namespace front = ::scene_feed::vulkan_front;
  const auto& color = frame.output;
  const auto commands = frame.command_buffer;
  const scene_feed::SrSize size{frame.render_width, frame.render_height, frame.output_width, frame.output_height};
  if (!WantsOriginalGuides() || !size.Valid() || !call.flagsKnown || !commands || call.command != commands
      || !frame.device || !frame.context || !color.image || color.x || color.y
      || color.width != frame.output_width || color.height != frame.output_height
      || color.range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || color.range.baseMipLevel || color.range.baseArrayLayer
      || color.range.levelCount != 1 || color.range.layerCount != 1 || front::active_call
      || call.renderWidth != frame.render_width || call.renderHeight != frame.render_height
      || call.outputWidth != frame.output_width || call.outputHeight != frame.output_height
      || !call.motionWidth || !call.motionHeight || !game_inputs::UsableScale(call.motionScaleX, call.motionScaleY)
      || !std::isfinite(call.jitterX) || !std::isfinite(call.jitterY)
      || !((frame.source == Source::FFX && (call.runtime == game_inputs::Runtime::eFsr || call.runtime == game_inputs::Runtime::eFsr2))
           || (frame.source == Source::XESS && call.runtime == game_inputs::Runtime::eXess))) return {};
  const nexus::CallbackScope callback;
  if (!callback) return {};
  const auto target = owner::FindSrTarget(frame.device, color.image, {color.width, color.height}, {.nr = true}, false, false);
  if (!target.owner || !target.copy_guides) return {};
  std::shared_lock calls(target.owner->calls);
  if (!target.owner->accepting || !target.owner->device.device_proc) return {};
  reshade::api::command_list* list = nullptr;
  {
    std::shared_lock lock(owner::command_lists_mutex);
    const auto found = owner::command_lists.find(commands);
    if (found == owner::command_lists.end()) return {};
    list = found->second.list;
  }
  if (!list || list->get_device()->get_native() != reinterpret_cast<uint64_t>(frame.device)) return {};
  auto* api = list->get_device();
  const auto* shadow = list->get_private_data<owner::ComputeShadow>();
  const reshade::api::resource output{reinterpret_cast<uint64_t>(color.image)};
  const auto desc = api->get_resource_desc(output);
  if (!shadow || desc.type != reshade::api::resource_type::texture_2d || desc.texture.samples != 1
      || desc.texture.depth_or_layers != 1 || desc.texture.width != color.width || desc.texture.height != color.height
      || (color.view && api->get_resource_from_view({reinterpret_cast<uint64_t>(color.view)}).handle != output.handle)) return {};
  front::OriginalCall current{commands, static_cast<uint32_t>(call.runtime)};
  front::active_call = &current;
  ::scene_feed::vulkan_inputs::OnCall(call);
  front::active_call = nullptr;
  const auto& input = current.inputs;
  if (!current.received || input.motion == input.depth || input.motion == color.image || input.depth == color.image
      || frame.motion_low_res != input.motionLowRes || frame.depth_inverted != input.depthInverted
      || frame.motion_jittered != input.motionJittered || frame.mv_scale_x != input.motionScaleX
      || frame.mv_scale_y != input.motionScaleY || frame.jitter_x != input.jitterX || frame.jitter_y != input.jitterY) return {};
  NVSDK_NGX_ImageViewInfo_VK motion{}, depth{};
  const bool want_motion = !input.reset && !nexus::PreferEstimatedMotion()
      && OriginalPlane(api, *shadow, frame.motion, input.motion, input.motionView, input.motionFormat, input.motionLayout,
                       Input::MOTION, input.motionWidth, input.motionHeight, motion);
  const bool want_depth = OriginalPlane(api, *shadow, frame.depth, input.depth, input.depthView, input.depthFormat, input.depthLayout,
                                       Input::DEPTH, input.renderWidth, input.renderHeight, depth);
  if (!want_motion && !want_depth) return {};
  const auto get = target.owner->device.device_proc;
  const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(get(frame.device, "vkCmdPipelineBarrier"));
  const auto copy = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(get(frame.device, "vkCmdCopyImageToBuffer"));
  if (!barrier || !copy) return {};
  std::unique_lock lock(target.owner->native_guides_mutex);
  owner::PresentSlot* reserved = nullptr;
  auto* record = owner::TrackSrWrite(target, api, commands, color.image, false, &reserved);
  if (!record) return {};
  const auto acquire = reserved->acquire_id;
  const auto snapshot = owner::SnapshotGuidePlanes(target.owner.get(), *record, list, shadow, commands, color.image, barrier, copy);
  auto& guides = record->guides;
  if (want_motion) {
    guides.motion = snapshot(&motion, 0, 0, 0, input.motionWidth, input.motionHeight);
    guides.motion_to_uv_x = input.motionScaleX / input.motionWidth;
    guides.motion_to_uv_y = input.motionScaleY / input.motionHeight;
    guides.motion_jittered = input.motionJittered;
  }
  if (want_depth) {
    guides.depth = snapshot(&depth, 1, 0, 0, input.renderWidth, input.renderHeight);
    guides.depth_inverted = nexus::ResolveDepthInverted(
        input.depthInverted ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0u);
  }
  guides.jitter_known = true;
  guides.jitter_u = input.jitterX / input.renderWidth;
  guides.jitter_v = input.jitterY / input.renderHeight;
  if (!guides.HasMotion() && !guides.depth.buffer) return {};
  record->game_sr = {.source = frame.source, .game_mode = frame.game_mode, .original_sdk = true};
  record->game_sr.size = size;
  // Never hold host locks over the SDK. A rejected SDK call still owns its
  // recorded transfer until command retirement, but cannot publish a guide.
  return [weak = std::weak_ptr(target.owner), proof = record->proof, image = reserved->image, acquire](bool success) noexcept {
    if (!success) return;
    nexus::GuardHook([&] {
      const auto window = weak.lock();
      if (!window) return;
      std::shared_lock calls(window->calls);
      if (!window->accepting) return;
      std::unique_lock lock(window->native_guides_mutex);
      const auto slot = std::ranges::find(window->images, image, &owner::PresentSlot::image);
      if (slot == window->images.end() || slot->acquire_id != acquire || slot->presented_acquire == acquire
          || proof->recording_ended.load(std::memory_order_acquire) || proof->original_submissions.load(std::memory_order_acquire)) return;
      for (const auto& pending : slot->native_guides) {
        if (pending->proof != proof) continue;
        pending->acquire = acquire;
        pending->sr_success = true;
        break;
      }
    });
  };
} catch (...) {
  return {};
}

}  // namespace renodx::addons::dlss5::sr::vk_runtime

namespace renodx::addons::dlss5::sr {
inline const provider_activity::OriginalVk original_inputs_vk{vk_runtime::WantsOriginalGuides, vk_runtime::PrepareOriginalGuides};
}  // namespace renodx::addons::dlss5::sr
