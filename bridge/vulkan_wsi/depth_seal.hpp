/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in DepthSource. Only a mutable producer on a multiple-queue
// family needs a private copy in its own submission. The application fence
// and semaphore arrays remain the application's.
struct SealJob {
  VkCommandPool pool{};
  VkCommandBuffer command{};
  VkFence fence{};
  uint32_t family = UINT32_MAX;
  bool pending = false, reserved = false;
  std::shared_ptr<Plane> source, output, motion_source, motion_output;
};
std::array<SealJob, 4> jobs_;
std::atomic_bool need_seal_{false};
PFN_vkSetDeviceLoaderData set_loader_data_ = nullptr;

void ReleaseJob(SealJob& job) {
  if (job.pool) Proc<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device_, job.pool, nullptr);
  if (job.fence) Proc<PFN_vkDestroyFence>("vkDestroyFence")(device_, job.fence, nullptr);
  job = {};
}

void CollectJobs() {
  for (auto& job : jobs_) {
    if (!job.pending || job.reserved || Proc<PFN_vkGetFenceStatus>("vkGetFenceStatus")(device_, job.fence) != VK_SUCCESS)
      continue;
    job.pending = false;
    job.source.reset();
    job.output.reset();
    job.motion_source.reset();
    job.motion_output.reset();
  }
}

bool RecordJob(SealJob& job, uint32_t family, VkDeviceSize bytes, VkDeviceSize motion_bytes) {
  if (!job.pool) {
    job.family = family;
    const VkCommandPoolCreateInfo pool{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = family};
    if (Proc<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device_, &pool, nullptr, &job.pool) != VK_SUCCESS) return false;
    const VkCommandBufferAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = job.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (Proc<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device_, &allocation, &job.command) != VK_SUCCESS
        || set_loader_data_(device_, job.command) != VK_SUCCESS
        || Proc<PFN_vkCreateFence>("vkCreateFence")(device_, &fence, nullptr, &job.fence) != VK_SUCCESS) return false;
  } else if (Proc<PFN_vkResetCommandPool>("vkResetCommandPool")(device_, job.pool, 0) != VK_SUCCESS
      || Proc<PFN_vkResetFences>("vkResetFences")(device_, 1, &job.fence) != VK_SUCCESS) return false;
  const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  if (Proc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(job.command, &begin) != VK_SUCCESS) return false;
  const auto barrier = Proc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
  VkMemoryBarrier dependency{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
  barrier(job.command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          0, 1, &dependency, 0, nullptr, 0, nullptr);
  const VkBufferCopy region{.size = bytes};
  const auto copy = Proc<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer");
  copy(job.command, job.source->buffer, job.output->buffer, 1, &region);
  if (job.motion_output) {
    const VkBufferCopy motion_region{.size = motion_bytes};
    copy(job.command, job.motion_source->buffer, job.motion_output->buffer, 1, &motion_region);
  }
  dependency.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  dependency.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
  barrier(job.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          0, 1, &dependency, 0, nullptr, 0, nullptr);
  return Proc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(job.command) == VK_SUCCESS;
}

struct Choice {
  std::shared_ptr<Batch> batch;
  size_t use = 0;
  uint32_t submit = 0, index = 0, family = 0;
  std::shared_ptr<Batch> motion_batch;
  size_t motion_use = 0;
};

static const VkDeviceGroupSubmitInfo* SubmitGroup(const VkSubmitInfo& info) {
  auto* node = static_cast<const VkBaseInStructure*>(info.pNext);
  while (node && node->sType != VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO) node = node->pNext;
  return reinterpret_cast<const VkDeviceGroupSubmitInfo*>(node);
}

template <typename Info>
Choice FindJob(uint32_t count, const Info* submits) {
  Choice best;
  const auto frame = Interval();
  if (!frame) return best;
  uint32_t draws = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const auto& info = submits[i];
    // One appended command protects every eligible scratch in this
    // submit. A different submit can already have signalled its reader.
    std::shared_ptr<Batch> motion_batch;
    size_t motion_use = 0;
    const auto inspect = [&](VkCommandBuffer command, uint32_t index, bool can_share) {
      const auto it = recordings_.find(command);
      if (it == recordings_.end() || !it->second->foreign_replay || it->second->early_signal) return;
      for (const auto& batch : it->second->batches) {
        if (batch->frame != frame) continue;
        for (size_t u = 0; u < batch->uses.size(); ++u) {
          const auto& use = batch->uses[u];
          if (!use.scratch) continue;
          if (use.motion && can_share && (!motion_batch || motion_batch->uses[motion_use].draws <= use.draws)) {
            motion_batch = batch;
            motion_use = u;
          }
          const bool previous_motion = best.batch && best.batch->uses[best.use].motion;
          if ((!best.batch || previous_motion == use.motion) ? use.draws >= draws : !use.motion) {
            draws = use.draws;
            best = {batch, u, i, index, families_by_pool_.at(it->second->pool)};
          }
        }
      }
    };
    if constexpr (requires { info.pCommandBuffers; }) {
      const auto* group = SubmitGroup(info);
      for (uint32_t j = 0; j < info.commandBufferCount; ++j) {
        inspect(info.pCommandBuffers[j], j, !group || group->pCommandBufferDeviceMasks[j] == 1);
      }
    } else {
      for (uint32_t j = 0; j < info.commandBufferInfoCount; ++j) {
        const auto& entry = info.pCommandBufferInfos[j];
        inspect(entry.commandBuffer, j, entry.deviceMask <= 1);
      }
    }
    if (best.batch && best.submit == i && !best.batch->uses[best.use].motion) {
      best.motion_batch = std::move(motion_batch);
      best.motion_use = motion_use;
    }
  }
  return best;
}

// Only a device-group extension embeds a count parallel to pCommandBuffers.
// Rebuild its prefix by value. The suffix and every other submit stay borrowed.
struct ExtraCommands {
  std::vector<VkCommandBuffer> legacy;
  std::vector<VkCommandBufferSubmitInfo> modern;
  std::vector<uint32_t> masks;
  VkDeviceGroupSubmitInfo group{};
  std::tuple<VkTimelineSemaphoreSubmitInfo, VkProtectedSubmitInfo, VkD3D12FenceSubmitInfoKHR,
             VkWin32KeyedMutexAcquireReleaseInfoKHR, VkWin32KeyedMutexAcquireReleaseInfoNV,
             VkLatencySubmissionPresentIdNV, VkFrameBoundaryEXT, VkPerformanceQuerySubmitInfoKHR,
             VkAmigoProfilingSubmitInfoSEC, VkFrameBoundaryTensorsARM> prefix{};

  bool Append(VkSubmitInfo& info, uint32_t index, VkCommandBuffer command) {
    if (const auto* node = SubmitGroup(info)) {
      group = *node;
      const auto mask = group.pCommandBufferDeviceMasks[index];
      if (mask != 1) return false;
      masks.assign(group.pCommandBufferDeviceMasks, group.pCommandBufferDeviceMasks + group.commandBufferCount);
      masks.push_back(mask);
      group.pCommandBufferDeviceMasks = masks.data();
      ++group.commandBufferCount;
      auto link = &info.pNext;
      while (*link != node) {
        const auto* item = static_cast<const VkBaseInStructure*>(*link);
        switch (item->sType) {
#define NR_COPY_PREFIX(kind, type) case VK_STRUCTURE_TYPE_##kind: { \
  auto& copy = std::get<type>(prefix); copy = *reinterpret_cast<const type*>(item); \
  *link = &copy; link = &copy.pNext; break; }
          NR_COPY_PREFIX(TIMELINE_SEMAPHORE_SUBMIT_INFO, VkTimelineSemaphoreSubmitInfo)
          NR_COPY_PREFIX(PROTECTED_SUBMIT_INFO, VkProtectedSubmitInfo)
          NR_COPY_PREFIX(D3D12_FENCE_SUBMIT_INFO_KHR, VkD3D12FenceSubmitInfoKHR)
          NR_COPY_PREFIX(WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR, VkWin32KeyedMutexAcquireReleaseInfoKHR)
          NR_COPY_PREFIX(WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_NV, VkWin32KeyedMutexAcquireReleaseInfoNV)
          NR_COPY_PREFIX(LATENCY_SUBMISSION_PRESENT_ID_NV, VkLatencySubmissionPresentIdNV)
          NR_COPY_PREFIX(FRAME_BOUNDARY_EXT, VkFrameBoundaryEXT)
          NR_COPY_PREFIX(PERFORMANCE_QUERY_SUBMIT_INFO_KHR, VkPerformanceQuerySubmitInfoKHR)
          NR_COPY_PREFIX(AMIGO_PROFILING_SUBMIT_INFO_SEC, VkAmigoProfilingSubmitInfoSEC)
          NR_COPY_PREFIX(FRAME_BOUNDARY_TENSORS_ARM, VkFrameBoundaryTensorsARM)
#undef NR_COPY_PREFIX
          default: return false;
        }
      }
      *link = &group;
    }
    legacy.assign(info.pCommandBuffers, info.pCommandBuffers + info.commandBufferCount);
    legacy.push_back(command);
    info.pCommandBuffers = legacy.data();
    ++info.commandBufferCount;
    return true;
  }

  bool Append(VkSubmitInfo2& info, uint32_t index, VkCommandBuffer command) {
    const auto mask = info.pCommandBufferInfos[index].deviceMask;
    if (mask > 1) return false;
    // A signal must cover the appended vkCmdCopyBuffer's read of the mutable scratch.
    // Only our own fence can retire the private command buffer and its allocations.
    constexpr VkPipelineStageFlags2 copy_stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
        | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
    for (uint32_t i = 0; i < info.signalSemaphoreInfoCount; ++i) {
      if (!(info.pSignalSemaphoreInfos[i].stageMask & copy_stages)) return false;
    }
    modern.assign(info.pCommandBufferInfos, info.pCommandBufferInfos + info.commandBufferInfoCount);
    modern.push_back({.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = command, .deviceMask = mask});
    info.pCommandBufferInfos = modern.data();
    ++info.commandBufferInfoCount;
    return true;
  }
};

template <typename Info>
SealJob* PrepareJob(VkQueue queue, uint32_t count, const Info* submits, Choice& choice,
                    std::vector<Info>& adjusted, ExtraCommands& extra) noexcept try {
  std::lock_guard lock(mutex_);
  if (reinterpret_cast<uintptr_t>(queue) != queue_ || !set_loader_data_) return nullptr;
  choice = FindJob(count, submits);
  if (!choice.batch) return nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  ++stats_.seal_candidates;
#endif
  CollectJobs();
  const auto it = std::ranges::find_if(jobs_, [](const auto& job) { return !job.reserved && !job.pending; });
  if (it == jobs_.end()) return nullptr;
  auto& job = *it;
  if (job.pool && job.family != choice.family) ReleaseJob(job);
  job.source.reset();
  job.output.reset();
  const auto& use = choice.batch->uses[choice.use];
  const auto bytes = uint64_t{use.pitch} * use.use.extent.height;
  job.output = Reserve(bytes, use.motion);
  if (!job.output) return nullptr;
  job.source = use.scratch;
  VkDeviceSize motion_bytes = 0;
  if (choice.motion_batch) {
    const auto& motion = choice.motion_batch->uses[choice.motion_use];
    motion_bytes = uint64_t{motion.pitch} * motion.use.extent.height;
    job.motion_output = Reserve(motion_bytes, true);
    if (job.motion_output) job.motion_source = motion.scratch;
  }
  if (!RecordJob(job, choice.family, bytes, motion_bytes)) {
    ReleaseJob(job);
    return nullptr;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  ++stats_.seal_recorded;
#endif
  adjusted.assign(submits, submits + count);
  if (!extra.Append(adjusted[choice.submit], choice.index, job.command)) {
    job.output.reset();
    job.source.reset();
    job.motion_output.reset();
    job.motion_source.reset();
    return nullptr;
  }
  job.reserved = true;
  return &job;
} catch (...) { return nullptr; }

template <typename Info, typename Next>
VkResult Forward(VkQueue queue, uint32_t count, const Info* submits, VkFence fence, Next next) {
  Choice choice;
  ExtraCommands extra;
  std::vector<Info> adjusted;
  auto* job = PrepareJob(queue, count, submits, choice, adjusted, extra);
  const auto result = next(queue, count, job ? adjusted.data() : submits, job && !fence ? job->fence : fence);
  // The application's own fence may be recycled immediately. Seal our
  // command separately, just as for VulkanSource's abandoned copies.
  if (job && result == VK_SUCCESS && fence) {
    // A rejected retirement marker leaves that slot quarantined until device destruction.
    Proc<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 0, nullptr, job->fence);
  }
  try {
    std::lock_guard lock(mutex_);
    if (job) {
      job->reserved = false;
      job->pending = result == VK_SUCCESS;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (job->pending) {
        const auto& selected = choice.batch->uses[choice.use];
        ++stats_.seal_jobs;
        if (!selected.motion) ++stats_.seal_depth;
        if (selected.source_samples > 1) ++stats_.seal_msaa;
        if (selected.motion || job->motion_output) ++stats_.seal_motion;
      }
#endif
      if (!job->pending) {
        job->source.reset();
        job->output.reset();
        job->motion_source.reset();
        job->motion_output.reset();
      }
    }
    if (result == VK_SUCCESS) SubmittedLocked(queue, count, submits, job, choice);
  } catch (...) {}
  return result;
}
