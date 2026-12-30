/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included by the Vulkan WSI owner after PresentTexture.
#include <nexus_dlaa_vk_pixel.h>
#include <nexus_dlaa_vk_prepare.h>
#include <nexus_dlaa_vk_vertex.h>

struct PresentDlaaWrite {
  native_dlaa::StatusVk status;
  bool submitted_rgb = false;
  bool experimental_jitter = false;
};

struct PresentDlaaReceipt {
  native_dlaa::StatusVk status{.result = native_dlaa::ResultVk::UNSUPPORTED, .reason = "vulkan_dlaa_no_color_input"};
  uint64_t source_epoch = 0, source_sequence = 0;
  int64_t accepted_ns = 0;
  bool experimental_jitter = false;
  // Keep the game's accepted write separate from a Present feature hit.
  scene_feed::SrSize size;
  sr::Source source = sr::Source::NATIVE;
  sr::GameMode game_mode = sr::GameMode::UNKNOWN;
  bool original_sdk = false;
  uint64_t sr_token = 0;
  int64_t upstream_ns = 0;
};

template <size_t Bytes>
consteval auto DlaaShaderWords(const uint8_t (&code)[Bytes]) {
  static_assert(Bytes % sizeof(uint32_t) == 0);
  return std::bit_cast<std::array<uint32_t, Bytes / sizeof(uint32_t)>>(std::to_array(code));
}

inline constexpr auto DlaaPrepareShader = DlaaShaderWords(__nexus_dlaa_vk_prepare_base);
inline constexpr auto DlaaVertexShader = DlaaShaderWords(__nexus_dlaa_vk_vertex_base);
inline constexpr auto DlaaPixelShader = DlaaShaderWords(__nexus_dlaa_vk_pixel_base);
inline constexpr native_dlaa::PresentShadersVk DlaaWindowShaders{
    .prepare = DlaaPrepareShader, .vertex = DlaaVertexShader, .pixel = DlaaPixelShader};
static_assert(DlaaPrepareShader[0] == 0x07230203u && DlaaVertexShader[0] == 0x07230203u && DlaaPixelShader[0] == 0x07230203u);

struct DlaaWindowCommands {
  vulkan_backend::Device device;
  static constexpr size_t SLOT_COUNT = temporal_backend::RING_SIZE;
  struct Slot {
    VkCommandBuffer list = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool submitted = false;
  };
  VkCommandPool pool = VK_NULL_HANDLE;
  PFN_vkDestroyCommandPool destroy_pool = nullptr;
  PFN_vkFreeCommandBuffers free_commands = nullptr;
  std::array<Slot, SLOT_COUNT> slots{};
  std::unordered_map<VkImage, VkImageView> views;
  std::unique_ptr<PresentTexture> snapshot;
  VkImageLayout snapshot_layout = VK_IMAGE_LAYOUT_UNDEFINED;
  native_dlaa::ImageVk snapshot_image;

  explicit DlaaWindowCommands(const vulkan_backend::Device& owner) : device(owner) {}
  DlaaWindowCommands(const DlaaWindowCommands&) = delete;
  DlaaWindowCommands& operator=(const DlaaWindowCommands&) = delete;

  template <typename Function>
  Function Get(const char* name) const {
    return reinterpret_cast<Function>(device.device_proc(device.device, name));
  }

  ~DlaaWindowCommands() {
    if (pool != VK_NULL_HANDLE) {
      std::array<VkCommandBuffer, SLOT_COUNT> lists{};
      uint32_t count = 0;
      for (const auto& slot : slots) {
        if (slot.list != VK_NULL_HANDLE) {
          lists[count++] = slot.list;
        }
      }
      if (count != 0) {
        free_commands(device.device, pool, count, lists.data());
      }
      destroy_pool(device.device, pool, nullptr);
    }
    for (const auto& slot : slots) {
      if (slot.fence != VK_NULL_HANDLE) {
        Get<PFN_vkDestroyFence>("vkDestroyFence")(device.device, slot.fence, nullptr);
      }
    }
    for (const auto& entry : views) {
      Get<PFN_vkDestroyImageView>("vkDestroyImageView")(device.device, entry.second, nullptr);
    }
  }

  VkResult Initialize(const native_dlaa::InitializeVk& session) {
    if (session.instance == VK_NULL_HANDLE || session.instance_proc == nullptr || session.device != device.device) {
      return VK_ERROR_INITIALIZATION_FAILED;
    }
    // NGX can reach the public loader's command dispatch (for example,
    // debug utils) even with a native device proc. Allocate through the
    // application's loader so it initializes dispatch on these lists.
    const auto loader = [&](const char* name) { return session.instance_proc(session.instance, name); };
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(loader("vkCreateCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(loader("vkAllocateCommandBuffers"));
    destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(loader("vkDestroyCommandPool"));
    free_commands = reinterpret_cast<PFN_vkFreeCommandBuffers>(loader("vkFreeCommandBuffers"));
    if (create_pool == nullptr || allocate_commands == nullptr || destroy_pool == nullptr || free_commands == nullptr) {
      return VK_ERROR_INITIALIZATION_FAILED;
    }
    const VkCommandPoolCreateInfo config{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                         .queueFamilyIndex = device.queue_family};
    auto result = create_pool(device.device, &config, nullptr, &pool);
    if (result != VK_SUCCESS) return result;
    const VkCommandBufferAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                 .commandPool = pool,
                                                 .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                 .commandBufferCount = SLOT_COUNT};
    std::array<VkCommandBuffer, SLOT_COUNT> lists{};
    result = allocate_commands(device.device, &allocation, lists.data());
    if (result != VK_SUCCESS) return result;
    for (size_t i = 0; i < slots.size(); ++i) {
      slots[i].list = lists[i];
    }
    for (auto& slot : slots) {
      const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      result = Get<PFN_vkCreateFence>("vkCreateFence")(device.device, &fence, nullptr, &slot.fence);
      if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
  }

  VkResult Begin(Slot* slot) {
    if (slot->submitted) {
      const auto ready = Get<PFN_vkGetFenceStatus>("vkGetFenceStatus")(device.device, slot->fence);
      if (ready != VK_SUCCESS) return ready;
      const auto reset = Get<PFN_vkResetFences>("vkResetFences")(device.device, 1, &slot->fence);
      if (reset != VK_SUCCESS) return reset;
      slot->submitted = false;
    }
    auto result = Get<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(slot->list, 0);
    if (result != VK_SUCCESS) return result;
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    return Get<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(slot->list, &begin);
  }
};

class NativeDlaaWindow {
 public:
  NativeDlaaWindow(const vulkan_backend::Device& device, VkImageUsageFlags usage, VkQueueFlags queue_flags,
                   sr::Settings settings)
      : commands_(std::make_shared<DlaaWindowCommands>(device)), usage_(usage), queue_flags_(queue_flags),
        settings_(settings) {}
  NativeDlaaWindow(const NativeDlaaWindow&) = delete;
  NativeDlaaWindow& operator=(const NativeDlaaWindow&) = delete;

  bool NeedsReplacement(const std::shared_ptr<native_dlaa::RuntimeVk>& runtime, const VkRect2D& region,
                        const sr::Settings& settings) const noexcept {
    return runtime_ != runtime || settings_ != settings
           || (phase_.load(std::memory_order_acquire) == Phase::FAILED && startup_.result == native_dlaa::ResultVk::BUSY)
           || (region_.extent.width != 0 && (region_.offset.x != region.offset.x || region_.offset.y != region.offset.y || region_.extent.width != region.extent.width || region_.extent.height != region.extent.height));
  }

  native_dlaa::StatusVk Prepare(const std::shared_ptr<native_dlaa::RuntimeVk>& runtime,
                                reshade::api::device* host, const vulkan_backend::Source& source) {
    using native_dlaa::ResultVk;
    if (runtime == nullptr || (runtime_ != nullptr && runtime_ != runtime)) {
      return {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_runtime_changing"};
    }
    if (phase_.load(std::memory_order_acquire) == Phase::COLD) {
      if (!fg::PinRuntimeCallback()) return {.reason = "vulkan_dlaa_worker_unavailable"};
      runtime_ = runtime;
      auto input = Input(source);
      // No frame guides are read during setup; only the actual target/region
      // and fixed geometry qualify the private graphics pipeline.
      const auto color = Color(host, source, &input);
      if (color.result != ResultVk::READY) {
        startup_ = color;
        phase_.store(Phase::FAILED, std::memory_order_release);
        return color;
      }
      region_ = source.visible;
      phase_.store(Phase::PREPARING, std::memory_order_relaxed);
      try {
        worker_ = std::thread([this, input = std::move(input)] {
          try {
            startup_ = edit_.Setup(runtime_.get(), input, DlaaWindowShaders);
            if (startup_.result == ResultVk::READY) {
              auto& slot = commands_->slots[0];
              auto result = commands_->Initialize(runtime_->device);
              if (result == VK_SUCCESS) {
                result = commands_->Begin(&slot);
              }
              if (result == VK_SUCCESS) {
                const auto prepared = edit_.PrepareFeature(slot.list, COLD_RECORDING, commands_);
                startup_ = prepared.status;
                if (prepared.needs_resolution) {
                  unresolved_ = COLD_RECORDING;
                  unresolved_slot_ = &slot;
                }
                if (startup_.result == ResultVk::READY) {
                  const VkMemoryBarrier ready{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                              .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                              .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
                  commands_->Get<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(slot.list, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                                                                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &ready, 0, nullptr, 0, nullptr);
                }
                result = commands_->Get<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(slot.list);
              }
              if (result != VK_SUCCESS) {
                startup_ = {.native = result, .reason = "vulkan_dlaa_prepare_commands_failed"};
              }
            }
          } catch (...) {
            startup_ = {.reason = "vulkan_dlaa_worker_failed"};
          }
          phase_.store(Phase::PREPARED, std::memory_order_release);
        });
      } catch (...) {
        startup_ = {.reason = "vulkan_dlaa_worker_unavailable"};
        phase_.store(Phase::FAILED, std::memory_order_release);
      }
    }
    switch (phase_.load(std::memory_order_acquire)) {
      case Phase::PREPARING:
      case Phase::COLD:      return {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_feature_preparing"};
      case Phase::PREPARED:  {
        if (worker_.joinable()) {
          worker_.join();
        }
        if (startup_.result == ResultVk::READY) {
          // The worker only recorded into its private pool. This is the
          // existing actual graphics queue turn, never a worker QueueSubmit.
          startup_ = Submit(unresolved_slot_, COLD_RECORDING, source.queue, false);
        } else if (unresolved_ != 0) {
          Discard();
        }
        phase_.store(startup_.result == ResultVk::READY ? Phase::LIVE : Phase::FAILED, std::memory_order_release);
        return startup_;
      }
      case Phase::LIVE:
        if (unresolved_ != 0 && !Discard()) {
          return {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_unresolved_recording"};
        }
        return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
      case Phase::FAILED: return startup_;
    }
    return {.reason = "vulkan_dlaa_feature_unavailable"};
  }

  PresentDlaaWrite Record(reshade::api::device* host, const vulkan_backend::Source& source,
                          const vulkan_backend::EstimateReceipt& receipt, float frame_ms) {
    using native_dlaa::ResultVk;
    using temporal_backend::MotionSourceDx12;
    if (!EffectiveNativeDlaaEnabled() || sr::ReadSettings() != settings_) {
      return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_settings_changed"}};
    }
    if (unresolved_ != 0 || phase_.load(std::memory_order_acquire) != Phase::LIVE) {
      return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_feature_preparing"}};
    }
    if (source.visible.offset.x != region_.offset.x || source.visible.offset.y != region_.offset.y
        || source.visible.extent.width != region_.extent.width || source.visible.extent.height != region_.extent.height) {
      return {.status = {.result = ResultVk::UNSUPPORTED, .reason = "vulkan_dlaa_color_region_changed"}};
    }
    const auto& guides = receipt.guides;
    if (guides.extent.width != source.extent.width || guides.extent.height != source.extent.height
        || guides.source_epoch != source.source_epoch || guides.source_sequence != source.source_sequence) {
      return {.status = {.result = ResultVk::BUSY, .reason = "current_guides_not_ready"}};
    }
    using native_dlaa::MotionSourceVk;
    const auto provider = (receipt.motion_source == MotionSourceDx12::NATIVE        ? MotionSourceVk::NATIVE
                           : receipt.motion_source == MotionSourceDx12::AMD_ESTIMATED ? MotionSourceVk::AMD
                           : receipt.motion_source == MotionSourceDx12::NV_ESTIMATED  ? MotionSourceVk::NVOF
                                                                                      : MotionSourceVk::NONE);
    if (provider == MotionSourceVk::NONE || !guides.motion_ready) {
      return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_no_current_motion"}};
    }
    // The estimator imports one normalized reverse-Z surface for this source
    // before this queue's Evaluate. The same binding accepts a fallback plane.
    if (!guides.depth_ready) {
      return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_no_current_depth"}};
    }
    auto input = Input(source);
    if (receipt.raster_jitter_uv) {
      input.jitter = native_dlaa::FrameJitterVk::MEASURED;
      input.frame.jitter_x = (*receipt.raster_jitter_uv)[0] * source.visible.extent.width;
      input.frame.jitter_y = (*receipt.raster_jitter_uv)[1] * source.visible.extent.height;
    }
    const auto color = Color(host, source, &input);
    if (color.result != ResultVk::READY) return {.status = color};
    DlaaWindowCommands::Slot* selected = nullptr;
    for (auto& slot : commands_->slots) {
      if (slot.submitted) {
        const auto ready = commands_->Get<PFN_vkGetFenceStatus>("vkGetFenceStatus")(commands_->device.device, slot.fence);
        if (ready == VK_NOT_READY) continue;
        if (ready != VK_SUCCESS) return {.status = {.native = ready, .reason = "vulkan_dlaa_completion_failed"}};
        // Collect only after this slot is known signaled, before resetting its
        // fence; an earlier NOT_READY observation cannot retire that lease.
        const auto collected = edit_.Collect();
        if (collected.result != ResultVk::READY) return {.status = collected};
      }
      const auto started = commands_->Begin(&slot);
      if (started == VK_NOT_READY) continue;
      if (started != VK_SUCCESS) return {.status = {.native = started, .reason = "vulkan_dlaa_recording_failed"}};
      selected = &slot;
      break;
    }
    if (selected == nullptr) return {.status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_commands_busy"}};
    const auto read = [&](VkImage image, VkImageView view, VkFormat format, VkImageLayout layout) {
      return native_dlaa::ImageVk{.device = source.window.device, .image = image, .view = view, .format = format, .extent = guides.extent, .layout = layout, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    };
    input.frame.commands = selected->list;
    input.frame.generation = source.source_epoch;
    input.frame.sequence = source.source_sequence;
    input.frame.recording = ++next_recording_;
    input.frame.motion = read(guides.motion, guides.motion_view, VK_FORMAT_R16G16_SFLOAT, guides.motion_layout);
    input.frame.depth = read(guides.depth, guides.depth_view, VK_FORMAT_R16_SFLOAT, guides.depth_layout);
    input.frame.delta_ms = frame_ms;
    input.frame.reset = source.reset;
    // The common import already normalized game vectors to unjittered UV,
    // just like optical flow. PresentVk scales either source exactly once.
    input.frame.motion_source = provider;
    input.guides_generation = guides.source_epoch;
    input.guides_sequence = guides.source_sequence;
    input.motion_ready = guides.motion_ready;
    input.depth_ready = guides.depth_ready;
    if (guides.confidence != VK_NULL_HANDLE && guides.confidence_view != VK_NULL_HANDLE) {
      input.confidence = read(guides.confidence, guides.confidence_view, VK_FORMAT_R16_SFLOAT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    const bool copied_snapshot = input.target.image != VK_NULL_HANDLE;
    if (copied_snapshot) {
      const VkImageCopy copy{.srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
                             .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
                             .extent = {source.extent.width, source.extent.height, 1}};
      native_dlaa::internal::PresentTransitionVk(runtime_.get(), selected->list, input.target, source.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      native_dlaa::internal::PresentTransitionVk(runtime_.get(), selected->list, input.frame.color, commands_->snapshot_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      commands_->Get<PFN_vkCmdCopyImage>("vkCmdCopyImage")(selected->list, input.target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                           input.frame.color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
      native_dlaa::internal::PresentTransitionVk(runtime_.get(), selected->list, input.target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, source.layout);
      native_dlaa::internal::PresentTransitionVk(runtime_.get(), selected->list, input.frame.color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    native_dlaa::PresentRecordVk record;
    try {
      record = edit_.Record(runtime_.get(), input, DlaaWindowShaders);
    } catch (...) {
      // Resolve anything recorded by the adapter before letting the normal
      // output take over; this command buffer has not been submitted.
      record = {.status = {.reason = "vulkan_dlaa_recording_failed"}, .needs_resolution = true};
    }
    if (record.needs_resolution) {
      unresolved_ = input.frame.recording;
      unresolved_slot_ = selected;
    }
    if (!record.recorded_rgb) {
      if (unresolved_ != 0) {
        Discard();
      } else {
        commands_->Get<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(selected->list, 0);
      }
      return {.status = record.status};
    }
    const auto closed = commands_->Get<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(selected->list);
    if (closed != VK_SUCCESS) {
      Discard();
      return {.status = {.native = closed, .reason = "vulkan_dlaa_recording_end_failed"}};
    }
    const auto accepted = Submit(selected, input.frame.recording, source.queue, copied_snapshot);
    if (accepted.result != ResultVk::READY) return {.status = accepted};
    return {.status = accepted, .submitted_rgb = true, .experimental_jitter = record.experimental_zero_jitter};
  }

  void Reset() noexcept {
    if (phase_.load(std::memory_order_acquire) != Phase::PREPARING) {
      edit_.Reset();
    }
  }

  bool Retire(bool wait) {
    using native_dlaa::ResultVk;
    if (phase_.load(std::memory_order_acquire) == Phase::PREPARING && !wait) return false;
    if (worker_.joinable()) {
      worker_.join();
    }
    if (wait) {
      for (const auto& slot : commands_->slots) {
        if (slot.submitted && vulkan_backend::WaitForOwnedFence(commands_->device.device, commands_->device.device_proc, slot.fence) != VK_SUCCESS) {
          return false;
        }
      }
      if (unresolved_slot_ != nullptr && unresolved_slot_->submitted
          && edit_.Commit(unresolved_, commands_->device.device, unresolved_slot_->fence, commands_)) {
        unresolved_ = 0;
        unresolved_slot_ = nullptr;
      }
    }
    while (unresolved_ != 0) {
      const auto discarded = DiscardRecording();
      if (discarded.result == ResultVk::READY) break;
      if (!wait || discarded.result != ResultVk::BUSY) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (;;) {
      const auto retired = edit_.Destroy();
      if (retired.result == ResultVk::READY) return true;
      if (!wait || retired.result != ResultVk::BUSY) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

 private:
  enum class Phase : uint8_t { COLD,
                               PREPARING,
                               PREPARED,
                               LIVE,
                               FAILED };
  std::shared_ptr<native_dlaa::RuntimeVk> runtime_;
  native_dlaa::PresentVk edit_;
  std::shared_ptr<DlaaWindowCommands> commands_;
  std::thread worker_;
  std::atomic<Phase> phase_{Phase::COLD};
  native_dlaa::StatusVk startup_{.result = native_dlaa::ResultVk::BUSY, .reason = "vulkan_dlaa_feature_preparing"};
  const VkImageUsageFlags usage_;
  const VkQueueFlags queue_flags_;
  const sr::Settings settings_;
  VkRect2D region_{};
  static constexpr uint64_t COLD_RECORDING = 1;
  uint64_t unresolved_ = 0, next_recording_ = COLD_RECORDING;
  DlaaWindowCommands::Slot* unresolved_slot_ = nullptr;

  native_dlaa::PresentInputVk Input(const vulkan_backend::Source& source) const {
    return {.frame = {.device = source.window.device, .queue = source.queue, .motion = {.extent = source.extent}, .depth = {.extent = source.extent}, .color_x = static_cast<uint32_t>(source.visible.offset.x), .color_y = static_cast<uint32_t>(source.visible.offset.y), .lifetime = commands_},
            .width = source.visible.extent.width,
            .height = source.visible.extent.height,
            .color_space = source.color_space,
            .jitter = native_dlaa::FrameJitterVk::EXPERIMENTAL_ZERO,
            .storage_image_write_without_format = true,
            .queue_flags = queue_flags_,
            .settings = settings_};
  }

  native_dlaa::StatusVk Color(reshade::api::device* host, const vulkan_backend::Source& source, native_dlaa::PresentInputVk* input) {
    using native_dlaa::ResultVk;
    if (source.color == VK_NULL_HANDLE || source.visible.offset.x < 0 || source.visible.offset.y < 0
        || source.visible.extent.width == 0 || source.visible.extent.height == 0) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "vulkan_dlaa_no_color_input"};
    }
    auto view = commands_->views.find(source.color);
    if (view == commands_->views.end()) {
      const VkImageViewCreateInfo desc{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = source.color, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = source.format, .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
      const auto position = commands_->views.try_emplace(source.color, VK_NULL_HANDLE).first;
      const auto created = commands_->Get<PFN_vkCreateImageView>("vkCreateImageView")(
          commands_->device.device, &desc, nullptr, &position->second);
      if (created != VK_SUCCESS) {
        commands_->views.erase(position);
        return {.native = created, .reason = "vulkan_dlaa_no_target_view"};
      }
      view = position;
    }
    const native_dlaa::ImageVk target{.device = source.window.device, .image = source.color, .view = view->second, .format = source.format, .extent = source.extent, .layout = source.layout, .usage = usage_};
    if ((usage_ & VK_IMAGE_USAGE_SAMPLED_BIT) != 0) {
      input->frame.color = target;
    } else {
      if (commands_->snapshot == nullptr) {
        using reshade::api::format;
        const auto snapshot_format = (source.format == VK_FORMAT_R8G8B8A8_SRGB   ? format::r8g8b8a8_unorm_srgb
                                      : source.format == VK_FORMAT_B8G8R8A8_SRGB ? format::b8g8r8a8_unorm_srgb
                                                                                 : PresentViewFormat(source.format));
        if (host == nullptr || snapshot_format == format::unknown) {
          return {.result = ResultVk::UNSUPPORTED, .reason = "vulkan_dlaa_no_readable_color"};
        }
        try {
          commands_->snapshot = std::make_unique<PresentTexture>(host, source.extent, snapshot_format, false);
        } catch (...) {
          return {.reason = "vulkan_dlaa_snapshot_unavailable"};
        }
        commands_->snapshot_image = {.device = source.window.device, .image = reinterpret_cast<VkImage>(commands_->snapshot->image.handle), .view = reinterpret_cast<VkImageView>(commands_->snapshot->view.handle), .format = source.format, .extent = source.extent, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
      }
      input->frame.color = commands_->snapshot_image;
      input->target = target;
    }
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  native_dlaa::StatusVk Submit(DlaaWindowCommands::Slot* slot, uint64_t recording, VkQueue queue, bool snapshot) {
    using native_dlaa::ResultVk;
    if (slot == nullptr || unresolved_ != recording) {
      return {.reason = "vulkan_dlaa_missing_recording"};
    }
    const VkSubmitInfo submission{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &slot->list};
    const auto result = commands_->Get<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submission, slot->fence);
    if (result != VK_SUCCESS) {
      if (result != VK_ERROR_DEVICE_LOST) {
        Discard();
      } else {
        slot->submitted = true;
      }
      return {.native = result, .reason = "vulkan_dlaa_queue_submission_failed"};
    }
    slot->submitted = true;
    if (snapshot) {
      commands_->snapshot_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (!edit_.Commit(recording, commands_->device.device, slot->fence, commands_)) {
      // The queue accepted the work. No command reset or invented receipt if
      // bookkeeping is inconsistent; the pinned output is retired as failed.
      return {.reason = "vulkan_dlaa_unconfirmed_submission"};
    }
    unresolved_ = 0;
    unresolved_slot_ = nullptr;
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  bool Discard() {
    return DiscardRecording().result == native_dlaa::ResultVk::READY;
  }

  native_dlaa::StatusVk DiscardRecording() {
    using native_dlaa::ResultVk;
    if (unresolved_slot_ == nullptr || unresolved_slot_->submitted) {
      return {.reason = "vulkan_dlaa_submission_not_discardable"};
    }
    const auto reset = commands_->Get<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(unresolved_slot_->list, 0);
    if (reset != VK_SUCCESS) return {.native = reset, .reason = "vulkan_dlaa_recording_reset_failed"};
    const auto discarded = edit_.Discard(unresolved_);
    if (discarded.result != ResultVk::READY && discarded.result != ResultVk::INVALID_INPUT) return discarded;
    unresolved_ = 0;
    unresolved_slot_ = nullptr;
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }
};
