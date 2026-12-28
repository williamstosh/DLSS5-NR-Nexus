/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

#include "../sr/scene_dx11.hpp"
#include "../temporal/scene_feed_dx11.hpp"
#include "../temporal/scene_engine_runtime.hpp"

namespace renodx::addons::dlss5::bridge::scene11 {

namespace api = reshade::api;
namespace feed = scene_feed::dx11;
namespace scene = sr::scene_dx11;
using Fields = feed::ue4::Fields;

namespace internal {

// Bridge selects one application output. The shared production observer
// already owns its graph, camera history, audit and private decoded images.
struct Selection {
  std::mutex mutex;
  output_framerate::OutputIdentity output;
  scene_feed::engine::Cache engine;

  void Clear() noexcept {
    if (!output) return;
    feed::Reset();
    scene::Reset();
    engine.Reset();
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

// The TAA pass may already exist when a carrier first requests fields.
// Keep shader declarations, and arm the expensive observations only on demand.
inline void Events(bool install, decltype(&feed::discovery::OnClearDepth) clear) {
  using Event = reshade::addon_event;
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
  // R8 coverage is 0 unknown, 1 reconstructed, 2 game. Only a dense game
  // field reports discovered_motion. Depth is already near-one R32F.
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
      if (want_layer) before_ui = proof.before_ui;
      const auto display = scene::QualifyDisplay(context, sequence, generation, output, proof);
      if (display == scene::DisplayStatus::READY) {
        bool continuous = false;
        fields = scene::Read(context, sequence, generation, nullptr, &continuous);
        if (fields && (fields->frame.width != desc.Width || fields->frame.height != desc.Height)) fields.reset();
        if (fields && !continuous) {
          fields->motion.Reset();
          fields->coverage.Reset();
        }
      }
      if (need_motion && display != scene::DisplayStatus::UNRELATED) scene::CompleteUnity(context, proof, fields);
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
          trace = {tracker->depth_source.observation, graph.finishes, last.visited, last.partial, last.depth.tied,
                   proof.independent_depth != 0, tracker->scene.lastWhy};
        }
#endif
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
                    need_camera && discover_depth && (!fields || !fields->motion) ? output.device : 0, nullptr, unity);
    return fields;
  }
};

}  // namespace renodx::addons::dlss5::bridge::scene11
