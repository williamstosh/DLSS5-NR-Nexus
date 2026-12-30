/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <ranges>

#include "../submission_tracker.hpp"
#include "../temporal/scene_layer_policy_dx12.hpp"
#include "depth_send_dx12.hpp"
#include "scene_fsr2_source_dx12.hpp"

namespace renodx::addons::dlss5::bridge::layers12 {

namespace api = reshade::api;
namespace layers = ::scene_feed::layers;
namespace bind = ::scene_feed::d3d12_bindings;
using namespace renodx::addons::dlss5::internal::scene_layers;
using Microsoft::WRL::ComPtr;
using List = ID3D12GraphicsCommandList;

struct Copy {
  ComPtr<ID3D12Resource> image;
  ComPtr<ID3D12DescriptorHeap> heap;
  std::shared_ptr<submission::RecordingStatus> recording;

  // The writer also holds the shared snapshot through the source slot's
  // existing completion fence. An application list may still be replayed.
  bool Reusable() const { return submission::ResourceReleasable(image.Get()); }
};
using Snapshot = std::shared_ptr<Copy>;

#include "../temporal/scene_layer_observer_dx12.hpp"

inline WatchedOutputs stream;
inline constexpr size_t CAPACITY = 32;
inline SnapshotRetirement<Snapshot, CAPACITY> retirement;
inline std::atomic_uint64_t generation{1};
inline std::atomic_bool observing = false;
inline thread_local bool injecting = false;

struct InjectedCommandScope {
  InjectedCommandScope() { injecting = true; }
  ~InjectedCommandScope() { injecting = false; }
};

inline bool Active() {
  return observing.load(std::memory_order_acquire) && !injecting;
}

template <typename Callback>
inline void GuardHook(Callback&& callback) noexcept {
  try {
    callback();
  } catch (...) {
    // A partial observation can only invalidate this layer interval.
    observing.store(false, std::memory_order_release);
  }
}

struct __declspec(uuid("9fb2a11a-c2ae-44d9-ad88-2b3cc2af79aa")) Recording : RecordingFields {
  api::pipeline_layout layout{};
  std::array<api::descriptor_table, 64> tables{};
};

inline Recording* Find(api::command_list* list, bool create = false) {
  if (!Active() || !list || !embedded12::Dx12(list->get_device())) return nullptr;
  auto* record = list->get_private_data<Recording>();
  if (!record && create) record = list->create_private_data<Recording>();
  const auto current = generation.load(std::memory_order_acquire);
  if (record && record->generation != current) {
    *record = {};
    record->generation = current;
    const std::lock_guard lock(embedded12::mutex);
    embedded12::State(list).layer_list = list;
  }
  return record;
}

inline api::command_list* Host(List* list) {
  const std::lock_guard lock(embedded12::mutex);
  const auto found = embedded12::lists.find(list);
  return found == embedded12::lists.end() ? nullptr : found->second.layer_list;
}

inline Snapshot AcquireFromPool(std::vector<Snapshot>& pool, ID3D12Device* device, D3D12_RESOURCE_DESC shape,
                                bool, bool target = false) {
  return AcquireSnapshot<CAPACITY>(pool, device, shape,
                                   target ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE);
}

inline bool RecordCopy(Copy& copy, ID3D12Resource* buffer, D3D12_RESOURCE_STATES state, List* commands,
                       std::shared_ptr<submission::RecordingStatus> recording) {
  if (!recording) return false;
  copy.recording = std::move(recording);
  submission::TrackUse(commands, copy.image.Get(), submission::UseKind::kIndependentGuide);
  const InjectedCommandScope injected;
  DepthSend12::Copy(commands, buffer, state, copy.image.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0, nullptr);
  return true;
}

using scene_feed::shader_dx12::Shader;

using embedded12::PIXEL_SHADER;

// Only PSO creation supplies the bytecode. Store compact declarations on
// eligible compositors so late Carrier demand does not depend on recompilation.
inline void PipelineCreated(api::device* device, api::pipeline_layout, uint32_t count,
                            const api::pipeline_subobject* parts, api::pipeline pipeline) {
  if (!embedded12::Dx12(device) || !pipeline.handle || !parts) return;
  using Kind = api::pipeline_subobject_type;
  const api::blend_desc* blend = nullptr;
  const api::shader_desc* ps = nullptr;
  bool tests = false, triangle = false, eligible = true, vertex = false;
  for (const auto& part : std::span(parts, count)) {
    if (!part.data || !part.count) continue;
    switch (part.type) {
      case Kind::vertex_shader: vertex = true; break;
      case Kind::pixel_shader: ps = static_cast<const api::shader_desc*>(part.data); break;
      case Kind::blend_state: blend = static_cast<const api::blend_desc*>(part.data); break;
      case Kind::depth_stencil_state: {
        const auto& state = *static_cast<const api::depth_stencil_desc*>(part.data);
        tests = state.depth_enable || state.stencil_enable;
        break;
      }
      case Kind::primitive_topology: {
        const auto topology = *static_cast<const api::primitive_topology*>(part.data);
        triangle = topology == api::primitive_topology::triangle_list || topology == api::primitive_topology::triangle_strip;
        break;
      }
      case Kind::render_target_formats: eligible &= part.count == 1; break;
      case Kind::sample_count: eligible &= *static_cast<const uint32_t*>(part.data) == 1; break;
      case Kind::sample_mask: eligible &= (*static_cast<const uint32_t*>(part.data) & 1) != 0; break;
      case Kind::geometry_shader:
      case Kind::domain_shader:
      case Kind::hull_shader:
      case Kind::mesh_shader:
      case Kind::amplification_shader:
        if (static_cast<const api::shader_desc*>(part.data)->code_size) eligible = false;
        break;
      default: break;
    }
  }
  if (!ps && !vertex) return;
  auto* pso = reinterpret_cast<ID3D12PipelineState*>(static_cast<uintptr_t>(pipeline.handle));
  const auto tag = eligible && blend && triangle ? Classify(*blend, tests) : Pipeline{};
  if (tag.flat != layers::Draw::Unknown) pso->SetPrivateData(PIPELINE_TAG, sizeof(tag), &tag);
  // The compositor has stricter blend and target requirements than a
  // graphics shader supplying a scene SRV or a camera on a depth draw.
  const bool compositor = tag.flat == layers::Draw::Opaque && ps && ps->code && ps->code_size;
  if (!compositor && !scene_feed::Enabled()) return;
  const auto pixel = scene_feed::shader_dx12::Read(ps ? *ps : api::shader_desc{}, {parts, count});
  if ((!compositor || !pixel.reflected) && !scene_feed::database::program::MayMatch(pixel.program)
      && !scene_feed::database::program::MayMatch(pixel.vertex_program)) return;
  const auto size = offsetof(Shader, ranges) + pixel.count * sizeof(bind::ShaderRegisters);
  pso->SetPrivateData(PIXEL_SHADER, static_cast<UINT>(size), &pixel);
}

inline void Tables(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                   uint32_t first, uint32_t count, const api::descriptor_table* tables) {
  if (!Active() || (stages & api::shader_stage::pixel) == api::shader_stage{}) return;
  GuardHook([&] {
    auto* record = Find(list, true);
    if (!record) return;
    if (record->layout.handle != layout.handle || !count) {
      record->layout = layout;
      record->tables = {};
    }
    for (uint32_t i = 0; tables && i < count && first + i < record->tables.size(); ++i) {
      record->tables[first + i] = tables[i];
    }
  });
}

struct BoundPixels {
  static constexpr auto ROUTE = scene_feed::database::Route::BRIDGE;
  uint64_t signature = 0;
  Pictures pictures;
  ProgramLayers layers_by_slot;
  bool replay = false;
  List* native_list = nullptr;

  bool Read(api::command_list* list, const Recording& recording) {
    if (!recording.layout.handle || !recording.pipeline.handle) return false;
    auto* pso = reinterpret_cast<ID3D12PipelineState*>(static_cast<uintptr_t>(recording.pipeline.handle));
    Shader shader;
    UINT bytes = sizeof(shader);
    if (FAILED(pso->GetPrivateData(PIXEL_SHADER, &bytes, &shader))) return false;
    signature = shader.fingerprint;
    const auto program = scene_feed::database::program::Read(shader.program);
    std::span<const bind::ShaderRegisters> reads = std::span(shader.ranges).first(shader.count);
    bind::ShaderRegisters display;
    if (!shader.reflected) {
      // A known display input can be copied without executing the shader.
      // Missing write declarations still preclude any redraw.
      if (!recording.target->display || !program) return false;
      const auto& before = program->Get(scene_feed::database::Field::HUDLESS);
      if (!before.Direct() || before.method != "shader.srv" || before.value != "srv.display"
          || before.slot == UINT32_MAX) return false;
      display = {.kind = bind::Register::eRead, .lower = before.slot, .upper = before.slot};
      reads = {&display, 1};
    }
    const std::lock_guard lock(embedded12::mutex);
    auto host = embedded12::devices.find(list->get_device());
    if (host == embedded12::devices.end()) return false;
    auto& device = host->second;
    const auto layout = device.layouts.find(recording.layout.handle);
    if (layout == device.layouts.end()) return false;
    native_list = embedded12::Native(list);
    replay = shader.reflected && !shader.graphics_writes;
    const auto& target = *recording.target;
    pictures.width = static_cast<uint32_t>(target.shape.Width);
    pictures.height = target.shape.Height;
    for (size_t i = 0; i < layout->second.size() && i < recording.tables.size(); ++i) {
      const auto table = recording.tables[i];
      if (!table.handle) continue;
      const auto [heap, base] = embedded12::HeapOffset(list->get_device(), table, 0, 0);
      if (!heap) continue;
      for (const auto& range : layout->second[i]) {
        if (range.type != api::descriptor_type::texture_shader_resource_view
            || (range.visibility & api::shader_stage::pixel) == api::shader_stage{}) continue;
        for (const auto& read : reads) {
          if (read.kind != bind::Register::eRead || read.space != range.dx_register_space) continue;
          const uint64_t first = (std::max)(range.dx_register_index, read.lower);
          const uint64_t end = (std::min)({uint64_t{range.dx_register_index} + range.count,
              uint64_t{read.upper} + 1, uint64_t{read.lower} + pictures.images.size()});
          for (auto reg = first; reg < end; ++reg) {
            const auto offset = base + range.binding + static_cast<uint32_t>(reg - range.dx_register_index);
            const auto slot = device.descriptors.find({heap, offset});
            if (slot == device.descriptors.end()) continue;
            const auto& view = slot->second.view;
            const auto image = reinterpret_cast<uintptr_t>(view.resource);
            if (view.level || view.layer || !image || image == target.buffer) continue;
            const auto resource = device.allocations.find(view.resource);
            if (resource == device.allocations.end() || resource->second.generation != view.allocation) continue;
            if (!resource->second.description) resource->second.description = view.resource->GetDesc();
            const auto& desc = *resource->second.description;
            if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
                || desc.SampleDesc.Count != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) continue;
            const layers::Read input{image, static_cast<uint32_t>(desc.Width), desc.Height,
                                     view.format == api::format::unknown ? desc.Format : static_cast<DXGI_FORMAT>(view.format)};
            if (target.display && program && !read.space) {
              using scene_feed::database::Field;
              for (const auto role : {Field::HUDLESS, Field::UI}) {
                if (program->Get(role).Srv(static_cast<uint32_t>(reg), input.format)) {
                  layers_by_slot.Bind(*program, role, input);
                }
              }
            }
            if (shader.reflected) pictures.Add(input);
          }
        }
      }
    }
    return true;
  }

  D3D12_RESOURCE_STATES State(ID3D12Resource* image) const {
    const std::lock_guard lock(embedded12::mutex);
    const auto found = embedded12::lists.find(native_list);
    if (found != embedded12::lists.end()) {
      for (auto& op : std::views::reverse(found->second.operations)) {
        if (op.resource != image) continue;
        if (op.kind == embedded12::Operation::TRANSITION) return op.state;
        if (op.kind == embedded12::Operation::UNKNOWN_STATE || op.kind == embedded12::Operation::ALIAS) break;
      }
    }
    return static_cast<D3D12_RESOURCE_STATES>(UINT_MAX);
  }
};

#include "../temporal/scene_layer_tracking_dx12.hpp"

// A submitted application list can be Reset while the GPU is still using
// the snapshot. Retire only completed, non-replayable recording generations.
struct Completion {
  ComPtr<ID3D12Fence> fence;
  uint64_t next = 0;
};
inline std::unordered_map<ID3D12CommandQueue*, Completion> completions;

inline void Collect(bool closing = false) {
  submission::PruneCompletedGenerations();
  retirement.Collect(pool_mutex, snapshots, redrawn, closing);
}

inline void Stop() {
  observing.store(false, std::memory_order_release);
  if (stream.sources) {
    generation.fetch_add(1, std::memory_order_release);
    stream.Detach();
    stream = {};
    completions.clear();
    Collect(true);
  } else if (retirement.pending.load(std::memory_order_acquire)) {
    Collect();
  }
}

template <typename Forward>
inline void Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                    bool selected, Forward forward) noexcept {
  std::vector<submission::PendingSubmission> pending;
  GuardHook([&] {
    if (submission::HasEverTrackedUses()) pending = submission::BeginSubmission(count, lists);
  });
  forward(queue, count, lists);
  if (!pending.empty()) {
    ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
    GuardHook([&] {
      auto& completion = completions[queue];
      if (!completion.fence) {
        ComPtr<ID3D12Device> device;
        if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&completion.fence)))) return;
      }
      fence = completion.fence;
      if (SUCCEEDED(queue->Signal(fence.Get(), ++completion.next))) value = completion.next;
    });
    submission::CompleteSubmission(pending, fence.Get(), value);
  }
  if (!Active() || !lists) return;
  for (UINT i = 0; i < count; ++i) {
    if (auto* record = Find(Host(static_cast<List*>(lists[i]))); record && !record->writes.empty()) {
      Merge(*record, reinterpret_cast<uintptr_t>(queue), selected);
    }
  }
}

}  // namespace renodx::addons::dlss5::bridge::layers12
