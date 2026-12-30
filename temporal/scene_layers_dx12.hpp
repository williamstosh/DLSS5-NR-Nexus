/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside internal, after native_fg_input_dx12.hpp.
namespace scene_layers {
#include "scene_layers_dx11.hpp"

using Snapshot = std::shared_ptr<native_fg_input::Copy>;
using Submission = temporal_backend::client::GuideSubmission;

#if defined(NR_NEXUS_DEV_CONTROL)
#define NR_SCENE_LAYER_PROBE_DX12
#include "scene_layer_probe_dx12.hpp"
#endif
#include "scene_layer_observer_dx12.hpp"

inline SnapshotRetirement<Snapshot, StreamlineViewportState::kFrames> retirement;

inline void CollectRetired() {
  retirement.Collect(pool_mutex, snapshots, redrawn);
}

inline bool Active() {
  return watching.load(std::memory_order_acquire) && scene_feed::Enabled() && !SuppressCommandStateObservation();
}

struct __declspec(uuid("13aeaa78-b378-4b66-98b1-ac3476c4021b")) Recording : RecordingFields {};

inline void ObserveList(api::command_list* list) {
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  if (auto* scene = embedded_fsr2::Find(native)) {
    scene->layer_list = list;
    // A list created before the first guided presenter may not have had
    // a consumer at init_command_list. Reuse the existing observer.
    if (!scene->observing && native->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
      embedded_fsr2::Arm(native);
    }
  }
}

inline Recording* Find(api::command_list* list, bool create = false) {
  if (!Active() || list->get_device()->get_api() != api::device_api::d3d12) return nullptr;
  auto* recording = list->get_private_data<Recording>();
  if (!recording && create) {
    recording = list->create_private_data<Recording>();
    ObserveList(list);
  }
  if (recording && recording->generation != scene_feed::Generation()) {
    *recording = {};
    recording->generation = scene_feed::Generation();
  }
  return recording;
}

inline void Reset(api::command_list* list) {
  if (list->get_device()->get_api() != api::device_api::d3d12) return;
  if (auto* recording = list->get_private_data<Recording>()) {
    *recording = {};
  }
  if (Active()) {
    GuardHook([&] { ObserveList(list); });
  }
}

inline void Destroy(api::command_list* list) {
  if (list->get_device()->get_api() == api::device_api::d3d11 && list->get_private_data<dx11::Bound>()) {
    list->destroy_private_data<dx11::Bound>();
  }
  if (list->get_device()->get_api() == api::device_api::d3d12 && list->get_private_data<Recording>()) {
    list->destroy_private_data<Recording>();
  }
}

// Resolve only the pixel reads of this actual final draw. Reuse the host
// observer's allocation generations, descriptor copies and root tables.
struct BoundPixels {
  static constexpr auto ROUTE = scene_feed::database::Route::PROCESS;
  embedded_fsr2::Recording* state = nullptr;
  uint64_t signature = 0;
  Pictures pictures;
  ProgramLayers layers_by_slot;
  bool replay = false;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
  LayerPassProbe* probe = nullptr;
#endif

  bool Read(api::command_list* list, const Recording& recording) {
    state = embedded_fsr2::Current(list);
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    if (probe) probe->read = !state ? "recording" : state->predicated ? "predicated"
        : !state->graphics.signature ? "signature" : "device";
#endif
    if (!state || state->predicated || !state->graphics.signature) return false;
    const auto owner = embedded_fsr2::Owner(list->get_device());
    if (!owner) return false;
    embedded_fsr2::Gather pass;
    embedded_fsr2::Shader shader{};
    bool known = false;
    auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    if (probe) probe->read = "shadow";
#endif
    embedded_fsr2::WithShadow(commands, [&](const ComputeStateFields& shadow) {
#if defined(NR_SCENE_LAYER_PROBE_DX12)
      if (probe) probe->read = "pipeline";
#endif
      if (reinterpret_cast<uint64_t>(shadow.pipeline_state) == recording.pipeline.handle) {
        known = embedded_fsr2::GatherBindings(shadow, *owner, pass, shader, &state->graphics, false);
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        if (probe) {
          probe->read = known ? "gathered" : !shadow.pipeline_state ? "pipeline" : !pass.heap_size ? "heap" : "layout";
          probe->reflected = shader.reflected;
          probe->declares_reads = shader.reflected && std::ranges::any_of(
              std::span(shader.ranges).first(shader.count), [](const auto& range) {
                return range.kind == ::scene_feed::d3d12_bindings::Register::eRead;
              });
          probe->reads = static_cast<uint32_t>(pass.read_count);
        }
#endif
      }
    });
    if (!known) return false;
    signature = shader.fingerprint;
    static_assert(embedded_fsr2::Gather::READ_LIMIT == std::tuple_size_v<decltype(pictures.images)>);
    const auto& target = *recording.target;
    pictures.width = static_cast<uint32_t>(target.shape.Width);
    pictures.height = target.shape.Height;
    for (const auto& image : std::span(pass.reads).first(pass.read_count)) {
      if (!image.whole || image.depth_target || reinterpret_cast<uintptr_t>(image.resource) == target.buffer) continue;
      const layers::Read read{reinterpret_cast<uintptr_t>(image.resource), image.width, image.height, image.format};
      if (target.display && pass.targets.program) {
        const auto index = static_cast<uint32_t>(&image - pass.reads.data());
        if (index == pass.targets.hudless) {
          layers_by_slot.Bind(*pass.targets.program, scene_feed::database::Field::HUDLESS, read);
        }
        if (index == pass.targets.ui) {
          layers_by_slot.Bind(*pass.targets.program, scene_feed::database::Field::UI, read);
        }
      }
      pictures.Add(read);
#if defined(NR_SCENE_LAYER_PROBE_DX12)
      if (probe && probe->count != pictures.count) {
        if (probe->count < probe->images.size()) {
          // Keep the sampled view before Pictures normalizes storage formats.
          probe->images[probe->count] = {reinterpret_cast<uintptr_t>(image.resource), image.width, image.height, image.format};
        }
        probe->count = pictures.count;
      }
#endif
    }
    // Replaying a draw with additional shader writes could change the game.
    replay = shader.reflected && !shader.graphics_writes && !pass.unknown_writes && !pass.write_count;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    if (probe) probe->replay = replay;
#endif
    return true;
  }

  D3D12_RESOURCE_STATES State(ID3D12Resource* image) const {
    embedded_fsr2::chain::Binding input{image};
    state->Resolve(&input);
    return input.state;
  }
};

using native_fg_input::AcquireFromPool;
using native_fg_input::RecordCopy;

#include "scene_layer_tracking_dx12.hpp"
#undef NR_SCENE_LAYER_PROBE_DX12

inline void Bind(api::command_list* list, uint32_t count, const api::resource_view* views, api::resource_view depth) {
  if (dx11::Observing(list) && !SuppressCommandStateObservation()) {
    GuardHook([&] { dx11::Bind(list, count, views); });
    return;
  }
  Bind12(list, count, views, depth);
}

inline void Draw11(api::command_list* list, const scene_feed::dx11::Draw& draw, uint32_t instances) {
  dx11::Draw(list, [&](ID3D11DeviceContext* context, dx11::Output* output, uint64_t target) {
    renodx::utils::directx::NativeFromReShadeProxy(&context);
    const InjectedCommandScope injected;
    dx11::ObserveDraw(context, output, target, draw, instances);
  });
}

inline bool Draw(api::command_list* list, uint32_t vertices, uint32_t instances, uint32_t first, uint32_t start) {
  if (dx11::Observing(list) && !SuppressCommandStateObservation()) {
    Draw11(list, {.count = vertices, .first = first, .instance = start}, instances);
    return false;
  }
  Draw12(list, vertices, instances, [&](ID3D12GraphicsCommandList* commands) {
    commands->DrawInstanced(vertices, instances, first, start);
  });
  return false;
}

inline bool DrawIndexed(api::command_list* list, uint32_t indices, uint32_t instances, uint32_t first, int32_t base, uint32_t start) {
  if (dx11::Observing(list) && !SuppressCommandStateObservation()) {
    Draw11(list, {.count = indices, .first = first, .instance = start, .base_vertex = base, .indexed = true}, instances);
    return false;
  }
  Draw12(list, indices, instances, [&](ID3D12GraphicsCommandList* commands) {
    commands->DrawIndexedInstanced(indices, instances, first, base, start);
  });
  return false;
}

inline bool Clear(api::command_list* list, api::resource_view view, const float* color, uint32_t count, const api::rect*) {
  if (dx11::Observing(list) && !SuppressCommandStateObservation()) {
    dx11::Clear(list, view, color, count);
    return false;
  }
  return Clear12(list, view, color, count, nullptr);
}

inline bool CopyRegion(api::command_list* list, api::resource source, uint32_t source_subresource,
                       const api::subresource_box* source_rect, api::resource destination,
                       uint32_t destination_subresource, const api::subresource_box* rect, api::filter_mode) {
  if (dx11::Observing(list) && !SuppressCommandStateObservation()) {
    dx11::Copy(list, source, source_subresource, source_rect, destination, destination_subresource, rect);
    return false;
  }
  return CopyRegion12(list, source, source_subresource, source_rect, destination, destination_subresource, rect, {});
}

inline bool Copy(api::command_list* list, api::resource source, api::resource dest) {
  return CopyRegion(list, source, 0, nullptr, dest, 0, nullptr, {});
}

inline void Execute(api::command_queue* queue, api::command_list* list) {
  auto* recording = Find(list);
  if (!recording || recording->writes.empty()) return;
  Merge(*recording, queue->get_native());
}

inline void Events(bool install) {
#define NR_SCENE_LAYER_EVENT(event, method) \
  if (install) reshade::register_event<reshade::addon_event::event>(&method); \
  else reshade::unregister_event<reshade::addon_event::event>(&method)
  NR_SCENE_LAYER_EVENT(reset_command_list, Reset);
  NR_SCENE_LAYER_EVENT(destroy_command_list, Destroy);
  NR_SCENE_LAYER_EVENT(destroy_resource, DestroyResource);
  NR_SCENE_LAYER_EVENT(bind_render_targets_and_depth_stencil, Bind);
  NR_SCENE_LAYER_EVENT(begin_render_pass, BeginPass);
  NR_SCENE_LAYER_EVENT(bind_pipeline, BindPipeline);
  NR_SCENE_LAYER_EVENT(bind_viewports, Viewport);
  NR_SCENE_LAYER_EVENT(draw, Draw);
  NR_SCENE_LAYER_EVENT(draw_indexed, DrawIndexed);
  NR_SCENE_LAYER_EVENT(clear_render_target_view, Clear);
  NR_SCENE_LAYER_EVENT(copy_resource, Copy);
  NR_SCENE_LAYER_EVENT(copy_texture_region, CopyRegion);
  NR_SCENE_LAYER_EVENT(execute_command_list, Execute);
#undef NR_SCENE_LAYER_EVENT
}

struct Stream : WatchedOutputs {
  uint64_t generation = scene_feed::Generation();
  dx11::Watch application11;
  native_fg_input::Receipt images;
  bool nothing_over = false;
  std::shared_ptr<layers::Detector> detector;
  Submission work;
  scene_feed::layer_rule::Verification verification;
  bool reused = false;

  ~Stream() {
    Detach();
    images = {};
    if (sources) {
      retirement.Collect(pool_mutex, snapshots, redrawn, true);
    }
  }

  // live.cpp BeforeInterfaceLocked: when the displayed colour is already
  // the clean layer, consumers use their own same-frame colour reference.
  void Quiet(uint64_t epoch, uint64_t sequence) {
    images = {.epoch = epoch, .sequence = sequence};
    nothing_over = true;
    if (detector && work.fence) {
      detector->Quiet(sequence, work.fence->GetCompletedValue());
      verification.Retire(detector->Proven());
    }
  }

  // Probe only the application's real source, before NR/ReShade writes.
  // The private direct list owns all bindings and shares the normal guide
  // ring's allocator, outstanding Signal recovery and device retirement.
  bool Record(ID3D12CommandQueue* queue, ID3D12Resource* color, Snapshot copy, uint64_t epoch, uint64_t sequence,
              ID3D12Resource* staged = nullptr, scene_feed::layer_rule::Sample source = {},
              scene_feed::database::Route route = scene_feed::database::Route::PROCESS) {
    nothing_over = false;
    reused = false;
    if (!work.fence) {
      if (FAILED(queue->GetDevice(IID_PPV_ARGS(&work.device)))) return false;
      work.queue = queue;
      detector = std::make_shared<layers::Detector>();
      if (FAILED(work.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&work.fence)))) return false;
    }
    if (work.submitted != work.signaled) {
      if (!work.slots[work.tail_slot]->SignalTail(queue, work.fence.Get())) return false;
      work.signaled = work.submitted;
    }
    const auto done = work.fence->GetCompletedValue();
    if (done == UINT64_MAX) return false;
    detector->Retire(done, sequence);
    verification.Retire(detector->Proven());
    if (!staged && (!copy || !copy->Order(queue))) return false;
    if (!staged) {
      source = rule;
    }
    auto* candidate = (staged ? staged : copy->image.Get());
    if (source.layout) {
      const auto shown = color->GetDesc();
      const auto image = candidate->GetDesc();
      const auto format = layers::Storage(shown.Format);
      if (candidate == color || image.Width != shown.Width || image.Height != shown.Height
          || image.SampleDesc.Count != 1 || image.MipLevels != 1 || image.DepthOrArraySize != 1
          || shown.SampleDesc.Count != 1 || shown.MipLevels != 1 || shown.DepthOrArraySize != 1 || format == DXGI_FORMAT_UNKNOWN
          || !layers::Holds(image.Format, format) || (image.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
        source = {};
      } else {
        source.layout = scene_feed::database::Layout({source.layout, source.picture.index, source.panel.index,
                                                      static_cast<uint32_t>(image.Format), static_cast<uint32_t>(shown.Format)});
      }
    }
    const bool confirmed = verification.Select(source, route, sequence);
    const auto index = work.next_guide_slot;
    static_assert(temporal_backend::RING_SIZE <= layers::Detector::kSlots);
    auto& item = work.slots[index];
    if (!item) item = std::make_unique<Submission::Slot>();
    auto& slot = *item;
    if (slot.fence_value > done) return false;
    const InjectedCommandScope injected;
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!slot.allocator && FAILED(work.device->CreateCommandAllocator(type, IID_PPV_ARGS(&slot.allocator)))) return false;
    if (FAILED(slot.allocator->Reset())) return false;
    const auto opened = slot.commands ? slot.commands->Reset(slot.allocator.Get(), nullptr)
        : work.device->CreateCommandList(0, type, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.commands));
    if (FAILED(opened)) return false;
    slot.layer_detector = detector;
    slot.inputs[1] = staged;
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace timing = temporal_backend::xefg_stage_timing;
    // The detector's list has its own Submission ring. Read the exact
    // before/after images here, before the candidate becomes the handoff.
    auto& sample = slot.sparse_sample;
    sample.Collect(queue, work.fence.Get());
    bool sampled = false;
    if (timing::requested_candidate_pixel.load(std::memory_order_relaxed) != timing::NO_LAYER_REQUEST) {
      const auto desc = color->GetDesc();
      sampled = sample.RecordLayers(work.device.Get(), slot.commands.Get(),
          {.context = reinterpret_cast<uintptr_t>(detector.get()), .epoch = epoch, .sequence = sequence, .layer_candidate = true},
          0, 0, static_cast<uint32_t>(desc.Width), desc.Height,
          {{{color, D3D12_RESOURCE_STATE_PRESENT}, {staged ? staged : copy->image.Get(),
            staged ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}}});
    }
#endif
    const bool standing = scene_feed::InterfaceStands();
    // A stationary mask still needs the game's current pixels. In the
    // ordinary case the matched source already is the clean picture.
    reused = confirmed && !standing;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const auto state = staged ? D3D12_RESOURCE_STATE_COMMON : read;
    auto* clean = reused ? candidate : detector->Record(work.device.Get(), slot.commands.Get(), index, sequence, done,
        {.picture = color, .candidate = candidate, .state = state, .standing = standing, .confirmed = confirmed});
    // live.cpp BeforeInterfaceLocked: a persistent display-wide difference
    // means the final shader changes the picture even at matching dimensions.
    if (!staged && !clean && detector->Spread()) {
      RedrawLast();
    }
    // The detector rotates two scratch images. An asynchronous SDK read
    // can outlive either one. Reuse the DX12 candidate for the handoff.
    // A DX11 candidate belongs to the frontend; lease a separate image
    // only when a clean result actually exists, never during training.
    if (clean && staged) {
      GuardHook([&] {
        copy = native_fg_input::Acquire(native_fg_input::Role::HUDLESS, work.device.Get(), clean->GetDesc());
        if (copy) copy->recording.reset();
      });
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (staged && temporal_backend::xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(temporal_backend::xefg_stage_timing::Provider(), "SceneLayerStagedProbe", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(detector.get()), "Detector"),
          TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(color), "Color"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(staged), "Candidate"),
          TraceLoggingUInt32(color->GetDesc().Format, "ColorFormat"),
          TraceLoggingUInt32(staged->GetDesc().Format, "CandidateFormat"),
          TraceLoggingString(reused ? "confirmed" : detector->Reason(), "Reason"), TraceLoggingBool(!reused && detector->Spread(), "Spread"),
          TraceLoggingBool(standing, "Standing"), TraceLoggingUInt64(reinterpret_cast<uintptr_t>(clean), "Clean"),
          TraceLoggingUInt64(copy ? reinterpret_cast<uintptr_t>(copy->image.Get()) : 0, "Handoff"));
    }
#endif
    slot.inputs[0] = copy ? copy->image.Get() : nullptr;
    if (clean && copy && clean != copy->image.Get()) {
      native_fg_input::CopyGuideImage(slot.commands.Get(), copy->image.Get(), clean, reused ? state : read);
    }
    if (FAILED(slot.commands->Close())) {
      slot.commands.Reset();
      detector->Reset();
      return false;
    }
    ID3D12CommandList* list = slot.commands.Get();
    queue->ExecuteCommandLists(1, &list);
    work.tail_slot = index;
    work.next_guide_slot = (index + 1) % temporal_backend::RING_SIZE;
    slot.fence_value = ++work.submitted;
    if (!reused) {
      detector->Submitted(index, slot.fence_value);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (sampled) sample.Submitted(slot.fence_value);
#endif
    if (copy) copy->read = {.fence = work.fence, .value = slot.fence_value};
    if (!slot.SignalTail(queue, work.fence.Get())) return true;
    work.signaled = work.submitted;
    if (clean && copy) {
#if defined(NR_NEXUS_DEV_CONTROL)
      scene_feed::refinements.hudless_submissions.fetch_add(1, std::memory_order_relaxed);
      if (standing) scene_feed::refinements.standing_submissions.fetch_add(1, std::memory_order_relaxed);
#endif
      const auto desc = copy->image->GetDesc();
      images = {.epoch = epoch, .sequence = sequence};
      images.hudless = {.texture = copy->image, .state = read, .identity = reinterpret_cast<uintptr_t>(copy->image.Get()),
                        .width = static_cast<uint32_t>(desc.Width), .height = desc.Height, .snapshot = copy,
                        .separated_overlay = true};
    }
    return true;
  }
};

inline bool NothingOver(const std::unique_ptr<Stream>& stream, uint64_t epoch, uint64_t sequence) {
  return stream && stream->nothing_over && scene_feed::Enabled() && stream->generation == scene_feed::Generation()
      && stream->images.epoch == epoch && stream->images.sequence == sequence;
}

inline native_fg_input::Receipt* Current(const std::unique_ptr<Stream>& stream, uint64_t epoch, uint64_t sequence) {
  if (!stream || !scene_feed::Enabled() || stream->generation != scene_feed::Generation()) return nullptr;
  auto& images = stream->images;
  return images.epoch == epoch && images.sequence == sequence && images.hudless.texture ? &images : nullptr;
}

}  // namespace scene_layers
