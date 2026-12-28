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
#include "../third_party/mfg-unlocker/source/native/scene_feed/d3d12_bindings.h"

namespace renodx::addons::dlss5::bridge::embedded12 {

namespace api = reshade::api;
namespace fsr = scene_feed::fsr2_dx12;
namespace bind = ::scene_feed::d3d12_bindings;
using List = ID3D12GraphicsCommandList;
using Resource = ID3D12Resource;

struct Shader {
  ::scene_feed::shader_threads::Group threads{};
  bool reflected = false;
  uint32_t count = 0;
  std::array<bind::ShaderRegisters, 64> ranges{};
};

struct Descriptor {
  fsr::Binding image;
  api::buffer_range buffer{};
  api::descriptor_type type = api::descriptor_type::sampler;
};

struct Argument {
  api::descriptor_table table{};
  api::buffer_range buffer{};
  std::array<float, 64> constants{};
  uint64_t words = 0;
};

using Operation = fsr::Operation;
using Receipt = fsr::Receipt;

struct Recording {
  api::device* device = nullptr;
  uint64_t layout = 0, pipeline = 0;
  std::array<Argument, 64> arguments{};
  fsr::BuiltUpscaler upscaler;
  std::vector<Operation> operations;
  std::vector<Resource*> render_targets;
};

struct Device {
  std::unordered_map<Resource*, uint64_t> allocations;
  std::map<std::pair<uint64_t, uint32_t>, Descriptor> descriptors;
  std::unordered_map<uint64_t, std::vector<std::vector<api::descriptor_range>>> layouts;
  std::unordered_map<uint64_t, Shader> shaders;
};

inline std::mutex mutex;
inline std::atomic_bool active{false};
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
  active.store(true, std::memory_order_release);
}

inline void Reset() {
  active.store(false, std::memory_order_release);
  const std::lock_guard lock(mutex);
  receipt = {};
  clock = {};
  queue_identity = 0;
  lists.clear();
}

inline void Invalidate() {
  const std::lock_guard lock(mutex);
  receipt = {};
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
  devices[device].allocations[reinterpret_cast<Resource*>(resource.handle)] = ++allocation;
}

inline void DestroyResource(api::device* device, api::resource resource) {
  if (!Dx12(device)) return;
  const std::lock_guard lock(mutex);
  if (auto it = devices.find(device); it != devices.end()) {
    it->second.allocations.erase(reinterpret_cast<Resource*>(resource.handle));
    std::erase_if(it->second.descriptors, [&](const auto& entry) {
      return entry.second.buffer.buffer == resource;
    });
    for (auto& [key, recorded] : lists) {
      if (recorded.device != device) continue;
      for (auto& arg : recorded.arguments) {
        if (arg.buffer.buffer == resource) arg.buffer = {};
      }
    }
  }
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
    Shader shader;
    shader.threads = ::scene_feed::shader_threads::Read(code.code, code.code_size);
    shader.reflected = bind::ReadShader(code.code, code.code_size, shader.ranges.data(),
                                       static_cast<uint32_t>(shader.ranges.size()), shader.count);
    const std::lock_guard lock(mutex);
    devices[device].shaders.insert_or_assign(pipeline.handle, shader);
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

// Resolve the original view at descriptor creation, not at a later copy:
// a CPU descriptor may be reused after copying to a GPU-visible heap.
inline bool Update(api::device* device, uint32_t count, const api::descriptor_table_update* updates) {
  if (!Dx12(device) || !updates) return false;
  const std::lock_guard lock(mutex);
  auto& state = devices[device];
  for (const auto& update : std::span(updates, count)) {
    if (!update.descriptors) continue;
    const auto [heap, offset] = HeapOffset(device, update.table, update.binding, update.array_offset);
    if (!heap) continue;
    for (uint32_t i = 0; i < update.count; ++i) {
      Descriptor descriptor{.type = update.type};
      if (update.type == api::descriptor_type::constant_buffer) {
        descriptor.buffer = static_cast<const api::buffer_range*>(update.descriptors)[i];
      } else if (update.type == api::descriptor_type::texture_shader_resource_view
                 || update.type == api::descriptor_type::texture_unordered_access_view) {
        const auto view = static_cast<const api::resource_view*>(update.descriptors)[i];
        if (view.handle) {
          auto* texture = reinterpret_cast<Resource*>(device->get_resource_from_view(view).handle);
          const auto found = state.allocations.find(texture);
          if (found != state.allocations.end()) {
            const auto desc = texture->GetDesc();
            const auto info = device->get_resource_view_desc(view);
            if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
                && desc.SampleDesc.Count == 1 && desc.Width <= UINT32_MAX) {
              descriptor.image = {.resource = texture,
                                  .width = static_cast<uint32_t>(desc.Width), .height = desc.Height,
                                  .format = info.format == api::format::unknown ? desc.Format : static_cast<DXGI_FORMAT>(info.format),
                                  .whole = info.texture.first_level == 0 && info.texture.first_layer == 0,
                                  .simultaneous = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0,
                                  .state = update.type == api::descriptor_type::texture_unordered_access_view
                                      ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                  .allocation = found->second};
            }
          }
        }
      }
      state.descriptors.insert_or_assign({heap, offset + i}, descriptor);
    }
  }
  return false;
}

inline bool CopyDescriptors(api::device* device, uint32_t count, const api::descriptor_table_copy* copies) {
  if (!Dx12(device) || !copies) return false;
  const std::lock_guard lock(mutex);
  auto& descriptors = devices[device].descriptors;
  for (const auto& copy : std::span(copies, count)) {
    const auto [src_heap, src] = HeapOffset(device, copy.source_table, copy.source_binding, copy.source_array_offset);
    const auto [dst_heap, dst] = HeapOffset(device, copy.dest_table, copy.dest_binding, copy.dest_array_offset);
    if (!dst_heap) continue;
    for (uint32_t i = 0; i < copy.count; ++i) {
      const auto found = descriptors.find({src_heap, src + i});
      if (found == descriptors.end()) descriptors.erase({dst_heap, dst + i});
      else descriptors.insert_or_assign({dst_heap, dst + i}, found->second);
    }
  }
  return false;
}

inline void ResetList(api::command_list* list) {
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
  auto& state = Layout(list, layout);
  if (parameter < state.arguments.size()) state.arguments[parameter] = {.buffer = *static_cast<const api::buffer_range*>(update.descriptors)};
}

inline void Constants(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                      uint32_t parameter, uint32_t first, uint32_t count, const void* values) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device()) || !values
      || (stages & api::shader_stage::all_compute) == api::shader_stage{}) return;
  const std::lock_guard lock(mutex);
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
  auto& found = lists[list];
  if (op.kind == Operation::TRANSITION) {
    found.upscaler.Transition(op.resource, op.state);
  } else if (op.kind != Operation::UNKNOWN_STATE) {
    found.upscaler.Write(op.resource);
  }
  found.operations.push_back(std::move(op));
}

inline void RenderTargets(api::command_list* list, uint32_t count, const api::resource_view* views, api::resource_view) {
  if (!active.load(std::memory_order_acquire) || !Dx12(list->get_device())) return;
  const std::lock_guard lock(mutex);
  auto& targets = State(list).render_targets;
  targets.clear();
  for (uint32_t i = 0; views && i < count; ++i) {
    if (views[i].handle) targets.push_back(reinterpret_cast<Resource*>(list->get_device()->get_resource_from_view(views[i]).handle));
  }
}

inline void Draw(List* list) {
  if (!active.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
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
  auto at = lists.find(list);
  if (at == lists.end()) return;
  auto& rec = at->second;
  auto host = devices.find(rec.device);
  if (host == devices.end()) return;
  auto& device = host->second;
  const auto layout = device.layouts.find(rec.layout);
  const auto shader = device.shaders.find(rec.pipeline);
  if (layout == device.layouts.end() || shader == device.shaders.end()) return;
  std::vector<fsr::Binding> reads, writes;
  std::vector<api::buffer_range> cbvs;
  bool unknown_writes = false;
  const auto append = [&](auto& fields, const fsr::Binding& image) {
    if (std::ranges::none_of(fields, [&](const auto& field) { return field.resource == image.resource; })) fields.push_back(image);
  };
  for (size_t i = 0; i < layout->second.size() && i < rec.arguments.size(); ++i) {
    const auto& arg = rec.arguments[i];
    if (arg.buffer.buffer.handle) cbvs.push_back(arg.buffer);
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
        if (shader->second.reflected && std::ranges::none_of(std::span(shader->second.ranges).first(shader->second.count),
            [&](const auto& declared) {
              const auto reg = range.dx_register_index + slot;
              return declared.kind == kind && declared.space == range.dx_register_space
                  && reg >= declared.lower && reg <= declared.upper;
            })) continue;
        const auto descriptor = device.descriptors.find({heap, offset + range.binding + slot});
        if (descriptor == device.descriptors.end()) continue;
        const auto& value = descriptor->second;
        if (constant && value.buffer.buffer.handle) cbvs.push_back(value.buffer);
        const auto& image = value.image;
        const auto found = device.allocations.find(image.resource);
        if (!image.resource || found == device.allocations.end() || found->second != image.allocation) {
          unknown_writes |= write && value.type == api::descriptor_type::buffer_unordered_access_view;
          continue;
        }
        if (write) append(writes, image);
        else if (!constant) append(reads, image);
      }
    }
  }
  for (const auto& write : writes) rec.operations.push_back({.resource = write.resource});
  const auto match = rec.upscaler.Dispatch(1, {reads, writes, x, y, z, shader->second.threads, unknown_writes},
      [&](auto accept) {
        for (const auto& arg : rec.arguments) {
          const auto words = std::countr_one(arg.words);
          if (words && accept(std::span(arg.constants).first(words))) return;
        }
        std::array<float, 128> values{};
        for (const auto& cbv : cbvs) {
          auto* buffer = reinterpret_cast<Resource*>(cbv.buffer.handle);
          if (!device.allocations.contains(buffer)) continue;
          D3D12_HEAP_PROPERTIES heap{};
          if (FAILED(buffer->GetHeapProperties(&heap, nullptr)) || !fsr::CpuUploadHeap(heap.Type)) continue;
          const auto desc = buffer->GetDesc();
          if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || cbv.offset >= desc.Width) continue;
          const auto bytes = (std::min)({cbv.size, desc.Width - cbv.offset, uint64_t{sizeof(values)}});
          const auto words = fsr::ReadCpuUpload(buffer, cbv.offset, bytes, values);
          if (words && accept(std::span(values).first(words))) return;
        }
      });
  if (match) rec.operations.push_back({.kind = Operation::MATCH, .match = std::make_shared<fsr::Match>(*match)});
}

inline void Submit(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* submitted) {
  if (!active.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  const bool selected = reinterpret_cast<uintptr_t>(queue) == queue_identity;
  for (UINT i = 0; i < count; ++i) {
    const auto found = lists.find(static_cast<List*>(submitted[i]));
    if (found == lists.end()) continue;
    for (const auto& op : found->second.operations) {
      if (selected) {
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
  active.store(false, std::memory_order_release);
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
      return found != device.second.allocations.end() && found->second == binding->allocation;
    });
    if (!live) binding->resource = nullptr;
  }
  return FrameMatch{result, clock.Advance(result.numbers, sequence), result.motion.resource, result.depth.resource};
}

}  // namespace renodx::addons::dlss5::bridge::embedded12
