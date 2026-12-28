/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Same camera events as the Bridge WSI layer, with native WSI's own
// per-implementation trampolines. Descriptor metadata has the lifetime
// of device objects. Draws and mapped reads stop with the last reader.
struct NativeSceneEvents : bridge::vulkan_wsi::CameraInputs {
  void Graphics(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos,
                const VkAllocationCallbacks* allocator, VkPipeline* pipelines) noexcept try {
    if (!raster_observing.load(std::memory_order_relaxed) || !scene_feed::Enabled()) return;
    if (const auto owner = NativeWsiDeviceFor(device)) {
      owner->raster_pipelines.Enable(true);
      owner->raster_pipelines.Created(device, cache, count, infos, allocator, pipelines);
    }
  } catch (...) {}
  void PipelineGone(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* allocator) noexcept try {
    if (const auto owner = NativeWsiDeviceFor(device)) owner->raster_pipelines.Destroyed(device, pipeline, allocator);
  } catch (...) {}
  void GraphicsBound(VkCommandBuffer command, VkPipelineBindPoint point, VkPipeline pipeline) {
    if (point == VK_PIPELINE_BIND_POINT_GRAPHICS) RasterRecording(command, pipeline);
  }
  void DepthTest(VkCommandBuffer command, VkBool32 enabled) {
    if (auto* recording = RasterRecording(command)) recording->depth_test = enabled != 0;
  }
  void DepthCompare(VkCommandBuffer command, VkCompareOp op) {
    if (auto* recording = RasterRecording(command)) recording->any_depth = ::scene_feed::vulkan_observer::AnyDepth(op);
  }
  bool Dynamic(VkCommandBuffer command, const VkRenderingInfo* info) {
    return BeginDynamicAttachments(command, info);
  }
  void DynamicEnd(VkCommandBuffer command) { EndNativeDepthPass(command); }
  void Push(VkCommandBuffer command, VkPipelineLayout, VkShaderStageFlags stages, uint32_t offset,
            uint32_t size, const void* data) {
    if (stages & VK_SHADER_STAGE_ALL_GRAPHICS) camera_vk::Pushed(command, offset, size, data);
  }
  void Update(VkCommandBuffer command, VkBuffer target, VkDeviceSize offset, VkDeviceSize size, const void* data) {
    camera_vk::Updated(command, target, offset, size, data);
  }
  void Copy(VkCommandBuffer command, VkBuffer source, VkBuffer target, uint32_t count, const VkBufferCopy* regions) {
    camera_vk::Copied(command, source, target, count, regions);
  }
  void PushSet(VkCommandBuffer command, VkPipelineBindPoint point, VkPipelineLayout, uint32_t set,
               uint32_t count, const VkWriteDescriptorSet* writes) {
    if (point == VK_PIPELINE_BIND_POINT_GRAPHICS) camera_vk::SetPushed(command, set, count, writes);
  }
};
inline NativeSceneEvents scene_events;
inline std::atomic_uint64_t camera_calls{0};

template <typename Fn, auto Event, const char* Name, bool Before, bool Rendering>
struct SceneEntry;
template <auto Event, const char* Name, bool Before, bool Rendering, typename Result, typename Object, typename... Args>
struct SceneEntry<Result(VKAPI_PTR*)(Object, Args...), Event, Name, Before, Rendering> {
  template <size_t Slot>
  static Result VKAPI_CALL Call(Object object, Args... args) {
    const auto original = UnownedNativeEntry<Result(VKAPI_PTR*)(Object, Args...)>(Name, Slot);
    if (!original) {
      if constexpr (std::is_void_v<Result>) return;
      else return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto notify = [&] {
      if constexpr (std::is_same_v<Object, VkCommandBuffer>) {
        // Keep the untouched application viewport for CameraInputs. The
        // scene offset is applied only when a depth-tested draw follows.
        using Entry = Result(VKAPI_PTR*)(Object, Args...);
        if constexpr (std::is_same_v<Entry, PFN_vkCmdSetViewport>) {
          if (auto* recording = RasterRecording(object)) recording->Viewports(args..., original, nullptr);
        } else if constexpr (std::is_same_v<Entry, PFN_vkCmdSetViewportWithCountEXT>) {
          if (auto* recording = RasterRecording(object)) recording->Viewports(0, args..., nullptr, original);
        }
        if constexpr (Rendering) {
          if constexpr (std::string_view(Name) != "vkCmdEndRendering" && std::string_view(Name) != "vkCmdEndRenderingKHR") {
            if (!scene_feed::Enabled()) return;
          }
        } else if (!WatchCamera() || !CameraRecording(object)) return;
      }
      (scene_events.*Event)(object, args...);
    };
    if constexpr (Before) notify();  // Retire borrowed mapped bytes before the driver.
    if constexpr (std::is_same_v<Result(VKAPI_PTR*)(Object, Args...), PFN_vkCmdBeginRendering>) {
      const bool keep = scene_feed::Enabled() && (scene_events.*Event)(object, args...);
      return temporal_backend::vulkan::ForwardRendering(original, object, args..., keep);
    } else if constexpr (std::is_void_v<Result>) {
      original(object, args...);
      if constexpr (!Before) notify();
    } else {
      const auto result = original(object, args...);
      if constexpr (!Before) {
        if (result == VK_SUCCESS) notify();
      }
      return result;
    }
  }

  template <size_t... Slots>
  static void* At(size_t slot, std::index_sequence<Slots...>) {
    const void* callbacks[]{reinterpret_cast<const void*>(&Call<Slots>)...};
    return const_cast<void*>(callbacks[slot]);
  }
};

#define NEXUS_VK_SCENE_COMMANDS(X) \
  X(MapMemory, Mapped, false, false) \
  X(MapMemory2, Mapped2, false, false) \
  X(MapMemory2KHR, Mapped2, false, false) \
  X(UnmapMemory, Unmapped, true, false) \
  X(UnmapMemory2, Unmapped2, true, false) \
  X(UnmapMemory2KHR, Unmapped2, true, false) \
  X(FreeMemory, Freed, true, false) \
  X(CreateBuffer, Created, false, false) \
  X(DestroyBuffer, Destroyed, true, false) \
  X(BindBufferMemory, Bound, false, false) \
  X(BindBufferMemory2, Bound2, false, false) \
  X(BindBufferMemory2KHR, Bound2, false, false) \
  X(CreateDescriptorSetLayout, LayoutCreated, false, false) \
  X(DestroyDescriptorSetLayout, LayoutDestroyed, true, false) \
  X(AllocateDescriptorSets, Allocated, false, false) \
  X(UpdateDescriptorSets, Written, false, false) \
  X(CreateDescriptorUpdateTemplate, TemplateCreated, false, false) \
  X(CreateDescriptorUpdateTemplateKHR, TemplateCreated, false, false) \
  X(DestroyDescriptorUpdateTemplate, TemplateDestroyed, true, false) \
  X(DestroyDescriptorUpdateTemplateKHR, TemplateDestroyed, true, false) \
  X(UpdateDescriptorSetWithTemplate, TemplateWritten, false, false) \
  X(UpdateDescriptorSetWithTemplateKHR, TemplateWritten, false, false) \
  X(CmdBindDescriptorSets, Sets, false, false) \
  X(CmdBindDescriptorSets2, Sets2, false, false) \
  X(CmdBindDescriptorSets2KHR, Sets2, false, false) \
  X(CreateGraphicsPipelines, Graphics, false, true) \
  X(DestroyPipeline, PipelineGone, false, true) \
  X(CmdBindPipeline, GraphicsBound, false, true) \
  X(CmdSetDepthTestEnable, DepthTest, false, true) \
  X(CmdSetDepthTestEnableEXT, DepthTest, false, true) \
  X(CmdSetDepthCompareOp, DepthCompare, false, true) \
  X(CmdSetDepthCompareOpEXT, DepthCompare, false, true) \
  X(CmdSetViewport, Viewport, false, false) \
  X(CmdSetViewportWithCount, Viewports, false, false) \
  X(CmdSetViewportWithCountEXT, Viewports, false, false) \
  X(CmdBeginRendering, Dynamic, false, true) \
  X(CmdBeginRenderingKHR, Dynamic, false, true) \
  X(CmdEndRendering, DynamicEnd, false, true) \
  X(CmdEndRenderingKHR, DynamicEnd, false, true) \
  X(CmdPushConstants, Push, false, false) \
  X(CmdUpdateBuffer, Update, false, false) \
  X(CmdCopyBuffer, Copy, false, false) \
  X(CmdPushDescriptorSetKHR, PushSet, false, false)
#define NEXUS_VK_SCENE_ENTRY(name, event, before, rendering) \
  inline constexpr char scene_name_##name[] = "vk" #name; \
  using Scene##name = SceneEntry<PFN_vk##name, &NativeSceneEvents::event, scene_name_##name, before, rendering>;
NEXUS_VK_SCENE_COMMANDS(NEXUS_VK_SCENE_ENTRY)
#undef NEXUS_VK_SCENE_ENTRY

template <size_t... Slots>
inline void* SceneCallback(const char* name, size_t slot, std::index_sequence<Slots...> slots) {
#define NEXUS_VK_SCENE_SELECT(fn, event, before, rendering) \
  if (std::strcmp(name, scene_name_##fn) == 0) return Scene##fn::At(slot, slots);
  NEXUS_VK_SCENE_COMMANDS(NEXUS_VK_SCENE_SELECT)
#undef NEXUS_VK_SCENE_SELECT
  return nullptr;
}

template <typename Attach>
inline void InstallSceneEntries(VkDevice device, Attach attach) {
  // Reading mapped bytes requires observing their lifetime, even when the
  // map was made before the first presentation. Failure leaves M/D intact.
  bool can_retire = true;
#define NEXUS_VK_SCENE_ATTACH(fn, event, before, rendering) \
  { \
    constexpr bool required = std::string_view(scene_name_##fn) == "vkUnmapMemory" \
        || std::string_view(scene_name_##fn) == "vkFreeMemory"; \
    const bool available = attach(scene_name_##fn, required); \
    if (before) can_retire &= available; \
  }
  NEXUS_VK_SCENE_COMMANDS(NEXUS_VK_SCENE_ATTACH)
#undef NEXUS_VK_SCENE_ATTACH
  if (can_retire) camera_vk::Open(device, true);
}
#undef NEXUS_VK_SCENE_COMMANDS
