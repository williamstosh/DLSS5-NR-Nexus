/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "../temporal/scene_fsr2_receipt_dx12.hpp"
#include "../temporal/scene_placement_dx12.hpp"
#include "../temporal/scene_shader_metadata_dx12.hpp"
#include "../temporal/scene_taa_dx12.hpp"
#include "../temporal/standalone_camera_source.hpp"

namespace renodx::addons::dlss5::bridge::embedded12 {

namespace api = reshade::api;
namespace fsr = scene_feed::fsr2_dx12;
namespace bind = ::scene_feed::d3d12_bindings;
using List = ID3D12GraphicsCommandList;
using Resource = ID3D12Resource;

using scene_feed::shader_dx12::Shader;
using scene_feed::shader_dx12::Targets;

// The layer observer already stores the original full-screen PS metadata.
inline const GUID PIXEL_SHADER = ModuleScopedGuid(
    {0xd390620f, 0x984d, 0x45ae, {0xa6, 0xc3, 0x6f, 0x0f, 0xde, 0x8b, 0x97, 0xa8}});

struct Pipeline {
  // ReShade's creation callback is the only source of the application's
  // compute bytecode. Store it without reflection; one actual active bind
  // resolves these immutable declarations and releases the raw copy.
  std::vector<std::byte> code;
  std::optional<Shader> shader;

  const Shader& Resolve() {
    if (!shader) {
      shader = scene_feed::shader_dx12::Read({.code = code.data(), .code_size = code.size()});
      std::vector<std::byte>().swap(code);
    }
    return *shader;
  }
};

struct RawView {
  Resource* resource = nullptr;
  uint64_t allocation = 0;
  api::format format = api::format::unknown;
  uint32_t level = 0, layer = 0;

  bool operator==(const RawView&) const = default;
};

struct Buffer {
  api::buffer_range range{};
  uint64_t allocation = 0;

  bool operator==(const Buffer& other) const noexcept {
    return range.buffer == other.range.buffer && range.offset == other.range.offset
        && range.size == other.range.size && allocation == other.allocation;
  }
};

struct Descriptor {
  RawView view;
  Buffer buffer;
  api::descriptor_type type = api::descriptor_type::sampler;

  bool operator==(const Descriptor&) const = default;
};

struct Argument {
  api::descriptor_table table{};
  Buffer buffer{};
  std::array<float, 64> constants{};
  uint64_t words = 0;
};

using Operation = fsr::Operation;
using Receipt = fsr::Receipt;

struct Stage {
  uint64_t layout = 0, pipeline = 0;
  std::array<Argument, 64> arguments{};
};

struct GraphicsStage : Stage {
  Shader shader;
  bool resolved = false;
};

struct Recording {
  api::device* device = nullptr;
  api::command_list* layer_list = nullptr;
  Stage compute;
  std::unique_ptr<GraphicsStage> pixel;
  fsr::BuiltUpscaler upscaler;
  std::vector<Operation> operations;
  std::vector<Resource*> render_targets;
  std::vector<api::resource_view> views;
  Resource* depth = nullptr;
};

struct ResourceFact {
  uint64_t generation = 0;
  std::optional<D3D12_RESOURCE_DESC> description;
};

struct Device {
  fsr::ConstantSites constants;
  std::unordered_map<Resource*, ResourceFact> allocations;
  std::unordered_map<uint64_t, RawView> views;
  std::map<std::pair<uint64_t, uint32_t>, Descriptor> descriptors;
  std::unordered_map<uint64_t, std::vector<std::vector<api::descriptor_range>>> layouts;
  std::unordered_map<uint64_t, Pipeline> shaders;
};

inline std::mutex mutex;
inline std::atomic_bool active{false};
inline std::atomic_bool armed{false};
inline std::atomic_bool graphics{false};
inline bool following = false;
inline std::unordered_map<api::device*, Device> devices;
inline std::unordered_map<List*, Recording> lists;
inline uint64_t allocation = 0;
inline Receipt receipt;
inline fsr::SubmittedClock clock;
inline uintptr_t queue_identity = 0;

inline List* Native(api::command_list* list) {
  return reinterpret_cast<List*>(static_cast<uintptr_t>(list->get_native()));
}

inline bool Dx12(api::device* device) {
  return device && device->get_api() == api::device_api::d3d12;
}

inline void Begin(uintptr_t queue) {
  const std::lock_guard lock(mutex);
  receipt = {};
  queue_identity = queue;
  following = false;
  const auto index = scene_feed::database::program::current.load(std::memory_order_acquire);
  const auto api_index = static_cast<size_t>(scene_feed::database::Api::DX12);
  graphics.store(scene_feed::Enabled() && index && (index->algorithms[api_index][0] || index->algorithms[api_index][1]
                                                    || index->algorithms[api_index][2]),
                 std::memory_order_release);
  armed.store(true, std::memory_order_release);
  active.store(true, std::memory_order_release);
}

inline void Reset() {
  armed.store(false, std::memory_order_release);
  active.store(false, std::memory_order_release);
  graphics.store(false, std::memory_order_release);
  const std::lock_guard lock(mutex);
  receipt = {};
  clock = {};
  queue_identity = 0;
  lists.clear();
}

inline void Shutdown() {
  Reset();
  const std::lock_guard lock(mutex);
  devices.clear();
}

inline void DestroyDevice(api::device* device) {
  const std::lock_guard lock(mutex);
  devices.erase(device);
  std::erase_if(lists, [device](const auto& entry) { return entry.second.device == device; });
}

inline void InitResource(api::device* device, const api::resource_desc&, const api::subresource_data*,
                         api::resource_usage, api::resource resource) {
  if (!Dx12(device) || !resource.handle) return;
  const std::lock_guard lock(mutex);
  devices[device].allocations[reinterpret_cast<Resource*>(resource.handle)] = {.generation = ++allocation};
}

inline void DestroyResource(api::device* device, api::resource resource) {
  if (!Dx12(device)) return;
  const std::lock_guard lock(mutex);
  if (auto it = devices.find(device); it != devices.end()) {
    it->second.allocations.erase(reinterpret_cast<Resource*>(resource.handle));
  }
}

// Native D3D12 only exposes a resource view's description at creation. The
// host supplies its raw fields with the creation event; do not query or
// classify each resource when a descriptor is written while inactive.
inline void InitView(api::device* device, api::resource resource, api::resource_usage usage,
                     const api::resource_view_desc& desc, api::resource_view view) {
  if (!Dx12(device) || !view.handle
      || (usage & (api::resource_usage::shader_resource | api::resource_usage::unordered_access)) == api::resource_usage{}) return;
  const std::lock_guard lock(mutex);
  auto& state = devices[device];
  auto* texture = reinterpret_cast<Resource*>(resource.handle);
  const auto found = state.allocations.find(texture);
  const bool image = desc.type != api::resource_view_type::buffer;
  if (image && found != state.allocations.end()) {
    state.views.insert_or_assign(view.handle, RawView{texture, found->second.generation, desc.format,
                                                      desc.texture.first_level, desc.texture.first_layer});
  } else {
    state.views.erase(view.handle);
  }
}

inline void DestroyView(api::device* device, api::resource_view view) {
  if (!Dx12(device)) return;
  const std::lock_guard lock(mutex);
  if (auto it = devices.find(device); it != devices.end()) it->second.views.erase(view.handle);
}

inline void InitLayout(api::device* device, uint32_t count, const api::pipeline_layout_param* params,
                       api::pipeline_layout layout) {
  if (!Dx12(device) || !params) return;
  std::vector<std::vector<api::descriptor_range>> ranges(count);
  for (uint32_t i = 0; i < count; ++i) {
    if (params[i].type == api::pipeline_layout_param_type::push_descriptors) {
      ranges[i].push_back(params[i].push_descriptors);
      continue;
    }
    if (params[i].type == api::pipeline_layout_param_type::push_constants) {
      const auto& root = params[i].push_constants;
      ranges[i].push_back({.dx_register_index = root.dx_register_index, .dx_register_space = root.dx_register_space,
                           .visibility = root.visibility, .type = api::descriptor_type::constant_buffer});
      continue;
    }
    if (params[i].type != api::pipeline_layout_param_type::descriptor_table) continue;
    const auto& table = params[i].descriptor_table;
    if (table.ranges) ranges[i].assign(table.ranges, table.ranges + table.count);
  }
  const std::lock_guard lock(mutex);
  devices[device].layouts.insert_or_assign(layout.handle, std::move(ranges));
}

inline void DestroyLayout(api::device* device, api::pipeline_layout layout) {
  if (!Dx12(device)) return;
  const std::lock_guard lock(mutex);
  if (auto it = devices.find(device); it != devices.end()) it->second.layouts.erase(layout.handle);
}

inline void InitPipeline(api::device* device, api::pipeline_layout, uint32_t count,
                         const api::pipeline_subobject* parts, api::pipeline pipeline) {
  if (!Dx12(device) || !parts) return;
  for (const auto& part : std::span(parts, count)) {
    if (part.type != api::pipeline_subobject_type::compute_shader || !part.count || !part.data) continue;
    const auto& code = *static_cast<const api::shader_desc*>(part.data);
    if (!code.code || !code.code_size) return;
    const auto* bytes = static_cast<const std::byte*>(code.code);
    Pipeline source{.code = {bytes, bytes + code.code_size}};
    const std::lock_guard lock(mutex);
    devices[device].shaders.insert_or_assign(pipeline.handle, std::move(source));
    return;
  }
}

inline void DestroyPipeline(api::device* device, api::pipeline pipeline) {
  if (!Dx12(device)) return;
  const std::lock_guard lock(mutex);
  if (auto it = devices.find(device); it != devices.end()) it->second.shaders.erase(pipeline.handle);
}

inline std::pair<uint64_t, uint32_t> HeapOffset(api::device* device, api::descriptor_table table,
                                                uint32_t binding, uint32_t array) {
  api::descriptor_heap heap{};
  uint32_t offset = 0;
  if (table.handle) device->get_descriptor_heap_offset(table, binding, array, &heap, &offset);
  return {heap.handle, offset};
}

// ReShade's D3D12 host does not retain CBV/SRV/UAV copy metadata in its
// view registry. Native D3D12 cannot enumerate a previously written table.
// Keep only raw slot facts, not recognized images, while Scene Feed is off.
inline bool Update(api::device* device, uint32_t count, const api::descriptor_table_update* updates) {
  if (!Dx12(device) || !updates || std::ranges::all_of(std::span(updates, count), [](const auto& update) {
        return update.type == api::descriptor_type::sampler;
      })) return false;
  const std::lock_guard lock(mutex);
  auto& state = devices[device];
  for (const auto& update : std::span(updates, count)) {
    if (!update.descriptors || update.type == api::descriptor_type::sampler) continue;
    const auto [heap, offset] = HeapOffset(device, update.table, update.binding, update.array_offset);
    if (!heap) continue;
    for (uint32_t i = 0; i < update.count; ++i) {
      Descriptor descriptor{.type = update.type};
      bool keep = false;
      if (update.type == api::descriptor_type::constant_buffer) {
        const auto& range = static_cast<const api::buffer_range*>(update.descriptors)[i];
        const auto found = state.allocations.find(reinterpret_cast<Resource*>(range.buffer.handle));
        if (found != state.allocations.end()) {
          descriptor.buffer = {range, found->second.generation};
          keep = true;
        }
      } else if (update.type == api::descriptor_type::texture_shader_resource_view
                 || update.type == api::descriptor_type::texture_unordered_access_view) {
        const auto view = static_cast<const api::resource_view*>(update.descriptors)[i];
        if (const auto found = state.views.find(view.handle); found != state.views.end()) {
          descriptor.view = found->second;
          keep = true;
        } else if (view.handle && active.load(std::memory_order_acquire)) {
          // ReShade internal views may be bound without an init view event.
          // Query only while the observer actually needs scene data.
          auto* resource = reinterpret_cast<Resource*>(device->get_resource_from_view(view).handle);
          if (const auto live = state.allocations.find(resource); live != state.allocations.end()) {
            const auto desc = device->get_resource_view_desc(view);
            descriptor.view = {resource, live->second.generation, desc.format, desc.texture.first_level, desc.texture.first_layer};
            keep = true;
          }
        }
      } else {
        // The matcher distinguishes an actual buffer UAV from an empty
        // image slot. Other view types need no persistent scene metadata.
        keep = update.type == api::descriptor_type::buffer_unordered_access_view;
      }
      const auto key = std::pair{heap, offset + i};
      const auto previous = state.descriptors.find(key);
      if (!keep) {
        if (previous != state.descriptors.end()) state.descriptors.erase(previous);
      } else if (previous == state.descriptors.end()) {
        state.descriptors.emplace(key, descriptor);
      } else if (previous->second != descriptor) {
        previous->second = descriptor;
      }
    }
  }
  return false;
}

inline bool CopyDescriptors(api::device* device, uint32_t count, const api::descriptor_table_copy* copies) {
  if (!Dx12(device) || !copies) return false;
  const std::lock_guard lock(mutex);
  auto state = devices.find(device);
  if (state == devices.end() || state->second.descriptors.empty()) return false;
  auto& descriptors = state->second.descriptors;
  for (const auto& copy : std::span(copies, count)) {
    const auto [src_heap, src] = HeapOffset(device, copy.source_table, copy.source_binding, copy.source_array_offset);
    const auto [dst_heap, dst] = HeapOffset(device, copy.dest_table, copy.dest_binding, copy.dest_array_offset);
    if (!dst_heap || (src_heap == dst_heap && src == dst)) continue;
    // Empty source and destination ranges are common for sampler or unrelated
    // descriptor heaps. Avoid walking every slot in those copies.
    const auto in_range = [&](uint64_t heap, uint32_t offset) {
      const auto at = descriptors.lower_bound({heap, offset});
      return at != descriptors.end() && at->first.first == heap
          && uint64_t{at->first.second} < uint64_t{offset} + copy.count;
    };
    if (!in_range(src_heap, src) && !in_range(dst_heap, dst)) continue;
    for (uint32_t i = 0; i < copy.count; ++i) {
      const auto found = descriptors.find({src_heap, src + i});
      const auto previous = descriptors.find({dst_heap, dst + i});
      if (found == descriptors.end()) {
        if (previous != descriptors.end()) descriptors.erase(previous);
      } else if (previous == descriptors.end()) {
        descriptors.emplace(std::pair{dst_heap, dst + i}, found->second);
      } else if (previous->second != found->second) {
        previous->second = found->second;
      }
    }
  }
  return false;
}

inline void ResetList(api::command_list* list) {
  if (!armed.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  lists.erase(Native(list));
}

inline Recording& State(api::command_list* list) {
  auto& record = lists[Native(list)];
  record.device = list->get_device();
  return record;
}

inline void BindPipeline(api::command_list* list, api::pipeline_stage stages, api::pipeline pipeline) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())) return;
  const bool compute = (stages & api::pipeline_stage::compute_shader) != api::pipeline_stage{};
  if (!compute && (!graphics.load(std::memory_order_acquire)
      || (stages & (api::pipeline_stage::pixel_shader | api::pipeline_stage::vertex_shader)) == api::pipeline_stage{})) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& record = State(list);
  if (compute) {
    record.compute.pipeline = pipeline.handle;
  } else {
    if (!record.pixel) record.pixel = std::make_unique<GraphicsStage>();
    record.pixel->pipeline = pipeline.handle;
    record.pixel->resolved = false;
  }
}

inline Stage& Layout(api::command_list* list, api::pipeline_layout layout, bool compute) {
  auto& record = State(list);
  if (!compute && !record.pixel) record.pixel = std::make_unique<GraphicsStage>();
  auto& state = (compute ? record.compute : *record.pixel);
  if (state.layout != layout.handle) {
    state.layout = layout.handle;
    state.arguments = {};
  }
  return state;
}

inline void Tables(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                   uint32_t first, uint32_t count, const api::descriptor_table* tables) {
  const bool compute = (stages & api::shader_stage::all_compute) != api::shader_stage{};
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())
      || (!compute && (!graphics.load(std::memory_order_acquire) || (stages & api::shader_stage::all_graphics) == api::shader_stage{}))) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& state = Layout(list, layout, compute);
  for (uint32_t i = 0; tables && i < count && first + i < state.arguments.size(); ++i) {
    state.arguments[first + i] = {.table = tables[i]};
  }
}

inline void RootCBV(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                    uint32_t parameter, const api::descriptor_table_update& update) {
  const bool compute = (stages & api::shader_stage::all_compute) != api::shader_stage{};
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())
      || (!compute && (!graphics.load(std::memory_order_acquire) || (stages & api::shader_stage::all_graphics) == api::shader_stage{}))
      || update.type != api::descriptor_type::constant_buffer || !update.descriptors || !update.count) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& state = Layout(list, layout, compute);
  if (parameter < state.arguments.size()) {
    const auto& range = *static_cast<const api::buffer_range*>(update.descriptors);
    const auto& allocations = devices[list->get_device()].allocations;
    const auto found = allocations.find(reinterpret_cast<Resource*>(range.buffer.handle));
    state.arguments[parameter] = found != allocations.end() ? Argument{.buffer = {range, found->second.generation}} : Argument{};
  }
}

inline void Constants(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                      uint32_t parameter, uint32_t first, uint32_t count, const void* values) {
  const bool compute = (stages & api::shader_stage::all_compute) != api::shader_stage{};
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device()) || !values
      || (!compute && (!graphics.load(std::memory_order_acquire) || (stages & api::shader_stage::pixel) == api::shader_stage{}))) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& state = Layout(list, layout, compute);
  if (parameter >= state.arguments.size()) return;
  auto& arg = state.arguments[parameter];
  for (uint32_t i = 0; i < count && first + i < arg.constants.size(); ++i) {
    std::memcpy(&arg.constants[first + i], static_cast<const uint32_t*>(values) + i, sizeof(float));
    arg.words |= uint64_t{1} << (first + i);
  }
}

// Recording operations are replayed in actual queue submission order;
// reset/destroy drops the old recording, not an already submitted receipt.
inline void Apply(List* list, Operation op) {
  if (!active.load(std::memory_order_acquire) || !op.resource) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& found = lists[list];
  if (op.kind == Operation::TRANSITION) {
    found.upscaler.Transition(op.resource, op.state);
  } else if (op.kind != Operation::UNKNOWN_STATE) {
    found.upscaler.Write(op.resource);
  }
  found.operations.push_back(std::move(op));
}

inline ::scene_feed::order::Placement LivePlacement(Resource* resource) {
  for (const auto& [_, device] : devices) {
    if (device.allocations.contains(resource)) {
      return scene_feed::placement_dx12::PlacementOf(resource);
    }
  }
  return {};
}

inline void Alias(List* list, Resource* before, Resource* after) {
  if (before == after || !active.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& found = lists[list];
  // The barrier itself supplies a live incoming resource. Preserve its
  // exact allocation interval in the recorded operation for later replay.
  const auto incoming = scene_feed::placement_dx12::PlacementOf(after);
  found.upscaler.Alias(before, after, [&](Resource* resource) {
    return resource == after ? incoming : LivePlacement(resource);
  });
  found.operations.push_back({.kind = Operation::ALIAS, .resource = before, .source = after, .incoming = incoming});
}

inline void RenderTargets(api::command_list* list, uint32_t count, const api::resource_view* views, api::resource_view depth) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& record = State(list);
  record.depth = depth.handle ? reinterpret_cast<Resource*>(list->get_device()->get_resource_from_view(depth).handle) : nullptr;
  auto& targets = record.render_targets;
  targets.clear();
  record.views.clear();
  for (uint32_t i = 0; views && i < count; ++i) {
    record.views.push_back(views[i]);
    targets.push_back(views[i].handle ? reinterpret_cast<Resource*>(list->get_device()->get_resource_from_view(views[i]).handle)
                                      : nullptr);
  }
}

inline void Clear(List* list, D3D12_CPU_DESCRIPTOR_HANDLE view) {
  if (!active.load(std::memory_order_acquire) || !view.ptr) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  const auto found = lists.find(list);
  if (found == lists.end() || !found->second.device) return;
  auto* target = reinterpret_cast<Resource*>(found->second.device->get_resource_from_view({view.ptr}).handle);
  if (!target) return;
  found->second.upscaler.Write(target);
  found->second.operations.push_back({.resource = target});
}

inline void Observe(Recording* record, Device* owner, const Stage& stage, const Shader& shader,
                    bool pixel, uint32_t x, uint32_t y, uint32_t z, List* list = nullptr) {
  auto& rec = *record;
  auto& device = *owner;
  Targets targets{.program = scene_feed::database::program::Read(shader.program)};
  const bool guides = scene_feed::taa_dx12::GuideShader(targets);
  const bool tsr = targets.program && targets.program->pass.starts_with("tsr-");
  const bool post = tsr || (following && shader.reflected);
  auto depth = targets.SpacedDepth();
  if (!shader.reflected || (depth.space && (!depth.direct || targets.program->pass == "scene-read")
      && !temporal_backend::standalone_camera_source::observer.WatchDepthTargets())) depth = {};
  const bool limited = pixel && !guides && !post;
  Targets vertex;
  if (pixel && list && rec.depth && (!targets.program || !targets.program->Get(scene_feed::database::Field::CAMERA).Direct())) {
    vertex.vertex_program = scene_feed::database::program::Read(shader.vertex_program);
  }
  if (limited && !vertex.vertex_program && !depth.space) return;
  const auto layout = device.layouts.find(stage.layout);
  if (layout == device.layouts.end()) return;
  std::vector<fsr::Binding> reads, writes;
  struct Cbv {
    Buffer source;
    uint64_t location;
    uint32_t reg = UINT32_MAX, parameter = UINT32_MAX;
  };
  std::vector<Cbv> cbvs;
  Buffer vertex_buffer;
  const auto vertex_slot = vertex.vertex_program ? vertex.vertex_program->Get(scene_feed::database::Field::CAMERA).slot : UINT32_MAX;
  std::array<size_t, std::tuple_size_v<decltype(stage.arguments)>> roots;
  uint32_t root_count = 0;
  bool unknown_writes = false;
  for (size_t i = 0; i < layout->second.size() && i < stage.arguments.size(); ++i) {
    const auto& arg = stage.arguments[i];
    if (arg.buffer.range.buffer.handle || (arg.words & 1)) {
      const auto& ranges = layout->second[i];
      const auto reg = (ranges.size() == 1 && ranges[0].dx_register_space == 0 ? ranges[0].dx_register_index : UINT32_MAX);
      if (pixel && !ranges.empty()) {
        if (reg != UINT32_MAX && reg == vertex_slot && (ranges[0].visibility & api::shader_stage::vertex) != api::shader_stage{}) {
          vertex_buffer = arg.buffer;
        }
        if ((ranges[0].visibility & api::shader_stage::pixel) == api::shader_stage{}) continue;
      }
      if (limited) continue;
      if (arg.buffer.range.buffer.handle) {
        cbvs.push_back({arg.buffer, (uint64_t{1} << 62) | i, reg, static_cast<uint32_t>(i)});
      } else {
        targets.Constant(reg, static_cast<uint32_t>(i), root_count);
        roots[root_count++] = i;
      }
    }
    if (!arg.table.handle) continue;
    const auto [heap, offset] = HeapOffset(rec.device, arg.table, 0, 0);
    if (!heap) continue;
    for (const auto& range : layout->second[i]) {
      if (range.type == api::descriptor_type::sampler) continue;
      if (vertex_slot != UINT32_MAX && range.type == api::descriptor_type::constant_buffer && !range.dx_register_space
          && (range.visibility & api::shader_stage::vertex) != api::shader_stage{} && vertex_slot >= range.dx_register_index
          && vertex_slot - range.dx_register_index < range.count) {
        const auto at = device.descriptors.find({heap, offset + range.binding + (vertex_slot - range.dx_register_index)});
        if (at != device.descriptors.end()) vertex_buffer = at->second.buffer;
      }
      if (pixel && (range.visibility & api::shader_stage::pixel) == api::shader_stage{}) continue;
      const auto named = (range.type == api::descriptor_type::shader_resource_view
                           || range.type == api::descriptor_type::texture_shader_resource_view)
          ? depth.Offset(range.dx_register_space, range.dx_register_index, range.count) : UINT32_MAX;
      // A named tN can be far beyond the bounded table walk. Check the
      // actual declaration and descriptor once without scanning up to N.
      const auto normal = limited ? 0u : (std::min)(range.count, 16u);
      const auto count = normal + (named != UINT32_MAX && named >= normal);
      for (uint32_t i_slot = 0; i_slot < count; ++i_slot) {
        const auto slot = i_slot < normal ? i_slot : named;
        // A root table can contain descriptors belonging to a different pass.
        // Use the same upstream shader-declaration reader as the main plugin.
        const bool write = range.type == api::descriptor_type::unordered_access_view
            || range.type == api::descriptor_type::texture_unordered_access_view
            || range.type == api::descriptor_type::buffer_unordered_access_view;
        const bool constant = range.type == api::descriptor_type::constant_buffer;
        const auto kind = write ? bind::Register::eWrite : constant ? bind::Register::eConstants : bind::Register::eRead;
        if (shader.reflected && std::ranges::none_of(std::span(shader.ranges).first(shader.count),
            [&](const auto& declared) {
              const auto reg = range.dx_register_index + slot;
              return declared.kind == kind && declared.space == range.dx_register_space
                  && reg >= declared.lower && reg <= declared.upper;
            })) continue;
        const auto position_in_heap = uint64_t{offset} + range.binding + slot;
        if (position_in_heap > UINT32_MAX) continue;
        const auto descriptor = device.descriptors.find({heap, static_cast<uint32_t>(position_in_heap)});
        if (descriptor == device.descriptors.end()) continue;
        const auto& value = descriptor->second;
        const auto reg = (range.dx_register_space ? UINT32_MAX : range.dx_register_index + slot);
        if (constant && value.buffer.range.buffer.handle) {
          cbvs.push_back({value.buffer, (uint64_t{2} << 62) | (uint64_t{i} << 32) | (range.binding + slot), reg});
        }
        if (constant || (pixel && write)) continue;
        const auto& view = value.view;
        const auto found = device.allocations.find(view.resource);
        if (!view.resource || found == device.allocations.end() || found->second.generation != view.allocation) {
          unknown_writes |= write && value.type == api::descriptor_type::buffer_unordered_access_view;
          continue;
        }
        // This is the first actual image classification: only an active
        // dispatch with matching shader declarations reaches this path.
        if (!found->second.description) found->second.description = view.resource->GetDesc();
        const auto& desc = *found->second.description;
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
            || desc.SampleDesc.Count != 1 || desc.Width > UINT32_MAX) continue;
        const fsr::Binding image{.resource = view.resource,
            .width = static_cast<uint32_t>(desc.Width), .height = desc.Height,
            .format = view.format == api::format::unknown ? desc.Format : static_cast<DXGI_FORMAT>(view.format),
            .whole = view.level == 0 && view.layer == 0,
            .simultaneous = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0,
            .state = write ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                           : (pixel ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            .allocation = view.allocation};
        const bool matched = slot == named && value.type == api::descriptor_type::texture_shader_resource_view
            && image.whole && !image.simultaneous && depth.Fits(image.format);
        if (matched && !depth.direct && list && (pixel || (x && y && z))) {
          temporal_backend::standalone_camera_source::observer.HintDepth(
              reinterpret_cast<uintptr_t>(list), reinterpret_cast<uintptr_t>(image.resource));
        }
        if (i_slot == normal && !(matched && depth.direct)) continue;
        auto& fields = (write ? writes : reads);
        const auto existing = std::ranges::find_if(fields, [&](const auto& field) {
          return field.resource == image.resource && field.format == image.format && field.whole == image.whole;
        });
        const auto position = static_cast<uint32_t>(existing - fields.begin());
        if (existing == fields.end()) fields.push_back(image);
        if (matched && depth.direct) targets.depth = position;
        targets.View(reg, position, image.format, write);
      }
    }
  }
  if (targets.program) {
    for (uint32_t i = 0; i < cbvs.size(); ++i) {
      targets.Constant(cbvs[i].reg, cbvs[i].parameter, root_count + i);
    }
  }
  if (pixel && (guides || post)) {
    for (uint32_t i = 0; i < rec.render_targets.size(); ++i) {
      auto* resource = rec.render_targets[i];
      if (!resource) continue;
      const auto desc = resource->GetDesc();
      if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width > UINT32_MAX) continue;
      const auto view = rec.device->get_resource_view_desc(rec.views[i]);
      const auto format = (view.format == api::format::unknown ? desc.Format : static_cast<DXGI_FORMAT>(view.format));
      targets.View(i, static_cast<uint32_t>(writes.size()), format, true, true);
      writes.push_back({.resource = resource, .width = static_cast<uint32_t>(desc.Width), .height = desc.Height,
                        .format = format, .whole = desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1
                            && !view.texture.first_level && !view.texture.first_layer,
                        .state = D3D12_RESOURCE_STATE_RENDER_TARGET});
    }
  }
  // Reuse each read in the submitted operation stream. Multi-output TSR
  // kernels can forward velocity and history through non-colour images.
  const fsr::Pass pass{reads, writes, x, y, z, shader.threads, unknown_writes, &targets, pixel};
  const bool follow = post && (tsr || guides || (writes.size() == 1 && fsr::policy::PictureFormat(writes.front().format)));
  const bool resolve = tsr && targets.program->pass == "tsr-resolve" && targets.history < reads.size()
      && targets.program->Get(scene_feed::database::Field::HISTORY).Direct();
  if (follow || guides) rec.operations.push_back({.kind = Operation::BEGIN_POST});
  for (const auto& read : reads) {
    const bool transfer = follow && read.whole && (!resolve || &read == &reads[targets.history])
        && (tsr || guides || fsr::policy::PictureFormat(read.format));
    rec.operations.push_back({.kind = Operation::READ, .resource = read.resource,
                              .source = transfer ? read.resource : nullptr, .state = read.state});
  }
  if (!pixel) {
    for (const auto& write : writes) rec.operations.push_back({.resource = write.resource});
  }
  if (follow) {
    const auto* relay = targets.output < writes.size() && targets.program->Get(scene_feed::database::Field::PASS).Direct()
        ? &writes[targets.output] : pass.TsrIntermediate();
    for (size_t i = 0; i < writes.size(); ++i) {
      if (!writes[i].whole || (relay && relay != &writes[i])) continue;
      rec.operations.push_back({.kind = Operation::POST, .resource = writes[i].resource});
    }
  }
  const auto upload = [&](const Buffer& source, std::span<float> values) -> std::span<const float> {
    const auto& cbv = source.range;
    auto* buffer = reinterpret_cast<Resource*>(cbv.buffer.handle);
    const auto live = device.allocations.find(buffer);
    if (live == device.allocations.end() || live->second.generation != source.allocation) return {};
    D3D12_HEAP_PROPERTIES heap{};
    if (FAILED(buffer->GetHeapProperties(&heap, nullptr)) || !fsr::CpuUploadHeap(heap.Type)) return {};
    const auto desc = buffer->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || cbv.offset >= desc.Width) return {};
    const auto bytes = (std::min)(cbv.size, desc.Width - cbv.offset);
    return values.first(fsr::ReadCpuUpload(buffer, cbv.offset, bytes, values, &temporal_backend::standalone_camera_source::reading_upload));
  };
  if (vertex_buffer.range.buffer.handle) {
    vertex.VertexConstant(vertex_slot, 0);
    temporal_backend::standalone_camera_source::observer.KnownCamera(
        reinterpret_cast<uintptr_t>(list), reinterpret_cast<uintptr_t>(rec.depth),
        [&](uint32_t width, uint32_t height, auto use) {
          std::array<float, 1024> values;
          scene_feed::taa_dx12::ReadVertex(vertex, width, height, upload(vertex_buffer, values), use);
        });
  }
  const auto sample = [&](size_t index, std::span<float> values) -> std::span<const float> {
    if (index < root_count) {
      const auto& arg = stage.arguments[roots[index]];
      return std::span(arg.constants).first(std::countr_one(arg.words));
    }
    if (index - root_count >= cbvs.size()) return {};
    return upload(cbvs[index - root_count].source, values);
  };
  std::optional<fsr::Match> match;
  if (!pixel) {
    match = rec.upscaler.Dispatch(1, pass, [&](auto accept) {
      std::array<float, 128> values;
      device.constants.Read(shader.fingerprint, root_count + cbvs.size(), [&](size_t i) {
        return (i < root_count ? uint64_t{roots[i]} : cbvs[i - root_count].location);
      }, [&](size_t i, auto locate) {
        const auto data = sample(i, values);
        return !data.empty() && accept(data, locate);
      }, targets.fsr);
    });
  }
  if (!match && guides) {
    // Each referenced upload is mapped once, including when one view
    // carries the matrix, viewport and phase in different rows.
    std::array<std::array<float, 1024>, 4> values;
    std::array<std::span<const float>, 4> blocks;
    std::array<uint32_t, 4> indices;
    uint32_t n = 0;
    match = scene_feed::taa_dx12::SourceInputs(pass, [&](uint32_t index) -> std::span<const float> {
      for (uint32_t i = 0; i < n; ++i) {
        if (indices[i] == index) return blocks[i];
      }
      if (n == indices.size()) return {};
      indices[n] = index;
      blocks[n] = sample(index, values[n]);
      return blocks[n++];
    });
  }
  if (match) {
    following = match->temporal || match->guides_only;
    rec.operations.push_back({.kind = Operation::MATCH, .match = std::make_shared<fsr::Match>(*match)});
    if (match->temporal && match->guides_only && targets.output == UINT32_MAX) {
      for (const auto& write : writes) {
        if (write.whole && write.resource != match->output.resource) {
          rec.operations.push_back({.kind = Operation::POST, .resource = write.resource, .source = match->output.resource});
        }
      }
    }
  }
}

inline void Dispatch(List* list, UINT x, UINT y, UINT z) {
  if (!active.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto at = lists.find(list);
  if (at == lists.end()) return;
  auto& rec = at->second;
  auto host = devices.find(rec.device);
  if (host == devices.end()) return;
  auto& device = host->second;
  const auto pipeline = device.shaders.find(rec.compute.pipeline);
  if (pipeline == device.shaders.end()) return;
  const auto& shader = pipeline->second.Resolve();
  Observe(&rec, &device, rec.compute, shader, false, x, y, z, list);
}

inline void Draw(List* list) {
  if (!active.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  const auto found = lists.find(list);
  if (found == lists.end()) return;
  auto& rec = found->second;
  for (auto* target : rec.render_targets) {
    if (!target) continue;
    rec.upscaler.Write(target);
    rec.operations.push_back({.kind = Operation::DRAW, .resource = target});
  }
  if (!rec.pixel || !rec.pixel->pipeline || (rec.render_targets.empty() && !rec.depth)) return;
  const auto device = devices.find(rec.device);
  if (device == devices.end()) return;
  auto& stage = *rec.pixel;
  if (!stage.resolved) {
    auto* pso = reinterpret_cast<ID3D12PipelineState*>(static_cast<uintptr_t>(stage.pipeline));
    UINT bytes = sizeof(stage.shader);
    if (FAILED(pso->GetPrivateData(PIXEL_SHADER, &bytes, &stage.shader))) stage.shader = {};
    stage.resolved = true;
  }
  if (!following && !scene_feed::database::program::MayMatch(stage.shader.program)
      && !scene_feed::database::program::MayMatch(stage.shader.vertex_program)) return;
  Observe(&rec, &device->second, stage, stage.shader, true, 0, 0, 1, list);
}

inline void Submit(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* submitted) {
  if (!active.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  const bool selected = reinterpret_cast<uintptr_t>(queue) == queue_identity;
  for (UINT i = 0; i < count; ++i) {
    const auto found = lists.find(static_cast<List*>(submitted[i]));
    if (found == lists.end()) continue;
    for (const auto& op : found->second.operations) {
      if (op.kind == Operation::ALIAS) {
        receipt.Alias(op.resource, op.source, [&](Resource* resource) {
          return resource == op.source ? op.incoming : LivePlacement(resource);
        });
      } else if (selected) {
        receipt.Apply(op);
      } else if (op.kind == Operation::WRITE || op.kind == Operation::DRAW || op.kind == Operation::COPY) {
        // Another queue can overwrite one already submitted plane. It
        // cannot establish the selected output's picture or current state.
        receipt.Apply({.resource = op.resource});
      }
    }
  }
}

struct FrameMatch {
  fsr::Match fields;
  bool reset = false;
  Microsoft::WRL::ComPtr<Resource> motion, depth;
};

inline std::optional<FrameMatch> Seal(uintptr_t displayed, uint64_t sequence) {
  if (!active.exchange(false, std::memory_order_acq_rel)) return {};
  const std::lock_guard lock(mutex);
  if (!receipt.Reaches(reinterpret_cast<Resource*>(displayed))) return {};
  auto result = receipt.match;
  if (!receipt.motion_state_known) result.motion.resource = nullptr;
  if (!receipt.depth_state_known) result.depth.resource = nullptr;
  receipt = {};
  for (auto* binding : {&result.motion, &result.depth}) {
    if (!binding->resource) continue;
    const bool live = std::ranges::any_of(devices, [&](const auto& device) {
      const auto found = device.second.allocations.find(binding->resource);
      return found != device.second.allocations.end() && found->second.generation == binding->allocation;
    });
    if (!live) binding->resource = nullptr;
  }
  const bool discontinuity = clock.Advance(result.numbers, sequence);
  return FrameMatch{result, result.reset || discontinuity, result.motion.resource, result.depth.resource};
}

}  // namespace renodx::addons::dlss5::bridge::embedded12
