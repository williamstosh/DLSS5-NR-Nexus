/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_capture_dx.hpp"
#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::ui::layer_view {

// ReShade's private immediate ring submits one-time native recordings and
// waits that ring entry before beginning it again. The lower dispatch may
// not pass through our native Begin detour. Observe the real owner and
// handle departure/return on the same queue, not an assumed frame count.
struct ImmediateCaptureRetirement {
  const void* owner = nullptr;
  uintptr_t queue = 0, command = 0;
  bool departed = false, reused = false;
  VkDevice device = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  PFN_vkGetFenceStatus status = nullptr;

  void Submitted(const void* list, uintptr_t current_queue, uintptr_t recorded,
                 VkDevice actual_device, VkFence actual_fence, PFN_vkGetFenceStatus actual_status) noexcept {
    if (!owner || owner != list || queue != current_queue || command != recorded || reused) return;
    device = actual_device;
    fence = actual_fence;
    status = actual_status;
  }

  bool Complete() noexcept {
    // This host-owned one-time recording cannot replay after its accepted
    // submission. A successful status for its own fence (even after host
    // ring reuse) proves the earlier work completed; no extra queue signal.
    if (!reused && device && fence && status && status(device, fence) == VK_SUCCESS) reused = true;
    return reused;
  }

  void Observe(const void* list, uintptr_t current_queue, uintptr_t current, bool submitted) noexcept {
    if (!owner || owner != list || !queue || queue != current_queue || !current || !submitted || reused) return;
    if (current != command) {
      departed = true;
    } else if (departed) {
      reused = true;
    }
  }
};
struct SurfaceVk {
  Renderer renderer;
  reshade::api::device* device = nullptr;
  reshade::api::resource image{}, history{};
  reshade::api::resource_view output{}, srv{}, history_view{};
  std::array<reshade::api::resource_view, 3> source_views{};
  std::shared_ptr<SurfaceVk> previous;
  Retired retired;
  Ready ready;
  ImmediateCaptureRetirement immediate;
  Details details;
  Request request;
  std::array<uint32_t, 2> size{}, history_size{};
  reshade::api::format history_format = reshade::api::format::unknown;
  bool history_valid = false;
  std::atomic_bool available{false};

  ~SurfaceVk() { Release(); }

  void Release() noexcept {
    available.store(false, std::memory_order_release);
    if (!device) return;
    renderer.Release(device);
    for (auto& view : source_views) {
      if (view.handle) device->destroy_resource_view(std::exchange(view, {}));
    }
    if (history_view.handle) device->destroy_resource_view(std::exchange(history_view, {}));
    if (srv.handle) device->destroy_resource_view(std::exchange(srv, {}));
    if (output.handle) device->destroy_resource_view(std::exchange(output, {}));
    if (history.handle) device->destroy_resource(std::exchange(history, {}));
    if (image.handle) device->destroy_resource(std::exchange(image, {}));
    device = nullptr;
  }
};

inline std::mutex vk_preview_mutex;
inline std::vector<std::weak_ptr<SurfaceVk>> vk_previews;
inline void RegisterVkPreview(const std::shared_ptr<SurfaceVk>& surface) {
  std::lock_guard lock(vk_preview_mutex);
  std::erase_if(vk_previews, [](const auto& old) { return old.expired(); });
  vk_previews.emplace_back(surface);
}
inline void ForgetVkDevice(reshade::api::device* device) {
  std::vector<std::shared_ptr<SurfaceVk>> release;
  {
    std::lock_guard lock(vk_preview_mutex);
    std::erase_if(vk_previews, [&](const auto& old) {
      auto current = old.lock();
      if (!current) return true;
      if (current->device == device) {
        release.push_back(std::move(current));
        return true;
      }
      return false;
    });
  }
  for (const auto& surface : release) surface->Release();
}

// Use the SDK's actual typed sampled view where it differs from the image
// allocation (in particular SNORM velocities and read aspects of depth).
inline reshade::api::format ConsumedVkViewFormat(uint32_t native, reshade::api::format allocation) noexcept {
  using F = reshade::api::format;
  switch (static_cast<VkFormat>(native)) {
    case VK_FORMAT_R16_UNORM: return F::r16_unorm;
    case VK_FORMAT_R16_SFLOAT: return F::r16_float;
    case VK_FORMAT_R32_SFLOAT: return F::r32_float;
    case VK_FORMAT_R16G16_UNORM: return F::r16g16_unorm;
    case VK_FORMAT_R16G16_SNORM: return F::r16g16_snorm;
    case VK_FORMAT_R16G16_SFLOAT: return F::r16g16_float;
    case VK_FORMAT_R32G32_SFLOAT: return F::r32g32_float;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return F::r16g16b16a16_float;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return F::r32g32b32a32_float;
    case VK_FORMAT_D16_UNORM: return F::d16_unorm;
    case VK_FORMAT_X8_D24_UNORM_PACK32: return F::d24_unorm_x8_uint;
    case VK_FORMAT_D24_UNORM_S8_UINT: return F::d24_unorm_s8_uint;
    case VK_FORMAT_D32_SFLOAT: return F::d32_float;
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return F::d32_float_s8_uint;
    default: return allocation;
  }
}

// Vulkan actual SDK owners have a ReShade command_list for the very same
// VkCommandBuffer. The captured view is read while that consumer's temporary
// layout is still live. The caller supplies the actual queue/order proof.
class CaptureVk {
 public:
  bool Record(reshade::api::command_list* commands, Details details, Inputs in,
              const std::array<reshade::api::resource, 3>& actual,
              Ready ready, Retired retired, uintptr_t ordered_queue = 0, bool owned_immediate = false) noexcept {
    const auto request = GetRequest();
    if (request.mode == Mode::OFF || request.consumer != details.consumer || !commands) return false;
    try {
      namespace api = reshade::api;
      auto* device = commands->get_device();
      if (!device || device->get_api() != api::device_api::vulkan) return false;
      StampDetails(details);
      const auto size = PreviewExtent(details.render_width ? details.render_width : details.output_width,
                                      details.render_height ? details.render_height : details.output_height);
      if (!size[0] || !size[1]) return false;
      if (owned_immediate) ObserveImmediate(commands, ordered_queue);
      auto surface = AcquireSurface(pool_);
      if (!surface || (surface->device && surface->device != device)) return false;
      if (!surface->device) {
        surface->device = device;
        RegisterVkPreview(surface);
      }
      surface->available.store(false, std::memory_order_release);
      surface->ready = std::move(ready);
      surface->immediate = {};
      if (owned_immediate && ordered_queue && commands->get_native()) {
        surface->immediate = {.owner = commands, .queue = ordered_queue, .command = static_cast<uintptr_t>(commands->get_native())};
        const std::weak_ptr<SurfaceVk> weak = surface;
        surface->retired = [weak, native_retired = std::move(retired)] {
          const auto frame = weak.lock();
          return (frame && frame->immediate.Complete()) || (native_retired && native_retired());
        };
      } else {
        surface->retired = std::move(retired);
      }
      surface->details = details;
      surface->request = request;
      surface->previous.reset();
      surface->history_valid = false;
      const auto read = api::resource_usage::shader_resource;
      const auto write = api::resource_usage::unordered_access;
      if (!surface->image.handle || !surface->output.handle || !surface->srv.handle || surface->size != size) {
        if (surface->output.handle) device->destroy_resource_view(std::exchange(surface->output, {}));
        if (surface->srv.handle) device->destroy_resource_view(std::exchange(surface->srv, {}));
        if (surface->image.handle) device->destroy_resource(std::exchange(surface->image, {}));
        const api::resource_desc desc{size[0], size[1], 1, 1, api::format::r16g16b16a16_float, 1,
            api::memory_heap::gpu_only, read | write | api::resource_usage::copy_source};
        if (!device->create_resource(desc, nullptr, read, &surface->image)
            || !device->create_resource_view(surface->image, write, api::resource_view_desc(desc.texture.format), &surface->output)
            || !device->create_resource_view(surface->image, read, api::resource_view_desc(desc.texture.format), &surface->srv)) return false;
        surface->size = size;
      }
      in.mode = request.mode; in.opacity = request.opacity; in.width = size[0]; in.height = size[1];
      in.output_encoding = Encoding::SDR; in.target = surface->output; in.history = false;

      // Create read-only views of the exact underlying SDK resources, using
      // the host's actual image format/range. Unlike a raw VkImageView cast,
      // these have the ReShade resource mapping required by Renderer.
      std::array<Plane*, 3> planes{&in.depth, &in.motion, &in.current};
      const std::array formats{details.depth.format, details.motion.format, 0u};
      const std::array wanted{request.mode == Mode::ALL || request.mode == Mode::DEPTH,
                              request.mode != Mode::DEPTH, WantsHistory(request)};
      for (size_t i = 0; i < planes.size(); ++i) {
        auto& view = surface->source_views[i];
        if (view.handle) device->destroy_resource_view(std::exchange(view, {}));
        planes[i]->view = {};
        if (!wanted[i] || !actual[i].handle || !planes[i]->width || !planes[i]->height) continue;
        const auto desc = device->get_resource_desc(actual[i]);
        if (desc.type != api::resource_type::texture_2d || desc.texture.samples != 1
            || desc.texture.depth_or_layers != 1 || (desc.usage & read) == 0) continue;
        if (device->create_resource_view(actual[i], read, api::resource_view_desc(ConsumedVkViewFormat(formats[i], desc.texture.format)), &view)) {
          planes[i]->view = view;
        }
      }
      const char* history_status = WantsHistory(request) ? "no_current_picture" : nullptr;
      if (in.current && actual[2].handle) {
        history_status = "previous_unavailable";
        const auto desc = device->get_resource_desc(actual[2]);
        const auto format = desc.texture.format;
        const std::array color_size{in.current.width, in.current.height};
        const auto prev = last_.lock();
        if (prev && prev != surface && prev->request.generation == request.generation
            && prev->details.context == details.context && prev->details.epoch == details.epoch && !details.reset
            && (!details.sequence || (prev->details.sequence && prev->details.sequence + 1 == details.sequence))
            && prev->history_valid && prev->history_size == color_size && prev->history_format == format
            && (prev->ready && prev->ready(ordered_queue))) {
          surface->previous = prev;
          in.previous = {.view = prev->history_view, .width = color_size[0], .height = color_size[1]};
          in.history = true;
          history_status = "owner_ordered";
        }
        if ((desc.usage & api::resource_usage::copy_source) == 0 && !in.history) {
          history_status = "current_not_copyable";
        }
        // Some game images explicitly lack transfer-source usage; this only
        // affects the optional color comparison. M/D still render normally.
        if ((desc.usage & api::resource_usage::copy_source) != 0
            && desc.texture.width >= uint64_t(in.current.x) + in.current.width
            && desc.texture.height >= uint64_t(in.current.y) + in.current.height) {
          if (!surface->history_view.handle || surface->history_size != color_size || surface->history_format != format) {
            if (surface->history_view.handle) device->destroy_resource_view(std::exchange(surface->history_view, {}));
            if (surface->history.handle) device->destroy_resource(std::exchange(surface->history, {}));
            const api::resource_desc copy{color_size[0], color_size[1], 1, 1, format, 1, api::memory_heap::gpu_only,
                                          read | api::resource_usage::copy_dest};
            if (device->create_resource(copy, nullptr, read, &surface->history)
                && device->create_resource_view(surface->history, read, api::resource_view_desc(format), &surface->history_view)) {
              surface->history_size = color_size; surface->history_format = format;
            }
          }
          if (surface->history_view.handle) {
            commands->barrier(actual[2], read, api::resource_usage::copy_source);
            commands->barrier(surface->history, read, api::resource_usage::copy_dest);
            const api::subresource_box box{in.current.x, in.current.y, 0,
                in.current.x + in.current.width, in.current.y + in.current.height, 1};
            commands->copy_texture_region(actual[2], 0, &box, surface->history, 0, nullptr);
            commands->barrier(surface->history, api::resource_usage::copy_dest, read);
            commands->barrier(actual[2], api::resource_usage::copy_source, read);
            surface->history_valid = true;
          }
        }
      }
      bool drawn = false;
      {
        struct Restore {
          api::command_list* list;
          api::resource image;
          ~Restore() { list->barrier(image, api::resource_usage::unordered_access, api::resource_usage::shader_resource); }
        } restore{commands, surface->image};
        commands->barrier(surface->image, read, write);
        drawn = surface->renderer.Record(commands, in, 0);
      }
      last_ = surface;
      surface->available.store(drawn, std::memory_order_release);
      if (drawn) {
        const std::weak_ptr<SurfaceVk> weak = surface;
        PublishPreview(std::make_shared<Preview>(Preview{.details = details, .request = request,
            .width = size[0], .height = size[1], .resource = surface->image.handle, .view = surface->srv.handle,
            .lease = surface, .ready = [weak](uintptr_t queue) {
              const auto frame = weak.lock();
              return frame && frame->available.load(std::memory_order_acquire) && frame->ready && frame->ready(queue);
            }, .history_status = history_status, .history_copied = surface->history_valid}));
      }
      return drawn;
    } catch (...) {
      return false;
    }
  }

  // Observe both sides of the existing owner flush, not merely one sample
  // per frame: other host and thumbnail flushes can wrap its private ring in
  // between NR evaluations. Only the exact accepted submission gets a fence.
  void SubmittedImmediate(reshade::api::command_list* commands, uintptr_t queue, uintptr_t recorded,
                          VkDevice device, VkFence fence, PFN_vkGetFenceStatus status) noexcept {
    for (const auto& prior : pool_) {
      if (prior->immediate.owner == commands && prior->ready && prior->ready(queue)) {
        prior->immediate.Submitted(commands, queue, recorded, device, fence, status);
      }
    }
    ObserveImmediate(commands, queue);
  }

  void ReleaseDevice() noexcept {
    // Only from the original device destruction/retirement path after its
    // existing GPU drain. Invalidate the UI view before freeing Vulkan objects.
    for (auto& slot : pool_) slot->Release();
    pool_.clear();
    last_.reset();
  }

 private:
  void ObserveImmediate(reshade::api::command_list* commands, uintptr_t queue) noexcept {
    const auto native = static_cast<uintptr_t>(commands->get_native());
    for (const auto& prior : pool_) {
      if (prior->immediate.owner == commands && prior->ready) {
        prior->immediate.Observe(commands, queue, native, prior->ready(queue));
      }
    }
  }

  std::vector<std::shared_ptr<SurfaceVk>> pool_;
  std::weak_ptr<SurfaceVk> last_;
};
} // namespace renodx::addons::dlss5::ui::layer_view
