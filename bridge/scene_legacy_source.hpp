/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d9.h>
#include <reshade.hpp>
#include <wrl/client.h>

#include "producer.hpp"
#include "scene_legacy_camera.hpp"
#include "scene_legacy_controls.hpp"
#include "scene_legacy_events.hpp"
#include "scene_legacy_gl.hpp"
#include "scene_legacy_layers.hpp"
#include "scene_legacy_snapshot.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

inline bool Supported(api::device_api type) noexcept {
  return type == api::device_api::d3d9 || type == api::device_api::d3d10 || type == api::device_api::opengl;
}

// One immediate source interval per selected application output. Only
// the API relay borrows the sealed resources, before the next Open.
class Source {
  Observer observer_;
  Snapshots saved_;
  CameraObserver camera_;
  Layers layers_;
  Controls controls_;
  Demand demand_;
  uint64_t generation_ = 0;
  bool temporal_ = false, upscale_ = false;

  static Source& Owner(void* context) noexcept { return *static_cast<Source*>(context); }

  void DiscardInterval() noexcept {
    controls_.Reset();
    layers_.Reset();
    saved_.Reset();
    camera_.Reset();
    demand_ = {};
    generation_ = 0;
    temporal_ = upscale_ = false;
  }

  Sink Connect(api::device_api type) noexcept {
    Sink callbacks{
        .context = this,
        .draw = [](void* context, const Draw& draw) noexcept {
          auto& source = Owner(context);
          source.controls_.Before(draw);
          source.saved_.Draw(draw);
          if (source.demand_.layers) source.layers_.OnDraw(draw);
          source.camera_.Draw(draw);
        },
        .clear = [](void* context, const Surface& target, const float*, bool) noexcept {
          auto& source = Owner(context);
          source.saved_.Clear(target);
          if (source.demand_.layers) source.layers_.Clear(target);
        },
        .transfer = [](void* context, const Surface& dst, const Surface& src, bool, bool full, api::filter_mode filter) noexcept {
          auto& source = Owner(context);
          source.saved_.Transfer(dst);
          if (source.demand_.layers) source.layers_.Transfer(dst, src, full, filter);
        },
        .destroy = [](void* context, api::resource resource) noexcept {
          auto& source = Owner(context);
          source.saved_.Destroy(resource);
          if (source.demand_.layers) source.layers_.Destroy(resource);
          source.camera_.Destroy(resource);
        },
        .descriptors = [](void* context, api::command_list* list, api::shader_stage stage, api::pipeline_layout layout,
                          uint32_t param, const api::descriptor_table_update& update) noexcept {
          Owner(context).camera_.Descriptors(list, stage, layout, param, update);
        },
        .constants = [](void* context, api::command_list* list, api::shader_stage stage, api::pipeline_layout layout,
                        uint32_t param, uint32_t first, uint32_t count, const void* data) noexcept {
          auto& source = Owner(context);
          source.camera_.Constants(list, stage, layout, param, first, count, data, source.observer_.Pipeline());
        },
        .forget_program = [](void* context, uint64_t program) noexcept { Owner(context).camera_.ForgetProgram(program); },
        .init = [](void* context, api::device* device, const api::resource_desc& desc, const api::subresource_data* data,
                   api::resource_usage usage, api::resource image) noexcept {
          Owner(context).camera_.Init(device, desc, data, usage, image);
        },
        .copy = [](void* context, api::resource dst) noexcept { Owner(context).camera_.Copy(dst); },
        .map = [](void* context, api::device* device, api::resource resource, uint64_t offset, uint64_t size,
                  api::map_access access, void** data) noexcept {
          Owner(context).camera_.Map(device, resource, offset, size, access, data);
        },
        .unmap = [](void* context, api::device* device, api::resource resource) noexcept {
          Owner(context).camera_.Unmap(device, resource);
        },
        .update = [](void* context, api::device* device, const void* data, api::resource resource,
                     uint64_t offset, uint64_t size) noexcept {
          Owner(context).camera_.Update(device, data, resource, offset, size);
        },
        .temporal = [](void* context, const Draw& draw, const Pass& pass) noexcept {
          auto& source = Owner(context);
          source.saved_.Temporal(draw, pass);
          source.camera_.Temporal(draw, pass);
          // This relay runs before the Carrier can see the finished picture.
          // No result has been written back into the source game's targets.
          return false;
        },
        .edit = [](void* context, const Draw& draw) noexcept { return Owner(context).controls_.Edit(draw); },
        .skip = [](void* context) noexcept { Owner(context).DiscardInterval(); }};
    if (type == api::device_api::opengl) callbacks.clip = &gl_scene::ReadClip<Clip>;
    return callbacks;
  }

 public:
  // A different GL context can take the foreground. Stop observing now
  // and release context-local snapshots in their owner's next callback.
  void Detach() noexcept { observer_.Reset(); }

  void Reset() noexcept {
    observer_.Reset();
    const ScopedIgnore ignore;
    DiscardInterval();
  }

  void Open(api::command_queue* queue, api::swapchain* owner, Producer& producer, HWND window,
            const Frame& previous, scene_feed::engine::Family family) {
    const auto* page = producer.State();
    if (!page || !page->RequestedScene()) return Reset();
    const auto& route = page->route;
    if (generation_ && generation_ != route.generation) Reset();
    const auto screen = page->RequestedScreen();
    demand_ = {.motion = page->RequestedMotion(), .depth = page->RequestedDepth() != DepthDemand::NONE,
               .temporal = screen.Ratio() != 0, .layers = page->RequestedHudless(), .camera = page->RequestedCamera(),
               .source_api = demand_.source_api};
    if (!demand_.Any()) return Reset();
    const uint64_t sequence = producer.CurrentSequence() + 1;
    auto* list = queue->get_immediate_command_list();
    auto* device = owner->get_device();
    const auto type = device->get_api();
    const ScopedIgnore ignore;
    if (!generation_) {
      if (type == api::device_api::d3d9) {
        auto* native = reinterpret_cast<IDirect3DDevice9*>(static_cast<uintptr_t>(device->get_native()));
        Microsoft::WRL::ComPtr<IDirect3DDevice9Ex> extended;
        demand_.source_api = (native && SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(&extended)))
                                  ? database::Api::DX9EX : database::Api::DX9);
      } else {
        demand_.source_api = (type == api::device_api::opengl ? database::Api::OPENGL : database::Api::DX10);
      }
    }
    generation_ = route.generation;
    controls_.Next(page, window, previous, temporal_, upscale_, family);
    const auto offset = family == scene_feed::engine::Family::eCreation ? scene_feed::engine::driver.offset : nullptr;
    camera_.Begin(type, generation_, sequence, route.width, route.height, demand_, offset);
    layers_.Open(device, owner->get_current_back_buffer(), route.width, route.height, demand_.layers);
    saved_.Open(list, demand_);
    uint64_t direct_motion = 0;
    const auto report = producer.TakeMotionFeedback(&direct_motion);
    observer_.Open(list, owner, sequence, route.width, route.height, demand_, Connect(type), report, direct_motion);
  }

  Frame Close(api::command_queue* queue, api::resource displayed, const Producer& producer) {
    const auto* page = producer.State();
    if (!page || !page->RequestedScene() || page->route.generation != generation_) {
      Reset();
      return {};
    }
    const ScopedIgnore ignore;
    auto interval = observer_.Close(queue->get_immediate_command_list(), displayed);
    if (!interval) {
      Reset();
      return {};
    }
    auto& pass = *interval;
    saved_.Close(pass);
    const auto camera = camera_.Finish(pass.temporal ? &pass : nullptr);
    Frame frame;
    // Graph accepts a history read only from the preceding contiguous
    // source interval. Close runs before BeginFrame advances this output.
    if (pass.temporal && pass.history.id) frame.reference = producer.CurrentSequence();
    if (page->RequestedMotion()) {
      frame.motion = ToImage(pass.motion);
      frame.motion_layout = pass.motion.Layout();
      if (pass.alternate_motion.image) {
        frame.alternate_motion = ToImage(pass.alternate_motion.image);
        frame.alternate_motion_layout = pass.alternate_motion.image.Layout();
      }
    }
    if (page->RequestedDepth() != DepthDemand::NONE) {
      frame.depth = ToImage(pass.depth, pass.reversed);
      if (pass.alternate_depth.image) {
        frame.alternate_depth = ToImage(pass.alternate_depth.image, pass.alternate_depth.reversed);
        frame.alternate_linked_depth = pass.alternate_depth.linked;
      }
    }
    if (page->RequestedHudless()) frame.before_ui = layers_.Take(displayed, &frame.nothing_over, &frame.layer_rule);
    frame.camera = camera.camera;
    frame.jitter = camera.jitter;
    frame.jitter_known = camera.jitter_known;
    const auto& view = pass.temporal ? pass.color : pass.depth.width ? pass.depth : pass.motion;
    frame.width = view.width;
    frame.height = view.height;
    frame.linked_depth = pass.linked_depth && frame.depth;
    temporal_ = pass.temporal;
    upscale_ = temporal_ && frame.width && frame.height && pass.output.width > frame.width && pass.output.height > frame.height;
    controls_.Finish(frame);
    return frame;
  }

  void Describe(scene_feed::engine::ScreenFrame& screen, const Frame& frame) const noexcept {
    screen.scene_depth = bool(frame.depth);
    screen.taa_at_scene_size = temporal_ && !upscale_;
    screen.scene_width = frame.width;
    screen.scene_height = frame.height;
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy
