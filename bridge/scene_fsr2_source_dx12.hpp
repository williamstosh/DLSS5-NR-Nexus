/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "../temporal/scene_fsr2_receipt_dx12.hpp"
#include "../temporal/scene_placement_dx12.hpp"
#include "../temporal/scene_shader_metadata_dx12.hpp"

namespace renodx::addons::dlss5::bridge::embedded12 {

namespace api = reshade::api;
namespace fsr = scene_feed::fsr2_dx12;
namespace bind = ::scene_feed::d3d12_bindings;
using List = ID3D12GraphicsCommandList;
using Resource = ID3D12Resource;

using scene_feed::shader_dx12::Shader;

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

struct Recording {
  api::device* device = nullptr;
  api::command_list* layer_list = nullptr;
  uint64_t layout = 0, pipeline = 0;
  std::array<Argument, 64> arguments{};
  fsr::BuiltUpscaler upscaler;
  std::vector<Operation> operations;
  std::vector<Resource*> render_targets;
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
  armed.store(true, std::memory_order_release);
  active.store(true, std::memory_order_release);
}

inline void Reset() {
  armed.store(false, std::memory_order_release);
  active.store(false, std::memory_order_release);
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
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())
      || (stages & api::pipeline_stage::compute_shader) == api::pipeline_stage{}) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  State(list).pipeline = pipeline.handle;
}

inline Recording& Layout(api::command_list* list, api::pipeline_layout layout) {
  auto& state = State(list);
  if (state.layout != layout.handle) {
    state.layout = layout.handle;
    state.arguments = {};
  }
  return state;
}

inline void Tables(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                   uint32_t first, uint32_t count, const api::descriptor_table* tables) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())
      || (stages & api::shader_stage::all_compute) == api::shader_stage{}) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& state = Layout(list, layout);
  for (uint32_t i = 0; tables && i < count && first + i < state.arguments.size(); ++i) {
    state.arguments[first + i] = {.table = tables[i]};
  }
}

inline void RootCBV(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                    uint32_t parameter, const api::descriptor_table_update& update) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())
      || (stages & api::shader_stage::all_compute) == api::shader_stage{}
      || update.type != api::descriptor_type::constant_buffer || !update.descriptors || !update.count) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& state = Layout(list, layout);
  if (parameter < state.arguments.size()) {
    const auto& range = *static_cast<const api::buffer_range*>(update.descriptors);
    const auto& allocations = devices[state.device].allocations;
    const auto found = allocations.find(reinterpret_cast<Resource*>(range.buffer.handle));
    state.arguments[parameter] = found != allocations.end() ? Argument{.buffer = {range, found->second.generation}} : Argument{};
  }
}

inline void Constants(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                      uint32_t parameter, uint32_t first, uint32_t count, const void* values) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device()) || !values
      || (stages & api::shader_stage::all_compute) == api::shader_stage{}) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& state = Layout(list, layout);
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

inline void RenderTargets(api::command_list* list, uint32_t count, const api::resource_view* views, api::resource_view) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  auto& targets = State(list).render_targets;
  targets.clear();
  for (uint32_t i = 0; views && i < count; ++i) {
    if (views[i].handle) targets.push_back(reinterpret_cast<Resource*>(list->get_device()->get_resource_from_view(views[i]).handle));
  }
}

inline void Draw(List* list) {
  if (!active.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  const auto found = lists.find(list);
  if (found == lists.end()) return;
  for (auto* target : found->second.render_targets) {
    if (!target) continue;
    found->second.upscaler.Write(target);
    found->second.operations.push_back({.kind = Operation::DRAW, .resource = target});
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
  const auto layout = device.layouts.find(rec.layout);
  const auto pipeline = device.shaders.find(rec.pipeline);
  if (layout == device.layouts.end() || pipeline == device.shaders.end()) return;
  const auto& shader = pipeline->second.Resolve();
  std::vector<fsr::Binding> reads, writes;
  struct Cbv {
    Buffer source;
    uint64_t location;
  };
  std::vector<Cbv> cbvs;
  bool unknown_writes = false;
  const auto append = [&](auto& fields, const fsr::Binding& image) {
    if (std::ranges::none_of(fields, [&](const auto& field) { return field.resource == image.resource; })) fields.push_back(image);
  };
  for (size_t i = 0; i < layout->second.size() && i < rec.arguments.size(); ++i) {
    const auto& arg = rec.arguments[i];
    if (arg.buffer.range.buffer.handle) {
      cbvs.push_back({arg.buffer, (uint64_t{1} << 62) | i});
    }
    if (!arg.table.handle) continue;
    const auto [heap, offset] = HeapOffset(rec.device, arg.table, 0, 0);
    if (!heap) continue;
    for (const auto& range : layout->second[i]) {
      if (range.type == api::descriptor_type::sampler) continue;
      for (uint32_t slot = 0; slot < (std::min)(range.count, 16u); ++slot) {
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
        const auto descriptor = device.descriptors.find({heap, offset + range.binding + slot});
        if (descriptor == device.descriptors.end()) continue;
        const auto& value = descriptor->second;
        if (constant && value.buffer.range.buffer.handle) {
          cbvs.push_back({value.buffer, (uint64_t{2} << 62) | (uint64_t{i} << 32) | (range.binding + slot)});
        }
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
            .state = write ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            .allocation = view.allocation};
        if (write) append(writes, image);
        else if (!constant) append(reads, image);
      }
    }
  }
  for (const auto& read : reads) {
    rec.operations.push_back({.kind = Operation::READ, .resource = read.resource, .state = read.state});
  }
  for (const auto& write : writes) rec.operations.push_back({.resource = write.resource});
  const auto match = rec.upscaler.Dispatch(1, {reads, writes, x, y, z, shader.threads, unknown_writes},
      [&](auto accept) {
        std::array<size_t, std::tuple_size_v<decltype(rec.arguments)>> roots;
        size_t root_count = 0;
        for (size_t i = 0; i < rec.arguments.size(); ++i) {
          if (rec.arguments[i].words & 1) {
            roots[root_count++] = i;
          }
        }
        std::array<float, 128> values{};
        device.constants.Read(shader.fingerprint, root_count + cbvs.size(), [&](size_t i) {
          return (i < root_count ? uint64_t{roots[i]} : cbvs[i - root_count].location);
        }, [&](size_t i, bool& standard) {
          if (i < root_count) {
            const auto& arg = rec.arguments[roots[i]];
            return accept(std::span(arg.constants).first(std::countr_one(arg.words)), &standard);
          }
          const auto& source = cbvs[i - root_count].source;
          const auto& cbv = source.range;
          auto* buffer = reinterpret_cast<Resource*>(cbv.buffer.handle);
          const auto live = device.allocations.find(buffer);
          if (live == device.allocations.end() || live->second.generation != source.allocation) return false;
          D3D12_HEAP_PROPERTIES heap{};
          if (FAILED(buffer->GetHeapProperties(&heap, nullptr)) || !fsr::CpuUploadHeap(heap.Type)) return false;
          const auto desc = buffer->GetDesc();
          if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || cbv.offset >= desc.Width) return false;
          const auto bytes = (std::min)({cbv.size, desc.Width - cbv.offset, uint64_t{sizeof(values)}});
          const auto words = fsr::ReadCpuUpload(buffer, cbv.offset, bytes, values);
          return words && accept(std::span(values).first(words), &standard);
        });
      });
  if (match) rec.operations.push_back({.kind = Operation::MATCH, .match = std::make_shared<fsr::Match>(*match)});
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
  if (receipt.picture != reinterpret_cast<Resource*>(displayed)) return {};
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
  return FrameMatch{result, clock.Advance(result.numbers, sequence), result.motion.resource, result.depth.resource};
}

}  // namespace renodx::addons::dlss5::bridge::embedded12
