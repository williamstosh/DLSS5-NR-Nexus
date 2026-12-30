/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../../temporal/vk_attachment_depth.hpp"
#include "../../temporal/vk_raster.hpp"
#include "../../temporal/vk_native_render_pass_depth.hpp"
#include "camera.hpp"
#include "contract.hpp"
#include "depth_resolve.hpp"

#include <array>
#include <atomic>
#include <bit>
#include <set>
#include <memory>
#include <ranges>
#include <mutex>
#include <span>
#include <unordered_map>
#include <tuple>
#include <utility>

namespace renodx::addons::dlss5::bridge::vulkan_wsi {
namespace scene = temporal_backend::vulkan;
namespace motion_policy = ::scene_feed::vulkan_observer;
inline uint32_t VelocityRank(VkFormat format) noexcept {
  return ::scene_feed::live_policy::VelocityRank(scene::VelocityFormat(format).view);
}

// One per VkDevice. Static object metadata survives toggles: Vulkan cannot
// enumerate the descriptions of existing render passes when demand resumes.
class DepthSource {
  struct Image {
    uint64_t key;
    VkFormat format;
    VkExtent3D extent;
    VkSampleCountFlagBits samples;
  };
  struct View {
    VkImage image;
    VkFormat format;
    VkImageSubresourceRange range;
  };
  struct MotionAttachment {
    uint32_t index;
    VkFormat format;
    VkImageLayout layout;
    VkAttachmentLoadOp load;
  };
  struct MotionPlan {
    motion_policy::CopyPlan plan{1};
    uint64_t frame = 0;
  };
  struct Pass {
    scene::AttachmentDepthUse use;
    VkImage image{};
    VkFormat format{};
    VkImageLayout layout{};
    VkImageAspectFlags aspects{};
    VkOffset2D origin{};
    uint64_t frame = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkExtent2D image_extent{};
    uint32_t offset = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    bool before = false;
    uint32_t before_draws = 0;
#endif
  };
  struct Plane {
    VkDeviceMemory memory{};
    VkBuffer buffer{};
    VkDeviceSize bytes = 0;
    uint64_t lease = 0;
    DepthResolve::Slot resolve{};
  };
  struct Observation {
    scene::AttachmentDepthUse use;
    std::shared_ptr<Plane> plane, scratch;
    VkFormat format{};
    uint32_t pitch = 0, draws = 0;
    std::optional<bool> reversed;
    bool motion = false;
    VkImage camera_depth{};
    VkOffset2D camera_origin{};
    uint64_t camera_call = 0, camera_pass = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint32_t source_samples = 0;
    DepthProbe::Attempt attempt{};
    uint32_t segment = 0;
#endif
  };
  struct Batch {
    uint64_t frame = 0, submitted = 0;
    std::vector<Observation> uses;
  };
#if defined(NR_NEXUS_DEV_CONTROL)
  struct TraceAttachment {
    uint32_t index = 0, load = 0, store = 0, layout = 0, final_layout = 0;
  };
  struct TracePass {
    VkImage image{};
    TraceAttachment attachment;
    VkRect2D area{};
    uint32_t draws = 0;
    bool before = false, covered = false;
    std::optional<float> clear;
  };
#endif
  struct Recording {
    VkCommandPool pool{};
    bool foreign_replay = false, simultaneous = false, early_signal = false;
    Pass pass{}, motion{}, other_motion{};
    std::shared_ptr<scene::raster::Recording> raster;
    uint64_t camera_epoch = 0;
    // A LOAD pass can contribute to the same surviving depth as earlier draws in this recording.
    std::unordered_map<uint64_t, uint64_t> camera_segments;
    std::vector<std::shared_ptr<Batch>> batches;
#if defined(NR_NEXUS_DEV_CONTROL)
    TracePass trace;
    bool one_time = false;
#endif
  };
  struct Frame {
    uint64_t serial = 0;
    std::vector<std::pair<uint64_t, std::shared_ptr<Batch>>> submitted;
  };
  using Acquisition = std::pair<uint64_t, uint32_t>;
  using Census = scene::AttachmentDepthCensus;
  std::mutex mutex_;
  std::atomic_bool active_{false};
  std::unordered_map<VkImage, Image> images_;
  std::unordered_map<VkImageView, View> views_;
  std::unordered_map<VkRenderPass, scene::ClassicDepthAttachment> passes_;
  std::unordered_map<VkRenderPass, std::vector<uint32_t>> depth_discards_;
  std::unordered_map<VkImage, Image> motion_images_;
  std::unordered_map<VkImageView, View> motion_views_;
  std::unordered_map<VkRenderPass, std::vector<MotionAttachment>> motion_passes_;
  std::unordered_map<uint64_t, MotionPlan> motion_plans_;
  std::unordered_map<VkFramebuffer, std::vector<VkImageView>> framebuffers_;
  std::unordered_map<VkCommandPool, uint32_t> families_by_pool_;
  std::unordered_map<VkCommandBuffer, std::shared_ptr<Recording>> recordings_;
  std::set<Acquisition> acquisitions_;
  Frame interval_;
  Census census_;
#if defined(NR_NEXUS_DEV_CONTROL)
  DepthProbe stats_{};
  // Recording can run ahead of a Present. Keep the measurements with
  // the observation until the queue and replay checks accept its batch.
  void TraceAttempt(const Recording& recording, const Pass& pass, const Census::Copy& copy, Observation& observed) {
    ++stats_.msaa_attempts;
    observed.segment = copy.segment;
    observed.attempt = {
        .draws = pass.use.draws, .total = copy.draws, .ordinal = copy.ordinal, .expected = copy.expected,
        .samples = static_cast<uint32_t>(pass.samples), .one_time = recording.one_time, .replayable_family = recording.foreign_replay,
        .recorded = observed.plane || observed.scratch};
  }

  struct SelectionTrace {
    DepthProbe& stats;
    const Observation* first = nullptr;
    const Batch* first_batch = nullptr;

    void Consider(const Batch& batch, const Observation& observed) {
      if (!observed.attempt.samples) return;
      ++stats.msaa_submitted;
      auto& pair = stats.attempts;
      if (++pair.count > 2) return;
      const bool ready = observed.plane && !observed.plane->lease;
      if (!first) {
        first = &observed;
        first_batch = &batch;
        pair.first = observed.attempt;
        pair.first_ready = ready;
        return;
      }
      pair.second = observed.attempt;
      pair.second_ready = ready;
      pair.same_key = first->use.key == observed.use.key;
      pair.same_segment = pair.same_key && first->segment == observed.segment;
      pair.same_batch = first_batch == &batch;
      ++stats.paired;
      stats.same_batch += pair.same_batch;
      stats.paired_key += pair.same_key;
      stats.paired_segment += pair.same_segment;
      if (pair.first.total > pair.second.total) ++stats.first_gt;
      else ++stats.second_ge;
    }

    // Called only where the real consumer changes its selection. A
    // recorded plane may be leased already or lack a successful seal.
    void Selected(const Observation& observed) {
      auto& pair = stats.attempts;
      const auto current = observed.attempt.samples ? pair.count : 0u;
      if (pair.winner == 1 && current == 2) {
        ++stats.replaced_first;
        if (pair.first.total == pair.second.total) ++stats.replaced_equal;
      }
      pair.winner = current;
    }
  };

  // Observe only. Rejected image descriptions must never reach the copy path.
  std::unordered_map<VkImage, DepthProbe::Target> trace_images_;
  std::unordered_map<VkImageView, VkImage> trace_views_;
  std::unordered_map<VkRenderPass, TraceAttachment> trace_passes_;
  std::unordered_map<VkFramebuffer, VkImage> trace_buffers_;

  void BeginTrace(TracePass& trace, const VkRenderPassBeginInfo& info) {
    trace = {};
    const auto attachment = trace_passes_.find(info.renderPass);
    const auto fb = trace_buffers_.find(info.framebuffer);
    if (attachment == trace_passes_.end() || fb == trace_buffers_.end()) return;
    trace.image = fb->second;
    trace.attachment = attachment->second;
    trace.area = info.renderArea;
    trace.before = acquisitions_.empty();
    trace.covered = census_.Covers(info.renderArea.extent);
    if (trace.attachment.load == VK_ATTACHMENT_LOAD_OP_CLEAR && info.pClearValues
        && trace.attachment.index < info.clearValueCount)
      trace.clear = info.pClearValues[trace.attachment.index].depthStencil.depth;
  }

  static void TraceClear(DepthProbe::Target& target, float value) {
    ++target.clears;
    if (const auto direction = Census::ReversedFromClear(value))
      target.direction = *direction ? 2u : 1u;
  }

  void EndTrace(const TracePass& trace, const Pass& pass) {
    stats_.all_draws += trace.draws;
    const auto it = trace_images_.find(trace.image);
    if (it == trace_images_.end()) return;
    auto& target = it->second;
    target.draws += trace.draws;
    if (trace.covered) target.covered += trace.draws;
    if (trace.before) target.before += trace.draws;
    if (pass.image == trace.image) target.eligible += trace.draws;
    if (trace.clear) TraceClear(target, *trace.clear);
    if (trace.draws >= target.longest) {
      target.longest = trace.draws;
      target.load = trace.attachment.load;
      target.store = trace.attachment.store;
      target.layout = trace.attachment.layout;
      target.final_layout = trace.attachment.final_layout;
    }
    if (target.covered > stats_.peak.covered || (target.covered == stats_.peak.covered && target.draws >= stats_.peak.draws))
      stats_.peak = target;
  }
#endif
  uint64_t target_ = 0, queue_ = 0, serial_ = 0;
  VkExtent2D extent_{};
  bool want_depth_ = false, want_motion_ = false, compare_ = false;
  bool separate_depth_layouts_ = false;
  uint64_t motion_key_ = 0, motion_frame_ = 0;
  VkDevice device_{};
  VkPhysicalDevice physical_{};
  std::vector<uint32_t> families_, multi_queue_;
  PFN_vkGetDeviceProcAddr gdpa_{};
  PFN_vkGetPhysicalDeviceMemoryProperties memory_{};
  DepthResolve resolver_;
  // The recording owns the destination through resets and replays. A
  // separate lease protects an input still used by the source export slot.
  // Alternate inputs share the pool. Reserve only handles up front;
  // actual buffers are allocated on demand by the same lease owner.
  std::array<std::shared_ptr<Plane>, 16> planes_;
  std::array<std::shared_ptr<Plane>, 8> motion_planes_;
  inline static std::atomic_uint64_t next_id_{1};

  template <typename T>
  T Proc(const char* name) const { return std::bit_cast<T>(gdpa_(device_, name)); }

  void Free(Plane& p) {
    resolver_.Release(p.resolve);
    if (p.buffer) Proc<PFN_vkDestroyBuffer>("vkDestroyBuffer")(device_, p.buffer, nullptr);
    if (p.memory) Proc<PFN_vkFreeMemory>("vkFreeMemory")(device_, p.memory, nullptr);
    p = {};
  }

  std::shared_ptr<Plane> Reserve(VkDeviceSize bytes, bool motion = false) {
    auto pool = (motion ? std::span<std::shared_ptr<Plane>>(motion_planes_) : std::span<std::shared_ptr<Plane>>(planes_));
    if (!compare_) pool = pool.first(pool.size() / 2);
    for (const auto& p : pool) {
      if (p && p.use_count() == 1 && !p->lease && p->bytes >= bytes) return p;
    }
    const auto available = [](const auto& p) {
      return !p || (p.use_count() == 1 && !p->lease);
    };
    auto slot = std::ranges::find_if(pool, available);
    if (slot == pool.end()) {
      // Direct snapshots can outlive the last submission that collected seal jobs.
      CollectJobs();
      slot = std::ranges::find_if(pool, available);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (slot == pool.end() && !motion) ++stats_.depth_pool_busy;
#endif
      if (slot == pool.end()) return {};
      if (*slot && (*slot)->bytes >= bytes) return *slot;
    }
    if (!memory_) return {};
    if (!*slot) *slot = std::make_shared<Plane>();
    auto& p = **slot;
    Free(p);
    const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = families_.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = static_cast<uint32_t>(families_.size()), .pQueueFamilyIndices = families_.data()};
    if (Proc<PFN_vkCreateBuffer>("vkCreateBuffer")(device_, &info, nullptr, &p.buffer) != VK_SUCCESS) return {};
    VkMemoryRequirements req{};
    Proc<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(device_, p.buffer, &req);
    VkPhysicalDeviceMemoryProperties properties{};
    memory_(physical_, &properties);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
      const auto flags = properties.memoryTypes[i].propertyFlags;
      if (!(req.memoryTypeBits & (1u << i)) || (flags & VK_MEMORY_PROPERTY_PROTECTED_BIT)) continue;
      type = i;
      if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) break;
    }
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = type};
    if (type == UINT32_MAX
        || Proc<PFN_vkAllocateMemory>("vkAllocateMemory")(device_, &allocation, nullptr, &p.memory) != VK_SUCCESS
        || Proc<PFN_vkBindBufferMemory>("vkBindBufferMemory")(device_, p.buffer, p.memory, 0) != VK_SUCCESS) {
      Free(p);
      return {};
    }
    p.bytes = bytes;
    return *slot;
  }

  void Snapshot(VkCommandBuffer command, const Pass& pass, Observation& observation,
                const Batch* direct = nullptr) {
    const auto velocity = scene::VelocityFormat(pass.format);
    const uint32_t bytes = velocity.bytes ? velocity.bytes : (pass.format == VK_FORMAT_D16_UNORM ? 2u : 4u);
    const auto size = pass.use.extent;
    if (size.width > (UINT32_MAX - 3u) / bytes) return;
    observation.pitch = (size.width * bytes + 3u) & ~3u;
    const auto required = uint64_t{observation.pitch} * size.height;
    // A single recording submits these writes together. Its last equally
    // or better ranked snapshot wins at SEAL. Keep both recording points
    // but reuse the same private resolve and buffer, never a leased plane.
    if (direct && pass.samples != VK_SAMPLE_COUNT_1_BIT) {
      for (const auto& prior : std::views::reverse(direct->uses)) {
        if (!prior.plane || prior.motion || prior.use.key != pass.use.key) continue;
        if (prior.draws <= observation.draws && !prior.plane->lease && prior.plane->bytes >= required
            && prior.plane->resolve.Matches(pass.image, pass.format, pass.samples, pass.layout, pass.image_extent)) {
          observation.plane = prior.plane;
        }
        break;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool reuse = observation.plane != nullptr;
#endif
    if (!observation.plane) observation.plane = Reserve(required, observation.motion);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!observation.plane && pass.samples != VK_SAMPLE_COUNT_1_BIT) ++stats_.msaa_no_buffer;
#endif
    if (!observation.plane) return;
    auto source = pass.image;
    const bool multisampled = pass.samples != VK_SAMPLE_COUNT_1_BIT;
    if (multisampled) {
      source = resolver_.Record(observation.plane->resolve, command, source, pass.format, pass.samples, pass.layout,
                                pass.image_extent, {pass.origin, size});
      if (!source) {
#if defined(NR_NEXUS_DEV_CONTROL)
        ++stats_.msaa_no_resolve;
#endif
        observation.plane.reset();
        return;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!observation.motion) {
      ++stats_.snapshots;
      if (multisampled) ++stats_.msaa_resolves;
      if (reuse) ++stats_.msaa_reused;
      observation.source_samples = pass.samples;
    }
#endif
    const auto buffer = observation.plane->buffer;
    const auto barrier = Proc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    const auto copy = Proc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer");
    VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = pass.layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = pass.image, .subresourceRange = {pass.aspects, 0, 1, 0, 1}};
    VkBufferMemoryBarrier data{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buffer, .size = required};
    // The resolve pass has already restored the game image and made its
    // private single-sample output available for this transfer.
    const uint32_t transitions = multisampled ? 0u : 1u;
    barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 1, &data, transitions, transitions ? &image : nullptr);
    const VkImageAspectFlags aspect = observation.motion ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    const VkBufferImageCopy region{.bufferRowLength = observation.pitch / bytes,
        .imageSubresource = {aspect, 0, 0, 1},
        .imageOffset = {pass.origin.x, pass.origin.y, 0}, .imageExtent = {size.width, size.height, 1}};
    copy(command, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    std::swap(image.oldLayout, image.newLayout);
    std::swap(image.srcAccessMask, image.dstAccessMask);
    std::swap(data.srcAccessMask, data.dstAccessMask);
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 0, nullptr, 1, &data, transitions, transitions ? &image : nullptr);
  }

#include "depth_seal.hpp"

  // A game can record and submit offscreen work before WSI acquires the
  // output. Keep its recording bound to this activation, not an image index.
  uint64_t Interval() const noexcept {
    if (!acquisitions_.empty() && (acquisitions_.begin()->first != target_ || acquisitions_.rbegin()->first != target_))
      return 0;
    return interval_.serial;
  }

  static Observation& Observe(Recording& recording, uint64_t frame, Observation observation) {
    auto& batches = recording.batches;
    if (batches.empty() || batches.back()->frame != frame) {
      auto batch = std::make_shared<Batch>();
      batch->frame = frame;
      batches.push_back(std::move(batch));
    }
    return batches.back()->uses.emplace_back(std::move(observation));
  }

  void Stop() {
    camera.Stop();
    raster_pipelines.Enable(false);
    need_seal_.store(false, std::memory_order_release);
    active_.store(false, std::memory_order_release);
    target_ = queue_ = 0;
    acquisitions_.clear();
    interval_ = {};
    census_ = {};
    compare_ = want_depth_ = want_motion_ = false;
    motion_key_ = motion_frame_ = 0;
    motion_plans_.clear();
  }

 public:
  std::atomic_bool attached{false};
  CameraInputs camera;
  scene::raster::Pipelines raster_pipelines;

  void Bind(VkDevice device, VkPhysicalDevice physical, const VkDeviceCreateInfo& info, PFN_vkGetDeviceProcAddr proc,
            PFN_vkGetPhysicalDeviceMemoryProperties memory, PFN_vkGetPhysicalDeviceProperties2 properties,
            uint32_t api_version, PFN_vkGetPhysicalDeviceImageFormatProperties image_formats) {
    device_ = device;
    physical_ = physical;
    gdpa_ = proc;
    separate_depth_layouts_ = scene::SeparateDepthLayouts(info);
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node; node = node->pNext) {
      if (node->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
      const auto* data = reinterpret_cast<const VkLayerDeviceCreateInfo*>(node);
      if (data->function == VK_LOADER_DATA_CALLBACK) set_loader_data_ = data->u.pfnSetDeviceLoaderData;
    }
    // Reuse can span recordings from different families, even if a
    // foreign submission was rejected as input for the current output.
    try {
      for (uint32_t i = 0; i < info.queueCreateInfoCount; ++i) {
        const auto family = info.pQueueCreateInfos[i].queueFamilyIndex;
        const bool seen = std::ranges::find(families_, family) != families_.end();
        if (!seen) families_.push_back(family);
        // A protected-capable queue can also run ordinary submissions.
        // 02802 permits a second create-info for it within the same family.
        if (seen || info.pQueueCreateInfos[i].queueCount > 1) multi_queue_.push_back(family);
      }
      memory_ = memory;
      resolver_.Bind(device, physical, proc, memory, properties, api_version, info, families_, image_formats);
    } catch (...) { memory_ = nullptr; }
  }

  void Destroy() {
    vk_camera::Close(device_);
    for (auto& job : jobs_) ReleaseJob(job);
    for (const auto pool : {std::span<const std::shared_ptr<Plane>>(planes_),
                            std::span<const std::shared_ptr<Plane>>(motion_planes_)}) {
      for (const auto& plane : pool) {
        if (plane) Free(*plane);
      }
    }
  }

  void Acquire(uint64_t chain, uint32_t index) noexcept try {
    if (!active_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (chain == target_) ++stats_.acquisitions;
#endif
    if (target_) {
      acquisitions_.emplace(chain, index);
      if (chain == target_) census_.Back();
      if (chain != target_) {
        interval_.submitted.clear();
        camera.Finish(extent_);
      }
    }
  } catch (...) {}

  void Presented(VkQueue queue, const VkPresentInfoKHR& info) {
    if (!active_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    // A skipped frontend callback is still a frame boundary on this queue.
    if (reinterpret_cast<uintptr_t>(queue) == queue_) {
      camera.Finish(extent_);
      interval_.submitted.clear();
      ++motion_frame_;
    }
    for (uint32_t i = 0; i < info.swapchainCount; ++i) {
      const auto chain = std::bit_cast<uint64_t>(info.pSwapchains[i]);
      acquisitions_.erase({chain, info.pImageIndices[i]});
      if (chain == target_) interval_.submitted.clear();
    }
  }

  void Retire(uint64_t chain) {
    if (!chain || !active_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    if (target_ == chain) Stop();
    else std::erase_if(acquisitions_, [chain](const auto& entry) { return entry.first == chain; });
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  bool ReadProbe(DepthProbe& probe) noexcept try {
    std::lock_guard lock(mutex_);
    const auto request = probe.request;
    probe = stats_;
    probe.msaa_slots = static_cast<uint32_t>(std::ranges::count_if(planes_, [](const auto& plane) {
      return plane && plane->resolve.image;
    }));
    stats_.peak = {};
    stats_.all_draws = 0;
    for (auto& [_, item] : trace_images_)
      item = {.width = item.width, .height = item.height, .format = item.format, .samples = item.samples, .usage = item.usage};
    probe.request = request;
    probe.active = target_ && request.chain == target_ && request.queue == queue_;
    probe.images = static_cast<uint32_t>(images_.size());
    probe.views = static_cast<uint32_t>(views_.size());
    probe.passes = static_cast<uint32_t>(passes_.size());
    probe.framebuffers = static_cast<uint32_t>(framebuffers_.size());
    probe.tracked = static_cast<uint32_t>(census_.TrackedTargets());
    probe.selected = census_.HasSelection();
    probe.camera_owner = vk_camera::Owns(device_);
    probe.camera_active = camera.Epoch() != 0;
    probe.camera_maps = camera.maps.load(std::memory_order_relaxed);
    probe.camera_sets = camera.sets_bound.load(std::memory_order_relaxed);
    if (probe.camera_active) vk_camera::Describe(probe.camera_state, sizeof(probe.camera_state));
    return true;
  } catch (...) { return false; }
#endif

  bool Request(DepthRequest& request, MotionCandidate* motion = nullptr, SceneProjection* projection = nullptr,
               RasterRequest* raster = nullptr, AuditRequest* audit = nullptr, LayoutRequest* layouts = nullptr) noexcept try {
    std::lock_guard lock(mutex_);
    if (request.action == DepthRequest::Action::RELEASE) {
      if (!request.lease) return false;
      for (const auto pool : {std::span<const std::shared_ptr<Plane>>(planes_),
                              std::span<const std::shared_ptr<Plane>>(motion_planes_)}) {
        for (const auto& plane : pool) {
          if (plane && plane->lease == request.lease) {
            plane->lease = 0;
            return true;
          }
        }
      }
      return false;
    }
    if (!attached.load() || request.action != DepthRequest::Action::SEAL || !request.chain || !request.queue) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    stats_.attempts = {};
    stats_.camera_requested = projection && request.needed;
    stats_.lease_width = stats_.lease_height = stats_.lease_samples = stats_.lease_draws = 0;
#endif
    const bool unambiguous = Interval() != 0;
    const bool acquired = acquisitions_.erase({request.chain, request.index}) != 0;
    if ((!request.needed && !motion) || !request.width || !request.height) {
      if (request.chain == target_) Stop();
      return false;
    }
    const bool move = raster && request.needed && (raster->flags & RasterRequest::MOVE);
    if (raster) raster->jitter_u = raster->jitter_v = 0.f;
    if (request.chain != target_ || request.queue != queue_
        || request.width != extent_.width || request.height != extent_.height) {
      Stop();
      compare_ = audit != nullptr;
      target_ = request.chain;
      queue_ = request.queue;
      interval_.serial = ++serial_;
      extent_ = {request.width, request.height};
      census_.Advance(extent_, false);
      raster_pipelines.Enable(move);
      census_.PlanRaster(raster_pipelines.Active(), false, false);
      want_depth_ = request.needed != 0;
      want_motion_ = motion != nullptr;
      camera.Configure(device_, projection && want_depth_, extent_);
      active_.store(true, std::memory_order_release);
      return false;
    }
    want_depth_ = request.needed != 0;
    compare_ = audit != nullptr;
    if (audit) census_.Review(audit->feedback);
    if (want_motion_ && !motion) {
      motion_plans_.clear();
      motion_key_ = 0;
    }
    want_motion_ = motion != nullptr;
    camera.Configure(device_, projection && want_depth_, extent_);
    ++motion_frame_;
    auto submitted = std::exchange(interval_.submitted, {});
    if (!unambiguous || (!acquired && (!acquisitions_.empty() || submitted.empty()))) {
      raster_pipelines.Enable(false);
      census_.PlanRaster(false, false, false);
      camera.Finish(extent_);
      return false;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (acquired) ++stats_.matched;
    SelectionTrace selection{stats_};
#endif
    std::vector<scene::AttachmentDepthUse> uses;
    const Observation* best = nullptr;
    size_t best_end = 0;
    const Observation* best_motion = nullptr;
    // A submitted DXVK viewport shift is a property of the scene, not
    // the lease returned by the optional depth copy.
    scene::SubmittedRaster measured;
    Census::Pool motions;
    const auto rank = [&](const Observation& candidate) {
      return std::make_tuple(MotionRank(candidate.use.key, candidate.format), candidate.draws);
    };
    for (const auto& [order, batch] : submitted) {
      if (batch->submitted != order) continue;
      for (const auto& observation : batch->uses) {
        if (observation.motion) {
          if (motion && observation.plane && !observation.plane->lease && observation.draws) {
            if (audit) motions.Add(observation.use.key, observation.draws, true);
            if (!best_motion || rank(*best_motion) <= rank(observation)) best_motion = &observation;
          }
          continue;
        }
        if (raster) measured.Observe(observation.use);
        if (!want_depth_) continue;
        uses.push_back(observation.use);
#if defined(NR_NEXUS_DEV_CONTROL)
        selection.Consider(*batch, observation);
#endif
        const auto depth_rank = [&](const Observation& z) {
          return std::pair{!census_.OtherDepth(z.use.key), z.draws};
        };
        if (observation.plane && !observation.plane->lease && (!best || depth_rank(*best) <= depth_rank(observation))) {
#if defined(NR_NEXUS_DEV_CONTROL)
          selection.Selected(observation);
#endif
          best = &observation;
          best_end = uses.size();
        }
      }
    }
    const auto lease = [&](const Observation& entry) {
      entry.plane->lease = next_id_.fetch_add(1, std::memory_order_relaxed);
      return MotionCandidate{.buffer = std::bit_cast<uint64_t>(entry.plane->buffer),
          .generation = entry.use.key, .lease = entry.plane->lease,
          .width = entry.use.extent.width, .height = entry.use.extent.height,
          .format = static_cast<uint32_t>(entry.format), .row_bytes = entry.pitch};
    };
    // A clear may be submitted in another command buffer. Stop at the
    // snapshot's own position so a later clear never changes its direction.
    const auto direction = [&](const Observation& z, size_t end) {
      while (end) {
        const auto& use = uses[--end];
        if (use.key == z.use.key && use.clear) {
          if (const auto value = Census::ReversedFromClear(*use.clear)) return value;
        }
      }
      return z.reversed;
    };
    const auto main_direction = best ? direction(*best, best_end) : std::optional<bool>{};
    const Observation* other_motion = nullptr;
    const Observation* other_depth = nullptr;
    size_t other_end = 0;
    if (audit) {
      const auto other_key = best_motion ? census_.OtherMotion(motions, best_motion->use.key) : 0;
      size_t end = 0;
      for (const auto& [order, batch] : submitted) {
        if (batch->submitted != order) continue;
        for (const auto& item : batch->uses) {
          if (!item.motion && want_depth_) ++end;
          if (!item.plane || item.plane->lease || !item.draws) continue;
          if (item.motion) {
            if (other_key && item.use.key == other_key && (!other_motion || item.draws >= other_motion->draws))
              other_motion = &item;
          } else if (best && census_.Identity(item.use.key) != census_.Identity(best->use.key)
                     && (!other_depth || item.draws >= other_depth->draws)) {
            other_depth = &item;
            other_end = end;
          }
        }
      }
      if (best) {
        audit->depth_key = best->use.key;
        if (main_direction) audit->facts |= AuditRequest::DIRECTION_KNOWN;
      }
      if (measured.draws.Mixed()) audit->facts |= AuditRequest::JITTER_MIXED;
      else if (measured.Known()) audit->facts |= AuditRequest::JITTER_KNOWN;
    }
    // A serial is attached only to this exact depth copy. The observer
    // sees the original multisampled image even when the copy used a resolve.
    if (projection && best && best->camera_call && camera.Epoch()) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++stats_.camera_queries;
#endif
      vk_camera::Frame answer{};
      if (vk_camera::Of(best->camera_call, answer) && answer.placed)
        *projection = DepthProjection(answer, best->camera_origin, best->use.extent);
    }
    const auto camera_pass = (best ? best->camera_pass : 0);
    camera.Finish(extent_, (camera_pass ? best->camera_depth : VK_NULL_HANDLE), camera_pass);
    census_.Advance(extent_, false, uses);
    raster_pipelines.Enable(move);
    census_.PlanRaster(raster_pipelines.Active(), false, measured.draws.Mixed());
    if (raster) {
      const auto offset = measured.Uv();
      raster->jitter_u = offset[0];
      raster->jitter_v = offset[1];
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    stats_.submitted += static_cast<uint32_t>(uses.size());
    if (best) {
      ++stats_.leased;
      if (stats_.attempts.count >= 2) {
        if (stats_.attempts.winner == 1) ++stats_.won_first;
        else if (stats_.attempts.winner == 2) ++stats_.won_second;
        else if (stats_.attempts.winner > 2) ++stats_.won_later;
      }
      if (best->source_samples > 1) ++stats_.leased_msaa;
      stats_.lease_width = best->use.extent.width;
      stats_.lease_height = best->use.extent.height;
      stats_.lease_samples = best->source_samples;
      stats_.lease_draws = best->draws;
      if (projection && *projection) ++stats_.camera_answers;
    }
#endif
    if (best_motion) {
      motion_key_ = best_motion->use.key;
      *motion = lease(*best_motion);
      if (layouts) layouts->motion_layout = best_motion->use.site.Layout(best_motion->format, best_motion->use.peer_format);
    }
    if (other_motion) {
      audit->other_motion = lease(*other_motion);
      if (layouts) layouts->other_motion_layout = other_motion->use.site.Layout(other_motion->format, other_motion->use.peer_format);
    }
    if (!best) return best_motion || (audit && (measured.draws.moved || measured.draws.still));
    if (other_depth) {
      audit->other_depth = lease(*other_depth);
      const auto other_direction = direction(*other_depth, other_end);
      if (other_direction) audit->facts |= AuditRequest::OTHER_DIRECTION_KNOWN;
      if (scene_depth::RawInverted(other_direction)) audit->facts |= AuditRequest::OTHER_REVERSED;
    }
    request.width = best->use.extent.width;
    request.height = best->use.extent.height;
    request.format = static_cast<uint32_t>(best->format);
    request.row_bytes = best->pitch;
    request.reversed = scene_depth::RawInverted(main_direction);
    request.buffer = std::bit_cast<uint64_t>(best->plane->buffer);
    request.generation = census_.Identity(best->use.key);
    request.lease = best->plane->lease = next_id_.fetch_add(1, std::memory_order_relaxed);
    return true;
  } catch (...) { return false; }

  void ImageCreated(VkDevice, const VkImageCreateInfo* info, const VkAllocationCallbacks*, VkImage* image) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (info->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) {
      std::lock_guard lock(mutex_);
      try {
        trace_images_[*image] = {.width = info->extent.width, .height = info->extent.height,
            .format = static_cast<uint32_t>(info->format), .samples = static_cast<uint32_t>(info->samples), .usage = info->usage};
      } catch (...) {}
      ++stats_.created;
      if (info->samples != VK_SAMPLE_COUNT_1_BIT) ++stats_.multisampled;
      if (!(info->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) ++stats_.no_transfer;
      // Images often predate the output. Prefer a large non-square declaration over a shadow map.
      const auto width = info->extent.width, height = info->extent.height;
      if ((width != height && stats_.width == stats_.height)
          || ((width != height) == (stats_.width != stats_.height)
              && uint64_t{width} * height >= uint64_t{stats_.width} * stats_.height)) {
        stats_.width = width;
        stats_.height = height;
        stats_.format = static_cast<uint32_t>(info->format);
        stats_.samples = info->samples;
        stats_.usage = info->usage;
      }
    }
#endif
    if (info->imageType != VK_IMAGE_TYPE_2D || info->arrayLayers != 1 || info->mipLevels != 1
        || (info->flags & VK_IMAGE_CREATE_PROTECTED_BIT)) return;
    const bool direct = info->samples == VK_SAMPLE_COUNT_1_BIT && (info->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    // A separate pass loads the stored attachment. Only its private 1x
    // destination needs TRANSFER_SRC. No custom sample locations are replayed.
    const bool resolve = info->samples != VK_SAMPLE_COUNT_1_BIT && resolver_.Supported()
        && !(info->usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)
        && !(info->flags & (VK_IMAGE_CREATE_ALIAS_BIT | VK_IMAGE_CREATE_SPARSE_BINDING_BIT
                            | VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT | VK_IMAGE_CREATE_SUBSAMPLED_BIT_EXT));
    const bool depth = (direct || resolve) && scene::NativeDepthPassFormat(info->format)
        && (info->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    const bool motion = direct && VelocityRank(info->format) && (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
        && !(info->usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)
        && !(info->flags & (VK_IMAGE_CREATE_ALIAS_BIT | VK_IMAGE_CREATE_SPARSE_BINDING_BIT));
    if (!depth && !motion) return;
    std::lock_guard lock(mutex_);
    auto& images = (depth ? images_ : motion_images_);
    images.insert_or_assign(*image, Image{next_id_.fetch_add(1, std::memory_order_relaxed), info->format, info->extent, info->samples});
  }

  void ImageDestroyed(VkDevice, VkImage image, const VkAllocationCallbacks*) {
    std::lock_guard lock(mutex_);
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_images_.erase(image);
#endif
    auto previous = images_.extract(image);
    if (previous) {
      if (previous.mapped().samples != VK_SAMPLE_COUNT_1_BIT) {
        for (const auto& plane : planes_) {
          if (plane) resolver_.Forget(plane->resolve, image);
        }
      }
      census_.Forget(previous.mapped().key);
    }
    if (const auto motion = motion_images_.extract(image)) {
      const auto key = motion.mapped().key;
      motion_plans_.erase(key);
      if (motion_key_ == key) motion_key_ = 0;
    }
  }

  void ViewCreated(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView* view) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (info->subresourceRange.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) {
      std::lock_guard lock(mutex_);
      try {
        if (trace_images_.contains(info->image)) trace_views_[*view] = info->image;
      } catch (...) {}
    }
#endif
    const bool depth = scene::NativeDepthPassFormat(info->format);
    const bool motion = VelocityRank(info->format) != 0;
    if (!depth && !motion) return;
    std::lock_guard lock(mutex_);
    auto& images = (depth ? images_ : motion_images_);
    auto& views = (depth ? views_ : motion_views_);
    if (images.contains(info->image)) views[*view] = {info->image, info->format, info->subresourceRange};
  }

  void ViewDestroyed(VkDevice, VkImageView view, const VkAllocationCallbacks*) {
    std::lock_guard lock(mutex_);
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_views_.erase(view);
#endif
    views_.erase(view);
    motion_views_.erase(view);
  }

  template <typename Info>
  void PassCreated(VkDevice, const Info* info, const VkAllocationCallbacks*, VkRenderPass* pass) {
    const auto declared = scene::ClassicDepthPass(*info);
#if defined(NR_NEXUS_DEV_CONTROL)
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
      const auto* ref = info->pSubpasses[i].pDepthStencilAttachment;
      if (!ref || ref->attachment >= info->attachmentCount) continue;
      const auto& a = info->pAttachments[ref->attachment];
      std::lock_guard lock(mutex_);
      try {
        trace_passes_[*pass] = {ref->attachment, static_cast<uint32_t>(a.loadOp), static_cast<uint32_t>(a.storeOp),
            static_cast<uint32_t>(ref->layout), static_cast<uint32_t>(a.finalLayout)};
      } catch (...) {}
      break;
    }
    for (uint32_t i = 0; i < info->attachmentCount; ++i) {
      const auto& attachment = info->pAttachments[i];
      if (!scene::NativeDepthPassFormat(attachment.format)) continue;
      std::lock_guard lock(mutex_);
      ++stats_.declared;
      if (attachment.storeOp == VK_ATTACHMENT_STORE_OP_STORE) ++stats_.stored;
    }
#endif
    const bool depth = declared.size() == 1 && declared.front().writable && !declared.front().separate_stencil
        && (declared.front().samples == VK_SAMPLE_COUNT_1_BIT || resolver_.Supported());
    // Adapted from MFG Unlocker vulkan_observer.cpp, ReadPass and Present
    // (Copyright (c) 2026 Michael Robles, MIT). An attachment is only a
    // candidate. The picture audit must establish its encoding and direction.
    std::vector<MotionAttachment> colors;
    if (info->pAttachments && info->pSubpasses) {
      const auto readable_end = [](VkImageLayout layout) {
        switch (layout) {
          case VK_IMAGE_LAYOUT_GENERAL:
          case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
          case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
          case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
          case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
          case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL:
          case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL: return true;
          default: return false;
        }
      };
      for (uint32_t sub = 0; sub < info->subpassCount; ++sub) {
        const auto& subpass = info->pSubpasses[sub];
        if (!subpass.pColorAttachments) continue;
        if constexpr (requires { subpass.viewMask; }) {
          if (subpass.viewMask) continue;
        }
        for (uint32_t color = 0; color < subpass.colorAttachmentCount; ++color) {
          const auto& ref = subpass.pColorAttachments[color];
          if (ref.attachment >= info->attachmentCount) continue;
          if (ref.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL && ref.layout != VK_IMAGE_LAYOUT_GENERAL
              && ref.layout != VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL) continue;
          const auto& attachment = info->pAttachments[ref.attachment];
          if (!VelocityRank(attachment.format) || attachment.samples != VK_SAMPLE_COUNT_1_BIT
              || attachment.storeOp != VK_ATTACHMENT_STORE_OP_STORE || (attachment.flags & VK_ATTACHMENT_DESCRIPTION_MAY_ALIAS_BIT)
              || !readable_end(attachment.finalLayout)
              || std::ranges::find(colors, ref.attachment, &MotionAttachment::index) != colors.end()) continue;
          colors.push_back({ref.attachment, attachment.format, attachment.finalLayout, attachment.loadOp});
        }
      }
    }
    // Some explicit clears or discards cannot themselves supply a depth snapshot.
    std::vector<uint32_t> discards;
    if (info->pAttachments && info->pSubpasses) {
      for (const auto& subpass : std::span(info->pSubpasses, info->subpassCount)) {
        const auto* ref = subpass.pDepthStencilAttachment;
        if (!ref || ref->attachment >= info->attachmentCount) continue;
        const auto& a = info->pAttachments[ref->attachment];
        if (!scene::NativeDepthPassFormat(a.format)) continue;
        const bool read_only = ref->layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            || ref->layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
            || ref->layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL
            || ref->layout == VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
        const bool retained = a.storeOp == VK_ATTACHMENT_STORE_OP_STORE
            || (read_only && a.storeOp == VK_ATTACHMENT_STORE_OP_NONE);
        if ((a.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && retained)
            || std::ranges::find(discards, ref->attachment) != discards.end()) continue;
        discards.push_back(ref->attachment);
      }
    }
    if (!depth && colors.empty() && discards.empty()) return;
    std::lock_guard lock(mutex_);
    if (!discards.empty()) depth_discards_.insert_or_assign(*pass, std::move(discards));
    if (depth) passes_.insert_or_assign(*pass, declared.front());
    if (!colors.empty()) motion_passes_.insert_or_assign(*pass, std::move(colors));
  }

  void PassDestroyed(VkDevice, VkRenderPass pass, const VkAllocationCallbacks*) {
    std::lock_guard lock(mutex_);
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_passes_.erase(pass);
#endif
    passes_.erase(pass);
    depth_discards_.erase(pass);
    motion_passes_.erase(pass);
  }

  void FramebufferCreated(VkDevice, const VkFramebufferCreateInfo* info, const VkAllocationCallbacks*, VkFramebuffer* fb) {
    if (!info->pAttachments || (info->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT)) return;
    std::lock_guard lock(mutex_);
    const auto views = std::span(info->pAttachments, info->attachmentCount);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (const auto at = trace_passes_.find(info->renderPass); at != trace_passes_.end() && at->second.index < views.size()) {
      const auto view = trace_views_.find(views[at->second.index]);
      try {
        if (view != trace_views_.end()) trace_buffers_[*fb] = view->second;
      } catch (...) {}
    }
#endif
    if (std::ranges::any_of(views, [&](auto view) { return views_.contains(view) || motion_views_.contains(view); })) {
      framebuffers_[*fb].assign(views.begin(), views.end());
    }
  }

  void FramebufferDestroyed(VkDevice, VkFramebuffer fb, const VkAllocationCallbacks*) {
    std::lock_guard lock(mutex_);
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_buffers_.erase(fb);
#endif
    framebuffers_.erase(fb);
  }

  void PoolCreated(VkDevice, const VkCommandPoolCreateInfo* info, const VkAllocationCallbacks*, VkCommandPool* pool) {
    if (info->flags & VK_COMMAND_POOL_CREATE_PROTECTED_BIT) return;
    std::lock_guard lock(mutex_);
    families_by_pool_[*pool] = info->queueFamilyIndex;
  }

  void Allocate(VkDevice, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* commands) {
    if (info->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY) return;
    std::lock_guard lock(mutex_);
    if (!families_by_pool_.contains(info->commandPool)) return;
    for (uint32_t i = 0; i < info->commandBufferCount; ++i) {
      auto entry = std::make_shared<Recording>();
      entry->pool = info->commandPool;
      recordings_[commands[i]] = std::move(entry);
    }
  }

  void Release(VkDevice, VkCommandPool, uint32_t count, const VkCommandBuffer* commands) {
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < count; ++i) recordings_.erase(commands[i]);
  }

  void DestroyPool(VkDevice, VkCommandPool pool, const VkAllocationCallbacks*) {
    std::lock_guard lock(mutex_);
    families_by_pool_.erase(pool);
    std::erase_if(recordings_, [pool](const auto& item) { return item.second->pool == pool; });
  }

  void ResetPool(VkDevice, VkCommandPool pool, VkCommandPoolResetFlags) {
    std::lock_guard lock(mutex_);
    for (const auto& [_, recording] : recordings_) {
      if (recording->pool == pool) *recording = Recording{.pool = pool};
    }
  }

  void Reset(VkCommandBuffer command, VkCommandBufferResetFlags) {
    std::lock_guard lock(mutex_);
    if (const auto it = recordings_.find(command); it != recordings_.end())
      *it->second = Recording{.pool = it->second->pool};
  }

  void Begin(VkCommandBuffer command, const VkCommandBufferBeginInfo* info) {
    std::lock_guard lock(mutex_);
    if (const auto it = recordings_.find(command); it != recordings_.end()) {
      auto& recording = *it->second;
      // VUIDs 00071/00074 and 03875/03878 constrain the production
      // recording, not the later export read. Only its own pool family
      // can replay it on another queue while that read is outstanding.
      const auto family = families_by_pool_.at(recording.pool);
      recording = Recording{.pool = recording.pool,
          .foreign_replay = !(info->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)
              && std::ranges::find(multi_queue_, family) != multi_queue_.end(),
          .simultaneous = (info->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) != 0,
          .camera_epoch = camera.Epoch()};
#if defined(NR_NEXUS_DEV_CONTROL)
      recording.one_time = (info->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) != 0;
#endif
      if (recording.camera_epoch) vk_camera::Begun(command, info);
    }
  }

  template <typename T>
  void BeginPass(VkCommandBuffer command, const VkRenderPassBeginInfo* info, T) {
    if (!active_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    const auto record = recordings_.find(command);
    if (record == recordings_.end()) return;
    auto& pass = record->second->pass;
    auto& motion = record->second->motion;
    pass = {};
    record->second->other_motion = motion = {};
    const auto& area = info->renderArea;
#if defined(NR_NEXUS_DEV_CONTROL)
    BeginTrace(record->second->trace, *info);
    ++stats_.begins;
    if (census_.Covers(area.extent)) {
      ++stats_.covered;
      if (acquisitions_.size() > 1) ++stats_.ambiguous;
      if (const auto candidate = passes_.find(info->renderPass); candidate != passes_.end()) {
        ++stats_.declared_uses;
        const auto& depth = candidate->second;
        const auto fb = framebuffers_.find(info->framebuffer);
        if (fb != framebuffers_.end() && depth.index < fb->second.size() && views_.contains(fb->second[depth.index])) {
          ++stats_.bound;
          if (acquisitions_.empty()) {
            pass.before = true;
            ++stats_.before;
            if (depth.load == VK_ATTACHMENT_LOAD_OP_CLEAR && depth.index < info->clearValueCount && info->pClearValues)
              ++stats_.before_clears;
          }
        }
      }
    }
#endif
    const auto interval = Interval();
    const bool covered = interval && census_.Covers(area.extent);
    const auto entry = covered && want_depth_ ? passes_.find(info->renderPass) : passes_.end();
    const auto motion_pass = covered && want_motion_ ? motion_passes_.find(info->renderPass) : motion_passes_.end();
    const bool collect = entry != passes_.end() || motion_pass != motion_passes_.end();
    auto& segments = record->second->camera_segments;
    const bool watching = record->second->camera_epoch && record->second->camera_epoch == camera.Epoch();
    const auto discard = watching && !segments.empty() ? depth_discards_.find(info->renderPass) : depth_discards_.end();
    if (!collect && discard == depth_discards_.end()) return;
    std::span<const VkImageView> attachments;
    if (const auto fb = framebuffers_.find(info->framebuffer); fb != framebuffers_.end()) {
      attachments = fb->second;
    } else {
      for (auto* next = static_cast<const VkBaseInStructure*>(info->pNext); next; next = next->pNext) {
        if (next->sType != VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) continue;
        const auto* named = reinterpret_cast<const VkRenderPassAttachmentBeginInfo*>(next);
        if (named->pAttachments) attachments = {named->pAttachments, named->attachmentCount};
        break;
      }
    }
    if (discard != depth_discards_.end()) {
      for (const auto index : discard->second) {
        if (index >= attachments.size()) continue;
        const auto view = views_.find(attachments[index]);
        if (view == views_.end()) continue;
        if (const auto image = images_.find(view->second.image); image != images_.end()) segments.erase(image->second.key);
      }
    }
    if (!collect) return;
    if (motion_pass != motion_passes_.end()) {
      for (const auto& a : motion_pass->second) {
        if (a.index >= attachments.size()) continue;
        const auto view = motion_views_.find(attachments[a.index]);
        if (view == motion_views_.end() || view->second.format != a.format) continue;
        ChooseMotion(motion, record->second->other_motion, view->second, area, interval,
            {.index = a.index, .count = static_cast<uint32_t>(attachments.size()), .layout = a.layout}, a.load);
      }
    }
    if (!want_depth_ || entry == passes_.end()) return;
    const auto& a = entry->second;
    if (a.index >= attachments.size()) return;
    const auto view = views_.find(attachments[a.index]);
    if (view == views_.end() || view->second.format != a.format) return;
    ChooseDepth(command, *record->second, view->second, area, interval, a, static_cast<uint32_t>(attachments.size()));
    if (pass.image && a.load == VK_ATTACHMENT_LOAD_OP_CLEAR && info->pClearValues && a.index < info->clearValueCount)
      pass.use.clear = info->pClearValues[a.index].depthStencil.depth;
  }

  std::tuple<bool, bool, bool, uint32_t> MotionRank(uint64_t key, VkFormat format) const noexcept {
    return std::tuple{!census_.RejectedMotion(key), census_.PreferredMotion() == key,
                      key == motion_key_, VelocityRank(format)};
  }

  void ChooseMotion(Pass& motion, Pass& other, const View& v, VkRect2D area, uint64_t interval,
                    const scene::AttachmentSite& site, VkAttachmentLoadOp load) {
    const auto resource = motion_images_.find(v.image);
    if (resource == motion_images_.end() || resource->second.format != v.format) return;
    const auto& image = resource->second;
    if (v.range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || v.range.baseMipLevel || v.range.baseArrayLayer
        || area.offset.x < 0 || area.offset.y < 0
        || uint64_t(area.offset.x) + area.extent.width > image.extent.width
        || uint64_t(area.offset.y) + area.extent.height > image.extent.height) return;
    if (motion.image == v.image || other.image == v.image) return;
    Pass candidate{.use = {.key = image.key, .extent = area.extent, .site = site}, .image = v.image, .format = v.format,
        .layout = site.layout, .aspects = VK_IMAGE_ASPECT_COLOR_BIT, .origin = area.offset, .frame = interval};
    if (load == VK_ATTACHMENT_LOAD_OP_CLEAR) candidate.use.clear = 0.f;
    const auto rank = [&](const Pass& pass) { return MotionRank(pass.use.key, pass.format); };
    if (!motion.image || rank(candidate) > rank(motion)) std::swap(candidate, motion);
    if (compare_ && candidate.image && (!other.image || rank(candidate) > rank(other))) other = candidate;
  }

  void ChooseDepth(VkCommandBuffer command, Recording& recording, const View& v, VkRect2D area, uint64_t interval,
                   const scene::ClassicDepthAttachment& a, uint32_t count, bool dynamic = false, bool same_stencil = false) {
    const auto resource = images_.find(v.image);
    if (resource == images_.end() || resource->second.format != a.format || (!dynamic && resource->second.samples != a.samples)) return;
    const auto& image = resource->second;
    if (area.offset.x < 0 || area.offset.y < 0
        || uint64_t(area.offset.x) + area.extent.width > image.extent.width
        || uint64_t(area.offset.y) + area.extent.height > image.extent.height) return;
    VkImageAspectFlags aspects = v.range.aspectMask;
    if (dynamic) {
      const bool packed_msaa = a.format == VK_FORMAT_D24_UNORM_S8_UINT && image.samples != VK_SAMPLE_COUNT_1_BIT;
      // The existing MSAA resolver loads both aspects of a packed image.
      if (packed_msaa && separate_depth_layouts_ && !same_stencil) return;
      aspects = scene::DynamicDepthAspects(a.format, a.final_layout, separate_depth_layouts_ && !packed_msaa);
      if (!aspects) return;
    } else {
      if (a.format == VK_FORMAT_D24_UNORM_S8_UINT) {
        aspects = scene::NativeDepthAttachmentFinal(a.format, v.format, a.final_layout, v.range, a.separate_stencil, true).aspects;
      }
      if (!scene::AttachmentDepthLayout(a.format, a.final_layout, aspects)) return;
    }
    auto& pass = recording.pass;
    pass = {.use = {.key = image.key, .extent = area.extent, .format = a.format,
                    .site = {.index = (dynamic ? VK_ATTACHMENT_UNUSED : a.index), .count = count,
                             .layout = a.final_layout, .samples = image.samples, .dynamic = dynamic}},
        .image = v.image, .format = a.format,
        .layout = a.final_layout, .aspects = aspects, .origin = area.offset, .frame = interval,
        .samples = image.samples, .image_extent = {image.extent.width, image.extent.height},
#if defined(NR_NEXUS_DEV_CONTROL)
        .before = pass.before,
#endif
    };
    pass.offset = census_.BeginRaster(pass.use.key);
    if (recording.camera_epoch && recording.camera_epoch == camera.Epoch()) {
      auto& segment = recording.camera_segments[pass.use.key];
      segment = vk_camera::PassBegins(command, pass.image, area.extent.width, area.extent.height,
                                     a.load == VK_ATTACHMENT_LOAD_OP_LOAD ? segment : 0);
    }
  }

  // MFG Unlocker 1f02ce2 vulkan_observer.cpp, RenderingBegins. Copyright
  // (c) 2026 Michael Robles, MIT. A resumed pass continues the stored run.
  bool BeginDynamic(VkCommandBuffer command, const VkRenderingInfo* info) noexcept try {
    if (!info || !active_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(mutex_);
    const auto at = recordings_.find(command);
    if (at == recordings_.end()) return false;
    auto& recording = *at->second;
    recording.pass = {};
    recording.other_motion = recording.motion = {};
    const auto interval = Interval();
    const auto area = info->renderArea;
    if (!interval || info->viewMask || info->layerCount != 1 || !census_.Covers(area.extent)) return false;
    const bool resumed = (info->flags & VK_RENDERING_RESUMING_BIT) != 0;
    const bool suspended = (info->flags & VK_RENDERING_SUSPENDING_BIT) != 0;
    auto& motion = recording.motion;
    if (want_motion_ && info->pColorAttachments) {
      for (uint32_t index = 0; index < info->colorAttachmentCount; ++index) {
        const auto& color = info->pColorAttachments[index];
        if (!color.imageView || (!suspended && color.storeOp != VK_ATTACHMENT_STORE_OP_STORE)) continue;
        const auto view = motion_views_.find(color.imageView);
        if (view == motion_views_.end()) continue;
        ChooseMotion(motion, recording.other_motion, view->second, area, interval,
                     {.index = index, .count = info->colorAttachmentCount, .layout = color.imageLayout, .dynamic = true},
                     resumed ? VK_ATTACHMENT_LOAD_OP_LOAD : color.loadOp);
      }
      recording.other_motion.use.suspended = motion.use.suspended = suspended;
    }
    const auto* z = info->pDepthAttachment;
    if (!want_depth_ || !z || !z->imageView) return false;
    const auto view = views_.find(z->imageView);
    if (view == views_.end()) return false;
    if (z->storeOp != VK_ATTACHMENT_STORE_OP_STORE && z->storeOp != VK_ATTACHMENT_STORE_OP_DONT_CARE) {
      if (const auto image = images_.find(view->second.image); image != images_.end())
        recording.camera_segments.erase(image->second.key);
      return false;
    }
    const auto* stencil = info->pStencilAttachment;
    const bool joint = stencil && stencil->imageView == z->imageView && stencil->imageLayout == z->imageLayout;
    ChooseDepth(command, recording, view->second, area, interval,
                {.format = view->second.format, .final_layout = z->imageLayout,
                 .load = resumed ? VK_ATTACHMENT_LOAD_OP_LOAD : z->loadOp}, info->colorAttachmentCount, true, joint);
    auto& pass = recording.pass;
    if (!pass.image) return false;
    pass.use.suspended = suspended;
    if (!resumed && z->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) pass.use.clear = z->clearValue.depthStencil.depth;
    return true;
  } catch (...) { return false; }

  // Adapted from MFG Unlocker vulkan_observer.cpp, ClearedInside/ClearedDepth
  // (Copyright (c) 2026 Michael Robles, MIT). Keep the image identity and
  // draw segment, but learn direction only from a submitted depth clear.
  void ClearedInside(VkCommandBuffer command, uint32_t count, const VkClearAttachment* attachments,
                     uint32_t rect_count, const VkClearRect* rects) {
    if (!active_.load(std::memory_order_acquire) || !attachments || !rects) return;
    const auto clears = std::span(attachments, count);
    const auto depth = std::ranges::find_if(clears, [](const auto& attachment) {
      return attachment.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT;
    });
    if (depth == clears.end()) return;
    std::lock_guard lock(mutex_);
    const auto it = recordings_.find(command);
    if (it == recordings_.end()) return;
    const auto full = [&](VkRect2D area) {
      return std::ranges::any_of(std::span(rects, rect_count), [&](const VkClearRect& region) {
        const auto& rect = region.rect;
        return !region.baseArrayLayer && region.layerCount && rect.offset.x == area.offset.x && rect.offset.y == area.offset.y
            && rect.extent.width == area.extent.width && rect.extent.height == area.extent.height;
      });
    };
#if defined(NR_NEXUS_DEV_CONTROL)
    auto& trace = it->second->trace;
    if (trace.image && full(trace.area)) {
      trace.clear = depth->clearValue.depthStencil.depth;
      if (trace.before && trace.covered) ++stats_.before_clears;
    }
#endif
    auto& pass = it->second->pass;
    if (!pass.image || pass.frame != Interval() || !full({pass.origin, pass.use.extent})) return;
    // Earlier draws count for scene selection, never for the surviving pixels.
    if (pass.use.draws) {
      Observe(*it->second, pass.frame, {.use = pass.use, .format = pass.format});
      pass.use.draws = 0;
      pass.use.jitter = {};
    }
    // With a LOAD, the clear can discard previous geometry even if nothing
    // has drawn in this render pass yet.
    if (it->second->camera_epoch && it->second->camera_epoch == camera.Epoch()) {
      vk_camera::PassEnds(command);
      it->second->camera_segments[pass.use.key] =
          vk_camera::PassBegins(command, pass.image, pass.use.extent.width, pass.use.extent.height);
    }
    const float value = depth->clearValue.depthStencil.depth;
    if (Census::ReversedFromClear(value)) {
      pass.use.clear = value;
    } else {
      census_.End({.key = pass.use.key, .extent = pass.use.extent, .clear = value});
    }
  }

  void ClearedDepth(VkCommandBuffer command, VkImage image, VkImageLayout, const VkClearDepthStencilValue* value,
                    uint32_t count, const VkImageSubresourceRange* ranges) {
    if (!active_.load(std::memory_order_acquire) || !value || !ranges) return;
    // Tracked images have exactly one mip and layer. REMAINING also covers them.
    if (!std::ranges::any_of(std::span(ranges, count), [](const VkImageSubresourceRange& range) {
          return (range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) && !range.baseMipLevel && range.levelCount
              && !range.baseArrayLayer && range.layerCount;
        })) return;
    std::lock_guard lock(mutex_);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (const auto trace = trace_images_.find(image); trace != trace_images_.end()) {
      TraceClear(trace->second, value->depth);
      if (acquisitions_.empty() && census_.Covers({trace->second.width, trace->second.height})) ++stats_.before_clears;
    }
#endif
    const auto frame = Interval();
    const auto record = recordings_.find(command);
    const auto resource = images_.find(image);
    if (!want_depth_ || !frame || record == recordings_.end() || resource == images_.end()) return;
    const auto& target = resource->second;
    record->second->camera_segments.erase(target.key);
    const VkExtent2D extent{target.extent.width, target.extent.height};
    if (!census_.Covers(extent)) return;
    const scene::AttachmentDepthUse clear{.key = target.key, .extent = extent, .clear = value->depth};
    census_.End(clear);
    if (!Census::ReversedFromClear(value->depth)) return;
    Observe(*record->second, frame, {.use = clear, .format = target.format});
#if defined(NR_NEXUS_DEV_CONTROL)
    ++stats_.clears;
#endif
  }

  // Recording itself has Vulkan's external command-buffer synchronization.
  // Hold only a weak TLS cache so free and pool reset can retire every use.
  std::shared_ptr<Recording> RecordingOf(VkCommandBuffer command) {
    thread_local VkCommandBuffer previous{};
    thread_local std::weak_ptr<Recording> cached;
    auto record = command == previous ? cached.lock() : nullptr;
    if (!record) {
      std::lock_guard lock(mutex_);
      const auto it = recordings_.find(command);
      if (it == recordings_.end()) return {};
      record = it->second;
      cached = record;
      previous = command;
    }
    return record;
  }

  scene::raster::Recording* Raster(VkCommandBuffer command) {
    if (!raster_pipelines.Active()) return nullptr;
    const auto record = RecordingOf(command);
    if (!record) return nullptr;
    if (!record->raster) record->raster = std::make_shared<scene::raster::Recording>();
    return record->raster.get();
  }

  void PipelineBound(VkCommandBuffer command, VkPipelineBindPoint point, VkPipeline pipeline) {
    if (point != VK_PIPELINE_BIND_POINT_GRAPHICS) return;
    if (auto* raster = Raster(command)) raster->pipeline = raster_pipelines.Bits(pipeline);
  }

  void DepthTest(VkCommandBuffer command, VkBool32 enabled) {
    if (auto* raster = Raster(command)) raster->depth_test = enabled != 0;
  }

  void DepthCompare(VkCommandBuffer command, VkCompareOp op) {
    if (auto* raster = Raster(command)) raster->any_depth = motion_policy::AnyDepth(op);
  }

  void Count(VkCommandBuffer command, uint32_t draws) {
    if (!active_.load(std::memory_order_acquire) || !draws) return;
    const auto record = RecordingOf(command);
    if (!record) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    record->trace.draws += draws;
    if (record->pass.before) record->pass.before_draws += draws;
#endif
    if (record->pass.image) {
      record->pass.use.draws += draws;
      auto& pass = record->pass;
      if (pass.offset) {
        if (!record->raster) pass.use.jitter.Add(0, draws, pass.offset);
        else record->raster->Drawing(command, pass.use.extent, raster_pipelines.Active() ? pass.offset : 0,
                                     draws, pass.use.jitter);
      }
      if (record->camera_epoch && record->camera_epoch == camera.Epoch()) vk_camera::Drawn(command, draws);
    }
    if (record->motion.image) record->motion.use.draws += draws;
    if (record->other_motion.image) record->other_motion.use.draws += draws;
  }

  template <typename... Rest>
  void Draw(VkCommandBuffer command, uint32_t vertices, uint32_t instances, Rest...) {
    Count(command, vertices && instances ? 1u : 0u);
  }

  void Indirect(VkCommandBuffer command, VkBuffer, VkDeviceSize, uint32_t draws, uint32_t) {
    Count(command, draws);
  }

  template <typename... Rest>
  void EndPass(VkCommandBuffer command, Rest...) {
    // An already moved pass may straddle a disable. Restore the application's
    // exact viewport even if the next acquire no longer requests observation.
    if (raster_pipelines.Observed()) {
      if (const auto record = RecordingOf(command); record && record->raster) record->raster->Put(command, {}, 0);
    }
    if (!active_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    const auto it = recordings_.find(command);
    if (it == recordings_.end()) return;
    auto& recording = *it->second;
    auto pass = std::exchange(recording.pass, Pass{});
    pass.use.peer_format = recording.motion.format;
    pass.use.peer_index = recording.motion.use.site.index;
    const bool watching = pass.image && recording.camera_epoch && recording.camera_epoch == camera.Epoch();
    if (watching) vk_camera::PassEnds(command);
#if defined(NR_NEXUS_DEV_CONTROL)
    EndTrace(std::exchange(recording.trace, TracePass{}), pass);
    stats_.before_draws += pass.before_draws;
#endif
    const auto interval = Interval();
    const auto record_snapshot = [&](const Pass& input, Observation& observed) {
      if (!recording.foreign_replay) {
        Snapshot(command, input, observed, recording.batches.back().get());
        return;
      }
      if (recording.simultaneous || !set_loader_data_) return;
      CollectJobs();
      Snapshot(command, input, observed);
      observed.scratch = std::move(observed.plane);
      if (observed.scratch) {
        recording.early_signal = false;
        need_seal_.store(true, std::memory_order_release);
      }
    };
    uint64_t primary = 0;
    for (auto* field : {&recording.motion, &recording.other_motion}) {
      const auto motion = std::exchange(*field, Pass{});
      if (!want_motion_ || !motion.image || motion.frame != interval || !motion.use.draws) continue;
      if (primary) {
        Census::Pool alternatives;
        alternatives.Add(motion.use.key, motion.use.draws, true);
        if (!census_.OtherMotion(alternatives, primary)) continue;
      }
      auto& plan = motion_plans_[motion.use.key];
      if (plan.frame != motion_frame_) {
        plan.plan.Present();
        plan.frame = motion_frame_;
      }
      if (motion.use.clear) plan.plan.Clear();
      if (motion.use.suspended) plan.plan.Add(motion.use.draws);
      const bool copy = !motion.use.suspended && plan.plan.End(motion.use.draws);
      if (copy) {
        auto& observed = Observe(recording, motion.frame,
            {.use = motion.use, .format = motion.format, .draws = plan.plan.Draws(), .motion = true});
        observed.use.peer_format = pass.format;
        record_snapshot(motion, observed);
        if (observed.plane || observed.scratch) primary = motion.use.key;
      }
    }
    if (!want_depth_ || !pass.image || pass.frame != interval) return;
    const auto copy = census_.End(pass.use);
#if defined(NR_NEXUS_DEV_CONTROL)
    ++stats_.eligible;
    stats_.draws += pass.use.draws;
    if (watching) stats_.camera_draws += pass.use.draws;
    if (pass.use.clear) ++stats_.clears;
    if (copy.wanted) ++stats_.wanted;
    if (copy.wanted && copy.reversed) ++stats_.directed;
#endif
    auto& observed = Observe(recording, pass.frame, {.use = pass.use, .format = pass.format,
        .draws = copy.draws, .reversed = copy.reversed});
    if (copy.wanted && (compare_ || !census_.OtherDepth(pass.use.key))) {
      record_snapshot(pass, observed);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (pass.samples != VK_SAMPLE_COUNT_1_BIT) TraceAttempt(recording, pass, copy, observed);
#endif
    }
    if (watching && (observed.plane || observed.scratch)) {
      observed.camera_depth = pass.image;
      observed.camera_origin = pass.origin;
      observed.camera_call = ++serial_;
#if defined(NR_NEXUS_DEV_CONTROL)
      ++stats_.camera_calls;
#endif
      // ReadView uses the selected sample's viewport or the pass extent when no viewport was observed.
      observed.camera_pass = vk_camera::Called(command, observed.camera_call,
          {.depth = pass.image, .width = pass.use.extent.width, .height = pass.use.extent.height, .exact_depth = true});
    }
  }

  template <typename... Args>
  void EarlySignal(VkCommandBuffer command, Args...) {
    if (!need_seal_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    const auto it = recordings_.find(command);
    if (it != recordings_.end() && it->second->foreign_replay && !it->second->batches.empty())
      it->second->early_signal = true;
  }

  template <typename Info, typename Visit>
  static void Commands(uint32_t count, const Info* submits, Visit command) {
    for (uint32_t i = 0; i < count; ++i) {
      const auto& submit = submits[i];
      if constexpr (requires { submit.pCommandBuffers; }) {
        for (uint32_t j = 0; j < submit.commandBufferCount; ++j) command(submit.pCommandBuffers[j]);
      } else {
        for (uint32_t j = 0; j < submit.commandBufferInfoCount; ++j) command(submit.pCommandBufferInfos[j].commandBuffer);
      }
    }
  }

  // Read only the application's bound constants while its submission
  // still owns them. Nothing is published until SubmittedLocked succeeds.
  template <typename Info>
  uint64_t ObserveCamera(VkQueue queue, uint32_t count, const Info* submits) noexcept try {
    if (!count || !camera.Epoch()) return 0;
    std::lock_guard lock(mutex_);
    const auto epoch = camera.Epoch();
    if (!epoch || reinterpret_cast<uintptr_t>(queue) != queue_ || !Interval()) return 0;
    Commands(count, submits, [&](VkCommandBuffer command) {
      const auto it = recordings_.find(command);
      if (it == recordings_.end() || it->second->camera_epoch != epoch) return;
      const auto& batches = it->second->batches;
      if (!batches.empty() && !batches.back()->submitted) {
        camera.Submitted(command);
#if defined(NR_NEXUS_DEV_CONTROL)
        ++stats_.camera_submits;
#endif
      }
    });
    return epoch;
  } catch (...) { return 0; }

  template <typename Info, typename Next>
  VkResult Submit(VkQueue queue, uint32_t count, const Info* submits, VkFence fence, Next next) {
    const auto epoch = ObserveCamera(queue, count, submits);
    const bool seal = count && need_seal_.load(std::memory_order_acquire);
    const auto result = seal ? Forward(queue, count, submits, fence, next) : next(queue, count, submits, fence);
    if (result != VK_SUCCESS && epoch) {
      try {
        std::lock_guard lock(mutex_);
        if (epoch == camera.Epoch()) camera.Stop();
      } catch (...) {}
    } else if (!seal && result == VK_SUCCESS && active_.load(std::memory_order_acquire)) {
      try {
        std::lock_guard lock(mutex_);
        SubmittedLocked(queue, count, submits, nullptr, {});
      } catch (...) {}
    }
    return result;
  }

  template <typename Info>
  void SubmittedLocked(VkQueue queue, uint32_t count, const Info* submits, const SealJob* job, const Choice& choice) {
    const auto interval = Interval();
    if (!interval) return;
    const auto command = [&](VkCommandBuffer cmd) {
      const auto record = recordings_.find(cmd);
      if (record == recordings_.end()) return;
      for (const auto& batch : record->second->batches) {
        if (batch->frame != interval) continue;
        // A replay may have different mapped constants. Never repeat a
        // prior camera answer even if the depth plane itself can be reused.
        if (batch->submitted) {
          for (auto& use : batch->uses) {
            use.camera_call = use.camera_pass = 0;
            use.camera_depth = VK_NULL_HANDLE;
          }
        }
        // An actual replay on another queue invalidates the earlier write.
        batch->submitted = ++serial_;
        if (record->second->foreign_replay) {
          for (auto& use : batch->uses) use.plane.reset();
          if (job && choice.batch == batch) batch->uses[choice.use].plane = job->output;
          if (job && choice.motion_batch == batch) batch->uses[choice.motion_use].plane = job->motion_output;
          if (job) {
            for (size_t i = 0; i < choice.others.size(); ++i) {
              const auto& extra = choice.others[i];
              if (extra.batch == batch) batch->uses[extra.use].plane = job->others[i].output;
            }
          }
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        if (reinterpret_cast<uintptr_t>(queue) != queue_) ++stats_.foreign;
#endif
        if (reinterpret_cast<uintptr_t>(queue) != queue_) continue;
        interval_.submitted.emplace_back(batch->submitted, batch);
      }
    };
    Commands(count, submits, command);
  }
};
}  // namespace renodx::addons::dlss5::bridge::vulkan_wsi
