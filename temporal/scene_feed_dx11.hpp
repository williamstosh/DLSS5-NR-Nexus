/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include "../bridge/host_shutdown.hpp"
#include "../bridge/official_dx11/depth_events.hpp"
#include "scene_inputs_dx11.hpp"
#include "scene_constants_dx11.hpp"
#include "scene_graph_dx11.hpp"
#include "scene_ue4_layout_dx11.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "scene_capture_dx11.hpp"
#endif

namespace renodx::addons::dlss5::scene_feed::dx11 {

// Resources are borrowed for this immediate-context callback only. The receiver
// owns any copy required after the pass and all decisions about semantic trust.
using PassObserver = bool (*)(ID3D11DeviceContext*, const Pass&, const Resources&) noexcept;

namespace internal {

struct ShaderFilter {
  uint32_t primary = 0, alternate = 0;
  bool compute_only = false;
  bool operator==(const ShaderFilter&) const = default;

  bool Restricted() const noexcept { return primary != 0 || alternate != 0; }

  bool Matches(uint32_t crc) const noexcept {
    return !Restricted() || (crc != 0 && (crc == primary || crc == alternate));
  }

  Ue4Program Temporal(const database::program::Bindings& program) const noexcept {
    using enum database::Field;
    const auto& motion = program.Get(MOTION);
    if (!motion.Direct() || motion.value != "srv.xy.ue4") return Ue4Program::NONE;
    if (program.pass == "taa" && Matches(ue4::SHADER_CRC32)) return Ue4Program::TAA;
    if (program.pass == "taau" && Matches(ue4::TAAU_SHADER_CRC32)) return Ue4Program::TAAU;
    return Ue4Program::NONE;
  }
};

struct Observation {
  Frame frame;
  uint64_t scene_generation = 0, camera_device = 0;
  UnityRequest unity;
  PassObserver observer = nullptr;
  ShaderFilter filter;
  bool discover = false, tracing = false, reuse_views = false, discard = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t capture = 0;
#endif
};

struct State {
  std::shared_mutex mutex;
  ID3D11DeviceContext* context = nullptr;
  Observation current;
  uint32_t index = 0;
  PassObserver observer = nullptr;
  ShaderFilter filter;
};
inline State state;
inline std::atomic<ID3D11DeviceContext*> active_context{nullptr};
inline std::atomic_bool active_draws{false};

inline thread_local bool observing_pass = false;

struct ObservationScope {
  ObservationScope() { observing_pass = true; }
  ~ObservationScope() { observing_pass = false; }
};

inline bool Observe(ID3D11DeviceContext* context, bool compute, std::array<uint32_t, 3> groups = {},
                    Draw draw = {}) noexcept {
  if (context == nullptr || active_context.load(std::memory_order_acquire) != context || !scene_feed::Enabled()) return false;
  if (observing_pass) return false;
  const ObservationScope guard;
#if defined(NR_NEXUS_DEV_CONTROL)
  CpuSample lookup(compute ? &cpu_trace.dispatch : &cpu_trace.draw, 17);
#endif
  Observation window;
  uint32_t index = 0;
  {
    std::unique_lock lock(state.mutex);
    if (context != state.context || state.current.scene_generation != scene_feed::Generation()) return false;
    window = state.current;
    index = ++state.index;
  }
  const bool indirect = compute && !groups[2];
  if (indirect && !window.tracing) return false;
  if (window.unity.layer && !window.observer) {
    if (!compute) discovery::GeometryDraw(context);
    return false;
  }

  // A fullscreen triangle can write a DSV without a pixel shader or RTV.
  // Follow its depth binding even if no color pass can be described.
  if (!compute && window.tracing && (window.unity.owner || discovery::window.watch_depth.load(std::memory_order_relaxed))) {
    if (discovery::GeometryDraw(context, true, draw)) return false;
  }
  Shader identity{};
  UINT bytes = sizeof(identity);
  if (compute) {
    ComPtr<ID3D11ComputeShader> shader;
    context->CSGetShader(&shader, nullptr, nullptr);
    if (shader == nullptr) return false;
    shader->GetPrivateData(SHADER_KEY, &bytes, &identity);
  } else {
    ComPtr<ID3D11PixelShader> shader;
    context->PSGetShader(&shader, nullptr, nullptr);
    if (shader == nullptr) return false;
    shader->GetPrivateData(SHADER_KEY, &bytes, &identity);
  }
  bool match = window.observer != nullptr && (compute || !window.filter.compute_only)
               && window.filter.Matches(identity.crc32);
  // The observer stays armed when a known pass closes the graph. Resolve
  // its existing shader tag even then, only for the two UE4 CS declarations.
  const bool temporal = compute && window.observer && window.filter.Restricted() && identity.taa_srvs
      && identity.buffers == 3u;
  const auto program = window.tracing || temporal ? database::program::Read(identity.program) : nullptr;
  const auto declared = temporal && program ? window.filter.Temporal(*program) : Ue4Program::NONE;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!match && !window.tracing && declared == Ue4Program::NONE && window.capture == 0) return false;
  lookup.Stop();
  CpuSample bindings(match ? &cpu_trace.bindings : &cpu_trace.capture_scan, match ? 1 : 17);
#else
  if (!match && !window.tracing && declared == Ue4Program::NONE) return false;
#endif
  UINT srv_count = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
  if (identity.reflected) {
    auto remaining = identity.textures.count();
    if (remaining < 2 && !window.tracing) return false;
    // Query through the last declared slot, including holes, without taking
    // and releasing COM references for every stale high-numbered binding.
    srv_count = 0;
    while (remaining != 0) {
      if (identity.textures[srv_count]) --remaining;
      ++srv_count;
    }
  }
  Pass pass{.frame = window.frame, .index = index, .compute = compute, .shader = identity, .groups = groups, .draw = draw};
  if (!compute) {
    UINT count = 1;
    context->RSGetViewports(&count, &pass.viewport);
    if (count != 1 || pass.viewport.Width < window.frame.width * 0.25f
        || pass.viewport.Height < window.frame.height * 0.25f) return false;
  }

  Resources resources;
  discovery::ProgramRoles::DepthAttachment attached;
  discovery::ViewReader reader{.reuse = window.reuse_views};
  const auto read_outputs = [&]<class View, class Desc>(std::array<View*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT>& views,
                                                        Desc, auto dimension) {
    for (uint32_t slot = 0; slot < views.size(); ++slot) {
      ComPtr<View> view;
      view.Attach(views[slot]);
      if (view == nullptr) continue;
      const auto auxiliary = reader.auxiliary;
      if (!reader.Read<Desc>(view.Get(), dimension, pass.frame, slot, &pass.outputs[pass.output_count],
                             &resources.outputs[pass.output_count])) {
        pass.other_views = true;
        if (reader.auxiliary == auxiliary) reader.missing_image = true;
        continue;
      }
      ++pass.output_count;
    }
  };
  if (compute) {
    std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> views{};
    context->CSGetUnorderedAccessViews(0, static_cast<UINT>(views.size()), views.data());
    read_outputs(views, D3D11_UNORDERED_ACCESS_VIEW_DESC{}, D3D11_UAV_DIMENSION_TEXTURE2D);
  } else {
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> views{};
    const auto* binding = program && discovery::window.watch_depth.load(std::memory_order_relaxed)
        ? &program->Get(database::Field::DEPTH) : nullptr;
    const bool read_dsv = binding && binding->Known() && binding->method == "shader.dsv"
                          && binding->value == "dsv" && !binding->slot;
    ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(static_cast<UINT>(views.size()), views.data(), read_dsv ? depth.GetAddressOf() : nullptr);
    read_outputs(views, D3D11_RENDER_TARGET_VIEW_DESC{}, D3D11_RTV_DIMENSION_TEXTURE2D);
    if (depth) {
      // A read-only attachment can name the depth used for linearization.
      // Do not pass it to the geometry writer or cache it as writable.
      D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
      depth->GetDesc(&desc);
      discovery::TargetView view;
      if (binding->Fits(desc.Format) && view.Read(desc) && !view.mip && view.count == 1
          && ReadSurface(depth.Get(), pass.frame, 0, view.mip, desc.Format, &attached.surface,
                         std::addressof(attached.texture), true, view.slice)) {
        attached.state = binding->state;
      }
    }
  }
  // The scene may follow a reduced bloom output or a history UAV.
  bool picture = false;
  for (UINT i = 0; i < pass.output_count; ++i) {
    picture |= SceneSize(pass.frame, pass.outputs[i].width, pass.outputs[i].height);
  }
  if (!picture) return false;

  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
  if (compute) {
    context->CSGetShaderResources(0, srv_count, views.data());
  } else {
    context->PSGetShaderResources(0, srv_count, views.data());
  }
  for (uint32_t slot = 0; slot < srv_count; ++slot) {
    ComPtr<ID3D11ShaderResourceView> view;
    view.Attach(views[slot]);
    if (pass.shader.reflected && !pass.shader.textures[slot]) continue;
    if (view == nullptr) {
      if (pass.shader.reflected) {
        pass.other_views = true;
        ++reader.auxiliary;
      }
      continue;
    }
    auto& surface = pass.inputs[pass.input_count];
    const auto auxiliary = reader.auxiliary;
    if (!reader.Read<D3D11_SHADER_RESOURCE_VIEW_DESC>(view.Get(), D3D11_SRV_DIMENSION_TEXTURE2D, pass.frame, slot,
                                                     &surface, &resources.inputs[pass.input_count])) {
      pass.other_views = true;
      if (auxiliary == reader.auxiliary) reader.missing_image = true;
      continue;
    }
    ++pass.input_count;
    if (surface.kind == Kind::COLOR) ++pass.colors;
    if (surface.kind == Kind::DEPTH) ++pass.depths;
    if (surface.kind == Kind::MOTION) ++pass.motions;
  }
  bool read_projection = false;
  if (window.tracing || program) {
    std::shared_ptr<const database::program::Bindings> projection;
    const auto roles = discovery::ProgramRoles::Resolve(&pass, program, &projection, &attached);
    // The existing decoder reads t1/t2/t3 in place. UE4.24 binds history
    // at t4; a stencil view moves it to t5. Keep all other layouts on the
    // normal CRC or graph path, including a temporarily missing binding.
    if (declared != Ue4Program::NONE && pass.input_count == identity.taa_srvs
        && roles.color == 1 && roles.depth == 2 && roles.motion == 3
        && roles.history == pass.input_count - 1 && roles.output == 0
        && pass.inputs[2].depth_encoding == DepthEncoding::DEVICE) {
      pass.ue4_program = declared;
      match = true;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    // A known UE4 pass can reach the same decoder by CRC with a different
    // color format. Attribute only the matching reads the decoder makes.
    if (roles.motion == 3 && pass.inputs[3].motion_encoding == MotionEncoding{MotionEncoding::Basis::UE4}) {
      pass.ue4_motion = roles.motion_rule;
    }
    if (roles.depth == 2 && pass.inputs[2].depth_encoding == DepthEncoding::DEVICE) {
      pass.ue4_depth = roles.depth_rule;
    }
#endif
    // The graph must associate a linearized plane with this draw's VP,
    // before accepting the depth. The observer reuses the same CB ranges.
    if (projection && discovery::window.watch_depth.load(std::memory_order_relaxed)) {
      constants.Read(context, &resources, compute, &pass, std::move(projection));
      read_projection = true;
    }
    if (window.tracing) discovery::Record(context, &pass, reader, roles, &resources);
    if (indirect) return false;
    if ((pass.graph.accepted || pass.graph.stretch_input < pass.input_count) && window.observer) match = true;
  }
  if (!pass.graph.accepted && pass.graph.stretch_input >= pass.input_count
      && (pass.colors == 0 || (pass.depths == 0 && pass.motions == 0))) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!match && !window.capture) return false;
#else
  if (!match) return false;
#endif

  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  pass.qpc = now.QuadPart;
#if defined(NR_NEXUS_DEV_CONTROL)
  bindings.Stop();
#endif
  if (read_projection && resources.constant_program) {
    const auto& dimensions = resources.constant_program->Get(database::Field::DIMENSIONS);
    if (dimensions.Direct()) {
      PassConstants(pass, resources).ApplyDimensions(dimensions, &pass);
    }
  } else if (!read_projection && match && window.filter.Restricted() && (compute || pass.graph.accepted)) {
    constants.Read(context, &resources, compute, &pass, pass.graph.accepted && pass.graph.temporal ? program : nullptr);
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  if (window.capture != 0) {
    resources.capture_session = window.capture;
    CapturePass(context, window.capture, pass, resources, window.observer == nullptr);
  }
  if (!match) return false;
  CpuSample observer(&cpu_trace.observer);
#endif
  if (!scene_feed::Enabled() || window.scene_generation != scene_feed::Generation()) return false;
  const bool replaced = window.observer(context, pass, resources) && (compute || draw.count);
  if (replaced && pass.graph.camera_redirect) {
    // Before UI means the actual scene delivered to the screen. Keep the
    // matching full-size post-blit image, not the low camera texture.
    auto& graph = discovery::window;
    std::lock_guard lock(graph.mutex);
    if (graph.tracker && graph.tracker->unity && !graph.tracker->finished
        && graph.tracker->frame.epoch == pass.frame.epoch && graph.tracker->frame.sequence == pass.frame.sequence) {
      auto& source = *graph.tracker->unity;
      source.redirected = pass.outputs[0].id;
      source.redirected_at = graph.tracker->scene.trace.Size();
      source.scaled_layer = resources.camera_overlay ? resources.camera_layer != nullptr
          : window.unity.layer && source.after_scale.Save(context, pass.outputs[0], resources.outputs[0].Get());
      if (source.scaled_layer) {
        source.redirect_layout = discovery::BindingLayout::Of(pass).primary;
      }
    }
  }
  return replaced;
}

}  // namespace internal

inline void SetObserver(PassObserver observer, uint32_t shader = 0, uint32_t alternate = 0, bool compute_only = false) {
  const internal::ShaderFilter filter{shader, alternate, compute_only};
  std::unique_lock lock(internal::state.mutex);
  if (internal::state.observer == observer && internal::state.filter == filter) return;
  internal::constants.Begin(nullptr, false);
  discovery::Reset();
  internal::state.current.discover = internal::state.current.tracing = internal::state.current.reuse_views = false;
  internal::state.observer = observer;
  internal::state.filter = filter;
  internal::state.current.observer = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (internal::state.current.capture != 0) return;
#endif
  internal::active_draws.store(false, std::memory_order_release);
  internal::active_context.store(nullptr, std::memory_order_release);
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void CancelCapture() {
  internal::Request retired;
  auto& state = internal::state;
  std::unique_lock lock(state.mutex);
  state.current.capture = 0;
  internal::active_draws.store(state.current.tracing || (state.current.observer && !state.current.filter.compute_only),
                               std::memory_order_release);
  if (state.current.observer == nullptr) {
    internal::constants.Begin(nullptr, false);
    internal::active_context.store(nullptr, std::memory_order_release);
  }
  std::unique_lock capture_lock(internal::capture_state.mutex);
  std::swap(internal::capture_state.request, retired);
}
#endif

inline void Reset(ID3D11DeviceContext* context = nullptr, reshade::api::command_queue* queue = nullptr) {
  auto& state = internal::state;
  std::unique_lock lock(state.mutex);
  if (context != nullptr && state.context != context) return;
  const bool detach = queue && state.current.discard;
  internal::active_draws.store(false, std::memory_order_release);
  internal::active_context.store(nullptr, std::memory_order_release);
  state.context = nullptr;
  internal::constants.Begin(nullptr, false);
  discovery::Reset();
  state.current = {};
#if defined(NR_NEXUS_DEV_CONTROL)
  internal::InterruptCapture("source_reset");
#endif
  lock.unlock();
  if (detach) bridge::official_dx11::Detach(queue);
}

// Unity CameraEvent.AfterEverything. Keep the same state -> graph lock
// order as FinishGraph. Off, a new owner or a late callback is a no-op.
inline void UnityScene(uintptr_t owner, uint64_t base) noexcept {
  if (!owner || !scene_feed::Enabled() || internal::observing_pass) return;
  const internal::ObservationScope observing;
  auto& state = internal::state;
  std::unique_lock state_lock(state.mutex);
  const auto& current = state.current;
  if (!state.context || current.unity.owner != owner || current.frame.sequence != base + 1
      || !current.tracing || current.scene_generation != scene_feed::Generation()) return;
  auto& graph = discovery::window;
  std::unique_lock graph_lock(graph.mutex);
  if (!graph.tracker || graph.active.load(std::memory_order_relaxed) != state.context) return;
  graph.Flush();
  auto* source = graph.tracker->unity.get();
  if (!source || source->seen || graph.tracker->finished) return;
  auto* context = state.context;
  if (!current.unity.scene_sr || !current.observer) {
    graph.tracker->CaptureUnity(context);
    return;
  }
  Resources resources;
  resources.outputs[0] = source->last.texture;
  graph.tracker->CaptureUnity(context);
  Pass pass{.frame = current.frame, .index = ++state.index};
  if (!source->CameraPass(pass, resources)) return;
  const auto observer = current.observer;
  const bool layer = current.unity.layer;
  graph_lock.unlock();
  state_lock.unlock();

  // Evaluating or retiring a feature may call the SDK observer itself.
  // Do not enter either with an acquisition lock or Unity's lease held.
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  pass.qpc = now.QuadPart;
  ComPtr<ID3D11Predicate> predicate;
  BOOL expected = FALSE;
  context->GetPredication(&predicate, &expected);
  if (predicate) context->SetPredication(nullptr, FALSE);
  ComPtr<ID3D11ShaderResourceView> result;
  resources.camera_result = &result;
  if (observer(context, pass, resources) && layer) {
    // The in-place result now precedes Unity's UI. Reuse the saved plane.
    discovery::CopyWhole(context, resources.inputs[0].Get(), resources.outputs[0].Get(), 0);
  }
  if (predicate) context->SetPredication(predicate.Get(), expected);
  if (result) {
    graph_lock.lock();
    if (!graph.tracker || graph.tracker->finished || graph.active.load(std::memory_order_relaxed) != context
        || graph.tracker->frame.epoch != pass.frame.epoch || graph.tracker->frame.sequence != pass.frame.sequence
        || !graph.tracker->unity || graph.tracker->unity->camera_event != pass.index) return;
    const auto reversed = graph.tracker->depth_source.image.reversed;
    graph.tracker->unity->overlay.Open(result.Get(), pass.frame, pass.outputs[0], scene_depth::RawInverted(reversed));
    graph.watch_ui.store(true, std::memory_order_release);
  }
}

// Seal before consumers read the current frame. OnPresent opens the next
// interval only after the owner has resolved demand and higher-priority input.
inline discovery::DisplayProof FinishGraph(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                                          uint32_t width, uint32_t height, ID3D11Texture2D* displayed,
                                          discovery::DepthExport available = {}) noexcept {
  if (!context || !displayed || !sequence || !epoch) return {};
  const auto& state = internal::state;
  std::lock_guard state_lock(internal::state.mutex);
  if (context != state.context || !state.current.tracing || !scene_feed::Enabled()
      || state.current.scene_generation != scene_feed::Generation()) return {};
  auto& graph = discovery::window;
  std::lock_guard graph_lock(graph.mutex);
  if (!graph.tracker) return {};
  const auto& frame = graph.tracker->frame;
  if (frame.sequence != sequence || frame.epoch != epoch || frame.width != width || frame.height != height) return {};
  return graph.Finish(displayed, available);
}

// Called at the end of an actual application frame. A generated image or a
// repeat must not open another observation window.
inline void OnPresent(ID3D11DeviceContext* context, uint64_t frame, uint32_t width, uint32_t height,
                      bool observe, uint64_t epoch = 0, ID3D11Texture2D* displayed = nullptr, bool discover = false,
                      MotionFamily family = MotionFamily::eNone, bool discover_depth = false, uint64_t camera_device = 0,
                      reshade::api::command_queue* queue = nullptr, UnityRequest unity = {}, bool discover_motion = false) {
  const auto generation = scene_feed::Generation();
  if (!scene_feed::Enabled() || context == nullptr || width == 0 || height == 0 || frame == UINT64_MAX
      || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    Reset(context, queue);
    return;
  }
  auto& state = internal::state;
  std::unique_lock lock(state.mutex);
  internal::active_context.store(nullptr, std::memory_order_release);
  internal::Observation next{.frame = {.sequence = frame + 1, .epoch = epoch, .width = width, .height = height,
                                       .family = observe && discover ? family : MotionFamily::eNone},
                             .scene_generation = generation, .camera_device = camera_device, .unity = unity,
                             .observer = (observe ? state.observer : nullptr), .filter = state.filter};
  const auto& previous = state.current.frame;
  const bool continuous = state.current.scene_generation == generation && context == state.context && previous.epoch == epoch
                          && previous.sequence == frame && previous.width == width && previous.height == height;
  next.discover = ((next.observer && discover) || unity.owner) && displayed && epoch;
  if (next.discover || state.current.discover) {
    // A verified pass can stop discovery and drop its family hint without changing the source or its constant ranges.
    const bool same_graph = continuous && previous.family == next.frame.family;
    next.tracing = discovery::Advance(context, next.frame, displayed, next.discover, same_graph, &next.reuse_views,
                                      discover_depth, camera_device, unity, discover_motion);
  }
  bool track_constants = next.observer != nullptr && next.filter.Restricted();
  bool keep_ranges = continuous && track_constants && state.current.observer == next.observer;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (state.current.capture != 0 && !continuous) internal::InterruptCapture("source_changed", state.current.capture);
  next.capture = internal::AdvanceCapture(context, state.current.capture);
  if (next.capture != 0 && !next.observer) {
    // A passive diagnostic must not warm a future production observer.
    track_constants = true;
    keep_ranges = continuous && !state.current.observer && next.capture == state.current.capture;
  }
#endif
  internal::constants.Begin(track_constants ? context : nullptr, keep_ranges);
  // The same official-host notification covers a discarded DSV or
  // velocity RTV. Bridge already owns its context callback.
  next.discard = queue && next.discover && (discover_depth || discover_motion);
  const bool attach = next.discard && (!continuous || !state.current.discard);
  const bool detach = queue && !next.discard && state.current.discard;
  state.current = next;
  state.index = 0;
  state.context = context;
  bool needed = next.observer != nullptr || (next.tracing && unity.owner);
  bool draws = next.tracing || (needed && !next.filter.compute_only);
#if defined(NR_NEXUS_DEV_CONTROL)
  needed = needed || next.capture != 0;
  draws = draws || next.capture != 0;
  if (needed) internal::cpu_trace.windows.fetch_add(1, std::memory_order_relaxed);
#endif
  internal::active_draws.store(draws, std::memory_order_release);
  if (needed) internal::active_context.store(context, std::memory_order_release);
  lock.unlock();
  if (attach) {
    // Missing pre-discard notifications cannot invalidate a live DSV.
    bridge::official_dx11::Attach(reshade::internal::get_reshade_module_handle(), queue, discovery::OnDiscard);
  } else if (detach) {
    bridge::official_dx11::Detach(queue);
  }
}

inline bool ObserveDraw(reshade::api::command_list* list, Draw draw, uint32_t instances) noexcept {
  if (!list || !draw.count || !instances || !internal::active_draws.load(std::memory_order_relaxed)
      || !scene_feed::Enabled()) return false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (context != internal::active_context.load(std::memory_order_acquire)) {
    if (auto* notes = discovery::Recording(list)) notes->Draw(context);
    return false;
  }
  if (instances == 1 && draw.count >= 3 && draw.count <= 6) return internal::Observe(context, false, {}, draw);
  discovery::GeometryDraw(context, false, draw, instances);
  return false;
}

inline bool OnDraw(reshade::api::command_list* list, uint32_t vertices, uint32_t instances,
                   uint32_t first, uint32_t instance) noexcept {
  return ObserveDraw(list, {.count = vertices, .first = first, .instance = instance}, instances);
}

inline bool OnDrawIndexed(reshade::api::command_list* list, uint32_t indices, uint32_t instances,
                          uint32_t first, int32_t base_vertex, uint32_t instance) noexcept {
  return ObserveDraw(list, {.count = indices, .first = first, .instance = instance,
                            .base_vertex = base_vertex, .indexed = true}, instances);
}

inline bool OnDispatch(reshade::api::command_list* list, uint32_t x, uint32_t y, uint32_t z) noexcept {
  auto* active = internal::active_context.load(std::memory_order_acquire);
  if (!list || !active || !x || !y || !z) return false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (context != active) {
    if (auto* notes = discovery::Recording(list)) notes->Dispatch(context);
  } else if (x > 1 && y > 1 && z == 1) {
    return internal::Observe(context, true, {x, y, z});
  }
  return false;
}

namespace discovery {

// A known depth source can disappear for a cut. Keep the expensive reader
// asleep, but let a new DSV binding reopen this frame before the first draw.
inline void ResumeDepth(ID3D11DeviceContext* context) noexcept {
  auto& state = internal::state;
  std::unique_lock state_lock(state.mutex);
  auto& current = state.current;
  if (context != state.context || !current.discover || current.scene_generation != scene_feed::Generation()) return;
  std::lock_guard graph_lock(window.mutex);
  if (context != window.resume_depth.load(std::memory_order_acquire)) return;
  window.delivered_depth = false;
  current.tracing = Start(context, current.frame, &current.reuse_views, true, current.camera_device);
  if (current.tracing) internal::active_draws.store(true, std::memory_order_release);
}

inline void OnTargets(api::command_list* list, uint32_t, const api::resource_view*, api::resource_view depth) noexcept {
  if (depth.handle) {
    auto* resume = window.resume_depth.load(std::memory_order_acquire);
    if (resume && list && list->get_native() == reinterpret_cast<uintptr_t>(resume)) ResumeDepth(resume);
  }
  if (!Current(list)) return ListDirty(list);
  window.dirty.fetch_or(Window::TARGETS, std::memory_order_relaxed);
}

// Adapted from MFG Unlocker v1.8.2 live_d3d11.cpp, HookDraw*Indirect
// and HookDispatchIndirect. Copyright (c) 2026 Michael Robles (MIT).
// Keep the argument buffer on the GPU. A zero group count means unknown.
inline bool Indirect(ID3D11DeviceContext* context, api::indirect_command type) noexcept {
  if (!context || context != window.active.load(std::memory_order_acquire) || !scene_feed::Enabled()) return false;
  NoteCommand(context, type, false);
  using Type = api::indirect_command;
  if (type == Type::draw || type == Type::draw_indexed) {
    GeometryDraw(context);
  } else if (type == Type::dispatch) {
    internal::Observe(context, true, {});
  }
  return false;
}

inline bool OnIndirect(api::command_list* list, api::indirect_command type, api::resource, uint64_t, uint32_t, uint32_t) noexcept {
  if (auto* context = Current(list)) return Indirect(context, type);
  if (auto* notes = Recording(list)) {
    auto* deferred = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    if (type == api::indirect_command::draw || type == api::indirect_command::draw_indexed) {
      notes->Draw(deferred);
    } else if (type == api::indirect_command::dispatch) {
      notes->Dispatch(deferred);
    }
  }
  return false;
}

}  // namespace discovery

#define NR_NEXUS_GRAPH_EVENTS(Event)                                      \
  Event(draw, OnDraw)                                                    \
  Event(draw_indexed, OnDrawIndexed)                                     \
  Event(bind_render_targets_and_depth_stencil, discovery::OnTargets)     \
  Event(bind_viewports, discovery::OnViewports)                          \
  Event(bind_pipeline, discovery::OnDepthState)                          \
  Event(copy_resource, discovery::OnCopy)                                \
  Event(copy_texture_region, discovery::OnCopyRegion)                     \
  Event(resolve_texture_region, discovery::OnResolve)                     \
  Event(clear_render_target_view, discovery::OnClearColor)                 \
  Event(clear_unordered_access_view_float, discovery::OnClearColor)       \
  Event(clear_unordered_access_view_uint, discovery::OnClearUint)         \
  Event(draw_or_dispatch_indirect, discovery::OnIndirect)                 \
  Event(close_command_list, discovery::CloseList)                         \
  Event(reset_command_list, discovery::ResetList)                         \
  Event(destroy_command_list, discovery::DestroyList)                     \
  Event(execute_secondary_command_list, discovery::OnExecute)

inline void InstallGraphEvents(decltype(&discovery::OnClearDepth) clear) {
  reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(clear);
#define NR_NEXUS_GRAPH_REGISTER(event, callback) reshade::register_event<reshade::addon_event::event>(&callback);
  NR_NEXUS_GRAPH_EVENTS(NR_NEXUS_GRAPH_REGISTER)
#undef NR_NEXUS_GRAPH_REGISTER
}
inline void UninstallGraphEvents(decltype(&discovery::OnClearDepth) clear) {
  reshade::unregister_event<reshade::addon_event::clear_depth_stencil_view>(clear);
#define NR_NEXUS_GRAPH_UNREGISTER(event, callback) reshade::unregister_event<reshade::addon_event::event>(&callback);
  NR_NEXUS_GRAPH_EVENTS(NR_NEXUS_GRAPH_UNREGISTER)
#undef NR_NEXUS_GRAPH_UNREGISTER
  discovery::Reset();
}
#undef NR_NEXUS_GRAPH_EVENTS

inline void InstallGraphEvents() {
  reshade::register_event<reshade::addon_event::destroy_command_queue>(bridge::official_dx11::Detach);
  InstallGraphEvents(discovery::OnClearDepth);
}
inline void UninstallGraphEvents() {
  if (!bridge::HostTerminating()) bridge::official_dx11::Shutdown();
  reshade::unregister_event<reshade::addon_event::destroy_command_queue>(bridge::official_dx11::Detach);
  UninstallGraphEvents(discovery::OnClearDepth);
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline nlohmann::json GraphStatus() {
  const auto& graph = discovery::window;
  std::lock_guard lock(discovery::window.mutex);
  const auto commands = [](const discovery::CommandCounts& counts) {
    return nlohmann::json{{"draw", counts.draw}, {"draw_indexed", counts.indexed}, {"dispatch", counts.dispatch},
                          {"secondary", counts.secondary}, {"other", counts.other}};
  };
  nlohmann::json status{{"active", graph.tracker != nullptr}, {"windows", graph.windows}, {"probes", graph.probes},
                        {"matches", graph.matches}, {"retry_in", graph.pause}, {"misses", graph.misses},
                        {"finishes", graph.finishes}, {"confirmed", graph.confirmed},
                        {"stable", graph.stable}, {"view_hits", graph.reader.hits},
                        {"commands", commands(graph.commands)},
                        {"target_queries", graph.target_queries}, {"viewport_queries", graph.viewport_queries}};
  const auto& probe = graph.last_probe;
  if (probe.probes) {
    status["last_probe"] = {
        {"epoch", probe.frame.epoch}, {"sequence", probe.frame.sequence}, {"probes", probe.probes},
        {"stage", probe.compute ? "cs" : "ps"}, {"shader", probe.shader}, {"pass", probe.pass},
        {"taa_srvs", probe.taa_srvs}, {"globals_registers", probe.globals_registers}, {"view_registers", probe.view_registers},
        {"after_probe", {{"auxiliary", probe.auxiliary}, {"gaps", probe.gaps}, {"first_pass", probe.gap_pass},
                         {"first_shader", probe.gap_shader}, {"first_reason", probe.gap_reason}}},
        {"commands", commands(probe.commands)}, {"first_command", probe.first_command}, {"before_probe", probe.before_probe},
        {"previous", {{"history", probe.history}, {"depth", probe.depth}, {"motion", probe.motion}, {"layout", probe.layout}}},
        {"accepted", probe.accepted}, {"confirmed", probe.confirmed}, {"steps", probe.steps}, {"candidates", probe.candidates},
        {"visited", probe.visited}, {"temporal", probe.temporal}, {"others", probe.others}, {"partial", probe.partial},
        {"leading_depths", probe.leading_depths}, {"motion_tied", probe.motion_tied}, {"pipeline", probe.pipeline},
        {"incomplete", probe.incomplete}, {"reason", probe.reason}};
    status["last_probe"]["temporal_candidates"] = probe.TemporalCandidates();
    if (probe.displayed_slot < discovery::graph::kWrites) status["last_probe"]["displayed_slot"] = probe.displayed_slot;
  }
  if (graph.tracker) {
    const auto& scene = graph.tracker->scene;
    status.update({{"steps", scene.lastSteps}, {"candidates", graph.tracker->candidates},
                   {"visited", scene.last.visited}, {"incomplete", scene.last.incomplete},
                   {"reason", scene.lastWhy}, {"temporal", scene.last.temporal}, {"layout", scene.Layout()},
                   {"motion", scene.Motion()}, {"depth", scene.Depth()}});
  }
  return status;
}
#endif

}  // namespace renodx::addons::dlss5::scene_feed::dx11
