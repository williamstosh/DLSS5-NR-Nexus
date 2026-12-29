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

struct Sources;

struct Output {
  uint64_t buffer;
  D3D12_RESOURCE_DESC shape;
  std::weak_ptr<Sources> sources;
  bool display = false;
  std::atomic_bool attached = true;
  std::atomic_bool joined = false;
  std::atomic_bool redraw = false;
  std::weak_ptr<Output> raw;
  ::scene_feed::order::Placement placement;
  uint32_t score = 0;
  InterfaceDraws interface_draws;
  uint64_t queue = 0;
  Boundary<Snapshot> current;
};

// Shared by rotating swap buffers. Only learn textures actually shown by
// this stream. The observer owns no references to application resources.
struct Sources {
  std::array<std::shared_ptr<Output>, 4> pictures;
  size_t next = 0;
};

struct Write : Drawing<Snapshot> {
  std::shared_ptr<Output> source;
  Drawing<Snapshot> prefix;
  InterfaceDraws interface_draws;
  bool sampled = false;
  bool discarded = false;

  void Lose() {
    Drawing<Snapshot>::Lose();
    source.reset();
    prefix = {};
    sampled = false;
  }

  void Replace(bool uncertain_layer = false) {
    Drawing<Snapshot>::Replace(uncertain_layer);
    source.reset();
    prefix = {};
    sampled = false;
  }
};

inline std::mutex output_mutex;
inline std::unordered_map<uint64_t, std::weak_ptr<Output>> outputs;
inline std::atomic_bool watching = false;
inline std::mutex pool_mutex;
inline std::vector<Snapshot> snapshots, redrawn;
inline SnapshotRetirement<Snapshot, StreamlineViewportState::kFrames> retirement;

inline void CollectRetired() {
  retirement.Collect(pool_mutex, snapshots, redrawn);
}

inline bool Active() {
  return watching.load(std::memory_order_acquire) && scene_feed::Enabled() && !SuppressCommandStateObservation();
}

struct __declspec(uuid("13aeaa78-b378-4b66-98b1-ac3476c4021b")) Recording {
  uint64_t generation = 0;
  D3D12_VIEWPORT viewport{};
  api::pipeline pipeline{};
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
  bool depth = false;
  std::shared_ptr<Output> target;
  std::unordered_map<std::shared_ptr<Output>, Write> writes;
};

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
    *recording = {.generation = scene_feed::Generation()};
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

inline std::shared_ptr<Output> Lookup(uint64_t buffer) {
  std::lock_guard lock(output_mutex);
  const auto it = outputs.find(buffer);
  return it == outputs.end() ? nullptr : it->second.lock();
}

#include "scene_layer_tracking_dx12.hpp"

inline void Bind(api::command_list* list, uint32_t count, const api::resource_view* views, api::resource_view depth) {
  if (dx11::Observing(list) && !SuppressCommandStateObservation()) {
    GuardHook([&] { dx11::Bind(list, count, views); });
    return;
  }
  if (!Active()) return;
  GuardHook([&] {
    auto* recording = Find(list, true);
    if (!recording) return;
    recording->target.reset();
    recording->depth = depth.handle != 0;
    for (uint32_t i = 0; views && i < count; ++i) {
      if (!views[i].handle) continue;
      auto output = Lookup(list->get_device()->get_resource_from_view(views[i]).handle);
      if (!output) continue;
      if (count == 1) {
        recording->target = std::move(output);
        recording->view = static_cast<DXGI_FORMAT>(list->get_device()->get_resource_view_desc(views[i]).format);
      } else {
        recording->writes[output].Lose();
      }
    }
  });
}

inline void BeginPass(api::command_list* list, uint32_t count, const api::render_pass_render_target_desc* colors,
                      const api::render_pass_depth_stencil_desc*) {
  if (!Active()) return;
  GuardHook([&] {
    auto* recording = Find(list, true);
    if (!recording) return;
    // CopyResource and the required RT transition cannot run in a render pass.
    recording->target.reset();
    for (uint32_t i = 0; colors && i < count; ++i) {
      if (const auto output = Lookup(list->get_device()->get_resource_from_view(colors[i].view).handle)) {
        recording->writes[output].Lose();
      }
    }
  });
}

inline void Viewport(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* views) {
  if (!Active() || first) return;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      recording->viewport = count == 1 && views ? D3D12_VIEWPORT{views->x, views->y, views->width, views->height,
          views->min_depth, views->max_depth} : D3D12_VIEWPORT{};
    }
  });
}

inline void BindPipeline(api::command_list* list, api::pipeline_stage stages, api::pipeline pipeline) {
  if (!Active() || (stages & api::pipeline_stage::output_merger) == api::pipeline_stage{}) return;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      recording->pipeline = pipeline;
    }
  });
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
    dx11::Clear(list, view);
    return false;
  }
  if (!Active()) return false;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      if (auto output = Lookup(list->get_device()->get_resource_from_view(view).handle)) {
        auto& write = recording->writes[output];
        write.Lose();
        if (color && !count && output->joined.load(std::memory_order_relaxed)) {
          auto& data = write.interface_draws;
          data.draws.cleared = true;
          data.view = static_cast<DXGI_FORMAT>(list->get_device()->get_resource_view_desc(view).format);
          std::copy_n(color, data.clear.size(), data.clear.begin());
        }
      }
    }
  });
  return false;
}

inline bool CopyRegion(api::command_list* list, api::resource source, uint32_t source_subresource,
                       const api::subresource_box* source_rect, api::resource destination,
                       uint32_t destination_subresource, const api::subresource_box* rect, api::filter_mode) {
  if (dx11::Observing(list) && !SuppressCommandStateObservation()) {
    dx11::Copy(list, source, source_subresource, source_rect, destination, destination_subresource, rect);
    return false;
  }
  if (!Active()) return false;
  GuardHook([&] {
    if (auto* recording = Find(list, true)) {
      if (auto output = Lookup(destination.handle)) {
        auto& write = recording->writes[output];
        const auto full = [&](const api::subresource_box* box) {
          return !box || (!box->left && !box->top && box->right == output->shape.Width
                          && box->bottom == output->shape.Height);
        };
        if (destination_subresource || !full(rect)) {
          write.Lose();
          return;
        }
        write.Replace();
        if (!output->display || source_subresource || !full(source_rect)) return;
        const auto input = Learn(*output, source.handle, false);
        if (input && SameImage(input->shape, output->shape)) {
          LastCopy(*recording, write, input);
        }
      }
    }
  });
  return false;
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

struct Stream {
  uint64_t generation = scene_feed::Generation();
  std::vector<std::shared_ptr<Output>> buffers;
  std::shared_ptr<Sources> sources;
  std::weak_ptr<Output> raw;
  Origin origin = Origin::NONE;
  dx11::Watch application11;
  native_fg_input::Receipt images;
  bool nothing_over = false;
  std::shared_ptr<layers::Detector> detector;
  Submission work;

  ~Stream() {
    {
      std::lock_guard lock(output_mutex);
      for (const auto& buffer : buffers) {
        Forget(buffer);
      }
      if (sources) {
        for (const auto& image : sources->pictures) {
          Forget(image);
        }
      }
      watching.store(!outputs.empty(), std::memory_order_release);
    }
    images = {};
    if (sources) {
      retirement.Collect(pool_mutex, snapshots, redrawn, true);
    }
  }

  void Watch(api::swapchain* chain) {
    for (uint32_t i = 0; i < chain->get_back_buffer_count(); ++i) {
      const auto buffer = chain->get_back_buffer(i).handle;
      if (!buffer || std::ranges::any_of(buffers, [=](const auto& entry) { return entry->buffer == buffer; })) continue;
      const auto desc = reinterpret_cast<ID3D12Resource*>(buffer)->GetDesc();
      if (desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1 || desc.MipLevels != 1
          || layers::Storage(desc.Format) == DXGI_FORMAT_UNKNOWN) continue;
      auto output = std::make_shared<Output>();
      if (!sources) {
        sources = std::make_shared<Sources>();
      }
      output->sources = sources;
      output->display = true;
      output->buffer = buffer;
      output->shape = desc;
      buffers.emplace_back(output);
      std::lock_guard lock(output_mutex);
      outputs[buffer] = output;
      watching.store(true, std::memory_order_release);
    }
  }

  Snapshot Take(uint64_t buffer, bool& whole) {
    whole = false;
    raw.reset();
    origin = Origin::NONE;
    std::lock_guard lock(output_mutex);
    if (sources) {
      for (const auto& image : sources->pictures) {
        if (!image) continue;
        image->current = {};
        image->queue = 0;
        auto& votes = image->interface_draws.draws;
        image->score = layers::Apartness(image->score, votes);
        votes = {};
      }
    }
    for (auto& entry : buffers) {
      if (entry->buffer == buffer) {
        auto boundary = std::exchange(entry->current, {});
        raw = std::exchange(entry->raw, {});
        whole = boundary.NothingOver();
        if (boundary.frame.Kept()) {
          origin = boundary.origin;
          return std::move(boundary.before);
        }
      }
    }
    return {};
  }

  // live.cpp BeforeInterfaceLocked: when the displayed colour is already
  // the clean layer, consumers use their own same-frame colour reference.
  void Quiet(uint64_t epoch, uint64_t sequence) {
    images = {.epoch = epoch, .sequence = sequence};
    nothing_over = true;
    if (detector && work.fence) detector->Quiet(sequence, work.fence->GetCompletedValue());
  }

  // Probe only the application's real source, before NR/ReShade writes.
  // The private direct list owns all bindings and shares the normal guide
  // ring's allocator, outstanding Signal recovery and device retirement.
  bool Record(ID3D12CommandQueue* queue, ID3D12Resource* color, Snapshot copy, uint64_t epoch, uint64_t sequence,
              ID3D12Resource* staged = nullptr) {
    nothing_over = false;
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
    if (!staged && (!copy || !copy->Order(queue))) return false;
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
    const bool standing = scene_feed::InterfaceStands();
    auto* clean = detector->Record(work.device.Get(), slot.commands.Get(), index, sequence, done,
                                   {.picture = color, .candidate = staged ? staged : copy->image.Get(),
                                    .state = staged ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                    .standing = standing});
    // live.cpp BeforeInterfaceLocked: a persistent display-wide difference
    // means the final shader changes the picture even at matching dimensions.
    if (!staged && !clean && detector->Spread()) {
      if (const auto source = raw.lock()) {
        source->redraw.store(true, std::memory_order_relaxed);
      }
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
          TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(color), "Color"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(staged), "Candidate"),
          TraceLoggingUInt32(color->GetDesc().Format, "ColorFormat"),
          TraceLoggingUInt32(staged->GetDesc().Format, "CandidateFormat"),
          TraceLoggingString(detector->Reason(), "Reason"), TraceLoggingBool(detector->Spread(), "Spread"),
          TraceLoggingBool(standing, "Standing"), TraceLoggingUInt64(reinterpret_cast<uintptr_t>(clean), "Clean"),
          TraceLoggingUInt64(copy ? reinterpret_cast<uintptr_t>(copy->image.Get()) : 0, "Handoff"));
    }
#endif
    slot.inputs[0] = copy ? copy->image.Get() : nullptr;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (clean && copy) native_fg_input::CopyGuideImage(slot.commands.Get(), copy->image.Get(), clean, read);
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
    detector->Submitted(index, slot.fence_value);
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
                        .width = static_cast<uint32_t>(desc.Width), .height = desc.Height, .snapshot = copy};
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
