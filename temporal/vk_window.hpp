/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included inside vk after the existing NR command recorder and ownership
// code. WSI's driver identity does not depend on an NGX feature handle.
namespace vulkan_backend = temporal_backend::vulkan;
using SetFfxOutputLimitVk = bool (*)(void*, uint32_t, temporal_backend::OutputLimitStatus*) noexcept;

inline output_framerate::OutputIdentity SceneOutput(const vulkan_backend::Window& window) noexcept {
  return {.swapchain = reinterpret_cast<uintptr_t>(window.native),
          .device = reinterpret_cast<uintptr_t>(window.device), .generation = window.generation};
}

inline scene_feed::Source SceneDepth(vulkan_backend::DepthSource depth, scene_feed::Source native) noexcept {
  switch (depth) {
    case vulkan_backend::DepthSource::NATIVE: return native;
    case vulkan_backend::DepthSource::FIXED_PLANE: return scene_feed::Source::PLANE;
    default: return scene_feed::Source::NONE;
  }
}

inline scene_feed::Source SceneDepth(const vulkan_backend::DepthUse& depth) noexcept {
  return SceneDepth(depth.source, depth.native_source);
}

struct PresentTexture {
  reshade::api::device* device = nullptr;
  reshade::api::resource image{};
  reshade::api::resource_view view{};
  reshade::api::format format{};

  PresentTexture(reshade::api::device* owner, VkExtent2D extent, reshade::api::format pixel_format, bool writable)
      : device(owner), format(pixel_format) {
    using namespace reshade::api;
    const auto usage = (writable ? resource_usage::unordered_access : resource_usage::shader_resource);
    const resource_desc desc(extent.width, extent.height, 1, 1, format, 1, memory_heap::gpu_only,
        usage | resource_usage::shader_resource | resource_usage::copy_source | resource_usage::copy_dest);
    if (!device->create_resource(desc, nullptr, resource_usage::undefined, &image)) {
      throw std::runtime_error("Vulkan Present NR texture allocation failed");
    }
    if (!device->create_resource_view(image, usage, resource_view_desc(format, 0, 1, 0, 1), &view)) {
      device->destroy_resource(image);
      throw std::runtime_error("Vulkan Present NR texture view allocation failed");
    }
  }

  ~PresentTexture() {
    device->destroy_resource_view(view);
    device->destroy_resource(image);
  }
};

#include "native_dlaa_window_vulkan.hpp"

struct PresentDepthSampler {
  reshade::api::device* api = nullptr;
  reshade::api::pipeline_layout layout{};
  reshade::api::pipeline program{};

  bool Ensure(reshade::api::device* device) {
    using namespace reshade::api;
    if (api) return api == device && program.handle != 0;
    api = device;
    const descriptor_range bindings[] = {
        {0, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::texture_shader_resource_view},
        {1, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::shader_storage_buffer}};
    pipeline_layout_param params[2];
    params[0].type = pipeline_layout_param_type::push_descriptors_with_ranges;
    params[0].descriptor_table = {2, bindings};
    params[1] = constant_range{0, 0, 0, 6, shader_stage::all_compute};
    if (!device->create_pipeline_layout(2, params, &layout)) return false;
    shader_desc shader{std::data(__vk_sr_depth), std::size(__vk_sr_depth), "main"};
    const pipeline_subobject subobject{pipeline_subobject_type::compute_shader, 1, &shader};
    return device->create_pipeline(layout, 1, &subobject, &program);
  }

  ~PresentDepthSampler() {
    if (program.handle) api->destroy_pipeline(program);
    if (layout.handle) api->destroy_pipeline_layout(layout);
  }
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct DevMixedAssociation {
  std::atomic_uint64_t attempts{0}, owners{0}, acquire_misses{0}, records{0}, completed_prefixes{0};
  std::atomic_uint64_t queries{0}, exact{0}, unique{0}, competing{0}, incomplete{0}, overwritten{0};
};
inline DevMixedAssociation dev_mixed_association;
#endif

struct GameSrOutput {
  scene_feed::SrSize size;
  sr::Source source = sr::Source::NATIVE;
  sr::GameMode game_mode = sr::GameMode::UNKNOWN;
  bool original_sdk = false;
  uint64_t sr_token = 0;
  uint32_t output_x = 0, output_y = 0;
};

struct PresentNativeRecording {
  reshade::api::device* api = nullptr;
  std::shared_ptr<GuideSubmitProof> proof;
  uint64_t acquire = 0;
  bool intermediate = false;
  bool ambiguous_output = false;
  // A source attempt is tracked even without successful NR. Counting only
  // completed prefixes would hide competing or incomplete SR producers.
  uint64_t mixed_configuration = 0;
  bool sr_success = false;
  GameSrOutput game_sr;
  std::optional<NrGroupReceipt> mixed_prefix;
  VkImage prefix_color = VK_NULL_HANDLE;
  std::shared_ptr<std::atomic_bool> prefix_color_live;
  std::array<reshade::api::resource, 2> buffers{};
  std::array<reshade::api::resource_view, 2> owned_views{};
  std::array<uint64_t, 2> capacity{};
  vulkan_backend::NativeGuides guides;
  uint64_t discovery_generation = 0;
  uint32_t velocity_rank = 0;
  uint64_t camera_call = 0, camera_pass = 0;
  VkImage camera_depth = VK_NULL_HANDLE;
  VkOffset2D camera_origin{};
  uint32_t depth_draws = 0;

  // Each registered region already covers the whole window. An atlas can
  // contain more than one such region of the same size.
  bool SameOutput(const PresentNativeRecording& other) const noexcept {
    return prefix_color == other.prefix_color && game_sr.output_x == other.game_sr.output_x
        && game_sr.output_y == other.game_sr.output_y;
  }

  bool OwnsSr(VkImage image) const noexcept {
    return sr_success && !ambiguous_output && (intermediate || prefix_color == image);
  }

  vulkan_backend::NativeGuides SubmittedGuides() const noexcept {
    // A replay or competing submission can overwrite a pre-SDK snapshot.
    if (game_sr.original_sdk && (!sr_success || !acquire || !proof || !proof->latest.load(std::memory_order_acquire)
        || ((guides.motion.buffer || guides.depth.buffer)
            && proof->original_submissions.load(std::memory_order_acquire) != 1))) return {};
    return guides;
  }

  void ReleaseViews() noexcept {
    for (auto& view : owned_views) {
      if (view.handle) api->destroy_resource_view(std::exchange(view, {}));
    }
  }

  ~PresentNativeRecording() {
    ReleaseViews();
    for (const auto buffer : buffers) {
      if (buffer.handle != 0) {
        api->destroy_resource(buffer);
      }
    }
  }
};

struct MixedColorTransfer {
  uint64_t acquire = 0, configuration = 0;
  std::shared_ptr<GuideSubmitProof> proof;
  std::vector<std::shared_ptr<GuideSubmitProof>> prefixes;
};

struct PresentSlot {
  std::vector<std::shared_ptr<PresentNativeRecording>> native_guides;
  // An attachment has no SR output. Keep it out of the SDK writer and mixed-prefix counts.
  std::vector<std::shared_ptr<PresentNativeRecording>> attachment_depth;
  std::vector<MixedColorTransfer> mixed_transfers;
  VkImage image = VK_NULL_HANDLE;
  VkSemaphore gate = VK_NULL_HANDLE;
  VkSemaphore host_gate = VK_NULL_HANDLE;
  VkSemaphore delivered = VK_NULL_HANDLE;
  uint64_t acquire_id = 0;
  uint64_t presented_acquire = 0;
  uint64_t lite_acquire = 0, camera_acquire = 0;
};

inline PresentNativeRecording* SubmittedAttachment(const PresentSlot& slot, bool velocity, uint64_t except = 0) {
  if (slot.attachment_depth.empty() || slot.acquire_id == slot.presented_acquire || !scene_feed::Enabled()) return nullptr;
  const auto generation = scene_feed::Generation();
  PresentNativeRecording* best = nullptr;
  uint64_t latest = 0;
  for (const auto& candidate : slot.attachment_depth) {
    if (candidate->acquire != slot.acquire_id || candidate->discovery_generation != generation
        || (candidate->velocity_rank != 0) != velocity) continue;
    if (except && (velocity ? candidate->guides.candidate_key : candidate->guides.depth.observed_depth) == except) continue;
    const auto submitted = candidate->proof->latest.load(std::memory_order_acquire);
    const auto rank = [velocity](const auto& record, uint64_t order) {
      return std::tuple{velocity || !record->guides.depth.alternate, record->velocity_rank, record->depth_draws, order};
    };
    if (!submitted || (best && rank(candidate, submitted) <= rank(best, latest))) continue;
    best = candidate.get();
    latest = submitted;
  }
  return best;
}

inline void FillAttachmentDepth(const PresentSlot& slot, vulkan_backend::NativeGuides& native) {
  if (!native.HasMotion()) {
    if (const auto* velocity = SubmittedAttachment(slot, true)) {
      native.candidate = velocity->guides.candidate;
      native.candidate_key = velocity->guides.candidate_key;
      native.motion_layout = velocity->guides.motion_layout;
      if (const auto* other = SubmittedAttachment(slot, true, native.candidate_key)) {
        native.other_candidate = other->guides.candidate;
        native.other_candidate_key = other->guides.candidate_key;
        native.other_motion_layout = other->guides.motion_layout;
      }
    }
  }
  if (native.depth.buffer) return;
  if (const auto* best = SubmittedAttachment(slot, false)) {
    native.depth = best->guides.depth;
    native.depth_inverted = best->guides.depth_inverted;
    native.depth_source = scene_feed::Source::DISCOVERED;
    native.camera = best->guides.camera;
    if (const auto* other = SubmittedAttachment(slot, false, native.depth.observed_depth)) {
      native.other_depth = other->guides.depth;
      native.other_depth_inverted = other->guides.depth_inverted;
    }
    native.jitter_mixed = best->guides.jitter_mixed;
    if (!native.jitter_known && best->guides.jitter_known) {
      native.jitter_known = true;
      native.depth_phase = true;
      native.jitter_u = best->guides.jitter_u;
      native.jitter_v = best->guides.jitter_v;
    }
  }
}

// Caller holds native_guides_mutex. Independent passes can update one
// region several times. Only different offscreen outputs compete.
inline const PresentNativeRecording* SubmittedSrOutput(const PresentSlot& slot) {
  const PresentNativeRecording* selected = nullptr;
  uint64_t newest = 0;
  bool competing = false;
  for (const auto& record : slot.native_guides) {
    if (record->acquire != slot.acquire_id) continue;
    const auto submitted = record->proof->latest.load(std::memory_order_acquire);
    if (!submitted || (!record->sr_success && !record->guides.HasMotion() && !record->guides.depth.buffer)) continue;
    if (selected && selected->intermediate != record->intermediate) {
      if (record->intermediate) continue;
      competing = false;
    } else if (selected) {
      if (!selected->SameOutput(*record)) competing = true;
      if (submitted <= newest) continue;
    }
    selected = record.get();
    newest = submitted;
  }
  return competing ? nullptr : selected;
}

// Keep motion units and jitter with their own snapshot. A later partial
// write to the same output does not overwrite earlier private buffers.
inline vulkan_backend::NativeGuides SubmittedOutputGuides(const PresentSlot& slot, const PresentNativeRecording& output) {
  auto native = output.SubmittedGuides();
  // Reset applies to this output even when a later pass supplies both fields.
  const auto last = output.proof->latest.load(std::memory_order_acquire);
  uint64_t motion = native.HasMotion() ? last : 0;
  uint64_t depth = native.depth.buffer ? last : 0;
  const auto* jitter = native.jitter_known ? &output.guides : nullptr;
  uint64_t jitter_serial = jitter ? last : 0;
  for (const auto& record : slot.native_guides) {
    if (record->acquire != slot.acquire_id || record.get() == &output || !record->SameOutput(output)) continue;
    const auto submitted = record->proof->latest.load(std::memory_order_acquire);
    if (!submitted || submitted >= last) continue;
    const auto fields = record->SubmittedGuides();
    native.game_reset |= fields.game_reset;
    native.jitter_declared |= fields.jitter_declared;
    if (fields.jitter_known && submitted > jitter_serial) {
      jitter = &record->guides;
      jitter_serial = submitted;
    }
    if (submitted > motion && fields.HasMotion()) {
      native.motion = fields.motion;
      native.motion_to_uv_x = fields.motion_to_uv_x;
      native.motion_to_uv_y = fields.motion_to_uv_y;
      native.motion_jittered = fields.motion_jittered;
      native.jitter_known = fields.jitter_known;
      native.jitter_u = fields.jitter_u;
      native.jitter_v = fields.jitter_v;
      motion = submitted;
    }
    if (submitted > depth && fields.depth.buffer) {
      native.depth = fields.depth;
      native.depth_source = fields.depth_source;
      native.camera = fields.camera;
      native.depth_inverted = fields.depth_inverted;
      depth = submitted;
    }
  }
  // Prefer the motion snapshot's own phase, then a sibling SDK pass
  // for the same region, including depth-only calls.
  if (!native.jitter_known && jitter) {
    native.jitter_known = true;
    native.jitter_u = jitter->jitter_u;
    native.jitter_v = jitter->jitter_v;
  }
  return native;
}

inline vulkan_backend::NativeGuides SubmittedPresentGuides(const PresentSlot& slot, bool& exact_view) {
  const auto* output = SubmittedSrOutput(slot);
  exact_view = output && !output->intermediate;
  auto native = output ? SubmittedOutputGuides(slot, *output) : vulkan_backend::NativeGuides{};
  FillAttachmentDepth(slot, native);
  return native;
}

// A submitted native or translated SR on this acquisition owns the upscale,
// regardless of whether any of its guide images were readable. A private
// image associated with only a guide reader cannot claim the upscale.
inline bool HasSubmittedSr(const PresentSlot& slot) {
  if (slot.acquire_id == 0 || slot.acquire_id == slot.presented_acquire) return false;
  return std::ranges::any_of(slot.native_guides, [&](const auto& record) {
    return record->acquire == slot.acquire_id && record->OwnsSr(slot.image)
        && record->proof->latest.load(std::memory_order_acquire) != 0;
  });
}

// A veto needs only one writer. A ratio must identify which writer it
// belonged to. Never combine an offscreen input with another pass's output.
inline std::optional<GameSrOutput> SubmittedGameSr(const PresentSlot& slot) {
  if (!slot.acquire_id || slot.acquire_id == slot.presented_acquire) return {};
  const auto* selected = SubmittedSrOutput(slot);
  if (!selected || !selected->OwnsSr(slot.image)) return {};
  return selected->game_sr;
}

// The caller protects native_guides with the window's mutex. Prefer exact
// direct/transfer delivery; otherwise associate a single full-size native SR
// producer using the same acquisition + accepted queue contract as native M/D.
// Game post-processing may legitimately change the image/encoding before
// Present. A competing source or known later unrelated whole write is not
// associated merely because another NR prefix succeeded.
inline const PresentNativeRecording* SubmittedMixedPrefix(const PresentSlot& slot,
    uint64_t configuration, uint32_t required_passes, bool* exact_view = nullptr) {
  if (exact_view != nullptr) {
    *exact_view = false;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  ++dev_mixed_association.queries;
#endif
  if (slot.acquire_id == 0 || slot.acquire_id == slot.presented_acquire) return nullptr;
  const MixedColorTransfer* newest_transfer = nullptr;
  uint64_t transfer_submit = 0;
  for (const auto& transfer : slot.mixed_transfers) {
    if (transfer.acquire != slot.acquire_id || transfer.configuration != configuration) continue;
    const auto submitted = transfer.proof->latest.load(std::memory_order_acquire);
    if (submitted > transfer_submit) {
      newest_transfer = &transfer;
      transfer_submit = submitted;
    }
  }
  const PresentNativeRecording* newest = nullptr;
  uint64_t newest_delivery = 0, newest_prefix = 0;
  for (const auto& record : slot.native_guides) {
    if (record->acquire != slot.acquire_id || !record->mixed_prefix || record->mixed_prefix->configuration != configuration
        || record->mixed_prefix->completed_passes != required_passes
        || record->mixed_prefix->source_generation == 0 || record->mixed_prefix->source_sequence == 0) continue;
    const auto submitted = record->proof->latest.load(std::memory_order_acquire);
    if (submitted == 0) continue;
    uint64_t delivery = 0;
    if (!record->intermediate && record->prefix_color == slot.image && submitted > transfer_submit) {
      delivery = submitted;
    } else if (newest_transfer != nullptr && transfer_submit > submitted
        && std::ranges::find(newest_transfer->prefixes, record->proof) != newest_transfer->prefixes.end()) {
      delivery = transfer_submit;
    }
    if (delivery != 0 && (delivery > newest_delivery || (delivery == newest_delivery && submitted > newest_prefix))) {
      newest = record.get();
      newest_delivery = delivery;
      newest_prefix = submitted;
    }
  }
  if (newest != nullptr) {
    if (exact_view != nullptr) {
      *exact_view = true;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    ++dev_mixed_association.exact;
#endif
    return newest;
  }
  const PresentNativeRecording* unique = nullptr;
  uint64_t last_write = 0;
  for (const auto& record : slot.native_guides) {
    if (record->acquire != slot.acquire_id || record->mixed_configuration != configuration) continue;
    const auto submitted = record->proof->latest.load(std::memory_order_acquire);
    if (!submitted) continue;
    if (unique && !unique->SameOutput(*record)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++dev_mixed_association.competing;
#endif
      return nullptr;
    }
    // The most recent attempt must itself carry a complete NR prefix.
    if (submitted > last_write) {
      unique = record.get();
      last_write = submitted;
    }
  }
  if (unique == nullptr || !unique->intermediate || !unique->sr_success || !unique->mixed_prefix
      || unique->mixed_prefix->configuration != configuration
      || unique->mixed_prefix->completed_passes != required_passes
      || unique->mixed_prefix->source_generation == 0 || unique->mixed_prefix->source_sequence == 0) {
#if defined(NR_NEXUS_DEV_CONTROL)
    ++dev_mixed_association.incomplete;
#endif
    return nullptr;
  }
  if (transfer_submit > last_write) {
#if defined(NR_NEXUS_DEV_CONTROL)
    ++dev_mixed_association.overwritten;
#endif
    return nullptr;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  ++dev_mixed_association.unique;
#endif
  return unique;
}

struct PresentNvofReceipt {
  temporal_backend::NvofOutcomeDx12 outcome;
  temporal_backend::NvofSettingsReceiptDx12 settings;
  uint64_t source_epoch = 0, source_sequence = 0;
  int64_t observed_ns = 0;
};

class VulkanMfg;

// ReShade associates private data with a real ICD object. Keep it off the
// game's HWND, which belongs to DXGI. Normally only a 1x1 identity is needed.
struct HiddenSwapchain {
  VkDevice device = VK_NULL_HANDLE;
  VkInstance instance = VK_NULL_HANDLE;
  HWND hwnd = nullptr;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkSwapchainKHR chain = VK_NULL_HANDLE;
  PFN_vkDestroySurfaceKHR destroy_surface = nullptr;
  PFN_vkDestroySwapchainKHR destroy_swapchain = nullptr;

  HiddenSwapchain() = default;
  HiddenSwapchain(const HiddenSwapchain&) = delete;
  HiddenSwapchain& operator=(const HiddenSwapchain&) = delete;

  ~HiddenSwapchain() {
    if (chain) destroy_swapchain(device, chain, nullptr);
    if (surface) destroy_surface(instance, surface, nullptr);
    if (hwnd) {
      if (GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
        DestroyWindow(hwnd);
      } else {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
      }
    }
  }

  VkResult Create(const vulkan_backend::Device& vk, HWND parent, const VkSwapchainCreateInfoKHR& request, bool recovery) {
    device = vk.device;
    instance = vk.instance;
    const auto create_surface = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vk.instance_proc(instance, "vkCreateWin32SurfaceKHR"));
    const auto capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
        vk.instance_proc(instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    destroy_surface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(vk.instance_proc(instance, "vkDestroySurfaceKHR"));
    const auto create = reinterpret_cast<PFN_vkCreateSwapchainKHR>(vk.device_proc(device, "vkCreateSwapchainKHR"));
    destroy_swapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(vk.device_proc(device, "vkDestroySwapchainKHR"));
    if (!create_surface || !destroy_surface || !capabilities || !create || !destroy_swapchain) return VK_ERROR_INITIALIZATION_FAILED;
    RECT bounds{};
    if (!GetWindowRect(parent, &bounds)) return VK_ERROR_SURFACE_LOST_KHR;
    const auto module = GetModuleHandleW(nullptr);
    const auto size = (recovery ? request.imageExtent : VkExtent2D{1, 1});
    hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
        bounds.left, bounds.top, size.width, size.height, nullptr, nullptr, module, nullptr);
    if (!hwnd) return VK_ERROR_INITIALIZATION_FAILED;
    const VkWin32SurfaceCreateInfoKHR win{.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
        .hinstance = module, .hwnd = hwnd};
    VkSurfaceKHR candidate = VK_NULL_HANDLE;
    if (const auto result = create_surface(instance, &win, nullptr, &candidate); result != VK_SUCCESS) return result;
    surface = candidate;
    VkSurfaceCapabilitiesKHR caps{};
    if (const auto result = capabilities(vk.physical, surface, &caps); result != VK_SUCCESS) return result;
    VkSwapchainCreateInfoKHR info{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = surface, .minImageCount = caps.minImageCount,
        .imageFormat = request.imageFormat, .imageColorSpace = request.imageColorSpace,
        .imageExtent = caps.currentExtent.width == UINT32_MAX ? caps.minImageExtent : caps.currentExtent,
        .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
    VkImageFormatListCreateInfo formats{};
    if (recovery) {
      if (caps.currentExtent.width != size.width || caps.currentExtent.height != size.height
          || (request.imageUsage & ~caps.supportedUsageFlags) || request.imageArrayLayers > caps.maxImageArrayLayers
          || (request.flags & ~VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)
          || (caps.maxImageCount && request.minImageCount > caps.maxImageCount)) return VK_ERROR_INITIALIZATION_FAILED;
      // Match the game's images, but never reuse a present mode, full-screen
      // request, old chain or other state tied to the visible surface.
      info.flags = request.flags;
      info.minImageCount = (std::max)(request.minImageCount, caps.minImageCount);
      info.imageArrayLayers = request.imageArrayLayers;
      info.imageUsage = request.imageUsage;
      info.imageSharingMode = request.imageSharingMode;
      info.queueFamilyIndexCount = request.queueFamilyIndexCount;
      info.pQueueFamilyIndices = request.pQueueFamilyIndices;
      for (auto* node = static_cast<const VkBaseInStructure*>(request.pNext); node; node = node->pNext) {
        if (node->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) continue;
        formats = *reinterpret_cast<const VkImageFormatListCreateInfo*>(node);
        formats.pNext = nullptr;
        info.pNext = &formats;
        break;
      }
    }
    VkSwapchainKHR created = VK_NULL_HANDLE;
    // This private chain and its surface use matching internal allocation
    // callbacks on create and retirement, independent of the game's chain.
    const auto result = create(device, &info, nullptr, &created);
    if (result == VK_SUCCESS) {
      chain = created;
    }
    return result;
  }
};

struct PresentWindow {
  vulkan_backend::Device device;
  vulkan_backend::Window identity;
  std::unique_ptr<HiddenSwapchain> recovery;
  temporal_dxgi::StartupOutcome fg_startup = temporal_dxgi::StartupOutcome::UNKNOWN;
  VkExtent2D extent{};
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  VkImageUsageFlags usage = 0;
  std::shared_mutex calls;
  bool accepting = true;
  vulkan_backend::QueueReceipts work;
  vulkan_backend::PhysicalBinaryWait present_wait;
  std::vector<PresentSlot> images;
  PresentDepthSampler sr_depth;
  std::shared_mutex native_guides_mutex;
  struct LiteRecording {
    std::shared_ptr<GuideSubmitProof> proof;
    stage_plan::LiteExecution execution;
    VkImage destination = VK_NULL_HANDLE;
  };
  std::vector<LiteRecording> lite_recordings;
  std::optional<PresentNvofReceipt> nvof_receipt;
  temporal_backend::client::MotionUseReceipt nr_motion, fg_motion;
  std::optional<vulkan_backend::DepthUse> guide_depth;
  temporal_backend::AmdAnalysisUse amd_analysis;
  temporal_backend::MotionSourceDx12 motion_source = temporal_backend::MotionSourceDx12::UNAVAILABLE;
  std::optional<temporal_backend::ffx_pacing::Receipt> ffx_pacing;
  std::optional<temporal_backend::OutputLimitStatus> output_limit;
  output_framerate::PresenterCadence::Counter fg_submitted;
  output_framerate::AcceptedOutputRate fg_accepted_output;
  bool fg_accepted_output_owner = false;
  int64_t fg_accepted_output_bound_ns = 0;
  vulkan_backend::SdkPresentCounts fg_driver_counts{};
  bool mfg_live_rate = false;
  temporal_backend::dlss_mfg::LiveRateStatus mfg_rate{};
  std::mutex fg_sampler_stop_mutex;
  std::mutex fg_sampler_wait_mutex;
  std::condition_variable_any fg_sampler_wait;
  std::jthread fg_sampler;
  output_framerate::PresenterCadence::AcceptedMultiplicity fg_accepted;
  uint64_t last_driver_interpolations = 0;
  int64_t last_driver_interpolation_ns = 0;
  int64_t motion_observed_ns = 0;
  std::shared_ptr<temporal_backend::client::Module> module;
  vulkan_backend::SdkApi sdk;
  std::shared_ptr<ui::layer_view::FinalOutputVk> final_diagnostic;
  SetFfxOutputLimitVk set_output_limit = nullptr;
  void* proxy = nullptr;
  VulkanMfg* mfg = nullptr;  // Borrowed from proxy, owned by sdk.destroy.
  scene_feed::engine::Cache scene_engine;
  uint64_t engine_generation = 0;
  uint64_t acquisition_config = 0, acquisition_discovery = 0;
  HWND mfg_window = nullptr;  // Immutable after publication; only the actual application HWND.
  std::unique_ptr<vulkan_backend::InteropDevice> prepared_interop;
  std::unique_ptr<vulkan_backend::Estimator> estimator;
  bool estimator_has_nr_or_fg_reader = false;
  std::unique_ptr<vulkan_backend::Generator> generator;
  std::unique_ptr<NativeDlaaWindow> dlaa;
  PresentDlaaReceipt dlaa_receipt;
  GameSrOutput game_sr;
  int64_t game_sr_accepted_ns = 0;
  temporal_backend::AmdAnalysisUse dlaa_amd_analysis;
  int64_t dlaa_log_ns = 0;
  bool dlaa_reported_write = false;
  bool dlaa_revoked = false;  // Protected by calls.
  temporal::vulkan::DlaaDeviceAvailability dlaa_device = temporal::vulkan::DlaaDeviceAvailability::NOT_REQUESTED;
  VkQueueFlags dlaa_queue_flags = 0;
  bool dlaa_color = false;
  std::unique_ptr<PresentTexture> color, motion, depth, neutral_motion, plane_depth, confidence;
  PFN_vkCmdBlitImage packed_nr_blit = nullptr;
  vulkan_backend::Guides targets;
  // This key never crosses to NGX. The recorder only looks it up in the
  // existing per-feature bookkeeping; real Feature18 handles stay vendor-owned.
  const NVSDK_NGX_Handle* nr_key = reinterpret_cast<const NVSDK_NGX_Handle*>(this);
  temporal_guides::Sequence timeline;
  temporal_media::PresentationTiming media_timing;
  temporal_media::PresentationMoment media_last;
  uint64_t source_epoch = 0, acquisitions = 0, source_seq = 0, color_version = 0;
  uint64_t nr_submitted = 0, analyzed_sources = 0, media_missed = 0;
  uint64_t native_motion_read = 0, native_depth_read = 0, pre_effects_sources = 0;
  std::atomic_int64_t nr_last_submitted_ns{0};
  uint32_t nr_guide_mask = 0;
  ControlMaskDepthFrame control_mask_depth_frame;
  bool color_initialized = false;
  std::atomic_bool estimator_unavailable{false};
  bool generator_unavailable = false;
  bool nr_capable = false;
  bool nr_ready = false;
  float min_luminance = 0.f, max_luminance = 1000.f;

  VulkanOutput Output() const noexcept;
  bool CanPresentNr(VulkanOutput route) const noexcept { return nr_capable || (route.video && sr::video::Requested()); }
  bool CanPresentNr() const noexcept { return CanPresentNr(Output()); }

  // Device and output capabilities are immutable after publication. Session
  // revocation is checked separately under calls.
  bool SupportsPresentDlaa() const noexcept {
    constexpr VkQueueFlags queues = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    return module && dlaa_color
        && dlaa_device == temporal::vulkan::DlaaDeviceAvailability::READY
        && (dlaa_queue_flags & queues) == queues;
  }
  bool CanPresentDlaa() const noexcept { return SupportsPresentDlaa() && !dlaa_revoked; }

  void StopAcceptedOutputSampling() {
    // Device shutdown and swapchain replacement can both retire this reader.
    std::lock_guard stop(fg_sampler_stop_mutex);
    if (fg_sampler.joinable()) {
      fg_sampler.request_stop();
      fg_sampler.join();
    }
  }

  ~PresentWindow() {
    ForgetAttachmentDepthWindow(identity);
    StopAcceptedOutputSampling();
    if (proxy != nullptr) {
      sdk.destroy(proxy);
    }
    final_diagnostic.reset();
    generator.reset();
    estimator.reset();
    const auto free = reinterpret_cast<PFN_vkDestroySemaphore>(device.device_proc(device.device, "vkDestroySemaphore"));
    if (free != nullptr) {
      for (const auto& slot : images) {
        if (slot.gate != VK_NULL_HANDLE) {
          free(device.device, slot.gate, nullptr);
        }
        if (slot.host_gate != VK_NULL_HANDLE) {
          free(device.device, slot.host_gate, nullptr);
        }
        if (slot.delivered != VK_NULL_HANDLE) {
          free(device.device, slot.delivered, nullptr);
        }
      }
    }
    {
      const ngx_serial::Call turn;
      RuntimeLock lock(runtime_mutex);
      const auto found = features.find(nr_key);
      if (found != features.end()) {
        if (configuration_facts.source == nr_key) {
          ClearConfigurationFactsLocked();
        }
        FreeFeatureNr(&found->second);
        features.erase(found);
      }
    }
  }
};

struct PresentWindows {
  std::shared_mutex mutex;
  std::unordered_map<VkSwapchainKHR, std::shared_ptr<PresentWindow>> windows;
  std::unordered_map<VkQueue, reshade::api::command_queue*> queues;
  uint64_t next_generation = 0;
};
inline PresentWindows present_windows;

inline void StopPresentWindowAcceptedOutputSampling() {
  std::shared_lock lock(present_windows.mutex);
  for (const auto& [_, window] : present_windows.windows) {
    window->StopAcceptedOutputSampling();
  }
}
inline std::atomic_bool present_queue_events{false};

inline std::shared_ptr<PresentWindow> PresentWindowFor(VkDevice device, VkSwapchainKHR swapchain) {
  std::shared_lock lock(present_windows.mutex);
  const auto found = present_windows.windows.find(swapchain);
  if (found == present_windows.windows.end() || found->second->device.device != device) return nullptr;
  return found->second;
}

struct PresentOutputReceipt {
  output_framerate::OutputIdentity output_identity;
  bool scrgb = false;
  bool mfg = false;
  bool registered = false;
  bool independent_attached = false;
  bool companion_available = false;
  temporal_dxgi::StartupOutcome fg_startup = temporal_dxgi::StartupOutcome::UNKNOWN;
  bool generated_submitted = false;
  bool mfg_live_rate = false;
  std::optional<uint32_t> mfg_model;
  uint32_t mfg_submitted_rate = 0;
  uint32_t mfg_rejected_rate = 0;
  temporal_backend::dlss_mfg::LiveRateStatus mfg_rate{};
  temporal_backend::VfgStatusDxgi vfg_status;
  temporal_backend::VfgPacingDxgi vfg_pacing;
  PresentDlaaReceipt dlaa;
  double submitted_fps = 0.;
  std::optional<double> accepted_output_fps;
  output_framerate::OutputIdentity accepted_output_identity;
  bool accepted_output_owner = false;
  double accepted_multiplier = 0.;
  std::optional<temporal_backend::ffx_pacing::Receipt> ffx_pacing;
  std::optional<temporal_backend::OutputLimitStatus> output_limit;
  std::optional<int64_t> last_nr_submission_ns;
  std::optional<vulkan_backend::SdkPresentCounts> driver;
  std::optional<PresentNvofReceipt> nvof;
  // This describes the shared producer. Vulkan import and SDK reads settle separately.
  std::optional<vulkan_backend::DepthUse> guide_depth;
  std::optional<temporal_backend::MotionSourceDx12> nr_motion_source, fg_motion_source;
  temporal_backend::AmdAnalysisUse amd_analysis;
  temporal_backend::AmdAnalysisUse nr_amd_analysis, fg_amd_analysis, dlaa_amd_analysis;
  temporal_backend::MotionSourceDx12 motion_source = temporal_backend::MotionSourceDx12::UNAVAILABLE;
  // The optional diagnostic reason is owned by the active companion.
  std::shared_ptr<temporal_backend::client::Module> nvof_module;

  void ReadMfgDelivery(VulkanMfg& output, bool current_group, int64_t bound_ns) noexcept;
};

inline PresentOutputReceipt ReadPresentOutputReceipt(VkDevice device, VkImage image) {
  std::shared_lock lock(present_windows.mutex);
  for (const auto& [swapchain, window] : present_windows.windows) {
    if (window->device.device != device || !std::ranges::any_of(window->images,
            [image](const PresentSlot& slot) { return slot.image == image; })) continue;
    const auto output = window->Output();
    PresentOutputReceipt receipt{.output_identity = SceneOutput(window->identity),
        .scrgb = window->color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,
        .mfg = output.mfg, .registered = true, .independent_attached = output.fg,
        .companion_available = window->module != nullptr, .fg_startup = window->fg_startup};
    bool current_group = false;
    int64_t bound_ns = 0;
    if (const auto ns = window->nr_last_submitted_ns.load(std::memory_order_relaxed); ns != 0) {
      receipt.last_nr_submission_ns = ns;
    }
    {
      std::shared_lock source_lock(window->native_guides_mutex);
      const auto now = SteadyNowNs();
      receipt.nvof = window->nvof_receipt;
      receipt.guide_depth = window->guide_depth;
      const auto configuration = configuration_generation.load();
      receipt.nr_motion_source = window->nr_motion.Read(now, configuration);
      receipt.fg_motion_source = window->fg_motion.Read(now, configuration);
      if (receipt.nr_motion_source == temporal_backend::MotionSourceDx12::AMD_ESTIMATED) {
        receipt.nr_amd_analysis = window->nr_motion.amd_analysis;
      }
      if (receipt.fg_motion_source == temporal_backend::MotionSourceDx12::AMD_ESTIMATED) {
        receipt.fg_amd_analysis = window->fg_motion.amd_analysis;
      }
      receipt.dlaa = window->dlaa_receipt;
      if (window->game_sr_accepted_ns > receipt.dlaa.accepted_ns) {
        receipt.dlaa.accepted_ns = 0;
        receipt.dlaa.source_epoch = receipt.dlaa.source_sequence = 0;
        receipt.dlaa.experimental_jitter = false;
        receipt.dlaa.size = window->game_sr.size;
        receipt.dlaa.source = window->game_sr.source;
        receipt.dlaa.game_mode = window->game_sr.game_mode;
        receipt.dlaa.sr_token = window->game_sr.sr_token;
        receipt.dlaa.original_sdk = window->game_sr.original_sdk;
        receipt.dlaa.upstream_ns = window->game_sr_accepted_ns;
      }
      if (receipt.dlaa.accepted_ns > 0 && now >= receipt.dlaa.accepted_ns
          && now - receipt.dlaa.accepted_ns <= 750'000'000) {
        receipt.dlaa_amd_analysis = window->dlaa_amd_analysis;
      }
      if (receipt.dlaa.status.reason == nullptr && receipt.dlaa.accepted_ns == 0
          && window->dlaa_device == temporal::vulkan::DlaaDeviceAvailability::NOT_REQUESTED) {
        receipt.dlaa.status = {.result = native_dlaa::ResultVk::UNSUPPORTED,
                               .reason = "vulkan_dlaa_device_restart_required"};
      }
      receipt.ffx_pacing = window->ffx_pacing;
      receipt.mfg_live_rate = window->mfg_live_rate;
      receipt.mfg_rate = window->mfg_rate;
      receipt.mfg_submitted_rate = receipt.mfg_rate.delivered;
      receipt.mfg_rejected_rate = receipt.mfg_rate.refused;
      receipt.submitted_fps = window->fg_submitted.Read(now);
      receipt.accepted_output_owner = window->fg_accepted_output_owner;
      bound_ns = window->fg_accepted_output_bound_ns;
      if (receipt.accepted_output_owner) {
        receipt.accepted_output_fps = window->fg_accepted_output.Read(now);
        receipt.accepted_output_identity = receipt.output_identity;
      }
      receipt.output_limit = window->output_limit;
      if (receipt.output_limit && receipt.output_limit->owner == temporal_backend::PacingOwner::NEXUS) {
        receipt.output_limit->accepted_fps = static_cast<float>(receipt.accepted_output_fps.value_or(0.));
      }
      if (window->fg_driver_counts.base != 0 || window->fg_driver_counts.generated != 0
          || window->fg_driver_counts.native_result < VK_SUCCESS) {
        receipt.driver = window->fg_driver_counts;
      }
      receipt.accepted_multiplier = window->fg_accepted.Read(now);
      const auto last_group = window->fg_accepted.latest_ns;
      current_group = receipt.accepted_output_owner && last_group > 0 && now >= last_group
          && now - last_group <= output_framerate::PresenterCadence::STALE_NS;
      receipt.generated_submitted = window->last_driver_interpolation_ns > 0
          && now >= window->last_driver_interpolation_ns
          && now - window->last_driver_interpolation_ns <= output_framerate::PresenterCadence::STALE_NS;
      if (window->motion_observed_ns != 0 && now >= window->motion_observed_ns
          && now - window->motion_observed_ns < 1'000'000'000) {
        receipt.motion_source = window->motion_source;
        receipt.amd_analysis = window->amd_analysis;
      }
      if (receipt.nvof.has_value()) {
        receipt.nvof_module = window->module;
      }
    }
    if (receipt.mfg) receipt.ReadMfgDelivery(*window->mfg, current_group, bound_ns);
    return receipt;
  }
  return {};
}

inline void OnInitPresentQueue(reshade::api::command_queue* queue) {
  if (queue == nullptr || queue->get_device()->get_api() != reshade::api::device_api::vulkan) return;
  std::unique_lock lock(present_windows.mutex);
  present_windows.queues[reinterpret_cast<VkQueue>(queue->get_native())] = queue;
}

inline void OnDestroyPresentQueue(reshade::api::command_queue* queue) {
  if (queue == nullptr || queue->get_device()->get_api() != reshade::api::device_api::vulkan) return;
  std::unique_lock lock(present_windows.mutex);
  present_windows.queues.erase(reinterpret_cast<VkQueue>(queue->get_native()));
}

inline void RetireNativeDlaaWindows(VkDevice device) {
  std::vector<std::shared_ptr<PresentWindow>> windows;
  {
    std::shared_lock lock(present_windows.mutex);
    for (const auto& [_, window] : present_windows.windows) {
      if (device == VK_NULL_HANDLE || window->device.device == device) {
        windows.push_back(window);
      }
    }
  }
  for (const auto& window : windows) {
    std::unique_lock calls(window->calls);
    if (!window->accepting) continue;
    if (window->dlaa != nullptr) {
      if (window->dlaa->Retire(true)) {
        window->dlaa.reset();
      } else {
        // This game session is about to be invalidated. Isolate an unretired
        // recording instead of making its GPU or SDK ownership reusable.
        window->dlaa.release();
        window->dlaa_revoked = true;
      }
    }
    {
      std::unique_lock status(window->native_guides_mutex);
      window->dlaa_receipt = {};
      window->dlaa_amd_analysis = {};
      if (window->dlaa_revoked) {
        window->dlaa_receipt.status = {.result = native_dlaa::ResultVk::FAILED,
                                       .reason = "vulkan_dlaa_previous_session_unretired"};
      }
    }
  }
}

inline void RetirePresentWindows(VkDevice device, VkSwapchainKHR swapchain = VK_NULL_HANDLE) {
  std::vector<std::shared_ptr<PresentWindow>> retired;
  {
    std::unique_lock lock(present_windows.mutex);
    for (auto it = present_windows.windows.begin(); it != present_windows.windows.end();) {
      auto& [native, window] = *it;
      if ((device != VK_NULL_HANDLE && window->device.device != device)
          || (swapchain != VK_NULL_HANDLE && native != swapchain)) {
        ++it;
        continue;
      }
      retired.push_back(std::move(window));
      it = present_windows.windows.erase(it);
    }
    temporal_vulkan_present_ready.store(std::ranges::any_of(present_windows.windows,
        [](const auto& entry) {
          const auto& [_, window] = entry;
          return window->CanPresentNr();
        }), std::memory_order_relaxed);
  }
  for (const auto& window : retired) {
    std::unique_lock calls(window->calls);
    window->accepting = false;
    scene_feed::Forget(SceneOutput(window->identity));
    window->StopAcceptedOutputSampling();
    window->work.Wait();
    if (window->dlaa != nullptr) {
      if (window->dlaa->Retire(true)) {
        window->dlaa.reset();
      } else {
        // A lost device or SDK release failure has no executable fallback.
        // Do not call its dispatch or recycle unresolved command storage after driver destruction.
        window->dlaa.release();
      }
    }
    {
      std::unique_lock image_lock(replacement_images.mutex);
      for (const auto& slot : window->images) {
        replacement_images.images.erase(slot.image);
      }
      replacement_images.active.store(!replacement_images.images.empty(), std::memory_order_relaxed);
    }
    if (window->proxy != nullptr || window->analyzed_sources != 0) {
      vulkan_backend::SdkPresentCounts frames{};
      if (window->proxy != nullptr && window->sdk.wait(window->proxy)) {
        window->sdk.counts(window->proxy, &frames);
      }
      Log(reshade::log::level::info, "Vulkan Present retired: source=" + std::to_string(window->source_seq)
          + " analyzed=" + std::to_string(window->analyzed_sources)
          + " nr_write_submitted=" + std::to_string(window->nr_submitted)
          + " driver_base=" + std::to_string(frames.base) + " driver_generated=" + std::to_string(frames.generated)
          + " media_missed=" + std::to_string(window->media_missed)
          + " last_driver_result=" + std::to_string(frames.native_result)
          + " native_motion_nr=" + std::to_string(window->native_motion_read)
          + " native_depth_nr=" + std::to_string(window->native_depth_read)
          + " pre_effects_source=" + std::to_string(window->pre_effects_sources));
    }
    if (window->proxy != nullptr) {
      window->sdk.destroy(window->proxy);
      window->proxy = nullptr;
      window->mfg = nullptr;
      window->final_diagnostic.reset();
    }
    window->recovery.reset();
  }
}

inline scene_feed::Demand RequestedAttachmentDepth() noexcept {
  return {.nr = WantsPresentNrGuides(),
          .sr = EffectiveNativeDlaaEnabled(), .fg = VulkanFgGuidesRequested()};
}

// Defined below VulkanMfg because the output owner exposes its input route.
inline scene_feed::Demand AttachmentDepthConsumers(const PresentWindow& window, const PresentSlot& slot,
                                                    scene_feed::Demand requested, VulkanOutput route) noexcept;

inline scene_feed::Demand AttachmentDepthConsumers(const PresentWindow& window, const PresentSlot& slot,
                                                    scene_feed::Demand requested) noexcept {
  return AttachmentDepthConsumers(window, slot, requested, window.Output());
}

#include "vk_present_native.hpp"
#include "vk_attachment_snapshot.hpp"

// A successful SR can consume an edited private color before acquisition.
// Only the matching output and an actual queue submission can veto fallback.
inline void RecordLiteRenderVk(const PresentSrTarget& target, VkCommandBuffer commands) {
  auto& window = *target.owner;
  std::shared_lock calls(window.calls);
  if (!window.accepting) return;
  std::unique_lock lock(window.native_guides_mutex);
  // A later acquisition may be presented first. Keep this submission with
  // the same image as its guide reader whenever the image is known.
  const auto* slot = target.slot ? target.slot : UniqueSrAcquisition(window);
  const auto destination = slot ? slot->image : VK_NULL_HANDLE;
  auto& records = window.lite_recordings;
  const auto reusable = std::ranges::find_if(records, [&](const auto& item) {
    return item.destination == destination && item.proof->recording_ended.load(std::memory_order_acquire);
  });
  if (reusable != records.end()) {
    // Retiring a command buffer can precede Present. Keep the last successful
    // submission and its observation together until this output consumes it.
    reusable->proof->recording_ended.store(false, std::memory_order_release);
    guide_submissions.Register(commands, reusable->proof);
    return;
  }
  auto proof = std::make_shared<GuideSubmitProof>();
  proof->expected = window.device.game_queue;
  guide_submissions.Register(commands, proof);
  records.push_back({.proof = std::move(proof), .destination = destination});
}

// Caller holds native_guides_mutex. A manual or disabled Present also
// closes its image's submitted Before SR work, without taking a Lite attempt.
// Unsubmitted recordings and later replays keep their original queue proofs.
inline bool ObserveLiteRenderVk(PresentWindow& window, const PresentSlot& slot) {
  bool pending = false;
  for (auto& item : window.lite_recordings) {
    if (item.destination && item.destination != slot.image) continue;
    pending |= item.execution.Pending(item.proof->latest.load(std::memory_order_acquire));
  }
  return pending;
}

inline void CloseLiteIntervalVk(PresentWindow& window, const PresentSlot& slot) {
  if (slot.acquire_id && slot.presented_acquire != slot.acquire_id && slot.lite_acquire != slot.acquire_id) {
    ObserveLiteRenderVk(window, slot);
  }
}

inline bool TakeLitePresentVk(PresentWindow& window, PresentSlot& slot) {
  std::unique_lock lock(window.native_guides_mutex);
  if (!slot.acquire_id || slot.presented_acquire == slot.acquire_id || slot.lite_acquire == slot.acquire_id) return false;
  slot.lite_acquire = slot.acquire_id;
  return !ObserveLiteRenderVk(window, slot);
}

inline bool RecordPresentNr(PresentWindow* window, reshade::api::command_queue* queue,
    const vulkan_backend::Source& source, const vulkan_backend::EstimateReceipt& receipt, const stage_plan::Plan& plan,
    bool prefer_flow, bool before_host_flush,
    std::shared_ptr<look::ColorDelivery>* output_look_delivery, uint64_t expected_configuration = 0) {
  using namespace reshade::api;
  using scene_feed::Source;
  using MotionSource = temporal_backend::MotionSourceDx12;
  // A D3D12 producer can succeed without returning a readable Vulkan field.
  // Select on the import receipt, leaving any independent FG/SR reads intact.
  auto guides = receipt.guides;
  const bool current = receipt.guides_submitted && source.source_epoch && source.source_sequence
      && guides.source_epoch == source.source_epoch && guides.source_sequence == source.source_sequence
      && guides.extent.width == source.extent.width && guides.extent.height == source.extent.height;
  const bool motion_ready = current && guides.motion_ready && guides.motion && guides.motion_view
      && guides.motion_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
      && (receipt.native_motion || receipt.Motion() == Source::RECONSTRUCTED)
          == (receipt.motion_source == MotionSource::NATIVE);
  const bool depth_ready = current && guides.depth_ready && guides.depth && guides.depth_view
      && guides.depth_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const auto motion_source = (motion_ready ? receipt.Motion() : Source::NONE);
  const auto depth_source = (depth_ready ? SceneDepth(receipt.depth) : Source::NONE);
  const auto selected = scene_feed::Select(scene_feed::Consumer::NR, motion_source, depth_source, prefer_flow);
  guides.motion_ready = motion_ready && selected.motion == motion_source && motion_source != Source::NONE;
  guides.depth_ready = depth_ready && selected.depth == depth_source && depth_source != Source::NONE;
  auto* command = queue->get_immediate_command_list();
  if (command == nullptr) return false;
  auto* device = command->get_device();
  if (window->color == nullptr) {
    auto view_format = PresentViewFormat(source.format);
    if (view_format == format::unknown) return false;
    if (view_format == format::b10g10r10a2_unorm
        && !device->check_format_support(view_format, resource_usage::unordered_access)) {
      // The same private NR image can serve as a typed RGB10 target when
      // the application format is displayable but cannot be a storage image.
      const auto blit = vulkan_backend::PackedColorBlit(window->device, true);
      if (!blit || !vulkan_backend::PackedColorBlit(window->device, false)) return false;
      window->packed_nr_blit = blit;
      view_format = format::r10g10b10a2_unorm;
    }
    window->color = std::make_unique<PresentTexture>(device, source.extent, view_format, true);
  }
  const auto buffer = reinterpret_cast<VkCommandBuffer>(command->get_native());
  const uint32_t guide_mask = (guides.motion_ready ? (receipt.native_motion ? 4u : 1u) : 0u)
      | (guides.depth_ready ? (scene_feed::Native(selected.depth) ? 8u : 2u) : 0u);
  constexpr uint32_t motion_mask = 1u | 4u;
  const bool reset = source.reset || window->nr_guide_mask != guide_mask;
  guides.extent = source.extent;
  if (!guides.motion_ready || !guides.depth_ready) {
    const auto clear = reinterpret_cast<PFN_vkCmdClearColorImage>(
        window->device.device_proc(window->device.device, "vkCmdClearColorImage"));
    if (clear == nullptr) return false;
    const auto constant_guide = [&](std::unique_ptr<PresentTexture>* field, format pixel_format, float value) {
      if (*field != nullptr) return field->get();
      *field = std::make_unique<PresentTexture>(device, source.extent, pixel_format, false);
      const auto image = (*field)->image;
      const VkClearColorValue color{.float32 = {value, 0.f, 0.f, 0.f}};
      const VkImageSubresourceRange range{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
      command->barrier(image, resource_usage::undefined, resource_usage::copy_dest);
      clear(buffer, reinterpret_cast<VkImage>(image.handle), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
      command->barrier(image, resource_usage::copy_dest, resource_usage::shader_resource);
      return field->get();
    };
    if (!guides.motion_ready) {
      const auto* motion = constant_guide(&window->neutral_motion, format::r16g16_float, 0.f);
      guides.motion = reinterpret_cast<VkImage>(motion->image.handle);
      guides.motion_view = reinterpret_cast<VkImageView>(motion->view.handle);
    }
    if (!guides.depth_ready) {
      const auto* depth = constant_guide(&window->plane_depth, format::r16_float, 0.5f);
      guides.depth = reinterpret_cast<VkImage>(depth->image.handle);
      guides.depth_view = reinterpret_cast<VkImageView>(depth->view.handle);
    }
  }
  const auto native_image = resource{reinterpret_cast<uint64_t>(source.color)};
  // The host keeps its current back buffer in color-attachment layout between
  // techniques, including a proxy image that normally returns in shader-read.
  const auto read = (source.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ? resource_usage::render_target
      : source.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ? resource_usage::shader_resource : resource_usage::present);
  const resource target = window->color->image;
  const resource images[]{native_image, target};
  const resource_usage before[]{read, window->color_initialized ? resource_usage::unordered_access : resource_usage::undefined};
  const resource_usage copied[]{resource_usage::copy_source, resource_usage::copy_dest};
  const resource_usage input[]{read, resource_usage::unordered_access};
  const auto copy_color = [&](resource from, resource to) {
    if (window->packed_nr_blit) {
      vulkan_backend::BlitPackedColor(window->packed_nr_blit, buffer,
          reinterpret_cast<VkImage>(from.handle), reinterpret_cast<VkImage>(to.handle), source.extent);
    } else {
      command->copy_texture_region(from, 0, nullptr, to, 0, nullptr);
    }
  };
  command->barrier(2, images, before, copied);
  copy_color(native_image, target);
  command->barrier(2, images, copied, input);
  window->color_initialized = true;

  {
    RuntimeLock lock(runtime_mutex);
    if (!features.contains(window->nr_key)) {
      Feature item;
      item.id = kFeatureDlss;
      item.device = command->get_device();
      item.create_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
      if (!PresentSdrColor(window->color_space)) {
        item.create_flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
      }
      item.ngx.source_generation = ++source_generation;
      item.ngx.declared_output_width = source.extent.width;
      item.ngx.declared_output_height = source.extent.height;
      features.emplace(window->nr_key, std::move(item));
    }
  }
  const auto source_format = (window->packed_nr_blit ? VK_FORMAT_A2B10G10R10_UNORM_PACK32
      : source.format == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM
      : source.format == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : source.format);
  auto output = ImageResource(window->color->view, target, source.extent.width, source.extent.height, true, source_format);
  auto motion = ImageResource({reinterpret_cast<uint64_t>(guides.motion_view)}, {reinterpret_cast<uint64_t>(guides.motion)},
      guides.extent.width, guides.extent.height, false, VK_FORMAT_R16G16_SFLOAT);
  auto depth = ImageResource({reinterpret_cast<uint64_t>(guides.depth_view)}, {reinterpret_cast<uint64_t>(guides.depth)},
      guides.extent.width, guides.extent.height, false, VK_FORMAT_R16_SFLOAT);
  bridge::OwnedParameters parameters;
  parameters.Set(NVSDK_NGX_Parameter_Output, static_cast<void*>(&output));
  parameters.Set(NVSDK_NGX_Parameter_MotionVectors, static_cast<void*>(&motion));
  parameters.Set(NVSDK_NGX_Parameter_Depth, static_cast<void*>(&depth));
  parameters.Set(NVSDK_NGX_Parameter_Width, guides.extent.width);
  parameters.Set(NVSDK_NGX_Parameter_Height, guides.extent.height);
  parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, static_cast<float>(guides.extent.width));
  parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, static_cast<float>(guides.extent.height));
  parameters.Set(NVSDK_NGX_Parameter_Reset, static_cast<int>(reset));
  capability::Input capability{
      .api = capability::Api::VULKAN, .backend = capability::Backend::NATIVE, .plan = plan,
      .main_resolution = {.follow_input = nr_follow_input_res.load(), .scale = nr_resolution_scale.load()},
      .mode = capability::GeometryMode::EXECUTION, .vulkan_present_route = true};
  capability.main_resolution = stage_plan::StageResolution(plan, capability.main_resolution);
  for (uint32_t pass = 1; pass < plan.pass_count; ++pass) {
    capability.resolutions[pass - 1] = {.mode = pass_resolution_mode[pass - 1].load(),
                                          .scale = pass_resolution_scale[pass - 1].load()};
  }
  const bool estimated_visibility = (guide_mask & 1u) != 0 && guides.confidence != VK_NULL_HANDLE
                                    && guides.confidence_view != VK_NULL_HANDLE;
  const auto mask_depth = (scene_feed::Native(selected.depth) ? PresentGuideEvidence::Depth::NATIVE
      : PresentGuideEvidence::Depth::UNAVAILABLE);
  ControlMaskDepthFrame mask_depth_frame;
  bool evaluated_model = false;
  std::shared_ptr<look::ColorDelivery> look_delivery;
  auto look_source = window->timeline.pair.current;
  look_source.discontinuity |= reset;
  auto look_origin = look::AccumulationMotion::NONE;
  if (guides.motion_ready && look_source.source.sequence == source.source_sequence) {
    if (receipt.native_motion) look_origin = look::AccumulationMotion::NATIVE;
    else if (receipt.motion_source == MotionSource::AMD_ESTIMATED) look_origin = look::AccumulationMotion::AMD;
    else if (receipt.motion_source == MotionSource::NV_ESTIMATED) look_origin = look::AccumulationMotion::NVIDIA;
  }
  const auto result = ProcessNr(buffer, window->nr_key, &parameters, capability, command, {
      .color_space = window->color_space,
      .visibility = (estimated_visibility ? resource_view{reinterpret_cast<uint64_t>(guides.confidence_view)} : resource_view{}),
      .width = guides.extent.width, .height = guides.extent.height, .depth = mask_depth, .inputs = selected,
      .depth_frame = mask_depth_frame, .accepted_depth_frame = window->control_mask_depth_frame,
      .look_source = look_source, .look_queue = source.queue, .look_motion = guides.motion,
      .look_origin = look_origin, .look_delivery = &look_delivery,
      .diagnostic_epoch = source.source_epoch, .diagnostic_sequence = source.source_sequence}, &evaluated_model, nullptr,
      expected_configuration);
  if (result == NrDeclineReason::kCount) {
    const resource_usage write_back[]{resource_usage::copy_dest, resource_usage::copy_source};
    command->barrier(2, images, input, write_back);
    copy_color(target, native_image);
    command->barrier(2, images, write_back, input);
    if (before_host_flush) {
      // The ReShade input binary was signaled before our NR write. The
      // host's first real consumer can be a transfer rather than a shader.
      const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(
          window->device.device_proc(window->device.device, "vkCmdPipelineBarrier"));
      const VkImageMemoryBarrier handoff{
          .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
          .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
          .oldLayout = source.layout, .newLayout = source.layout,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = source.color, .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
      if (barrier != nullptr) {
        barrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
            0, nullptr, 0, nullptr, 1, &handoff);
      }
    }
  }
  PresentSubmitProof proof{.commands = buffer, .queue = source.queue};
  auto* previous = std::exchange(present_submit_proof, &proof);
  queue->flush_immediate_command_list();
  present_submit_proof = previous;
  if (proof.accepted && ui::layer_view::Wanted(ui::layer_view::Reader::NR)) {
    RuntimeLock lock(runtime_mutex);
    if (const auto found = features.find(window->nr_key); found != features.end()) {
      const auto status = reinterpret_cast<PFN_vkGetFenceStatus>(
          window->device.device_proc(window->device.device, "vkGetFenceStatus"));
      found->second.layer_view.SubmittedImmediate(command, reinterpret_cast<uintptr_t>(source.queue),
          reinterpret_cast<uintptr_t>(buffer), window->device.device, proof.fence, status);
    }
  }
  if (result == NrDeclineReason::kCount && proof.accepted) {
    if (output_look_delivery != nullptr) *output_look_delivery = std::move(look_delivery);
    ++window->nr_submitted;
#if defined(NR_NEXUS_DEV_CONTROL)
    ++dev_present_submitted;
#endif
    window->native_motion_read += evaluated_model && (guide_mask & 4u) != 0;
    window->native_depth_read += evaluated_model && (guide_mask & 8u) != 0;
    const auto now = SteadyNowNs();
    window->nr_last_submitted_ns.store(now, std::memory_order_relaxed);
    std::optional<MotionSource> consumed = MotionSource::UNAVAILABLE;
    if (evaluated_model) {
      if ((guide_mask & motion_mask) != 0) {
        consumed = receipt.motion_source;
      }
      scene_feed::Record(SceneOutput(source.window), source.source_epoch, source.source_sequence, scene_feed::Consumer::NR,
          selected.motion, selected.depth);
    }
    {
      std::unique_lock lock(window->native_guides_mutex);
      window->nr_motion = {.source = consumed, .observed_ns = now, .configuration = configuration_generation.load(),
          .amd_analysis = (consumed == MotionSource::AMD_ESTIMATED ? receipt.amd_analysis : temporal_backend::AmdAnalysisUse{})};
    }
    submitted_injections.fetch_add(1, std::memory_order_relaxed);
    window->nr_guide_mask = guide_mask;
    window->control_mask_depth_frame = mask_depth_frame;
    if (!window->nr_ready) {
      window->nr_ready = true;
      Log(reshade::log::level::info, "Vulkan Present NR first write accepted by the actual graphics queue");
    }
    return true;
  }
  if (result != NrDeclineReason::kCount) {
    CountNrDecline(result);
  }
  return false;
}

inline ID3D12Device* UnwrapPresentInteropDevice(ID3D12Device* device) {
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  return device;
}

#include "vk_dlss_mfg.hpp"

inline VulkanOutput PresentWindow::Output() const noexcept {
  return (mfg != nullptr ? mfg->Output() : VulkanOutput{.fg = proxy != nullptr});
}

// Caller holds native_guides_mutex for this actual acquisition. A successful
// game SR excludes Present SR even when the game supplied no readable D.
inline scene_feed::Demand AttachmentDepthConsumers(const PresentWindow& window, const PresentSlot& slot,
                                                    scene_feed::Demand requested, VulkanOutput route) noexcept {
  // A VSR frontend owns the upscale. Its NR and FG readers can still use
  // the game's depth on application frames.
  requested.nr &= window.CanPresentNr(route);
  requested.sr = requested.sr && !route.video && window.CanPresentDlaa() && !HasSubmittedSr(slot);
  requested.fg &= route.fg && (!window.mfg || window.mfg->UsesGuides());
  return requested;
}

inline void PresentOutputReceipt::ReadMfgDelivery(VulkanMfg& output, bool current_group, int64_t bound_ns) noexcept {
  const auto delivery = output.LastDelivery();
  delivery.Apply(*this, current_group, bound_ns, SteadyNowNs());
  if (generated_submitted) { mfg_model = output.InstalledModel(); }
}

inline bool CreateTemporalSwapchain(void*, const vulkan_backend::Device* device,
    const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* allocations,
    VkSwapchainKHR* swapchain, VkResult* result) noexcept {
  if (device == nullptr || info == nullptr || swapchain == nullptr || device->device_proc == nullptr || !temporal_callbacks_active.load()) return false;
  bool created = false;
  std::shared_ptr<PresentWindow> window;
  try {
    window = std::make_shared<PresentWindow>();
    window->device = *device;
    window->work.device = window->present_wait.device = device->device;
    window->work.proc = window->present_wait.proc = device->device_proc;
    window->extent = info->imageExtent;
    window->format = info->imageFormat;
    window->color_space = info->imageColorSpace;
    auto adjusted = *info;
    const auto owner = NativeWsiDeviceFor(device->device);
    const auto offer = VideoExtentFor(*device, *info, owner);
    if (info->oldSwapchain != VK_NULL_HANDLE) {
      const auto old = PresentWindowFor(device->device, info->oldSwapchain);
      if (old) {
        std::unique_lock calls(old->calls);
        if (old->mfg) {
          old->StopAcceptedOutputSampling();
          old->mfg->Retire();
        }
        if (old->mfg || old->recovery) {
          adjusted.oldSwapchain = VK_NULL_HANDLE;
        }
      }
    }
    VkSurfaceCapabilitiesKHR surface{};
    const auto queried = NativeSurfaceCapabilities(*device, owner, info->surface, &surface);
    if (queried == VK_SUCCESS) {
      adjusted.imageUsage |= surface.supportedUsageFlags & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    } else if (offer != VideoExtentOffer::NONE) {
      *result = queried;
      return true;
    }
    // The HWND can shrink to a previously offered size. A matching native
    // request must then be usable even if this surface has left video mode.
    const bool offered = offer != VideoExtentOffer::NONE && NeedsVideoExtent(surface, info->imageExtent);
    if (offered && (!owner || !owner->wsi_covered)) {
      *result = VK_ERROR_INITIALIZATION_FAILED;
      return true;
    }
    window->usage = adjusted.imageUsage;
    temporal_backend::client::CompanionStatus companion;
    {
      std::shared_lock lock(temporal_backend::client::modules.mutex);
      window->module = temporal_backend::client::modules.current;
      companion = temporal_backend::client::modules.status;
    }
    if (owner != nullptr) {
      constexpr VkImageUsageFlags transfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      window->nr_capable = window->module != nullptr && NgxLoaderView().nr_ready && device->game_queue != VK_NULL_HANDLE
          && owner->dispatch.missing_nr_extensions.empty() && (window->usage & transfer) == transfer
          && PresentViewFormat(window->format) != reshade::api::format::unknown;
      window->dlaa_device = owner->dispatch.dlaa;
      window->dlaa_queue_flags = owner->dispatch.game_queue_flags;
      window->dlaa_color = info->imageArrayLayers == 1
          && (info->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) == 0
          && (window->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0
          && (window->usage & transfer) == transfer
          && PresentViewFormat(window->format) != reshade::api::format::unknown;
    }
    using Startup = temporal_dxgi::StartupOutcome;
    using Companion = temporal_backend::client::CompanionStatus;
    const auto output = RequestedVulkanOutput();
    auto startup = Startup::UNKNOWN;
    bool native_sdk = false;
    const auto desired = offered ? VideoInputExtent(surface.currentExtent, sr::video::RequestedVulkanInputPercent()) : info->imageExtent;
    const bool stale = offered && (offer == VideoExtentOffer::PREVIOUS || !output.video
        || desired.width != info->imageExtent.width || desired.height != info->imageExtent.height);
    if (stale) {
      startup = Startup::UNSUPPORTED;
    } else if (!output.fg && !output.video && !output.hdr) {
      startup = Startup::NOT_REQUESTED;
    } else if (window->module == nullptr && companion == Companion::MISSING_OR_INCOMPATIBLE) {
      startup = Startup::MISSING_COMPONENTS;
    } else if (window->module == nullptr && companion == Companion::LOAD_FAILED) {
      startup = Startup::FAILED;
    } else if (NrYieldsToForeign()) {
      startup = Startup::EXTERNAL_PENDING;
    } else if (window->module != nullptr &&
        (device->acquire_queue == VK_NULL_HANDLE || (!output.dxgi && device->present_queue == VK_NULL_HANDLE))) {
      startup = Startup::UNSUPPORTED;
    } else if (window->module != nullptr && output.dxgi) {
      const auto hwnd = SurfaceHwnd(device->instance, info->surface);
      startup = Startup::UNSUPPORTED;
      if (owner && hwnd && VulkanMfg::Supported(adjusted, *owner, output)) {
        try {
          auto candidate = std::make_unique<VulkanMfg>(*device, owner);
          startup = candidate->Create(adjusted, *window->module, hwnd, output);
          if (output.hdr && startup != Startup::UNKNOWN && candidate->DeviceRemoved()) {
            *result = VK_ERROR_DEVICE_LOST;
            return true;
          }
          if (offered && startup == Startup::UNKNOWN && !candidate->Output().video) {
            startup = Startup::UNSUPPORTED;
          }
          if (startup == Startup::UNKNOWN) {
            window->prepared_interop = candidate->GuideDevice();
            ui::layer_view::RegisterVkDx12Thumbnail(hwnd, *window->prepared_interop);
            window->mfg_live_rate = candidate->LiveRateEnabled();
            window->sdk = kVulkanMfgApi;
            window->mfg = candidate.release();
            window->proxy = window->mfg;
            if (window->mfg->Output().mfg) {
              // Some applications destroy the HWND without explicitly destroying
              // the Vulkan swapchain. Retain the normal Win32 lifetime boundary
              // while this device owns its private Streamline presenter.
              bool observed = false;
              if (const auto user32 = GetModuleHandleW(L"user32.dll"); user32 && fg::PinRuntimeCallback()) {
                InstallNativeWsiEntry("DestroyWindow", reinterpret_cast<void*>(GetProcAddress(user32, "DestroyWindow")), &observed);
              }
              if (observed) {
                window->mfg_window = hwnd;
              } else {
                Log(reshade::log::level::warning, "Vulkan MFG HWND retirement observer unavailable; explicit WSI destruction required");
              }
            }
            *swapchain = window->mfg->Identity();
            *result = VK_SUCCESS;
          }
        } catch (const std::exception& error) {
          startup = Startup::FAILED;
          Log(reshade::log::level::warning, error.what());
        }
      }
      // A failed physical upgrade cannot change Vulkan's advertised extent.
      // Negotiated VSR sizes use the normal withdrawal/requery path below.
      native_sdk = output.FsrBridge() && !window->proxy && !offered && device->present_queue != VK_NULL_HANDLE
          && startup != Startup::EXTERNAL_PENDING;
      Log(window->mfg ? reshade::log::level::info : reshade::log::level::warning,
          std::format("Vulkan {}: surface={} attached={} startup={} format={} flags={} sharing={} shared_texture_transfer={} video={} hdr_requested={} hdr={} native_retry={}",
              output.mfg ? "DLSS MFG" : output.fg ? "FSR" : output.video ? "VSR" : "HDR",
              hwnd != nullptr, window->mfg != nullptr, static_cast<unsigned>(startup),
              static_cast<int>(info->imageFormat), info->flags, static_cast<int>(info->imageSharingMode),
              window->mfg && window->mfg->UsesSharedColor(), window->Output().video, output.hdr, window->Output().hdr, native_sdk));
    } else if (window->module != nullptr) {
      native_sdk = true;
    }
    if (native_sdk) {
      startup = Startup::UNKNOWN;
      const auto query = reinterpret_cast<vulkan_backend::QuerySdkApi>(
          GetProcAddress(window->module->image, "NexusTemporalQueryVulkanSdk"));
      if (query == nullptr || !query(&window->sdk)) {
        startup = Startup::MISSING_COMPONENTS;
      } else {
        *result = window->sdk.create(device, &adjusted, allocations, &window->proxy, swapchain);
        if (*result == VK_ERROR_FEATURE_NOT_PRESENT || *result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
          startup = Startup::UNSUPPORTED;
        } else if (*result != VK_SUCCESS) {
          // The SDK may already have touched an old swapchain. Preserve the
          // actual Vulkan failure; do not create a second inconsistent chain.
          return true;
        }
        if (window->proxy != nullptr) {
          window->set_output_limit = reinterpret_cast<SetFfxOutputLimitVk>(
              GetProcAddress(window->module->image, "NexusTemporalSetFfxOutputLimitVk"));
          if (window->module->set_physical_diagnostic_vk) {
            const auto diagnostic_hwnd = SurfaceHwnd(device->instance, info->surface);
            window->final_diagnostic = ui::layer_view::AttachFinalVk(*device, *swapchain, diagnostic_hwnd,
                owner ? owner->set_loader_data : nullptr);
#if defined(NR_NEXUS_DEV_CONTROL)
            if (window->final_diagnostic) {
              Log(reshade::log::level::info, std::format("Layer View physical Vulkan registered chain={} HWND={} device={} loader_data={}",
                  reinterpret_cast<uintptr_t>(*swapchain), reinterpret_cast<uintptr_t>(diagnostic_hwnd),
                  reinterpret_cast<uintptr_t>(device->device), owner && owner->set_loader_data));
            }
#endif
            if (window->final_diagnostic) {
              window->module->set_physical_diagnostic_vk(&ui::layer_view::PHYSICAL_VK_OBSERVER);
            }
          }
        }
      }
    }
    if (output.fg) {
      window->fg_startup = startup;
    } else {
      const bool unsupported = independent_fg_enabled.load(std::memory_order_relaxed) != 0
          && (independent_fg_startup_engine.load(std::memory_order_acquire) == kNvidiaVfgEngine
              || fg::input::route.Selected() != fg::input::Source::NEXUS);
      window->fg_startup = (unsupported ? Startup::UNSUPPORTED : Startup::NOT_REQUESTED);
    }
    if (!window->proxy && offered) {
      // The application already sized its framebuffers to the negotiated
      // extent. A native Win32 swapchain of that size would be invalid on
      // this HWND. Give it matching images and request a fresh query at
      // Acquire, where VK_ERROR_OUT_OF_DATE_KHR is a legal result.
      HWND parent = nullptr;
      {
        std::lock_guard lock(context_mutex);
        auto* entry = FindSurfaceLocked(device->instance, info->surface);
        if (!entry || entry->physical != device->physical) {
          *result = VK_ERROR_INITIALIZATION_FAILED;
          return true;
        }
        if (entry->owner.lock() == owner) {
          // Reject only a repeated failed offer. A newly queried native size
          // may itself have become stale while the window was being resized.
          if (entry->withdrawn && entry->offered.width == info->imageExtent.width
              && entry->offered.height == info->imageExtent.height) {
            *result = VK_ERROR_INITIALIZATION_FAILED;
            return true;
          }
          if (!stale) {
            entry->withdrawn = true;
            entry->offered = info->imageExtent;
          }
        }
        parent = entry->window;
      }
      window->recovery = std::make_unique<HiddenSwapchain>();
      *result = window->recovery->Create(*device, parent, *info, true);
      Log(reshade::log::level::warning, std::format("Vulkan VSR withdrew logical extent, recovery={}", static_cast<int>(*result)));
      if (*result != VK_SUCCESS) return true;
      window->accepting = false;
      window->nr_capable = false;
      std::unique_lock lock(present_windows.mutex);
      window->identity = {.device = device->device, .native = window->recovery->chain, .generation = ++present_windows.next_generation};
      present_windows.windows.emplace(window->identity.native, window);
      *swapchain = window->identity.native;
      return true;
    }
    if (window->proxy == nullptr) {
      const auto create = reinterpret_cast<PFN_vkCreateSwapchainKHR>(device->device_proc(device->device, "vkCreateSwapchainKHR"));
      *result = create(device->device, &adjusted, allocations, swapchain);
      if (*result != VK_SUCCESS) return true;
    }
    created = true;
    uint32_t count = 0;
    const auto get_images = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(device->device_proc(device->device, "vkGetSwapchainImagesKHR"));
    const auto images = [&](uint32_t* size, VkImage* output) {
      if (window->proxy != nullptr) return window->sdk.images(window->proxy, size, output);
      return get_images(device->device, *swapchain, size, output);
    };
    if (images(&count, nullptr) == VK_SUCCESS && count != 0) {
      std::vector<VkImage> native_images(count);
      if (images(&count, native_images.data()) == VK_SUCCESS) {
        window->images.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
          window->images[i].image = native_images[i];
        }
      }
    }
    if (window->images.empty()) {
      if (window->proxy == nullptr) return true;
      *swapchain = VK_NULL_HANDLE;
      *result = VK_ERROR_INITIALIZATION_FAILED;
      return true;
    }
    const bool estimate_nr = TemporalGuideEstimationEnabled() && window->nr_capable && PresentNrRequested()
        && !NrYieldsToForeign();
    if (window->proxy != nullptr || estimate_nr || (window->dlaa_color && window->module != nullptr
        && window->dlaa_device == temporal::vulkan::DlaaDeviceAvailability::READY
        && EffectiveNativeDlaaEnabled() && !window->Output().video)) {
      try {
        // The real lower WSI create already runs outside ReShade's D3D12
        // wrapping path. Extension resources and model work remain lazy.
        if (!window->prepared_interop) {
          window->prepared_interop = std::make_unique<vulkan_backend::InteropDevice>(*device, UnwrapPresentInteropDevice);
        }
      } catch (const std::exception& error) {
        Log(reshade::log::level::warning, error.what());
      }
    }
    {
      std::unique_lock lock(present_windows.mutex);
      window->identity = {.device = device->device, .native = *swapchain, .generation = ++present_windows.next_generation};
      if (window->Output().fg && temporal_callbacks_active.load(std::memory_order_acquire)) {
        try {
          const bool guided_writer = window->mfg_live_rate && !window->mfg->UsesVfg();
          window->fg_sampler = std::jthread([owner = window.get(), guided_writer](std::stop_token done) {
            while (!done.stop_requested()) {
              // The SDK adapter returns only software counters maintained by
              // matching, successful native presents. No Vulkan calls/readback.
              vulkan_backend::SdkPresentCounts counts;
              const auto now = SteadyNowNs();
              owner->sdk.counts(owner->proxy, &counts);
              {
                std::unique_lock lock(owner->native_guides_mutex);
                // Guided MFG publishes these alongside its synchronous
                // Present result. An earlier sample must not overwrite it.
                if (!guided_writer) owner->fg_driver_counts = counts;
                if (owner->fg_accepted_output_owner && now > owner->fg_accepted_output_bound_ns) {
                  owner->fg_accepted_output.Observe(counts.base + counts.generated, now);
                }
              }
              std::unique_lock wait_lock(owner->fg_sampler_wait_mutex);
              owner->fg_sampler_wait.wait_for(wait_lock, done, std::chrono::milliseconds(40), [] { return false; });
            }
          });
        } catch (...) {
          // A monitor sampler failure must not change successful WSI creation.
        }
      }
      if (window->proxy != nullptr) {
        std::unique_lock image_lock(replacement_images.mutex);
        for (const auto& slot : window->images) {
          replacement_images.images.emplace(slot.image);
        }
        replacement_images.active.store(true, std::memory_order_relaxed);
      }
      present_windows.windows.emplace(*swapchain, window);
      if (window->CanPresentNr()) {
        temporal_vulkan_present_ready.store(true, std::memory_order_relaxed);
      }
    }
    return true;
  } catch (...) {
    if (!created) return false;
    if (window->proxy != nullptr) {
      std::unique_lock lock(replacement_images.mutex);
      for (const auto& slot : window->images) {
        replacement_images.images.erase(slot.image);
      }
      replacement_images.active.store(!replacement_images.images.empty(), std::memory_order_relaxed);
      *swapchain = VK_NULL_HANDLE;
      *result = VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    // A successful ordinary native create is still owned by the app. Do not
    // call the driver again just because optional Nexus bookkeeping failed.
    return true;
  }
}

// The calling queue owns this output. Retire only previously submitted
// work; do not consume waits or alter a raw application's Present.
inline void CollectDisabledVulkanDlaa(PresentWindow* window, VkQueue queue) {
  if (queue != window->device.game_queue) return;
  if (window->dlaa != nullptr) {
    window->dlaa->Reset();
    if (window->dlaa->Retire(false)) {
      window->dlaa.reset();
    }
  }
  if (window->dlaa == nullptr && window->estimator != nullptr && window->generator == nullptr
      && !window->estimator_has_nr_or_fg_reader && window->estimator->TransfersComplete()) {
    window->estimator.reset();
    window->targets = {};
    window->confidence.reset();
    window->motion.reset();
    window->depth.reset();
  }
}

inline const char* PresentDlaaBlock(PresentWindow& window, const PresentSlot& slot) {
  if (window.Output().video) return "vulkan_dlaa_video_owns_output";
  if (!sr::AllowPresentDlaa()) return "vulkan_sr_render_input_required";
  std::shared_lock lock(window.native_guides_mutex);
  if (HasSubmittedSr(slot)) return "vulkan_dlaa_upstream_sr";
  return nullptr;
}

struct PreparedPresent {
  struct NrRequest {
    stage_plan::Plan plan;
    bool prefer_flow = false;
    uint64_t configuration = 0, runtime_generation = 0;
    reshade::api::effect_technique marker{};
  };

  std::shared_ptr<look::ColorDelivery> look_delivery;
  vulkan_backend::Source source;
  vulkan_backend::EstimateReceipt guides;
  VkResult status = VK_SUCCESS;
  float frame_ms = 0.f;
  bool nr_edited = false, waits_consumed = false, nvof_requested = false, fg_requested = false;
  bool lite_video = false, raster_mixed = false;
  std::optional<PresentDlaaWrite> dlaa;
  std::optional<NrRequest> pending_nr;

  void RecordNr(PresentWindow* window, reshade::api::command_queue* queue,
      VkImageLayout layout, bool before_host_flush) {
    const auto request = *pending_nr;
    pending_nr.reset();
    // FG still consumes the original image in its final WSI layout. Only the
    // NR recorder borrows the intermediate layout at the selected technique.
    auto color = source;
    color.layout = layout;
    nr_edited = RecordPresentNr(window, queue, color, guides, request.plan,
        request.prefer_flow, before_host_flush, &look_delivery, request.configuration);
  }
};

inline ID3D12Resource* DecodeVelocityVk(std::shared_ptr<bridge::MotionAuditRing12<temporal_backend::RING_SIZE>>& audit, ID3D12Device* device,
                                        const temporal_backend::FrameDx12& frame, ID3D12Resource* velocity,
                                        const vulkan_backend::NativeGuides& native, uint64_t complete, uint64_t signal,
                                        temporal_backend::SparseMotionDx12* sparse,
                                        ID3D12Resource* other_motion, ID3D12Resource* other_depth,
                                        const temporal_backend::SceneMotionDx12* camera, bool& depth_flipped) noexcept try {
  if (!audit) audit = std::make_shared<bridge::MotionAuditRing12<temporal_backend::RING_SIZE>>();
  if (frame.reset || native.game_reset) audit->Discontinuity();
  const auto& size = velocity ? native.candidate.extent : native.depth.extent;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const auto view = [](ID3D12Resource* texture, const vulkan_backend::NativeGuidePlane& plane,
                       uint64_t key, bool reversed = false) {
    return bridge::AuditView12{.resource = texture, .key = key, .format = plane.format,
        .width = plane.extent.width, .height = plane.extent.height,
        .state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .reversed = reversed};
  };
  const bridge::MotionAlternates12 alternatives{
      .motion = view(other_motion, native.other_candidate, native.other_candidate_key),
      .depth = view(frame.native_depth, native.depth, native.depth.observed_depth, native.depth_inverted),
      .other_depth = view(other_depth, native.other_depth, native.other_depth.observed_depth, native.other_depth_inverted),
      .camera = camera};
  audit->SetReadingLayout({.route = scene_feed::ReadingLayout::Route::VULKAN, .depth = native.depth.format,
      .same_grid = native.depth.extent.width == size.width && native.depth.extent.height == size.height,
      .source_layout = (velocity && native.motion_layout != native.other_motion_layout ? native.motion_layout : 0)});
  // The color import keeps the whole swapchain image. Each attachment
  // snapshot has already moved its render area to the texture origin.
  audit->SetSourceView(DXGI_FORMAT_UNKNOWN, frame.visible_x, frame.visible_y,
                       frame.visible_width, frame.visible_height, false);
  auto* decoded = audit->Record(device, frame.commands, frame.color, velocity, velocity ? native.candidate_key : 0, frame.source_sequence,
                                frame.reset ? 0 : native.reference_sequence, frame.slot, complete, signal,
                                size.width, size.height, frame.color_state, read,
                                native.candidate.format, native.family, sparse, &alternatives);
  depth_flipped = audit->DepthRows(native.depth.observed_depth).flipped;
  return decoded;
} catch (...) {
  return nullptr;
}

inline PreparedPresent PrepareTemporalFrame(PresentWindow* window, VkQueue native_queue,
    reshade::api::command_queue* host_queue, const VkPresentInfoKHR& request,
    reshade::api::swapchain* effects_output = nullptr, bool dlaa_color_access = false) {
  using namespace reshade::api;
  PreparedPresent prepared;
  auto& slot = window->images[request.pImageIndices[0]];
  if (WatchCamera() && camera_vk::Owns(window->device.device) && native_queue == window->device.game_queue) {
    std::unique_lock lock(window->native_guides_mutex);
    if (slot.acquire_id != slot.presented_acquire && slot.camera_acquire != slot.acquire_id) {
      slot.camera_acquire = slot.acquire_id;
      auto* z = SubmittedAttachment(slot, false);
      const auto lens = [](const camera_vk::Frame& frame) {
        temporal_backend::SceneLensDx12 value{frame.lens[0], frame.lens[1], frame.turnKnown};
        if (frame.turnKnown) std::copy_n(frame.turn, 3, value.turn);
        return value;
      };
      bool camera_fed = false;
      // An original SDK can supply D but no usable M. A camera read is
      // optional; it never decides whether to publish the SDK's planes.
      for (const auto& sdk : slot.native_guides) {
        if (sdk->acquire != slot.acquire_id || !sdk->camera_call || !sdk->sr_success
            || !sdk->proof->latest.load(std::memory_order_acquire) || !sdk->SubmittedGuides().depth.buffer) continue;
        camera_fed = true;
        camera_vk::Frame frame{};
        if (camera_vk::Of(sdk->camera_call, frame)) {
          sdk->guides.depth.lens = lens(frame);
          if (frame.placed) sdk->guides.camera = bridge::vulkan_wsi::DepthProjection(frame, sdk->camera_origin, sdk->guides.depth.extent);
        }
      }
      if (camera_fed) {
        // CallSubmitted closed this frame at the upscaler. Closing it
        // again with no observed D discards the camera's previous view.
        camera_vk::Present(window->extent.width, window->extent.height, true);
      } else {
        camera_vk::PresentObserved(window->extent.width, window->extent.height,
                                   z ? z->camera_depth : VK_NULL_HANDLE, z ? z->camera_pass : 0);
      }
      camera_vk::Frame frame{};
      if (z && z->camera_call && camera_vk::Of(z->camera_call, frame)) {
        z->guides.depth.lens = lens(frame);
        if (frame.placed) z->guides.camera = bridge::vulkan_wsi::DepthProjection(frame, z->camera_origin, z->guides.depth.extent);
      }
    }
  }
  const bool before_effects = effects_output != nullptr;
  const auto configuration = configuration_generation.load(std::memory_order_relaxed);
  const bool active = temporal_callbacks_active.load(std::memory_order_acquire);
  const bool allow_estimation = TemporalGuideEstimationEnabled();
  const auto route = window->Output();
  const bool fg = active && route.fg
      && (route.mfg ? IndependentFgEnabledForEngine(kDlssMfgEngine) : VulkanFsrRequested());
  const bool fg_guides = fg && (!window->mfg || window->mfg->UsesGuides());
  stage_plan::Plan plan;
  {
    std::shared_lock lock(present_restore_configuration.mutex);
    plan = PresentNrPlan(fg);
  }
  const auto present_group = plan.At(stage_plan::Stage::PRESENT);
  const bool mixed_present = plan.valid && plan.mixed && present_group.count != 0;
  std::optional<vulkan_backend::NativeGuides> mixed_guides;
  bool exact_mixed_view = false;
  if (mixed_present) {
    std::shared_lock lock(window->native_guides_mutex);
    const auto* record = SubmittedMixedPrefix(slot, configuration, present_group.begin, &exact_mixed_view);
    if (record != nullptr) {
      mixed_guides = SubmittedOutputGuides(slot, *record);
      FillAttachmentDepth(slot, *mixed_guides);
    }
  }
  const bool video_nr = active && window->Output().video && video::OwnsNr();
  const bool nr_requested = active && (video_nr || window->nr_capable)
      && enabled.load(std::memory_order_relaxed) && !NrYieldsToForeign() && plan.valid && present_group.count != 0;
  const bool nr = nr_requested && (!mixed_present || mixed_guides.has_value())
      && (!stage_plan::UsesLitePresent(plan) || TakeLitePresentVk(*window, slot));
  const bool prefer_flow = PreferEstimatedMotion();
  if (nr_requested && mixed_present && !mixed_guides.has_value()) {
    CountNrDecline(NrDeclineReason::kStagePredecessorIncomplete);
  }
  const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(window->device.device_proc(window->device.device, "vkQueueSubmit"));
  const auto api = host_queue != nullptr ? host_queue->get_device() : nullptr;
  const bool dlaa_requested = active && PresentSrRequested();
  const auto* dlaa_block = dlaa_requested ? PresentDlaaBlock(*window, slot) : nullptr;
  const bool dlaa = dlaa_requested && !dlaa_block && before_effects && dlaa_color_access && !window->dlaa_revoked;
  if (dlaa_requested) {
    using Dlaa = temporal::vulkan::DlaaDeviceAvailability;
    using Result = native_dlaa::ResultVk;
    auto reason = "vulkan_dlaa_no_color_input";
    if (dlaa_block) {
      reason = dlaa_block;
    } else if (window->dlaa_revoked) {
      reason = "vulkan_dlaa_previous_session_unretired";
    } else if (window->dlaa_device == Dlaa::NOT_REQUESTED) {
      reason = "vulkan_dlaa_device_restart_required";
    } else if (window->dlaa_device == Dlaa::DISCOVERY_UNAVAILABLE) {
      reason = "vulkan_dlaa_feature1_discovery_unavailable";
    } else if (window->dlaa_device == Dlaa::UNAVAILABLE) {
      reason = "vulkan_dlaa_device_unavailable";
    } else if (window->module == nullptr) {
      reason = "vulkan_dlaa_estimator_unavailable";
    } else if (NrYieldsToForeign()) {
      reason = "vulkan_dlaa_foreign_color_owner";
    }
    prepared.dlaa = PresentDlaaWrite{.status = {.result = Result::UNSUPPORTED, .reason = reason}};
  }
  if (!dlaa_requested || dlaa_block) {
    CollectDisabledVulkanDlaa(window, native_queue);
  }
  const bool new_acquire = slot.acquire_id != 0 && slot.acquire_id != slot.presented_acquire;
  if (!dlaa && !nr && !fg && new_acquire) {
    // No consumer observed this base. A retained estimator must warm up
    // again after an upstream SR interval instead of pairing across it.
    window->timeline.Reset();
  }
  const bool transfer = (window->usage & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
      == (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  if ((nr || fg || dlaa) && new_acquire && transfer && window->module != nullptr && api != nullptr
      && native_queue == window->device.game_queue && slot.delivered != VK_NULL_HANDLE && submit != nullptr) {
    const auto output = SceneOutput(window->identity);
    const auto now = SteadyNowNs();
    const temporal_guides::Frame application{.output = output,
        .source = {.kind = present_frame_policy::SourceKind::APPLICATION, .source = output.swapchain,
            .generation = output.generation, .sequence = ++window->source_seq, .output_epoch = output.generation},
        .time = {.ticks = now}, .region = {.width = window->extent.width, .height = window->extent.height},
        .encoding = (window->color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT ? temporal_guides::Encoding::PQ
            : window->color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? temporal_guides::Encoding::SCRGB
            : temporal_guides::Encoding::SDR)};
    const auto resolved = temporal_media::registry.Resolve({reinterpret_cast<uintptr_t>(slot.image), 0}, application);
    // A repeated media frame has no new source to prepare, but still must
    // not advance the game attachment observer on successful delivery.
    prepared.source.media_identified = resolved.associated;
    if (window->timeline.Observe(resolved.frame) == temporal_guides::Observation::NEW_FRAME) {
      const auto& pair = window->timeline.pair;
      if (!pair.continuous) {
        ++window->source_epoch;
      }
      temporal_media::PresentationMoment media;
      int64_t middle_due = 0;
      if (resolved.associated) {
        LARGE_INTEGER clock{}, frequency{};
        if (QueryPerformanceCounter(&clock) && QueryPerformanceFrequency(&frequency)) {
          media = window->media_timing.Map(resolved, clock.QuadPart, frequency.QuadPart);
          if (pair.continuous && window->media_last.base_due_qpc > 0 && window->media_last.clock == media.clock
              && media.base_due_qpc > window->media_last.base_due_qpc) {
            middle_due = window->media_last.base_due_qpc + (media.base_due_qpc - window->media_last.base_due_qpc) / 2;
          }
        }
      } else {
        window->media_timing = {};
      }
      window->media_last = media;
      vulkan_backend::NativeGuides native;
      bool exact_view = false;
      const bool dlaa_source = dlaa && !resolved.associated;
      const auto& region = pair.current.region;
      const bool full_view = region.x == 0 && region.y == 0
          && region.width == window->extent.width && region.height == window->extent.height;
      if (full_view && mixed_guides.has_value() && nr && !resolved.associated) {
        native = *mixed_guides;
        exact_view = exact_mixed_view;
      } else if (full_view && !resolved.associated
          && (fg_guides || (!mixed_present && nr) || dlaa_source)) {
        std::shared_lock lock(window->native_guides_mutex);
        native = SubmittedPresentGuides(slot, exact_view);
      }
      if (!native.jitter_known && !native.jitter_mixed && full_view && !resolved.associated
          && (nr || fg_guides || dlaa_source) && raster_observing.load(std::memory_order_relaxed) && scene_feed::Enabled()) {
        const auto phase = PendingRaster(window->identity, slot.acquire_id);
        native.jitter_mixed = phase.draws.Mixed();
        if (phase.Known()) {
          const auto offset = phase.Uv();
          native.jitter_known = true;
          native.jitter_u = offset[0];
          native.jitter_v = offset[1];
        }
      }
      prepared.raster_mixed = native.jitter_mixed;
      std::shared_ptr<native_dlaa::RuntimeVk> dlaa_runtime;
      native_dlaa::StatusVk dlaa_status{.result = native_dlaa::ResultVk::BUSY, .reason = "official_sr_preparing"};
      if (dlaa_source) {
        dlaa_runtime = AcquireNativeDlaa(window->device.device, native_queue, &dlaa_status);
      } else if (dlaa) {
        prepared.dlaa = PresentDlaaWrite{.status = {.result = native_dlaa::ResultVk::UNSUPPORTED,
            .reason = "vulkan_dlaa_media_color_unavailable"}};
      }
      const bool dlaa_guides = dlaa_source
          && (dlaa_runtime != nullptr || dlaa_status.result == native_dlaa::ResultVk::BUSY);
      auto scene_frame = pair.current;
      scene_frame.discontinuity |= !pair.continuous || native.game_reset;
      native.reference_sequence = scene_frame.discontinuity ? 0 : pair.previous.source.sequence;
      const auto selection = native.Select(scene_frame, {
          .nr = nr, .sr = dlaa_guides, .fg = fg_guides, .allow_estimation = allow_estimation,
          .prefer_estimated_motion = prefer_flow, .sr_at_present = true}, exact_view);
      const bool nr_guides = (selection.nr_usable && (selection.native_motion || selection.native_depth || selection.estimate_motion))
          || (nr && native.candidate.buffer);
      if (window->engine_generation != scene_feed::Generation()) {
        if (window->estimator && window->estimator->velocity_audit) window->estimator->velocity_audit->Discontinuity();
        window->engine_generation = scene_feed::Generation();
        window->scene_engine.Reset();
      }
      if (native.candidate.buffer) {
        native.family = window->scene_engine.Get(reinterpret_cast<uintptr_t>(window->device.device), window->mfg_window).VerifiedFamily();
      }
      const bool need_guides = nr_guides || fg_guides || dlaa_guides;
      const auto& module = *window->module;
      const bool native_api = module.create_native_guides != nullptr && module.record_native_guides != nullptr;
      // A complete native pair needs only format adaptation. Keep an existing
      // flow context alive, and upgrade a cold native-only context on demand.
      const bool estimate = allow_estimation && (selection.estimate_motion || !selection.native_depth || !native_api);
      const auto amd_settings = RequestedAmdAnalysisSettings();
      const auto analysis_source = temporal_backend::AnalysisSourceExtent(window->extent.width, window->extent.height,
          pair.current.region.x, pair.current.region.y, pair.current.region.width, pair.current.region.height);
      const bool analysis_changed = estimate && need_guides && window->estimator != nullptr
          && window->estimator->SetAnalysisSettings(amd_settings, analysis_source);
      if (analysis_changed) {
        ++window->source_epoch;
      }
      scene_feed::Observe(scene_frame, window->source_epoch, selection, now);
      const bool can_create_guides = estimate || native_api;
      if (need_guides && can_create_guides && window->estimator == nullptr && !window->estimator_unavailable) {
        try {
          window->estimator = std::make_unique<vulkan_backend::Estimator>(window->device,
              vulkan_backend::EstimatorApi{.create = module.create, .record = module.record, .commit = module.commit,
                   .destroy = module.destroy, .stage_nvof = module.stage_nvof, .discard_nvof = module.discard_nvof,
                   .record_motion_source = module.record_motion_source, .stage_nvof_tuned = module.stage_nvof_tuned,
                   .stage_nvof_analysis = module.stage_nvof_analysis, .record_amd_flow = module.record_amd_flow,
                   .record_shared_guides = module.record_shared_guides,
                   .create_native_guides = module.create_native_guides, .record_native_guides = module.record_native_guides,
                   .record_scene_guides = module.record_scene_guides,
                   .record_scene_compose = module.record_scene_compose,
                   .record_scene_compose_options = module.record_scene_compose_options,
                   .submit_scene_compose = module.submit_scene_compose,
                   .read_generator_camera = module.read_generator_camera,
                   .decode = DecodeVelocityVk},
               native_queue, window->extent, window->format,
               temporal_backend::Shader{.data = __temporal_guides.data(), .size = __temporal_guides.size()}, module.assets.c_str(),
                std::move(window->prepared_interop), UnwrapPresentInteropDevice, amd_settings, analysis_source, estimate,
                window->mfg ? window->mfg->Queue() : nullptr);
        } catch (const std::exception& error) {
          window->estimator_unavailable = true;
          Log(reshade::log::level::warning, error.what());
        }
      }
      const auto time = pair.current.time.Seconds();
      const auto previous = pair.previous.time.Seconds();
      const float frame_ms = (pair.continuous && time && previous ? static_cast<float>((*time - *previous) * 1000.L) : 0.f);
      const vulkan_backend::Source source{.window = window->identity, .queue = native_queue,
          .color = slot.image, .layout = (window->proxy != nullptr ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR),
          .extent = window->extent, .format = window->format, .color_space = window->color_space,
          .source_epoch = window->source_epoch, .source_sequence = pair.current.source.sequence,
          .observed_ns = (time ? static_cast<int64_t>(*time * 1'000'000'000.L) : now), .reset = scene_frame.discontinuity || analysis_changed,
          .minimum_luminance = window->min_luminance, .maximum_luminance = window->max_luminance,
          .visible = {.offset = {static_cast<int32_t>(pair.current.region.x), static_cast<int32_t>(pair.current.region.y)},
              .extent = {pair.current.region.width, pair.current.region.height}},
          .media_base_due_qpc = media.base_due_qpc, .media_middle_due_qpc = middle_due,
          .media_clock = media.clock, .media_identified = resolved.associated};
      bool dlaa_ready = false, dlaa_warming = false;
      if (dlaa_source) {
        using native_dlaa::ResultVk;
        if (dlaa_runtime != nullptr) {
          const auto settings = sr::ReadSettings();
          const bool needs_replacement = window->dlaa != nullptr
              && window->dlaa->NeedsReplacement(dlaa_runtime, source.visible, settings);
          if (needs_replacement && window->dlaa->Retire(false)) {
            window->dlaa.reset();
          }
          if (window->dlaa == nullptr) {
            window->dlaa = std::make_unique<NativeDlaaWindow>(
                window->device, window->usage, window->dlaa_queue_flags, settings);
            dlaa_status = window->dlaa->Prepare(dlaa_runtime, api, source);
          } else if (!needs_replacement) {
            dlaa_status = window->dlaa->Prepare(dlaa_runtime, api, source);
          } else {
            dlaa_status = {.result = ResultVk::BUSY, .reason = "vulkan_dlaa_old_output_retiring"};
          }
        }
        prepared.dlaa = PresentDlaaWrite{.status = dlaa_status};
        if (dlaa_status.native == VK_ERROR_DEVICE_LOST) {
          prepared.status = VK_ERROR_DEVICE_LOST;
          return prepared;
        }
        dlaa_ready = dlaa_runtime != nullptr && dlaa_status.result == ResultVk::READY;
        dlaa_warming = dlaa_status.result == ResultVk::BUSY;
        if (dlaa_ready || dlaa_warming) {
          // Earlier add-ons may have queued valid draws in this same stock
          // immediate list. Their current color must precede our snapshot S.
          host_queue->flush_immediate_command_list();
        }
      }
      const bool want_depth = nr || fg_guides || dlaa_ready || dlaa_warming;
      const auto depth_policy = (want_depth ? std::optional{RequestedTemporalDepthPolicy()} : std::nullopt);
      vulkan_backend::EstimateReceipt receipt{.depth = {
          .policy = depth_policy.value_or(temporal_backend::DepthPolicy::FIXED_PLANE),
          .unavailable_reason = (want_depth ? "vulkan_depth_estimator_unavailable" : nullptr)}};
      const auto nvof = (selection.estimate_motion ? RequestedTemporalNvof() : temporal_backend::NvofOptionDx12{});
      if ((nr_guides || fg_guides || dlaa_ready || dlaa_warming) && window->estimator != nullptr) {
        // The video frontend and the estimator share a DIRECT queue. Only
        // consumers recording Vulkan commands need a round trip back to Vk.
        bool import_guides = (nr_guides && !video_nr) || dlaa_ready;
        if (import_guides && !window->motion) {
          try {
            auto motion = std::make_unique<PresentTexture>(api, window->extent, format::r16g16_float, false);
            window->depth = std::make_unique<PresentTexture>(api, window->extent, format::r16_float, false);
            window->motion = std::move(motion);
            window->targets = {
                .motion = reinterpret_cast<VkImage>(window->motion->image.handle),
                .motion_view = reinterpret_cast<VkImageView>(window->motion->view.handle),
                .depth = reinterpret_cast<VkImage>(window->depth->image.handle),
                .depth_view = reinterpret_cast<VkImageView>(window->depth->view.handle), .extent = window->extent};
          } catch (const std::exception&) {
            // Keep the DXGI readers and retry the Vulkan targets on demand.
            import_guides = false;
          }
        }
        const auto confidence_target = [](void* owner, vulkan_backend::Guides* target) noexcept {
          auto* output = static_cast<PresentWindow*>(owner);
          try {
            if (output->confidence == nullptr) {
              output->confidence = std::make_unique<PresentTexture>(
                  output->motion->device, output->extent, format::r16_float, false);
            }
            target->confidence = reinterpret_cast<VkImage>(output->confidence->image.handle);
            target->confidence_view = reinterpret_cast<VkImageView>(output->confidence->view.handle);
          } catch (const std::exception&) {
            // Optional visibility does not change the existing motion/depth path.
          }
        };
        // Transfer completion cannot prove that earlier shared NR/FG reads ended.
        window->estimator_has_nr_or_fg_reader |= nr || fg_guides;
        receipt = window->estimator->Record(source, window->targets, request, import_guides, &native,
            (nr || dlaa_ready) ? +confidence_target : nullptr, window, nvof,
            nullptr, amd_settings.refinement, depth_policy, want_depth, estimate);
      } else if (need_guides && nvof && window->estimator_unavailable) {
        receipt.nvof = {.result = temporal_backend::Result::UNSUPPORTED, .reason = "nvof_estimator_unavailable"};
      }
      if (window->estimator && window->estimator->velocity_audit) {
        auto& estimator = *window->estimator;
        auto& audit = *estimator.velocity_audit;
        bool review = receipt.audited_velocity || receipt.audited_depth;
        if (!review) {
          if (source.reset || native.game_reset || !scene_feed::Enabled()) {
            audit.Discontinuity();
          } else if (audit.HasPending()) {
            // A paused probe has no new capture or signal. Use only the
            // completed tail that this estimator successfully signaled.
            const auto completed = estimator.guides_ready->dx12->GetCompletedValue();
            if (completed != UINT64_MAX) review = audit.CollectPending(std::min(completed, estimator.next_value));
          }
        }
        if (review) {
          bridge::MotionFeedback feedback;
          audit.TakeFeedback(feedback);
          std::scoped_lock lock(attachment_depth_mutex);
          const auto found = attachment_depth_windows.find({window->identity.device, window->identity.generation});
          if (found != attachment_depth_windows.end()) {
            using Verdict = ::scene_feed::live_policy::AuditState;
            auto& attachments = found->second;
            attachments.census.Review(feedback);
            if (receipt.audited_velocity) attachments.MotionJudged(receipt.audited_velocity, audit.State());
            if (feedback.key) attachments.MotionJudged(feedback.key, Verdict::eRejected);
            if (feedback.other_rejected) attachments.MotionJudged(feedback.other_rejected, Verdict::eRejected);
            if (feedback.accepted_motion) attachments.MotionJudged(feedback.accepted_motion, Verdict::eProven);
          }
        }
      }
      if (receipt.completion_value != 0) {
        ++window->analyzed_sources;
        if (receipt.dx12.motion_ready || receipt.dx12.depth_ready) {
          scene_feed::Record(output, source.source_epoch, source.source_sequence, scene_feed::Consumer::GUIDES,
              (receipt.dx12.motion_ready ? receipt.Motion() : scene_feed::Source::NONE),
              SceneDepth(receipt.depth));
        }
      }
      if (receipt.guides_submitted) {
        window->targets = receipt.guides;
      }
      {
        std::unique_lock lock(window->native_guides_mutex);
        window->guide_depth = (want_depth ? std::optional{receipt.depth} : std::nullopt);
      }
      bool waits_consumed = receipt.source_submitted;
      if (nr && !video_nr && !waits_consumed && request.waitSemaphoreCount != 0) {
        const std::vector<VkPipelineStageFlags> stages(request.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        const VkSubmitInfo sync{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = request.waitSemaphoreCount,
            .pWaitSemaphores = request.pWaitSemaphores, .pWaitDstStageMask = stages.data()};
        const auto waited = submit(native_queue, 1, &sync, VK_NULL_HANDLE);
        if (waited != VK_SUCCESS) return {.status = waited};
        waits_consumed = true;
      }
      if (dlaa_ready) {
        if (window->estimator_unavailable.load(std::memory_order_relaxed)) {
          prepared.dlaa = PresentDlaaWrite{.status = {.result = native_dlaa::ResultVk::UNSUPPORTED,
              .reason = "vulkan_dlaa_estimator_unavailable"}};
        } else {
          prepared.dlaa = window->dlaa->Record(api, source, receipt, frame_ms);
          if (prepared.dlaa->status.native == VK_ERROR_DEVICE_LOST) {
            prepared.status = VK_ERROR_DEVICE_LOST;
            return prepared;
          }
        }
      }
      prepared.source = source;
      prepared.guides = receipt;
      prepared.frame_ms = frame_ms;
      prepared.waits_consumed = waits_consumed;
      prepared.nvof_requested = static_cast<bool>(nvof);
      prepared.fg_requested = fg;
      prepared.lite_video = video_nr && nr && stage_plan::UsesLitePresent(plan);
      if (nr && !video_nr && (!mixed_present || (full_view && !resolved.associated))) {
        present_frames_seen.fetch_add(1, std::memory_order_relaxed);
        auto& pending = prepared.pending_nr.emplace(PreparedPresent::NrRequest{
            .plan = plan, .prefer_flow = prefer_flow,
            .configuration = configuration});
        if (before_effects) {
          const auto match = present_fx::FindRuntime(host_queue, effects_output);
          pending.marker = present_fx::EnabledMarker(match.runtime);
          if (pending.marker.handle != 0) {
            pending.runtime_generation = match.generation;
          }
        }
        if (pending.marker.handle == 0) {
          GuardHook([&] { prepared.RecordNr(window, host_queue, source.layout, before_effects); });
        }
      }
    }
  }
  return prepared;
}

struct PreEffectsPresent {
  std::shared_ptr<PresentWindow> owner;
  uint32_t index = 0, present_index = 0;
  uint64_t acquire = 0;
  bool prepared = false;
  bool dlaa = false;
  std::shared_lock<std::shared_mutex> calls;
  PreparedPresent frame;
};

struct HostPresentScope {
  VkQueue queue = VK_NULL_HANDLE;
  PresentWindow* gate_owner = nullptr;
  VkSemaphore gate = VK_NULL_HANDLE;
  std::vector<PreEffectsPresent> targets;
};
inline thread_local HostPresentScope* host_present_scope = nullptr;

inline VkResult AroundHostPresent(PFN_vkQueuePresentKHR real, VkQueue queue, const VkPresentInfoKHR* original) {
  if (original == nullptr || original->swapchainCount == 0 || !temporal_callbacks_active.load(std::memory_order_acquire)) {
    return real(queue, original);
  }
  const auto device = NativeWsiDeviceFor(queue);
  if (device == nullptr || queue != device->dispatch.game_queue || device->dispatch.submit == nullptr) {
    return real(queue, original);
  }
  const bool nr = PresentNrRequested();
  const bool fg = VulkanFgRequested();
  const bool request_dlaa = PresentSrRequested() && !NrYieldsToForeign();
  if (!nr && !fg && !request_dlaa) return real(queue, original);
  HostPresentScope scoped{.queue = queue};
  VkSemaphore gate = VK_NULL_HANDLE;
  PresentWindow* gate_owner = nullptr;
  for (uint32_t i = 0; i < original->swapchainCount; ++i) {
    auto window = PresentWindowFor(device->dispatch.device, original->pSwapchains[i]);
    const auto index = original->pImageIndices[i];
    if (window == nullptr || index >= window->images.size() || window->module == nullptr) continue;
    std::shared_lock calls(window->calls);
    if (!window->accepting) continue;
    auto& image = window->images[index];
    const bool dlaa = request_dlaa && window->CanPresentDlaa() && !PresentDlaaBlock(*window, image);
    const bool prepare_nr = nr && ((window->Output().video && video::OwnsNr()) || window->nr_capable);
    if (!(prepare_nr || (fg && window->Output().fg) || dlaa)) continue;
    if (image.acquire_id == 0 || image.acquire_id == image.presented_acquire || image.delivered == VK_NULL_HANDLE) continue;
    if (gate == VK_NULL_HANDLE) {
      if (image.host_gate == VK_NULL_HANDLE) {
        const auto semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(
            device->dispatch.device_proc(device->dispatch.device, "vkCreateSemaphore"));
        const VkSemaphoreCreateInfo info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (semaphore == nullptr || semaphore(device->dispatch.device, &info, nullptr, &image.host_gate) != VK_SUCCESS) continue;
      }
      gate = image.host_gate;
      gate_owner = window.get();
    }
    scoped.targets.push_back({.owner = std::move(window), .index = index, .present_index = i, .acquire = image.acquire_id,
                              .dlaa = dlaa, .calls = std::move(calls)});
  }
  if (scoped.targets.empty()) return real(queue, original);
  // ReShade copies present info before its add-on callbacks. Give it a
  // replacement binary now; the original app waits are consumed only once.
  const std::vector<VkPipelineStageFlags> stages(original->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  const VkSubmitInfo handoff{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = original->waitSemaphoreCount,
      .pWaitSemaphores = original->pWaitSemaphores, .pWaitDstStageMask = stages.data(),
      .signalSemaphoreCount = 1, .pSignalSemaphores = &gate};
  const auto status = gate_owner->work.Submit([&](VkFence completion) {
    return device->dispatch.submit(queue, 1, &handoff, completion);
  });
  if (status != VK_SUCCESS) return status;
  scoped.gate_owner = gate_owner;
  scoped.gate = gate;
  auto effective = *original;
  effective.waitSemaphoreCount = 1;
  effective.pWaitSemaphores = &gate;
  auto* previous = std::exchange(host_present_scope, &scoped);
  const auto restore_scope = [&](int*) { host_present_scope = previous; };
  int active = 0;
  const std::unique_ptr<int, decltype(restore_scope)> reset(&active, restore_scope);
  const auto result = real(queue, &effective);
  for (const auto& item : scoped.targets) {
    if (item.frame.look_delivery != nullptr) {
      const bool batch_accepted = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
      const auto status = (batch_accepted && original->pResults != nullptr ? original->pResults[item.present_index] : result);
      item.frame.look_delivery->Resolve(item.acquire == item.owner->images[item.index].acquire_id
          && (status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR));
    }
    if (!item.frame.dlaa.has_value()) continue;
    auto& owner = *item.owner;
    const auto& write = *item.frame.dlaa;
    PresentDlaaReceipt receipt{.status = write.status,
        .source_epoch = item.frame.source.source_epoch, .source_sequence = item.frame.source.source_sequence,
        .experimental_jitter = write.experimental_jitter};
    if (write.submitted_rgb) {
      const bool accepted_batch = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
      const auto output_status = (accepted_batch && original->pResults != nullptr ? original->pResults[item.present_index] : result);
      const auto& source = item.frame.source;
      const auto& region = source.visible;
      const auto& image = owner.images[item.index];
      if (output_status == VK_SUCCESS || output_status == VK_SUBOPTIMAL_KHR) {
        receipt.accepted_ns = SteadyNowNs();
        if (item.acquire && item.acquire == image.acquire_id && source.color == image.image
            && receipt.source_epoch && receipt.source_sequence && source.color && region.extent.width && region.extent.height
            && region.offset.x == 0 && region.offset.y == 0
            && region.extent.width == source.extent.width && region.extent.height == source.extent.height) {
          receipt.size = {region.extent.width, region.extent.height, source.extent.width, source.extent.height};
        }
        if (receipt.size.Valid()) {
          scene_feed::Record(SceneOutput(item.frame.source.window), receipt.source_epoch, receipt.source_sequence,
              scene_feed::Consumer::SR, item.frame.guides.Motion(),
              SceneDepth(item.frame.guides.depth), receipt.size);
        }
      } else {
        receipt.status = {.native = output_status, .reason = "vulkan_dlaa_base_present_failed"};
        if (owner.dlaa != nullptr) {
          owner.dlaa->Reset();
        }
      }
    }
    bool announce = false;
    {
      std::unique_lock lock(owner.native_guides_mutex);
      if (item.frame.status == VK_SUCCESS && item.frame.source.color != VK_NULL_HANDLE) {
        auto& slot = owner.images[item.index];
        if (slot.acquire_id == item.acquire) {
          // An ordinary multi-window call may pass through below us without
          // invoking the per-window native service.
          CloseLiteIntervalVk(owner, slot);
          slot.presented_acquire = item.acquire;
        }
      }
      const auto& previous = owner.dlaa_receipt;
      const auto now = SteadyNowNs();
      const bool first_write = receipt.accepted_ns > 0 && !owner.dlaa_reported_write;
      const bool status_changed = previous.status.result != receipt.status.result
          || previous.status.reason != receipt.status.reason;
      announce = first_write || (status_changed
          && (owner.dlaa_log_ns == 0 || now - owner.dlaa_log_ns >= 500'000'000));
      if (announce) {
        owner.dlaa_log_ns = now;
        owner.dlaa_reported_write |= first_write;
      }
      owner.dlaa_receipt = receipt;
      owner.dlaa_amd_analysis = (receipt.accepted_ns > 0 ? item.frame.guides.amd_analysis
          : temporal_backend::AmdAnalysisUse{});
    }
    if (announce) {
      GuardHook([&] {
        Log(reshade::log::level::info, std::string("Vulkan DLAA source=") + std::to_string(receipt.source_sequence)
            + " queue_rgb=" + (write.submitted_rgb ? "1" : "0") + " accepted_base=" + (receipt.accepted_ns > 0 ? "1" : "0")
            + " reason=" + (receipt.status.reason != nullptr ? receipt.status.reason : "ready"));
      });
    }
  }
  return result;
}

inline void OnPresentBeforeEffects(reshade::api::command_queue* queue, reshade::api::swapchain* output,
    const reshade::api::rect* source_rect, const reshade::api::rect* dest_rect, uint32_t dirty_count,
    const reshade::api::rect*) noexcept {
  auto* scoped = host_present_scope;
  if (scoped == nullptr || queue == nullptr || output == nullptr || reinterpret_cast<VkQueue>(queue->get_native()) != scoped->queue) return;
  const auto native = reinterpret_cast<VkSwapchainKHR>(output->get_native());
  for (auto& target : scoped->targets) {
    if (target.prepared || target.owner->identity.native != native || target.owner->images[target.index].acquire_id != target.acquire) continue;
    target.prepared = true;
    GuardHook([&] {
      // This callback occurs under ReShade's actual queue lock, immediately
      // before that window's effects record and the host's subsequent flush.
      const VkPresentInfoKHR acquired{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1,
          .pSwapchains = &native, .pImageIndices = &target.index};
      auto* const immediate = (target.dlaa ? queue->get_immediate_command_list() : nullptr);
      const bool dlaa_access = immediate != nullptr && source_rect == nullptr && dest_rect == nullptr && dirty_count == 0
          && target.index < output->get_back_buffer_count()
          && output->get_back_buffer(target.index).handle == reinterpret_cast<uint64_t>(target.owner->images[target.index].image)
          && reinterpret_cast<VkDevice>(queue->get_device()->get_native()) == target.owner->device.device;
      target.frame = PrepareTemporalFrame(target.owner.get(), scoped->queue, queue, acquired, output, dlaa_access);
      if (immediate != nullptr && target.frame.status == VK_SUCCESS) {
        // The stock host owns the successor binary. Its real final flush
        // acquires this same-queue color handoff, even with no enabled FX.
        using reshade::api::resource_usage;
        queue->get_immediate_command_list()->barrier({}, resource_usage::general, resource_usage::general);
      }
      if (target.frame.status == VK_SUCCESS && target.frame.source.color != VK_NULL_HANDLE) {
        ++target.owner->pre_effects_sources;
      }
    });
    return;
  }
}

inline void OnPresentEffects(reshade::api::effect_runtime* effects, const present_fx::Event& event) noexcept {
  auto* scoped = host_present_scope;
  if (scoped == nullptr || effects == nullptr) return;
  for (auto& target : scoped->targets) {
    auto& frame = target.frame;
    auto& pending = frame.pending_nr;
    if (!pending || (event.technique.handle != 0 && pending->marker.handle != event.technique.handle)) continue;
    GuardHook([&] {
      auto& owner = *target.owner;
      const auto& image = owner.images[target.index];
      if (image.acquire_id != target.acquire || image.presented_acquire == target.acquire
          || frame.source.color != image.image || frame.source.source_epoch != owner.source_epoch
          || frame.source.source_sequence != owner.timeline.pair.current.source.sequence
          || !temporal_callbacks_active.load(std::memory_order_acquire) || !enabled.load(std::memory_order_relaxed)
          || pending->configuration != configuration_generation.load() || NrYieldsToForeign()
          || (owner.Output().video && video::OwnsNr()) || !present_fx::IsCurrent(effects, pending->runtime_generation)) return;
      auto* queue = effects->get_command_queue();
      if (queue == nullptr || reinterpret_cast<VkQueue>(queue->get_native()) != scoped->queue
          || queue->get_device() != effects->get_device()
          || reinterpret_cast<VkDevice>(queue->get_device()->get_native()) != owner.device.device
          || reinterpret_cast<VkSwapchainKHR>(effects->get_native()) != owner.identity.native
          || effects->get_current_back_buffer_index() != target.index || target.index >= effects->get_back_buffer_count()
          || effects->get_current_back_buffer().handle != reinterpret_cast<uint64_t>(image.image)
          || !event.Selected(effects, queue, {reinterpret_cast<uint64_t>(image.image)}, pending->marker)) return;
      frame.RecordNr(&owner, queue, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, true);
    });
  }
}

inline void OnPresentBeginEffects(reshade::api::effect_runtime* effects, reshade::api::command_list* commands,
    reshade::api::resource_view rtv, reshade::api::resource_view) noexcept {
  OnPresentEffects(effects, {.commands = commands, .rtv = rtv});
}

inline void OnPresentTechnique(reshade::api::effect_runtime* effects, reshade::api::effect_technique technique,
    reshade::api::command_list* commands, reshade::api::resource_view rtv, reshade::api::resource_view) noexcept {
  if (technique.handle == 0) return;
  OnPresentEffects(effects, {.commands = commands, .rtv = rtv, .technique = technique});
}

inline VkResult PresentTemporalFrame(PresentWindow* window, VkQueue native_queue,
    reshade::api::command_queue* host_queue, const VkPresentInfoKHR& original) {
  std::shared_lock<std::shared_mutex> calls;
  if (host_present_scope == nullptr || !std::ranges::any_of(host_present_scope->targets,
          [window](const auto& item) { return item.owner.get() == window; })) {
    calls = std::shared_lock(window->calls);
  }
  if (!window->accepting) return VK_ERROR_OUT_OF_DATE_KHR;
  auto request = original;
  auto& slot = window->images[request.pImageIndices[0]];
  const auto route = window->Output();
  const bool fg = temporal_callbacks_active.load(std::memory_order_acquire) && route.fg
      && (route.mfg ? IndependentFgEnabledForEngine(kDlssMfgEngine) : VulkanFsrRequested());
  const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(window->device.device_proc(window->device.device, "vkQueueSubmit"));
  const PreparedPresent* upstream = nullptr;
  if (const auto* scoped = host_present_scope; scoped != nullptr && scoped->queue == native_queue) {
    for (const auto& item : scoped->targets) {
      if (item.prepared && item.owner.get() == window && item.acquire == slot.acquire_id && item.index == request.pImageIndices[0]) {
        upstream = &item.frame;
        break;
      }
    }
  }
  std::optional<GameSrOutput> game_sr;
  uint64_t game_acquire = 0;
  const auto prepared = (upstream != nullptr ? *upstream : PrepareTemporalFrame(window, native_queue, host_queue, request));
  if (prepared.status != VK_SUCCESS) return prepared.status;
  if (upstream == nullptr) {
    std::unique_lock lock(window->native_guides_mutex);
    window->dlaa_receipt = (prepared.dlaa.has_value() ? PresentDlaaReceipt{.status = prepared.dlaa->status}
                                                    : PresentDlaaReceipt{});
    window->dlaa_amd_analysis = {};
  }
  bool waits_consumed = upstream == nullptr && prepared.waits_consumed;
  auto generated = vulkan_backend::Generated{};
  const auto& source = prepared.source;
  const auto& receipt = prepared.guides;
  const auto& fg_input = receipt.dx12;
  uint64_t depth_acquire = 0;
  bool attachment_depth_wanted = false, sdk_depth_fed = false, seek_motion = false;
  bool game_jitter = false, raster_mixed = prepared.raster_mixed;
  const auto accept_look = [&](VkResult result, bool complete_base = true) {
    if (!game_sr && !prepared.look_delivery && !depth_acquire) return result;
    const bool batch_accepted = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
    const auto accepted = (batch_accepted && request.pResults != nullptr ? request.pResults[0] : result);
    const bool delivered = complete_base && (accepted == VK_SUCCESS || accepted == VK_SUBOPTIMAL_KHR);
    if (prepared.look_delivery) prepared.look_delivery->Resolve(delivered);
    if (depth_acquire) {
      const bool ran = delivered && prepared.dlaa && prepared.dlaa->submitted_rgb && !game_sr;
      AdvanceAttachmentDepthFrame(window->identity, window->extent, depth_acquire, delivered && attachment_depth_wanted,
                                  sdk_depth_fed, seek_motion, ran, game_jitter, raster_mixed);
    }
    if (game_sr && delivered) {
      std::unique_lock lock(window->native_guides_mutex);
      if (slot.acquire_id == game_acquire && slot.presented_acquire == game_acquire) {
        window->game_sr = *game_sr;
        window->game_sr_accepted_ns = SteadyNowNs();
      }
    }
    return result;
  };
  const bool finalized_after_estimate = upstream != nullptr;
  if (!window->mfg && fg && prepared.fg_requested && receipt.completion_value != 0 && fg_input.motion_ready) {
    // The source copy ran before ReShade. FG's first color read must instead
    // follow the exact after-effects dependency furnished by the lower WSI.
    if (!waits_consumed && request.waitSemaphoreCount != 0) {
      const std::vector<VkPipelineStageFlags> stages(request.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
      const VkSubmitInfo after_fx{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = request.waitSemaphoreCount,
          .pWaitSemaphores = request.pWaitSemaphores, .pWaitDstStageMask = stages.data()};
      const auto waited = submit(native_queue, 1, &after_fx, VK_NULL_HANDLE);
      if (waited != VK_SUCCESS) return waited;
      waits_consumed = true;
    }
    if (window->generator == nullptr && !window->generator_unavailable) {
      try {
        const auto& module = *window->module;
        const vulkan_backend::GeneratorApi functions{
            .create = reinterpret_cast<temporal_backend::CreateGeneratorDx12Fn>(GetProcAddress(module.image, "NexusTemporalCreateGeneratorDx12")),
            .record = reinterpret_cast<temporal_backend::RecordGeneratorDx12Fn>(GetProcAddress(module.image, "NexusTemporalRecordGeneratorDx12")),
            .destroy = reinterpret_cast<temporal_backend::DestroyGeneratorDx12Fn>(GetProcAddress(module.image, "NexusTemporalDestroyGeneratorDx12")),
            .thumbnail = &ui::layer_view::AttachVulkanThumbnail};
        const auto library = module.assets / temporal_backend::INDEPENDENT_FFX_DX12_DLL;
        window->generator = std::make_unique<vulkan_backend::Generator>(window->estimator.get(), functions,
            window->color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                : window->color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            library.c_str());
        // A late FG enable may borrow the already prepared DLAA estimator.
        window->estimator_has_nr_or_fg_reader = true;
      } catch (const std::exception& error) {
        window->generator_unavailable = true;
        Log(reshade::log::level::warning, error.what());
      }
    }
    if (window->generator != nullptr) {
      generated = window->generator->Record(source, receipt, ++window->color_version, prepared.frame_ms,
          prepared.nr_edited, finalized_after_estimate,
          host_queue ? reinterpret_cast<VkQueue>(host_queue->get_native()) : native_queue);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (generated.status == temporal_backend::WindowResult::READY || generated.status == temporal_backend::WindowResult::WARMING) {
        static std::array<std::atomic_int64_t, 4> next_observation{};
        const bool native_depth = generated.depth_source == vulkan_backend::DepthSource::NATIVE;
        auto& next = next_observation[(generated.native_motion ? 2 : 0) + (native_depth ? 1 : 0)];
        const auto now = SteadyNowNs();
        auto earliest = next.load(std::memory_order_relaxed);
        if (now >= earliest && next.compare_exchange_strong(earliest, now + 2'000'000'000, std::memory_order_relaxed)) {
          try {
            Log(reshade::log::level::info, std::string("NexusVkFgAccepted epoch=") + std::to_string(source.source_epoch)
                + " seq=" + std::to_string(source.source_sequence)
                + " native_motion=" + std::to_string(generated.native_motion)
                + " native_depth=" + std::to_string(native_depth)
                + " ready=" + std::to_string(generated.status == temporal_backend::WindowResult::READY));
          } catch (...) {}
        }
      }
#endif
    }
  }
  if (waits_consumed) {
    const VkSubmitInfo signal{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &slot.delivered};
    const auto submitted = window->work.Submit([&](VkFence completion) {
      return submit(native_queue, 1, &signal, completion);
    });
    if (submitted != VK_SUCCESS) return submitted;
    request.waitSemaphoreCount = 1;
    request.pWaitSemaphores = &slot.delivered;
  }
  // Record the application's actual queue position while this output is still
  // submitting and externally synchronized. Destruction never touches VkQueue.
  if (!waits_consumed && (prepared.source.color != VK_NULL_HANDLE
          || (host_present_scope != nullptr && host_present_scope->gate_owner == window))) {
    const auto accepted = window->work.Submit([&](VkFence completion) {
      return submit(native_queue, 0, nullptr, completion);
    });
    if (accepted != VK_SUCCESS) return accepted;
  }
  {
    std::unique_lock lock(window->native_guides_mutex);
    window->game_sr_accepted_ns = 0;
    if (native_queue == window->device.game_queue && PresentSrRequested()) {
      game_sr = SubmittedGameSr(slot);
      game_acquire = slot.acquire_id;
    }
    if (native_queue == window->device.game_queue && slot.acquire_id && slot.acquire_id != slot.presented_acquire
        && !source.media_identified) {
      depth_acquire = slot.acquire_id;
      attachment_depth_wanted = scene_feed::Enabled()
          && AttachmentDepthConsumers(*window, slot, RequestedAttachmentDepth(), route).Any();
      if (attachment_depth_wanted) {
        const auto* active = SubmittedSrOutput(slot);
        const auto submitted = active ? SubmittedOutputGuides(slot, *active) : vulkan_backend::NativeGuides{};
        sdk_depth_fed = submitted.depth.buffer && submitted.depth_source == scene_feed::Source::GAME;
        game_jitter = submitted.jitter_declared || submitted.jitter_known;
        if (const auto* snapshot = SubmittedAttachment(slot, false)) raster_mixed |= snapshot->guides.jitter_mixed;
        seek_motion = !submitted.HasMotion() && !PreferEstimatedMotion();
      }
    }
    CloseLiteIntervalVk(*window, slot);
    slot.presented_acquire = slot.acquire_id;
    if (source.color != VK_NULL_HANDLE) {
      using temporal_backend::MotionSourceDx12;
      const auto now = SteadyNowNs();
      const bool has_motion = receipt.completion_value != 0 && receipt.dx12.motion_ready
          && receipt.dx12.source_generation == source.source_epoch
          && receipt.dx12.source_sequence == source.source_sequence;
      window->motion_source = (has_motion ? receipt.motion_source : MotionSourceDx12::UNAVAILABLE);
      window->amd_analysis = receipt.amd_analysis;
      window->motion_observed_ns = now;
      if (prepared.nvof_requested
          && (receipt.nvof.reason != nullptr || receipt.nvof.result != temporal_backend::Result::UNSUPPORTED)) {
        window->nvof_receipt = PresentNvofReceipt{.outcome = receipt.nvof, .settings = receipt.nvof_settings, .source_epoch = source.source_epoch,
            .source_sequence = source.source_sequence, .observed_ns = now};
      } else {
        window->nvof_receipt.reset();
      }
    }
  }
  if (window->proxy != nullptr) {
    bool ready = (generated.status == temporal_backend::WindowResult::READY);
    if (ready && !window->generator->CanPresentInTime(generated)) {
      ready = false;
      ++window->media_missed;
      generated.status = temporal_backend::WindowResult::MEDIA_BASE_ONLY;
    }
    vulkan_backend::SdkConfiguration config{
        .backend_sequence = generated.backend_sequence, .extent = window->extent, .enabled = ready,
        .generate = vulkan_backend::Generator::RecordImport, .context = window->generator.get()};
    temporal_backend::ffx_pacing::Receipt pacing;
    VulkanMfg::Frame bridge{source, receipt, prepared.frame_ms, prepared.nr_edited};
    bridge.lite_video = prepared.lite_video;
    const auto cap = (fg && !NrYieldsToForeign() ? ConfiguredIndependentFgOutputFps() : 0u);
    if (window->mfg) {
      config = {.extent = window->extent, .enabled = fg && prepared.fg_requested, .context = &bridge};
      if (route.FsrBridge()) window->mfg->ConfigureFsr(*window->module, cap, pacing);
    } else if (window->module->apply_ffx_pacing_vk != nullptr) {
      const auto settings = RequestedFfxPacing();
      window->module->apply_ffx_pacing_vk(window->proxy, window->identity.generation, &settings, &pacing);
    }
    temporal_backend::OutputLimitStatus limit;
    bool limit_bound = window->set_output_limit != nullptr
        && window->set_output_limit(window->proxy, cap, &limit);
    // An asynchronous writer can finish before its first intake returns.
    const auto vfg_start = window->mfg && window->mfg->UsesVfg() ? SteadyNowNs() : 0;
    const auto result = window->sdk.present(window->proxy, native_queue, &request, &config);
    if (!route.fg) return accept_look(result, bridge.base_accepted);
    if (route.FsrBridge()) limit_bound = window->mfg->ReadFsrLimit(limit);
    if (window->mfg) {
      ready = bridge.generated;
      generated.ready_value = ready ? receipt.completion_value : 0;
      generated.depth_source = bridge.fg_depth;
    }
    vulkan_backend::SdkPresentCounts counts;
    window->sdk.counts(window->proxy, &counts);
    const auto submitted = counts.base + counts.generated;
    const bool accepted = (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && submitted > 0;
    const bool used_guides = ready && (!window->mfg || (bridge.base_accepted && window->mfg->UsesGuides()))
        && generated.ready_value != 0 && receipt.completion_value != 0 && fg_input.motion_ready
        && fg_input.source_generation == source.source_epoch && fg_input.source_sequence == source.source_sequence
        && receipt.motion_source != temporal_backend::MotionSourceDx12::UNAVAILABLE;
    if (accepted && used_guides) {
      scene_feed::Record(SceneOutput(source.window), source.source_epoch, source.source_sequence, scene_feed::Consumer::FG,
          receipt.Motion(), SceneDepth(generated.depth_source, receipt.depth.native_source));
    }
    {
      std::unique_lock lock(window->native_guides_mutex);
      const auto now = SteadyNowNs();
      if (pacing.supported_fields != 0) window->ffx_pacing = pacing;
      window->output_limit = (limit_bound ? std::optional{limit} : std::nullopt);
      if (window->mfg_live_rate && !window->mfg->UsesVfg()) {
        window->fg_driver_counts = counts;
        window->fg_driver_counts.native_result = result;
        window->mfg_rate = window->mfg->GuidedRate();
        window->mfg_rate.MatchSource(bridge.base_accepted, bridge.generated);
      }
      if (window->fg_accepted_output_owner != fg) {
        window->fg_accepted_output_owner = fg;
        window->fg_accepted_output_bound_ns = vfg_start ? vfg_start : now;
        window->fg_accepted_output = {};
      }
      if (vfg_start && !bridge.base_accepted) window->fg_accepted_output_bound_ns = now;
      using MotionSource = temporal_backend::MotionSourceDx12;
      if (accepted) {
        if (used_guides) {
          window->fg_motion = {.source = receipt.motion_source, .observed_ns = now,
                               .configuration = configuration_generation.load(),
                               .amd_analysis = receipt.amd_analysis};
        } else if (!fg) {
          window->fg_motion = {.source = MotionSource::UNAVAILABLE, .observed_ns = now,
                               .configuration = configuration_generation.load()};
        } else {
          window->fg_motion = {};
        }
        window->fg_submitted.Observe(submitted, now, false);
        const bool new_interpolation = counts.generated > window->last_driver_interpolations;
        window->fg_accepted.Observe(counts.base, submitted, now, new_interpolation);
        if (new_interpolation) {
          window->last_driver_interpolation_ns = now;
        }
        window->last_driver_interpolations = counts.generated;
      } else {
        window->fg_submitted.Observe({}, now, false);
        window->fg_accepted = {};
        window->fg_motion = {};
        window->last_driver_interpolation_ns = 0;
      }
    }
    // The asynchronous writer may still be displaying the preceding base.
    return accept_look(result, window->mfg ? bridge.base_accepted : counts.base != 0);
  }
  const auto present = reinterpret_cast<PFN_vkQueuePresentKHR>(window->device.device_proc(window->device.device, "vkQueuePresentKHR"));
  const auto producer_waits = std::span(request.pWaitSemaphores, request.waitSemaphoreCount);
  const auto owns = [&](VkSemaphore dependency) {
    return dependency == slot.gate || dependency == slot.delivered || dependency == slot.host_gate
        || (host_present_scope != nullptr && dependency == host_present_scope->gate);
  };
  if (!std::ranges::any_of(producer_waits, owns)) return accept_look(present(native_queue, &request));
  std::vector<VkSemaphore> plugin_waits, foreign_waits;
  for (const auto dependency : producer_waits) {
    if (owns(dependency)) {
      plugin_waits.push_back(dependency);
    } else {
      foreign_waits.push_back(dependency);
    }
  }
  auto owned_dependencies = request;
  owned_dependencies.waitSemaphoreCount = static_cast<uint32_t>(plugin_waits.size());
  owned_dependencies.pWaitSemaphores = plugin_waits.data();
  const auto consumed = window->present_wait.Consume(owned_dependencies, [&](const VkSubmitInfo* consume, VkFence completion) {
    return submit(native_queue, 1, consume, completion);
  });
  if (consumed != VK_SUCCESS) return consumed;
  request.waitSemaphoreCount = static_cast<uint32_t>(foreign_waits.size());
  request.pWaitSemaphores = foreign_waits.data();
  return accept_look(present(native_queue, &request));
}

inline VkResult AcquireTemporalImage(PresentWindow* window, uint64_t timeout, VkSemaphore semaphore,
    VkFence fence, uint32_t* index, const VkAcquireNextImageInfoKHR* info) {
  VkResult result;
  if (window->proxy != nullptr) {
    if (info != nullptr && info->deviceMask != 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    result = window->sdk.acquire(window->proxy, timeout, semaphore, fence, index);
  } else if (info != nullptr) {
    const auto call = reinterpret_cast<PFN_vkAcquireNextImage2KHR>(window->device.device_proc(
        window->device.device, "vkAcquireNextImage2KHR"));
    result = call(window->device.device, info, index);
  } else {
    const auto call = reinterpret_cast<PFN_vkAcquireNextImageKHR>(
        window->device.device_proc(window->device.device, "vkAcquireNextImageKHR"));
    result = call(window->device.device, window->identity.native, timeout, semaphore, fence, index);
  }
  if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && *index < window->images.size()) {
    // Arm mixed color observation before the application records commands for
    // this acquisition, not only when its first SR prefix has succeeded.
    const auto configuration = configuration_generation.load(std::memory_order_relaxed);
    if (mixed_color_configuration.load(std::memory_order_acquire) != configuration
        && temporal_callbacks_active.load(std::memory_order_acquire)
        && enabled.load(std::memory_order_relaxed) && stack_passes.load(std::memory_order_relaxed) > 1
        && hook_point.load(std::memory_order_relaxed) != kHookPresent && window->CanPresentNr()) {
      bool mixed_present;
      {
        std::shared_lock config_lock(present_restore_configuration.mutex);
        const auto plan = RequestedStagePlan(false, capability::Api::VULKAN);
        mixed_present = plan.valid && plan.mixed && plan.At(stage_plan::Stage::PRESENT).count != 0;
      }
      if (mixed_present && configuration == configuration_generation.load(std::memory_order_relaxed)) {
        ArmMixedColorObservation(window->device.device, configuration);
      }
    }
    auto& slot = window->images[*index];
    {
      std::unique_lock lock(window->native_guides_mutex);
      slot.acquire_id = ++window->acquisitions;
      const auto discovery = scene_feed::Generation();
      if (slot.acquire_id == 1 || configuration != window->acquisition_config || discovery != window->acquisition_discovery) {
        window->acquisition_config = configuration;
        window->acquisition_discovery = discovery;
        const bool wanted = scene_feed::Enabled() && AttachmentDepthConsumers(*window, slot, RequestedAttachmentDepth()).Any();
        ArmAttachmentDepthFrame(window->identity, window->extent, wanted, wanted && !PreferEstimatedMotion());
      }
      // Our WSI already tracks the window image at acquire. Use that same
      // boundary for FrameStep instead of observing unrelated color draws.
      if (raster_observing.load(std::memory_order_relaxed) && scene_feed::Enabled()) {
        std::scoped_lock census_lock(attachment_depth_mutex);
        const auto at = attachment_depth_windows.find({window->identity.device, window->identity.generation});
        if (at != attachment_depth_windows.end()) at->second.census.Back();
      }
      slot.mixed_transfers.clear();
    }
    if ((slot.delivered == VK_NULL_HANDLE || slot.gate == VK_NULL_HANDLE) && window->module != nullptr) {
      const auto create = reinterpret_cast<PFN_vkCreateSemaphore>(window->device.device_proc(window->device.device, "vkCreateSemaphore"));
      const VkSemaphoreCreateInfo create_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
      if (slot.delivered == VK_NULL_HANDLE) {
        create(window->device.device, &create_info, nullptr, &slot.delivered);
      }
      if (slot.gate == VK_NULL_HANDLE) {
        create(window->device.device, &create_info, nullptr, &slot.gate);
      }
    }
  }
  return result;
}

inline BOOL DestroyVulkanMfgWindow(decltype(&::DestroyWindow) destroy, HWND hwnd) noexcept {
  const DWORD caller_error = GetLastError();
  DWORD process = 0;
  const DWORD thread = GetWindowThreadProcessId(hwnd, &process);
  const bool owned = thread && thread == GetCurrentThreadId() && process == GetCurrentProcessId()
      && temporal_callbacks_active.load(std::memory_order_acquire) && !shutting_down.load(std::memory_order_acquire)
      && host_present_scope == nullptr;
  SetLastError(caller_error);
  return temporal::vulkan::DestroyOwnedWindow(destroy, hwnd, owned, [&] {
    std::vector<std::shared_ptr<PresentWindow>> owners;
    std::shared_lock lock(present_windows.mutex);
    for (const auto& [_, window] : present_windows.windows) {
      if (window->mfg_window == hwnd) {
        owners.push_back(window);
      }
    }
    return owners;
  }, [](const auto& owners) {
    for (const auto& window : owners) {
      // The render thread may be waiting on the window thread. Never wait for
      // its call lock here; a concurrent explicit vkDestroy still owns retirement.
      std::unique_lock calls(window->calls, std::try_to_lock);
      if (!calls.owns_lock() || !window->mfg || !window->mfg->HasFrontend()) continue;
      window->accepting = false;
      window->StopAcceptedOutputSampling();
      window->mfg->Retire();
      // Keep application images and the hidden ICD identity alive. A later
      // vkDestroySwapchainKHR still owns their release and is idempotent.
      Log(reshade::log::level::info, std::format(
          "Vulkan MFG application HWND destroyed: retired physical presenter, source={}", window->source_seq));
    }
  });
}

inline const vulkan_backend::Services PRESENT_SERVICES{
    .device_destroyed = [](void*, VkDevice device) noexcept {
      MarkNativeDlaaRetiring(device);
      RetirePresentWindows(device);
      RetireNativeDlaaSession(device);
      {
        const ngx_serial::Call turn;
        RuntimeLock lock(runtime_mutex);
        if (runtime.present_owned && runtime.device == device) {
          ShutdownNr(device);
        }
      }
      std::shared_lock lock(temporal_backend::client::modules.mutex);
      const auto& module = temporal_backend::client::modules.current;
      if (module == nullptr) return;
      const auto query = reinterpret_cast<vulkan_backend::QuerySdkApi>(GetProcAddress(module->image, "NexusTemporalQueryVulkanSdk"));
      vulkan_backend::SdkApi sdk;
      if (query != nullptr && query(&sdk)) {
        sdk.release_device(device);
      }
    },
    .create = CreateTemporalSwapchain,
    .destroy = [](void*, VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks*) noexcept {
      const auto window = PresentWindowFor(device, swapchain);
      if (window == nullptr) return false;
      bool has_proxy;
      {
        std::shared_lock calls(window->calls);
        has_proxy = window->proxy != nullptr || window->recovery != nullptr;
      }
      RetirePresentWindows(device, swapchain);
      return has_proxy;
    },
    .images = [](void*, VkDevice device, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images, VkResult* result) noexcept {
      const auto window = PresentWindowFor(device, swapchain);
      if (window == nullptr) return false;
      std::shared_lock calls(window->calls);
      if (window->proxy == nullptr || (!window->accepting && !window->mfg)) return false;
      *result = window->sdk.images(window->proxy, count, images);
      return true;
    },
    .acquire = [](void*, VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                  VkSemaphore semaphore, VkFence fence, uint32_t* index, VkResult* result) noexcept {
      const auto window = PresentWindowFor(device, swapchain);
      if (window == nullptr) return false;
      std::shared_lock calls(window->calls);
      *result = (window->accepting ? AcquireTemporalImage(window.get(), timeout, semaphore, fence, index, nullptr)
                                   : VK_ERROR_OUT_OF_DATE_KHR);
      return true;
    },
    .acquire2 = [](void*, VkDevice device, const VkAcquireNextImageInfoKHR* info, uint32_t* index, VkResult* result) noexcept {
      if (info == nullptr) return false;
      const auto window = PresentWindowFor(device, info->swapchain);
      if (window == nullptr) return false;
      std::shared_lock calls(window->calls);
      *result = (window->accepting ? AcquireTemporalImage(window.get(), info->timeout, info->semaphore, info->fence, index, info)
                                   : VK_ERROR_OUT_OF_DATE_KHR);
      return true;
    },
    .present = [](void*, VkQueue queue, const VkPresentInfoKHR* info, VkResult* result) noexcept {
      if (info == nullptr || info->swapchainCount == 0) return false;
      const auto device = NativeWsiDeviceFor(queue);
      if (device == nullptr) return false;
      reshade::api::command_queue* host_queue = nullptr;
      {
        std::shared_lock lock(present_windows.mutex);
        const auto found = present_windows.queues.find(queue);
        if (found != present_windows.queues.end()) {
          host_queue = found->second;
        }
      }
      try {
        if (info->swapchainCount == 1) {
          const auto window = PresentWindowFor(device->dispatch.device, info->pSwapchains[0]);
          if (window == nullptr || info->pImageIndices[0] >= window->images.size()) return false;
          *result = PresentTemporalFrame(window.get(), queue, host_queue, *info);
          if (info->pResults != nullptr) {
            info->pResults[0] = *result;
          }
          return true;
        }
        std::vector<std::shared_ptr<PresentWindow>> windows;
        std::vector<vulkan_backend::PresentExtensions> extensions;
        std::vector<VkSemaphore> split;
        windows.reserve(info->swapchainCount);
        extensions.reserve(info->swapchainCount);
        split.reserve(info->swapchainCount);
        for (uint32_t i = 0; i < info->swapchainCount; ++i) {
          windows.push_back(PresentWindowFor(device->dispatch.device, info->pSwapchains[i]));
        }
        const bool has_proxy = std::ranges::any_of(windows, [](const auto& window) {
          return window != nullptr && window->proxy != nullptr;
        });
        const bool all_observed = std::ranges::all_of(windows, [](const auto& window) { return window != nullptr; });
        if (!has_proxy && (!all_observed || !PresentNrRequested())) {
          // An unsplit native batch never reaches PresentTemporalFrame.
          for (uint32_t i = 0; i < info->swapchainCount; ++i) {
            const auto& window = windows[i];
            if (!window || queue != window->device.game_queue || info->pImageIndices[i] >= window->images.size()) continue;
            std::unique_lock lock(window->native_guides_mutex);
            CloseLiteIntervalVk(*window, window->images[info->pImageIndices[i]]);
          }
          if (!EffectiveNativeDlaaEnabled()
              || !temporal_callbacks_active.load(std::memory_order_acquire)) {
            for (const auto& window : windows) {
              if (window == nullptr || queue != window->device.game_queue) continue;
              std::unique_lock calls(window->calls, std::try_to_lock);
              if (calls.owns_lock() && window->accepting) {
                CollectDisabledVulkanDlaa(window.get(), queue);
                std::unique_lock lock(window->native_guides_mutex);
                window->dlaa_receipt = {};
                window->dlaa_amd_analysis = {};
              }
            }
          }
          return false;
        }
        const auto create_gate = reinterpret_cast<PFN_vkCreateSemaphore>(
            NativeDeviceProc(device->dispatch.device, "vkCreateSemaphore"));
        const VkSemaphoreCreateInfo semaphore_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t i = 0; i < info->swapchainCount; ++i) {
          auto& window = windows[i];
          if (window == nullptr) {
            // A late-observed ordinary chain can share this app submission
            // with a Nexus proxy. A raw retry of the batch would submit the
            // proxy's logical image index to a different driver image.
            const auto chain = info->pSwapchains[i];
            const auto get_images = device->dispatch.get_images;
            uint32_t count = 0;
            if (get_images == nullptr || get_images(device->dispatch.device, chain, &count, nullptr) != VK_SUCCESS
                || info->pImageIndices[i] >= count) {
              *result = VK_ERROR_OUT_OF_DATE_KHR;
              return true;
            }
            window = std::make_shared<PresentWindow>();
            window->device = {.instance = device->dispatch.instance, .physical = device->dispatch.physical,
                .device = device->dispatch.device, .instance_proc = device->dispatch.instance_proc, .device_proc = NativeDeviceProc};
            window->work.device = window->present_wait.device = device->dispatch.device;
            window->work.proc = window->present_wait.proc = NativeDeviceProc;
            window->images.resize(count);
            std::unique_lock lock(present_windows.mutex);
            window->identity = {.device = device->dispatch.device, .native = chain, .generation = ++present_windows.next_generation};
            present_windows.windows.emplace(chain, window);
          }
          if (info->pImageIndices[i] >= window->images.size()) {
            *result = VK_ERROR_OUT_OF_DATE_KHR;
            return true;
          }
          auto& slot = window->images[info->pImageIndices[i]];
          if (slot.gate == VK_NULL_HANDLE) {
            *result = create_gate(device->dispatch.device, &semaphore_info, nullptr, &slot.gate);
            if (*result != VK_SUCCESS) return true;
          }
          extensions.emplace_back(*info, i, false);
          split.push_back(slot.gate);
        }
        const std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        const VkSubmitInfo fanout{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount = info->waitSemaphoreCount, .pWaitSemaphores = info->pWaitSemaphores,
            .pWaitDstStageMask = stages.data(), .signalSemaphoreCount = static_cast<uint32_t>(split.size()),
            .pSignalSemaphores = split.data()};
        *result = device->dispatch.submit(queue, 1, &fanout, VK_NULL_HANDLE);
        if (*result != VK_SUCCESS) return true;
        for (uint32_t i = 0; i < info->swapchainCount; ++i) {
          const VkPresentInfoKHR single{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
              .pNext = extensions[i].first, .waitSemaphoreCount = 1, .pWaitSemaphores = &split[i],
              .swapchainCount = 1, .pSwapchains = info->pSwapchains + i, .pImageIndices = info->pImageIndices + i};
          const auto status = PresentTemporalFrame(windows[i].get(), queue, host_queue, single);
          if (info->pResults != nullptr) {
            info->pResults[i] = status;
          }
          if (*result >= 0 && status < 0) {
            *result = status;
          } else if (*result == VK_SUCCESS && status == VK_SUBOPTIMAL_KHR) {
            *result = status;
          }
        }
        return true;
      } catch (...) {
        *result = VK_ERROR_UNKNOWN;
        return true;
      }
    },
    .hdr = [](void*, VkDevice device, uint32_t count, const VkSwapchainKHR* swapchains, const VkHdrMetadataEXT* metadata) noexcept {
      const auto owner = NativeWsiDeviceFor(device);
      if (owner == nullptr) return false;
      for (uint32_t i = 0; i < count; ++i) {
        const auto window = PresentWindowFor(device, swapchains[i]);
        if (window != nullptr) {
          std::unique_lock calls(window->calls);
          if (!window->accepting) continue;
          window->min_luminance = metadata[i].minLuminance;
          window->max_luminance = metadata[i].maxLuminance;
          if (window->proxy != nullptr) {
            window->sdk.hdr(window->proxy, &metadata[i]);
            continue;
          }
        }
        owner->dispatch.set_hdr(device, 1, swapchains + i, metadata + i);
      }
      return true;
    },
    .wait_present2 = [](void*, VkDevice device, VkSwapchainKHR swapchain, const VkPresentWait2InfoKHR* info,
                        VkResult* result) noexcept {
      const auto window = PresentWindowFor(device, swapchain);
      if (!window) return false;
      std::shared_ptr<temporal::vulkan::DirectPresentWait> wait;
      {
        std::shared_lock calls(window->calls);
        if (!window->mfg) return false;
        wait = window->mfg->PresentWait();
      }
      if (!wait) return false;
      *result = (info && info->pNext == nullptr) ? wait->Wait(info->presentId, info->timeout) : VK_ERROR_INITIALIZATION_FAILED;
      if (*result == VK_SUCCESS) {
        if (const auto receipt = wait->FirstWaitReceipt()) GuardHook([&] {
          Log(reshade::log::level::info, std::format("Vulkan direct present wait: id={} physical_present_count={}", receipt->id, receipt->present));
        });
      }
      return true;
    }};
