/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../sr/scene_dx11.hpp"
#include "../temporal/scene_feed_dx11.hpp"
#include "../temporal/scene_engine_runtime.hpp"
#include "../temporal/scene_layer_policy_dx11.hpp"

namespace renodx::addons::dlss5::internal::scene_layers {
namespace api = reshade::api;
#include "../temporal/scene_layers_dx11.hpp"
}  // namespace renodx::addons::dlss5::internal::scene_layers

namespace renodx::addons::dlss5::bridge::scene11 {

namespace api = reshade::api;
namespace feed = scene_feed::dx11;
namespace scene = sr::scene_dx11;
namespace layer = ::renodx::addons::dlss5::internal::scene_layers::dx11;
using Fields = feed::ue4::Fields;

namespace internal {

// Bridge selects one application output. The shared production observer
// already owns its graph, camera history, audit and private decoded images.
struct Selection {
  std::mutex mutex;
  output_framerate::OutputIdentity output;
  scene_feed::engine::Cache engine;
  std::optional<layer::Watch> layers;

  void Clear() noexcept {
    if (!output) return;
    feed::Reset();
    scene::Reset();
    engine.Reset();
    layers.reset();
    output = {};
  }
};

inline Selection selected;

}  // namespace internal

inline void Reset() noexcept {
  std::lock_guard lock(internal::selected.mutex);
  internal::selected.Clear();
}

inline void Retire(const void* chain, ID3D11DeviceContext* skipped = nullptr) noexcept {
  std::lock_guard lock(internal::selected.mutex);
  if (internal::selected.output.swapchain == reinterpret_cast<uintptr_t>(chain)) {
    internal::selected.Clear();
  } else if (skipped) {
    feed::discovery::PeerPresent(skipped);
  }
}

// The source has no NR recorder. Reuse the native immediate-context
// observer directly, and only for the selected game's swap buffer.
inline void BindLayers(api::command_list* list, uint32_t count, const api::resource_view* colors,
                       api::resource_view) noexcept {
  if (!layer::Observing(list)) return;
  try {
    layer::Bind(list, count, colors);
  } catch (const std::bad_alloc&) {
    // Failure to remember an optional target must not affect the draw.
  }
}

inline void DestroyLayers(api::command_list* list) {
  if (list->get_device()->get_api() == api::device_api::d3d11 && list->get_private_data<layer::Bound>()) {
    list->destroy_private_data<layer::Bound>();
  }
}

inline bool ObserveLayerDraw(api::command_list* list, const feed::Draw& draw, uint32_t instances) {
  if (!layer::Observing(list)) return false;
  layer::Draw(list, [&](ID3D11DeviceContext* context, layer::Output* output, uint64_t target) {
    layer::ObserveDraw(context, output, target, draw, instances);
  });
  return false;
}

inline bool LayerDraw(api::command_list* list, uint32_t vertices, uint32_t instances, uint32_t first, uint32_t start) {
  return ObserveLayerDraw(list, {.count = vertices, .first = first, .instance = start}, instances);
}

inline bool LayerIndexed(api::command_list* list, uint32_t indices, uint32_t instances, uint32_t first, int32_t base, uint32_t start) {
  return ObserveLayerDraw(list, {.count = indices, .first = first, .instance = start, .base_vertex = base, .indexed = true}, instances);
}

inline bool LayerCopyRegion(api::command_list* list, api::resource source, uint32_t source_subresource,
                            const api::subresource_box* source_box, api::resource destination, uint32_t dest_subresource,
                            const api::subresource_box* box, api::filter_mode) {
  if (layer::Observing(list)) {
    layer::Copy(list, source, source_subresource, source_box, destination, dest_subresource, box);
  }
  return false;
}

inline bool LayerCopy(api::command_list* list, api::resource source, api::resource destination) {
  return LayerCopyRegion(list, source, 0, nullptr, destination, 0, nullptr, {});
}

inline bool LayerClear(api::command_list* list, api::resource_view view, const float* color, uint32_t count, const api::rect*) {
  if (!layer::Observing(list)) return false;
  layer::Clear(list, view, color, count);
  return false;
}

// The TAA pass may already exist when a carrier first requests fields.
// Keep shader declarations, and arm the expensive observations only on demand.
inline void Events(bool install, decltype(&feed::discovery::OnClearDepth) clear) {
  using Event = reshade::addon_event;
#define NR_BRIDGE_LAYER_EVENT(event, handler) \
  if (install) reshade::register_event<Event::event>(&handler); \
  else reshade::unregister_event<Event::event>(&handler)
  NR_BRIDGE_LAYER_EVENT(bind_render_targets_and_depth_stencil, BindLayers);
  NR_BRIDGE_LAYER_EVENT(destroy_command_list, DestroyLayers);
  NR_BRIDGE_LAYER_EVENT(draw, LayerDraw);
  NR_BRIDGE_LAYER_EVENT(draw_indexed, LayerIndexed);
  NR_BRIDGE_LAYER_EVENT(copy_resource, LayerCopy);
  NR_BRIDGE_LAYER_EVENT(copy_texture_region, LayerCopyRegion);
  NR_BRIDGE_LAYER_EVENT(clear_render_target_view, LayerClear);
#undef NR_BRIDGE_LAYER_EVENT
  if (install) {
    reshade::register_event<Event::init_pipeline>(feed::OnInitPipeline);
    feed::InstallConstantEvents();
    reshade::register_event<Event::push_descriptors>(feed::internal::OnVertexBind);
    feed::SetObserver(scene::OnPass, scene::SHADER_CRC32, scene::TAAU_SHADER_CRC32, true);
    reshade::register_event<Event::dispatch>(feed::OnDispatch);
    feed::InstallGraphEvents(clear);
  } else {
    reshade::unregister_event<Event::init_pipeline>(feed::OnInitPipeline);
    reshade::unregister_event<Event::push_descriptors>(feed::internal::OnVertexBind);
    feed::UninstallConstantEvents();
    reshade::unregister_event<Event::dispatch>(feed::OnDispatch);
    feed::UninstallGraphEvents(clear);
    feed::SetObserver(nullptr);
    Reset();
  }
}

// Enter before the source Present can be skipped. A missing base cannot
// extend this chain's temporal interval into its next application frame.
class Interval {
  ID3D11DeviceContext* context_;
  const void* chain_;

 public:
  feed::discovery::DepthProjection projection;
  feed::ComPtr<ID3D11Texture2D> before_ui;
  scene_feed::layer_rule::Sample layer_rule;
  bool nothing_over = false;
  std::optional<scene_feed::engine::Result> recognized;
#if defined(NR_NEXUS_DEV_CONTROL)
  struct Trace {
    feed::discovery::DepthSource::Observation depth;
    uint64_t observation = 0;
    uint32_t visited = 0, partial = 0;
    bool tied = false, matched = false;
    const char* reason = "";
  } trace;
#endif
  Interval(ID3D11DeviceContext* context, const void* chain) noexcept : context_(context), chain_(chain) {}
  Interval(api::command_queue* queue, api::swapchain* chain) noexcept
      : Interval(chain->get_device()->get_api() == api::device_api::d3d11
                     ? reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(queue->get_native()))
                     : nullptr, chain) {}
  Interval(const Interval&) = delete;
  Interval& operator=(const Interval&) = delete;
  ~Interval() {
    if (context_) Retire(chain_, context_);
  }

  // Submit copies on this immediate context before the next application
  // pass reuses these textures. UVs map current to previous (sequence - 1)
  // without jitter. Raster phase is in active input pixels, right/down.
  // R8 coverage is 0 unknown, 1 reconstructed, 2 game. A game-only
  // field can contain gaps. Depth is already near-one R32F.
  std::optional<Fields> Take(ID3D11Texture2D* displayed, HWND window, uint64_t generation,
                             uint64_t sequence, bool need_motion, bool need_depth, bool need_camera = false,
                             bool relearn_camera = false, feed::discovery::DepthExport available = {},
                             bool want_layer = false) noexcept {
    auto* context = std::exchange(context_, nullptr);
    if (!context) return {};
    auto& state = internal::selected;
    std::lock_guard lock(state.mutex);
    const bool inputs = need_motion || need_depth;
    if ((!inputs && !want_layer) || !displayed || !generation || !sequence || !scene_feed::Enabled()) {
      state.Clear();
      return {};
    }
    D3D11_TEXTURE2D_DESC desc{};
    displayed->GetDesc(&desc);
    feed::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const output_framerate::OutputIdentity output{
        .swapchain = reinterpret_cast<uintptr_t>(chain_), .device = reinterpret_cast<uintptr_t>(device.Get()),
        .generation = generation};
    if (state.output != output) state.Clear();
    std::optional<Fields> fields;
    bool discover_depth = need_depth;
    if (state.output) {
      const auto proof = feed::FinishGraph(context, sequence, generation, desc.Width, desc.Height, displayed, available);
      if (want_layer) {
        before_ui = proof.before_ui;
        layer_rule = layer::CameraLayer(before_ui.Get(), proof.layer_layout);
      }
      const auto display = scene::QualifyDisplay(context, sequence, generation, output, proof);
      if (display == scene::DisplayStatus::READY) {
        fields = scene::Read(context, sequence, generation);
        if (fields && (fields->frame.width != desc.Width || fields->frame.height != desc.Height)) fields.reset();
      }
      if (display != scene::DisplayStatus::UNRELATED) {
        if (need_motion) scene::CompleteUnity(context, proof, fields);
        scene::CompleteLive(context, displayed, proof, fields, need_motion, need_depth);
      }
      // An independent D needs a fresh capture next frame. Decide before
      // completion so it cannot turn its own observation off.
      discover_depth = need_depth && (!fields || !fields->depth);
      if (discover_depth && display != scene::DisplayStatus::UNRELATED) {
        // Decoded fields have one active extent in the Bridge protocol.
        scene::CompleteDepth(context, proof, fields, &projection, relearn_camera, true);
#if defined(NR_NEXUS_DEV_CONTROL)
        auto& graph = feed::discovery::window;
        std::lock_guard graph_lock(graph.mutex);
        const auto* tracker = graph.tracker.get();
        if (tracker && tracker->finished && tracker->depth_source.enabled && tracker->frame.sequence == sequence) {
          const auto& last = tracker->scene.last;
          trace = {tracker->SelectedDepth().observation, graph.finishes, last.visited, last.partial, last.depth.tied,
                   proof.independent_depth != 0, tracker->scene.lastWhy};
        }
#endif
      }
    }
    // A camera capture takes priority when it actually delivered H. Do
    // not keep another pre-alpha copy running on a stable engine path.
    if (!want_layer || before_ui) {
      state.layers.reset();
    } else {
      try {
        if (!state.layers) state.layers.emplace();
        state.layers->route = scene_feed::database::Route::BRIDGE;
        before_ui = state.layers->Take(context, reinterpret_cast<uintptr_t>(displayed), &nothing_over);
        layer_rule = state.layers->rule;
      } catch (const std::bad_alloc&) {
        state.layers.reset();
      }
    }
    state.output = output;
    const auto engine = state.engine.Get(output.device, window);
    recognized = engine;
    // Known permutations can supply the fields without a graph. A missing
    // depth can also come from the displayed DSV without a temporal pass.
    feed::UnityRequest unity;
    if (engine.id == scene_feed::engine::Id::UNITY && scene_feed::engine::Applied(window).scene) {
      unity = {output.swapchain, need_motion, want_layer};
    }
    scene::OnPresent(context, sequence, generation, inputs, false, nullptr, nullptr, output, 0, false, nullptr,
                     engine, need_motion);
    const bool discover = !fields || fields->layout || !fields->shader_generation || discover_depth;
    feed::OnPresent(context, sequence, desc.Width, desc.Height, inputs, generation, displayed, discover,
                    discover ? engine.VerifiedFamily() : feed::MotionFamily::eNone, discover_depth,
                    need_camera && discover_depth && (!fields || !fields->motion) ? output.device : 0, nullptr, unity, need_motion);
    return fields;
  }
};

}  // namespace renodx::addons::dlss5::bridge::scene11
